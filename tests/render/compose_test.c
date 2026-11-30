#define _POSIX_C_SOURCE 200809L
/*
 * The window composes a retained canvas.
 *
 * A native surface keeps its canvas and its history. The window marks a
 * frame fresh only when the pixels are not what the last frame drew, so
 * the renderer repaints only what changed. A frame that marks every frame
 * fresh makes the renderer paint the whole canvas at each display tick.
 */
#include <assert.h>
#include <stdio.h>

#include <wui_tk/color.h>
#include <wui_tk/damage.h>
#include <wui_tk/font.h>
#include <wui_tk/geom.h>
#include <wui_tk/host_yasl.h>
#include <wui_tk/host_yasl_testing.h>
#include "helpers/render_draw.h"

struct compose_run {
    wui_tk_renderer *r;
    struct render_frame frame;
    wui_tk_grid_result result;
    int frames;
};

/* A token for the surface that the test presents. wui_tk_yasl_window_present()
 * only compares the pointer, so the test needs no platform surface. */
static int surface_token;

static void compose(wui_tk_yasl_window *w, wui_tk_yasl_frame *frame, void *ud)
{
    struct compose_run *c = ud;
    (void)w;
    c->frames++;
    c->result = render_draw(c->r, &frame->target, &c->frame);
}

int main(void)
{
#ifdef WSAP_DEV_FONTS_DIR
    wui_tk_font_set_dev_fonts_dir(WSAP_DEV_FONTS_DIR);
#endif
    wui_tk_srgb_build_luts();
    assert(wui_tk_cell_font_init());
    assert(wui_tk_font_instance_default());
    wui_tk_renderer *r = wui_tk_renderer_create(NULL);
    assert(r);

    struct tterm term;
    tterm_open(&term, 40, 10);
    tterm_feed(&term, "hello");
    const wui_tk_vec2i size = { .x = 400, .y = 160 };
    struct tcanvas canvas;
    tcanvas_init(&canvas, size.x, size.y);

    struct compose_run run = {
        .r = r,
        .frame = tframe(tterm_frame(&term, true), wui_tk_font_instance_default(), size),
    };
    wui_tk_yasl_window *w = wui_tk_yasl_window_create(
        NULL, &(wui_tk_yasl_open_spec){ .compose = compose, .compose_ud = &run });
    assert(w);
    struct yasl_surface *surface = (struct yasl_surface *)(void *)&surface_token;
    assert(wui_tk_yasl_window_native_add(w, surface));
    wui_tk_framebuffer target = { .pixels = canvas.px, .size = size };

    /* The first frame has no history, so it paints every pixel. */
    wui_tk_yasl_window_native_compose(w, 0, target);
    assert(run.frames == 1);
    assert(wui_tk_damage_is_all(&run.result.damage));

    /* The same frame again keeps the canvas, so nothing changed. */
    wui_tk_yasl_window_native_compose(w, 0, target);
    assert(run.frames == 2);
    if (!wui_tk_damage_is_empty(&run.result.damage)) {
        fprintf(stderr, "compose_test: frame 2 reported %d rects (all %d); want none\n",
                run.result.damage.count, wui_tk_damage_is_all(&run.result.damage));
        return 1;
    }

    /* A frame of unknown pixels paints every pixel again. */
    target.fresh = true;
    wui_tk_yasl_window_native_compose(w, 0, target);
    assert(run.frames == 3);
    assert(wui_tk_damage_is_all(&run.result.damage));

    /* A GPU present that fails sets the repaint flag. wui_tk_yasl_window_present
     * owns the flag; the test does not set it. The next frame then paints every
     * pixel. */
    wui_tk_yasl_frame gpu = {
        .surface = surface,
        .target = { .size = size, .drawable = (void *)&canvas },
    };
    target.fresh = false;
    assert(!wui_tk_yasl_window_present(w, &gpu, NULL, false));
    wui_tk_yasl_window_native_compose(w, 0, target);
    assert(run.frames == 4);
    if (!wui_tk_damage_is_all(&run.result.damage)) {
        fprintf(stderr, "compose_test: a failed GPU present left %d rects (all %d); "
                "want a full frame\n", run.result.damage.count,
                wui_tk_damage_is_all(&run.result.damage));
        return 1;
    }

    /* A GPU present that succeeds sets no repaint flag, so the next frame is
     * idle. */
    assert(wui_tk_yasl_window_present(w, &gpu, NULL, true));
    wui_tk_yasl_window_native_compose(w, 0, target);
    assert(run.frames == 5);
    if (!wui_tk_damage_is_empty(&run.result.damage)) {
        fprintf(stderr, "compose_test: a submitted GPU frame reported %d rects (all %d); "
                "want none\n", run.result.damage.count,
                wui_tk_damage_is_all(&run.result.damage));
        return 1;
    }

    wui_tk_yasl_window_native_history_release(w, 0);
    wui_tk_yasl_window_destroy(w);
    tcanvas_free(&canvas);
    tterm_close(&term);
    wui_tk_renderer_destroy(r);
    wui_tk_shadow_release_thread_cache();
    wui_tk_grid_thread_scratch_release();
    wui_tk_cell_font_shutdown();
    printf("compose_test passed\n");
    return 0;
}
