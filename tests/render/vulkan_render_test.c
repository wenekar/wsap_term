#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "helpers/render_frame_helpers.h"
#include <wui_tk/color.h>
#include <wui_tk/damage.h>
#include <wui_tk/geom.h>
#include <wui_tk/gpu.h>
#include <wui_tk/grid.h>
#include <wui_tk/host_yasl.h>
#include <wui_tk/host_yasl_testing.h>
#include <wui_tk/render.h>
#include <wui_tk/scene.h>
#include "terminal/render/term_frame.h"
#include "terminal/render/term_render.h"
#include "yasl/yasl.h"
#include <wsap_vtcore/wsap_vtcore.h>

/*
 * Tests of the Vulkan backend through wui_tk/gpu.h.
 *
 * The tests need a Vulkan device and a display that can present Vulkan
 * images. Without one of them, a test
 * prints a note and does nothing. When no frame test runs, the program exits
 * with 77, so the test runner reports a skip and not a pass. The tests
 * cannot read the pixels that the GPU draws. They check the result of each
 * call. Run them with the Khronos validation layer to check the Vulkan calls
 * too: VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation.
 */

/* One window with a Vulkan surface, and the renderer state of that window. */
struct fixture {
    wui_tk_gpu_context *g;
    wui_tk_gpu_native_handles handles;
    struct yasl_surface *ys;
    void *layer;
    wui_tk_grid_surface rs;
};

/* main() opens the display one time, for all tests. */
static bool have_display;

/*
 * The number of frame tests that ran. A run with 0 of them is a skip, not a
 * pass: such a run draws no frame, so it cannot find a defect in the frame
 * build. The lifecycle test needs no display and draws no frame, so it
 * counts nothing.
 */
static int frame_tests_ran;

/* The exit status of a run that skipped every frame test. The test runner of
 * meson and automake reads 77 as skipped. */
#define TEST_SKIP_STATUS 77

static bool fixture_open(struct fixture *f, const char *title)
{
    *f = (struct fixture){0};
    f->g = wui_tk_gpu_create(NULL);
    if (!f->g || !wui_tk_gpu_get_native_handles(f->g, &f->handles) ||
        f->handles.backend != WUI_TK_GPU_BACKEND_VULKAN) {
        printf("vulkan_render_test: no Vulkan device, %s skipped\n", title);
        wui_tk_gpu_destroy(f->g);
        f->g = NULL;
        return false;
    }
    if (!have_display ||
        !(f->ys = yasl_surface_create(&(struct yasl_surface_options){
              .title = title,
              .width = 640,
              .height = 480,
              .type = YASL_SURFACE_NATIVE,
          }))) {
        printf("vulkan_render_test: no display, %s skipped\n", title);
        wui_tk_gpu_destroy(f->g);
        f->g = NULL;
        return false;
    }
    /* A display without buffer sharing, such as Weston with the pixman
     * renderer, takes no swapchain. The app then draws on the CPU, so the
     * test skips instead of failing. */
    if (!yasl_has_feature(YASL_FEATURE_VULKAN)) {
        printf("vulkan_render_test: display cannot present Vulkan images, %s skipped\n",
               title);
        yasl_surface_destroy(f->ys);
        f->ys = NULL;
        wui_tk_gpu_destroy(f->g);
        f->g = NULL;
        return false;
    }
    f->layer = wui_tk_yasl_gpu_attach(f->ys, &f->handles);
    assert(f->layer);
    frame_tests_ran++;
    return true;
}

static void pump_events(int timeout_ms)
{
    struct yasl_event ev;
    while (yasl_wait_event(&ev, timeout_ms) > 0) {
    }
}

static void fixture_close(struct fixture *f)
{
    wui_tk_gpu_grid_surface_free(f->rs.gpu);
    wui_tk_yasl_gpu_detach(f->layer, f->ys);
    wui_tk_gpu_destroy(f->g);
    /* Dispatch queued events while wl_surface is live; Mesa roundtrip reads them. */
    pump_events(0);
    yasl_surface_destroy(f->ys);
}

struct draw_call {
    struct fixture *f;
    const struct render_frame *frame;
    /* Present these CPU pixels and do not draw the frame. */
    uint32_t *pixels;
    const wui_tk_damage *damage;
    bool unpaced;
    /* The window has no drawable for the frame. */
    bool no_drawable;
    wui_tk_gpu_grid_status status;
    bool presented;
    wui_tk_vec2i size;
};

static void *no_drawable(void *ud)
{
    (void)ud;
    return NULL;
}

static void draw_cb(const wui_tk_yasl_gpu_frame *wf, void *ud)
{
    struct draw_call *call = ud;
    wui_tk_framebuffer fb = {
        .size = wf->size,
        .drawable = wf->drawable,
        .transaction = wf->transaction,
        .acquire = wf->acquire,
        .acquire_ud = wf->acquire_ud,
    };
    if (wf->drawable)
        ((wui_tk_gpu_target_desc *)wf->drawable)->allow_tearing = call->unpaced;
    if (call->no_drawable) {
        fb.drawable = NULL;
        fb.acquire = no_drawable;
    }
    call->size = wf->size;
    if (call->pixels) {
        fb.pixels = call->pixels;
        call->presented =
            wui_tk_gpu_present_pixels(call->f->g, &call->f->rs, &fb, call->damage) ==
            WUI_TK_GPU_GRID_PRESENTED;
    } else {
        call->status = render_gpu_draw(call->f->g, test_fonts(), &call->f->rs, &fb, call->frame);
    }
}

/*
 * Draws the frame. A backend can drop a frame when the GPU is behind, so a
 * dropped frame gets more tries, with time for the GPU between them.
 */
static wui_tk_gpu_grid_status draw(struct fixture *f, const struct render_frame *frame,
                                   bool unpaced)
{
    struct draw_call call = { .f = f, .frame = frame, .unpaced = unpaced };
    for (int attempt = 0; attempt < 200; attempt++) {
        bool drawn = wui_tk_yasl_gpu_draw(f->layer, f->ys, (wui_tk_yasl_gpu_watch){0}, false,
                                          draw_cb, &call);
        assert(drawn);
        if (call.status != WUI_TK_GPU_GRID_DROPPED)
            break;
        pump_events(5);
    }
    return call.status;
}

static wui_tk_vec2i surface_size(const struct fixture *f)
{
    struct yasl_surface_info info = yasl_surface_get_info(f->ys);
    return (wui_tk_vec2i){ .x = info.pixel_width, .y = info.pixel_height };
}

/* A terminal with some styled text, and its frame for the surface. */
static struct wsap_vtcore *text_terminal(struct terminal_frame *grid)
{
    struct wsap_vtcore *term =
        wsap_vtcore_new(&(struct wsap_vtcore_options){ .size = { .x = 80, .y = 25 } });
    assert(term);
    const char *text = "\033[1;32mHello \033[1;31mVulkan \033[4;34mRendering!\033[0m\r\n";
    wsap_vtcore_feed(term, text, strlen(text), 0);
    test_frame_init(grid, term, true);
    return term;
}

static struct render_frame frame_for(const struct fixture *f, const struct terminal_frame *grid)
{
    wui_tk_vec2i size = surface_size(f);
    struct render_frame frame = test_grid_frame(grid, size.x, size.y);
    frame.base = 0xFF181824u;
    return frame;
}

/* The backend starts, gives its device, and refuses calls without a drawable. */
static void test_lifecycle(void)
{
    wui_tk_gpu_context *g = wui_tk_gpu_create(NULL);
    wui_tk_gpu_native_handles dev = {0};
    if (!g || !wui_tk_gpu_get_native_handles(g, &dev) ||
        dev.backend != WUI_TK_GPU_BACKEND_VULKAN) {
        printf("vulkan_render_test: no Vulkan device, lifecycle skipped\n");
        wui_tk_gpu_destroy(g);
        return;
    }
    assert(dev.vk_instance && dev.vk_physical_device && dev.vk_device && dev.vk_graphics_queue);

    wui_tk_grid_surface surface = {0};
    wui_tk_framebuffer fb = { .size = { .x = 100, .y = 100 } };
    struct render_frame frame = {0};
    assert(render_gpu_draw(g, test_fonts(), &surface, &fb, &frame) == WUI_TK_GPU_GRID_UNUSED);
    assert(wui_tk_gpu_present_pixels(g, &surface, &fb, NULL) != WUI_TK_GPU_GRID_PRESENTED);
    assert(!wui_tk_gpu_get_native_handles(NULL, &dev));
    wui_tk_gpu_grid_surface_free(NULL);
    wui_tk_gpu_destroy(NULL);
    wui_tk_gpu_destroy(g);
}

/* A grid and every kind of UI op, drawn in each present mode and across resizes. */
static void test_presentation(void)
{
    struct fixture f;
    if (!fixture_open(&f, "presentation"))
        return;
    struct terminal_frame grid;
    struct wsap_vtcore *term = text_terminal(&grid);
    struct render_frame rf = frame_for(&f, &grid);

    wui_tk_scene scene = {0};
    assert(wui_tk_scene_reset(&scene, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK);
    assert(wui_tk_scene_add_rect_px(&scene, wui_tk_rect2i_make(10, 10, 200, 100),
                                    wui_tk_color_from_argb32(0xFF334455u)) == WUI_TK_OK);
    assert(wui_tk_scene_add_blend_rect_px(&scene, wui_tk_rect2i_make(20, 20, 180, 80),
                                          wui_tk_color_from_argb32(0xFFAABBCCu), 160) == WUI_TK_OK);
    assert(wui_tk_scene_add_rounded_rect_px(&scene, wui_tk_rect2i_make(250, 10, 150, 100),
                                            12, wui_tk_color_from_argb32(0xFF4488AAu)) == WUI_TK_OK);
    assert(wui_tk_scene_add_circle_px(&scene, wui_tk_vec2i_make(480, 60), 40,
                                      wui_tk_color_from_argb32(0xFF66BBAAu), 200) == WUI_TK_OK);
    assert(wui_tk_scene_add_shadow_px(&scene, wui_tk_rect2i_make(50, 150, 300, 120), 8, 12,
                                      wui_tk_color_from_argb32(0xAA000000u)) == WUI_TK_OK);
    uint32_t image_pixels[32 * 32];
    for (int i = 0; i < 32 * 32; i++)
        image_pixels[i] = 0xFF00FF00u | (uint32_t)i;
    wui_tk_image_ref image = { .size = { .x = 32, .y = 32 }, .pixels = image_pixels, .gen = 1 };
    assert(wui_tk_scene_add_cpu_image_px(&scene, wui_tk_vec2i_make(400, 160), &image) == WUI_TK_OK);
    rf.ui = &scene;

    /* More frames than frame slots. */
    for (int i = 0; i < 6; i++)
        assert(draw(&f, &rf, false) == WUI_TK_GPU_GRID_PRESENTED);
    /* The present mode that does not wait for the display, and back. */
    for (int i = 0; i < 3; i++)
        assert(draw(&f, &rf, true) == WUI_TK_GPU_GRID_PRESENTED);
    for (int i = 0; i < 3; i++)
        assert(draw(&f, &rf, false) == WUI_TK_GPU_GRID_PRESENTED);

    /* A new size, when the compositor permits one. */
    yasl_surface_request_size(f.ys, 800, 600);
    pump_events(20);
    rf = frame_for(&f, &grid);
    rf.ui = &scene;
    for (int i = 0; i < 3; i++)
        assert(draw(&f, &rf, false) == WUI_TK_GPU_GRID_PRESENTED);
    /* A new size for each frame, as in a live resize. */
    for (int i = 0; i < 6; i++) {
        yasl_surface_request_size(f.ys, 640 + (i + 1) * 16, 480 + (i + 1) * 12);
        pump_events(5);
        rf = frame_for(&f, &grid);
        rf.ui = &scene;
        assert(draw(&f, &rf, false) == WUI_TK_GPU_GRID_PRESENTED);
    }

    wui_tk_scene_destroy(&scene);
    wsap_vtcore_free(term);
    fixture_close(&f);
}

/* Presents CPU pixels: the whole canvas, then only a damaged part. */
static void test_cpu_pixels(void)
{
    struct fixture f;
    if (!fixture_open(&f, "cpu pixels"))
        return;
    wui_tk_vec2i size = surface_size(&f);
    size_t count = (size_t)size.x * (size_t)size.y;
    uint32_t *pixels = malloc(count * sizeof(*pixels));
    assert(pixels);
    for (size_t i = 0; i < count; i++)
        pixels[i] = 0xFF223344u;

    wui_tk_damage part = {
        .count = 1,
        .rects = { { .x = 8, .y = 8, .width = 64, .height = 32 } },
    };
    const wui_tk_damage *damages[] = { NULL, &part, &part };
    for (size_t i = 0; i < sizeof(damages) / sizeof(damages[0]); i++) {
        struct draw_call call = { .f = &f, .pixels = pixels, .damage = damages[i] };
        for (int attempt = 0; attempt < 200 && !call.presented; attempt++) {
            assert(wui_tk_yasl_gpu_draw(f.layer, f.ys, (wui_tk_yasl_gpu_watch){0}, false, draw_cb,
                                        &call));
            assert(wui_tk_vec2i_eq(call.size, size));
            if (!call.presented)
                pump_events(5);
        }
        assert(call.presented);
    }
    free(pixels);
    fixture_close(&f);
}

/* Fills the terminal with `count` wide glyphs that no earlier call used. */
static void feed_new_glyphs(struct wsap_vtcore *term, uint32_t *next_cp, int count)
{
    wsap_vtcore_feed(term, "\033[H", 3, 0);
    for (int i = 0; i < count; i++) {
        uint32_t cp = (*next_cp)++;
        char utf8[3] = {
            (char)(0xE0 | (cp >> 12)),
            (char)(0x80 | ((cp >> 6) & 0x3F)),
            (char)(0x80 | (cp & 0x3F)),
        };
        wsap_vtcore_feed(term, utf8, sizeof(utf8), 0);
    }
}

/*
 * Many new glyphs in each frame fill the atlas, so it must grow and then
 * start again. A UI image stays on screen all the time. Each frame must
 * still reach the GPU.
 */
static void test_atlas_growth(void)
{
    struct fixture f;
    if (!fixture_open(&f, "atlas growth"))
        return;
    struct wsap_vtcore *term =
        wsap_vtcore_new(&(struct wsap_vtcore_options){ .size = { .x = 100, .y = 30 } });
    assert(term);
    uint32_t image_pixels[16 * 16];
    for (int i = 0; i < 16 * 16; i++)
        image_pixels[i] = 0xFF8040C0u;
    wui_tk_image_ref image = { .size = { .x = 16, .y = 16 }, .pixels = image_pixels, .gen = 7 };
    wui_tk_scene scene = {0};
    assert(wui_tk_scene_reset(&scene, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK);
    assert(wui_tk_scene_add_cpu_image_px(&scene, wui_tk_vec2i_make(4, 4), &image) == WUI_TK_OK);

    /* CJK ideographs: two cells wide, and thousands of them exist. */
    uint32_t next_cp = 0x4E00;
    for (int batch = 0; batch < 14; batch++) {
        feed_new_glyphs(term, &next_cp, 50 * 30);
        struct terminal_frame grid;
        test_frame_init(&grid, term, true);
        struct render_frame rf = frame_for(&f, &grid);
        rf.ui = &scene;
        assert(draw(&f, &rf, false) == WUI_TK_GPU_GRID_PRESENTED);
    }
    wui_tk_scene_destroy(&scene);
    wsap_vtcore_free(term);
    fixture_close(&f);
}

/*
 * The backend keeps one texture for each UI image of a frame. A frame with
 * more images than the backend started with adds textures, and a full pool
 * of descriptors adds a bigger pool. Every image of that frame still
 * presents, and no image takes the texture of another.
 */
static void test_image_slots(void)
{
    struct fixture f;
    if (!fixture_open(&f, "image slots"))
        return;
    struct terminal_frame grid;
    struct wsap_vtcore *term = text_terminal(&grid);
    struct render_frame rf = frame_for(&f, &grid);

    /* More images than the 64 descriptor sets of the first pool give. */
    enum { IMAGES = 70, SIDE = 8 };
    static uint32_t pixels[IMAGES][SIDE * SIDE];
    wui_tk_image_ref images[IMAGES];
    for (int i = 0; i < IMAGES; i++) {
        for (int p = 0; p < SIDE * SIDE; p++)
            pixels[i][p] = 0xFF000000u | (uint32_t)(i * 3);
        images[i] = (wui_tk_image_ref){
            .size = { .x = SIDE, .y = SIDE }, .pixels = pixels[i], .gen = 1,
        };
    }
    for (int n = 1; n <= IMAGES; n += 23) {
        wui_tk_scene scene = {0};
        assert(wui_tk_scene_reset(&scene, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK);
        for (int i = 0; i < n; i++)
            assert(wui_tk_scene_add_cpu_image_px(&scene, wui_tk_vec2i_make(10 + i % 10 * 10,
                                                                           10 + i / 10 * 10),
                                                 &images[i]) == WUI_TK_OK);
        rf.ui = &scene;
        assert(draw(&f, &rf, false) == WUI_TK_GPU_GRID_PRESENTED);
        wui_tk_scene_destroy(&scene);
    }
    {
        /* The last frame holds every image at once. */
        wui_tk_scene scene = {0};
        assert(wui_tk_scene_reset(&scene, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK);
        for (int i = 0; i < IMAGES; i++)
            assert(wui_tk_scene_add_cpu_image_px(&scene, wui_tk_vec2i_make(10 + i % 10 * 10,
                                                                           10 + i / 10 * 10),
                                                 &images[i]) == WUI_TK_OK);
        rf.ui = &scene;
        assert(draw(&f, &rf, false) == WUI_TK_GPU_GRID_PRESENTED);
        wui_tk_scene_destroy(&scene);
    }

    /* An image that changes in place: the same buffer with a new generation.
     * The scene holds a copy of the image reference, so each frame adds the
     * image again to pass the new generation. */
    wui_tk_scene scene = {0};
    rf.ui = &scene;
    for (int i = 0; i < 4; i++) {
        pixels[0][0] = 0xFF000000u | (uint32_t)i;
        images[0].gen++;
        assert(wui_tk_scene_reset(&scene, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK);
        assert(wui_tk_scene_add_cpu_image_px(&scene, wui_tk_vec2i_make(10, 10), &images[0]) ==
               WUI_TK_OK);
        assert(draw(&f, &rf, false) == WUI_TK_GPU_GRID_PRESENTED);
    }
    wui_tk_scene_destroy(&scene);
    wsap_vtcore_free(term);
    fixture_close(&f);
}

/*
 * A frame with a new image is dropped, because the window has no drawable.
 * Then the image goes away. The backend must not read its pixels later.
 * A sanitizer build shows a read of the freed pixels.
 */
static void test_dropped_frame_image(void)
{
    struct fixture f;
    if (!fixture_open(&f, "dropped frame"))
        return;
    struct terminal_frame grid;
    struct wsap_vtcore *term = text_terminal(&grid);
    struct render_frame rf = frame_for(&f, &grid);

    uint32_t *image_pixels = malloc(64 * 64 * sizeof(*image_pixels));
    assert(image_pixels);
    memset(image_pixels, 0x80, 64 * 64 * sizeof(*image_pixels));
    wui_tk_image_ref image = { .size = { .x = 64, .y = 64 }, .pixels = image_pixels, .gen = 3 };
    wui_tk_scene scene = {0};
    assert(wui_tk_scene_reset(&scene, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK);
    assert(wui_tk_scene_add_cpu_image_px(&scene, wui_tk_vec2i_make(30, 30), &image) == WUI_TK_OK);
    rf.ui = &scene;

    struct draw_call dropped = { .f = &f, .frame = &rf, .no_drawable = true };
    assert(wui_tk_yasl_gpu_draw(f.layer, f.ys, (wui_tk_yasl_gpu_watch){0}, false, draw_cb,
                                &dropped));
    assert(dropped.status == WUI_TK_GPU_GRID_DROPPED);

    free(image_pixels);
    rf.ui = NULL;
    for (int i = 0; i < 3; i++)
        assert(draw(&f, &rf, false) == WUI_TK_GPU_GRID_PRESENTED);

    wui_tk_scene_destroy(&scene);
    wsap_vtcore_free(term);
    fixture_close(&f);
}

int main(void)
{
    /* Without the font session a frame has no grid and no UI. */
    wui_tk_srgb_build_luts();
    test_fonts_attach();
    wui_tk_grid_cell_metrics fm = {0};
    assert(wui_tk_grid_get_cell_metrics(test_fonts(), (wui_tk_grid_font){0}, &fm) == WUI_TK_OK);
    assert(fm.cell_w > 0 && fm.cell_h > 0);
    have_display = yasl_init(&(struct yasl_options){ .backend = YASL_BACKEND_AUTO }) >= 0;
    test_lifecycle();
    test_presentation();
    test_cpu_pixels();
    test_atlas_growth();
    test_image_slots();
    test_dropped_frame_image();
    test_frame_helpers_fini();
    if (have_display)
        yasl_shutdown();
    wui_tk_shadow_release_thread_cache();
    wui_tk_grid_thread_scratch_release();
    test_fonts_fini();
    if (!frame_tests_ran) {
        printf("vulkan_render_test: no frame test ran, skipped\n");
        return TEST_SKIP_STATUS;
    }
    printf("vulkan_render_test passed\n");
    return 0;
}
