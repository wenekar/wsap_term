#include "terminal/render/walk.h"

#include <wui_tk/grid.h>
#include <wui_tk/unicode.h>
#include "terminal/render/term_frame.h"

#if defined(__GNUC__) || defined(__clang__)
#define WALK_NOINLINE __attribute__((noinline))
#else
#define WALK_NOINLINE
#endif

#define ATTR_DECOR_BITS \
    (WSAP_VTCORE_ATTR_UNDERLINE_MASK | WSAP_VTCORE_ATTR_STRIKE | \
     WSAP_VTCORE_ATTR_OVERLINE | WSAP_VTCORE_ATTR_LINK)
#define ATTR_VARIANT_BITS (WSAP_VTCORE_ATTR_BOLD | WSAP_VTCORE_ATTR_ITALIC)

_Static_assert((unsigned)WSAP_VTCORE_ATTR_BOLD == (unsigned)WUI_TK_CELL_STYLE_BOLD,
               "BOLD attribute bit must match wui_tk style bit");
_Static_assert((unsigned)WSAP_VTCORE_ATTR_ITALIC == (unsigned)WUI_TK_CELL_STYLE_ITALIC,
               "ITALIC attribute bit must match wui_tk style bit");
_Static_assert(((unsigned)WSAP_VTCORE_ATTR_EMOJI << 1) == (unsigned)WUI_TK_CELL_STYLE_EMOJI,
               "EMOJI attribute bit must shift cleanly into wui_tk style bit");
_Static_assert(((unsigned)WSAP_VTCORE_ATTR_TEXT << 1) == (unsigned)WUI_TK_CELL_STYLE_TEXT,
               "TEXT attribute bit must shift cleanly into wui_tk style bit");
_Static_assert((int)WSAP_VTCORE_UNDERLINE_NONE == (int)WUI_TK_UNDERLINE_NONE &&
               (int)WSAP_VTCORE_UNDERLINE_SINGLE == (int)WUI_TK_UNDERLINE_SINGLE &&
               (int)WSAP_VTCORE_UNDERLINE_DOUBLE == (int)WUI_TK_UNDERLINE_DOUBLE &&
               (int)WSAP_VTCORE_UNDERLINE_CURLY == (int)WUI_TK_UNDERLINE_CURLY &&
               (int)WSAP_VTCORE_UNDERLINE_DOTTED == (int)WUI_TK_UNDERLINE_DOTTED &&
               (int)WSAP_VTCORE_UNDERLINE_DASHED == (int)WUI_TK_UNDERLINE_DASHED,
               "wsap_vtcore underline enum must match wui_tk underline enum");
_Static_assert(WSAP_VTCORE_COLOR_FG == (WSAP_VTCORE_COLOR_SLOT | WSAP_VTCORE_PALETTE_FG) &&
               WSAP_VTCORE_COLOR_BG == (WSAP_VTCORE_COLOR_SLOT | WSAP_VTCORE_PALETTE_BG),
               "default foreground and background color slots must match palette indices");

static const uint32_t zero_palette[WSAP_VTCORE_PALETTE_SIZE];

static inline uint32_t resolve_color(const uint32_t *palette, wsap_vtcore_color c)
{
    uint32_t idx = c - WSAP_VTCORE_COLOR_SLOT;
    if (idx < WSAP_VTCORE_PALETTE_SIZE)
        return palette[idx];
    if (!wsap_vtcore_color_is_slot(c))
        return c;
    idx = c & WSAP_VTCORE_COLOR_SLOT_INDEX;
    return idx < WSAP_VTCORE_PALETTE_SIZE ? palette[idx] : 0;
}

static inline uint16_t cell_style(const struct wsap_vtcore_cell *c)
{
    uint16_t a = c->attrs;
    return (uint16_t)((a & ATTR_VARIANT_BITS) |
                      ((a & (WSAP_VTCORE_ATTR_EMOJI | WSAP_VTCORE_ATTR_TEXT)) << 1) |
                      (c->width == 2 ? WUI_TK_CELL_STYLE_WIDE : 0));
}

static inline uint16_t decor_flags(uint16_t attrs)
{
    if (!(attrs & ATTR_DECOR_BITS))
        return 0;
    unsigned ul = (unsigned)wsap_vtcore_attr_underline(attrs);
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

/* Faint applies only when a cell draws a glyph or a decoration. */
static inline uint16_t faint_flag(uint16_t attrs, uint16_t flags)
{
    bool marks = !(flags & WUI_TK_CELL_BLANK) || (flags & WUI_TK_CELL_DECOR_MASK);
    return (attrs & WSAP_VTCORE_ATTR_FAINT) && marks ? WUI_TK_CELL_FAINT : 0;
}

/* Keep grapheme cluster expansion and interning out of line so LTO does not
 * pull locking or stack frames into the hot cell loop. */
static WALK_NOINLINE uint32_t resolve_cluster_glyph(const struct terminal_frame *f,
                                                    wui_tk_font_session *fonts,
                                                    uint32_t text)
{
    return terminal_frame_glyph(f, fonts, text);
}

/* Resolves only text, style, and flags from a wide head when a sub-row slice
 * begins on its trailing column, avoiding recursion in the cell loop. */
static WALK_NOINLINE void translate_wide_head_for_tail(
    const struct terminal_frame *f, wui_tk_font_session *fonts,
    const struct wsap_vtcore_cell *head, uint16_t hidden_mask,
    wui_tk_grid_cell *out)
{
    if (head->text == 0) {
        out->text = ' ';
        out->style = 0;
        out->flags = WUI_TK_CELL_BLANK | WUI_TK_CELL_WIDE_TAIL;
        return;
    }
    out->style = cell_style(head);
    uint32_t text = (head->text & WSAP_VTCORE_TEXT_CLUSTER)
                        ? resolve_cluster_glyph(f, fonts, head->text)
                        : head->text;
    out->text = text;
    if (head->attrs & hidden_mask) {
        out->flags = WUI_TK_CELL_BLANK | WUI_TK_CELL_WIDE_TAIL;
        return;
    }
    uint16_t flags = (uint16_t)(decor_flags(head->attrs) | WUI_TK_CELL_WIDE);
    if (text <= ' ')
        flags |= WUI_TK_CELL_BLANK;
    flags |= faint_flag(head->attrs, flags);
    out->flags = (uint16_t)((flags & ~WUI_TK_CELL_WIDE) | WUI_TK_CELL_WIDE_TAIL);
}

static inline struct wsap_vtcore_span cursor_span(
    const struct wsap_vtcore_cell *cells, int32_t cols, int x)
{
    struct wsap_vtcore_span s = { .begin = x, .end = x + 1 };
    if (!cells)
        return s;
    if (cells[x].width == 2 && x + 1 < cols && cells[x + 1].width == 0)
        s.end = x + 2;
    else if (cells[x].width == 0 && x > 0 && cells[x - 1].width == 2)
        s.begin = x - 1;
    return s;
}

/* Applies reverse video, selection, and cursor policy in that order after
 * cell translation completes so policy state stays off the hot cell loop. */
static WALK_NOINLINE void apply_policy_row(
    const struct terminal_frame *f, const struct wsap_vtcore_cell *cells,
    int32_t cols, int32_t row, int32_t c0, int32_t c1,
    wui_tk_grid_cell *out_cells)
{
    int32_t n = c1 - c0;
    if (f->reverse_video) {
        for (int32_t i = 0; i < n; i++) {
            uint32_t fg = out_cells[i].fg;
            out_cells[i].fg = out_cells[i].bg;
            out_cells[i].bg = fg;
        }
    }
    if (f->has_selection) {
        struct wsap_vtcore_span sel = wsap_vtcore_snapshot_row_selection(f->source, row);
        if (sel.begin < 0)
            sel.begin = 0;
        if (sel.end > cols)
            sel.end = cols;
        if (sel.begin < sel.end) {
            int32_t s0 = sel.begin > c0 ? sel.begin : c0;
            int32_t s1 = sel.end < c1 ? sel.end : c1;
            if (s0 < s1) {
                uint32_t sel_fg = terminal_frame_selection_fg(f);
                uint32_t sel_bg = terminal_frame_selection_bg(f);
                for (int32_t col = s0; col < s1; col++) {
                    out_cells[col - c0].fg = sel_fg;
                    out_cells[col - c0].bg = sel_bg;
                }
            }
        }
    }
    if (f->cursor_y == row && f->cursor_x >= 0 && f->cursor_x < cols) {
        bool block = false;
        uint16_t cur_first = 0;
        uint16_t cur_rest = 0;
        struct wsap_vtcore_span cur = { 0 };
        switch (f->cursor_style) {
        case WSAP_VTCORE_CURSOR_BLOCK:
            block = true;
            cur = cursor_span(cells, cols, f->cursor_x);
            break;
        case WSAP_VTCORE_CURSOR_BAR:
            cur_first = WUI_TK_CELL_CURSOR_BAR;
            cur = cursor_span(cells, cols, f->cursor_x);
            break;
        case WSAP_VTCORE_CURSOR_UNDERLINE:
            cur_first = cur_rest = WUI_TK_CELL_CURSOR_UNDERLINE;
            cur = cursor_span(cells, cols, f->cursor_x);
            break;
        default:
            return;
        }
        int32_t k0 = cur.begin > c0 ? cur.begin : c0;
        int32_t k1 = cur.end < c1 ? cur.end : c1;
        if (k0 < k1) {
            uint32_t cur_color = f->cursor_color;
            uint32_t default_bg = f->default_bg;
            for (int32_t col = k0; col < k1; col++) {
                wui_tk_grid_cell *rc = &out_cells[col - c0];
                if (block) {
                    rc->fg = rc->bg == cur_color ? default_bg : rc->bg;
                    rc->bg = cur_color;
                }
                rc->flags |= col == cur.begin ? cur_first : cur_rest;
            }
        }
    }
}

/* Keep the out-of-range blank fill out of line so auto-vectorizing that loop
 * does not force 64-byte stack realignment in the hot term_read_row prologue. */
static WALK_NOINLINE void fill_blank_row(
    const struct terminal_frame *f, int32_t cols, int32_t row,
    int32_t c0, int32_t c1, wui_tk_grid_cell *out_cells)
{
    uint32_t fg = f->default_fg;
    uint32_t bg = f->default_bg;
    int32_t n = c1 - c0;
    for (int32_t i = 0; i < n; i++) {
        out_cells[i].fg = fg;
        out_cells[i].bg = bg;
        out_cells[i].text = ' ';
        out_cells[i].ul = 0;
        out_cells[i].style = 0;
        out_cells[i].flags = WUI_TK_CELL_BLANK;
    }
    if (f->reverse_video || f->has_selection || f->cursor_y == row)
        apply_policy_row(f, NULL, cols, row, c0, c1, out_cells);
}

void term_read_row(const void *source, wui_tk_font_session *fonts, int32_t row,
                   int32_t c0, int32_t c1, wui_tk_grid_cell *out_cells)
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

    const struct wsap_vtcore_cell *cells = terminal_frame_row(f, row);
    if (!cells) {
        fill_blank_row(f, cols, row, c0, c1, out_cells);
        return;
    }

    const struct wsap_vtcore_view *view = wsap_vtcore_snapshot_view(f->source);
    const uint32_t *palette = (view && view->palette) ? view->palette : zero_palette;
    const wsap_vtcore_color *ul = wsap_vtcore_snapshot_row_underline_colors(f->source, row);
    const uint32_t default_fg = f->default_fg;
    const uint32_t default_bg = f->default_bg;
    const uint16_t hidden_mask = (uint16_t)(WSAP_VTCORE_ATTR_CONCEAL |
                                            (f->blink_on ? 0u : WSAP_VTCORE_ATTR_BLINK));
    const uint16_t special_mask = (uint16_t)(ATTR_DECOR_BITS | WSAP_VTCORE_ATTR_FAINT |
                                             WSAP_VTCORE_ATTR_EMOJI | WSAP_VTCORE_ATTR_TEXT |
                                             hidden_mask);

    /* Maintain two loop invariants: (last_fg, last_bg) always equals the
     * resolved colors of (last_raw_fg, last_raw_bg), and whenever
     * prev_shapeable is true those raw colors equal the raw colors in
     * cells[col - 1] so color changes detect shape breaks without re-reading
     * the previous cell. */
    wsap_vtcore_color last_raw_fg = WSAP_VTCORE_COLOR_FG;
    wsap_vtcore_color last_raw_bg = WSAP_VTCORE_COLOR_BG;
    uint32_t last_fg = palette[WSAP_VTCORE_PALETTE_FG];
    uint32_t last_bg = palette[WSAP_VTCORE_PALETTE_BG];
    bool prev_shapeable = false;
    if (c0 > 0) {
        const struct wsap_vtcore_cell *p = &cells[c0 - 1];
        if (p->width != 0 && p->width != 2 && p->text != 0) {
            uint32_t pt = (p->text & WSAP_VTCORE_TEXT_CLUSTER)
                              ? resolve_cluster_glyph(f, fonts, p->text)
                              : p->text;
            prev_shapeable = pt > ' ' && pt < WUI_TK_GRAPHEME_HANDLE_BASE;
        }
        if (prev_shapeable) {
            last_raw_fg = p->fg;
            last_raw_bg = p->bg;
            last_fg = resolve_color(palette, last_raw_fg);
            last_bg = resolve_color(palette, last_raw_bg);
        }
    }

    wui_tk_grid_cell *out = out_cells;
    int32_t col = c0;
    while (col < c1) {
        const struct wsap_vtcore_cell *c = &cells[col];

        if (c->width == 1 && !(c->attrs & special_mask) &&
            c->fg == last_raw_fg && c->bg == last_raw_bg &&
            (c->text - 1u) < WUI_TK_GRAPHEME_HANDLE_BASE - 1u) {
            uint32_t last_text;
            do {
                uint32_t text = c->text;
                last_text = text;
                out->fg = last_fg;
                out->bg = last_bg;
                out->text = text;
                out->ul = 0;
                out->style = (uint16_t)(c->attrs & ATTR_VARIANT_BITS);
                out->flags = text <= ' ' ? WUI_TK_CELL_BLANK : 0;
                out++;
                col++;
                if (col >= c1)
                    goto done_cells;
                c = &cells[col];
            } while (c->width == 1 && !(c->attrs & special_mask) &&
                     c->fg == last_raw_fg && c->bg == last_raw_bg &&
                     (c->text - 1u) < WUI_TK_GRAPHEME_HANDLE_BASE - 1u);
            prev_shapeable = last_text > ' ';
        }

        if (c->width != 0 && c->text == 0) {
            out->fg = default_fg;
            out->bg = default_bg;
            out->text = ' ';
            out->ul = 0;
            out->style = 0;
            out->flags = (uint16_t)((c->width == 2 ? WUI_TK_CELL_WIDE : 0) |
                                    WUI_TK_CELL_BLANK);
            prev_shapeable = false;
            out++;
            col++;
            continue;
        }

        bool color_changed = false;
        if (c->fg != last_raw_fg) {
            last_raw_fg = c->fg;
            last_fg = resolve_color(palette, c->fg);
            color_changed = true;
        }
        if (c->bg != last_raw_bg) {
            last_raw_bg = c->bg;
            last_bg = resolve_color(palette, c->bg);
            color_changed = true;
        }

        if (c->width == 1 && !(c->attrs & special_mask) &&
            (c->text - 1u) < WUI_TK_GRAPHEME_HANDLE_BASE - 1u) {
            uint32_t text = c->text;
            bool is_shape = text > ' ';
            out->fg = last_fg;
            out->bg = last_bg;
            out->text = text;
            out->ul = 0;
            out->style = (uint16_t)(c->attrs & ATTR_VARIANT_BITS);
            out->flags = !is_shape
                             ? WUI_TK_CELL_BLANK
                             : (prev_shapeable ? WUI_TK_CELL_SHAPE_BREAK : 0);
            prev_shapeable = is_shape;
            out++;
            col++;
            continue;
        }

        if (c->width == 0) {
            uint16_t flags;
            if (col == 0 || cells[col - 1].width != 2) {
                out->text = ' ';
                out->style = cell_style(c);
                if (c->attrs & hidden_mask) {
                    flags = WUI_TK_CELL_BLANK;
                } else {
                    flags = (uint16_t)(decor_flags(c->attrs) | WUI_TK_CELL_BLANK);
                    flags |= faint_flag(c->attrs, flags);
                }
            } else if (col > c0) {
                out->text = out[-1].text;
                out->style = out[-1].style;
                flags = (uint16_t)((out[-1].flags & ~(WUI_TK_CELL_WIDE | WUI_TK_CELL_UL_COLOR)) |
                                   WUI_TK_CELL_WIDE_TAIL);
            } else {
                translate_wide_head_for_tail(f, fonts, &cells[col - 1], hidden_mask, out);
                flags = out->flags;
            }
            uint32_t ul_color = 0;
            if ((flags & WUI_TK_CELL_UNDERLINE_MASK) && ul) {
                wsap_vtcore_color uc = ul[col];
                if (uc != WSAP_VTCORE_COLOR_NONE) {
                    ul_color = resolve_color(palette, uc);
                    flags |= WUI_TK_CELL_UL_COLOR;
                }
            }
            out->fg = last_fg;
            out->bg = last_bg;
            out->ul = ul_color;
            out->flags = flags;
            prev_shapeable = false;
            out++;
            col++;
            continue;
        }

        uint16_t width_flag = c->width == 2 ? WUI_TK_CELL_WIDE : 0;
        uint32_t text = (c->text & WSAP_VTCORE_TEXT_CLUSTER)
                            ? resolve_cluster_glyph(f, fonts, c->text)
                            : c->text;
        uint16_t style = cell_style(c);
        uint16_t flags;
        if (c->attrs & hidden_mask) {
            flags = (uint16_t)(width_flag | WUI_TK_CELL_BLANK);
        } else {
            flags = (uint16_t)(decor_flags(c->attrs) | width_flag);
            if (text <= ' ')
                flags |= WUI_TK_CELL_BLANK;
            flags |= faint_flag(c->attrs, flags);
        }
        bool is_shape = text > ' ' && text < WUI_TK_GRAPHEME_HANDLE_BASE && !width_flag;
        if (is_shape && prev_shapeable && color_changed)
            flags |= WUI_TK_CELL_SHAPE_BREAK;
        uint32_t ul_color = 0;
        if ((flags & WUI_TK_CELL_UNDERLINE_MASK) && ul) {
            wsap_vtcore_color uc = ul[col];
            if (uc != WSAP_VTCORE_COLOR_NONE) {
                ul_color = resolve_color(palette, uc);
                flags |= WUI_TK_CELL_UL_COLOR;
            }
        }
        out->fg = last_fg;
        out->bg = last_bg;
        out->text = text;
        out->ul = ul_color;
        out->style = style;
        out->flags = flags;
        prev_shapeable = is_shape;
        out++;
        col++;
    }

done_cells:
    if (f->reverse_video || f->has_selection || f->cursor_y == row)
        apply_policy_row(f, cells, cols, row, c0, c1, out_cells);
}
