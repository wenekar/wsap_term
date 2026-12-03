#include "terminal/render/term_frame.h"
#include "terminal/render/term_render.h"
#include "terminal/render/view.h"

uint64_t terminal_font_version(const wui_tk_font_session *fonts, wui_tk_grid_font font)
{
    uint64_t epoch = 0;
    if (fonts)
        (void)wui_tk_font_get_epoch(fonts, &epoch);
    return epoch ^ (((uint64_t)(uint32_t)font.size_pt << 32) | font.scale_120);
}

static wui_tk_grid_frame resolve_frame(const struct render_frame *frame,
                                         wui_tk_grid_view *grid)
{
    bool has_grid = render_term_grid_view(frame->grid.frame, grid);
    if (has_grid) {
        grid->font = frame->grid.font;
        grid->rect = frame->grid.rect;
    }
    return (wui_tk_grid_frame){
        .grid = has_grid ? grid : NULL,
        .graphics = frame->graphics,
        .behind_text = frame->behind_text,
        .behind_cells = frame->behind_cells,
        .ui = frame->ui,
        .ui_font = frame->ui_font,
        .ui_damage = frame->ui_damage,
        .base = frame->base,
        .repaint = frame->repaint,
        .cpu_only = frame->cpu_only,
    };
}

wui_tk_grid_result render_draw(wui_tk_renderer *r, wui_tk_framebuffer *fb,
                               const struct render_frame *frame)
{
    if (!frame)
        return (wui_tk_grid_result){0};
    wui_tk_grid_view grid;
    wui_tk_grid_frame resolved = resolve_frame(frame, &grid);
    return wui_tk_renderer_draw_grid(r, fb, &resolved);
}

bool render_cursor_cell(wui_tk_renderer *r, wui_tk_grid_font font,
                        const struct terminal_frame *tf,
                        int span_begin, int span_cols,
                        uint32_t *out, size_t max_px,
                        int *out_w, int *out_h)
{
    if (!tf || tf->cursor_y < 0 || tf->cursor_y >= tf->rows ||
        terminal_frame_row_size(tf, tf->cursor_y) != WSAP_VTCORE_LINE_SINGLE)
        return false;
    wui_tk_grid_view grid;
    if (!render_term_grid_view(tf, &grid))
        return false;
    grid.font = font;
    int32_t w32 = 0, h32 = 0;
    bool ok = wui_tk_renderer_cursor_band(r, &grid, tf->cursor_y, span_begin,
                                          span_cols, out, max_px, &w32, &h32);
    if (out_w)
        *out_w = w32;
    if (out_h)
        *out_h = h32;
    return ok;
}

wui_tk_gpu_grid_status render_gpu_draw(wui_tk_gpu_context *g,
                                       wui_tk_font_session *fonts,
                                       wui_tk_grid_surface *s,
                                       wui_tk_framebuffer *fb,
                                       const struct render_frame *frame)
{
    if (!frame)
        return WUI_TK_GPU_GRID_UNUSED;
    wui_tk_grid_view grid;
    wui_tk_grid_frame resolved = resolve_frame(frame, &grid);
    wui_tk_gpu_grid_frame gf = {
        .fonts = fonts,
        .grid = resolved.grid,
        .graphics = resolved.graphics,
        .behind_text = resolved.behind_text,
        .behind_cells = resolved.behind_cells,
        .ui = resolved.ui,
        .ui_font = resolved.ui_font,
        .ui_damage = resolved.ui_damage,
        .base = resolved.base,
        .repaint = resolved.repaint,
    };
    return wui_tk_gpu_draw_grid_frame(g, fb, s, &gf);
}
