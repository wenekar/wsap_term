#include "runtime/runtime.h"

#include <stdlib.h>
#include <string.h>

#include <wui_tk/font.h>
#include <wui_tk/geom.h>
#include <wui_tk/grid.h>
#include <wui_tk/render.h>
#include <wui_tk/scene.h>
#include "terminal/render/term_frame.h"
#include "terminal/render/term_render.h"
#include <wsap_vtcore/wsap_vtcore.h>

/* A window keeps one of these for its tab preview. The struct holds only the
 * small thumbnail; app_runtime_thumbnail_capture() frees the full-resolution
 * image before it returns. */
struct app_thumbnail {
    wui_tk_image_ref image;
    uint32_t *pixels;
    size_t pixels_cap;
    struct wsap_vtcore_snapshot *snapshot;
    const struct wsap_vtcore *source;
    uint64_t signature;
};

static bool reserve(uint32_t **buf, size_t *cap, size_t count)
{
    if (count <= *cap)
        return true;
    if (count > SIZE_MAX / sizeof(**buf))
        return false;
    uint32_t *grown = realloc(*buf, count * sizeof(*grown));
    if (!grown)
        return false;
    *buf = grown;
    *cap = count;
    return true;
}

static uint64_t content_signature(const struct wsap_vtcore_snapshot *snapshot,
                                  const wui_tk_font_session *fonts,
                                  wui_tk_grid_font font, int width)
{
    uint64_t h = wsap_vtcore_snapshot_view(snapshot)->version * 0x9E3779B97F4A7C15ull ^
                 (uint64_t)width;
    return (h ^ terminal_font_version(fonts, font)) * 1099511628211ull;
}

struct sample_range {
    int x0;
    int x1;
};

static void resample(uint32_t *dst, wui_tk_vec2i dst_size,
                     const uint32_t *src, wui_tk_vec2i src_size)
{
    if (dst_size.x <= 0 || dst_size.y <= 0 || src_size.x <= 0 || src_size.y <= 0)
        return;

    enum { STACK_W = 256 };
    struct sample_range stack_ranges[STACK_W];
    uint32_t stack_acc[STACK_W * 3];
    struct sample_range *ranges = stack_ranges;
    uint32_t *acc = stack_acc;
    size_t w = (size_t)dst_size.x;
    if (w > STACK_W) {
        if (w > SIZE_MAX / (sizeof(*ranges) + 3u * sizeof(*acc)))
            return;
        ranges = malloc(w * sizeof(*ranges));
        acc = malloc(w * 3u * sizeof(*acc));
        if (!ranges || !acc) {
            free(ranges);
            free(acc);
            return;
        }
    }

    for (int x = 0; x < dst_size.x; x++) {
        int x0 = (int)((int64_t)x * src_size.x / dst_size.x);
        int x1 = (int)((int64_t)(x + 1) * src_size.x / dst_size.x);
        if (x1 <= x0)
            x1 = x0 + 1;
        ranges[x] = (struct sample_range){ .x0 = x0, .x1 = x1 };
    }

    for (int y = 0; y < dst_size.y; y++) {
        int y0 = (int)((int64_t)y * src_size.y / dst_size.y);
        int y1 = (int)((int64_t)(y + 1) * src_size.y / dst_size.y);
        if (y1 <= y0)
            y1 = y0 + 1;
        uint32_t rows_in_band = (uint32_t)(y1 - y0);
        memset(acc, 0, w * 3u * sizeof(*acc));
        for (int yy = y0; yy < y1; yy++) {
            const uint32_t *row = src + (size_t)yy * (size_t)src_size.x;
            for (int x = 0; x < dst_size.x; x++) {
                int x0 = ranges[x].x0;
                int x1 = ranges[x].x1;
                uint32_t r = 0, g = 0, b = 0;
                for (int xx = x0; xx < x1; xx++) {
                    uint32_t px = row[xx];
                    r += (px >> 16) & 0xFFu;
                    g += (px >> 8) & 0xFFu;
                    b += px & 0xFFu;
                }
                acc[(size_t)x * 3u + 0u] += r;
                acc[(size_t)x * 3u + 1u] += g;
                acc[(size_t)x * 3u + 2u] += b;
            }
        }
        uint32_t *dst_row = dst + (size_t)y * w;
        for (int x = 0; x < dst_size.x; x++) {
            uint32_t n = rows_in_band * (uint32_t)(ranges[x].x1 - ranges[x].x0);
            uint32_t r = acc[(size_t)x * 3u + 0u] / n;
            uint32_t g = acc[(size_t)x * 3u + 1u] / n;
            uint32_t b = acc[(size_t)x * 3u + 2u] / n;
            dst_row[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
    }

    if (ranges != stack_ranges) {
        free(ranges);
        free(acc);
    }
}

bool app_runtime_thumbnail_capture(void *ud, void **state, wui_tk_grid_font font,
                           struct wsap_vtcore *term, int width, wui_tk_image_ref *image)
{
    struct app_runtime *rt = ud;
    if (!rt || !state || !term || width <= 0 || !image)
        return false;
    struct app_thumbnail *thumb = *state;
    if (!thumb) {
        thumb = calloc(1, sizeof(*thumb));
        if (!thumb)
            return false;
        thumb->snapshot = wsap_vtcore_snapshot_new();
        if (!thumb->snapshot) {
            free(thumb);
            return false;
        }
        *state = thumb;
    }
    if (!wsap_vtcore_snapshot_update_frame(thumb->snapshot, term))
        return false;
    struct terminal_frame grid;
    terminal_frame_init(&grid, thumb->snapshot, false);
    wui_tk_font_session *fonts = app_runtime_fonts(rt);
    wui_tk_grid_cell_metrics metrics;
    if (wui_tk_grid_get_cell_metrics(fonts, font, &metrics) != WUI_TK_OK)
        return false;
    uint64_t signature = content_signature(thumb->snapshot, fonts, font, width);
    if (thumb->source == term && thumb->signature == signature && thumb->image.pixels) {
        *image = thumb->image;
        return true;
    }

    wui_tk_vec2i full_size = {
        .x = grid.cols * metrics.cell_w,
        .y = grid.rows * metrics.cell_h,
    };
    if (full_size.x <= 0 || full_size.y <= 0)
        return false;
    wui_tk_vec2i size = {
        .x = full_size.x < width ? full_size.x : width,
        .y = (int)((int64_t)full_size.y *
                   (full_size.x < width ? full_size.x : width) / full_size.x),
    };
    if (size.y <= 0 || (size_t)full_size.x > SIZE_MAX / (size_t)full_size.y ||
        (size_t)size.x > SIZE_MAX / (size_t)size.y ||
        !reserve(&thumb->pixels, &thumb->pixels_cap, (size_t)size.x * size.y))
        return false;
    if (wui_tk_vec2i_eq(size, full_size)) {
        /* 1:1 scale renders directly into the retained thumbnail buffer. */
        wui_tk_framebuffer target = {
            .pixels = thumb->pixels,
            .size = size,
        };
        struct render_frame frame = {
            .grid = { .frame = &grid, .font = font,
                      .rect = wui_tk_rect2i_make(0, 0, size.x, size.y) },
            .cpu_only = true,
        };
        (void)render_draw(app_runtime_renderer(rt), &target, &frame);
    } else {
        size_t full_count = (size_t)full_size.x * (size_t)full_size.y;
        if (full_count > SIZE_MAX / sizeof(uint32_t))
            return false;

        /* The framebuffer has no history, so the renderer paints every pixel of
         * this scratch memory and keeps no surface state for it. */
        uint32_t *full = malloc(full_count * sizeof(*full));
        if (!full)
            return false;

        wui_tk_framebuffer target = {
            .pixels = full,
            .size = full_size,
        };
        struct render_frame frame = {
            .grid = { .frame = &grid, .font = font,
                      .rect = wui_tk_rect2i_make(0, 0, full_size.x, full_size.y) },
            .cpu_only = true,
        };
        (void)render_draw(app_runtime_renderer(rt), &target, &frame);
        resample(thumb->pixels, size, full, full_size);
        free(full);
    }
    thumb->image = (wui_tk_image_ref){
        .pixels = thumb->pixels,
        .size = size,
        .gen = thumb->image.gen + 1,
    };
    thumb->source = term;
    thumb->signature = signature;
    *image = thumb->image;
    return true;
}

void app_runtime_thumbnail_release(void *state)
{
    struct app_thumbnail *thumb = state;
    if (!thumb)
        return;
    free(thumb->pixels);
    wsap_vtcore_snapshot_free(thumb->snapshot);
    free(thumb);
}
