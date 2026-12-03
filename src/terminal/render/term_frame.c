#include "terminal/render/term_frame.h"

#include <wui_tk/font.h>
#include <wui_tk/grid.h>

const struct wsap_vtcore_cell *terminal_frame_row(const struct terminal_frame *frame, int row)
{
    return frame && frame->source ? wsap_vtcore_snapshot_row(frame->source, row) : NULL;
}

uint64_t terminal_frame_row_key(const struct terminal_frame *frame, int row)
{
    return frame && frame->source ? wsap_vtcore_snapshot_row_key(frame->source, row) : 0;
}

enum wsap_vtcore_line_size terminal_frame_row_size(const struct terminal_frame *frame, int row)
{
    return frame && frame->source ? wsap_vtcore_snapshot_row_size(frame->source, row) : WSAP_VTCORE_LINE_SINGLE;
}

struct wsap_vtcore_span terminal_frame_row_selection(const struct terminal_frame *frame, int row)
{
    if (!frame || !frame->has_selection || !frame->source)
        return (struct wsap_vtcore_span){ 0 };
    struct wsap_vtcore_span span = wsap_vtcore_snapshot_row_selection(frame->source, row);
    int max_cols = frame->cols;
    if (terminal_frame_row_size(frame, row) != WSAP_VTCORE_LINE_SINGLE && max_cols > 0)
        max_cols = max_cols / 2 > 0 ? max_cols / 2 : 1;
    if (span.begin < 0)
        span.begin = 0;
    if (span.end > max_cols)
        span.end = max_cols;
    if (span.end <= span.begin)
        return (struct wsap_vtcore_span){ 0 };
    return span;
}

uint32_t terminal_frame_glyph(const struct terminal_frame *frame,
                              wui_tk_font_session *fonts, uint32_t text)
{
    if (!(text & WSAP_VTCORE_TEXT_CLUSTER))
        return text;
    int n = 0;
    const uint32_t *cps = wsap_vtcore_snapshot_cluster_direct(frame->source, text, &n);
    if (!cps || n <= 0)
        return ' ';
    if (n == 1)
        return cps[0];
    uint32_t id = wui_tk_grid_intern_grapheme(fonts, cps, n);
    return id ? id : 0xFFFDu;
}

void terminal_frame_init(struct terminal_frame *frame, const struct wsap_vtcore_snapshot *snap,
                         bool cursor_visible)
{
    *frame = (struct terminal_frame){ .cursor_y = -1, .blink_on = true };
    if (!snap)
        return;
    const struct wsap_vtcore_view *v = wsap_vtcore_snapshot_view(snap);
    if (!v->size.x || !v->size.y)
        return;
    frame->source = snap;
    frame->cols = v->size.x;
    frame->rows = v->size.y;
    frame->palette_gen = v->palette_version;
    frame->default_fg = v->palette[WSAP_VTCORE_PALETTE_FG];
    frame->default_bg = v->palette[WSAP_VTCORE_PALETTE_BG];
    frame->cursor_color = v->palette[WSAP_VTCORE_PALETTE_CURSOR];
    frame->cursor_x = v->cursor.pos.x;
    frame->cursor_style = v->cursor.style;
    frame->reverse_video = v->reverse_video;
    const struct wsap_vtcore_span *sel = wsap_vtcore_snapshot_selections(snap);
    if (sel) {
        for (int y = 0; y < frame->rows; y++) {
            if (sel[y].end > sel[y].begin) {
                frame->has_selection = true;
                break;
            }
        }
    }
    if (cursor_visible && v->cursor.visible)
        frame->cursor_y = v->cursor.pos.y;
}

bool terminal_frame_valid(const struct terminal_frame *frame)
{
    return frame && frame->source != NULL;
}
