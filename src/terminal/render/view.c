#include "terminal/render/view.h"

#include "terminal/render/term_frame.h"
#include "terminal/render/walk.h"

#include <wui_tk/str.h>

/* Tags that keep the selection part and the cursor part of a row key apart. */
#define ROW_KEY_SELECTION UINT64_C(0x51E5E1EC7105E1EC)
#define ROW_KEY_CURSOR UINT64_C(0xC0125012C0125012)

static wui_tk_grid_line_size term_line_size(const void *source, int32_t row)
{
    switch (terminal_frame_row_size(source, row)) {
    case WSAP_VTCORE_LINE_DOUBLE_WIDTH:
        return WUI_TK_LINE_DOUBLE_WIDTH;
    case WSAP_VTCORE_LINE_DOUBLE_TOP:
        return WUI_TK_LINE_DOUBLE_TOP;
    case WSAP_VTCORE_LINE_DOUBLE_BOTTOM:
        return WUI_TK_LINE_DOUBLE_BOTTOM;
    case WSAP_VTCORE_LINE_SINGLE:
    default:
        return WUI_TK_LINE_SINGLE;
    }
}

uint64_t render_term_row_key(const struct terminal_frame *f, int row)
{
    if (!f)
        return 0;
    uint64_t tk = terminal_frame_row_key(f, row);
    /* An unknown row keeps key 0; the planner never matches or retains it. */
    if (!tk)
        return 0;
    /* wsap_vtcore already mixes snapshot row keys with a 64-bit finalizer, so
     * rows without a selection or cursor can return the snapshot key directly. */
    bool has_cur = f->cursor_y >= 0 && f->cursor_y == row;
    if (!f->has_selection && !has_cur)
        return tk;
    struct wsap_vtcore_span sel = { 0 };
    bool has_sel = false;
    if (f->has_selection) {
        sel = terminal_frame_row_selection(f, row);
        has_sel = sel.end > sel.begin;
    }
    if (!has_sel && !has_cur)
        return tk;
    uint64_t h = wui_tk_hash64_finish(tk ^ WUI_TK_HASH64_BASIS);
    if (has_sel)
        h = wui_tk_hash64_finish(h ^ ROW_KEY_SELECTION ^
                                 ((uint64_t)(uint32_t)sel.begin << 32 | (uint32_t)sel.end));
    if (has_cur)
        h = wui_tk_hash64_finish(h ^ ROW_KEY_CURSOR ^
                                 ((uint64_t)(uint32_t)f->cursor_x << 32 | (uint32_t)f->cursor_style));
    return h ? h : 1;
}

static uint64_t term_row_key(const void *source, int32_t row)
{
    return render_term_row_key(source, row);
}

static const wui_tk_grid_ops term_grid_ops = {
    .read_row = term_read_row,
    .line_size = term_line_size,
    .row_key = term_row_key,
};

bool render_term_grid_view(const struct terminal_frame *tf, wui_tk_grid_view *out)
{
    if (!tf || !terminal_frame_valid(tf) || !out)
        return false;
    *out = (wui_tk_grid_view){
        .ops = &term_grid_ops,
        .source = tf,
        .cells = wui_tk_vec2i_make(tf->cols, tf->rows),
        .palette_gen = tf->palette_gen,
        .default_fg = tf->default_fg,
        .default_bg = tf->default_bg,
        .cursor_color = tf->cursor_color,
        .selection_fg = terminal_frame_selection_fg(tf),
        .selection_bg = terminal_frame_selection_bg(tf),
        .reverse_video = tf->reverse_video,
        .blink_on = tf->blink_on,
    };
    return true;
}
