#ifndef WSAP_TEST_RENDER_FRAME_HELPERS_H
#define WSAP_TEST_RENDER_FRAME_HELPERS_H

/*
 * Helpers for tests that paint whole terminals through render_draw().
 *
 * - test_font(): the grid font. Set test_font_override to change it.
 * - test_render_paint_full(): the full-paint oracle. A second renderer with
 *   no cell cache and no workers paints the frame with no history.
 * - test_renderer_paint(): paints with `r` into one persistent canvas. The
 *   first frame on a new renderer, pixel buffer, or size is fresh.
 * - test_renderer_destroy(): destroys a renderer and drops its history.
 * - test_frame_helpers_fini(): frees the oracle and the history. Call it
 *   before render_shutdown().
 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#include <wui_tk/font.h>
#include <wui_tk/geom.h>
#include <wui_tk/grid.h>
#include <wui_tk/render.h>
#include "terminal/render/term_frame.h"
#include "terminal/render/term_render.h"
#include <wsap_vtcore/wsap_vtcore.h>

static wui_tk_grid_font test_font_override;
static wui_tk_font_session *test_fonts_session;

static inline wui_tk_font_session *test_fonts(void)
{
    if (!test_fonts_session)
        assert(wui_tk_font_new_session(&test_fonts_session) == WUI_TK_OK);
    return test_fonts_session;
}

static inline void test_fonts_fini(void)
{
    wui_tk_font_done_session(test_fonts_session);
    test_fonts_session = NULL;
}

static inline wui_tk_grid_font test_font(void)
{
    return test_font_override.size_pt ? test_font_override : (wui_tk_grid_font){0};
}

/* Attaches the optional development fonts, like the app does at startup.
 * A failure only warns: the host fontconfig then provides the families. */
static inline void test_fonts_attach(void)
{
#ifdef WSAP_DEV_FONTS_DIR
    if (wui_tk_font_attach_dir(test_fonts(), WSAP_DEV_FONTS_DIR) != WUI_TK_OK)
        fprintf(stderr, "test: the development fonts did not attach\n");
#endif
}

/* The current font settings with `aa` antialiasing, applied to the test session. */
static inline void test_font_apply(wui_tk_font_aa_mode aa)
{
    wui_tk_font_settings fs = {0};
    assert(wui_tk_font_get_settings(test_fonts(), &fs) == WUI_TK_OK);
    fs.antialias = aa;
    assert(wui_tk_font_set_settings(test_fonts(), &fs) == WUI_TK_OK);
}

/* The cell metrics of `font`. */
static inline wui_tk_grid_cell_metrics test_font_metrics(wui_tk_grid_font font)
{
    wui_tk_grid_cell_metrics m = {0};
    assert(wui_tk_grid_get_cell_metrics(test_fonts(), font, &m) == WUI_TK_OK);
    return m;
}

static wui_tk_renderer *test_oracle_renderer;

/* The oracle renderer: no cell cache and no workers. */
static inline wui_tk_renderer *test_oracle(void)
{
    if (!test_oracle_renderer)
        test_oracle_renderer = wui_tk_renderer_create(&(wui_tk_renderer_desc){
            .disable_gpu = true,
            .cpu_threads = WUI_TK_RENDER_NONE,
            .cache_bytes = WUI_TK_RENDER_NONE,
            .fonts = test_fonts(),
        });
    assert(test_oracle_renderer);
    return test_oracle_renderer;
}

static inline struct wsap_vtcore_snapshot *test_snapshot_of(struct wsap_vtcore *term)
{
    if (!term)
        return NULL;
    struct wsap_vtcore_snapshot *snap = wsap_vtcore_snapshot_new();
    assert(snap);
    bool ok = wsap_vtcore_snapshot_update(snap, term);
    assert(ok);
    (void)ok;
    return snap;
}

/* Fills `frame` from a new snapshot. It stays valid until the next call. */
static inline void test_frame_init(struct terminal_frame *frame, struct wsap_vtcore *term,
                                   bool cursor_visible)
{
    static struct wsap_vtcore_snapshot *snap;
    wsap_vtcore_snapshot_free(snap);
    snap = test_snapshot_of(term);
    terminal_frame_init(frame, snap, cursor_visible);
}

/* A frame whose grid covers the whole canvas, in the test font. */
static inline struct render_frame test_grid_frame(const struct terminal_frame *grid,
                                                  int width, int height)
{
    return (struct render_frame){
        .grid = {
            .frame = grid,
            .font = test_font(),
            .rect = { .width = width, .height = height },
        },
        .ui_font = test_font(),
    };
}

/* Paints `grid` with no history: every pixel, and no state kept. */
static inline wui_tk_grid_result test_draw_once(wui_tk_renderer *r, uint32_t *px,
                                                  int width, int height,
                                                  const struct terminal_frame *grid)
{
    wui_tk_framebuffer target = { .pixels = px, .size = wui_tk_vec2i_make(width, height) };
    struct render_frame frame = test_grid_frame(grid, width, height);
    return render_draw(r, &target, &frame);
}

static inline void test_render_paint_full(uint32_t *px, int width, int height,
                                          bool cursor_visible, struct wsap_vtcore *term)
{
    struct wsap_vtcore_snapshot *snap = test_snapshot_of(term);
    struct terminal_frame frame;
    terminal_frame_init(&frame, snap, cursor_visible);
    (void)test_draw_once(test_oracle(), px, width, height, &frame);
    wsap_vtcore_snapshot_free(snap);
}

static wui_tk_framebuffer_history test_frame_history;
static const wui_tk_renderer *test_frame_history_owner;
static const uint32_t *test_frame_history_pixels;
static wui_tk_vec2i test_frame_history_size;

static inline wui_tk_grid_result test_renderer_paint(wui_tk_renderer *r, uint32_t *px,
                                                       int width, int height,
                                                       struct wsap_vtcore *term,
                                                       bool cursor_visible)
{
    wui_tk_vec2i size = { .x = width, .y = height };
    if (test_frame_history_owner != r) {
        wui_tk_framebuffer_history_release(&test_frame_history);
        test_frame_history_owner = r;
        test_frame_history_pixels = NULL;
    }
    bool fresh = test_frame_history_pixels != px || !wui_tk_vec2i_eq(test_frame_history_size, size);
    test_frame_history_pixels = px;
    test_frame_history_size = size;
    struct wsap_vtcore_snapshot *snap = test_snapshot_of(term);
    struct terminal_frame grid;
    terminal_frame_init(&grid, snap, cursor_visible);
    wui_tk_framebuffer target = {
        .pixels = px,
        .size = size,
        .fresh = fresh,
        .history = &test_frame_history,
    };
    struct render_frame frame = test_grid_frame(&grid, width, height);
    wui_tk_grid_result result = render_draw(r, &target, &frame);
    wsap_vtcore_snapshot_free(snap);
    return result;
}

/* Destroys `r`. It also drops the canvas history of test_renderer_paint(). */
static inline void test_renderer_destroy(wui_tk_renderer *r)
{
    if (test_frame_history_owner == r) {
        wui_tk_framebuffer_history_release(&test_frame_history);
        test_frame_history_owner = NULL;
        test_frame_history_pixels = NULL;
    }
    wui_tk_renderer_destroy(r);
}

static inline void test_frame_helpers_fini(void)
{
    wui_tk_framebuffer_history_release(&test_frame_history);
    test_frame_history_owner = NULL;
    test_frame_history_pixels = NULL;
    wui_tk_renderer_destroy(test_oracle_renderer);
    test_oracle_renderer = NULL;
    test_frame_init(&(struct terminal_frame){0}, NULL, false);
}

#endif
