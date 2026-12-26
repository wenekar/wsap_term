/* Fail allocation N of one workload, for every N, once and from N onward.
 * A failure can lose output. It must not crash, leak, or break the terminal:
 * once memory returns, the terminal must work like a new one.
 */
#include "wsap_vtcore/wsap_vtcore.h"

#include <assert.h>
#if defined(__GLIBC__) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
#if defined(__has_feature)
#if !__has_feature(address_sanitizer) && !__has_feature(thread_sanitizer) && \
    !__has_feature(memory_sanitizer)
#define TEST_USE_MALLOPT 1
#endif
#else
#define TEST_USE_MALLOPT 1
#endif
#endif
#ifdef TEST_USE_MALLOPT
#include <malloc.h>
#endif
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* More than the core keeps in one cluster. */
enum { CLUSTER_CAP = 32 };

/* The linker renames each allocator call to a wrapper in this file.
 * The compiler cannot see that rename, so it must not cache these values.
 * LTO for aarch64 otherwise reads stale state. */
static volatile long alloc_seen;
static volatile long fail_at = -1;
static volatile bool fail_rest;
static volatile bool failed;
static volatile long live_blocks;

static bool should_fail(void)
{
    if (fail_at < 0)
        return false;
    long n = alloc_seen++;
    if (n == fail_at || (fail_rest && n > fail_at)) {
        failed = true;
        return true;
    }
    return false;
}

void *__real_malloc(size_t size);
void *__wrap_malloc(size_t size)
{
    void *p = should_fail() ? NULL : __real_malloc(size);
    live_blocks += p != NULL;
    return p;
}

void *__real_calloc(size_t n, size_t size);
void *__wrap_calloc(size_t n, size_t size)
{
    void *p = should_fail() ? NULL : __real_calloc(n, size);
    live_blocks += p != NULL;
    return p;
}

void *__real_realloc(void *p, size_t size);
void *__wrap_realloc(void *p, size_t size)
{
    if (should_fail())
        return NULL;
    void *q = __real_realloc(p, size);
    /* realloc(p, 0) can free p and return NULL. */
    live_blocks += (q != NULL) - (p != NULL);
    if (!q && size)
        live_blocks += p != NULL;
    return q;
}

void __real_free(void *p);
void __wrap_free(void *p)
{
    live_blocks -= p != NULL;
    __real_free(p);
}

static void on_reply(void *ud, const char *bytes, size_t len) { (void)ud; (void)bytes; (void)len; }
static void on_title(void *ud, const char *title) { (void)ud; (void)title; }
static void on_clipboard(void *ud, const char *sel, const char *data, size_t len)
{
    (void)ud; (void)sel; (void)data; (void)len;
}
static void on_notify(void *ud, const char *title, const char *body) { (void)ud; (void)title; (void)body; }
static void on_bell(void *ud) { (void)ud; }
static void on_trace(void *ud, const char *line) { (void)ud; (void)line; }

static const struct wsap_vtcore_callbacks callbacks = {
    .reply = on_reply, .title = on_title, .clipboard = on_clipboard,
    .notify = on_notify, .bell = on_bell, .trace = on_trace,
};

static const char *const inputs[] = {
    "hello \xe4\xb8\xad\xe6\x96\x87 e\xcc\x81 \xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd\r\n",
    "\033[1;31;48;2;1;2;3mred\033[m \033[4:3;58;5;9mcurl\033[m\r\n",
    "\033]8;;https://example.test/\033\\link\033]8;;\033\\ text\r\n",
    "\033]0;title\007\033]7;file://host/tmp/dir\007\033]22;pointer\007",
    "\033[22t\033]2;next\007\033[22;2t\033[23t\033[22t",
    "\033]52;c;aGVsbG8=\007\033]777;notify;head;body\033\\\a",
    "\033[6n\033[c\033[>c\033P$qm\033\\\033P+q544e\033\\\033[?2026$p",
    "\033]4;1;rgb:12/34/56\007\033]10;?\007\033]104;1\007",
    "\033[?1049h\033[2Jalt \xe2\x9d\xa4\xef\xb8\x8f\033[?1049l",
    "a long line that wraps across several rows of the screen \xe4\xb8\xad\r\n",
    "1\r\n2\r\n3\r\n4\r\n5\r\n6\r\n7\r\n8 e\xcc\x81\xcc\x82\r\n9\r\n",
    "\033[2;5r\033[5;1H\n\n\n\033[r\033[4hins\033[4l\033[3@\033[2P\033[2L\033[2M",
    "\033[3g\033H\tA\tB\033#8\033[H\033[2J",
    "\033[?1049h\033[?1000;1006hX\033[?1049l\033[?1000;1006l",
    "\033]133;A\007prompt\033]133;B\007cmd\033]133;C\007out\r\n\033]133;D;0\007",
    "\033#6DW\r\n\033#3DHT\r\n\033#4DHB\r\n",
};

/* Generated inputs. main() builds them before any failure. */
static char lines[96 * 1024], long_osc[10 * 1024], clusters[16 * 1024], long_line[3200];
static size_t lines_len, long_osc_len, clusters_len, long_line_len;
/* One logical line longer than a 64 KiB history page. */
static char huge_line[100 * 1024];
static char crlf_lines[8 * 1024];
static size_t crlf_lines_len;
/* A base64 clipboard payload that needs the heap decode buffer. */
static char clipboard[7 + 6000 + 1];
static size_t clipboard_len;
/* A history longer than the part ring, for exact-row cache regrowth. */
static char history_head[3200];
static char history_lines[900 * 1024];
static size_t history_lines_len;
static char history_growth[12 * 1024];
static size_t history_growth_len;

static void build_large_inputs(void)
{
    for (int i = 0; i < 2500; i++)
        lines_len += (size_t)snprintf(lines + lines_len, sizeof(lines) - lines_len,
                                      "line %d of a bulk ascii stream\n", i);
    long_osc_len = (size_t)snprintf(long_osc, sizeof(long_osc), "\033]2;");
    for (; long_osc_len < sizeof(long_osc) - 2; long_osc_len++)
        long_osc[long_osc_len] = (char)('a' + long_osc_len % 26);
    long_osc[long_osc_len++] = '\a';
    /* Distinct clusters fill the grapheme store; scrolled-off rows free them. */
    for (int i = 0; i < 600; i++) {
        unsigned mark = 0x300 + (unsigned)i % 0x70;
        clusters_len += (size_t)snprintf(clusters + clusters_len, sizeof(clusters) - clusters_len,
                                         "%c\xcc%c\xcd%c%s", 'a' + i % 26, 0x80 + (int)(mark % 0x40),
                                         0x80 + i / 26 % 0x30, i % 40 == 39 ? "\r\n" : "");
    }
    while (long_line_len < sizeof(long_line) - 2)
        long_line[long_line_len++] = 'w';
    long_line[long_line_len++] = '\r';
    long_line[long_line_len++] = '\n';
    for (int i = 0; crlf_lines_len < sizeof(crlf_lines) - 64; i++)
        crlf_lines_len += (size_t)snprintf(crlf_lines + crlf_lines_len,
                                           sizeof(crlf_lines) - crlf_lines_len,
                                           "crlf line %d of a tty stream\r\n", i);
    clipboard_len = (size_t)snprintf(clipboard, sizeof(clipboard), "\033]52;c;");
    for (; clipboard_len < sizeof(clipboard) - 1; clipboard_len++)
        clipboard[clipboard_len] = 'A';
    clipboard[clipboard_len++] = '\a';
    memset(huge_line, 'h', sizeof(huge_line) - 2);
    memcpy(huge_line + sizeof(huge_line) - 2, "\r\n", 2);
    memset(history_head, 'h', 3000);
    memcpy(history_head + 3000, "\r\n", 2);
    for (int i = 0; i < 65000; i++)
        history_lines_len += (size_t)snprintf(history_lines + history_lines_len,
                                              sizeof(history_lines) - history_lines_len,
                                              "h%d\r\n", i);
    for (int i = 0; i < 1200; i++)
        history_growth_len += (size_t)snprintf(history_growth + history_growth_len,
                                               sizeof(history_growth) - history_growth_len,
                                               "g%d\r\n", i);
}

static void feed(struct wsap_vtcore *t, const char *s)
{
    size_t len = strlen(s);
    /* Split each input once, so chunk boundaries fall inside sequences. */
    size_t half = len / 2;
    (void)wsap_vtcore_feed(t, s, half, 0);
    (void)wsap_vtcore_feed(t, s + half, len - half, 0);
}

static void use_text(char *text)
{
    wsap_vtcore_text_free(text);
}

static void small_workload(struct wsap_vtcore *t, struct wsap_vtcore_snapshot *s)
{
    for (size_t i = 0; i < sizeof(inputs) / sizeof(inputs[0]); i++) {
        feed(t, inputs[i]);
        if (i % 4 == 3)
            (void)wsap_vtcore_snapshot_update(s, t);
    }
    feed(t, "\033[20h");
    (void)wsap_vtcore_feed(t, lines, 4096, 0);
    feed(t, "\033[20l");
    (void)wsap_vtcore_feed(t, crlf_lines, crlf_lines_len, 0);
    (void)wsap_vtcore_resize(t, (struct wsap_vtcore_vector2i){ .x = 24, .y = 4 });
    (void)wsap_vtcore_snapshot_update(s, t);
    (void)wsap_vtcore_resize(t, (struct wsap_vtcore_vector2i){ .x = 7, .y = 9 });
    feed(t, inputs[0]);
    (void)wsap_vtcore_resize(t, (struct wsap_vtcore_vector2i){ .x = 16, .y = 6 });

    wsap_vtcore_scroll(t, 3);
    (void)wsap_vtcore_snapshot_update(s, t);
    (void)wsap_vtcore_select_start(t, (struct wsap_vtcore_vector2i){ .x = 1, .y = 0 }, false,
                                   WSAP_VTCORE_SELECT_WORD);
    (void)wsap_vtcore_select_extend(t, (struct wsap_vtcore_vector2i){ .x = 5, .y = 3 }, true);
    (void)wsap_vtcore_snapshot_update(s, t);
    use_text(wsap_vtcore_selection_text(t));
    wsap_vtcore_scroll_to(t, 0);
    for (int y = 0; y < 6; y++) {
        use_text(wsap_vtcore_link_at(t, (struct wsap_vtcore_vector2i){ .x = 1, .y = y }));
        (void)wsap_vtcore_snapshot_row_size(s, y);
        int prompt_row;
        (void)wsap_vtcore_find_prompt(t, y, 1, &prompt_row);
        struct wsap_vtcore_command cmd;
        (void)wsap_vtcore_command_at(t, y, &cmd);
    }
    use_text(wsap_vtcore_cwd(t));
    use_text(wsap_vtcore_pointer_shape(t));
    use_text(wsap_vtcore_history_text(t, 20));

    (void)wsap_vtcore_set_scrollback_limit(t, 3);
    (void)wsap_vtcore_set_scrollback_limit(t, 40);
    struct wsap_vtcore_theme theme;
    wsap_vtcore_theme_high_contrast(&theme);
    wsap_vtcore_set_theme(t, &theme);
    feed(t, inputs[1]);
    (void)wsap_vtcore_snapshot_update(s, t);
    wsap_vtcore_select_clear(t);
}

/* Sizes past the stack buffers: over 256 rows, over 512 columns. */
static void large_workload(struct wsap_vtcore *t, struct wsap_vtcore_snapshot *s)
{
    (void)wsap_vtcore_feed(t, lines, lines_len, WSAP_VTCORE_FEED_ONLCR);
    (void)wsap_vtcore_snapshot_update(s, t);
    (void)wsap_vtcore_feed(t, long_osc, long_osc_len, 0);
    feed(t, "\033P+Q544e;31\033\\\033P+q544e\033\\");
    (void)wsap_vtcore_feed(t, clusters, clusters_len, 0);
    (void)wsap_vtcore_feed(t, lines, lines_len / 2, WSAP_VTCORE_FEED_ONLCR);
    (void)wsap_vtcore_feed(t, long_line, long_line_len, 0);
    (void)wsap_vtcore_feed(t, huge_line, sizeof(huge_line), 0);
    (void)wsap_vtcore_feed(t, clipboard, clipboard_len, 0);
    (void)wsap_vtcore_feed(t, clusters, clusters_len, 0);
    (void)wsap_vtcore_snapshot_update(s, t);
    feed(t, "\r\nscroll\r\nrows\r\n");
    (void)wsap_vtcore_snapshot_update(s, t);

    (void)wsap_vtcore_resize(t, (struct wsap_vtcore_vector2i){ .x = 7, .y = 9 });
    wsap_vtcore_scroll(t, 500);
    (void)wsap_vtcore_snapshot_update(s, t);
    wsap_vtcore_scroll_to(t, 0);
    (void)wsap_vtcore_resize(t, (struct wsap_vtcore_vector2i){ .x = 540, .y = 265 });
    (void)wsap_vtcore_resize(t, (struct wsap_vtcore_vector2i){ .x = 520, .y = 260 });
    (void)wsap_vtcore_snapshot_update(s, t);
    for (int y = 0; y < 260; y++)
        (void)wsap_vtcore_snapshot_row_size(s, y);

    (void)wsap_vtcore_select_start(t, (struct wsap_vtcore_vector2i){ 0 }, false, WSAP_VTCORE_SELECT_WORD);
    (void)wsap_vtcore_select_extend(t, (struct wsap_vtcore_vector2i){ .x = 519, .y = 259 }, true);
    use_text(wsap_vtcore_selection_text(t));
    use_text(wsap_vtcore_history_text(t, 400));
    (void)wsap_vtcore_set_scrollback_limit(t, WSAP_VTCORE_SCROLLBACK_MAX);
    (void)wsap_vtcore_set_scrollback_limit(t, 60);
    feed(t, "\033[2;259r\033[259;1H\n\n\n\033[r\033[5M\033[5L");
    (void)wsap_vtcore_snapshot_update(s, t);

    /* Move the ring start by 20 rows. Then scroll rows 2 to 259. The region
     * has 258 rows. It is larger than the 256-row stack buffer. Its end
     * crosses the ring end. */
    feed(t, "\033[260;1H");
    for (int i = 0; i < 20; i++)
        feed(t, "\n");
    feed(t, "\033[2;259r\033[100S\033[100T\033[r");
    /* A wide line with two rows in history and two on the screen. */
    feed(t, "\033[259;1H\xe4\xb8\xad");
    (void)wsap_vtcore_feed(t, long_line, 2000, 0);
    (void)wsap_vtcore_select_start(t, (struct wsap_vtcore_vector2i){ .x = 5, .y = 259 }, false,
                                   WSAP_VTCORE_SELECT_CELL);
    (void)wsap_vtcore_select_extend(t, (struct wsap_vtcore_vector2i){ .x = 9, .y = 259 }, true);
    use_text(wsap_vtcore_selection_text(t));
    (void)wsap_vtcore_snapshot_update(s, t);
}

/* The exact-row cache is allocated for a line of 375 rows. More lines then
 * grow the part ring above 65536 parts. */
static void history_workload(struct wsap_vtcore *t, struct wsap_vtcore_snapshot *s)
{
    (void)wsap_vtcore_feed(t, history_head, 3002, 0);
    (void)wsap_vtcore_feed(t, history_lines, history_lines_len, 0);
    wsap_vtcore_scroll(t, WSAP_VTCORE_SCROLLBACK_MAX);
    (void)wsap_vtcore_snapshot_update(s, t);
    (void)wsap_vtcore_feed(t, history_growth, history_growth_len, 0);
    wsap_vtcore_scroll_to(t, 0);
    (void)wsap_vtcore_snapshot_update(s, t);
}

struct workload {
    const char *name;
    struct wsap_vtcore_options options;
    void (*run)(struct wsap_vtcore *t, struct wsap_vtcore_snapshot *s);
};

static const struct workload workloads[] = {
    { "small", { .size = { .x = 16, .y = 6 }, .scrollback = 40, .callbacks = callbacks },
      small_workload },
    { "large", { .size = { .x = 520, .y = 260 }, .scrollback = 60, .callbacks = callbacks },
      large_workload },
    { "history", { .size = { .x = 8, .y = 4 }, .scrollback = 70000, .callbacks = callbacks },
      history_workload },
};

static void check_and_compare_screen(const struct wsap_vtcore_snapshot *a,
                                     const struct wsap_vtcore_snapshot *b, long n)
{
    const struct wsap_vtcore_view *va = wsap_vtcore_snapshot_view(a);
    const struct wsap_vtcore_view *vb = wsap_vtcore_snapshot_view(b);
    assert(va && va->palette && va->size.x > 0 && va->size.y > 0);
    bool same = va->size.x == vb->size.x && va->size.y == vb->size.y &&
                va->cursor.pos.x == vb->cursor.pos.x && va->cursor.pos.y == vb->cursor.pos.y;
    bool same_palette = same && !memcmp(va->palette, vb->palette,
                                        WSAP_VTCORE_PALETTE_SIZE * sizeof(va->palette[0]));
    for (int y = 0; same && y < va->size.y; y++) {
        const struct wsap_vtcore_cell *ra = wsap_vtcore_snapshot_row(a, y);
        const struct wsap_vtcore_cell *rb = wsap_vtcore_snapshot_row(b, y);
        assert(ra && rb);
        if (same_palette && !memcmp(ra, rb, (size_t)va->size.x * sizeof(*ra))) {
            uint32_t slow = 0;
            for (int x = 0; x < va->size.x; x++)
                slow |= (ra[x].text & WSAP_VTCORE_TEXT_CLUSTER) | (uint32_t)(ra[x].width > 2);
            if (!slow)
                continue;
        }
        for (int x = 0; same && x < va->size.x; x++) {
            assert(ra[x].width <= 2);
            bool text_same;
            if ((ra[x].text | rb[x].text) & WSAP_VTCORE_TEXT_CLUSTER) {
                uint32_t ca[CLUSTER_CAP], cb[CLUSTER_CAP];
                int na = wsap_vtcore_snapshot_cluster(a, ra[x].text, ca, CLUSTER_CAP);
                int nb = wsap_vtcore_snapshot_cluster(b, rb[x].text, cb, CLUSTER_CAP);
                assert(na >= 1 && na <= CLUSTER_CAP);
                text_same = na == nb && !memcmp(ca, cb, (size_t)na * sizeof(*ca));
            } else {
                text_same = ra[x].text == rb[x].text;
            }
            same = text_same &&
                   wsap_vtcore_view_color(va, ra[x].fg) == wsap_vtcore_view_color(vb, rb[x].fg) &&
                   wsap_vtcore_view_color(va, ra[x].bg) == wsap_vtcore_view_color(vb, rb[x].bg) &&
                   ra[x].attrs == rb[x].attrs && ra[x].width == rb[x].width;
            if (!same)
                fprintf(stderr, "allocation %ld: cell %d,%d differs after recovery\n", n, x, y);
        }
    }
    assert(same);
}

static const char recovery[] =
    "\033cOK \xe4\xb8\xad e\xcc\x81\r\n\033[1;32mgreen\033[m\033]8;;x:y\033\\L\033]8;;\033\\";

/* Returns true when the workload reached allocation fail_at. */
static bool run(const struct workload *w, const struct wsap_vtcore_snapshot *fs, long n, bool rest)
{
    const struct wsap_vtcore_options options = w->options;
    long live = live_blocks;
    alloc_seen = 0;
    fail_at = n;
    fail_rest = rest;
    failed = false;

    struct wsap_vtcore *t = wsap_vtcore_new(&options);
    struct wsap_vtcore_snapshot *s = wsap_vtcore_snapshot_new();
    if (t && s)
        w->run(t, s);
    fail_at = -1;
    bool hit = failed;

    if (t && s) {
        /* Memory is back. The recovery input starts with a full reset (RIS). */
        struct wsap_vtcore_theme theme;
        wsap_vtcore_theme_high_contrast(&theme);
        wsap_vtcore_set_theme(t, &theme);
        wsap_vtcore_scroll_to(t, 0);
        assert(wsap_vtcore_resize(t, options.size));
        assert(wsap_vtcore_feed(t, recovery, sizeof(recovery) - 1, 0));
        assert(wsap_vtcore_snapshot_update(s, t));
        check_and_compare_screen(s, fs, n);

        char *link = wsap_vtcore_link_at(t, (struct wsap_vtcore_vector2i){ .x = 5, .y = 1 });
        assert(link && !strcmp(link, "x:y"));
        wsap_vtcore_text_free(link);
        assert(wsap_vtcore_select_start(t, (struct wsap_vtcore_vector2i){ 0 }, false,
                                        WSAP_VTCORE_SELECT_LINE));
        char *line = wsap_vtcore_selection_text(t);
        static const char first[] = "OK \xe4\xb8\xad e\xcc\x81";
        assert(line && !strncmp(line, first, sizeof(first) - 1));
        wsap_vtcore_text_free(line);
    }
    wsap_vtcore_snapshot_free(s);
    wsap_vtcore_free(t);
    if (live_blocks != live)
        fprintf(stderr, "%s allocation %ld%s: %ld blocks leaked\n", w->name, n,
                rest ? "+" : "", live_blocks - live);
    assert(live_blocks == live);
    return hit;
}

static long sweep(const struct workload *w, const struct wsap_vtcore_snapshot *fs, bool rest)
{
    long n = 0;
    while (run(w, fs, n, rest))
        n++;
    return n;
}

int main(void)
{
#ifdef TEST_USE_MALLOPT
    /* Retain large screen and snapshot slabs in the glibc heap across failure
     * sweeps to avoid hundreds of mmap/munmap page-fault cycles on the 520x260
     * workload. */
    mallopt(M_MMAP_THRESHOLD, 16 * 1024 * 1024);
    mallopt(M_TRIM_THRESHOLD, -1);
#endif
    build_large_inputs();
    for (size_t i = 0; i < sizeof(workloads) / sizeof(workloads[0]); i++) {
        const struct workload *w = &workloads[i];
        struct wsap_vtcore_options fresh_options = w->options;
        wsap_vtcore_theme_high_contrast(&fresh_options.theme);
        struct wsap_vtcore *fresh = wsap_vtcore_new(&fresh_options);
        struct wsap_vtcore_snapshot *fs = wsap_vtcore_snapshot_new();
        assert(fresh && fs);
        assert(wsap_vtcore_feed(fresh, recovery, sizeof(recovery) - 1, 0));
        assert(wsap_vtcore_snapshot_update(fs, fresh));

        assert(!run(w, fs, -1, false));
        long once = sweep(w, fs, false);
        long onward = sweep(w, fs, true);
        assert(once > 0 && once == onward);
        printf("%s: failed each of %ld allocations, once and from there onward\n",
               w->name, once);

        wsap_vtcore_snapshot_free(fs);
        wsap_vtcore_free(fresh);
    }
    return 0;
}
