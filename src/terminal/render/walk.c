#include "terminal/render/walk.h"

#include <string.h>

#include <wui_tk/grid.h>
#include <wui_tk/unicode.h>
#include "terminal/render/term_frame.h"

#define ATTR_DECOR_BITS \
    (WSAP_VTCORE_ATTR_UNDERLINE_MASK | WSAP_VTCORE_ATTR_STRIKE | \
     WSAP_VTCORE_ATTR_OVERLINE | WSAP_VTCORE_ATTR_LINK)
#define ATTR_VARIANT_BITS (WSAP_VTCORE_ATTR_BOLD | WSAP_VTCORE_ATTR_ITALIC)

/* The per-row state of the adapter: the frame, its snapshot views, and the
 * row policy spans. */
struct row_read {
    const struct terminal_frame *f;
    const struct wsap_vtcore_view *view;
    const struct wsap_vtcore_cell *cells;
    const wsap_vtcore_color *ul;
    /* The selection and cursor spans of the row. An empty span means none. */
    struct wsap_vtcore_span sel, cur;
    uint32_t sel_fg, sel_bg;
    uint16_t cur_first, cur_rest;
    int32_t cols;
    bool block;
    bool plain;
};

static inline uint16_t cell_style(const struct wsap_vtcore_cell *c)
{
    return (uint16_t)((c->attrs & WSAP_VTCORE_ATTR_BOLD ? WUI_TK_CELL_STYLE_BOLD : 0) |
                      (c->attrs & WSAP_VTCORE_ATTR_ITALIC ? WUI_TK_CELL_STYLE_ITALIC : 0) |
                      (c->attrs & WSAP_VTCORE_ATTR_EMOJI ? WUI_TK_CELL_STYLE_EMOJI : 0) |
                      (c->attrs & WSAP_VTCORE_ATTR_TEXT ? WUI_TK_CELL_STYLE_TEXT : 0) |
                      (c->width == 2 ? WUI_TK_CELL_STYLE_WIDE : 0));
}

static inline wui_tk_grid_underline underline_kind(uint16_t attrs)
{
    switch (wsap_vtcore_attr_underline(attrs)) {
    case WSAP_VTCORE_UNDERLINE_SINGLE:
        return WUI_TK_UNDERLINE_SINGLE;
    case WSAP_VTCORE_UNDERLINE_DOUBLE:
        return WUI_TK_UNDERLINE_DOUBLE;
    case WSAP_VTCORE_UNDERLINE_CURLY:
        return WUI_TK_UNDERLINE_CURLY;
    case WSAP_VTCORE_UNDERLINE_DOTTED:
        return WUI_TK_UNDERLINE_DOTTED;
    case WSAP_VTCORE_UNDERLINE_DASHED:
        return WUI_TK_UNDERLINE_DASHED;
    case WSAP_VTCORE_UNDERLINE_NONE:
    default:
        return WUI_TK_UNDERLINE_NONE;
    }
}

static inline uint16_t decor_flags(uint16_t attrs)
{
    if (!(attrs & ATTR_DECOR_BITS))
        return 0;
    wui_tk_grid_underline ul = underline_kind(attrs);
    uint16_t fl = 0;
    if (attrs & WSAP_VTCORE_ATTR_LINK) {
        fl |= WUI_TK_CELL_LINK;
        if (ul == WUI_TK_UNDERLINE_NONE)
            ul = WUI_TK_UNDERLINE_SINGLE;
    }
    fl |= (uint16_t)(ul << WUI_TK_CELL_UNDERLINE_SHIFT);
    if (attrs & WSAP_VTCORE_ATTR_STRIKE)
        fl |= WUI_TK_CELL_STRIKE;
    if (attrs & WSAP_VTCORE_ATTR_OVERLINE)
        fl |= WUI_TK_CELL_OVERLINE;
    return fl;
}

/* FAINT goes only on a cell that draws a glyph or a decoration. */
static inline uint16_t faint_flag(uint16_t attrs, uint16_t flags)
{
    bool marks = !(flags & WUI_TK_CELL_BLANK) || (flags & WUI_TK_CELL_DECOR_MASK);
    return (attrs & WSAP_VTCORE_ATTR_FAINT) && marks ? WUI_TK_CELL_FAINT : 0;
}

static inline bool hidden_cell(const struct row_read *w, const struct wsap_vtcore_cell *c)
{
    return (c->attrs & WSAP_VTCORE_ATTR_CONCEAL) ||
           ((c->attrs & WSAP_VTCORE_ATTR_BLINK) && !w->f->blink_on);
}

/* A never-written cell has text 0 and a nonzero width. The core gives it the
 * default colors and no attributes. */
static inline bool never_written(const struct wsap_vtcore_cell *c)
{
    return c->width != 0 && c->text == 0;
}

/*
 * A cell that can join a shaping segment: text above ' ', no grapheme
 * handle, and one column. wui_tk splits segments everywhere else: at a
 * variant change, at a cell-aligned symbol, and at any other cell that
 * cannot participate. This test is deliberately wider than wui_tk's, so a
 * color split never misses a segment that wui_tk would shape as one.
 */
static inline bool shapeable(const wui_tk_grid_cell *c)
{
    return c->text > ' ' && c->text < WUI_TK_GRAPHEME_HANDLE_BASE &&
           !(c->flags & (WUI_TK_CELL_WIDE | WUI_TK_CELL_WIDE_TAIL));
}

static inline bool in_span(struct wsap_vtcore_span s, int col)
{
    return (unsigned)(col - s.begin) < (unsigned)(s.end - s.begin);
}

/*
 * One translated cell of the row, without the row policy. A hidden cell
 * keeps its underlying code point under WUI_TK_CELL_BLANK, so shaping keeps
 * its context while the glyph paint stays off.
 */
static void translate_cell(const struct row_read *w, int col, wui_tk_grid_cell *rc)
{
    const struct wsap_vtcore_cell *c = w->cells ? &w->cells[col] : NULL;
    uint16_t width = c && c->width == 2 ? WUI_TK_CELL_WIDE : 0;
    bool hidden = c && hidden_cell(w, c);

    if (!c || never_written(c)) {
        *rc = (wui_tk_grid_cell){
            .fg = w->f->default_fg, .bg = w->f->default_bg,
            .text = ' ', .flags = (uint16_t)(width | WUI_TK_CELL_BLANK),
        };
        return;
    }
    rc->fg = wsap_vtcore_view_color(w->view, c->fg);
    rc->bg = wsap_vtcore_view_color(w->view, c->bg);
    rc->style = cell_style(c);
    if (c->width == 0) {
        if (col == 0 || w->cells[col - 1].width != 2) {
            /* A width-0 cell with no wide head is a blank. */
            rc->text = ' ';
            rc->flags = hidden ? WUI_TK_CELL_BLANK
                               : (uint16_t)(decor_flags(c->attrs) | WUI_TK_CELL_BLANK);
            if (!hidden)
                rc->flags |= faint_flag(c->attrs, rc->flags);
            return;
        }
        /* A tail carries the head's text, style, and decoration bits. The
         * head's underline color stays the head's own. */
        wui_tk_grid_cell head = {0};
        translate_cell(w, col - 1, &head);
        rc->text = head.text;
        rc->style = head.style;
        rc->flags = (uint16_t)((head.flags & ~(WUI_TK_CELL_WIDE | WUI_TK_CELL_UL_COLOR)) |
                               WUI_TK_CELL_WIDE_TAIL);
        return;
    }
    if (c->text & WSAP_VTCORE_TEXT_CLUSTER) {
        rc->text = terminal_frame_glyph(w->f, c->text);
    } else {
        rc->text = c->text;
    }
    if (hidden) {
        rc->flags = (uint16_t)(width | WUI_TK_CELL_BLANK);
        return;
    }
    rc->flags = (uint16_t)(decor_flags(c->attrs) | width);
    if (rc->text <= ' ')
        rc->flags |= WUI_TK_CELL_BLANK;
    rc->flags |= faint_flag(c->attrs, rc->flags);
}

/* The underline color of `col`, when the cell draws a decoration and the
 * snapshot has an SGR 58 color for the column. */
static void apply_underline_color(const struct row_read *w, int col, wui_tk_grid_cell *rc)
{
    if (!(rc->flags & WUI_TK_CELL_UNDERLINE_MASK) || !w->ul)
        return;
    wsap_vtcore_color c = w->ul[col];
    if (c == WSAP_VTCORE_COLOR_NONE)
        return;
    rc->ul = wsap_vtcore_view_color(w->view, c);
    rc->flags |= WUI_TK_CELL_UL_COLOR;
}

/* Reverse video, the selection, and the cursor, in this order. */
static void apply_policy(const struct row_read *w, int col, wui_tk_grid_cell *rc)
{
    if (w->f->reverse_video) {
        uint32_t fg = rc->fg;
        rc->fg = rc->bg;
        rc->bg = fg;
    }
    if (in_span(w->sel, col)) {
        rc->fg = w->sel_fg;
        rc->bg = w->sel_bg;
    }
    if (in_span(w->cur, col)) {
        if (w->block) {
            rc->fg = rc->bg == w->f->cursor_color ? w->f->default_bg : rc->bg;
            rc->bg = w->f->cursor_color;
        }
        rc->flags |= col == w->cur.begin ? w->cur_first : w->cur_rest;
    }
}

/* The columns that the cursor covers: the cell at `x`, plus the other half
 * when that cell is half of a two-column glyph. */
static struct wsap_vtcore_span cursor_span(const struct row_read *w, int x)
{
    struct wsap_vtcore_span s = { .begin = x, .end = x + 1 };
    if (!w->cells)
        return s;
    if (w->cells[x].width == 2 && x + 1 < w->cols && w->cells[x + 1].width == 0)
        s.end = x + 2;
    else if (w->cells[x].width == 0 && x > 0 && w->cells[x - 1].width == 2)
        s.begin = x - 1;
    return s;
}

void term_read_row(const void *source, int32_t row, int32_t c0, int32_t c1,
                   wui_tk_grid_cell *out_cells)
{
    const struct terminal_frame *f = source;
    if (!f || !f->source || !out_cells || c1 <= c0)
        return;
    int32_t cols = f->cols;
    if (terminal_frame_row_size(f, row) != WSAP_VTCORE_LINE_SINGLE && cols > 0)
        cols = cols / 2 > 0 ? cols / 2 : 1;
    if (c0 < 0)
        c0 = 0;
    if (c1 > cols)
        c1 = cols;
    if (c0 >= c1)
        return;
    struct row_read w = {
        .f = f,
        .view = wsap_vtcore_snapshot_view(f->source),
        .cells = terminal_frame_row(f, row),
        .ul = wsap_vtcore_snapshot_row_underline_colors(f->source, row),
        .cols = cols,
    };
    if (f->has_selection) {
        w.sel = terminal_frame_row_selection(f, row);
        w.sel_fg = terminal_frame_selection_fg(f);
        w.sel_bg = terminal_frame_selection_bg(f);
    }
    if (f->cursor_y == row && f->cursor_x >= 0 && f->cursor_x < cols) {
        switch (f->cursor_style) {
        case WSAP_VTCORE_CURSOR_BLOCK:
            w.block = true;
            w.cur = cursor_span(&w, f->cursor_x);
            break;
        case WSAP_VTCORE_CURSOR_BAR:
            w.cur_first = WUI_TK_CELL_CURSOR_BAR;
            w.cur = cursor_span(&w, f->cursor_x);
            break;
        case WSAP_VTCORE_CURSOR_UNDERLINE:
            w.cur_first = w.cur_rest = WUI_TK_CELL_CURSOR_UNDERLINE;
            w.cur = cursor_span(&w, f->cursor_x);
            break;
        default:
            break;
        }
    }
    w.plain = !f->reverse_video && w.sel.end <= w.sel.begin && w.cur.end <= w.cur.begin;

    /*
     * The shaping segments split where the source colors change between two
     * cells that can join a segment. wui_tk splits them everywhere else: at
     * a variant change, at a blank, at a wide cell, and at a grapheme
     * handle. The flag goes on before the policy colors. The previous cell
     * of the range is translated once so the split does not depend on where
     * the range starts.
     */
    wui_tk_grid_cell prev = {0};
    bool have_prev = false;
    if (c0 > 0 && w.cells) {
        translate_cell(&w, c0 - 1, &prev);
        have_prev = true;
    }
    for (int32_t col = c0; col < c1; col++) {
        wui_tk_grid_cell rc = {0};
        translate_cell(&w, col, &rc);
        if (have_prev && shapeable(&rc) && shapeable(&prev) &&
            (w.cells[col].fg != w.cells[col - 1].fg ||
             w.cells[col].bg != w.cells[col - 1].bg))
            rc.flags |= WUI_TK_CELL_SHAPE_BREAK;
        apply_underline_color(&w, col, &rc);
        if (!w.plain)
            apply_policy(&w, col, &rc);
        out_cells[col - c0] = rc;
        prev = rc;
        have_prev = w.cells != NULL;
    }
}
