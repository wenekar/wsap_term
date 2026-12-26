#ifndef WSAP_TERM_CORE_H
#define WSAP_TERM_CORE_H

#include "compat.h"
#include "internal.h"
#include "screen.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct span {
    struct srow *row;
    struct cell *cells;
    int avail;
    int x;
    int old_len;
};

static inline struct span sc_span_begin(struct wsap_vtcore *t, int want);

static inline void sc_span_end(struct wsap_vtcore *t, struct span *s, int cols,
                               uint8_t row_flags, uint32_t last);

static inline void sc_print_ascii(struct wsap_vtcore *t, const char *s, int n);

void wsap_vtcore_sc_print_glyph(struct wsap_vtcore *t, uint32_t cp, int width, uint16_t flags);

static inline void sc_print_cell(struct wsap_vtcore *t, uint32_t cp, int width, uint16_t flags)
{
    if (WSAP_VTCORE_EXPECT(width == 1 && t->edge != EDGE_WRAP && !t->insert_mode &&
                    !t->lr_partial && t->cursor_x < t->cols, 1)) {
        struct srow *srow = wsap_vtcore_row(t, t->cursor_y);
        int cx = t->cursor_x;
        int len = srow->len;
        /* A double-size row wraps at half the width, so writes to it take the
         * slow path. */
        if (WSAP_VTCORE_EXPECT(srow->kind == ROW_CELLS && !(srow->flags & RF_LINE_SIZE) &&
                               cx <= len, 1)) {
            struct cell *row = srow->cells;
            if (WSAP_VTCORE_EXPECT(!((cx < len && (row[cx].flags & CELL_TRAIL)) ||
                              (cx + 1 < len && (row[cx + 1].flags & CELL_TRAIL))), 1)) {
                sc_graphics_overwrite(t, srow, cx, t->cursor_y, 1);
                row[cx] = (struct cell){cp,
                    t->inverse ? t->cur_bg : t->cur_fg,
                    t->inverse ? t->cur_fg : t->cur_bg,
                    flags, t->cur_pad};
                t->last_char = cp;
                cx++;
                if (cx > len) srow->len = (uint16_t)cx;
                srow->version++;
                if (cx < t->cols) {
                    t->cursor_x = cx;
                    t->edge = EDGE_NONE;
                } else {
                    t->cursor_x = t->cols - 1;
                    sc_reach_margin(t);
                }
                return;
            }
        }
    }
    wsap_vtcore_sc_print_glyph(t, cp, width, flags);
}

bool wsap_vtcore_sc_extend_cluster(struct wsap_vtcore *t, uint32_t cp, int klass);

void wsap_vtcore_sc_linefeed_slow(struct wsap_vtcore *t, size_t n);

static inline void sc_linefeed(struct wsap_vtcore *t, size_t n)
{
    if (WSAP_VTCORE_EXPECT(n == 1 && t->scroll_top == 0 &&
                         t->scroll_bottom == t->rows - 1, 1)) {
        if (WSAP_VTCORE_EXPECT(t->cursor_y != t->rows - 1, 1)) {
            t->edge = EDGE_NONE;
            raw_row(t, t->cursor_y)->version++;
            t->cursor_y++;
            line_clamp_cursor(t);
            return;
        }
        /* With left and right margins, a scroll moves only the cells between
         * the margins, so the general path handles it. */
        if (WSAP_VTCORE_EXPECT(!t->lr_partial, 1)) {
            t->edge = EDGE_NONE;
            raw_row(t, t->cursor_y)->version++;
            wsap_vtcore_screen_scroll_up(t);
            return;
        }
    }
    wsap_vtcore_sc_linefeed_slow(t, n);
}

static inline void sc_cr(struct wsap_vtcore *t)
{
    t->edge = EDGE_NONE;
    int x = lr_cr_column(t);
    if (t->cursor_x != x) {
        t->cursor_x = x;
        raw_row(t, t->cursor_y)->version++;
    }
}

static inline void sc_move(struct wsap_vtcore *t, int x, int y)
{
    t->edge = EDGE_NONE;
    if (x < 0) x = 0;
    if (x >= t->cols) x = t->cols - 1;
    if (y < 0) y = 0;
    if (y >= t->rows) y = t->rows - 1;
    if (WSAP_VTCORE_EXPECT(x > line_last_col(t->cols), 0) && row_is_double(t, y))
        x = line_last_col(t->cols);

    int old_y = t->cursor_y;
    if (x == t->cursor_x && y == old_y)
        return;
    t->cursor_x = x;
    t->cursor_y = y;
    raw_row(t, old_y)->version++;
    if (y != old_y)
        raw_row(t, y)->version++;
}

static inline int cursor_top(const struct wsap_vtcore *t) { return t->origin_mode ? t->scroll_top : 0; }
static inline int cursor_bottom(const struct wsap_vtcore *t) { return t->origin_mode ? t->scroll_bottom : t->rows - 1; }
static inline int cursor_left(const struct wsap_vtcore *t) { return t->origin_mode && t->lr_margin_mode ? t->left_margin : 0; }
static inline int cursor_right(const struct wsap_vtcore *t) { return t->origin_mode && t->lr_margin_mode ? t->right_margin : t->cols - 1; }

static inline void sc_home(struct wsap_vtcore *t)
{
    sc_move(t, cursor_left(t), cursor_top(t));
}

/* True when BS and CUB wrap to the previous row: mode 45 or 1045 with
 * autowrap (mode 7). */
static inline bool sc_reverse_wrap(const struct wsap_vtcore *t)
{
    return t->autowrap && (t->reverse_wrap || t->reverse_wrap_ext);
}

/* Move the cursor n columns back with reverse wraparound (BS and CUB). */
void wsap_vtcore_sc_cursor_back(struct wsap_vtcore *t, int n);

void wsap_vtcore_sc_tab(struct wsap_vtcore *t, int n);

static inline void sc_erase_span(struct wsap_vtcore *t, int y, int from, int to)
{
    t->edge = EDGE_NONE;
    if (to > t->cols) to = t->cols;
    int p = phys_row(t, y);
    erase_span(t, p, from, to);
    t->scr.slot[p].version++;
}

/* Saved positions are absolute. Margins can change before the restore. */
static inline void sc_restore_position(struct wsap_vtcore *t, int x, int y)
{
    if (t->origin_mode) {
        if (x < cursor_left(t)) x = cursor_left(t);
        if (x > cursor_right(t)) x = cursor_right(t);
        if (y < cursor_top(t)) y = cursor_top(t);
        if (y > cursor_bottom(t)) y = cursor_bottom(t);
    }
    sc_move(t, x, y);
}

static inline void sc_restore_cursor(struct wsap_vtcore *t, const struct wsap_vtcore_saved_cursor *s)
{
    wsap_vtcore_cursor_apply(t, s);
    sc_restore_position(t, s->x, s->y);
    int right = row_is_double(t, t->cursor_y) ? line_last_col(t->cols) : lr_right_limit(t);
    if (s->edge != EDGE_NONE && t->cursor_x == s->x && t->cursor_y == s->y && s->x == right)
        sc_reach_margin(t);
}

void wsap_vtcore_sc_deccara(struct wsap_vtcore *t, const struct csi *csi);

/* DECRARA: reverse attributes in a rectangle. It respects DECSACE like
 * DECCARA. Reverse image swaps the colors of each cell. */
void wsap_vtcore_sc_decrara(struct wsap_vtcore *t, const struct csi *csi);

void wsap_vtcore_sc_decaln(struct wsap_vtcore *t);

/* DECSWL, DECDWL, and DECDHL: set the line size of the cursor row to one of
 * the RF_LINE_* values. */
void wsap_vtcore_sc_line_size(struct wsap_vtcore *t, uint8_t size);

void wsap_vtcore_sc_reset(struct wsap_vtcore *t);

void wsap_vtcore_sc_set_cursor_style(struct wsap_vtcore *t, int ps);

size_t wsap_vtcore_sc_bulk_ascii_lines(struct wsap_vtcore *t, const char *buf, size_t len,
                                       bool try_wrapped);
size_t wsap_vtcore_sc_bulk_utf8_lines(struct wsap_vtcore *t, const char *buf, size_t len);

int wsap_vtcore_try_fast_csi(struct wsap_vtcore *t, const char *buf, size_t rem);

static inline struct span sc_span_begin(struct wsap_vtcore *t, int want)
{
    (void)want;
    if (WSAP_VTCORE_EXPECT(t->edge == EDGE_WRAP, 0)) {
        row_set_wrapped(wsap_vtcore_row(t, t->cursor_y), true);
        sc_linefeed(t, 1);
        t->cursor_x = t->lr_margin_mode ? t->left_margin : 0;
        t->edge = EDGE_NONE;
    }
    struct srow *row = wsap_vtcore_row(t, t->cursor_y);
    if (WSAP_VTCORE_EXPECT(row->kind != ROW_CELLS, 0))
        srow_settle(row, t->cols, t->gstore);
    int cx = t->cursor_x;
    wsap_vtcore_row_fill_gap(row, cx);
    int len = row->len;
    if (WSAP_VTCORE_EXPECT(cx < len && (row->cells[cx].flags & CELL_TRAIL), 0))
        fill_cells(row->cells + cx - 1, 1, row->cells[cx - 1].fg, row->cells[cx - 1].bg);

    int right = WSAP_VTCORE_EXPECT(t->lr_margin_mode, 0) ? lr_right_limit(t) : t->cols - 1;
    if (WSAP_VTCORE_EXPECT(row->flags & RF_LINE_SIZE, 0))
        right = line_last_col(t->cols);
    int avail = right + 1 > cx ? right + 1 - cx : 0;
    return (struct span){
        .row = row,
        .cells = row->cells + cx,
        .avail = avail,
        .x = cx,
        .old_len = len,
    };
}

static inline void sc_span_end(struct wsap_vtcore *t, struct span *s, int cols,
                               uint8_t row_flags, uint32_t last)
{
    struct srow *row = s->row;
    int end_x = s->x + cols;
    if (WSAP_VTCORE_EXPECT(end_x < s->old_len && (row->cells[end_x].flags & CELL_TRAIL), 0))
        fill_cells(row->cells + end_x, 1, row->cells[end_x].fg, row->cells[end_x].bg);
    if (end_x > s->old_len)
        row->len = (uint16_t)end_x;
    if (WSAP_VTCORE_EXPECT(row_flags != 0, 0))
        row->flags |= row_flags;
    row->version++;
    t->last_char = last;

    if (WSAP_VTCORE_EXPECT(cols < s->avail, 1)) {
        t->cursor_x = end_x;
        t->edge = EDGE_NONE;
    } else {
        t->cursor_x = s->x + s->avail - 1;
        sc_reach_margin(t);
    }
}

static inline void sc_text_advance(struct wsap_vtcore *t, int x, int cols, int avail)
{
    if (cols < avail) {
        t->cursor_x = x + cols;
        t->edge = EDGE_NONE;
    } else {
        t->cursor_x = x + avail - 1;
        sc_reach_margin(t);
    }
}

static inline int sc_text_ascii(struct wsap_vtcore *t, const char *s, int n, struct text_pen pen)
{
    if (WSAP_VTCORE_EXPECT(t->insert_mode || t->lr_partial, 0))
        return 0;
    if (t->edge == EDGE_WRAP) {
        row_set_wrapped(wsap_vtcore_row(t, t->cursor_y), true);
        sc_linefeed(t, 1);
        t->cursor_x = 0;
        t->edge = EDGE_NONE;
    }
    struct srow *row = text_append_row(t);
    if (!row)
        return 0;
    int x = t->cursor_x, avail = t->cols - x;
    int take = n < avail ? n : avail;
    if (take <= 0)
        return 0;
    sc_graphics_overwrite(t, row, x, t->cursor_y, take);
    text_append(row, (const uint8_t *)s, take, take, take, HLINE_NARROW, pen);
    t->last_char = (unsigned char)s[take - 1];
    sc_text_advance(t, x, take, avail);
    return take;
}

/* Append an ASCII run to a row that is already a text row. Callers pass an
 * inverse-resolved pen. */
static inline bool sc_text_append_fast(struct wsap_vtcore *t, const char *s, int n,
                                       struct text_pen pen)
{
    if (WSAP_VTCORE_EXPECT(t->edge == EDGE_WRAP || t->insert_mode || t->lr_partial, 0))
        return false;
    struct srow *row = wsap_vtcore_row(t, t->cursor_y);
    if (WSAP_VTCORE_EXPECT(row->kind != ROW_TEXT, 0))
        return false;
    struct text_row *tr = &row->text;
    if (WSAP_VTCORE_EXPECT(t->cursor_x != tr->cells || !tr->cells, 0))
        return false;
    int avail = t->cols - t->cursor_x;
    if (WSAP_VTCORE_EXPECT(n > avail, 0))
        return false;
    text_row_unshare(tr);
    sc_graphics_overwrite(t, row, t->cursor_x, t->cursor_y, n);
    bytes_copy_small(tr->text + tr->text_len, s, n);
    tr->text_len = (uint16_t)(tr->text_len + n);
    tr->cells = (uint16_t)(tr->cells + n);
    hist_runs_add_pen(&tr->runs, pen, (uint32_t)n);
    if (pen.sl >> 16)
        tr->flags |= HLINE_HAS_LINK;
    if (tr->cells > row->len)
        row->len = tr->cells;
    row->version++;
    t->last_char = (unsigned char)s[n - 1];
    sc_text_advance(t, t->cursor_x, n, avail);
    return true;
}

static inline void sc_print_ascii(struct wsap_vtcore *t, const char *s, int n)
{
    struct text_pen pen = wsap_vtcore_text_pen(t);

    for (int k; n > 0 && (k = sc_text_ascii(t, s, n, pen)) > 0; s += k, n -= k) {}

    while (n > 0) {
        struct span span = sc_span_begin(t, n);
        int take = n < span.avail ? n : span.avail;
        if (WSAP_VTCORE_EXPECT(take <= 0, 0)) {
            sc_reach_margin(t);
            if (!t->autowrap)
                break;
            span = sc_span_begin(t, n);
            take = n < span.avail ? n : span.avail;
            if (take <= 0)
                break;
        }
        sc_graphics_overwrite(t, span.row, span.x, t->cursor_y, take);
        put_ascii_chunk(span.cells, s, take, pen.fg, pen.bg, pen.sl);
        sc_span_end(t, &span, take, 0, (unsigned char)s[take - 1]);
        if (WSAP_VTCORE_EXPECT(n <= take, 1)) break;
        s += take;
        n -= take;
    }
}

/* Callers pass an inverse-resolved pen. */
static inline bool sc_ascii_fast(struct wsap_vtcore *t, const char *s, int n,
                                 struct text_pen pen)
{
    int cx = t->cursor_x;
    if (WSAP_VTCORE_EXPECT(t->edge == EDGE_WRAP || t->insert_mode ||
                         t->lr_partial || n <= 0 || n > t->cols - cx, 0))
        return false;
    struct srow *row = raw_row(t, t->cursor_y);
    bool def_pen = pen.fg == WSAP_VTCORE_COLOR_FG && pen.bg == WSAP_VTCORE_COLOR_BG && pen.sl == 0;
    if (cx == 0 && n >= row->len && def_pen &&
        !(row->flags & (RF_LINE_SIZE | RF_WRAPPED)) &&
        !(row->uid & GRAPHICS_ROW_BIT)) {
        bytes_copy_small(row->ascii, s, n);
        row->text.text = row->ascii;
        row->kind = ROW_ASCII;
        row->len = (uint16_t)n;
        row->flags &= (uint8_t)RF_MARKS;
        row->version++;
        t->last_char = (unsigned char)s[n - 1];
        sc_text_advance(t, 0, n, t->cols);
        return true;
    }
    if (row->kind == ROW_ASCII) {
        if (def_pen && cx <= row->len && !(row->uid & GRAPHICS_ROW_BIT)) {
            if (row->text.text != row->ascii) {
                memcpy(row->ascii, row->text.text, row->len);
                row->text.text = row->ascii;
            }
            bytes_copy_small(row->ascii + cx, s, n);
            if (cx + n > row->len)
                row->len = (uint16_t)(cx + n);
            row->version++;
            t->last_char = (unsigned char)s[n - 1];
            sc_text_advance(t, cx, n, t->cols - cx);
            return true;
        }
        srow_materialize_text(row);
    }
    if (row->kind == ROW_TEXT ||
        (row->len == 0 && cx == 0 && t->cursor_y == t->rows - 1)) {
        if (row->kind == ROW_TEXT) {
            struct text_row *tr = &row->text;
            if ((tr->flags & HLINE_NARROW) && tr->runs.len == 0 && tr->fill_to == 0 &&
                tr->cells > 0 && cx <= tr->cells &&
                pen.fg == tr->runs.pen.fg && pen.bg == tr->runs.pen.bg &&
                pen.sl == pen_sl(&tr->runs.pen)) {
                text_row_unshare(tr);
                sc_graphics_overwrite(t, row, cx, t->cursor_y, n);
                bytes_copy_small(tr->text + cx, s, n);
                if (cx + n > tr->cells) {
                    uint16_t nl = (uint16_t)(cx + n);
                    tr->text_len = tr->cells = row->len = nl;
                    tr->runs.count = nl;
                }
                row->version++;
                t->last_char = (unsigned char)s[n - 1];
                sc_text_advance(t, cx, n, t->cols - cx);
                return true;
            }
        }
        if (sc_text_ascii(t, s, n, pen) == n)
            return true;
        if (row->kind == ROW_TEXT)
            return false;
    }
    if (WSAP_VTCORE_EXPECT(row->kind != ROW_CELLS || (row->flags & RF_LINE_SIZE) || cx > row->len, 0))
        return false;
    int len = row->len;
    struct cell *cells = row->cells;
    if (WSAP_VTCORE_EXPECT((cx < len && (cells[cx].flags & CELL_TRAIL)) ||
                         (cx + n < len && (cells[cx + n].flags & CELL_TRAIL)), 0))
        return false;
    sc_graphics_overwrite(t, row, cx, t->cursor_y, n);
    put_ascii_chunk(cells + cx, s, n, pen.fg, pen.bg, pen.sl);
    cx += n;
    if (cx > len)
        row->len = (uint16_t)cx;
    row->version++;
    t->last_char = (unsigned char)s[n - 1];
    if (cx < t->cols) {
        t->cursor_x = cx;
        t->edge = EDGE_NONE;
    } else {
        t->cursor_x = t->cols - 1;
        sc_reach_margin(t);
    }
    return true;
}

/* Callers pass an inverse-resolved pen. */
static inline bool sc_put1_fast(struct wsap_vtcore *t, char ch, struct text_pen pen)
{
    int cx = t->cursor_x;
    int cols = t->cols;
    if (WSAP_VTCORE_EXPECT((t->edge == EDGE_WRAP) | t->insert_mode | t->lr_partial, 0))
        return false;
    if (WSAP_VTCORE_EXPECT(cx >= cols, 0))
        return false;
    struct srow *row = raw_row(t, t->cursor_y);
    if (row->kind == ROW_ASCII) {
        if (cx <= row->len && pen.fg == WSAP_VTCORE_COLOR_FG &&
            pen.bg == WSAP_VTCORE_COLOR_BG && pen.sl == 0 &&
            !(row->uid & GRAPHICS_ROW_BIT)) {
            if (row->text.text != row->ascii) {
                memcpy(row->ascii, row->text.text, row->len);
                row->text.text = row->ascii;
            }
            row->ascii[cx] = (uint8_t)ch;
            if (cx + 1 > row->len)
                row->len = (uint16_t)(cx + 1);
            row->version++;
            t->last_char = (uint8_t)ch;
            sc_text_advance(t, cx, 1, cols - cx);
            return true;
        }
        srow_materialize_text(row);
    }
    if (row->kind == ROW_TEXT) {
        struct text_row *tr = &row->text;
        if (WSAP_VTCORE_EXPECT(cx != tr->cells || !tr->cells, 0))
            return sc_text_ascii(t, &ch, 1, pen) == 1;
        text_row_unshare(tr);
        sc_graphics_overwrite(t, row, cx, t->cursor_y, 1);
        tr->text[tr->text_len++] = (uint8_t)ch;
        tr->cells++;
        hist_runs_add_pen(&tr->runs, pen, 1);
        if (pen.sl >> 16)
            tr->flags |= HLINE_HAS_LINK;
        if (tr->cells > row->len)
            row->len = tr->cells;
        row->version++;
        t->last_char = (uint8_t)ch;
        sc_text_advance(t, cx, 1, cols - cx);
        return true;
    }
    if (row->len == 0 && cx == 0 && t->cursor_y == t->rows - 1) {
        if (sc_text_ascii(t, &ch, 1, pen) == 1)
            return true;
    }
    int len = row->len;
    if (WSAP_VTCORE_EXPECT(cx > len || (row->flags & RF_LINE_SIZE), 0))
        return false;
    struct cell *cells = row->cells;
    if (WSAP_VTCORE_EXPECT((cx < len && (cells[cx].flags & CELL_TRAIL)) ||
                         (cx + 1 < len && (cells[cx + 1].flags & CELL_TRAIL)), 0))
        return false;

    sc_graphics_overwrite(t, row, cx, t->cursor_y, 1);
    cells[cx] = (struct cell){ (uint8_t)ch, pen.fg, pen.bg,
                               (uint16_t)pen.sl, (uint16_t)(pen.sl >> 16) };
    t->last_char = (uint8_t)ch;
    cx++;
    if (cx > len)
        row->len = (uint16_t)cx;
    row->version++;
    if (WSAP_VTCORE_EXPECT(cx < cols, 1)) {
        t->cursor_x = cx;
        t->edge = EDGE_NONE;
    } else {
        t->cursor_x = cols - 1;
        sc_reach_margin(t);
    }
    return true;
}

#endif
