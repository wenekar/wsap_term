#include "gstore.h"
#include "internal.h"
#include "wsap_vtcore/wsap_vtcore.h"
#include "wsap_vtcore/unicode/utf8.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void test_direct_unit(void)
{
    struct gstore *g = wsap_vtcore_gstore_new(NULL);
    assert(g != NULL);
    assert(wsap_vtcore_gstore_count(g) == 0);

    uint32_t single = 'A';
    assert(wsap_vtcore_gstore_intern(g, &single, 1) == 'A');
    assert(wsap_vtcore_gstore_count(g) == 0);

    uint32_t c1[2] = { 'e', 0x0301 };
    uint32_t h1 = wsap_vtcore_gstore_intern(g, c1, 2);
    assert(wsap_vtcore_grapheme_is_handle(h1));
    assert(wsap_vtcore_gstore_count(g) == 1);

    uint32_t h1_dup = wsap_vtcore_gstore_intern(g, c1, 2);
    assert(h1_dup == h1);
    assert(wsap_vtcore_gstore_count(g) == 1);

    uint32_t c2[2] = { 'a', 0x0300 };
    uint32_t h2 = wsap_vtcore_gstore_intern(g, c2, 2);
    assert(wsap_vtcore_grapheme_is_handle(h2));
    assert(h2 != h1);
    assert(wsap_vtcore_gstore_count(g) == 2);

    uint32_t out[WSAP_VTCORE_GRAPHEME_MAX_LEN] = {0};
    int n = wsap_vtcore_gstore_expand(g, h1, out, WSAP_VTCORE_GRAPHEME_MAX_LEN);
    assert(n == 2);
    assert(out[0] == 'e' && out[1] == 0x0301);

    n = wsap_vtcore_gstore_expand(g, h2, out, WSAP_VTCORE_GRAPHEME_MAX_LEN);
    assert(n == 2);
    assert(out[0] == 'a' && out[1] == 0x0300);

    wsap_vtcore_gstore_mark(g, h1);
    wsap_vtcore_gstore_sweep(g, NULL);
    assert(wsap_vtcore_gstore_count(g) == 1);

    n = wsap_vtcore_gstore_expand(g, h1, out, WSAP_VTCORE_GRAPHEME_MAX_LEN);
    assert(n == 2);
    assert(out[0] == 'e' && out[1] == 0x0301);

    n = wsap_vtcore_gstore_expand(g, h2, out, WSAP_VTCORE_GRAPHEME_MAX_LEN);
    assert(n == 1 && out[0] == 0xFFFD);

    uint32_t c3[3] = { 'o', 0x0308, 0x0301 };
    uint32_t h3 = wsap_vtcore_gstore_intern(g, c3, 3);
    assert(wsap_vtcore_grapheme_is_handle(h3));
    assert(wsap_vtcore_gstore_count(g) == 2);
    n = wsap_vtcore_gstore_expand(g, h3, out, WSAP_VTCORE_GRAPHEME_MAX_LEN);
    assert(n == 3);
    assert(out[0] == 'o' && out[1] == 0x0308 && out[2] == 0x0301);

    wsap_vtcore_gstore_free(g);
}

static void test_two_terminals_isolation(void)
{
    struct wsap_vtcore_options opt = { .size = { .x = 20, .y = 4 } };
    struct wsap_vtcore *t1 = wsap_vtcore_new(&opt);
    struct wsap_vtcore *t2 = wsap_vtcore_new(&opt);
    assert(t1 && t2);

    const char *cluster_text = "e\xcc\x81";
    wsap_vtcore_feed(t1, cluster_text, strlen(cluster_text), 0);
    wsap_vtcore_feed(t2, cluster_text, strlen(cluster_text), 0);

    wsap_vtcore_free(t1);

    struct wsap_vtcore_snapshot *snap = wsap_vtcore_snapshot_new();
    assert(snap);
    assert(wsap_vtcore_snapshot_update(snap, t2));

    const struct wsap_vtcore_cell *row = wsap_vtcore_snapshot_row(snap, 0);
    assert(row[0].text & WSAP_VTCORE_TEXT_CLUSTER);

    uint32_t cps[WSAP_VTCORE_GRAPHEME_MAX_LEN] = {0};
    int n = wsap_vtcore_snapshot_cluster(snap, row[0].text, cps, WSAP_VTCORE_GRAPHEME_MAX_LEN);
    assert(n == 2);
    assert(cps[0] == 'e' && cps[1] == 0x0301);

    wsap_vtcore_snapshot_free(snap);
    wsap_vtcore_free(t2);
}

static void test_screen_clusters_survive_sweep(void)
{
    struct wsap_vtcore_options opt = { .size = { .x = 40, .y = 10 }, .scrollback = 10 };
    struct wsap_vtcore *t = wsap_vtcore_new(&opt);
    assert(t);

    wsap_vtcore_feed(t, "a\xcc\x80" "b\xcc\x81" "c\xcc\x82" "d\xcc\x83" "e\xcc\x84", 15, 0);

    for (int i = 0; i < 50; i++) {
        wsap_vtcore_feed(t, "\033[2;1H\033[2K", 8, 0);
        char buf[32];
        int len = snprintf(buf, sizeof(buf), "z\xcc\x80\xcc\x81%d", i);
        wsap_vtcore_feed(t, buf, (size_t)len, 0);
    }
    wsap_vtcore_feed(t, "\033[2;1H\033[2K", 8, 0);

    wsap_vtcore_gstore_sweep(t->gstore, t);

    struct wsap_vtcore_snapshot *snap = wsap_vtcore_snapshot_new();
    assert(snap);
    assert(wsap_vtcore_snapshot_update(snap, t));

    const struct wsap_vtcore_cell *row = wsap_vtcore_snapshot_row(snap, 0);
    assert(row[0].text & WSAP_VTCORE_TEXT_CLUSTER);

    uint32_t cps[WSAP_VTCORE_GRAPHEME_MAX_LEN] = {0};
    int n = wsap_vtcore_snapshot_cluster(snap, row[0].text, cps, WSAP_VTCORE_GRAPHEME_MAX_LEN);
    assert(n == 2);
    assert(cps[0] == 'a' && cps[1] == 0x0300);

    n = wsap_vtcore_snapshot_cluster(snap, row[1].text, cps, WSAP_VTCORE_GRAPHEME_MAX_LEN);
    assert(n == 2);
    assert(cps[0] == 'b' && cps[1] == 0x0301);

    n = wsap_vtcore_snapshot_cluster(snap, row[2].text, cps, WSAP_VTCORE_GRAPHEME_MAX_LEN);
    assert(n == 2);
    assert(cps[0] == 'c' && cps[1] == 0x0302);

    wsap_vtcore_snapshot_free(snap);
    wsap_vtcore_free(t);
}

static void test_more_than_65536_clusters(void)
{
    struct wsap_vtcore_options opt = { .size = { .x = 80, .y = 24 }, .scrollback = 10 };
    struct wsap_vtcore *t = wsap_vtcore_new(&opt);
    assert(t);

    char buf[64];
    uint32_t total = 0;
    const uint32_t target = 66000;

    for (uint32_t i = 0; total < target; i++) {
        char base = (char)('a' + (i % 26));
        uint32_t cp1 = 0x0300 + ((i / 26) % 55);
        uint32_t cp2 = 0x0340 + ((i / (26 * 55)) % 47);

        size_t len = 0;
        buf[len++] = base;
        len += (size_t)wsap_vtcore_utf8_encode(cp1, buf + len);
        len += (size_t)wsap_vtcore_utf8_encode(cp2, buf + len);
        buf[len++] = '\r';
        buf[len++] = '\n';

        wsap_vtcore_feed(t, buf, len, 0);
        total++;
    }

    assert(total >= 65536);

    struct wsap_vtcore_snapshot *snap = wsap_vtcore_snapshot_new();
    assert(snap);
    assert(wsap_vtcore_snapshot_update(snap, t));

    struct wsap_vtcore_cursor c = wsap_vtcore_cursor(t);
    int y = c.pos.y > 0 ? c.pos.y - 1 : 0;
    const struct wsap_vtcore_cell *row = wsap_vtcore_snapshot_row(snap, y);
    assert(row[0].text & WSAP_VTCORE_TEXT_CLUSTER);

    uint32_t cps[WSAP_VTCORE_GRAPHEME_MAX_LEN] = {0};
    int n = wsap_vtcore_snapshot_cluster(snap, row[0].text, cps, WSAP_VTCORE_GRAPHEME_MAX_LEN);
    assert(n == 3);

    uint32_t count = wsap_vtcore_gstore_count(t->gstore);
    assert(count < 2000);

    wsap_vtcore_snapshot_free(snap);
    wsap_vtcore_free(t);
}

/* The store sweeps after the first 1024 distinct clusters. */
static void feed_distinct_clusters(struct wsap_vtcore *t)
{
    for (unsigned i = 0; i < 1026; i++) {
        char cell[8];
        int n = 0;
        cell[n++] = (char)('a' + i % 26);
        n += wsap_vtcore_utf8_encode(0x0300 + i / 26, cell + n);
        assert(wsap_vtcore_feed(t, cell, (size_t)n, 0));
    }
}

static void test_alternate_screen_clusters_survive_sweep(void)
{
    struct wsap_vtcore_options opt = { .size = { .x = 8, .y = 4 }, .scrollback = 10 };
    struct wsap_vtcore *t = wsap_vtcore_new(&opt);
    assert(t);
    assert(wsap_vtcore_feed(t, "p\xcc\x81", 3, 0));
    static const char alternate[] = "\033[?1049h";
    assert(wsap_vtcore_feed(t, alternate, sizeof(alternate) - 1, 0));
    feed_distinct_clusters(t);

    struct wsap_vtcore_snapshot *snap = wsap_vtcore_snapshot_new();
    assert(snap);
    assert(wsap_vtcore_snapshot_update(snap, t));

    int clusters = 0;
    bool newest = false;
    for (int y = 0; y < 4; y++) {
        const struct wsap_vtcore_cell *row = wsap_vtcore_snapshot_row(snap, y);
        for (int x = 0; x < 8; x++) {
            if (row[x].text == ' ')
                continue;
            uint32_t cps[WSAP_VTCORE_GRAPHEME_MAX_LEN];
            int n = wsap_vtcore_snapshot_cluster(snap, row[x].text, cps,
                                                 WSAP_VTCORE_GRAPHEME_MAX_LEN);
            assert(n == 2 && cps[0] != 0xFFFD);
            clusters++;
            if (cps[0] == 'a' + 1025 % 26 && cps[1] == 0x0300 + 1025 / 26)
                newest = true;
        }
    }
    /* All but the newest two clusters were on the screen when the sweep ran. */
    assert(clusters >= 24);
    assert(newest);

    static const char normal[] = "\033[?1049l";
    assert(wsap_vtcore_feed(t, normal, sizeof(normal) - 1, 0));
    assert(wsap_vtcore_snapshot_update(snap, t));
    const struct wsap_vtcore_cell *primary = wsap_vtcore_snapshot_row(snap, 0);
    uint32_t cps[WSAP_VTCORE_GRAPHEME_MAX_LEN];
    assert(wsap_vtcore_snapshot_cluster(snap, primary[0].text, cps,
                                        WSAP_VTCORE_GRAPHEME_MAX_LEN) == 2);
    assert(cps[0] == 'p' && cps[1] == 0x0301);

    wsap_vtcore_snapshot_free(snap);
    wsap_vtcore_free(t);
}

static void test_hidden_alternate_survives_sweep_and_resize(void)
{
    struct wsap_vtcore_options opt = { .size = { .x = 8, .y = 3 } };
    struct wsap_vtcore *t = wsap_vtcore_new(&opt);
    struct wsap_vtcore_snapshot *snap = wsap_vtcore_snapshot_new();
    assert(t && snap);
    static const char content[] = "\033[?47h\033[4:3;58:2::7:8:9mA\xcc\x81\033[mB中\033[?47l";
    assert(wsap_vtcore_feed(t, content, sizeof(content) - 1, 0));
    feed_distinct_clusters(t);
    /* Force style reclamation while only the hidden row uses its color. */
    for (unsigned i = 0; i < 8192; i++) {
        char sgr[32];
        int len = snprintf(sgr, sizeof(sgr), "\033[58:2::128:%u:%um", i >> 8, i & 255);
        assert(wsap_vtcore_feed(t, sgr, (size_t)len, 0));
    }

    const struct wsap_vtcore_vector2i sizes[] = { { .x = 10, .y = 4 }, { .x = 3, .y = 2 } };
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        assert(wsap_vtcore_resize(t, sizes[i]));
        assert(wsap_vtcore_feed(t, "\033[?47h", 6, 0));
        assert(wsap_vtcore_snapshot_update(snap, t));
        const struct wsap_vtcore_cell *row = wsap_vtcore_snapshot_row(snap, 0);
        uint32_t cps[2];
        assert(wsap_vtcore_snapshot_cluster(snap, row[0].text, cps, 2) == 2);
        assert(cps[0] == 'A' && cps[1] == 0x0301 && row[1].text == 'B');
        assert(wsap_vtcore_attr_underline(row[0].attrs) == WSAP_VTCORE_UNDERLINE_CURLY);
        if (sizes[i].x == 3)
            assert(row[2].text == ' ' && row[2].width == 1);
        else
            assert(row[2].text == 0x4e2d && row[2].width == 2 && row[3].width == 0);
        const wsap_vtcore_color *ul = wsap_vtcore_snapshot_row_underline_colors(snap, 0);
        assert(ul && ul[0] == wsap_vtcore_color_rgb(7, 8, 9));
        assert(wsap_vtcore_feed(t, "\033[?47l", 6, 0));
    }
    wsap_vtcore_snapshot_free(snap);
    wsap_vtcore_free(t);
}

static void test_gstore_arena_compaction(void)
{
    struct wsap_vtcore *t = wsap_vtcore_new(&(struct wsap_vtcore_options){
        .size = { .x = 20, .y = 4 }, .scrollback = 10
    });
    assert(t);

    uint32_t c3[3] = { 'A', 0x0308, 0x0301 };
    uint32_t h = wsap_vtcore_gstore_intern(t->gstore, c3, 3);
    assert(wsap_vtcore_grapheme_is_handle(h));

    wsap_vtcore_feed(t, "A\xcc\x88\xcc\x81", 5, 0);
    wsap_vtcore_gstore_sweep(t->gstore, t);

    uint32_t out[WSAP_VTCORE_GRAPHEME_MAX_LEN] = {0};
    int n = wsap_vtcore_gstore_expand(t->gstore, h, out, WSAP_VTCORE_GRAPHEME_MAX_LEN);
    assert(n == 3);
    assert(out[0] == 'A' && out[1] == 0x0308 && out[2] == 0x0301);

    wsap_vtcore_feed(t, "\033[2J\033[Hx", 8, 0);
    wsap_vtcore_gstore_sweep(t->gstore, t);

    n = wsap_vtcore_gstore_expand(t->gstore, h, out, WSAP_VTCORE_GRAPHEME_MAX_LEN);
    assert(n == 1 && out[0] == 0xFFFD);

    wsap_vtcore_free(t);
}

int main(void)
{
    test_direct_unit();
    test_two_terminals_isolation();
    test_screen_clusters_survive_sweep();
    test_more_than_65536_clusters();
    test_alternate_screen_clusters_survive_sweep();
    test_hidden_alternate_survives_sweep_and_resize();
    test_gstore_arena_compaction();
    puts("PASS: gstore tests");
    return 0;
}
