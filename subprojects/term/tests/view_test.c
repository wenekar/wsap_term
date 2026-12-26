#include <assert.h>
#include "term_api.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VIEW_TEXT_CAP 256

static bool view_row_is(struct wsap_vtcore *t, int row, const char *want)
{
    return tt_row_eq(t, row, want);
}

static void assert_view_rows_equal(struct wsap_vtcore *t, struct wsap_vtcore *want)
{
    struct wsap_vtcore_snapshot *sa = wsap_vtcore_snapshot_new();
    struct wsap_vtcore_snapshot *sb = wsap_vtcore_snapshot_new();
    assert(sa && sb && wsap_vtcore_snapshot_update(sa, t) && wsap_vtcore_snapshot_update(sb, want));
    for (int row = 0; row < tt_rows(t); row++) {
        char got[VIEW_TEXT_CAP], expect[VIEW_TEXT_CAP];
        tt_snapshot_row_text(sa, row, got, sizeof(got));
        tt_snapshot_row_text(sb, row, expect, sizeof(expect));
        assert(!strcmp(got, expect));
    }
    wsap_vtcore_snapshot_free(sa);
    wsap_vtcore_snapshot_free(sb);
}

static void assert_offset_agrees(struct wsap_vtcore *t)
{
    const struct wsap_vtcore_view *v = wsap_vtcore_snapshot_view(tt_snapshot_for(t));
    struct wsap_vtcore_scrollback sb = wsap_vtcore_scrollback(t);
    assert(sb.offset == v->scroll_offset);
    assert(sb.offset >= 0);
    assert(sb.offset <= sb.total);
}

static struct wsap_vtcore *small_history_term(int cols, int rows, int scrollback)
{
    struct wsap_vtcore_options opt = {
        .size = { .x = cols, .y = rows },
        .scrollback = scrollback,
    };
    struct wsap_vtcore *t = wsap_vtcore_new(&opt);
    assert(t);
    return t;
}

static void feed_lines(struct wsap_vtcore *t, const char *tag, int count)
{
    char line[64];
    for (int i = 0; i < count; i++) {
        int len = snprintf(line, sizeof(line), "%s%02d\r\n", tag, i);
        tt_write(t, line, (size_t)len);
    }
}

static void rewrapped_history_counts(void)
{
    static const struct {
        const char *line;
        int cols, rows;
    } cases[] = {
        { "界界界", 3, 3 },
        { "界界界", 1, 3 },
        { "👍🏽👍🏽👍🏽", 3, 3 },
        { "e\u0301e\u0301e\u0301e\u0301e\u0301", 2, 3 },
        { "界界界ab", 4, 2 },
        { "a界界界b", 4, 3 },
        { "a界界界b", 1, 5 },
        { "A\t界", 5, 2 },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        struct wsap_vtcore *t = tt_new(24, 2);
        assert(t);
        tt_puts(t, cases[i].line);
        tt_puts(t, "\r\nx\r\n");
        assert(tt_history(t) == 1);
        assert(tt_resize(t, cases[i].cols, 2));
        int rows = cases[i].rows;
        assert(wsap_vtcore_history_rows(t) == rows);
        assert(tt_history(t) == rows);
        struct wsap_vtcore_snapshot *s = wsap_vtcore_snapshot_new();
        assert(s && wsap_vtcore_snapshot_update(s, t));
        assert(tt_history(t) == rows);
        wsap_vtcore_scroll_to(t, rows);
        assert(wsap_vtcore_snapshot_update(s, t));
        assert(wsap_vtcore_snapshot_view(s)->scroll_offset == rows);
        assert(wsap_vtcore_snapshot_row_wrapped(s, 0));
        wsap_vtcore_scroll_to(t, 1);
        assert(wsap_vtcore_snapshot_update(s, t));
        assert(!wsap_vtcore_snapshot_row_wrapped(s, 0));
        assert(wsap_vtcore_snapshot_row(s, 1)[0].text == 'x');
        wsap_vtcore_snapshot_free(s);
        wsap_vtcore_free(t);
    }
}

/* The wide prefix and its UTF-8 lead straddle a vector boundary. A
 * combining cluster follows the glyph on the next row. */
static void wide_glyph_at_row_end(void)
{
    for (int cols = 16; cols <= 64; cols *= 2) {
        struct wsap_vtcore *t = tt_new(2 * cols, 2);
        assert(t);
        char run[64];
        memset(run, 'a', sizeof(run));
        tt_write(t, run, (size_t)cols - 1);
        tt_puts(t, "界e\u0301");
        tt_write(t, run, (size_t)cols - 2);
        tt_puts(t, "\r\nx\r\n");
        assert(tt_resize(t, cols, 2));
        assert(tt_history(t) == 3);
        wsap_vtcore_scroll_to(t, 3);
        struct wsap_vtcore_snapshot *s = tt_snapshot_for(t);
        assert(s && wsap_vtcore_snapshot_row_wrapped(s, 0));
        assert(wsap_vtcore_snapshot_row(s, 0)[cols - 1].attrs & WSAP_VTCORE_ATTR_WRAP_PAD);
        const struct wsap_vtcore_cell *row = wsap_vtcore_snapshot_row(s, 1);
        assert(row && row[0].text == 0x754c && row[0].width == 2);
        assert(row[2].text & WSAP_VTCORE_TEXT_CLUSTER);
        wsap_vtcore_scroll_to(t, 1);
        assert(view_row_is(t, 0, "a"));
        wsap_vtcore_free(t);
    }
}

/* A wrapped line crosses from history to the live screen. Earlier lines
 * have already filled the ring and moved its first row. */
static void open_line_crosses_view_boundary(void)
{
    struct wsap_vtcore *t = small_history_term(4, 4, 20);
    feed_lines(t, "L", 31);
    tt_puts(t, "ABCDE12345\r\nFGHIJKLMNOPQRSTUV");
    wsap_vtcore_scroll_to(t, 2);
    struct wsap_vtcore_snapshot *s = wsap_vtcore_snapshot_new();
    assert(s);
    const char *want[] = { "45", "FGHI", "JKLM", "NOPQ" };
    for (int pass = 0; pass < 2; pass++) {
        if (pass)
            tt_puts(t, "WXYZ");
        assert(tt_view_offset(t) == 2 + pass);
        assert(wsap_vtcore_snapshot_update(s, t));
        assert(wsap_vtcore_snapshot_view(s)->scroll_offset == 2 + pass);
        for (int y = 0; y < 4; y++) {
            assert(wsap_vtcore_snapshot_row_wrapped(s, y) == (y > 0));
            assert(view_row_is(t, y, want[y]));
        }
    }
    wsap_vtcore_scroll_to(t, 1);
    assert(wsap_vtcore_snapshot_update(s, t));
    assert(view_row_is(t, 0, "JKLM"));
    assert(view_row_is(t, 3, "VWXY"));
    assert(wsap_vtcore_snapshot_row_wrapped(s, 3));
    wsap_vtcore_scroll_to(t, 0);
    assert(wsap_vtcore_snapshot_update(s, t));
    assert(view_row_is(t, 3, "Z"));
    assert(!wsap_vtcore_snapshot_row_wrapped(s, 3));
    wsap_vtcore_snapshot_free(s);
    wsap_vtcore_free(t);
}

static void snapshots_keep_history_totals(void)
{
    static const struct {
        struct wsap_vtcore_vector2i size, resized;
        const char *text;
        int history;
    } cases[] = {
        {{4, 2}, {4, 2}, "abcdef\r\nx\r\ny\r\n", 3},
        {{12, 3}, {1, 2}, "中mR", 1},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        struct wsap_vtcore *t = small_history_term(cases[i].size.x, cases[i].size.y, 50);
        tt_puts(t, cases[i].text);
        assert(wsap_vtcore_resize(t, cases[i].resized));
        assert(wsap_vtcore_history_rows(t) == cases[i].history);
        struct wsap_vtcore_snapshot *s = wsap_vtcore_snapshot_new();
        assert(s && wsap_vtcore_snapshot_update(s, t));
        assert(wsap_vtcore_history_rows(t) == cases[i].history);
        wsap_vtcore_scroll(t, INT_MAX);
        assert(wsap_vtcore_snapshot_update(s, t));
        assert(wsap_vtcore_history_rows(t) == cases[i].history);
        wsap_vtcore_scroll_to(t, 0);
        assert(wsap_vtcore_snapshot_update(s, t));
        assert(wsap_vtcore_history_rows(t) == cases[i].history);
        wsap_vtcore_snapshot_free(s);
        wsap_vtcore_free(t);
    }
}

static void view_holds_text_while_output_arrives(void)
{
    struct wsap_vtcore *t = tt_new(12, 5);
    struct wsap_vtcore *reference = tt_new(12, 5);
    feed_lines(t, "L", 15);
    feed_lines(reference, "L", 15);
    wsap_vtcore_scroll(t, 2);
    wsap_vtcore_scroll(reference, 2);
    assert(tt_view_offset(t) == 2);
    assert_view_rows_equal(t, reference);

    feed_lines(t, "M", 4);
    feed_lines(reference, "M", 4);
    assert_offset_agrees(t);
    assert_view_rows_equal(t, reference);
    wsap_vtcore_free(t);
    wsap_vtcore_free(reference);
}

static void view_at_the_top_keeps_the_oldest_text(void)
{
    const int scrollback = 20;
    struct wsap_vtcore *t = small_history_term(12, 5, scrollback);
    struct wsap_vtcore *reference = small_history_term(12, 5, scrollback);
    feed_lines(t, "L", 12);
    feed_lines(reference, "L", 12);
    wsap_vtcore_scroll_to(t, INT_MAX);
    wsap_vtcore_scroll_to(reference, INT_MAX);
    int total = tt_history(t);
    assert(total > 0 && total + tt_rows(t) <= scrollback);
    assert(tt_view_offset(t) == total);
    assert(view_row_is(t, 0, "L00"));

    feed_lines(t, "M", 3);
    feed_lines(reference, "M", 3);
    assert_offset_agrees(t);
    assert(tt_history(t) == total + 3);
    assert(tt_view_offset(t) == total + 3);
    assert(view_row_is(t, 0, "L00"));
    assert_view_rows_equal(t, reference);
    wsap_vtcore_free(t);
    wsap_vtcore_free(reference);
}

static void view_survives_output_larger_than_history(void)
{
    const int scrollback = 20;
    struct wsap_vtcore *t = small_history_term(12, 5, scrollback);
    struct wsap_vtcore *reference = small_history_term(12, 5, scrollback);
    feed_lines(t, "L", 15);
    feed_lines(reference, "L", 15);
    wsap_vtcore_scroll(t, 3);

    feed_lines(t, "M", 40);
    feed_lines(reference, "M", 40);
    assert_offset_agrees(t);
    assert(tt_history(t) == tt_history(reference));
    assert(tt_history(t) == scrollback);
    assert(tt_view_offset(t) > 0);

    wsap_vtcore_scroll(reference, INT_MAX);
    assert(tt_view_offset(reference) == tt_history(reference));
    assert(tt_view_offset(t) == tt_history(t));
    assert_view_rows_equal(t, reference);
    wsap_vtcore_free(t);
    wsap_vtcore_free(reference);
}

static void view_survives_eviction_of_a_wrapped_line(void)
{
    const int scrollback = 20;
    struct wsap_vtcore *t = small_history_term(12, 5, scrollback);
    struct wsap_vtcore *reference = small_history_term(12, 5, scrollback);
    const char *wrapped = "0123456789012345678901234\r\n";
    tt_puts(t, wrapped);
    tt_puts(reference, wrapped);
    feed_lines(t, "s", 22);
    feed_lines(reference, "s", 22);
    wsap_vtcore_scroll_to(t, INT_MAX);
    wsap_vtcore_scroll_to(reference, INT_MAX);
    assert_offset_agrees(t);

    for (int i = 0; i < 4; i++) {
        tt_puts(t, "n\r\n");
        tt_puts(reference, "n\r\n");
        assert_offset_agrees(t);
        assert(tt_view_offset(t) <= tt_history(t));
    }
    wsap_vtcore_scroll_to(reference, INT_MAX);
    assert(tt_view_offset(t) == tt_view_offset(reference));
    assert_view_rows_equal(t, reference);
    wsap_vtcore_free(t);
    wsap_vtcore_free(reference);
}

static void view_keeps_anchor_on_resize(void)
{
    static const struct {
        int cols, rows;
    } sizes[] = { { 12, 6 }, { 20, 5 }, { 6, 5 } };
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        struct wsap_vtcore *t = tt_new(12, 5);
        struct wsap_vtcore *reference = tt_new(12, 5);
        feed_lines(t, "L", 15);
        feed_lines(reference, "L", 15);
        wsap_vtcore_scroll(t, 3);
        assert(tt_view_offset(t) == 3);
        assert(tt_resize(t, sizes[i].cols, sizes[i].rows));
        assert(tt_resize(reference, sizes[i].cols, sizes[i].rows));
        assert_offset_agrees(t);
        assert(tt_view_offset(t) > 0);
        assert(view_row_is(t, 0, "L08"));
        wsap_vtcore_scroll_to(t, 0);
        assert_view_rows_equal(t, reference);
        wsap_vtcore_free(t);
        wsap_vtcore_free(reference);
    }
}

static void view_follows_the_alternate_screen(void)
{
    struct wsap_vtcore *t = tt_new(12, 5);
    feed_lines(t, "L", 15);
    wsap_vtcore_scroll(t, 3);
    assert(tt_view_offset(t) == 3);

    tt_puts(t, "\033[?1049h\033[HALT");
    assert_offset_agrees(t);
    assert(tt_view_offset(t) == 0);
    assert(view_row_is(t, 0, "ALT"));

    tt_puts(t, "\033[?1049l");
    assert_offset_agrees(t);
    assert(tt_view_offset(t) == 0);
    assert(view_row_is(t, 0, "L11"));
    wsap_vtcore_free(t);
}

static void view_offset_has_one_owner(void)
{
    struct wsap_vtcore *t = tt_new(12, 5);
    feed_lines(t, "L", 15);
    assert_offset_agrees(t);
    wsap_vtcore_scroll(t, 3);
    assert_offset_agrees(t);
    wsap_vtcore_scroll_to(t, INT_MAX);
    assert_offset_agrees(t);
    assert(tt_view_offset(t) == tt_history(t));
    wsap_vtcore_scroll(t, INT_MIN);
    assert_offset_agrees(t);
    assert(tt_view_offset(t) == 0);
    wsap_vtcore_free(t);
}

static void view_returns_to_bottom_on_erase(void)
{
    struct wsap_vtcore *t = tt_new(12, 5);
    feed_lines(t, "L", 15);
    wsap_vtcore_scroll(t, 3);
    assert(tt_view_offset(t) == 3);

    tt_puts(t, "\033[2J");
    assert_offset_agrees(t);
    assert(tt_view_offset(t) == 0);

    wsap_vtcore_scroll(t, 2);
    assert(tt_view_offset(t) == 2);
    tt_puts(t, "\033[3J");
    assert_offset_agrees(t);
    assert(tt_view_offset(t) == 0);
    assert(tt_history(t) == 0);
    wsap_vtcore_free(t);

    t = tt_new(12, 5);
    feed_lines(t, "L", 15);
    assert(wsap_vtcore_history_rows(t) > 0);
    wsap_vtcore_scroll(t, 3);
    assert(tt_view_offset(t) == 3);
    tt_puts(t, "\033c");
    assert_offset_agrees(t);
    assert(wsap_vtcore_history_rows(t) == 0);
    assert(tt_history(t) == 0);
    assert(tt_view_offset(t) == 0);
    wsap_vtcore_free(t);
}

static void wrapped_anchor_survives_resize(void)
{
    struct wsap_vtcore *t = tt_new(10, 3);
    tt_puts(t, "abcdefghijKLMNOPQRSTuvwxyz\r\n");
    feed_lines(t, "L", 10);
    wsap_vtcore_scroll_to(t, INT_MAX);
    wsap_vtcore_scroll(t, -1);
    assert(view_row_is(t, 0, "KLMNOPQRST"));
    tt_select(t, 0, 0, 2, 0);
    char *selected = wsap_vtcore_selection_text(t);
    assert(selected && !strcmp(selected, "KLM"));
    free(selected);
    assert(tt_resize(t, 6, 3));
    assert_offset_agrees(t);
    assert(view_row_is(t, 0, "ghijKL"));
    selected = wsap_vtcore_selection_text(t);
    assert(selected && !strcmp(selected, "KLM"));
    free(selected);
    feed_lines(t, "N", 5);
    assert(view_row_is(t, 0, "ghijKL"));
    assert(tt_resize(t, 13, 3));
    assert(view_row_is(t, 0, "abcdefghijKLM"));
    assert(tt_resize(t, 6, 3));
    assert(view_row_is(t, 0, "ghijKL"));
    assert_offset_agrees(t);
    wsap_vtcore_free(t);
}

static void wide_anchor_survives_resize(void)
{
    struct wsap_vtcore *t = tt_new(5, 3);
    tt_puts(t, "abcd日本語XYZ\r\n");
    feed_lines(t, "L", 10);
    wsap_vtcore_scroll_to(t, INT_MAX);
    wsap_vtcore_scroll(t, -1);
    assert(tt_cell_cp(t, tt_view_cell(t, 0, 0)) == 0x65e5);
    assert(tt_resize(t, 3, 3));
    assert_offset_agrees(t);
    assert(tt_cell_cp(t, tt_view_cell(t, 0, 0)) == 'd');
    assert(tt_cell_cp(t, tt_view_cell(t, 1, 0)) == 0x65e5);
    assert(tt_resize(t, 8, 3));
    assert(tt_cell_cp(t, tt_view_cell(t, 0, 0)) == 'a');
    assert(tt_resize(t, 3, 3));
    assert(tt_cell_cp(t, tt_view_cell(t, 1, 0)) == 0x65e5);
    wsap_vtcore_free(t);
}

static void snapshots_agree_after_eviction_and_rewrap(void)
{
    struct wsap_vtcore *t = small_history_term(11, 5, 23);
    struct wsap_vtcore_snapshot *persistent = wsap_vtcore_snapshot_new();
    struct wsap_vtcore_snapshot *fresh = wsap_vtcore_snapshot_new();
    assert(persistent && fresh);
    for (int n = 0; n < 120; n++) {
        char line[120];
        snprintf(line, sizeof(line), "%03d abcdefghijklmnop 日本語 café\r\n", n);
        tt_puts(t, line);
        if (n % 13 == 0)
            assert(tt_resize(t, 6 + n % 17, 5));
        int total = tt_history(t);
        wsap_vtcore_scroll_to(t, n % (total + 1));
        assert(wsap_vtcore_snapshot_update(persistent, t));
        assert(wsap_vtcore_snapshot_update(fresh, t));
        struct wsap_vtcore_vector2i size = wsap_vtcore_size(t);
        for (int y = 0; y < size.y; y++) {
            const struct wsap_vtcore_cell *a = wsap_vtcore_snapshot_row(persistent, y);
            const struct wsap_vtcore_cell *b = wsap_vtcore_snapshot_row(fresh, y);
            for (int x = 0; x < size.x; x++) {
                assert(a[x].fg == b[x].fg && a[x].bg == b[x].bg);
                assert(a[x].width == b[x].width && a[x].attrs == b[x].attrs);
                assert(tt_same_cell_text(persistent, a[x].text, fresh, b[x].text));
            }
            assert(wsap_vtcore_snapshot_row_key(persistent, y) == wsap_vtcore_snapshot_row_key(fresh, y));
        }
        assert_offset_agrees(t);
    }
    wsap_vtcore_snapshot_free(fresh);
    wsap_vtcore_snapshot_free(persistent);
    wsap_vtcore_free(t);
}

static void snapshots_agree_after_prefix_eviction(void)
{
    struct wsap_vtcore *t = tt_new(1000, 3);
    char line[1000];
    for (int i = 0; i < 9500; i++) {
        memset(line, 'A' + i % 26, sizeof(line));
        tt_write(t, line, sizeof(line));
    }
    tt_write(t, "\r\n", 2);
    wsap_vtcore_scroll(t, INT_MAX);
    struct wsap_vtcore_snapshot *persistent = wsap_vtcore_snapshot_new();
    assert(persistent && wsap_vtcore_snapshot_update(persistent, t));
    uint64_t old_key = wsap_vtcore_snapshot_row_key(persistent, 0);
    memset(line, 'z', sizeof(line));
    for (int i = 0; i < 1200; i++) {
        tt_write(t, line, sizeof(line));
        tt_write(t, "\r\n", 2);
    }
    assert(wsap_vtcore_snapshot_update(persistent, t));
    assert(wsap_vtcore_snapshot_row_key(persistent, 0) != old_key);
    struct wsap_vtcore_snapshot *fresh = wsap_vtcore_snapshot_new();
    assert(fresh && wsap_vtcore_snapshot_update(fresh, t));
    for (int y = 0; y < 3; y++) {
        const struct wsap_vtcore_cell *a = wsap_vtcore_snapshot_row(persistent, y);
        const struct wsap_vtcore_cell *b = wsap_vtcore_snapshot_row(fresh, y);
        for (int x = 0; x < 1000; x++)
            assert(a[x].text == b[x].text && a[x].fg == b[x].fg && a[x].bg == b[x].bg);
        assert(wsap_vtcore_snapshot_row_key(persistent, y) == wsap_vtcore_snapshot_row_key(fresh, y));
    }
    wsap_vtcore_snapshot_free(fresh);
    wsap_vtcore_snapshot_free(persistent);
    wsap_vtcore_free(t);
}

static void view_scrolls_a_line_that_needs_several_parts(void)
{
    const int cols = 40, rows = 6, cells = 2000000;
    struct wsap_vtcore_options opt = { .size = { .x = cols, .y = rows }, .scrollback = 60000 };
    struct wsap_vtcore *t = wsap_vtcore_new(&opt);
    assert(t);
    char *big = malloc((size_t)cells);
    assert(big);
    for (int i = 0; i < cells; i++)
        big[i] = (char)('0' + i % 10);
    tt_write(t, big, (size_t)cells);
    tt_write(t, "\r\n", 2);
    free(big);

    int total = tt_history(t);
    assert(total == cells / cols - (rows - 1));
    struct wsap_vtcore_snapshot *snap = wsap_vtcore_snapshot_new();
    assert(snap);
    for (int off = 1; ; off += rows) {
        int clamped = off < total ? off : total;
        wsap_vtcore_scroll_to(t, clamped);
        assert(tt_view_offset(t) == clamped);
        assert(wsap_vtcore_snapshot_update(snap, t));
        for (int y = 0; y < rows; y++) {
            int row = total - clamped + y;
            if (row >= total)
                continue;
            const struct wsap_vtcore_cell *line = wsap_vtcore_snapshot_row(snap, y);
            for (int x = 0; x < cols; x++)
                assert(line[x].text == (uint32_t)('0' + (row * cols + x) % 10));
        }
        if (clamped == total)
            break;
    }
    wsap_vtcore_snapshot_free(snap);
    wsap_vtcore_free(t);
}

static struct wsap_vtcore *keyed_term(void)
{
    struct wsap_vtcore *t = tt_new(20, 5);
    for (int i = 0; i < 12; i++) {
        char line[32];
        snprintf(line, sizeof(line), "line %d\r\n", i);
        tt_puts(t, line);
    }
    return t;
}

static void row_keys_differ_between_terminals(void)
{
    struct wsap_vtcore *a = keyed_term();
    struct wsap_vtcore *b = keyed_term();
    struct wsap_vtcore_snapshot *sa = wsap_vtcore_snapshot_new();
    struct wsap_vtcore_snapshot *sb = wsap_vtcore_snapshot_new();
    assert(sa && sb);
    for (int off = 0; off <= 2; off += 2) {
        wsap_vtcore_scroll_to(a, off);
        wsap_vtcore_scroll_to(b, off);
        assert(wsap_vtcore_snapshot_update(sa, a));
        assert(wsap_vtcore_snapshot_update(sb, b));
        for (int y = 0; y < 5; y++) {
            uint64_t ka = wsap_vtcore_snapshot_row_key(sa, y);
            uint64_t kb = wsap_vtcore_snapshot_row_key(sb, y);
            assert(ka && kb && ka != kb);
        }
    }
    wsap_vtcore_snapshot_free(sa);
    wsap_vtcore_snapshot_free(sb);
    wsap_vtcore_free(a);
    wsap_vtcore_free(b);
}

static void row_keys_follow_scrolled_content(void)
{
    struct wsap_vtcore *t = keyed_term();
    struct wsap_vtcore_snapshot *snap = wsap_vtcore_snapshot_new();
    assert(snap && wsap_vtcore_snapshot_update(snap, t));
    uint64_t before[5];
    for (int y = 0; y < 5; y++)
        before[y] = wsap_vtcore_snapshot_row_key(snap, y);
    tt_puts(t, "\n");
    assert(wsap_vtcore_snapshot_update(snap, t));
    /* The old cursor row is excluded: the line feed edits it. */
    for (int y = 0; y < 3; y++)
        assert(wsap_vtcore_snapshot_row_key(snap, y) == before[y + 1]);
    wsap_vtcore_snapshot_free(snap);
    wsap_vtcore_free(t);
}

static void view_rows_report_soft_wraps(void)
{
    const int cols = 10, rows = 10;
    struct wsap_vtcore *t = tt_new(cols, rows);
    assert(t);
    /* Row 0 is full, so 'k' starts row 1. */
    tt_puts(t, "abcdefghijk\r\n");
    /* The wide character does not fit at the last column. The term pads row 2
     * with one wrap-pad cell and wraps. */
    tt_puts(t, "123456789");
    tt_puts(t, "\xe4\xb8\xad");
    tt_puts(t, "\r\n");
    /* Row 4 ends with a written space. It is not a wrap pad. */
    tt_puts(t, "abcdefghi j\r\n");

    struct wsap_vtcore_snapshot *snap = wsap_vtcore_snapshot_new();
    assert(snap && wsap_vtcore_snapshot_update(snap, t));
    assert(wsap_vtcore_snapshot_row_wrapped(snap, 0));
    assert(!wsap_vtcore_snapshot_row_wrapped(snap, 1));
    assert(wsap_vtcore_snapshot_row_wrapped(snap, 2));
    assert(!wsap_vtcore_snapshot_row_wrapped(snap, 3));
    assert(wsap_vtcore_snapshot_row_wrapped(snap, 4));
    assert(!wsap_vtcore_snapshot_row_wrapped(snap, 5));
    assert(!wsap_vtcore_snapshot_row_wrapped(snap, -1));
    assert(!wsap_vtcore_snapshot_row_wrapped(snap, rows));
    assert(!wsap_vtcore_snapshot_row_wrapped(NULL, 0));

    const struct wsap_vtcore_cell *pad_row = wsap_vtcore_snapshot_row(snap, 2);
    const struct wsap_vtcore_cell *text_row = wsap_vtcore_snapshot_row(snap, 0);
    const struct wsap_vtcore_cell *blank_row = wsap_vtcore_snapshot_row(snap, 4);
    assert(pad_row && text_row && blank_row);
    for (int x = 0; x + 1 < cols; x++) {
        assert(!(pad_row[x].attrs & WSAP_VTCORE_ATTR_WRAP_PAD));
        assert(!(text_row[x].attrs & WSAP_VTCORE_ATTR_WRAP_PAD));
    }
    assert(pad_row[cols - 1].attrs & WSAP_VTCORE_ATTR_WRAP_PAD);
    assert(blank_row[cols - 1].text == ' ');
    assert(blank_row[cols - 1].width == 1);
    assert(!(blank_row[cols - 1].attrs & WSAP_VTCORE_ATTR_WRAP_PAD));

    /* The rows keep their flags when they become history rows in the view. */
    for (int i = 0; i < 20; i++)
        tt_puts(t, "filler\r\n");
    int history = tt_history(t);
    assert(history > rows);
    wsap_vtcore_scroll_to(t, history);
    assert(wsap_vtcore_snapshot_update(snap, t));
    assert(wsap_vtcore_snapshot_row_wrapped(snap, 0));
    assert(!wsap_vtcore_snapshot_row_wrapped(snap, 1));
    assert(wsap_vtcore_snapshot_row_wrapped(snap, 2));
    assert(!wsap_vtcore_snapshot_row_wrapped(snap, 3));
    assert(wsap_vtcore_snapshot_row_wrapped(snap, 4));
    assert(!(wsap_vtcore_snapshot_row(snap, 4)[cols - 1].attrs &
             WSAP_VTCORE_ATTR_WRAP_PAD));
    assert(wsap_vtcore_snapshot_row(snap, 2)[cols - 1].attrs &
           WSAP_VTCORE_ATTR_WRAP_PAD);

    wsap_vtcore_snapshot_free(snap);
    wsap_vtcore_free(t);
}

static void view_dynamic_sizing(void)
{
    struct wsap_vtcore *t = small_history_term(20, 5, 100);
    assert(wsap_vtcore_history_rows(t) == 0);
    assert(tt_history(t) == 0);

    feed_lines(t, "L", 30);
    int hist = tt_history(t);
    assert(hist > 0);
    wsap_vtcore_scroll_to(t, 5);
    assert(tt_view_offset(t) == 5);

    tt_puts(t, "\033[3J");
    assert(tt_history(t) == 0);
    assert(tt_view_offset(t) == 0);

    feed_lines(t, "K", 10);
    assert(tt_history(t) > 0);
    wsap_vtcore_scroll_to(t, 2);
    assert(tt_view_offset(t) == 2);

    wsap_vtcore_free(t);
}

/* A live snapshot holds the live screen while the view shows older rows. The
 * view keeps its offset. */
static void live_snapshot_ignores_the_view_offset(void)
{
    struct wsap_vtcore *t = small_history_term(12, 5, 100);
    feed_lines(t, "L", 30);
    tt_puts(t, "\x1b[2;3Hsel");
    wsap_vtcore_select_start(t, (struct wsap_vtcore_vector2i){ .x = 2, .y = 1 }, false,
                             WSAP_VTCORE_SELECT_CELL);
    assert(wsap_vtcore_select_extend(t, (struct wsap_vtcore_vector2i){ .x = 4, .y = 1 }, false));
    struct wsap_vtcore_snapshot *bottom = wsap_vtcore_snapshot_new();
    struct wsap_vtcore_snapshot *live = wsap_vtcore_snapshot_new();
    struct wsap_vtcore_snapshot *view = wsap_vtcore_snapshot_new();
    assert(bottom && live && view);
    assert(wsap_vtcore_snapshot_update(bottom, t));

    wsap_vtcore_scroll(t, 7);
    assert(wsap_vtcore_scrollback(t).offset == 7);
    assert(wsap_vtcore_snapshot_update_live(live, t));
    assert(wsap_vtcore_scrollback(t).offset == 7);
    assert(wsap_vtcore_snapshot_update(view, t));
    assert(wsap_vtcore_snapshot_view(view)->scroll_offset == 7);

    struct wsap_vtcore_span selected = wsap_vtcore_snapshot_row_selection(bottom, 1);
    assert(selected.begin == 2 && selected.end > 2);
    const struct wsap_vtcore_view *b = wsap_vtcore_snapshot_view(bottom);
    const struct wsap_vtcore_view *l = wsap_vtcore_snapshot_view(live);
    assert(l->scroll_offset == 0);
    assert(l->cursor.visible == b->cursor.visible);
    assert(l->cursor.pos.x == b->cursor.pos.x && l->cursor.pos.y == b->cursor.pos.y);
    for (int y = 0; y < b->size.y; y++) {
        char want[VIEW_TEXT_CAP], got[VIEW_TEXT_CAP], shown[VIEW_TEXT_CAP];
        tt_snapshot_row_text(bottom, y, want, sizeof(want));
        tt_snapshot_row_text(live, y, got, sizeof(got));
        tt_snapshot_row_text(view, y, shown, sizeof(shown));
        assert(!strcmp(got, want));
        assert(strcmp(shown, want) || !*want);
        struct wsap_vtcore_span bs = wsap_vtcore_snapshot_row_selection(bottom, y);
        struct wsap_vtcore_span ls = wsap_vtcore_snapshot_row_selection(live, y);
        assert(bs.begin == ls.begin && bs.end == ls.end);
    }
    wsap_vtcore_snapshot_free(bottom);
    wsap_vtcore_snapshot_free(live);
    wsap_vtcore_snapshot_free(view);
    wsap_vtcore_free(t);
}

static void feed_colored_words(struct wsap_vtcore *t, int *word_id, int count)
{
    char buf[64];
    for (int i = 0; i < count; i++, (*word_id)++) {
        int w = *word_id;
        int n = snprintf(buf, sizeof(buf), "\033[38;2;%d;%d;%dmword%d ",
                         w & 255, (w >> 3) & 255, 9, w);
        assert(wsap_vtcore_feed(t, buf, (size_t)n, 0));
    }
}

static void growing_colored_line_page_scroll_matches_fresh(void)
{
    struct wsap_vtcore *t = small_history_term(80, 24, 1000);
    struct wsap_vtcore_snapshot *reused = wsap_vtcore_snapshot_new();
    struct wsap_vtcore_snapshot *fresh = wsap_vtcore_snapshot_new();
    assert(reused && fresh);

    int word_id = 0;
    assert(wsap_vtcore_feed(t, "\xc3\xa9", 2, 0));
    feed_colored_words(t, &word_id, 1000);
    wsap_vtcore_scroll(t, 72);
    assert(wsap_vtcore_snapshot_update(reused, t));

    feed_colored_words(t, &word_id, 2000);
    /* Reuse freed heap chunks so runs without ASan or MALLOC_PERTURB_ do not
     * silently read intact stale bytes from the freed style-run buffer. */
    void *churn[16];
    for (size_t i = 0; i < 16; i++) {
        size_t sz = 1024u << (i / 2);
        churn[i] = malloc(sz);
        assert(churn[i]);
        memset(churn[i], 0x5a, sz);
    }
    for (size_t i = 0; i < 16; i++)
        free(churn[i]);
    wsap_vtcore_scroll(t, -24);
    assert(wsap_vtcore_snapshot_update(reused, t));
    assert(wsap_vtcore_snapshot_update(fresh, t));

    for (int y = 0; y < 24; y++) {
        const struct wsap_vtcore_cell *a = wsap_vtcore_snapshot_row(reused, y);
        const struct wsap_vtcore_cell *b = wsap_vtcore_snapshot_row(fresh, y);
        assert(a && b);
        for (int x = 0; x < 80; x++) {
            assert(tt_same_cell_text(reused, a[x].text, fresh, b[x].text));
            assert(a[x].fg == b[x].fg && a[x].bg == b[x].bg);
            assert(a[x].attrs == b[x].attrs && a[x].width == b[x].width);
        }
    }

    wsap_vtcore_snapshot_free(fresh);
    wsap_vtcore_snapshot_free(reused);
    wsap_vtcore_free(t);
}

static void two_resizes_between_snapshots_match_fresh(void)
{
    struct wsap_vtcore *t = small_history_term(24, 6, 100);
    struct wsap_vtcore_snapshot *reused = wsap_vtcore_snapshot_new();
    struct wsap_vtcore_snapshot *fresh = wsap_vtcore_snapshot_new();
    assert(reused && fresh);

    char buf[64];
    for (int i = 1; i <= 9; i++) {
        snprintf(buf, sizeof(buf), "old line %d\r\n", i);
        tt_puts(t, buf);
    }
    wsap_vtcore_scroll(t, 4);
    assert(wsap_vtcore_snapshot_update(reused, t));

    assert(tt_resize(t, 24, 8));
    tt_puts(t, "\033[H\033[J");
    for (int i = 1; i <= 8; i++) {
        snprintf(buf, sizeof(buf), "NEW line %d\r\n", i);
        tt_puts(t, buf);
    }
    assert(tt_resize(t, 24, 6));
    assert(wsap_vtcore_snapshot_update(reused, t));
    assert(wsap_vtcore_snapshot_update(fresh, t));

    for (int y = 0; y < 6; y++) {
        char got[VIEW_TEXT_CAP], want[VIEW_TEXT_CAP];
        tt_snapshot_row_text(reused, y, got, sizeof(got));
        tt_snapshot_row_text(fresh, y, want, sizeof(want));
        assert(!strcmp(got, want));
        assert(wsap_vtcore_snapshot_row_key(reused, y) ==
               wsap_vtcore_snapshot_row_key(fresh, y));
    }

    wsap_vtcore_snapshot_free(fresh);
    wsap_vtcore_snapshot_free(reused);
    wsap_vtcore_free(t);
}

static void feed_mode(struct wsap_vtcore *t, const char *s, size_t len, bool bytewise)
{
    if (!bytewise) {
        assert(wsap_vtcore_feed(t, s, len, 0));
        return;
    }
    for (size_t i = 0; i < len; i++)
        assert(wsap_vtcore_feed(t, s + i, 1, 0));
}

static void scroll_after_anchor_eviction_matches_bytewise(void)
{
    static char burst[8192];
    size_t burst_len = 0;
    for (int i = 0; i < 200; i++) {
        int n = snprintf(burst + burst_len, sizeof(burst) - burst_len, "more %d\r\n", i);
        assert(n > 0 && burst_len + (size_t)n < sizeof(burst));
        burst_len += (size_t)n;
    }

    int after_burst[2], after_step[2];
    for (int mode = 0; mode < 2; mode++) {
        struct wsap_vtcore *t = small_history_term(1, 1, 100);
        char line[32];
        for (int i = 0; i < 101; i++) {
            int n = snprintf(line, sizeof(line), "line %d\r\n", i);
            feed_mode(t, line, (size_t)n, mode == 1);
        }
        wsap_vtcore_scroll(t, 2);
        feed_mode(t, burst, burst_len, mode == 1);
        after_burst[mode] = wsap_vtcore_scrollback(t).offset;
        wsap_vtcore_scroll(t, -1);
        after_step[mode] = wsap_vtcore_scrollback(t).offset;
        wsap_vtcore_free(t);
    }

    assert(after_burst[0] == after_burst[1]);
    assert(after_step[0] == after_burst[0] - 1);
    assert(after_step[0] == after_step[1]);
}

int main(void)
{
    live_snapshot_ignores_the_view_offset();
    view_dynamic_sizing();
    snapshots_keep_history_totals();
    rewrapped_history_counts();
    wide_glyph_at_row_end();
    open_line_crosses_view_boundary();
    row_keys_differ_between_terminals();
    row_keys_follow_scrolled_content();
    snapshots_agree_after_prefix_eviction();
    wrapped_anchor_survives_resize();
    wide_anchor_survives_resize();
    snapshots_agree_after_eviction_and_rewrap();
    growing_colored_line_page_scroll_matches_fresh();
    two_resizes_between_snapshots_match_fresh();
    scroll_after_anchor_eviction_matches_bytewise();
    view_holds_text_while_output_arrives();
    view_at_the_top_keeps_the_oldest_text();
    view_survives_output_larger_than_history();
    view_survives_eviction_of_a_wrapped_line();
    view_keeps_anchor_on_resize();
    view_follows_the_alternate_screen();
    view_offset_has_one_owner();
    view_scrolls_a_line_that_needs_several_parts();
    view_rows_report_soft_wraps();
    view_returns_to_bottom_on_erase();
    printf("PASS: scrollback view tests\n");
    return 0;
}
