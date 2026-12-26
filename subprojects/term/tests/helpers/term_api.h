#ifndef WSAP_TEST_TERM_API_H
#define WSAP_TEST_TERM_API_H

#include "wsap_vtcore/wsap_vtcore.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_SCROLLBACK 4096

static inline struct wsap_vtcore *tt_new_opts(int cols, int rows, const struct wsap_vtcore_callbacks *cb)
{
    struct wsap_vtcore_options opt = {
        .size = { .x = cols, .y = rows },
        .scrollback = TEST_SCROLLBACK,
    };
    if (cb)
        opt.callbacks = *cb;
    return wsap_vtcore_new(&opt);
}

static inline struct wsap_vtcore *tt_new(int cols, int rows)
{
    return tt_new_opts(cols, rows, NULL);
}

static inline void tt_write(struct wsap_vtcore *t, const char *s, size_t len)
{
    wsap_vtcore_feed(t, s, len, 0);
}

static inline void tt_puts(struct wsap_vtcore *t, const char *s)
{
    wsap_vtcore_feed(t, s, strlen(s), 0);
}

static inline void tt_feed_bytes(struct wsap_vtcore *t, const char *s, unsigned flags)
{
    for (; *s; s++)
        wsap_vtcore_feed(t, s, 1, flags);
}

static inline void tt_write_bytes(struct wsap_vtcore *t, const char *s)
{
    tt_feed_bytes(t, s, 0);
}

static inline int tt_cols(const struct wsap_vtcore *t) { return wsap_vtcore_size(t).x; }
static inline int tt_rows(const struct wsap_vtcore *t) { return wsap_vtcore_size(t).y; }
static inline int tt_cursor_x(const struct wsap_vtcore *t) { return wsap_vtcore_cursor(t).pos.x; }
static inline int tt_cursor_y(const struct wsap_vtcore *t) { return wsap_vtcore_cursor(t).pos.y; }
static inline int tt_history(const struct wsap_vtcore *t) { return wsap_vtcore_scrollback(t).total; }
static inline int tt_view_offset(const struct wsap_vtcore *t) { return wsap_vtcore_scrollback(t).offset; }

static struct wsap_vtcore_snapshot *tt_snap;

/* Free the shared test snapshot at process exit. */
static inline void tt_snapshot_free(void)
{
    wsap_vtcore_snapshot_free(tt_snap);
    tt_snap = NULL;
}

static inline struct wsap_vtcore_snapshot *tt_snapshot_for(struct wsap_vtcore *t)
{
    if (!tt_snap) {
        tt_snap = wsap_vtcore_snapshot_new();
        if (tt_snap)
            atexit(tt_snapshot_free);
    }
    if (tt_snap)
        wsap_vtcore_snapshot_update(tt_snap, t);
    return tt_snap;
}

static const struct wsap_vtcore_cell tt_blank_cell = {
    .text = ' ', .fg = WSAP_VTCORE_COLOR_FG, .bg = WSAP_VTCORE_COLOR_BG, .width = 1,
};

static inline const struct wsap_vtcore_cell *tt_view_cell(struct wsap_vtcore *t, int col, int row)
{
    struct wsap_vtcore_snapshot *s = tt_snapshot_for(t);
    const struct wsap_vtcore_cell *cells = wsap_vtcore_snapshot_row(s, row);
    if (!cells)
        return NULL;
    if (col < 0 || col >= wsap_vtcore_snapshot_view(s)->size.x)
        return &tt_blank_cell;
    return &cells[col];
}

static inline const struct wsap_vtcore_cell *tt_cell(struct wsap_vtcore *t, int col, int row)
{
    int offset = tt_view_offset(t);
    if (offset)
        wsap_vtcore_scroll_to(t, 0);
    const struct wsap_vtcore_cell *cell = tt_view_cell(t, col, row);
    if (offset)
        wsap_vtcore_scroll_to(t, offset);
    return cell;
}

static inline int tt_cell_cps(struct wsap_vtcore *t, const struct wsap_vtcore_cell *cell,
                              uint32_t *cps, int cap)
{
    return wsap_vtcore_snapshot_cluster(tt_snapshot_for(t), cell->text, cps, cap);
}

static inline uint32_t tt_cell_cp(struct wsap_vtcore *t, const struct wsap_vtcore_cell *cell)
{
    uint32_t cp = 0;
    if (!(cell->text & WSAP_VTCORE_TEXT_CLUSTER))
        return cell->text;
    tt_cell_cps(t, cell, &cp, 1);
    return cp;
}

static inline struct wsap_vtcore_span tt_row_selection(struct wsap_vtcore *t, int row)
{
    return wsap_vtcore_snapshot_row_selection(tt_snapshot_for(t), row);
}

static inline bool tt_selected(struct wsap_vtcore *t, int col, int row)
{
    struct wsap_vtcore_span span = tt_row_selection(t, row);
    return col >= span.begin && col < span.end;
}

static inline void tt_select(struct wsap_vtcore *t, int x1, int y1, int x2, int y2)
{
    bool forward = y1 < y2 || (y1 == y2 && x1 <= x2);
    struct wsap_vtcore_vector2i a = { .x = x1, .y = y1 }, b = { .x = x2, .y = y2 };
    wsap_vtcore_select_start(t, forward ? a : b, false, WSAP_VTCORE_SELECT_CELL);
    wsap_vtcore_select_extend(t, forward ? b : a, true);
}

static inline char *tt_link_at(struct wsap_vtcore *t, int col, int row)
{
    return wsap_vtcore_link_at(t, (struct wsap_vtcore_vector2i){ .x = col, .y = row });
}

static inline bool tt_resize(struct wsap_vtcore *t, int cols, int rows)
{
    return wsap_vtcore_resize(t, (struct wsap_vtcore_vector2i){ .x = cols, .y = rows });
}

static inline uint32_t tt_color(struct wsap_vtcore *t, wsap_vtcore_color c)
{
    return wsap_vtcore_view_color(wsap_vtcore_snapshot_view(tt_snapshot_for(t)), c);
}

static inline bool tt_same_cell_text(const struct wsap_vtcore_snapshot *sa, uint32_t ta,
                                     const struct wsap_vtcore_snapshot *sb, uint32_t tb)
{
    if (!((ta | tb) & WSAP_VTCORE_TEXT_CLUSTER))
        return ta == tb;
    uint32_t ca[32], cb[32];
    int na = wsap_vtcore_snapshot_cluster(sa, ta, ca, 32);
    int nb = wsap_vtcore_snapshot_cluster(sb, tb, cb, 32);
    return na == nb && na <= 32 && !memcmp(ca, cb, (size_t)na * sizeof(*ca));
}

static inline void tt_snapshot_row_text(const struct wsap_vtcore_snapshot *s, int row,
                                        char *buf, size_t cap)
{
    const struct wsap_vtcore_view *v = wsap_vtcore_snapshot_view(s);
    const struct wsap_vtcore_cell *cells = wsap_vtcore_snapshot_row(s, row);
    size_t n = 0;
    for (int c = 0; cells && c < v->size.x && n + 1 < cap; c++) {
        uint32_t cp = cells[c].text;
        if (cp & WSAP_VTCORE_TEXT_CLUSTER) {
            uint32_t first = 0;
            wsap_vtcore_snapshot_cluster(s, cp, &first, 1);
            cp = first;
        }
        buf[n++] = !cp ? ' ' : (cp >= 0x20 && cp < 0x7f) ? (char)cp : '?';
    }
    while (n > 0 && buf[n - 1] == ' ')
        n--;
    buf[n] = '\0';
}

static inline const char *tt_row_text(struct wsap_vtcore *t, int row, char *buf, size_t cap)
{
    tt_snapshot_row_text(tt_snapshot_for(t), row, buf, cap);
    return buf;
}

static inline bool tt_row_eq(struct wsap_vtcore *t, int row, const char *want)
{
    char stack[256];
    size_t cap = (size_t)tt_cols(t) + 1;
    char *got = cap <= sizeof(stack) ? stack : (char *)malloc(cap);
    if (!got)
        return false;
    bool equal = !strcmp(tt_row_text(t, row, got, cap), want);
    if (got != stack)
        free(got);
    return equal;
}

static inline bool tt_row_is(struct wsap_vtcore *t, int row, const char *want)
{
    char stack[256];
    size_t cap = (size_t)tt_cols(t) + 1;
    char *got = cap <= sizeof(stack) ? stack : (char *)malloc(cap);
    if (!got)
        return false;
    bool equal = !strcmp(tt_row_text(t, row, got, cap), want);
    if (!equal)
        fprintf(stderr, "row %d: got \"%s\" want \"%s\"\n", row, got, want);
    if (got != stack)
        free(got);
    return equal;
}

/* Compare all cells of row y between two snapshots of the same width. Return
 * false and store the first differing column in diff_x when any cell differs. */
static inline bool tt_same_snap_row_cells(const struct wsap_vtcore_snapshot *sa,
                                          const struct wsap_vtcore_snapshot *sb,
                                          int y, int *diff_x)
{
    int cols = wsap_vtcore_snapshot_view(sa)->size.x;
    const struct wsap_vtcore_cell *ra = wsap_vtcore_snapshot_row(sa, y);
    const struct wsap_vtcore_cell *rb = wsap_vtcore_snapshot_row(sb, y);
    if (!ra || !rb) {
        if (diff_x)
            *diff_x = 0;
        return false;
    }
    if (!memcmp(ra, rb, (size_t)cols * sizeof(*ra))) {
        uint32_t any = 0;
        for (int x = 0; x < cols; x++)
            any |= ra[x].text;
        if (!(any & WSAP_VTCORE_TEXT_CLUSTER))
            return true;
    }
    for (int x = 0; x < cols; x++) {
        const struct wsap_vtcore_cell *a = &ra[x], *b = &rb[x];
        if (a->fg != b->fg || a->bg != b->bg || a->attrs != b->attrs || a->width != b->width ||
            !tt_same_cell_text(sa, a->text, sb, b->text)) {
            if (diff_x)
                *diff_x = x;
            return false;
        }
    }
    return true;
}

#endif
