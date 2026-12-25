#include "wsap_vtcore/wsap_vtcore.h"
#include "term_api.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t state;

static unsigned random_below(unsigned limit)
{
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return (unsigned)(state % limit);
}

static char *logical_text(struct wsap_vtcore *t)
{
    struct wsap_vtcore_vector2i size = wsap_vtcore_size(t);
    wsap_vtcore_scroll_to(t, wsap_vtcore_scrollback(t).total);
    wsap_vtcore_select_start(t, (struct wsap_vtcore_vector2i){ .x = 0, .y = 0 }, false, WSAP_VTCORE_SELECT_CELL);
    wsap_vtcore_scroll_to(t, 0);
    wsap_vtcore_select_extend(t, (struct wsap_vtcore_vector2i){ .x = size.x - 1, .y = size.y - 1 }, true);
    char *text = wsap_vtcore_selection_text(t);
    wsap_vtcore_select_clear(t);
    if (!text) return NULL;
    size_t out = 0;
    for (size_t i = 0; text[i]; i++) {
        if (text[i] == '\n') {
            while (out && text[out - 1] == ' ') out--;
        }
        text[out++] = text[i];
    }
    while (out && (text[out - 1] == '\n' || text[out - 1] == ' ')) out--;
    text[out] = 0;
    return text;
}

static uint32_t cell_at(struct wsap_vtcore *t, struct wsap_vtcore_snapshot *s, int x, int y)
{
    if (!wsap_vtcore_snapshot_update(s, t)) return 0;
    return wsap_vtcore_snapshot_row(s, y)[x].text;
}

static int saved_cursor_follows_history(struct wsap_vtcore_snapshot *s)
{
    static const struct { int cols, rows, grow_cols, grow_rows; } cases[] = {
        { 8, 3, 8, 5 },
        { 8, 3, 10, 5 },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        struct wsap_vtcore_options opt = {
            .size = { .x = cases[i].cols, .y = cases[i].rows }, .scrollback = 10,
        };
        struct wsap_vtcore *t = wsap_vtcore_new(&opt);
        if (!t) return 1;
        const char *text = "l1\r\nl2\r\nl3\r\nl4\r\nab\0337\033[1;1H";
        wsap_vtcore_feed(t, text, strlen(text), 0);
        struct wsap_vtcore_vector2i size = { .x = cases[i].grow_cols, .y = cases[i].grow_rows };
        if (!wsap_vtcore_resize(t, size)) return 1;
        wsap_vtcore_feed(t, "\0338X", 3, 0);
        struct wsap_vtcore_cursor c = wsap_vtcore_cursor(t);
        int y = c.pos.y;
        if (cell_at(t, s, 0, y) != 'a' || cell_at(t, s, 1, y) != 'b' ||
            cell_at(t, s, 2, y) != 'X') {
            fprintf(stderr, "case %zu: DECRC after a resize lost the saved row\n", i);
            return 1;
        }
        wsap_vtcore_free(t);
    }
    return 0;
}

static int narrow_resize_keeps_cursor_row(struct wsap_vtcore_snapshot *s)
{
    struct wsap_vtcore_options opt = { .size = { .x = 40, .y = 12 }, .scrollback = 5 };
    struct wsap_vtcore *t = wsap_vtcore_new(&opt);
    if (!t) return 1;
    for (int y = 0; y < 12; y++) {
        char line[64];
        memset(line, 'a' + y, 40);
        line[40] = 0;
        wsap_vtcore_feed(t, line, 40, 0);
    }
    wsap_vtcore_feed(t, "\033[1;1H", 6, 0);
    if (!wsap_vtcore_resize(t, (struct wsap_vtcore_vector2i){ .x = 1, .y = 12 })) return 1;
    struct wsap_vtcore_cursor c = wsap_vtcore_cursor(t);
    if (c.pos.x != 0 || c.pos.y != 0 || cell_at(t, s, 0, 0) != 'a') {
        fprintf(stderr, "narrow resize: cursor %d,%d, cell %x\n", c.pos.x, c.pos.y,
                cell_at(t, s, 0, 0));
        return 1;
    }
    wsap_vtcore_feed(t, "Z", 1, 0);
    if (cell_at(t, s, 0, 0) != 'Z') return 1;
    wsap_vtcore_free(t);
    return 0;
}

static int check_reflow_styles(struct wsap_vtcore *t, struct wsap_vtcore_snapshot *snap)
{
    if (!wsap_vtcore_snapshot_update(snap, t))
        return 1;
    int cols = tt_cols(t), rows = tt_rows(t);
    for (int y = 0; y < rows; y++) {
        const struct wsap_vtcore_cell *row = wsap_vtcore_snapshot_row(snap, y);
        for (int x = 0; x < cols; x++) {
            uint32_t cp = row[x].text;
            if (!row[x].width || cp == ' ')
                continue;
            if (cp & WSAP_VTCORE_TEXT_CLUSTER) {
                uint32_t cps[2];
                if (wsap_vtcore_snapshot_cluster(snap, cp, cps, 2) != 2 ||
                    cps[0] != 'e' || cps[1] != 0x301)
                    return 1;
                cp = cps[0];
            }
            uint16_t attr = 0;
            if (cp == 'A' || cp == 0x4e2d || cp == 'e')
                attr = WSAP_VTCORE_ATTR_BOLD;
            else if (cp == 'B' || cp == 0x1f98a || cp == 'X')
                attr = WSAP_VTCORE_ATTR_ITALIC;
            if ((row[x].attrs & (WSAP_VTCORE_ATTR_BOLD | WSAP_VTCORE_ATTR_ITALIC)) != attr)
                return 1;
        }
    }
    return 0;
}

/* Cross history pages in both directions. The prefix holds an OSC 133
 * prompt and the cuts fall inside color runs, including at width one. */
static int reflow_styled_line(struct wsap_vtcore_snapshot *snap)
{
    static const char text[] = "A中e\xcc\x81" "B🦊X9";
    static const char styled[] = "\033[1;31mA中e\xcc\x81\033[0;3;32mB🦊X\033[0m9";
    enum { repeats = 4096, len = sizeof(text) - 1 };
    struct wsap_vtcore *t = tt_new(67, 5);
    static const char tail[] = "\n1\n2\n3\n4\n5";
    char *expected = malloc(repeats * len + sizeof tail);
    if (!t || !expected)
        return 1;
    tt_puts(t, "\033]133;A\007");
    for (int i = 0; i < repeats; i++) {
        tt_write(t, styled, sizeof(styled) - 1);
        memcpy(expected + i * len, text, len);
    }
    tt_puts(t, "\033]133;D;7\007");
    expected[repeats * len] = 0;
    static const int sizes[][2] = {
        {67, 6}, {71, 6}, {71, 260}, {71, 3}, {1, 4}, {1, 12}, {43, 5}, {80, 11}, {67, 5},
    };
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        int cols = sizes[i][0], rows = sizes[i][1];
        if (!tt_resize(t, cols, rows))
            return 1;
        char *actual = logical_text(t);
        if (!actual || strcmp(expected, actual)) {
            fprintf(stderr, "styled line changed at %dx%d\n", cols, rows);
            return 1;
        }
        wsap_vtcore_text_free(actual);
        struct wsap_vtcore_command cmd;
        if (!wsap_vtcore_command_at(t, 0, &cmd) || cmd.prompt != -tt_history(t) ||
            !cmd.finished || !cmd.has_exit_status || cmd.exit_status != 7) {
            fprintf(stderr, "prompt changed at %dx%d\n", cols, rows);
            return 1;
        }
        for (int view = 0; view <= 1; view++) {
            wsap_vtcore_scroll_to(t, view * rows);
            if (check_reflow_styles(t, snap)) {
                fprintf(stderr, "styles changed at %dx%d, scroll offset %d\n", cols, rows, view * rows);
                return 1;
            }
        }
        wsap_vtcore_scroll_to(t, 0);
    }
    /* The entire line is now in history. Growing the screen reopens a
     * closed part and moves only the requested tail back to the screen. */
    tt_puts(t, "\r\n1\r\n2\r\n3\r\n4\r\n5");
    memcpy(expected + repeats * len, tail, sizeof tail);
    if (!tt_resize(t, 43, 5) || !tt_resize(t, 43, 200) || check_reflow_styles(t, snap))
        return 1;
    char *actual = logical_text(t);
    if (!actual || strcmp(expected, actual)) {
        fprintf(stderr, "reopening a closed styled line changed its text\n");
        return 1;
    }
    wsap_vtcore_text_free(actual);
    free(expected);
    wsap_vtcore_free(t);
    return 0;
}

static int one_column_anchors(void)
{
    struct wsap_vtcore *t = tt_new(4, 2);
    if (!t)
        return 1;
    tt_puts(t, "一二三\033]133;A\007四五六七八九十\033]133;D;9\007");
    wsap_vtcore_scroll_to(t, 1);
    wsap_vtcore_select_start(t, (struct wsap_vtcore_vector2i){0, 0}, false, WSAP_VTCORE_SELECT_CELL);
    wsap_vtcore_scroll_to(t, 0);
    wsap_vtcore_select_extend(t, (struct wsap_vtcore_vector2i){3, 0}, true);
    static const int sizes[][2] = {{1, 2}, {1, 8}, {4, 2}, {5, 2}};
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        int cols = sizes[i][0], rows = sizes[i][1];
        if (!tt_resize(t, cols, rows))
            return 1;
        char *selected = wsap_vtcore_selection_text(t);
        struct wsap_vtcore_command cmd;
        if (!selected || strcmp(selected, "五六七八") ||
            !wsap_vtcore_command_at(t, 0, &cmd) || !cmd.has_exit_status || cmd.exit_status != 9 ||
            cmd.prompt + tt_history(t) != (cols == 1 ? 2 : 1)) {
            fprintf(stderr, "wide selection or prompt moved at %dx%d\n", cols, rows);
            return 1;
        }
        wsap_vtcore_text_free(selected);
    }
    wsap_vtcore_free(t);
    return 0;
}

static int prompt_redraw_marks_preserve_rows(void)
{
    static const char first[] =
        "\033]133;A\033\\$ ls\r\n\033]133;C\033\\file\r\n\033]133;D;0\033\\";
    static const struct {
        const char *name;
        bool has_first;
        const char *body;
        int rows;
    } cases[] = {
        { "no marks, two-line prompt", false,
          "$ ls\r\nfile\r\nuser@host:/usr/share/doc/some/long/directory/name (main)\r\n$ ", 8 },
        { "A;redraw=0, two-line prompt", true,
          "\033]133;A;redraw=0\033\\user@host:/usr/share/doc/some/long/directory/name (main)\r\n$ ", 8 },
        { "A;redraw=last, two-line prompt", true,
          "\033]133;A;redraw=last\033\\user@host:/usr/share/doc/some/long/directory/name (main)\r\n$ ", 8 },
        { "A then A;k=s on second line", true,
          "\033]133;A\033\\user@host:/usr/share/doc/some/long/directory/name (main)\r\n"
          "\033]133;A;k=s\033\\$ ", 8 },
        { "multi-line command with A;k=s", true,
          "\033]133;A\033\\$ for i in one two three four five six seven eight; do\r\n"
          "\033]133;A;k=s\033\\> echo", 8 },
        { "A only, output of a running command", false,
          "\033]133;A\033\\$ cat file\r\n"
          "user@host:/usr/share/doc/some/long/directory/name (main)\r\n", 8 },
        { "A only, prompt scrolled off screen", false,
          "\033]133;A\033\\$ seq 5\r\n"
          "user@host:/usr/share/doc/some/long/directory/name (main)\r\n"
          "line two of long output exceeding thirty columns easily\r\n"
          "line three of long output exceeding thirty columns too\r\n"
          "line four of long output exceeding thirty columns here\r\n", 4 },
        { "A and C, output of a running command", false,
          "\033]133;A\033\\$ cat file\r\n\033]133;C\033\\"
          "user@host:/usr/share/doc/some/long/directory/name (main)\r\n", 8 },
    };
    int failed = 0;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        struct wsap_vtcore_options opt = {
            .size = { .x = 60, .y = cases[i].rows },
            .scrollback = 100,
        };
        struct wsap_vtcore *t = wsap_vtcore_new(&opt);
        if (!t)
            return 1;
        if (cases[i].has_first)
            wsap_vtcore_feed(t, first, sizeof(first) - 1, 0);
        wsap_vtcore_feed(t, cases[i].body, strlen(cases[i].body), 0);
        char *before = logical_text(t);
        if (!before) {
            wsap_vtcore_free(t);
            return 1;
        }
        if (!tt_resize(t, 30, cases[i].rows) || !tt_resize(t, 60, cases[i].rows)) {
            wsap_vtcore_text_free(before);
            wsap_vtcore_free(t);
            return 1;
        }
        char *after = logical_text(t);
        if (!after || strcmp(before, after)) {
            fprintf(stderr, "prompt redraw \"%s\": rows lost across 60->30->60 resize\n"
                    "before: <%s>\nafter:  <%s>\n",
                    cases[i].name, before, after ? after : "(null)");
            failed = 1;
        }
        wsap_vtcore_text_free(after);
        wsap_vtcore_text_free(before);
        wsap_vtcore_free(t);
    }
    return failed;
}

static int fg_only_resize_matches_default(void)
{
    struct wsap_vtcore_options opt = { .size = { .x = 40, .y = 6 }, .scrollback = 1000 };
    struct wsap_vtcore *def = wsap_vtcore_new(&opt);
    struct wsap_vtcore *red = wsap_vtcore_new(&opt);
    if (!def || !red)
        return 1;

    tt_puts(red, "\033[31m");
    for (int i = 0; i < 12; i++) {
        char line[32];
        int n = snprintf(line, sizeof(line), "err %d\r\n", i);
        tt_write(def, line, (size_t)n);
        tt_write(red, line, (size_t)n);
    }
    tt_puts(red, "\033[m");

    int failed = 0;
    if (!tt_resize(def, 20, 6) || !tt_resize(red, 20, 6)) {
        failed = 1;
    } else {
        int hdef = wsap_vtcore_history_rows(def);
        int hred = wsap_vtcore_history_rows(red);
        char *tdef = logical_text(def);
        char *tred = logical_text(red);
        if (hdef != hred || !tdef || !tred || strcmp(tdef, tred)) {
            fprintf(stderr, "fg-only resize: history %d vs %d\ndef: <%s>\nred: <%s>\n",
                    hred, hdef, tdef ? tdef : "(null)", tred ? tred : "(null)");
            failed = 1;
        }
        wsap_vtcore_text_free(tdef);
        wsap_vtcore_text_free(tred);
    }
    wsap_vtcore_free(def);
    wsap_vtcore_free(red);

    def = wsap_vtcore_new(&opt);
    red = wsap_vtcore_new(&opt);
    if (!def || !red)
        return 1;
    for (int i = 0; i < 10; i++) {
        char line[48];
        int n = snprintf(line, sizeof(line), "err %d\033[K\r\n", i);
        tt_write(def, line, (size_t)n);
        n = snprintf(line, sizeof(line), "\033[31merr %d\033[K\r\n\033[m", i);
        tt_write(red, line, (size_t)n);
    }
    char *h_def = wsap_vtcore_history_text(def, 100);
    char *h_red = wsap_vtcore_history_text(red, 100);
    if (!h_def || !h_red || strcmp(h_def, h_red)) {
        fprintf(stderr, "fg-only EL history differs:\ndef: <%s>\nred: <%s>\n",
                h_def ? h_def : "(null)", h_red ? h_red : "(null)");
        failed = 1;
    }
    wsap_vtcore_text_free(h_def);
    wsap_vtcore_text_free(h_red);
    wsap_vtcore_free(def);
    wsap_vtcore_free(red);
    return failed;
}

int main(int argc, char **argv)
{
    struct wsap_vtcore_snapshot *snap = wsap_vtcore_snapshot_new();
    if (!snap || saved_cursor_follows_history(snap) || narrow_resize_keeps_cursor_row(snap) ||
        reflow_styled_line(snap) || one_column_anchors())
        return 1;
    int new_failed = prompt_redraw_marks_preserve_rows();
    new_failed |= fg_only_resize_matches_default();
    if (new_failed) {
        wsap_vtcore_snapshot_free(snap);
        return 1;
    }
    wsap_vtcore_snapshot_free(snap);

    int seeds = argc > 1 ? atoi(argv[1]) : 100;
    static const char *word[] = {
        "alpha", " x", "中", "日", "e\xcc\x81", "🦊", "👍", " beta", "123", "a",
    };
    for (int seed = 1; seed <= seeds; seed++) {
        state = 0x9e3779b97f4a7c15ull * (uint64_t)seed;
        struct wsap_vtcore_options opt = {
            .size = { .x = 40, .y = 12 },
            .scrollback = 4096,
        };
        struct wsap_vtcore *t = wsap_vtcore_new(&opt);
        if (!t) return 1;
        for (int line = 0; line < 16; line++) {
            int words = 1 + (int)random_below(4);
            for (int i = 0; i < words; i++) {
                const char *s = word[random_below(sizeof(word) / sizeof(word[0]))];
                wsap_vtcore_feed(t, s, strlen(s), 0);
            }
            if (line != 15) wsap_vtcore_feed(t, "\r\n", 2, 0);
        }
        char *before = logical_text(t);
        if (!before) return 1;
        for (int step = 0; step < 20; step++) {
            struct wsap_vtcore_vector2i size = {
                .x = 1 + (int)random_below(200),
                .y = 1 + (int)random_below(60),
            };
            if (!wsap_vtcore_resize(t, size)) return 1;
            char *after = logical_text(t);
            if (!after) return 1;
            if (strcmp(before, after)) {
                fprintf(stderr, "seed %d step %d resize %dx%d: logical text changed\n"
                        "before: <%s>\nafter:  <%s>\n",
                        seed, step, size.x, size.y, before, after);
                return 1;
            }
            free(after);
        }
        free(before);
        wsap_vtcore_free(t);
    }
    return 0;
}
