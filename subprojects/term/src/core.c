#include "compat.h"
#include "core.h"
#include "kernels.h"
#include "marks.h"
#include "pen.h"
#include "rect.h"
#include "screen.h"
#include "text/run.h"
#include "unicode/grapheme.h"
#include "unicode/unicode.h"
#include "unicode/utf8.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static inline int glyph_width(int width, uint16_t flags)
{
    return !(flags & CELL_TEXT) && (width == 2 || (flags & CELL_EMOJI)) ? 2 : 1;
}

void wsap_vtcore_sc_print_glyph(struct wsap_vtcore *t, uint32_t cp, int width, uint16_t flags)
{
    if (WSAP_VTCORE_EXPECT(wsap_vtcore_grapheme_is_handle(cp), 0)) {
        int cached_w;
        uint16_t cached_pres;
        if (wsap_vtcore_gstore_get_metrics(t->gstore, cp, &cached_w, &cached_pres)) {
            flags = (uint16_t)((flags & ~(CELL_EMOJI | CELL_TEXT)) | cached_pres);
            width = cached_w;
        } else {
            uint32_t cps[WSAP_VTCORE_GRAPHEME_MAX_LEN];
            int len = wsap_vtcore_gstore_expand(t->gstore, cp, cps, WSAP_VTCORE_GRAPHEME_MAX_LEN);
            width = wsap_vtcore_cluster_width(cps, len, &flags);
            wsap_vtcore_gstore_set_metrics(t->gstore, cp, width, flags & (CELL_EMOJI | CELL_TEXT));
        }
    } else {
        width = glyph_width(width > 0 ? width : wsap_vtcore_text_class(cp), flags);
    }

    if (WSAP_VTCORE_EXPECT(t->edge == EDGE_WRAP, 0)) {
        row_set_wrapped(wsap_vtcore_row(t, t->cursor_y), true);
        sc_linefeed(t, 1);
        t->cursor_x = t->lr_margin_mode ? t->left_margin : 0;
        t->edge = EDGE_NONE;
    }

    int p = phys_row(t, t->cursor_y);
    struct cell *row = row_cells(t, p);
    struct srow *srow = &t->scr.slot[p];
    int cx = t->cursor_x;
    int cols = t->cols;
    int right = t->lr_margin_mode ? lr_right_limit(t) : cols - 1;
    /* A double-size row ignores the left and right margins. Only setting
     * DECLRMM resets rows to single width, and it resets the current screen
     * alone, so a screen switch can bring a double-size row back. */
    if (WSAP_VTCORE_EXPECT(srow->flags & RF_LINE_SIZE, 0)) {
        right = line_last_col(cols);
        if (cx > right)
            cx = t->cursor_x = right;
    }

    if (WSAP_VTCORE_EXPECT(width == 2 && cols > 1 && cx == right && t->autowrap, 0)) {
        sc_graphics_overwrite(t, srow, cx, t->cursor_y, 1);
        wsap_vtcore_row_fill_gap(srow, cx);
        if (WSAP_VTCORE_EXPECT(srow->flags & RF_WIDE, 0))
            clear_wide_edges(row, cx, right + 1, srow->len);
        row[cx] = (struct cell){ ' ', WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG, CELL_WRAP_PAD, 0 };
        /* The pad sits at the right margin. It joins the row, and the cells
         * after it keep their state. */
        if (srow->len < cx + 1)
            srow->len = (uint16_t)(cx + 1);
        srow->version++;
        row_set_wrapped(srow, true);
        sc_linefeed(t, 1);
        t->cursor_x = t->lr_margin_mode ? t->left_margin : 0;
        t->edge = EDGE_NONE;
        p = phys_row(t, t->cursor_y);
        row = row_cells(t, p);
        srow = &t->scr.slot[p];
        cx = t->cursor_x;
        right = t->lr_margin_mode ? lr_right_limit(t) : cols - 1;
        if (WSAP_VTCORE_EXPECT(srow->flags & RF_LINE_SIZE, 0))
            right = line_last_col(cols);
    }

    int span = width > right + 1 - cx ? 1 : width;
    if (wsap_vtcore_grapheme_is_handle(cp))
        srow->flags |= RF_CLUSTER;
    if (span == 2) {
        flags |= CELL_WIDE;
        srow->flags |= RF_WIDE;
    } else {
        flags &= ~CELL_WIDE;
    }
    wsap_vtcore_row_fill_gap(srow, cx);
    if (WSAP_VTCORE_EXPECT(t->insert_mode, 0)) {
        int shift_end = srow->len < right + 1 ? srow->len : right + 1;
        int move = shift_end - cx;
        int max_move = right + 1 - cx - span;
        if (move > max_move)
            move = max_move;
        if (move > 0) {
            memmove(&row[cx + span], &row[cx], (size_t)move * sizeof(struct cell));
            /* Cells move only up to the right margin. A row that already ends
             * past the margin keeps its length, and the cells beyond it do not
             * move. */
            if (srow->len <= right) {
                int new_len = srow->len + span;
                srow->len = (uint16_t)(new_len > right + 1 ? right + 1 : new_len);
            }
            if (WSAP_VTCORE_EXPECT(srow->flags & RF_WIDE, 0))
                repair_wide_row(row, right, right + 1, cols, srow->len);
        }
    }
    if (WSAP_VTCORE_EXPECT(srow->flags & RF_WIDE, 0))
        clear_wide_edges(row, cx, cx + span, srow->len);
    sc_graphics_overwrite(t, srow, cx, t->cursor_y,
                          t->insert_mode ? right + 1 - cx : span);

    uint32_t fg = t->inverse ? t->cur_bg : t->cur_fg;
    uint32_t bg = t->inverse ? t->cur_fg : t->cur_bg;
    write_cell_span(row, cx, (struct cell){ cp, fg, bg, flags, t->cur_pad }, span);
    if (cx + span > srow->len)
        srow->len = (uint16_t)(cx + span);
    srow->version++;
    t->last_char = cp;

    if (cx + span <= right) {
        t->cursor_x = cx + span;
        t->edge = EDGE_NONE;
    } else {
        t->cursor_x = right;
        sc_reach_margin(t);
    }
}

static inline struct cell *last_written_cell(struct wsap_vtcore *t)
{
    int x = t->cursor_x - (t->edge == EDGE_NONE);
    if (t->lr_margin_mode && x < t->left_margin)
        return NULL;

    struct srow *srow = wsap_vtcore_row(t, t->cursor_y);
    if (x < 0 || x >= srow->len)
        return NULL;
    int p = phys_row(t, t->cursor_y);
    struct cell *row = row_cells(t, p);
    if ((srow->flags & RF_LINE_SIZE) && x >= line_visible_len(row, srow->len, t->cols))
        return NULL;
    if (x > 0 && (row[x].flags & CELL_TRAIL))
        x--;
    return &row[x];
}

bool wsap_vtcore_sc_extend_cluster(struct wsap_vtcore *t, uint32_t cp, int klass)
{
    if (!can_extend_cluster(t->last_char, cp, klass))
        return false;

    struct cell *prev = last_written_cell(t);
    uint32_t cps[WSAP_VTCORE_GRAPHEME_MAX_LEN];
    if (!prev || prev->c < ' ' || (prev->flags & CELL_WRAP_PAD))
        return false;
    int len = wsap_vtcore_gstore_expand(t->gstore, prev->c, cps, WSAP_VTCORE_GRAPHEME_MAX_LEN);
    if (!t->after_prepend && cps[len - 1] >= 0x600 && wsap_vtcore_text_prepend(cps[len - 1]))
        return false;
    if (!wsap_vtcore_cluster_joins(cps, len, cp))
        return false;
    if (len >= WSAP_VTCORE_GRAPHEME_MAX_LEN)
        return true;
    cps[len++] = cp;

    uint32_t handle = wsap_vtcore_gstore_intern(t->gstore, cps, len);
    if (!wsap_vtcore_grapheme_is_handle(handle))
        return true;
    struct srow *srow = wsap_vtcore_row(t, t->cursor_y);
    struct cell *row = srow->cells;
    int x = (int)(prev - row);
    int span = (prev->flags & CELL_WIDE) && x + 1 < t->cols ? 2 : 1;
    struct cell cell = *prev;
    int width = wsap_vtcore_cluster_width(cps, len, &cell.flags);
    wsap_vtcore_gstore_set_metrics(t->gstore, handle, width, cell.flags & (CELL_EMOJI | CELL_TEXT));
    int right = (srow->flags & RF_LINE_SIZE) ? line_last_col(t->cols)
                : (t->lr_margin_mode && x <= t->right_margin) ? t->right_margin
                : t->cols - 1;
    t->last_char = handle;
    if (width == span && x + span <= right + 1 &&
        (t->edge != EDGE_NONE || t->cursor_x == x + span)) {
        cell.c = handle;
        write_cell_span(row, x, cell, span);
        srow->flags |= RF_CLUSTER;
        srow->version++;
        if (x + span <= right) {
            t->cursor_x = x + span;
            t->edge = EDGE_NONE;
        } else {
            t->cursor_x = right;
            sc_reach_margin(t);
        }
        return true;
    }
    if (srow->len == x + span) {
        fill_cells(prev, span, WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG);
        srow->len = (uint16_t)x;
    } else {
        fill_cells(prev, span, cell.fg, cell.bg);
    }
    t->cursor_x = x;
    t->edge = EDGE_NONE;
    bool insert_mode = t->insert_mode;
    t->insert_mode = false;
    wsap_vtcore_sc_print_glyph(t, t->last_char, -1,
                   cell.flags & ~(CELL_WIDE | CELL_EMOJI | CELL_TEXT));
    t->insert_mode = insert_mode;

    // The cluster keeps the colors and the extended style of its base cell.
    prev = last_written_cell(t);
    if (prev) {
        row = row_cells(t, phys_row(t, t->cursor_y));
        prev->fg = cell.fg;
        prev->bg = cell.bg;
        prev->pad = cell.pad;
        if ((prev->flags & CELL_WIDE) && prev < row + t->cols - 1) {
            prev[1].fg = cell.fg;
            prev[1].bg = cell.bg;
            prev[1].pad = cell.pad;
        }
    }
    return true;
}

static void push_blank_lines(struct wsap_vtcore *t, size_t n)
{
    if (screen_has_history(t)) {
        wsap_vtcore_hist_push_blank(&t->hist, n);
    } else {
        t->scr.top_id += n;
        t->scr.top_seg = 0;
    }
}

static void scroll_up_bce(struct wsap_vtcore *t, size_t count)
{
    size_t rows = (size_t)t->rows;
    if (t->alternate || count <= rows) {
        for (size_t i = count < rows ? count : rows; i > 0; i--)
            wsap_vtcore_screen_scroll_up(t);
        return;
    }
    size_t rem = count - rows;
    if (!erase_is_blank(t)) {
        size_t keep = screen_has_history(t) ? t->hist.line_limit : 0;
        for (size_t i = rows + (rem < keep ? rem : keep); i > 0; i--)
            wsap_vtcore_screen_scroll_up(t);
        return;
    }
    bool skip = screen_has_history(t) && rem >= t->hist.line_limit;
    if (!skip && !hist_is_open(&t->hist)) {
        skip = true;
        for (size_t y = 0; y < rows && skip; y++)
            skip = t->scr.slot[y].len == 0 && !(t->scr.slot[y].flags & (RF_WRAPPED | RF_MARKS)) &&
                   !(t->scr.slot[y].uid & GRAPHICS_ROW_BIT);
    }
    if (skip) {
        for (size_t y = 0; y < rows; y++)
            screen_new_row(t, &t->scr.slot[y]);
        push_blank_lines(t, count);
    } else {
        for (size_t i = 0; i < rows; i++)
            wsap_vtcore_screen_scroll_up(t);
        push_blank_lines(t, rem);
    }
    t->prompt_y = -1;
    clamp_selection_after_scroll(t);
    t->full_gen++;
}

static void linefeed_slow(struct wsap_vtcore *t, size_t n)
{
    if (n == 0)
        return;
    t->edge = EDGE_NONE;
    raw_row(t, t->cursor_y)->version++;

    if (t->cursor_y > t->scroll_bottom) {
        size_t room = (size_t)(t->rows - 1 - t->cursor_y);
        size_t down = n <= room ? n : room;
        t->cursor_y += (int)down;
        return;
    }

    size_t down = (size_t)(t->scroll_bottom - t->cursor_y);
    if (n <= down) {
        t->cursor_y += (int)n;
        return;
    }

    size_t scroll = n - down;
    t->cursor_y = t->scroll_bottom;

    if (WSAP_VTCORE_EXPECT(t->lr_margin_mode, 0)) {
        /* Outside the left and right margins, a line feed stops at the
         * bottom margin. Inside them, it scrolls only the cells between the
         * margins, and no row goes into the history. */
        if (!lr_col_in_margins(t, t->cursor_x))
            return;
        if (t->lr_partial) {
            /* Scroll one row at a time. A burst of line feeds in one write
             * must leave the same rows as the same line feeds one by one. */
            int height = t->scroll_bottom - t->scroll_top + 1;
            int count = scroll > (size_t)height ? height : (int)scroll;
            for (int i = 0; i < count; i++)
                wsap_vtcore_screen_scroll_rect(t, t->scroll_top, t->scroll_bottom,
                                               t->left_margin, t->right_margin, 1, false);
            return;
        }
    }

    if (WSAP_VTCORE_EXPECT(t->scroll_top == 0 && t->scroll_bottom == t->rows - 1, 1)) {
        if (WSAP_VTCORE_EXPECT(scroll == 1, 1))
            wsap_vtcore_screen_scroll_up(t);
        else
            scroll_up_bce(t, scroll);
    } else if (t->scroll_top > 0 || t->alternate) {
        int height = t->scroll_bottom - t->scroll_top + 1;
        if (height <= 0) height = 1;
        int count = scroll > (size_t)height ? height : (int)scroll;
        wsap_vtcore_screen_scroll_region(t, t->scroll_top, t->scroll_bottom, count, false, false);
    } else {
        int height = t->scroll_bottom - t->scroll_top + 1;
        if (height <= 0) height = 1;
        if (scroll <= (size_t)height) {
            wsap_vtcore_screen_scroll_region(t, t->scroll_top, t->scroll_bottom, (int)scroll, false, true);
        } else {
            wsap_vtcore_screen_scroll_region(t, t->scroll_top, t->scroll_bottom, height, false, true);
            size_t rem = scroll - (size_t)height;
            if (erase_is_blank(t)) {
                push_blank_lines(t, rem);
                clamp_selection_after_scroll(t);
            } else {
                size_t cap = t->hist.line_limit > 0 ? t->hist.line_limit : 1;
                if (rem > cap)
                    rem = cap;
                while (rem > 0) {
                    int chunk = rem > (size_t)height ? height : (int)rem;
                    wsap_vtcore_screen_scroll_region(t, t->scroll_top, t->scroll_bottom, chunk, false, true);
                    rem -= (size_t)chunk;
                }
            }
        }
    }
}

/* A burst of n line feeds must leave the cursor where n single line feeds
 * leave it. Each single line feed that lands on a double-size row moves the
 * cursor to the last visible column. The burst passes the rows below the
 * cursor before it scrolls, and each scroll brings a new single-width row. */
static void linefeed_pass_double_rows(struct wsap_vtcore *t, size_t n)
{
    int limit = t->cursor_y > t->scroll_bottom ? t->rows - 1 : t->scroll_bottom;
    int end = (size_t)(limit - t->cursor_y) < n ? limit : t->cursor_y + (int)n;
    for (int y = t->cursor_y + 1; y <= end; y++) {
        if (row_is_double(t, y)) {
            t->cursor_x = line_last_col(t->cols);
            return;
        }
    }
}

void wsap_vtcore_sc_linefeed_slow(struct wsap_vtcore *t, size_t n)
{
    if (WSAP_VTCORE_EXPECT(n > 1 && t->cursor_x > line_last_col(t->cols), 0))
        linefeed_pass_double_rows(t, n);
    linefeed_slow(t, n);
    line_clamp_cursor(t);
}

/* Forward tabs stop at the right margin when starting inside it; backward
 * tabs stop at the left margin only in origin mode. */
static inline void tab_clamp_margins(struct wsap_vtcore *t, int before)
{
    if (WSAP_VTCORE_EXPECT(!t->lr_margin_mode, 1))
        return;
    if (t->cursor_x > before && before <= t->right_margin && t->cursor_x > t->right_margin)
        t->cursor_x = t->right_margin;
    else if (t->origin_mode && t->cursor_x < before && t->cursor_x < t->left_margin)
        t->cursor_x = t->left_margin;
}

/* Reverse wraparound, as xterm CursorBack does it. Each step moves one
 * column left. A step from the left limit goes to the right limit of the
 * previous row. A pending wrap uses the first step. Mode 45 enters only a row
 * that wrapped into the current row. Mode 1045 enters any row, and it goes
 * from the top margin to the bottom margin. The cursor never leaves the
 * screen. If no row can be entered, the cursor stops at the left limit.
 */
void wsap_vtcore_sc_cursor_back(struct wsap_vtcore *t, int n)
{
    bool ext = t->reverse_wrap_ext;
    int left = lr_left_limit(t);
    int right = t->lr_margin_mode ? t->right_margin : t->cols - 1;
    int top = t->scroll_top, bottom = t->scroll_bottom;
    int x = t->cursor_x, y = t->cursor_y;
    int64_t count = (int64_t)n - (t->edge == EDGE_WRAP ? 1 : 0);
    /* In mode 1045, one turn through the scroll region comes back to the same
     * cell. */
    int64_t turn = (int64_t)(bottom - top + 1) * (right - left + 1);
    while (count > x - left) {
        int prev;
        if (ext && y == top)
            prev = bottom;
        else if (y > 0 && (ext || (t->scr.slot[phys_row(t, y - 1)].flags & RF_WRAPPED)))
            prev = y - 1;
        else
            break;
        count -= x - left + 1;
        x = right;
        y = prev;
        if (ext && y >= top && y <= bottom)
            count %= turn;
    }
    sc_move(t, count > x - left ? left : x - (int)count, y);
}

void wsap_vtcore_sc_tab(struct wsap_vtcore *t, int n)
{
    int before = t->cursor_x;
    int dir = n >= 0 ? 1 : -1;
    int count = n >= 0 ? n : -n;
    if (count > t->cols) count = t->cols;
    int max_col = cursor_last_col(t);
    if (!t->custom_tabs) {
        if (dir > 0) {
            int next = (t->cursor_x & ~7) + (count << 3);
            t->cursor_x = next < max_col ? next : max_col;
        } else {
            int prev = t->cursor_x > 0 ? (((t->cursor_x - 1) & ~7) - ((count - 1) << 3)) : 0;
            t->cursor_x = prev > 0 ? prev : 0;
        }
        tab_clamp_margins(t, before);
        if (t->cursor_x != before) t->edge = EDGE_NONE;
        raw_row(t, t->cursor_y)->version++;
        return;
    }
    int cur_col = t->cursor_x;
    if (dir > 0) {
        int max_w = max_col >> 6;
        while (count-- > 0 && cur_col < max_col) {
            int x = cur_col + 1;
            int w = x >> 6;
            uint64_t mask = ~0ULL << (x & 63);
            uint64_t word = t->tabs[w] & mask;
            if (word) {
                cur_col = (w << 6) + wsap_vtcore_ctz64(word);
            } else {
                bool found = false;
                while (++w <= max_w) {
                    word = t->tabs[w];
                    if (word) {
                        cur_col = (w << 6) + wsap_vtcore_ctz64(word);
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    cur_col = max_col;
                    break;
                }
            }
            if (cur_col >= max_col) {
                cur_col = max_col;
                break;
            }
        }
    } else {
        while (count-- > 0 && cur_col > 0) {
            int x = cur_col - 1;
            int w = x >> 6;
            int b = x & 63;
            uint64_t mask = (b == 63) ? ~0ULL : ((1ULL << (b + 1)) - 1);
            uint64_t word = t->tabs[w] & mask;
            if (word) {
                cur_col = (w << 6) + 63 - wsap_vtcore_clz64(word);
            } else {
                bool found = false;
                while (--w >= 0) {
                    word = t->tabs[w];
                    if (word) {
                        cur_col = (w << 6) + 63 - wsap_vtcore_clz64(word);
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    cur_col = 0;
                    break;
                }
            }
            if (cur_col <= 0) {
                cur_col = 0;
                break;
            }
        }
    }
    t->cursor_x = cur_col;
    tab_clamp_margins(t, before);
    if (t->cursor_x != before) t->edge = EDGE_NONE;
    raw_row(t, t->cursor_y)->version++;
}

#define CELL_SGR_FLAGS (CELL_BOLD | CELL_FAINT | CELL_ITALIC | \
    CELL_STRIKE | CELL_OVERLINE | CELL_ANY_UNDERLINE)

enum deccara_color_src { DECCARA_SRC_CUR_FG = 0, DECCARA_SRC_CUR_BG = 1, DECCARA_SRC_CONST = 2 };

struct deccara_plan {
    uint16_t clear_flags;
    uint16_t set_flags;
    uint32_t const_fg;
    uint32_t const_bg;
    uint8_t fg_src;
    uint8_t bg_src;
    /* Swap the colors after the color changes. A cell has no inverse flag:
     * the swap is the only way to show it. */
    bool reverse;
    /* DECRARA: flags to toggle, and toggle the underline. */
    bool toggle_ul;
    uint16_t toggle_flags;
    /* Blink and conceal live in the pad field (CELL_EXT_*). */
    uint16_t clear_pad, set_pad, toggle_pad;
};

#define CARA_PAD (CELL_EXT_BLINK | CELL_EXT_CONCEAL)

/* Precomputes SGR modifications once for the whole rectangular area. */
static void deccara_plan_init(struct deccara_plan *p, const struct csi *csi, int first)
{
    p->clear_flags = 0;
    p->set_flags = 0;
    p->const_fg = WSAP_VTCORE_COLOR_FG;
    p->const_bg = WSAP_VTCORE_COLOR_BG;
    p->fg_src = DECCARA_SRC_CUR_FG;
    p->bg_src = DECCARA_SRC_CUR_BG;
    p->reverse = false;
    p->toggle_ul = false;
    p->toggle_flags = 0;
    p->clear_pad = p->set_pad = p->toggle_pad = 0;

    if (first >= csi->nparams) {
        p->clear_flags = CELL_SGR_FLAGS;
        p->clear_pad = CARA_PAD;
        p->fg_src = DECCARA_SRC_CONST;
        p->bg_src = DECCARA_SRC_CONST;
        return;
    }

    for (int i = first, next; i < csi->nparams; i = next) {
        int v = csi->params[i];
        uint32_t color;
        bool ok;
        next = sgr_group_end(csi->nparams, csi->subparams, i);
        switch (v) {
        case 0:
            p->clear_flags = CELL_SGR_FLAGS;
            p->set_flags = 0;
            p->fg_src = DECCARA_SRC_CONST;
            p->bg_src = DECCARA_SRC_CONST;
            p->const_fg = WSAP_VTCORE_COLOR_FG;
            p->const_bg = WSAP_VTCORE_COLOR_BG;
            p->reverse = false;
            p->clear_pad = CARA_PAD;
            p->set_pad = 0;
            break;
        case 5: case 6: p->set_pad |= CELL_EXT_BLINK; p->clear_pad &= (uint16_t)~CELL_EXT_BLINK; break;
        case 8: p->set_pad |= CELL_EXT_CONCEAL; p->clear_pad &= (uint16_t)~CELL_EXT_CONCEAL; break;
        case 25: p->clear_pad |= CELL_EXT_BLINK; p->set_pad &= (uint16_t)~CELL_EXT_BLINK; break;
        case 28: p->clear_pad |= CELL_EXT_CONCEAL; p->set_pad &= (uint16_t)~CELL_EXT_CONCEAL; break;
        case 1: p->set_flags |= CELL_BOLD; p->clear_flags &= (uint16_t)~CELL_BOLD; break;
        case 2: p->set_flags |= CELL_FAINT; p->clear_flags &= (uint16_t)~CELL_FAINT; break;
        case 3: p->set_flags |= CELL_ITALIC; p->clear_flags &= (uint16_t)~CELL_ITALIC; break;
        case 4: {
            int style = next > i + 1 ? csi->params[i + 1] : 1;
            if ((unsigned)style > 5u) style = 1;
            p->clear_flags |= CELL_ANY_UNDERLINE;
            p->set_flags = (uint16_t)((p->set_flags & ~CELL_ANY_UNDERLINE) | wsap_vtcore_ul_flags[style]);
            break;
        }
        case 7:
            /* SGR 7 swaps the colors once, after the color changes. The
             * order of the parameters does not matter, and 7;7 is the same
             * as 7. A second DECCARA swaps the colors again, because a cell
             * has no inverse flag to set. SGR 27 cannot know which cells to
             * swap back, so it does nothing. */
            p->reverse = true;
            break;
        case 9: p->set_flags |= CELL_STRIKE; p->clear_flags &= (uint16_t)~CELL_STRIKE; break;
        case 21:
            p->clear_flags |= CELL_ANY_UNDERLINE;
            p->set_flags = (uint16_t)((p->set_flags & ~CELL_ANY_UNDERLINE) | wsap_vtcore_ul_flags[2]);
            break;
        case 22:
            p->clear_flags |= (CELL_BOLD | CELL_FAINT);
            p->set_flags &= (uint16_t)~(CELL_BOLD | CELL_FAINT);
            break;
        case 23:
            p->clear_flags |= CELL_ITALIC;
            p->set_flags &= (uint16_t)~CELL_ITALIC;
            break;
        case 24:
            p->clear_flags |= CELL_ANY_UNDERLINE;
            p->set_flags &= (uint16_t)~CELL_ANY_UNDERLINE;
            break;
        case 29:
            p->clear_flags |= CELL_STRIKE;
            p->set_flags &= (uint16_t)~CELL_STRIKE;
            break;
        case 38:
            next = sgr_extended_color(csi->params, csi->nparams, csi->subparams, i, &color, &ok);
            if (ok) { p->fg_src = DECCARA_SRC_CONST; p->const_fg = color; }
            break;
        case 39:
            p->fg_src = DECCARA_SRC_CONST;
            p->const_fg = WSAP_VTCORE_COLOR_FG;
            break;
        case 48:
            next = sgr_extended_color(csi->params, csi->nparams, csi->subparams, i, &color, &ok);
            if (ok) { p->bg_src = DECCARA_SRC_CONST; p->const_bg = color; }
            break;
        case 49:
            p->bg_src = DECCARA_SRC_CONST;
            p->const_bg = WSAP_VTCORE_COLOR_BG;
            break;
        case 53: p->set_flags |= CELL_OVERLINE; p->clear_flags &= (uint16_t)~CELL_OVERLINE; break;
        case 55: p->clear_flags |= CELL_OVERLINE; p->set_flags &= (uint16_t)~CELL_OVERLINE; break;
        case 58:
            next = sgr_extended_color(csi->params, csi->nparams, csi->subparams, i, &color, &ok);
            break;
        default:
            if ((unsigned)(v - 30) < 8) {
                p->fg_src = DECCARA_SRC_CONST;
                p->const_fg = wsap_vtcore_color_index((uint8_t)(v - 30));
            } else if ((unsigned)(v - 40) < 8) {
                p->bg_src = DECCARA_SRC_CONST;
                p->const_bg = wsap_vtcore_color_index((uint8_t)(v - 40));
            } else if ((unsigned)(v - 90) < 8) {
                p->fg_src = DECCARA_SRC_CONST;
                p->const_fg = wsap_vtcore_color_index((uint8_t)(v - 90 + 8));
            } else if ((unsigned)(v - 100) < 8) {
                p->bg_src = DECCARA_SRC_CONST;
                p->const_bg = wsap_vtcore_color_index((uint8_t)(v - 100 + 8));
            }
            break;
        }
    }
}

/* DECRARA: reverse the attributes in Ps: 1 bold, 4 underline, 5 blink,
 * 7 reverse, 8 conceal. 0 or no Ps reverses bold, underline, blink, and
 * reverse, as on the VT420. An even count of one attribute leaves it
 * unchanged. */
static void decrara_plan_init(struct deccara_plan *p, const struct csi *csi)
{
    *p = (struct deccara_plan){
        .const_fg = WSAP_VTCORE_COLOR_FG, .const_bg = WSAP_VTCORE_COLOR_BG,
        .fg_src = DECCARA_SRC_CUR_FG, .bg_src = DECCARA_SRC_CUR_BG,
    };
    int end = csi->nparams > 4 ? csi->nparams : 5;
    for (int i = 4; i < end; i++) {
        int v = i < csi->nparams ? csi->params[i] : 0;
        if (v == 0 || v == 1)
            p->toggle_flags ^= CELL_BOLD;
        if (v == 0 || v == 4)
            p->toggle_ul = !p->toggle_ul;
        if (v == 0 || v == 7)
            p->reverse = !p->reverse;
        if (v == 0 || v == 5)
            p->toggle_pad ^= CELL_EXT_BLINK;
        if (v == 8)
            p->toggle_pad ^= CELL_EXT_CONCEAL;
    }
}

static inline void apply_deccara_plan(struct cell *cell, const struct deccara_plan *p)
{
    uint32_t fg = p->fg_src == DECCARA_SRC_CONST ? p->const_fg : cell->fg;
    uint32_t bg = p->bg_src == DECCARA_SRC_CONST ? p->const_bg : cell->bg;
    cell->fg = p->reverse ? bg : fg;
    cell->bg = p->reverse ? fg : bg;
    uint16_t flags = (uint16_t)(((cell->flags & ~p->clear_flags) | p->set_flags) ^ p->toggle_flags);
    if (p->toggle_ul)
        flags = (flags & CELL_ANY_UNDERLINE) ? (uint16_t)(flags & ~CELL_ANY_UNDERLINE)
                                             : (uint16_t)(flags | CELL_UNDERLINE);
    cell->flags = flags;
    cell->pad = (uint16_t)(((cell->pad & ~p->clear_pad) | p->set_pad) ^ p->toggle_pad);
}

static void deccara_row(struct wsap_vtcore *t, int y, int x0, int x1, const struct deccara_plan *plan)
{
    int p = phys_row(t, y);
    struct cell *row = row_cells(t, p);
    struct srow *srow = wsap_vtcore_row(t, y);
    int len = srow->len;
    if (x0 > 0 && x0 < len && (row[x0].flags & CELL_TRAIL)) x0--;
    if (x1 + 1 < t->cols && x1 < len && (row[x1].flags & CELL_WIDE)) x1++;
    wsap_vtcore_row_fill_gap(srow, x1 + 1);
    for (int x = x0; x <= x1; x++)
        apply_deccara_plan(&row[x], plan);
    srow->version++;
}

/* Apply a plan to the area, as a rectangle or as a stream (DECSACE). */
static void deccara_area(struct wsap_vtcore *t, const struct csi *csi, const struct deccara_plan *plan)
{
    struct area a;
    if (!wsap_vtcore_area_parse(t, csi, 0, &a))
        return;
    for (int y = a.top; y <= a.bottom; y++) {
        int x0, x1;
        wsap_vtcore_area_row_span(t, &a, y, &x0, &x1);
        deccara_row(t, y, x0, x1, plan);
    }
}

void wsap_vtcore_sc_deccara(struct wsap_vtcore *t, const struct csi *csi)
{
    struct deccara_plan plan;
    deccara_plan_init(&plan, csi, 4);
    deccara_area(t, csi, &plan);
}

void wsap_vtcore_sc_decrara(struct wsap_vtcore *t, const struct csi *csi)
{
    struct deccara_plan plan;
    decrara_plan_init(&plan, csi);
    if (plan.toggle_flags || plan.toggle_ul || plan.reverse || plan.toggle_pad)
        deccara_area(t, csi, &plan);
}

void wsap_vtcore_sc_decaln(struct wsap_vtcore *t)
{
    wsap_vtcore_graphics_erase_sixel(t, 0, 0, t->cols, t->rows);
    struct cell fill = { .c = 'E', .fg = WSAP_VTCORE_COLOR_FG, .bg = WSAP_VTCORE_COLOR_BG };
    struct cell *row0 = NULL;
    for (int y = 0; y < t->rows; y++) {
        int p = phys_row(t, y);
        struct cell *row = row_cells(t, p);
        if (row0) {
            memcpy(row, row0, (size_t)t->cols * sizeof(struct cell));
        } else {
            for (int x = 0; x < t->cols; x++) row[x] = fill;
            row0 = row;
        }
        struct srow *srow = &t->scr.slot[p];
        srow->len = (uint16_t)t->cols;
        srow->flags = RF_TAIL_PADDED;
        srow->kind = ROW_CELLS;
        srow->version++;
    }
    reset_margins(t);
    sc_home(t);
}

void wsap_vtcore_sc_line_size(struct wsap_vtcore *t, uint8_t size)
{
    /* xterm ignores the line size controls while DECLRMM is set. */
    if (t->lr_margin_mode)
        return;
    int p = phys_row(t, t->cursor_y);
    struct srow *row = &t->scr.slot[p];
    if ((row->flags & RF_LINE_SIZE) == size)
        return;
    if (size)
        row_cells(t, p);
    /* The cells after the visible columns stay. DECSWL shows them again. */
    row->flags = (uint8_t)((row->flags & ~RF_LINE_SIZE) | size);
    row->version++;
    line_clamp_cursor(t);
}

void wsap_vtcore_sc_reset(struct wsap_vtcore *t)
{
    t->cursor_x = t->cursor_y = 0;
    t->prompt_y = -1;
    t->shell_marks = t->prompt_ends = false;
    wsap_vtcore_marks_rows_clear(t);
    wsap_vtcore_marks_history_clear(t);
    t->edge = EDGE_NONE;
    t->last_char = 0;
    t->charsets = charset_state_initial();
    t->nrcs = false;
    wsap_vtcore_charset_sync(t);
    wsap_vtcore_tabs_clear(t);
    wsap_vtcore_tabs_default(t);
    wsap_vtcore_screen_erase(t, 3);
    wsap_vtcore_screen_erase_all(t);
    t->full_gen++;
}

void wsap_vtcore_sc_set_cursor_style(struct wsap_vtcore *t, int ps)
{
    if (ps == 0) {
        t->cursor_style = t->default_cursor_style;
        t->cursor_blink = t->default_cursor_blink;
    } else if (ps >= 1 && ps <= 6) {
        t->cursor_style = ps < 3 ? WSAP_VTCORE_CURSOR_BLOCK
            : ps < 5 ? WSAP_VTCORE_CURSOR_UNDERLINE : WSAP_VTCORE_CURSOR_BAR;
        t->cursor_blink = (ps & 1);
    }
    raw_row(t, t->cursor_y)->version++;
}

static inline bool next_byte_wraps(const char *buf, size_t len, size_t pos, uint32_t last)
{
    if (pos >= len) return false;
    uint32_t cp;
    if (!wsap_vtcore_utf8_decode_one(buf + pos, len - pos, &cp)) return false;
    int w = wsap_vtcore_text_class(cp);
    return w > 0 && !can_extend_cluster(last, cp, w);
}

static void flush_orig_rows(struct wsap_vtcore *t, struct screen *s,
                            int *orig_y, int *orig_rem, int count)
{
    int y = *orig_y;
    int end = y + count;
    *orig_y = end;
    *orig_rem -= count;
    struct srow *slot_end = s->slot + s->rows;
    int p = s->top + y;
    struct srow *first = &s->slot[p >= s->rows ? p - s->rows : p];
    uintptr_t begin = (uintptr_t)t->ascii_tail.data;
    uintptr_t limit = begin + t->ascii_tail.cap;
    while (y < end) {
        uintptr_t base = (uintptr_t)first->text.text;
        if (first->kind == ROW_ASCII && base >= begin && base < limit) {
            uint16_t ends[64 + 65];
            ends[0] = 0;
            int term = t->ascii_tail_crlf ? 2 : 1;
            size_t max_span = limit - base < UINT16_MAX ? limit - base : UINT16_MAX;
            size_t span = 0;
            int lines = 0, closed = y;
            struct srow *row = first, *closed_row = first;
            int j_end = end - y < 64 ? end : y + 64;
            for (int j = y; j < j_end; j++) {
                uint8_t flags = row->flags;
                bool wrapped = (flags & RF_WRAPPED) != 0;
                size_t next_span = span + (size_t)row->len + (wrapped ? 0 : (size_t)term);
                /* A row with marks takes the per-row path below, which keeps
                 * them. */
                if (row->kind != ROW_ASCII || (flags & RF_MARKS) || (row->uid & GRAPHICS_ROW_BIT) ||
                    (uintptr_t)row->text.text != base + span ||
                    next_span > max_span) break;
                span = next_span;
                if (++row == slot_end) row = s->slot;
                if (!wrapped) {
                    ends[++lines] = (uint16_t)span;
                    closed = j + 1;
                    closed_row = row;
                }
            }
            if (lines) {
                wsap_vtcore_hist_push_ascii_lf(&t->hist, (const char *)base, ends, lines, term);
                if (t->view.anchor.active) wsap_vtcore_hist_view_note_push(&t->view, &t->hist, t->cols);
                y = closed;
                first = closed_row;
                continue;
            }
        }
        struct hist_ascii_line q[64];
        int n = 0;
        struct srow *row = first;
        while (y + n < end && n < 64) {
            struct text_row *tr = &row->text;
            bool wrapped = (row->flags & RF_WRAPPED) != 0;
            if ((wrapped && row->len < s->cols) || (row->flags & RF_MARKS) ||
                (row->uid & GRAPHICS_ROW_BIT)) break;
            if (row->kind == ROW_TEXT) {
                if (!(tr->flags & HLINE_NARROW) || tr->runs.len || tr->fill_to > tr->cells ||
                    !pen_attr_is_default(&tr->start) || !pen_attr_is_default(&tr->runs.pen)) break;
            } else if (row->kind != ROW_ASCII && row->len) break;
            q[n++] = (struct hist_ascii_line){
                .ptr = (const char *)tr->text, .len = row->len, .wrapped = wrapped,
            };
            if (++row == slot_end) row = s->slot;
        }
        if (n) {
            wsap_vtcore_hist_push_ascii_lines(&t->hist, q, n, NULL);
            if (t->view.anchor.active) wsap_vtcore_hist_view_note_push(&t->view, &t->hist, t->cols);
            y += n;
            first = row;
        } else {
            const struct text_row *tq[64];
            int tn = 0;
            row = first;
            while (y + tn < end && tn < 64) {
                const struct text_row *tr = &row->text;
                if (row->kind != ROW_TEXT ||
                    (row->flags & (RF_WRAPPED | RF_LINE_SIZE | RF_MARKS)) ||
                    (row->uid & GRAPHICS_ROW_BIT) ||
                    tr->runs.len || tr->fill_to > tr->cells ||
                    !pen_attr_is_default(&tr->start) || !pen_attr_is_default(&tr->runs.pen))
                    break;
                tq[tn++] = tr;
                if (++row == slot_end) row = s->slot;
            }
            if (tn >= 2) {
                wsap_vtcore_hist_push_text_batch(&t->hist, tq, tn, s->cols);
                if (t->view.anchor.active)
                    wsap_vtcore_hist_view_note_push(&t->view, &t->hist, t->cols);
                y += tn;
                first = row;
            } else {
                wsap_vtcore_screen_push_row(t, screen_get_row(s, y++));
                if (++first == slot_end) first = s->slot;
            }
        }
    }
}

struct stream_line {
    uint32_t off;
    uint16_t len;
    uint8_t wrapped;
    uint8_t pad;
};

_Static_assert(sizeof(struct stream_line) == 8,
               "struct stream_line must stay 8 bytes");

struct stream_emit_ctx {
    struct wsap_vtcore *term;
    struct screen *screen;
    const char *buf;
    struct stream_line *q;
    const struct pen_attr *attr;
    size_t flushed_scrolled;
    int q_cap;
    int q_count;
    int orig_y;
    int orig_rem;
    int cols;
};

static WSAP_VTCORE_NOINLINE void flush_stream_lines(struct hist *h, const char *base,
                                                    const struct stream_line *q, int count,
                                                    const struct pen_attr *attr)
{
    struct hist_ascii_line batch[256];
    for (int j = 0; j < count; j++) {
        struct stream_line l = q[j];
        batch[j] = (struct hist_ascii_line){
            .ptr = base + l.off,
            .len = l.len,
            .wrapped = l.wrapped,
        };
    }
    wsap_vtcore_hist_push_ascii_lines(h, batch, count, attr);
}

static WSAP_VTCORE_NOINLINE void flush_stream_queue(struct stream_emit_ctx *ctx)
{
    if (ctx->orig_rem > 0)
        flush_orig_rows(ctx->term, ctx->screen, &ctx->orig_y, &ctx->orig_rem, ctx->orig_rem);
    int flush_n = ctx->q_count - ctx->q_cap;
    if (flush_n > 0) {
        flush_stream_lines(&ctx->term->hist, ctx->buf, ctx->q, flush_n, ctx->attr);
        if (ctx->q_cap > 0) {
            if (flush_n >= ctx->q_cap)
                memcpy(ctx->q, ctx->q + flush_n, (size_t)ctx->q_cap * sizeof(ctx->q[0]));
            else
                memmove(ctx->q, ctx->q + flush_n, (size_t)ctx->q_cap * sizeof(ctx->q[0]));
        }
    }
    ctx->q_count = ctx->q_cap;
    ctx->flushed_scrolled += (size_t)flush_n;
}

static inline void emit_stream_bulk_wrapped(struct stream_emit_ctx *ctx,
                                            const char *src, int bulk_lines)
{
    struct wsap_vtcore *t = ctx->term;
    struct screen *s = ctx->screen;
    int cols = ctx->cols;
    if (WSAP_VTCORE_EXPECT(t->edge == EDGE_WRAP, 0)) {
        row_set_wrapped(screen_get_row(s, s->rows - 1), true);
        t->edge = EDGE_NONE;
        t->cursor_x = 0;
        wsap_vtcore_screen_scroll_up(t);
    }
    if (bulk_lines < ctx->q_cap) {
        const char *p = src;
        for (int r = 0; r < bulk_lines; r++, p += cols) {
            if (ctx->q_count == 256) {
                flush_stream_queue(ctx);
            }
            ctx->q[ctx->q_count++] = (struct stream_line){
                .off = (uint32_t)(p - ctx->buf),
                .len = (uint16_t)cols,
                .wrapped = 1,
                .pad = 0,
            };
        }
        return;
    }

    if (ctx->orig_rem > 0)
        flush_orig_rows(t, s, &ctx->orig_y, &ctx->orig_rem, ctx->orig_rem);
    if (ctx->q_count > 0) {
        flush_stream_lines(&t->hist, ctx->buf, ctx->q, ctx->q_count, ctx->attr);
        ctx->flushed_scrolled += (size_t)ctx->q_count;
        ctx->q_count = 0;
    }
    int hist_rows = bulk_lines - ctx->q_cap;
    if (hist_rows > 0) {
        wsap_vtcore_hist_push_ascii(&t->hist, src, hist_rows * cols, ctx->attr, true);
        ctx->flushed_scrolled += (size_t)hist_rows;
    }
    const char *sp = src + (size_t)hist_rows * (size_t)cols;
    for (int r = 0; r < ctx->q_cap; r++, sp += cols)
        ctx->q[r] = (struct stream_line){
            .off = (uint32_t)(sp - ctx->buf),
            .len = (uint16_t)cols,
            .wrapped = 1,
            .pad = 0,
        };
    ctx->q_count = ctx->q_cap;
}

static inline WSAP_VTCORE_ALWAYS_INLINE void emit_stream_row_fast(struct stream_emit_ctx *ctx,
                                                           const char *row_ptr,
                                                           int row_len, bool row_wrapped)
{
    if (WSAP_VTCORE_EXPECT(ctx->q_count == 256, 0))
        flush_stream_queue(ctx);
    ctx->q[ctx->q_count++] = (struct stream_line){
        .off = (uint32_t)(row_ptr - ctx->buf),
        .len = (uint16_t)row_len,
        .wrapped = (uint8_t)row_wrapped,
        .pad = 0,
    };
}

static inline WSAP_VTCORE_ALWAYS_INLINE void emit_stream_row(struct stream_emit_ctx *ctx,
                                                      const char *row_ptr,
                                                      int row_len, bool row_wrapped)
{
    if (WSAP_VTCORE_EXPECT(ctx->term->edge == EDGE_WRAP, 0)) {
        row_set_wrapped(screen_get_row(ctx->screen, ctx->screen->rows - 1), true);
        ctx->term->edge = EDGE_NONE;
        ctx->term->cursor_x = 0;
        wsap_vtcore_screen_scroll_up(ctx->term);
    }
    emit_stream_row_fast(ctx, row_ptr, row_len, row_wrapped);
}

static WSAP_VTCORE_NOINLINE size_t stream_ascii_wrapped(struct wsap_vtcore *t, const char *buf, size_t len)
{
    int limit = len > INT32_MAX ? INT32_MAX : (int)len;
    int run = scan_ascii_run(buf, limit);
    if (run < 1024) return 0;
    int cols = t->cols;
    struct screen *s = &t->scr;
    int rows = s->rows, keep = rows - 1;
    int bot_p = s->top + rows - 1;
    if (bot_p >= rows) bot_p -= rows;
    struct srow *bot = &s->slot[bot_p];
    size_t head_consumed = 0;
    bool wrapped_bot = t->edge == EDGE_WRAP;
    if (!wrapped_bot && t->cursor_x > 0) {
        if (bot->kind != ROW_ASCII || bot->len != t->cursor_x || bot->text.text != bot->ascii)
            return 0;
        int avail = cols - t->cursor_x;
        if (run - avail <= cols) return 0;
        memcpy(bot->ascii + t->cursor_x, buf, (size_t)avail);
        bot->len = (uint16_t)cols;
        bot->version++;
        buf += avail;
        run -= avail;
        head_consumed = (size_t)avail;
        wrapped_bot = true;
    }
    int count = (run - 1) / cols;
    if (!count) return 0;
    int scrolls = count + wrapped_bot;
    int old_rows = keep + wrapped_bot;
    if (wrapped_bot) {
        row_set_wrapped(bot, true);
        t->edge = EDGE_NONE;
        t->cursor_x = 0;
    }
    int old_count = scrolls < old_rows ? scrolls : old_rows;
    int orig_y = 0, orig_rem = old_rows;
    flush_orig_rows(t, s, &orig_y, &orig_rem, old_count);
    int extra = count - (keep - orig_rem);
    if (extra) wsap_vtcore_hist_push_ascii(&t->hist, buf, extra * cols, NULL, true);
    s->top = orig_rem ? (s->top + scrolls % rows) % rows : 0;
    const char *src = buf + extra * cols;
    uint8_t *copy_dst = NULL;
    const char *copy_src = src;
    size_t copy_len = 0;
    uint64_t uid = t->next_row_uid;
    for (int y = orig_rem; y < rows - 1; y++, src += cols) {
        int p = s->top + y;
        struct srow *dst = &s->slot[p >= rows ? p - rows : p];
        dst->uid = ++uid;
        dst->version++;
        dst->kind = ROW_ASCII;
        dst->len = (uint16_t)cols;
        dst->flags = RF_WRAPPED;
        struct text_row *tr = &dst->text;
        tr->text = dst->ascii;
        if (copy_len && tr->text != copy_dst + copy_len) {
            memcpy(copy_dst, copy_src, copy_len);
            copy_len = 0;
        }
        if (!copy_len) {
            copy_dst = tr->text;
            copy_src = src;
        }
        copy_len += (size_t)cols;
    }
    if (copy_len) memcpy(copy_dst, copy_src, copy_len);
    size_t total_consumed = head_consumed + (size_t)count * (size_t)cols;
    if (head_consumed + (size_t)run == len) {
        int new_bot_p = s->top + rows - 1;
        if (new_bot_p >= rows) new_bot_p -= rows;
        struct srow *new_bot = &s->slot[new_bot_p];
        int rem = run - count * cols;
        memcpy(new_bot->ascii, src, (size_t)rem);
        new_bot->uid = ++uid;
        new_bot->version++;
        new_bot->kind = ROW_ASCII;
        new_bot->len = (uint16_t)rem;
        new_bot->flags = 0;
        new_bot->text.text = new_bot->ascii;
        t->next_row_uid = uid;
        t->last_char = (unsigned char)buf[run - 1];
        if (rem < cols) {
            t->cursor_x = rem;
            t->edge = EDGE_NONE;
        } else {
            t->cursor_x = cols - 1;
            t->edge = EDGE_WRAP;
        }
        total_consumed = len;
    } else {
        t->next_row_uid = uid;
        screen_new_row(t, screen_get_row(s, rows - 1));
        t->last_char = (unsigned char)buf[count * cols - 1];
        t->cursor_x = 0;
        t->edge = EDGE_NONE;
    }
    if (t->prompt_y >= 0)
        t->prompt_y = t->prompt_y >= scrolls ? t->prompt_y - scrolls : -1;
    clamp_selection_after_scroll(t);
    t->full_gen++;
    return total_consumed;
}

#if defined(WSAP_VTCORE_KERNEL_AVX512)
WSAP_VTCORE_TARGET_AVX512
static int long_lines_avx512(const uint16_t *ends, int *count, int max)
{
    int j = 0;
    for (; j + 32 <= *count; j += 32) {
        __m512i start = _mm512_loadu_si512(ends + j);
        __m512i end = _mm512_loadu_si512(ends + j + 1);
        uint32_t bad = _mm512_cmpgt_epu16_mask(_mm512_sub_epi16(end, start),
                                              _mm512_set1_epi16((short)max));
        if (bad) {
            *count = j + wsap_vtcore_ctz32(bad);
            break;
        }
    }
    return j;
}
#elif defined(__aarch64__)
static inline int long_lines_neon(const uint16_t *ends, int *count, int max)
{
    int j = 0;
    uint16x8_t limit = vdupq_n_u16((uint16_t)max);
    for (; j + 16 <= *count; j += 16) {
        uint16x8_t s0 = vld1q_u16(ends + j);
        uint16x8_t e0 = vld1q_u16(ends + j + 1);
        uint16x8_t s1 = vld1q_u16(ends + j + 8);
        uint16x8_t e1 = vld1q_u16(ends + j + 9);
        uint16x8_t b0 = vcgtq_u16(vsubq_u16(e0, s0), limit);
        uint16x8_t b1 = vcgtq_u16(vsubq_u16(e1, s1), limit);
        if (WSAP_VTCORE_EXPECT(vmaxvq_u16(vorrq_u16(b0, b1)) != 0, 0)) {
            for (int k = 0; k < 16; k++) {
                if (ends[j + k + 1] - ends[j + k] > max) {
                    *count = j + k;
                    return j + k;
                }
            }
        }
    }
    return j;
}
#endif

/* Stream complete lines of printable ASCII. term is the line terminator:
 * 1 for LF in newline mode, 2 for CRLF. Both give the same screen and history.
 */
static WSAP_VTCORE_NOINLINE size_t stream_ascii_lines(struct wsap_vtcore *t, const char *buf, size_t len,
                                                      int term)
{
    struct screen *s = &t->scr;
    int cols = t->cols, rows = t->rows;
    int bot_p = s->top + s->rows - 1;
    if (bot_p >= s->rows)
        bot_p -= s->rows;
    struct srow *bot = &s->slot[bot_p];
    int head_len = 0;
    if (t->edge == EDGE_WRAP || t->cursor_x != 0) {
        if ((t->edge == EDGE_WRAP && !t->autowrap) || bot->kind != ROW_ASCII || (bot->flags & RF_MARKS))
            return 0;
        head_len = t->edge == EDGE_WRAP ? t->cols : t->cursor_x;
        if (bot->len != head_len || head_len <= 0)
            return 0;
    }
    int limit = len < UINT16_MAX ? (int)len : UINT16_MAX;
    size_t need = ((size_t)limit + 65) * sizeof(uint16_t);
    if (need > t->ascii_ends.cap) {
        void *data = realloc(t->ascii_ends.data, need);
        if (!data) return 0;
        t->ascii_ends.data = data;
        t->ascii_ends.cap = need;
    }
    uint16_t *ends = t->ascii_ends.data;
    int count = term == 2 ? scan_ascii_crlf(buf, limit, ends) : scan_ascii_lf(buf, limit, ends);
    /* Without autowrap, a longer line keeps only its last byte in the last column.
     * Stop the batch before that line. Shorter lines give the same rows as with autowrap. */
    int max = HIST_PAGE_USABLE / 2;
    if (!t->autowrap && t->cols + term < max)
        max = t->cols + term;
    if (WSAP_VTCORE_EXPECT(limit > max, 0)) {
        int j = 0;
#if defined(WSAP_VTCORE_KERNEL_AVX512)
        if (wsap_vtcore_use_avx512())
            j = long_lines_avx512(ends, &count, max);
#elif defined(__aarch64__)
        j = long_lines_neon(ends, &count, max);
#endif
        for (; j < count; j++) {
            if (ends[j + 1] - ends[j] > max) {
                count = j;
                break;
            }
        }
    }
    if (head_len > 0 && (count == 0 || head_len + ends[1] > max))
        return 0;
    int keep = rows - 1, first = count;
    int tail_rows = 0;
    int min_first = head_len > 0 ? 1 : 0;
    int cur_end = ends[first];
    while (first > min_first && tail_rows < keep) {
        first--;
        int prev_end = ends[first];
        tail_rows += (int)rows_narrow(cur_end - prev_end - term, cols);
        cur_end = prev_end;
    }
    if (first <= min_first || tail_rows < keep)
        return 0;
    int rem = 0;
    if ((size_t)ends[count] < len && len - (size_t)ends[count] <= (size_t)cols) {
        int cand = (int)(len - (size_t)ends[count]);
        if ((t->autowrap || cand < cols) &&
            scan_ascii_run(buf + ends[count], cand) == cand)
            rem = cand;
    }
    int skip = (tail_rows - keep) * cols;
    int source_start = ends[first] + skip;
    size_t tail_bytes = (size_t)(ends[count] - source_start);
    size_t copy_bytes = tail_bytes + (size_t)rem;
    size_t need_cap = copy_bytes + (rem ? (size_t)max : 0);
    uint8_t *tail_data = t->ascii_tail.data;
    if (need_cap > t->ascii_tail.cap) {
        tail_data = malloc(need_cap);
        if (!tail_data) return 0;
    }
    bool inplace = false;
    if (head_len == 0) {
        int orig_y = 0, orig_rem = rows - 1;
        flush_orig_rows(t, s, &orig_y, &orig_rem, orig_rem);
    } else {
        inplace = t->ascii_tail_crlf == (term == 2) &&
            (uintptr_t)bot->text.text >= (uintptr_t)t->ascii_tail.data &&
            (uintptr_t)bot->text.text + (size_t)head_len + (size_t)ends[1] <=
                (uintptr_t)t->ascii_tail.data + t->ascii_tail.cap &&
            (head_len + ends[1] - term <= cols ||
             (s->slot[s->top].kind == ROW_ASCII &&
              (uintptr_t)s->slot[s->top].text.text >= (uintptr_t)t->ascii_tail.data &&
              (uintptr_t)s->slot[s->top].text.text < (uintptr_t)t->ascii_tail.data + t->ascii_tail.cap));
        if (inplace) {
            memcpy(bot->text.text + head_len, buf, (size_t)ends[1]);
            bot->len = (uint16_t)(head_len + ends[1] - term);
            bot->flags = 0;
            int orig_y = 0, orig_rem = rows;
            flush_orig_rows(t, s, &orig_y, &orig_rem, orig_rem);
        } else {
            /* The first incoming line continues the bottom row, so push only
             * its populated prefix as an open line; marking the row wrapped
             * would pad unused cells with spaces. */
            int orig_y = 0, orig_rem = rows - 1;
            flush_orig_rows(t, s, &orig_y, &orig_rem, orig_rem);
            wsap_vtcore_hist_push_ascii(&t->hist, (const char *)bot->text.text, head_len, NULL, true);
        }
    }
    if (tail_data != t->ascii_tail.data) {
        free(t->ascii_tail.data);
        t->ascii_tail.data = tail_data;
        t->ascii_tail.cap = need_cap;
    }
    if (copy_bytes)
        memcpy(tail_data, buf + source_start, copy_bytes);
    t->ascii_tail_crlf = term == 2;
    if (head_len > 0 && inplace) {
        if (first > 1)
            wsap_vtcore_hist_push_ascii_lf(&t->hist, buf, ends + 1, first - 1, term);
    } else {
        wsap_vtcore_hist_push_ascii_lf(&t->hist, buf, ends, first, term);
    }
    if (skip)
        wsap_vtcore_hist_push_ascii(&t->hist, buf + ends[first], skip, NULL, true);
    uint32_t last = t->last_char;
    for (int j = count; j > 0; j--) {
        if (ends[j] - ends[j - 1] > term) {
            last = (unsigned char)buf[ends[j] - 1 - term];
            break;
        }
    }
    s->top = 0;
    struct srow *dst = s->slot;
    uint64_t uid = t->next_row_uid;
    /* The rows point into the tail copy, so a batch with no tail bytes has no
     * rows to add. Do not form an offset from a NULL buffer. */
    uint8_t *tail_base = tail_data ? tail_data - source_start : NULL;
    int start = source_start;
    for (int j = first; tail_base && j < count; j++) {
        int next_end = ends[j + 1];
        int n = next_end - term - start;
        do {
            int k = n > cols ? cols : n;
            dst->uid = ++uid;
            dst->version++;
            dst->flags = n > cols ? RF_WRAPPED : 0;
            dst->len = (uint16_t)k;
            dst->kind = ROW_ASCII;
            dst->text.text = tail_base + start;
            dst++;
            n -= k;
            start += k;
        } while (n > 0);
        start = next_end;
    }
    if (rem > 0) {
        struct srow *new_bot = &s->slot[rows - 1];
        new_bot->uid = ++uid;
        new_bot->version++;
        new_bot->flags = 0;
        new_bot->len = (uint16_t)rem;
        new_bot->kind = ROW_ASCII;
        new_bot->text.text = tail_data + tail_bytes;
        t->next_row_uid = uid;
        last = (unsigned char)buf[ends[count] + rem - 1];
        if (rem < cols) {
            t->cursor_x = rem;
            t->edge = EDGE_NONE;
        } else {
            t->cursor_x = cols - 1;
            t->edge = EDGE_WRAP;
        }
    } else {
        t->next_row_uid = uid;
        screen_new_row(t, &s->slot[rows - 1]);
        t->cursor_x = 0;
        t->edge = EDGE_NONE;
    }
    t->prompt_y = -1;
    clamp_selection_after_scroll(t);
    t->last_char = last;
    t->full_gen++;
    return (size_t)ends[count] + (size_t)rem;
}

#if defined(WSAP_VTCORE_KERNEL_AVX512)
WSAP_VTCORE_TARGET_AVX512
static inline uint64_t line_masks_avx512(const char *buf, uint64_t *nl)
{
    __m512i v = _mm512_loadu_si512((const void *)buf);
    *nl = _mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8('\n'));
    return _mm512_cmpge_epu8_mask(_mm512_sub_epi8(v, _mm512_set1_epi8(0x20)),
                                  _mm512_set1_epi8(0x7f - 0x20));
}
#endif

#if defined(WSAP_VTCORE_KERNEL_AVX2)
WSAP_VTCORE_TARGET_AVX2
static inline uint64_t line_masks_avx2(const char *buf, uint64_t *nl)
{
    uint64_t lf = 0, controls = 0;
    for (int b = 0; b < 64; b += 32) {
        __m256i v = _mm256_loadu_si256((const __m256i *)(buf + b));
        __m256i d = _mm256_sub_epi8(v, _mm256_set1_epi8(0x20));
        __m256i printable = _mm256_cmpeq_epi8(
            _mm256_min_epu8(d, _mm256_set1_epi8(0x7f - 0x21)), d);
        lf |= (uint64_t)(uint32_t)_mm256_movemask_epi8(
            _mm256_cmpeq_epi8(v, _mm256_set1_epi8('\n'))) << b;
        controls |= (uint64_t)(uint32_t)~_mm256_movemask_epi8(printable) << b;
    }
    *nl = lf;
    return controls;
}
#endif

static inline uint64_t line_masks(const char *buf, uint64_t *nl)
{
#if defined(WSAP_VTCORE_KERNEL_AVX2)
    if (wsap_vtcore_use_avx2())
        return line_masks_avx2(buf, nl);
#endif
    uint64_t lf = 0, controls = 0;
#if defined(__aarch64__)
    for (int b = 0; b < 64; b += 16) {
        uint8x16_t v = vld1q_u8((const uint8_t *)buf + b);
        lf |= (uint64_t)wsap_vtcore_lane_bits(vceqq_u8(v, vdupq_n_u8('\n'))) << b;
        controls |= (uint64_t)wsap_vtcore_lane_bits(vcgeq_u8(
            vsubq_u8(v, vdupq_n_u8(0x20)), vdupq_n_u8(0x7f - 0x20))) << b;
    }
#else
    for (int b = 0; b < 64; b++) {
        unsigned char c = (unsigned char)buf[b];
        if (c == '\n') lf |= UINT64_C(1) << b;
        if (c < 0x20 || c >= 0x7f) controls |= UINT64_C(1) << b;
    }
#endif
    *nl = lf;
    return controls;
}

static WSAP_VTCORE_NOINLINE void stream_queue_finish(struct stream_emit_ctx *ctx)
{
    int cols = ctx->cols;
    size_t queued_rows = 0;
    for (int j = 0; j < ctx->q_count; j++)
        queued_rows += ctx->q[j].wrapped ? 1 : rows_narrow(ctx->q[j].len, cols);
    size_t loop_scrolled = ctx->flushed_scrolled + queued_rows;
    if (loop_scrolled == 0)
        return;

    struct wsap_vtcore *t = ctx->term;
    struct screen *s = ctx->screen;
    int rows = s->rows;

    int push_orig = queued_rows < (size_t)ctx->orig_rem ? (int)queued_rows : ctx->orig_rem;
    if (push_orig > 0)
        flush_orig_rows(t, s, &ctx->orig_y, &ctx->orig_rem, push_orig);

    int needed = rows - 1 - ctx->orig_rem;
    int tail_rows = 0;
    int k = ctx->q_count;
    while (k > 0 && tail_rows < needed) {
        k--;
        struct stream_line pr = ctx->q[k];
        int r = (pr.wrapped || pr.len == 0) ? 1 : (int)rows_narrow(pr.len, cols);
        tail_rows += r;
    }

    int flush_n = k;
    if (flush_n > 0) {
        flush_stream_lines(&t->hist, ctx->buf, ctx->q, flush_n, ctx->attr);
    }

    int skip_rows = tail_rows - needed;
    if (skip_rows > 0) {
        struct stream_line pr = ctx->q[k];
        int skip_bytes = skip_rows * cols;
        if (skip_bytes > (int)pr.len) skip_bytes = (int)pr.len;
        wsap_vtcore_hist_push_ascii(&t->hist, ctx->buf + pr.off, skip_bytes, ctx->attr, true);
    }

    if (ctx->orig_rem == 0) {
        s->top = 0;
    } else {
        s->top += tail_rows;
        if (s->top >= rows)
            s->top -= rows;
    }
    int cur_y = ctx->orig_rem;
    bool prev_wrapped = false;
    for (int j = k; j < ctx->q_count && cur_y < rows - 1; j++) {
        struct stream_line pr = ctx->q[j];
        int p_len = pr.len;
        const char *p_ptr = ctx->buf + pr.off;

        if (p_len == 0) {
            int p = phys_row(t, cur_y);
            struct srow *dst = &s->slot[p];
            dst->uid = ++t->next_row_uid;
            dst->version++;
            uint8_t tail_padded = (dst->kind == ROW_CELLS && dst->len == 0)
                                  ? (dst->flags & RF_TAIL_PADDED) : 0;
            dst->kind = ROW_CELLS;
            dst->len = 0;
            dst->flags = tail_padded;
            prev_wrapped = false;
            cur_y++;
            continue;
        }

        int off_in_line = 0;
        if (j == k && skip_rows > 0) {
            off_in_line = skip_rows * cols;
            prev_wrapped = true;
        }

        while (off_in_line < p_len && cur_y < rows - 1) {
            int chunk = p_len - off_in_line;
            bool row_wraps = false;
            if (chunk > cols) {
                chunk = cols;
                row_wraps = true;
            } else if (pr.wrapped && off_in_line + chunk == p_len) {
                row_wraps = true;
            }

            int p = phys_row(t, cur_y);
            struct srow *dst = &s->slot[p];
            dst->uid = ++t->next_row_uid;
            dst->version++;

            struct pen_attr start = prev_wrapped ? *ctx->attr : pen_attr_default();
            dst->kind = ROW_TEXT;
            dst->len = 0;
            dst->flags = row_wraps ? RF_WRAPPED : 0;
            text_row_start(&dst->text, &start);
            dst->text.text = dst->ascii;
            text_append(dst, (const uint8_t *)(p_ptr + off_in_line),
                chunk, chunk, chunk, HLINE_NARROW,
                text_pen_from_attr(ctx->attr));

            prev_wrapped = row_wraps;
            off_in_line += chunk;
            cur_y++;
        }
    }
    while (cur_y < rows - 1) {
        int p = phys_row(t, cur_y);
        struct srow *dst = &s->slot[p];
        dst->uid = ++t->next_row_uid;
        dst->version++;
        dst->kind = ROW_CELLS;
        dst->len = 0;
        dst->flags = 0;
        cur_y++;
    }
    int bot_p = phys_row(t, rows - 1);
    struct srow *bot = &s->slot[bot_p];
    uint8_t bot_tail = (bot->kind == ROW_CELLS && bot->len == 0)
                       ? (bot->flags & RF_TAIL_PADDED) : 0;
    bot->uid = ++t->next_row_uid;
    bot->version++;
    bot->kind = ROW_CELLS;
    bot->len = 0;
    bot->flags = bot_tail;
    if (t->prompt_y >= 0) {
        t->prompt_y = (size_t)t->prompt_y >= loop_scrolled
                      ? t->prompt_y - (int)loop_scrolled : -1;
    }
    clamp_selection_after_scroll(t);
}

static inline WSAP_VTCORE_ALWAYS_INLINE size_t bulk_ascii_lines_body(struct wsap_vtcore *t, const char *buf,
                                                              size_t len, int isa)
{
    (void)isa;
    struct screen *s = &t->scr;
    int rows = s->rows;
    if (WSAP_VTCORE_EXPECT(rows > 256, 0))
        return 0;

    size_t i = 0;
    int cols = t->cols;
    uint32_t flags = wsap_vtcore_flags_pad(t);
    bool autowrap = t->autowrap;
    bool lnm = wsap_vtcore_lnm(t);
    int last_char = (int)t->last_char;

    struct pen_attr attr = {
        .fg = t->cur_fg,
        .bg = t->cur_bg,
        .flags = (uint16_t)flags,
        .link = (uint16_t)(flags >> 16),
    };
    if (t->edge == EDGE_WRAP &&
        (len == 0 || (unsigned char)buf[0] < 0x20 || (unsigned char)buf[0] >= 0x7f))
        return 0;

    struct stream_line q[256];
    struct stream_emit_ctx ctx = {
        .term = t,
        .screen = s,
        .buf = buf,
        .q = q,
        .attr = &attr,
        .flushed_scrolled = 0,
        .q_cap = rows - 1,
        .q_count = 0,
        .orig_y = 0,
        .orig_rem = rows - 1,
        .cols = cols,
    };

    while (i < len) {
        if (lnm && t->edge != EDGE_WRAP) {
            size_t scan = i;
            while (scan + 64 <= len) {
                uint64_t nl, controls;
#if defined(WSAP_VTCORE_KERNEL_AVX512)
                if (isa == WSAP_VTCORE_ISA_AVX512)
                    controls = line_masks_avx512(buf + scan, &nl);
                else
#endif
                    controls = line_masks(buf + scan, &nl);
                if (controls != nl)
                    break;
                while (nl) {
                    size_t end = scan + (size_t)wsap_vtcore_ctz64(nl);
                    if (!autowrap && end - i > (size_t)cols)
                        goto narrow_done;
                    if (end > i)
                        last_char = (unsigned char)buf[end - 1];
                    emit_stream_row_fast(&ctx, buf + i, (int)(end - i), false);
                    i = end + 1;
                    nl &= nl - 1;
                }
                scan += 64;
                if ((!autowrap || i == 0) && scan - i > (size_t)cols)
                    break;
                if (scan - i > HIST_PAGE_USABLE / 2)
                    break;
            }
        }
narrow_done:
        if (i >= len)
            break;
#if defined(WSAP_VTCORE_KERNEL_AVX512)
        if (isa == WSAP_VTCORE_ISA_AVX512 && WSAP_VTCORE_EXPECT(t->edge != EDGE_WRAP, 1)) {
            while (i + 64 <= len) {
                uint64_t nl;
                uint64_t mask = line_masks_avx512(buf + i, &nl);

                if (mask == 0) {
                    int total_avail = len - i > INT32_MAX ? INT32_MAX : (int)(len - i);
                    int run = scan_ascii_run(buf + i, total_avail);

                    int bulk_lines = run / cols - (run % cols == 0);
                    if (bulk_lines > 0 && autowrap && (i + run == len || ((unsigned char)buf[i + run] >= 0x20 && (unsigned char)buf[i + run] < 0x7f) || (run % cols == 0))) {
                        emit_stream_bulk_wrapped(&ctx, buf + i, bulk_lines);
                        size_t write_cells = (size_t)bulk_lines * (size_t)cols;
                        last_char = (unsigned char)buf[i + write_cells - 1];
                        i += write_cells;
                        continue;
                    }

                    int limit = run > cols ? cols : run;
                    int eol = 0;
                    if (i + limit < len && buf[i + limit] == '\n' && lnm) {
                        eol = 1;
                    } else if (i + limit + 1 < len && buf[i + limit] == '\r' && buf[i + limit + 1] == '\n') {
                        eol = 2;
                    }

                    if (eol > 0) {
                        last_char = (unsigned char)buf[i + limit - 1];
                        emit_stream_row_fast(&ctx, buf + i, limit, false);
                        i += (size_t)(limit + eol);
                        continue;
                    }

                    bool wrapped = limit == cols && autowrap &&
                                   next_byte_wraps(buf, len, i + (size_t)limit,
                                                   (unsigned char)buf[i + limit - 1]);
                    if (!wrapped) break;
                    last_char = (unsigned char)buf[i + limit - 1];
                    emit_stream_row_fast(&ctx, buf + i, limit, true);
                    i += (size_t)limit;
                    continue;
                }

                int consumed = 0;
                for (int line = 0; line < 3 && consumed < 64; line++) {
                    uint64_t rest = mask >> consumed;
                    if (!rest) break;
                    int run = wsap_vtcore_ctz64(rest);
                    if (run > cols) break;
                    int pos = consumed + run;
                    int eol = buf[i + pos] == '\n' && lnm ? 1 :
                        buf[i + pos] == '\r' && i + pos + 1 < len &&
                        buf[i + pos + 1] == '\n' ? 2 : 0;
                    if (!eol) {
                        if (line == 0 && run < cols) goto done;
                        break;
                    }
                    if (run > 0)
                        last_char = (unsigned char)buf[i + pos - 1];
                    emit_stream_row_fast(&ctx, buf + i + consumed, run, false);
                    consumed = pos + eol;
                }
                if (!consumed) break;
                i += (size_t)consumed;
            }
            if (i >= len) break;
        }
#endif
        int limit = len - i > (size_t)cols ? cols : (int)(len - i);
        int run = scan_ascii_run(buf + i, limit);
        int eol = 0;
        if (WSAP_VTCORE_EXPECT(i + run + 1 < len && buf[i + run] == '\r' && buf[i + run + 1] == '\n', 1)) {
            eol = 2;
        } else if (i + run < len && buf[i + run] == '\n' && lnm) {
            eol = 1;
        }

        if (WSAP_VTCORE_EXPECT(eol > 0, 1)) {
            if (run > 0)
                last_char = (unsigned char)buf[i + run - 1];
            emit_stream_row(&ctx, buf + i, run, false);
            i += (size_t)(run + eol);
            continue;
        }

        if (!run)
            break;

        bool wrapped = run == cols && autowrap &&
                       next_byte_wraps(buf, len, i + (size_t)run,
                                       (unsigned char)buf[i + run - 1]);
        if (!wrapped) break;
        int avail = len - i > INT32_MAX ? INT32_MAX : (int)(len - i);
        int full = cols + (int)scan_ascii_run(buf + i + cols, avail - cols);
        int bulk_lines = full / cols - (full % cols == 0);
        if (bulk_lines > 0 &&
            (i + (size_t)full == len ||
             ((unsigned char)buf[i + full] >= 0x20 &&
              (unsigned char)buf[i + full] < 0x7f) ||
             full % cols == 0)) {
            emit_stream_bulk_wrapped(&ctx, buf + i, bulk_lines);
            size_t write_cells = (size_t)bulk_lines * (size_t)cols;
            last_char = (unsigned char)buf[i + write_cells - 1];
            i += write_cells;
            continue;
        }
        last_char = (unsigned char)buf[i + run - 1];
        emit_stream_row(&ctx, buf + i, run, true);
        i += (size_t)run;
    }
#if defined(WSAP_VTCORE_KERNEL_AVX512)
done:
#endif
    if (i == 0)
        return 0;

    stream_queue_finish(&ctx);

    t->last_char = (uint32_t)last_char;
    t->cursor_x = 0;
    t->cursor_y = rows - 1;
    t->edge = EDGE_NONE;
    t->full_gen++;
    return i;
}

#if defined(WSAP_VTCORE_KERNEL_AVX512)
WSAP_VTCORE_TARGET_AVX512
static WSAP_VTCORE_NOINLINE size_t bulk_ascii_lines_avx512(struct wsap_vtcore *t, const char *buf, size_t len)
{
    return bulk_ascii_lines_body(t, buf, len, WSAP_VTCORE_ISA_AVX512);
}
#endif

static WSAP_VTCORE_NOINLINE size_t bulk_ascii_lines_base(struct wsap_vtcore *t, const char *buf, size_t len)
{
    return bulk_ascii_lines_body(t, buf, len, WSAP_VTCORE_ISA_BASE);
}

size_t wsap_vtcore_sc_bulk_ascii_lines(struct wsap_vtcore *t, const char *buf, size_t len,
                                       bool try_wrapped)
{
    if (WSAP_VTCORE_EXPECT(t->scr.rows > 256, 0)) return 0;
    /* The bulk paths write new rows over the empty cursor row. A shell mark
     * on that row must stay, so such a write goes to the general path; a later
     * line takes the bulk path. */
    if (WSAP_VTCORE_EXPECT(t->edge != EDGE_WRAP && (t->scr.slot[phys_row(t, t->cursor_y)].flags & RF_MARKS), 0))
        return 0;
    if (len >= 1024 && using_default_colors(t) && !wsap_vtcore_flags_pad(t)) {
        size_t done = 0;
        bool lnm = wsap_vtcore_lnm(t);
        if (try_wrapped && t->autowrap)
            done = stream_ascii_wrapped(t, buf, len);
        if (!done)
            done = stream_ascii_lines(t, buf, len, lnm ? 1 : 2);
        if (done) return done;
        if (t->edge == EDGE_WRAP) {
            /* A wrapped line can continue from the previous write. Finish only that
             * line here, so that the stream takes the lines after it. */
            const char *lf = memchr(buf, '\n', len);
            if (lf && len - (size_t)(lf - buf) > 1024)
                len = (size_t)(lf - buf) + 1;
        }
    }
    if (t->edge != EDGE_WRAP && t->cursor_x != 0)
        return 0;
#if defined(WSAP_VTCORE_KERNEL_AVX512)
    if (wsap_vtcore_use_avx512())
        return bulk_ascii_lines_avx512(t, buf, len);
#endif
    return bulk_ascii_lines_base(t, buf, len);
}

static int scan_utf8_lines_tail(const char *buf, int i, int len, uint16_t *ends, int count, int term)
{
    if (term == 2) {
        while (i < len) {
            unsigned char c = (unsigned char)buf[i];
            if (c >= 0x20 && c != 0x7f) {
                i++;
                continue;
            }
            if (c == '\r' && i + 1 < len && buf[i + 1] == '\n') {
                i += 2;
                ends[++count] = (uint16_t)i;
                continue;
            }
            break;
        }
    } else {
        while (i < len) {
            unsigned char c = (unsigned char)buf[i];
            if (c >= 0x20 && c != 0x7f) {
                i++;
                continue;
            }
            if (c == '\n') {
                i++;
                ends[++count] = (uint16_t)i;
                continue;
            }
            break;
        }
    }
    return count;
}

static int scan_utf8_lines(const char *buf, int len, uint16_t *ends, int term)
{
    int i = 0, count = 0;
    ends[0] = 0;
#if defined(__aarch64__)
    const uint8x16_t k_20 = vdupq_n_u8(0x20);
    const uint8x16_t k_7f = vdupq_n_u8(0x7f);
    const uint8x16_t k_lf = vdupq_n_u8('\n');
    if (term == 2) {
        const uint8x16_t k_cr = vdupq_n_u8('\r');
        uint64_t carry = 0;
        for (; i + 64 <= len; i += 64) {
            uint8x16_t v0 = vld1q_u8((const uint8_t *)buf + i);
            uint8x16_t v1 = vld1q_u8((const uint8_t *)buf + i + 16);
            uint8x16_t v2 = vld1q_u8((const uint8_t *)buf + i + 32);
            uint8x16_t v3 = vld1q_u8((const uint8_t *)buf + i + 48);
            uint8x16_t n0 = vceqq_u8(v0, k_lf), n1 = vceqq_u8(v1, k_lf);
            uint8x16_t n2 = vceqq_u8(v2, k_lf), n3 = vceqq_u8(v3, k_lf);
            uint8x16_t c0 = vceqq_u8(v0, k_cr), c1 = vceqq_u8(v1, k_cr);
            uint8x16_t c2 = vceqq_u8(v2, k_cr), c3 = vceqq_u8(v3, k_cr);
            uint8x16_t b0 = vbicq_u8(vorrq_u8(vcltq_u8(v0, k_20), vceqq_u8(v0, k_7f)), vorrq_u8(n0, c0));
            uint8x16_t b1 = vbicq_u8(vorrq_u8(vcltq_u8(v1, k_20), vceqq_u8(v1, k_7f)), vorrq_u8(n1, c1));
            uint8x16_t b2 = vbicq_u8(vorrq_u8(vcltq_u8(v2, k_20), vceqq_u8(v2, k_7f)), vorrq_u8(n2, c2));
            uint8x16_t b3 = vbicq_u8(vorrq_u8(vcltq_u8(v3, k_20), vceqq_u8(v3, k_7f)), vorrq_u8(n3, c3));
            uint64_t nl = neon_mask64(n0, n1, n2, n3);
            uint64_t cr = neon_mask64(c0, c1, c2, c3);
            if (WSAP_VTCORE_EXPECT((vmaxvq_u8(vorrq_u8(vorrq_u8(b0, b1), vorrq_u8(b2, b3))) != 0) |
                                   ((((cr << 1) | carry) ^ nl) != 0), 0))
                break;
            carry = cr >> 63;
            while (nl) {
                ends[++count] = (uint16_t)(i + wsap_vtcore_ctz64(nl) + 1);
                nl &= nl - 1u;
            }
        }
        if (i > 0 && buf[i - 1] == '\r')
            i--;
    } else {
        for (; i + 64 <= len; i += 64) {
            uint8x16_t v0 = vld1q_u8((const uint8_t *)buf + i);
            uint8x16_t v1 = vld1q_u8((const uint8_t *)buf + i + 16);
            uint8x16_t v2 = vld1q_u8((const uint8_t *)buf + i + 32);
            uint8x16_t v3 = vld1q_u8((const uint8_t *)buf + i + 48);
            uint8x16_t n0 = vceqq_u8(v0, k_lf), n1 = vceqq_u8(v1, k_lf);
            uint8x16_t n2 = vceqq_u8(v2, k_lf), n3 = vceqq_u8(v3, k_lf);
            uint8x16_t b0 = vbicq_u8(vorrq_u8(vcltq_u8(v0, k_20), vceqq_u8(v0, k_7f)), n0);
            uint8x16_t b1 = vbicq_u8(vorrq_u8(vcltq_u8(v1, k_20), vceqq_u8(v1, k_7f)), n1);
            uint8x16_t b2 = vbicq_u8(vorrq_u8(vcltq_u8(v2, k_20), vceqq_u8(v2, k_7f)), n2);
            uint8x16_t b3 = vbicq_u8(vorrq_u8(vcltq_u8(v3, k_20), vceqq_u8(v3, k_7f)), n3);
            if (WSAP_VTCORE_EXPECT(vmaxvq_u8(vorrq_u8(vorrq_u8(b0, b1), vorrq_u8(b2, b3))) != 0, 0))
                break;
            uint64_t nl = neon_mask64(n0, n1, n2, n3);
            while (nl) {
                ends[++count] = (uint16_t)(i + wsap_vtcore_ctz64(nl) + 1);
                nl &= nl - 1u;
            }
        }
    }
#elif defined(__x86_64__) || defined(_M_X64)
    const __m128i k_20 = _mm_set1_epi8(0x20);
    const __m128i k_7f = _mm_set1_epi8(0x7f);
    const __m128i k_lf = _mm_set1_epi8('\n');
    const __m128i k_zero = _mm_setzero_si128();
    if (term == 2) {
        const __m128i k_cr = _mm_set1_epi8('\r');
        uint32_t prev_cr = 0;
        for (; i + 16 <= len; i += 16) {
            __m128i v = _mm_loadu_si128((const __m128i *)(const void *)(buf + i));
            uint32_t lf = (uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(v, k_lf));
            uint32_t cr = (uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(v, k_cr));
            __m128i lo_ctrl = _mm_andnot_si128(_mm_cmpgt_epi8(v, _mm_set1_epi8(0x1f)),
                                               _mm_cmpgt_epi8(v, _mm_set1_epi8(-1)));
            uint32_t ctrl = (uint32_t)_mm_movemask_epi8(_mm_or_si128(lo_ctrl, _mm_cmpeq_epi8(v, k_7f)));
            (void)k_20;
            (void)k_zero;
            if ((ctrl & ~(lf | cr)) != 0 || (((cr << 1) | prev_cr) & 0xFFFFu) != lf)
                break;
            prev_cr = cr >> 15;
            while (lf) {
                ends[++count] = (uint16_t)(i + (int)wsap_vtcore_ctz32(lf) + 1);
                lf &= lf - 1;
            }
        }
        if (i > 0 && buf[i - 1] == '\r')
            i--;
    } else {
        for (; i + 16 <= len; i += 16) {
            __m128i v = _mm_loadu_si128((const __m128i *)(const void *)(buf + i));
            uint32_t lf = (uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(v, k_lf));
            __m128i lo_ctrl = _mm_andnot_si128(_mm_cmpgt_epi8(v, _mm_set1_epi8(0x1f)),
                                               _mm_cmpgt_epi8(v, _mm_set1_epi8(-1)));
            uint32_t ctrl = (uint32_t)_mm_movemask_epi8(_mm_or_si128(lo_ctrl, _mm_cmpeq_epi8(v, k_7f)));
            if ((ctrl & ~lf) != 0)
                break;
            while (lf) {
                ends[++count] = (uint16_t)(i + (int)wsap_vtcore_ctz32(lf) + 1);
                lf &= lf - 1;
            }
        }
    }
#endif
    return scan_utf8_lines_tail(buf, i, len, ends, count, term);
}

/* Streams complete default-pen non-wrapping UTF-8 lines directly into history
 * and the visible screen rows, avoiding per-line scrolling and double copies. */
WSAP_VTCORE_NOINLINE
size_t wsap_vtcore_sc_bulk_utf8_lines(struct wsap_vtcore *t, const char *buf, size_t len)
{
    struct screen *s = &t->scr;
    int cols = t->cols, rows = t->rows;
    int min_lines = rows > 2 ? rows : 2;
    int limit = len < UINT16_MAX ? (int)len : UINT16_MAX;
    size_t ends_need = ((size_t)limit + 65) * sizeof(uint16_t);
    if (ends_need > t->ascii_ends.cap) {
        void *data = realloc(t->ascii_ends.data, ends_need);
        if (!data)
            return 0;
        t->ascii_ends.data = data;
        t->ascii_ends.cap = ends_need;
    }
    uint16_t *ends = t->ascii_ends.data;
    int term = wsap_vtcore_lnm(t) ? 1 : 2;
    int count = scan_utf8_lines(buf, limit, ends, term);
    if (count < min_lines)
        return 0;

    int line_cap = (int)TEXT_ROW_BYTES(cols);
    size_t meta_bytes = ((size_t)count * sizeof(struct hist_utf8_line) + 15u) & ~(size_t)15u;
    size_t scratch_need = meta_bytes + (size_t)ends[count] * 2u + (size_t)line_cap + 64u;
    if (scratch_need > t->utf8_scratch.cap) {
        size_t cap = wsap_vtcore_grow_cap(t->utf8_scratch.cap ? t->utf8_scratch.cap : 4096,
                                          scratch_need);
        void *data = realloc(t->utf8_scratch.data, cap);
        if (!data)
            return 0;
        t->utf8_scratch.data = data;
        t->utf8_scratch.cap = cap;
    }

    struct hist_utf8_line *meta = (struct hist_utf8_line *)t->utf8_scratch.data;
    uint8_t *out_data = (uint8_t *)t->utf8_scratch.data + meta_bytes;
    uint32_t last_cp = t->last_char;
    uint32_t last_cluster[WSAP_VTCORE_GRAPHEME_MAX_LEN];
    int last_clen = 0;

    int valid = wsap_vtcore_text_run_utf8_lines(
        out_data, meta, buf, limit, ends, count, term, cols, line_cap,
        &t->text_width, &last_cp, last_cluster, &last_clen);

    if (valid < min_lines)
        return 0;

    int keep = rows - 1;
    if (keep > 0) {
        int orig_y = 0, orig_rem = keep;
        flush_orig_rows(t, s, &orig_y, &orig_rem, keep);
    }

    int first = valid - keep;
    wsap_vtcore_hist_push_utf8_lines(&t->hist, out_data, meta, first, cols);
    if (WSAP_VTCORE_EXPECT(t->view.anchor.active, 0))
        wsap_vtcore_hist_view_note_push(&t->view, &t->hist, cols);

    s->top = 0;
    struct pen_attr def = pen_attr_default();
    uint64_t uid = t->next_row_uid;
    for (int y = 0; y < keep; y++) {
        const struct hist_utf8_line *l = &meta[first + y];
        struct srow *dst = &s->slot[y];
        dst->uid = ++uid;
        dst->version++;
        if (l->text_len == 0) {
            uint8_t tail_padded = (dst->kind == ROW_CELLS && dst->len == 0)
                                  ? (dst->flags & RF_TAIL_PADDED) : 0;
            dst->kind = ROW_CELLS;
            dst->len = 0;
            dst->flags = tail_padded;
            continue;
        }
        dst->kind = ROW_TEXT;
        dst->len = l->cells;
        dst->flags = (uint8_t)(((l->flags & HLINE_HAS_WIDE) ? RF_WIDE : 0) |
                               ((l->flags & HLINE_HAS_CLUSTER) ? RF_CLUSTER : 0));
        struct text_row *tr = &dst->text;
        text_row_start(tr, &def);
        bytes_copy_small(tr->text, (const char *)(out_data + l->off), (int)l->text_len);
        tr->text_len = l->text_len;
        tr->cells = l->cells;
        tr->wide = l->wide;
        tr->flags = l->flags;
        tr->runs.count = (uint32_t)(l->cells - l->wide);
    }
    t->next_row_uid = uid;
    screen_new_row(t, &s->slot[rows - 1]);
    t->cursor_x = 0;
    t->cursor_y = rows - 1;
    t->edge = EDGE_NONE;
    t->prompt_y = -1;
    clamp_selection_after_scroll(t);
    t->last_char = last_clen > 1
        ? wsap_vtcore_gstore_intern(t->gstore, last_cluster, last_clen)
        : last_cp;
    t->full_gen++;
    return (size_t)ends[valid];
}
