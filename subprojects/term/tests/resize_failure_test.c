#include "term_api.h"

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool fail_next_calloc;
static bool fail_reallocs;
static int fail_realloc_at;
static bool limit_resize;
static bool oversized_request;

void *__real_calloc(size_t n, size_t size);
void *__wrap_calloc(size_t n, size_t size)
{
    if (fail_next_calloc) {
        fail_next_calloc = false;
        return NULL;
    }
    return __real_calloc(n, size);
}

void *__real_realloc(void *p, size_t size);
void *__wrap_realloc(void *p, size_t size)
{
    if (limit_resize && size > 1024 * 1024) {
        oversized_request = true;
        return NULL;
    }
    if (fail_reallocs || (fail_realloc_at && --fail_realloc_at == 0))
        return NULL;
    return __real_realloc(p, size);
}

/* A 1 MiB line spans many history pages. Width and height changes should
 * only request buffers for the two grids and the rows that move. */
static void test_wrapped_resize_space(void)
{
    enum { bytes = 1024 * 1024 };
    char *input = malloc(bytes);
    struct wsap_vtcore *t = tt_new(120, 40);
    assert(input && t);
    for (size_t i = 0; i < bytes; i++)
        input[i] = (char)('a' + i % 26);
    tt_write(t, input, bytes);
    static const int sizes[][2] = {{120, 41}, {121, 41}, {80, 32}, {80, 50}, {120, 40}};
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        int cols = sizes[i][0], rows = sizes[i][1];
        int history = (bytes + cols - 1) / cols - rows;
        uint64_t epoch = wsap_vtcore_history_epoch(t);
        limit_resize = true;
        bool resized = tt_resize(t, cols, rows);
        limit_resize = false;
        assert(resized && !oversized_request);
        assert(tt_history(t) == history && wsap_vtcore_history_epoch(t) > epoch);
        assert(tt_cursor_y(t) == rows - 1);
        assert(tt_cursor_x(t) == (bytes % cols ? bytes % cols : cols - 1));
        char *prefix = wsap_vtcore_history_text(t, history);
        size_t split = (size_t)history * (size_t)cols;
        assert(prefix && strlen(prefix) == split && !memcmp(prefix, input, split));
        wsap_vtcore_text_free(prefix);
        struct wsap_vtcore_snapshot *snap = tt_snapshot_for(t);
        for (int y = 0; y < rows; y++) {
            const struct wsap_vtcore_cell *row = wsap_vtcore_snapshot_row(snap, y);
            assert(wsap_vtcore_snapshot_row_wrapped(snap, y) == (y + 1 < rows));
            for (int x = 0; x < cols && split < bytes; x++, split++)
                assert(row[x].text == (uint32_t)input[split]);
        }
        assert(split == bytes);
    }
    free(input);
    wsap_vtcore_free(t);
}

/* Growing the screen can reopen a line that was stored directly as text.
 * A failure to reserve its runs must leave the line and the cursor intact. */
static void test_reopen_failure(void)
{
    struct wsap_vtcore *t = tt_new(40, 2);
    assert(t);
    tt_puts(t, "\r\n\033[31mABCDEFGHIJKLMNOPQRSTUVWXYZ\033[m\r\nx\r\ny");
    assert(tt_resize(t, 8, 2));
    int history = tt_history(t);
    assert(history == 5);
    char *before = wsap_vtcore_history_text(t, history);
    assert(before);
    fail_reallocs = true;
    bool resized = tt_resize(t, 8, 3);
    fail_reallocs = false;
    assert(!resized);
    assert(tt_rows(t) == 2 && tt_history(t) == history);
    assert(tt_cursor_x(t) == 1 && tt_cursor_y(t) == 1);
    char *after = wsap_vtcore_history_text(t, history);
    assert(after && !strcmp(after, before));
    wsap_vtcore_text_free(after);
    assert(tt_resize(t, 8, 3));
    assert(tt_history(t) == 4 && tt_cell(t, 0, 0)->text == 'Y');
    assert(tt_cell(t, 1, 0)->text == 'Z' && tt_cell(t, 0, 2)->text == 'y');
    wsap_vtcore_text_free(before);
    wsap_vtcore_free(t);
}

/* The first history push can grow its run buffer after staging the rows.
 * Check each allocation in turn, regardless of how many the build needs. */
static void test_first_history_push(void)
{
    char input[120 * 40];
    memset(input, 'x', sizeof input);
    for (int n = 1; ; n++) {
        struct wsap_vtcore *t = tt_new(120, 40);
        assert(t);
        tt_write(t, input, sizeof input);
        fail_realloc_at = n;
        bool resized = tt_resize(t, 80, 40);
        bool rejected = fail_realloc_at == 0;
        fail_realloc_at = 0;
        assert(tt_history(t) == (resized ? 20 : 0));
        assert(tt_cols(t) == (resized ? 80 : 120));
        assert(tt_cursor_x(t) == tt_cols(t) - 1 && tt_cursor_y(t) == 39);
        wsap_vtcore_free(t);
        if (!rejected)
            break;
    }
}

static void test_history_limit_failure(void)
{
    struct wsap_vtcore *t = tt_new(10, 2);
    assert(t);
    for (int i = 0; i < 600; i++)
        tt_puts(t, "abc\r\n");
    wsap_vtcore_scroll_to(t, 10);
    tt_select(t, 0, 0, 2, 0);
    uint64_t first = wsap_vtcore_history_first_line(t);
    uint64_t epoch = wsap_vtcore_history_epoch(t);
    fail_next_calloc = true;
    assert(!wsap_vtcore_set_scrollback_limit(t, 10) && !fail_next_calloc);
    assert(tt_history(t) == 599 && tt_view_offset(t) == 10);
    assert(wsap_vtcore_history_first_line(t) == first);
    assert(wsap_vtcore_history_epoch(t) == epoch);
    char *text = wsap_vtcore_selection_text(t);
    assert(text && !strcmp(text, "abc"));
    wsap_vtcore_text_free(text);
    assert(wsap_vtcore_set_scrollback_limit(t, 10));
    assert(tt_history(t) == 10 && tt_view_offset(t) == 10);
    assert(wsap_vtcore_set_scrollback_limit(t, 0));
    epoch = wsap_vtcore_history_epoch(t);
    fail_next_calloc = true;
    assert(!wsap_vtcore_set_scrollback_limit(t, 10) && !fail_next_calloc);
    assert(wsap_vtcore_history_epoch(t) == epoch);
    tt_puts(t, "def\r\n");
    assert(tt_history(t) == 0);
    assert(wsap_vtcore_set_scrollback_limit(t, 10));
    tt_puts(t, "ghi\r\n");
    assert(tt_history(t) == 1);
    wsap_vtcore_free(t);
}

int main(void)
{
    test_wrapped_resize_space();
    test_reopen_failure();
    test_first_history_push();
    test_history_limit_failure();

    /* Empty rows have no runs to reserve. */
    struct wsap_vtcore *blank = tt_new(8, 4);
    assert(blank);
    tt_puts(blank, "\033[4;1H");
    fail_reallocs = true;
    assert(tt_resize(blank, 8, 2));
    fail_reallocs = false;
    assert(tt_history(blank) == 2 && tt_cursor_y(blank) == 1);
    wsap_vtcore_free(blank);

    struct wsap_vtcore *term = tt_new(10, 2);
    assert(term);
    tt_write(term, "abc", 3);

    fail_next_calloc = true;
    bool resized = tt_resize(term, 20, 2);
    assert(!fail_next_calloc);

    assert(!resized);
    assert(tt_cols(term) == 10);
    assert(tt_rows(term) == 2);
    assert(tt_cell(term, 0, 0)->text == 'a');
    assert(tt_cell(term, 2, 0)->text == 'c');

    tt_write(term, "\r12345678901", 12);
    assert(tt_cursor_x(term) == 1);
    assert(tt_cursor_y(term) == 1);
    assert(tt_cell(term, 0, 1)->text == '1');

    resized = tt_resize(term, 20, 2);
    assert(resized);
    assert(tt_cols(term) == 20);
    assert(tt_rows(term) == 2);
    assert(tt_cell(term, 0, 0)->text == '1');
    wsap_vtcore_free(term);

    term = tt_new(10, 3);
    assert(term);
    const char margins[] = "\033[?69h\033[1;5s\033[H";
    tt_write(term, margins, sizeof(margins) - 1);
    fail_next_calloc = true;
    resized = tt_resize(term, 20, 3);
    assert(!fail_next_calloc);

    assert(!resized);
    assert(tt_cols(term) == 10);
    tt_write(term, "abcdefg", 7);
    assert(tt_cell(term, 4, 0)->text == 'e');
    assert(tt_cell(term, 5, 0)->text != 'f');
    assert(tt_cell(term, 0, 1)->text == 'f');
    wsap_vtcore_free(term);

    term = tt_new(10, 2);
    assert(term);
    tt_write(term, "normal", 6);
    fail_next_calloc = true;
    tt_write(term, "\033[?1049h", 8);
    assert(!fail_next_calloc);

    assert(!wsap_vtcore_modes(term).alternate);
    assert(tt_cell(term, 0, 0)->text == 'n');
    assert(tt_cell(term, 5, 0)->text == 'l');
    tt_write(term, "\033[?1049l", 8);
    assert(tt_cell(term, 0, 0)->text == 'n');
    wsap_vtcore_free(term);

    term = tt_new(20, 40);
    assert(term);
    for (int i = 0; i < 40; i++) {
        char line[32];
        int n = snprintf(line, sizeof line, "row %02d 0123456789\r\n", i);
        tt_write(term, line, (size_t)n);
    }
    resized = tt_resize(term, 21, 40);
    assert(resized);
    int history = tt_history(term);
    char *before = wsap_vtcore_history_text(term, 1000);
    assert(before);

    fail_reallocs = true;
    resized = tt_resize(term, 10, 40);
    fail_reallocs = false;
    assert(!resized);
    assert(tt_cols(term) == 21);
    assert(tt_rows(term) == 40);
    assert(tt_history(term) == history);
    char *after = wsap_vtcore_history_text(term, 1000);
    assert(after && !strcmp(before, after));
    free(before);
    free(after);

    resized = tt_resize(term, 10, 40);
    assert(resized);
    assert(tt_cols(term) == 10);
    wsap_vtcore_free(term);

    term = tt_new(8, 4);
    assert(term);
    const char four_rows[] = "A\r\nB\r\nC\r\nD";
    tt_write(term, four_rows, sizeof four_rows - 1);
    assert(tt_cursor_y(term) == 3);
    assert(tt_history(term) == 0);

    fail_next_calloc = true;
    resized = tt_resize(term, 8, 2);
    assert(!fail_next_calloc);
    assert(!resized);
    assert(tt_cols(term) == 8 && tt_rows(term) == 4);
    assert(tt_cell(term, 0, 0)->text == 'A');
    assert(tt_cell(term, 0, 1)->text == 'B');
    assert(tt_cell(term, 0, 2)->text == 'C');
    assert(tt_cell(term, 0, 3)->text == 'D');
    assert(tt_cursor_y(term) == 3);
    assert(tt_history(term) == 0);

    resized = tt_resize(term, 8, 2);
    assert(resized);
    assert(tt_cols(term) == 8 && tt_rows(term) == 2);
    assert(tt_cell(term, 0, 0)->text == 'C');
    assert(tt_cell(term, 0, 1)->text == 'D');
    assert(tt_cursor_y(term) == 1);
    assert(tt_history(term) == 2);
    wsap_vtcore_free(term);

    term = tt_new(8, 4);
    assert(term);
    tt_write(term, "\033[?1049h", 8);
    tt_write(term, four_rows, sizeof four_rows - 1);
    assert(wsap_vtcore_modes(term).alternate);
    assert(tt_cursor_y(term) == 3);
    fail_next_calloc = true;
    resized = tt_resize(term, 8, 2);
    assert(!fail_next_calloc);
    assert(!resized);
    assert(tt_rows(term) == 4 && tt_cursor_y(term) == 3);
    assert(tt_cell(term, 0, 0)->text == 'A');
    assert(tt_cell(term, 0, 3)->text == 'D');
    resized = tt_resize(term, 8, 2);
    assert(resized);
    assert(tt_rows(term) == 2 && tt_cursor_y(term) == 1);
    assert(tt_cell(term, 0, 0)->text == 'C');
    assert(tt_cell(term, 0, 1)->text == 'D');
    wsap_vtcore_free(term);

    puts("lazy screen allocation failures preserve observable terminal state");
    return 0;
}
