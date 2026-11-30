#define _POSIX_C_SOURCE 200809L
/*
 * Pixel regressions of the renderer, through render_draw() and the scene
 * painter only. The full-paint oracle is a second renderer with no cell
 * cache and no workers that paints a frame with no history.
 *
 * With --bench, the file is render-bench: the flood cases, the
 * incremental cases on one persistent canvas, and the full-paint cases.
 */
#include <wui_tk/color.h>
#include <wui_tk/damage.h>
#include <wui_tk/font.h>
#include <wui_tk/geom.h>
#include <wui_tk/grid.h>
#include <wui_tk/render.h>
#include <wui_tk/scene.h>
#include "../helpers/render_frame_helpers.h"
#include "../helpers/render_draw.h"
#include "terminal/render/term_frame.h"
#include "terminal/render/term_render.h"
#include "term_api.h"
#include "helpers/flood.h"

#define CELL_W (wui_tk_font_instance_metrics(test_font())->cell_w)
#define CELL_H (wui_tk_font_instance_metrics(test_font())->cell_h)
#include <assert.h>
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static wui_tk_renderer *test_renderer(void)
{
    return wui_tk_renderer_create(&(wui_tk_renderer_desc){ .disable_gpu = true });
}

static void feed(struct wsap_vtcore *t, const char *s) { wsap_vtcore_feed(t, s, strlen(s), 0); }

static const wui_tk_damage no_ui_damage = {0};

/*
 * Paints `grid` in `font` over the whole canvas, with no UI. `history`
 * NULL keeps no state.
 */
static wui_tk_grid_result draw_grid(wui_tk_renderer *r, uint32_t *px, wui_tk_vec2i size,
                                    wui_tk_framebuffer_history *history, bool fresh,
                                    const struct terminal_frame *grid,
                                    wui_tk_font_instance *font)
{
    wui_tk_framebuffer target = {
        .pixels = px, .size = size, .fresh = fresh, .history = history,
    };
    struct render_frame frame = {
        .grid = { .frame = grid, .font = font, .rect = { .width = size.x, .height = size.y } },
        .ui_font = font,
        .ui_damage = &no_ui_damage,
    };
    return render_draw(r, &target, &frame);
}

static wui_tk_grid_result draw_scene(wui_tk_renderer *r, uint32_t *px, wui_tk_vec2i size,
                                     wui_tk_framebuffer_history *history, bool fresh,
                                     const wui_tk_scene *scene,
                                     const wui_tk_damage *damage, uint32_t base)
{
    wui_tk_framebuffer target = {
        .pixels = px, .size = size, .fresh = fresh, .history = history,
    };
    struct render_frame frame = {
        .base = base,
        .ui = scene,
        .ui_font = test_font(),
        .ui_damage = damage,
    };
    return render_draw(r, &target, &frame);
}

static struct wsap_vtcore_theme default_theme(void)
{
    struct wsap_vtcore_theme theme;
    wsap_vtcore_theme_default(&theme);
    return theme;
}

#define DEFAULT_FG (default_theme().fg)
#define DEFAULT_BG (default_theme().bg)
static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}
#if defined(__SSE4_2__)
#include <immintrin.h>
static uint64_t hash(const uint32_t *pixels, size_t count)
{
    const uint64_t *p64 = (const uint64_t *)pixels;
    size_t n64 = (count * sizeof(uint32_t)) / sizeof(uint64_t);
    uint64_t c0 = 0, c1 = 0, c2 = 0, c3 = 0, c4 = 0, c5 = 0, c6 = 0, c7 = 0;
    size_t i = 0;
    for (; i + 8 <= n64; i += 8) {
        c0 = _mm_crc32_u64(c0, p64[i]);
        c1 = _mm_crc32_u64(c1, p64[i+1]);
        c2 = _mm_crc32_u64(c2, p64[i+2]);
        c3 = _mm_crc32_u64(c3, p64[i+3]);
        c4 = _mm_crc32_u64(c4, p64[i+4]);
        c5 = _mm_crc32_u64(c5, p64[i+5]);
        c6 = _mm_crc32_u64(c6, p64[i+6]);
        c7 = _mm_crc32_u64(c7, p64[i+7]);
    }
    for (; i < n64; i++) {
        c0 = _mm_crc32_u64(c0, p64[i]);
    }
    return c0 ^ (c1 * 31) ^ (c2 * 1009) ^ (c3 * 1000003) ^
           (c4 * 1000000007ULL) ^ (c5 * 6364136223846793005ULL) ^
           (c6 * 1442695040888963407ULL) ^ (c7 * 11400714819323198485ULL);
}
#else
static uint64_t hash(const uint32_t *pixels, size_t count)
{
    uint64_t h = UINT64_C(1469598103934665603);
    for (size_t i = 0; i < count; i++) h = (h ^ pixels[i]) * UINT64_C(1099511628211);
    return h;
}
#endif

/* ---- Lifecycle ---------------------------------------------------------- */

static void renderer_lifecycle_test(void)
{
    wui_tk_renderer *r = test_renderer();
    assert(r);
    struct wsap_vtcore *t = tt_new(1, 1);
    assert(t);
    feed(t, "\033[?25l");
    uint32_t pixels[CELL_W * CELL_H];
    test_renderer_paint(r, pixels, CELL_W, CELL_H, t, true);
    for (size_t i = 0; i < sizeof(pixels) / sizeof(*pixels); i++)
        assert(pixels[i] == DEFAULT_BG);
    test_renderer_destroy(r);
    wsap_vtcore_free(t);
}

#ifdef __linux__
static int live_thread_count(void)
{
    DIR *d = opendir("/proc/self/task");
    assert(d);
    int n = 0;
    while (readdir(d))
        n++;
    closedir(d);
    return n;
}

/* A joined thread can stay in /proc for a short time. */
static bool thread_count_settles(int want)
{
    for (int i = 0; i < 200; i++) {
        if (live_thread_count() == want)
            return true;
        nanosleep(&(struct timespec){ .tv_nsec = 10 * 1000 * 1000 }, NULL);
    }
    return false;
}

/*
 * A frame with enough work makes the pool start its workers. A worker that
 * fails to start is left out (renderer_create), so the count can grow by
 * less than the number that the renderer asks for.
 */
static bool thread_count_grows(int base)
{
    for (int i = 0; i < 200; i++) {
        if (live_thread_count() > base)
            return true;
        nanosleep(&(struct timespec){ .tv_nsec = 10 * 1000 * 1000 }, NULL);
    }
    return false;
}

/*
 * The thread count after the joined threads of earlier tests leave /proc.
 * The count only goes down while they leave, so it is settled when it
 * stays the same for 100 ms.
 */
static int settled_thread_count(void)
{
    int n = live_thread_count();
    for (int same = 0, i = 0; same < 10 && i < 300; i++) {
        nanosleep(&(struct timespec){ .tv_nsec = 10 * 1000 * 1000 }, NULL);
        int now = live_thread_count();
        same = now == n ? same + 1 : 0;
        n = now;
    }
    return n;
}
#endif

/*
 * Each renderer owns its workers. The first frame with enough work starts
 * them, and destroy joins every one of them.
 *
 * The pool starts at the first frame that has more than POOL_SERIAL_CELLS
 * dirty cells (render/cpu/pool.h), not at renderer_create(). So the frame
 * below is large enough for the parallel path, and the thread count of the
 * process shows the state of the pool:
 * - renderer_create() adds no thread;
 * - the frame adds the workers, and they stay while the renderer lives;
 * - renderer_destroy() joins them, so the count comes back to the baseline.
 * A renderer that does not join its workers keeps the count above the
 * baseline, and thread_count_settles() times out.
 */
static void worker_pool_lifecycle_test(void)
{
    struct wsap_vtcore *t = tt_new(80, 30);
    assert(t);
    feed(t, "\033[?25lParallel rendering lifecycle test");
    int w = 80 * CELL_W, h = 30 * CELL_H;
    size_t bytes = (size_t)w * h * sizeof(uint32_t);
    uint32_t *want = malloc(bytes), *got = malloc(bytes);
    assert(want && got);
    test_render_paint_full(want, w, h, true, t);
#ifdef __linux__
    int before = settled_thread_count();
#endif
    for (int round = 0; round < 3; round++) {
        wui_tk_renderer *r = wui_tk_renderer_create(&(wui_tk_renderer_desc){
            .disable_gpu = true,
            .cpu_threads = 3,
        });
        assert(r);
#ifdef __linux__
        assert(live_thread_count() == before);
#endif
        memset(got, 0x5a, bytes);
        test_renderer_paint(r, got, w, h, t, true);
        assert(!memcmp(want, got, bytes));
#ifdef __linux__
        assert(thread_count_grows(before));
#endif
        test_renderer_destroy(r);
#ifdef __linux__
        assert(thread_count_settles(before));
#endif
    }
    wui_tk_renderer *r = wui_tk_renderer_create(&(wui_tk_renderer_desc){
        .disable_gpu = true,
        .cpu_threads = WUI_TK_RENDER_NONE });
    assert(r);
#ifdef __linux__
    assert(live_thread_count() == before);
#endif
    test_renderer_paint(r, got, w, h, t, true);
    assert(!memcmp(want, got, bytes));
#ifdef __linux__
    /* WUI_TK_RENDER_NONE paints the same large frame with no worker. */
    assert(live_thread_count() == before);
#endif
    test_renderer_destroy(r);
    free(want);
    free(got);
    wsap_vtcore_free(t);
}

#ifdef __linux__
/* A font of another scale changes the cell size. It starts no thread. */
static void scale_respawn_test(void)
{
    struct wsap_vtcore *t = tt_new(8, 10);
    assert(t);
    feed(t, "\033[?25lscale churn");
    int w = 8 * CELL_W, h = 10 * CELL_H;
    wui_tk_vec2i size = { .x = w, .y = h };
    size_t bytes = (size_t)w * h * sizeof(uint32_t);
    uint32_t *px = malloc(bytes), *want = malloc(bytes);
    assert(px && want);
    test_render_paint_full(want, w, h, true, t);

    wui_tk_renderer *r = test_renderer();
    assert(r);
    struct terminal_frame frame;
    test_frame_init(&frame, t, true);
    wui_tk_framebuffer_history history = {0};
    (void)draw_grid(r, px, size, &history, true, &frame, test_font());
    assert(!memcmp(px, want, bytes));

    int before = settled_thread_count();
    const wui_tk_font_instance_desc desc = {
        .size = { .pt = wui_tk_font_instance_size_pt(wui_tk_font_instance_default()), .scale_120 = 180 },
    };
    wui_tk_font_instance *big = wui_tk_font_instance_acquire(&desc);
    assert(big && big != wui_tk_font_instance_default());
    for (int i = 0; i < 8; i++) {
        (void)draw_grid(r, px, size, &history, false, &frame, big);
        (void)draw_grid(r, px, size, NULL, false, &frame, big);
        (void)draw_grid(r, px, size, &history, false, &frame, test_font());
        assert(!memcmp(px, want, bytes));
    }
    assert(live_thread_count() == before);
    wui_tk_font_instance_unref(big);

    wui_tk_framebuffer_history_release(&history);
    wui_tk_renderer_destroy(r);
    free(px);
    free(want);
    wsap_vtcore_free(t);
}
#endif

/* ---- Targets ------------------------------------------------------------ */

static void clipped_target_test(void)
{
    struct wsap_vtcore *t = tt_new(8, 4);
    assert(t);
    feed(t, "\033[?25l\033[41mABCDEFGH\r\n\033[4m12345678");
    const int widths[] = {1, CELL_W - 1, CELL_W, 3 * CELL_W + 1};
    for (unsigned i = 0; i < sizeof(widths) / sizeof(*widths); i++) {
        int w = widths[i], h = 2 * CELL_H + 1;
        size_t bytes = (size_t)w * h * sizeof(uint32_t);
        uint32_t *full = malloc(bytes), *incremental = malloc(bytes);
        assert(full && incremental);
        wui_tk_renderer *r = test_renderer();
        assert(r);
        test_render_paint_full(full, w, h, true, t);
        test_renderer_paint(r, incremental, w, h, t, true);
        tcheck_same("clipped target", incremental, full, (wui_tk_vec2i){ .x = w, .y = h });
        test_renderer_paint(r, incremental, w, h, t, true);
        tcheck_same("clipped target, again", incremental, full,
                    (wui_tk_vec2i){ .x = w, .y = h });
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                if (x >= w / CELL_W * CELL_W || y >= 2 * CELL_H)
                    assert(full[(size_t)y * w + x] == DEFAULT_BG);
        test_renderer_destroy(r);
        free(full);
        free(incremental);
    }
    wsap_vtcore_free(t);
}

/* The frame claims 300 rows, but the snapshot has 4. */
static void oversized_frame_test(void)
{
    struct wsap_vtcore *t = tt_new(8, 4);
    assert(t);
    feed(t, "\033[?25lABCD");
    int w = 8 * CELL_W, h = 300 * CELL_H;
    wui_tk_vec2i size = { .x = w, .y = h };
    uint32_t *px = malloc((size_t)w * h * sizeof(*px));
    uint32_t *expected = malloc((size_t)w * h * sizeof(*expected));
    assert(px && expected);
    wui_tk_renderer *r = test_renderer();
    assert(r);

    struct terminal_frame frame;
    test_frame_init(&frame, t, true);
    frame.rows = 300;

    wui_tk_framebuffer_history history = {0};
    (void)test_draw_once(test_oracle(), expected, w, h, &frame);
    for (int i = 0; i < 4; i++) {
        (void)draw_grid(r, px, size, &history, i == 0, &frame, test_font());
        tcheck_same("oversized frame", px, expected, size);
    }
    wui_tk_framebuffer_history_release(&history);
    free(expected);
    wui_tk_renderer_destroy(r);
    free(px);
    wsap_vtcore_free(t);
}

static void empty_frame_clears_and_invalidates_grid_test(void)
{
    struct wsap_vtcore *t = tt_new(8, 3);
    struct wsap_vtcore_snapshot *snap = wsap_vtcore_snapshot_new();
    wui_tk_renderer *r = test_renderer();
    const int w = 8 * CELL_W, h = 3 * CELL_H;
    size_t count = (size_t)w * h;
    uint32_t *px = calloc(count, sizeof(*px));
    uint32_t *expected = malloc(count * sizeof(*expected));
    wui_tk_framebuffer_history history = {0};
    assert(t && snap && r && px && expected);
    feed(t, "resume me");
    assert(wsap_vtcore_snapshot_update(snap, t));
    struct terminal_frame grid;
    terminal_frame_init(&grid, snap, false);
    wui_tk_framebuffer target = {
        .pixels = px, .size = { .x = w, .y = h }, .fresh = true, .history = &history,
    };
    struct render_frame frame = test_grid_frame(&grid, w, h);
    (void)test_draw_once(test_oracle(), expected, w, h, &grid);
    (void)render_draw(r, &target, &frame);
    assert(!memcmp(px, expected, count * sizeof(*px)));

    target.fresh = false;
    frame = (struct render_frame){ .base = 0xFF123456u };
    wui_tk_grid_result res = render_draw(r, &target, &frame);
    assert(wui_tk_damage_is_all(&res.damage));
    for (size_t i = 0; i < count; i++)
        assert(px[i] == frame.base);

    frame = test_grid_frame(&grid, w, h);
    res = render_draw(r, &target, &frame);
    assert(wui_tk_damage_is_all(&res.damage));
    assert(!memcmp(px, expected, count * sizeof(*px)));
    wui_tk_framebuffer_history_release(&history);
    wsap_vtcore_snapshot_free(snap);
    wui_tk_renderer_destroy(r);
    free(px); free(expected); wsap_vtcore_free(t);
}

static void repaint_emits_damage_test(void)
{
    struct wsap_vtcore *t = tt_new(8, 2);
    feed(t, "ABCD");
    int w = 8 * CELL_W, h = 2 * CELL_H;
    wui_tk_vec2i size = { .x = w, .y = h };
    uint32_t *px = calloc((size_t)w * h, sizeof(uint32_t));
    assert(px);
    wui_tk_framebuffer_history history = {0};
    wui_tk_framebuffer target = {
        .pixels = px, .size = size, .fresh = true, .history = &history,
    };
    static const wui_tk_damage none = {0};
    struct terminal_frame grid;
    test_frame_init(&grid, t, false);
    struct render_frame frame = test_grid_frame(&grid, w, h);
    frame.ui_damage = &none;
    wui_tk_renderer *r = test_renderer();
    (void)render_draw(r, &target, &frame);

    target.fresh = false;
    wui_tk_grid_result res = render_draw(r, &target, &frame);
    assert(wui_tk_damage_is_empty(&res.damage));

    frame.repaint = true;
    res = render_draw(r, &target, &frame);
    assert(!wui_tk_damage_is_empty(&res.damage));
    wui_tk_rect2i bnds = wui_tk_damage_bounds(&res.damage);
    assert(wui_tk_damage_is_all(&res.damage) || (bnds.width == w && bnds.height == h));
    assert(tdamage_area(&res.damage, size) == (long)w * h);

    wui_tk_framebuffer_history_release(&history);
    wui_tk_renderer_destroy(r);
    free(px);
    wsap_vtcore_free(t);
}

static void null_history_draw_test(void)
{
    struct wsap_vtcore *t = tt_new(8, 2);
    feed(t, "ABCD");
    int w = 8 * CELL_W, h = 2 * CELL_H;
    uint32_t *px = calloc((size_t)w * h, sizeof(uint32_t));
    assert(px);
    wui_tk_framebuffer target = { .pixels = px, .size = { .x = w, .y = h } };
    wui_tk_scene scene = {0};
    assert(wui_tk_scene_reset(&scene, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK);
    assert(wui_tk_scene_add_rect_px(&scene, wui_tk_rect2i_make(0, 0, w, h),
                                    wui_tk_color_from_argb32(0xFF112233u)) == WUI_TK_OK);
    struct terminal_frame grid;
    test_frame_init(&grid, t, false);
    struct render_frame frame = test_grid_frame(&grid, w, h);
    frame.ui = &scene;
    wui_tk_renderer *r = test_renderer();
    for (int i = 0; i < 2; i++) {
        memset(px, 0, (size_t)w * h * sizeof(uint32_t));
        wui_tk_grid_result res = render_draw(r, &target, &frame);
        assert(wui_tk_damage_is_all(&res.damage));
        for (int p = 0; p < w * h; p++)
            assert(px[p] == 0xFF112233u);
    }

    wui_tk_renderer_destroy(r);
    wui_tk_scene_destroy(&scene);
    free(px);
    wsap_vtcore_free(t);
}

/*
 * A popup canvas over base 0. NULL UI damage repaints the scene. Empty UI
 * damage trusts the canvas, so a canvas that the caller cleared must be
 * fresh.
 */
static void popup_cleared_target_test(void)
{
    enum { W = 32, H = 16 };
    uint32_t px[W * H];
    wui_tk_vec2i size = { .x = W, .y = H };
    wui_tk_renderer *r = test_renderer();
    assert(r);

    wui_tk_scene scene = {0};
    assert(wui_tk_scene_reset(&scene, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK);
    assert(wui_tk_scene_add_rect_px(&scene, wui_tk_rect2i_make(4, 4, 10, 8),
                                    wui_tk_color_from_argb32(0xFF112233u)) == WUI_TK_OK);
    const uint32_t ink = 0xFF112233u;
    static const wui_tk_damage none = {0};
    wui_tk_framebuffer_history history = {0};

    for (int i = 0; i < 3; i++) {
        memset(px, 0, sizeof(px));
        (void)draw_scene(r, px, size, &history, i == 0, &scene, NULL, 0);
        assert(px[6 * W + 6] == ink);
        assert(px[0] == 0);
    }

    memset(px, 0, sizeof(px));
    wui_tk_grid_result res = draw_scene(r, px, size, &history, false, &scene, &none, 0);
    assert(wui_tk_damage_is_empty(&res.damage));
    assert(px[6 * W + 6] == 0);

    res = draw_scene(r, px, size, &history, true, &scene, &none, 0);
    assert(wui_tk_damage_is_all(&res.damage));
    assert(px[6 * W + 6] == ink);

    wui_tk_framebuffer_history_release(&history);
    wui_tk_renderer_destroy(r);
    wui_tk_scene_destroy(&scene);
}

/* An opaque UI rect over a grid row stays on top when that row repaints. */
static void overlay_grid_repaint_test(void)
{
    struct wsap_vtcore *t = tt_new(8, 4);
    assert(t);
    feed(t, "\033[?25l");
    feed(t, "AAAA\r\nBBBB\r\nCCCC\r\nDDDD");
    int w = 8 * CELL_W, h = 4 * CELL_H;
    wui_tk_vec2i size = { .x = w, .y = h };
    size_t bytes = (size_t)w * h * sizeof(uint32_t);
    uint32_t *px = calloc(1, bytes), *want = malloc(bytes);
    assert(px && want);
    wui_tk_renderer *r = test_renderer();
    assert(r);

    wui_tk_scene scene = {0};
    assert(wui_tk_scene_reset(&scene, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK);
    const uint32_t ink = 0xFF112233u;
    assert(wui_tk_scene_add_rect_px(&scene, wui_tk_rect2i_make(0, CELL_H, w, CELL_H),
                                    wui_tk_color_from_argb32(ink)) == WUI_TK_OK);

    const size_t probe = (size_t)(CELL_H + 3) * w + (w - 5);
    static const wui_tk_damage none = {0};
    wui_tk_framebuffer_history history = {0};
    wui_tk_framebuffer target = {
        .pixels = px, .size = size, .fresh = true, .history = &history,
    };

    struct terminal_frame grid;
    test_frame_init(&grid, t, false);
    struct render_frame input = test_grid_frame(&grid, w, h);
    input.ui = &scene;
    (void)render_draw(r, &target, &input);
    assert(px[probe] == ink);

    feed(t, "\033[2;1HZZZZ");
    target.fresh = false;
    input.ui_damage = &none;
    test_frame_init(&grid, t, false);
    (void)render_draw(r, &target, &input);
    assert(px[probe] == ink);
    (void)tdraw_fresh(test_oracle(), want, size, &input);
    tcheck_same("overlay over a repainted row", px, want, size);

    wui_tk_framebuffer_history_release(&history);
    wui_tk_renderer_destroy(r);
    wui_tk_scene_destroy(&scene);
    free(px);
    free(want);
    wsap_vtcore_free(t);
}

/* ---- Scroll and surfaces ------------------------------------------------ */

/*
 * One line scrolls in per step. The persistent canvas equals a fresh paint,
 * and the rows that only moved show the pixels they showed one row lower.
 * A second canvas sees every other frame, so it scrolls by two lines.
 */
static void scroll_pixels_test(void)
{
    struct wsap_vtcore *t = tt_new(40, 8);
    struct wsap_vtcore_snapshot *snap = wsap_vtcore_snapshot_new();
    wui_tk_renderer *r = test_renderer();
    int w = 40 * CELL_W + 3, h = 8 * CELL_H + 5;
    wui_tk_vec2i size = { .x = w, .y = h };
    size_t bytes = (size_t)w * h * sizeof(uint32_t);
    uint32_t *px = calloc(1, bytes), *px2 = calloc(1, bytes);
    uint32_t *full = calloc(1, bytes), *before = calloc(1, bytes);
    assert(t && snap && r && px && px2 && full && before);
    for (int i = 0; i < 12; i++) {
        char line[80];
        snprintf(line, sizeof(line), "row %02d -> café 日本語\r\n", i);
        feed(t, line);
    }
    wui_tk_framebuffer_history history = {0}, history2 = {0};
    bool had_selection = false;
    for (int step = 0; step < 14; step++) {
        if (step) {
            char line[80];
            snprintf(line, sizeof(line), "next %02d -> 日本語\r\n", step);
            feed(t, line);
        }
        if (step == 4)
            tt_select(t, 1, 2, 10, 4);
        if (step == 7)
            wsap_vtcore_select_clear(t);
        assert(wsap_vtcore_snapshot_update(snap, t));
        struct terminal_frame frame;
        terminal_frame_init(&frame, snap, true);
        (void)test_draw_once(test_oracle(), full, w, h, &frame);
        memcpy(before, px, bytes);
        wui_tk_grid_result res = draw_grid(r, px, size, &history, step == 0, &frame, test_font());
        tcheck_same("scroll", px, full, size);
        tcheck_damage("scroll", before, px, size, &res.damage);
        if (step && !had_selection && !frame.has_selection) {
            /* Rows 0..5 now show what rows 1..6 showed. */
            for (int y = 0; y < 6 * CELL_H; y++)
                assert(!memcmp(px + (size_t)y * w, before + (size_t)(y + CELL_H) * w,
                               (size_t)w * sizeof(uint32_t)));
        }
        had_selection = frame.has_selection;
        res = draw_grid(r, px, size, &history, false, &frame, test_font());
        assert(wui_tk_damage_is_empty(&res.damage));
        tcheck_same("scroll, idle", px, full, size);
        if (step % 2 == 0) {
            (void)draw_grid(r, px2, size, &history2, step == 0, &frame, test_font());
            tcheck_same("scroll, second canvas", px2, full, size);
        }
    }
    wui_tk_framebuffer_history_release(&history);
    wui_tk_framebuffer_history_release(&history2);
    wui_tk_renderer_destroy(r);
    wsap_vtcore_snapshot_free(snap);
    wsap_vtcore_free(t);
    free(px); free(px2); free(full); free(before);
}

/* Two canvases with their own histories do not see each other's frames. */
static void surface_histories_are_independent_test(void)
{
    struct wsap_vtcore *a = tt_new(12, 3);
    struct wsap_vtcore *b = tt_new(12, 3);
    struct wsap_vtcore_snapshot *sa = wsap_vtcore_snapshot_new();
    struct wsap_vtcore_snapshot *sb = wsap_vtcore_snapshot_new();
    wui_tk_renderer *r = test_renderer();
    const int w = 12 * CELL_W, h = 3 * CELL_H;
    wui_tk_vec2i size = { .x = w, .y = h };
    size_t bytes = (size_t)w * h * sizeof(uint32_t);
    uint32_t *pa = calloc(1, bytes), *pb = calloc(1, bytes);
    uint32_t *ea = malloc(bytes), *eb = malloc(bytes);
    wui_tk_framebuffer_history ha = {0}, hb = {0};
    assert(a && b && sa && sb && r && pa && pb && ea && eb);
    feed(a, "AAAA");
    feed(b, "BBBB");
    assert(wsap_vtcore_snapshot_update(sa, a));
    assert(wsap_vtcore_snapshot_update(sb, b));
    struct terminal_frame fa, fb;
    terminal_frame_init(&fa, sa, false);
    terminal_frame_init(&fb, sb, false);
    (void)test_draw_once(test_oracle(), ea, w, h, &fa);
    (void)test_draw_once(test_oracle(), eb, w, h, &fb);
    (void)draw_grid(r, pa, size, &ha, true, &fa, test_font());
    (void)draw_grid(r, pb, size, &hb, true, &fb, test_font());
    assert(!memcmp(pa, ea, bytes));
    assert(!memcmp(pb, eb, bytes));
    wui_tk_grid_result res = draw_grid(r, pa, size, &ha, false, &fa, test_font());
    assert(wui_tk_damage_is_empty(&res.damage));
    assert(!memcmp(pa, ea, bytes));
    assert(!memcmp(pb, eb, bytes));

    /* A changes. B draws its own unchanged frame next: no damage. */
    feed(a, "\r\nmore");
    assert(wsap_vtcore_snapshot_update(sa, a));
    terminal_frame_init(&fa, sa, false);
    (void)test_draw_once(test_oracle(), ea, w, h, &fa);
    res = draw_grid(r, pa, size, &ha, false, &fa, test_font());
    assert(!wui_tk_damage_is_empty(&res.damage) && !wui_tk_damage_is_all(&res.damage));
    assert(!memcmp(pa, ea, bytes));
    res = draw_grid(r, pb, size, &hb, false, &fb, test_font());
    assert(wui_tk_damage_is_empty(&res.damage));
    assert(!memcmp(pb, eb, bytes));

    /* A gets a new size and a new font. B is still current. */
    const wui_tk_font_instance_desc other_desc = {
        .size = { .pt = wui_tk_font_instance_size_pt(test_font()) + 2,
                  .scale_120 = wui_tk_font_instance_scale_120(test_font()) },
    };
    wui_tk_font_instance *other = wui_tk_font_instance_acquire(&other_desc);
    const int rw = w + 7, rh = h + 5;
    wui_tk_vec2i rsize = { .x = rw, .y = rh };
    size_t resized_bytes = (size_t)rw * rh * sizeof(uint32_t);
    uint32_t *resized = calloc(1, resized_bytes);
    uint32_t *resized_expected = malloc(resized_bytes);
    assert(other && resized && resized_expected);
    (void)draw_grid(test_oracle(), resized_expected, rsize, NULL, false, &fa, other);
    (void)draw_grid(r, resized, rsize, &ha, true, &fa, other);
    assert(!memcmp(resized, resized_expected, resized_bytes));
    res = draw_grid(r, pb, size, &hb, false, &fb, test_font());
    assert(wui_tk_damage_is_empty(&res.damage));
    assert(!memcmp(pb, eb, bytes));
    wui_tk_font_instance_unref(other);
    free(resized); free(resized_expected);
    wui_tk_framebuffer_history_release(&ha);
    wui_tk_framebuffer_history_release(&hb);
    wsap_vtcore_snapshot_free(sa);
    wsap_vtcore_snapshot_free(sb);
    wui_tk_renderer_destroy(r);
    free(pa); free(pb); free(ea); free(eb);
    wsap_vtcore_free(a); wsap_vtcore_free(b);
}

/* ---- Text --------------------------------------------------------------- */

/* A glyph in one style does not replace the glyph of another style. */
static void style_cache_test(void)
{
    struct wsap_vtcore *plain = tt_new(2, 1), *bold = tt_new(2, 1);
    assert(plain && bold);

    feed(plain, "\033[?25l\xe1\x80\x80");
    feed(bold, "\033[?25l\033[1m\xe1\x80\x80");
    int w = 2 * CELL_W, h = CELL_H;
    size_t bytes = (size_t)w * h * sizeof(uint32_t);
    uint32_t *expected = malloc(bytes), *actual = malloc(bytes);
    assert(expected && actual);
    wui_tk_glyph_cache_rebuild(test_font());
    test_render_paint_full(expected, w, h, true, plain);
    test_render_paint_full(actual, w, h, true, bold);
    test_render_paint_full(actual, w, h, true, plain);
    assert(!memcmp(expected, actual, bytes));

    wui_tk_renderer *r = test_renderer();
    assert(r);
    for (int i = 0; i < 3; i++) {
        test_renderer_paint(r, actual, w, h, plain, true);
        assert(!memcmp(expected, actual, bytes));
        test_renderer_paint(r, actual, w, h, bold, true);
    }
    test_renderer_destroy(r);
    free(expected);
    free(actual);
    wsap_vtcore_free(plain);
    wsap_vtcore_free(bold);
}

static void presentation_test(void)
{
    static const char *const text[] = {
        "\xe2\x98\xba\xef\xb8\x8f",
        "\xe2\x98\xba\xef\xb8\x8e",
    };
    struct wsap_vtcore *t = tt_new(2, 1);
    assert(t);
    wsap_vtcore_set_theme(t, &(struct wsap_vtcore_theme){ .fg = 0xFFFFFFFF, .bg = 0xFF000000 });
    int w = 2 * CELL_W, h = CELL_H;
    uint32_t *pixels = malloc((size_t)w * h * sizeof(*pixels));
    assert(pixels);
    for (int i = 0; i < 2; i++) {
        feed(t, "\033[?25l\033[2J\033[H");
        feed(t, text[i]);
        test_render_paint_full(pixels, w, h, false, t);
        bool colored = false;
        bool ink = false;
        for (int p = 0; p < w * h; p++) {
            unsigned r = (pixels[p] >> 16) & 255;
            unsigned g = (pixels[p] >> 8) & 255;
            unsigned b = pixels[p] & 255;
            colored |= r != g || g != b;
            ink |= r || g || b;
        }
        assert(ink);
        assert(colored == (i == 0));
    }
    free(pixels);
    wsap_vtcore_free(t);
}

static void suffix_ligature_test(void)
{
#ifndef __APPLE__
    struct wsap_vtcore *a = tt_new(4, 1), *b = tt_new(4, 1);
    int w = 4 * CELL_W, h = CELL_H;
    uint32_t *pa = calloc((size_t)w * h, 4), *pb = calloc((size_t)w * h, 4);
    assert(a && b && pa && pb);
    feed(a, "\033[?25l\xcd\xb8->");
    feed(b, "\033[?25l ->");
    test_render_paint_full(pa, w, h, true, a); test_render_paint_full(pb, w, h, true, b);
    for (int y = 0; y < h; y++)
        assert(!memcmp(pa + y * w + CELL_W, pb + y * w + CELL_W, 2 * CELL_W * 4));
    free(pa); free(pb); wsap_vtcore_free(a); wsap_vtcore_free(b);
#endif
}

static void run_drift_test(void)
{
    const char *s = "../Terminal-Test";
    struct wsap_vtcore *t = tt_new(32, 1);
    int w = 32 * CELL_W, h = CELL_H;
    uint32_t *px = calloc((size_t)w * h, 4);
    assert(t && px);
    feed(t, "\033[?25l");
    feed(t, s);
    test_render_paint_full(px, w, h, true, t);
    for (int c = 0; c < 16; c++) {
        int ink = 0;
        for (int y = 0; y < h; y++)
            for (int x = c * CELL_W; x < (c + 1) * CELL_W; x++)
                if (px[(size_t)y * w + x] != DEFAULT_BG) ink++;
        assert(ink > 0);
    }
    struct wsap_vtcore *t2 = tt_new(32, 1);
    uint32_t *px2 = calloc((size_t)w * h, 4);
    assert(t2 && px2);
    feed(t2, "\033[?25lt");
    test_render_paint_full(px2, w, h, true, t2);
    for (int y = 0; y < h; y++)
        assert(!memcmp(px + (size_t)y * w + 15 * CELL_W, px2 + (size_t)y * w,
                       CELL_W * sizeof(uint32_t)));
    free(px2); wsap_vtcore_free(t2);
    free(px); wsap_vtcore_free(t);
}

/* Many one-off frames through a cached renderer do not change known text. */
static void cache_churn_test(void)
{
    struct wsap_vtcore *t = tt_new(40, 2), *noise = tt_new(40, 2);
    int w = 40 * CELL_W, h = 2 * CELL_H;
    wui_tk_vec2i size = { .x = w, .y = h };
    size_t bytes = (size_t)w * h * sizeof(uint32_t);
    uint32_t *expected = malloc(bytes), *actual = malloc(bytes);
    assert(t && noise && expected && actual);
    feed(t, "\033[?25l->===!= سلام 日本語\r\n\033[3mitalic -> !=\033[0m");
    test_render_paint_full(expected, w, h, true, t);
    wui_tk_renderer *r = test_renderer();
    assert(r);
    struct terminal_frame frame;
    test_frame_init(&frame, t, true);
    (void)draw_grid(r, actual, size, NULL, false, &frame, test_font());
    (void)draw_grid(r, actual, size, NULL, false, &frame, test_font());
    tcheck_same("cache churn, warm", actual, expected, size);
    uint32_t seed = 1;
    for (int i = 0; i < 256; i++) {
        char text[40];
        for (size_t j = 0; j < sizeof(text); j++) {
            seed = seed * 1664525u + 1013904223u;
            text[j] = (char)('!' + (seed >> 16) % 94);
        }
        feed(noise, "\033[H");
        char pen[32];
        snprintf(pen, sizeof(pen), "\033[38;5;%um", (seed >> 8) % 256);
        feed(noise, pen);
        tt_write(noise, text, sizeof(text));
        test_render_paint_full(actual, w, h, true, noise);
        test_frame_init(&frame, noise, true);
        (void)draw_grid(r, actual, size, NULL, false, &frame, test_font());
    }
    test_render_paint_full(actual, w, h, true, t);
    tcheck_same("cache churn, oracle", actual, expected, size);
    test_frame_init(&frame, t, true);
    (void)draw_grid(r, actual, size, NULL, false, &frame, test_font());
    tcheck_same("cache churn, cached", actual, expected, size);
    wui_tk_glyph_cache_rebuild(test_font());
    test_render_paint_full(actual, w, h, true, t);
    tcheck_same("cache churn, rebuilt oracle", actual, expected, size);
    test_frame_init(&frame, t, true);
    (void)draw_grid(r, actual, size, NULL, false, &frame, test_font());
    tcheck_same("cache churn, rebuilt", actual, expected, size);
    wui_tk_renderer_destroy(r);
    free(expected); free(actual); wsap_vtcore_free(t); wsap_vtcore_free(noise);
}

/* ---- Blend accuracy ----------------------------------------------------- */

static double srgb_to_lin(double c)
{
    return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}
static double lin_to_srgb(double l)
{
    return l <= 0.0031308 ? l * 12.92 : 1.055 * pow(l, 1.0 / 2.4) - 0.055;
}
static double lum_lin(uint32_t rgb)
{
    return 0.2126 * srgb_to_lin(((rgb >> 16) & 255) / 255.0) +
           0.7152 * srgb_to_lin(((rgb >> 8) & 255) / 255.0) +
           0.0722 * srgb_to_lin((rgb & 255) / 255.0);
}

static double corrected_cov(uint32_t fg, uint32_t bg, double a)
{
    double fg_l = lum_lin(fg), bg_l = lum_lin(bg);
    if (fabs(fg_l - bg_l) <= 0.001) return a;
    double naive = lin_to_srgb(fg_l) * a + lin_to_srgb(bg_l) * (1 - a);
    double c = (srgb_to_lin(naive) - bg_l) / (fg_l - bg_l);
    return fmin(1.0, fmax(0.0, c));
}

static void linear_blend_test(void)
{
    struct wsap_vtcore *t = tt_new(8, 1);
    int w = 8 * CELL_W, h = CELL_H;
    uint32_t *px = calloc((size_t)w * h, 4);
    assert(t && px);
    /* A faint underline: full coverage, halved. */
    feed(t, "\033[?25l\033[2;4m \033[0m");
    test_render_paint_full(px, w, h, true, t);
    int lines = 0;
    for (int y = 0; y < h; y++) {
        uint32_t uln = px[(size_t)y * w];
        if (uln == DEFAULT_BG)
            continue;
        lines++;
        for (int x = 0; x < CELL_W; x++)
            assert(px[(size_t)y * w + x] == uln);
        double a = corrected_cov(DEFAULT_FG, DEFAULT_BG, 128 / 255.0);
        a = lround(a * 255) / 255.0;
        for (int k = 0; k < 3; k++) {
            unsigned fgc = (DEFAULT_FG >> (8 * k)) & 0xFF;
            unsigned bgc = (DEFAULT_BG >> (8 * k)) & 0xFF;
            double lin = srgb_to_lin(fgc / 255.0) * a +
                         srgb_to_lin(bgc / 255.0) * (1 - a);
            unsigned want = (unsigned)(lin_to_srgb(lin) * 255.0 + 0.5);
            unsigned got = (uln >> (8 * k)) & 0xFF;
            assert(got + 3 >= want && got <= want + 3);
        }
    }
    assert(lines > 0);
    assert(px[(size_t)7 * CELL_W] == DEFAULT_BG);
    free(px); wsap_vtcore_free(t);

    t = tt_new(8, 1);
    px = calloc((size_t)w * h, 4);
    assert(t && px);
    feed(t, "\033[?25l\033[1mMW#@");
    test_render_paint_full(px, w, h, true, t);
    bool full = false;
    for (int i = 0; i < w * h; i++)
        if (px[i] == DEFAULT_FG) full = true;
    assert(full);
    assert(px[(size_t)7 * CELL_W] == DEFAULT_BG);
    free(px); wsap_vtcore_free(t);
}

static void color_glyph_blend_test(void)
{
    struct wsap_vtcore *t = tt_new(2, 1);
    assert(t);
    wui_tk_glyph glyph = {0};
    assert(wui_tk_font_instance_render_glyph(test_font(), 0x1f600, WUI_TK_FONT_STYLE_WIDE, &glyph));
    assert(glyph.has_color);
    int w = 2 * CELL_W, h = CELL_H;
    uint32_t *pixels = malloc((size_t)w * h * sizeof(*pixels));
    assert(pixels);
    for (int faint = 0; faint < 2; faint++) {
        feed(t, faint ? "\033[H\033[2m" : "\033[?25l");
        feed(t, "\xf0\x9f\x98\x80");
        test_render_paint_full(pixels, w, h, true, t);
        bool translucent = false;
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < glyph.width; x++) {
                int dx = glyph.x_offset + x;
                if (dx < 0 || dx >= w) continue;
                uint32_t p = *wui_tk_glyph_color_at(&glyph, y, x);
                unsigned alpha = p >> 24;
                if (!alpha || alpha == 255) continue;
                translucent = true;
                double coverage = (faint ? (alpha + 1) / 2 : alpha) / 255.0;
                for (int shift = 0; shift <= 16; shift += 8) {
                    double source = fmin(1, ((p >> shift) & 255) / (double)alpha);
                    double background = ((DEFAULT_BG >> shift) & 255) / 255.0;
                    double linear = srgb_to_lin(source) * coverage +
                                    srgb_to_lin(background) * (1 - coverage);
                    int want = (int)lround(lin_to_srgb(linear) * 255);
                    int got = (pixels[(size_t)y * w + dx] >> shift) & 255;
                    assert(abs(got - want) <= 2);
                }
            }
        }
        if (!translucent) {
            unsigned clear = 0, opaque = 0;
            for (int y = 0; y < h; y++)
                for (int x = 0; x < glyph.width; x++) {
                    unsigned alpha = *wui_tk_glyph_color_at(&glyph, y, x) >> 24;
                    clear += alpha == 0;
                    opaque += alpha == 255;
                }
            fprintf(stderr, "color glyph %ux%u at x %d in a %dx%d cell: "
                    "%u clear and %u opaque pixels\n", glyph.width, glyph.height,
                    glyph.x_offset, w, h, clear, opaque);
        }
        assert(translucent);
    }
    wui_tk_glyph_release(&glyph);
    free(pixels);
    wsap_vtcore_free(t);
}

static void frame_colors_test(int rows)
{
    static const char line[] =
        "A->!= \xc3\xa9\xd0\x96\xce\xb1 \xe6\x97\xa5\xe6\x9c\xac www";
    static const char colors_a[] = "\033]10;#ffffff\007\033]11;#1e1e2e\007";
    static const char colors_b[] = "\033]10;#203040\007\033]11;#e8d8c8\007";
    int cols = 24;
    struct wsap_vtcore *t = tt_new(cols, rows);
    assert(t);
    feed(t, "\033[?25l");
    feed(t, colors_a);
    for (int row = 0; row < rows; row++) {
        feed(t, line);
        if (row + 1 < rows)
            feed(t, "\r\n");
    }
    int w = cols * CELL_W, h = rows * CELL_H;
    size_t bytes = (size_t)w * h * sizeof(uint32_t);
    uint32_t *at_a = malloc(bytes), *full = malloc(bytes), *incr = malloc(bytes);
    uint32_t *incr_b = malloc(bytes), *fresh = malloc(bytes);
    assert(at_a && full && incr && incr_b && fresh);
    wui_tk_renderer *r = test_renderer();
    assert(r);

    test_render_paint_full(at_a, w, h, true, t);
    test_renderer_paint(r, incr, w, h, t, true);
    feed(t, colors_b);
    test_renderer_paint(r, incr, w, h, t, true);
    memcpy(incr_b, incr, bytes);

    feed(t, colors_a);
    test_renderer_paint(r, incr, w, h, t, true);
    test_render_paint_full(full, w, h, true, t);
    feed(t, colors_b);
    test_render_paint_full(full, w, h, true, t);

    wui_tk_glyph_cache_rebuild(test_font());
    test_render_paint_full(fresh, w, h, true, t);
    assert(memcmp(at_a, fresh, bytes) != 0);
    assert(!memcmp(full, fresh, bytes));
    assert(!memcmp(incr_b, fresh, bytes));
    test_renderer_paint(r, incr, w, h, t, true);
    assert(!memcmp(incr, fresh, bytes));

    test_renderer_destroy(r);
    free(at_a); free(full); free(incr); free(incr_b); free(fresh);
    wsap_vtcore_free(t);
}

static void theme_recolors_existing_text_test(void)
{
    uint32_t saved_bg = DEFAULT_BG;

    struct wsap_vtcore *t = tt_new(4, 1);
    assert(t);
    feed(t, "\033[?25l \033[44m \033[0m\033[31m \033[38;2;1;2;3m\033[48;2;4;5;6m ");
    int w = 4 * CELL_W, h = CELL_H;
    size_t bytes = (size_t)w * h * sizeof(uint32_t);
    uint32_t *pixels = malloc(bytes), *expected = malloc(bytes);
    assert(pixels && expected);
    wui_tk_renderer *r = test_renderer();
    assert(r);
    test_renderer_paint(r, pixels, w, h, t, true);
    assert(pixels[0] == saved_bg);

    struct wsap_vtcore_theme light = default_theme();
    light.fg = 0xFF101010u;
    light.bg = 0xFFF0F0F0u;
    light.ansi[4] = 0xFF0000C0u;
    wsap_vtcore_set_theme(t, &light);
    test_renderer_paint(r, pixels, w, h, t, true);
    test_render_paint_full(expected, w, h, true, t);
    assert(!memcmp(pixels, expected, bytes));
    assert(pixels[0] == 0xFFF0F0F0u);
    assert(pixels[CELL_W] == 0xFF0000C0u);
    assert(pixels[3 * CELL_W] == 0xFF040506u);

    test_renderer_destroy(r);
    free(pixels);
    free(expected);
    wsap_vtcore_free(t);
}

static void draw_term(wui_tk_renderer *r, uint32_t *px, wui_tk_vec2i size,
                      struct wsap_vtcore *t, bool blink_on,
                      wui_tk_framebuffer_history *history, bool fresh)
{
    struct wsap_vtcore_snapshot *snap = test_snapshot_of(t);
    struct terminal_frame frame;
    terminal_frame_init(&frame, snap, false);
    frame.blink_on = blink_on;
    (void)draw_grid(r, px, size, history, fresh, &frame, test_font());
    wsap_vtcore_snapshot_free(snap);
}

static uint32_t term_color(struct wsap_vtcore *t, wsap_vtcore_color c)
{
    struct wsap_vtcore_snapshot *snap = test_snapshot_of(t);
    uint32_t out = wsap_vtcore_view_color(wsap_vtcore_snapshot_view(snap), c);
    wsap_vtcore_snapshot_free(snap);
    return out;
}

static long count_color(const uint32_t *px, size_t n, uint32_t c)
{
    long count = 0;
    for (size_t i = 0; i < n; i++)
        count += px[i] == c;
    return count;
}

/* Conceal and the blink off phase draw only the cell background. Blink on
 * draws the same cell as no blink. An SGR 58 color paints the underline. */
static void styled_cells_test(void)
{
    int w = 2 * CELL_W, h = CELL_H;
    wui_tk_vec2i size = { .x = w, .y = h };
    size_t n = (size_t)w * h;
    size_t bytes = n * sizeof(uint32_t);
    uint32_t *blank = malloc(bytes), *normal = malloc(bytes);
    uint32_t *conceal = malloc(bytes), *blink = malloc(bytes);
    uint32_t *underline = malloc(bytes), *underline_none = malloc(bytes);
    assert(blank && normal && conceal && blink && underline && underline_none);
    wui_tk_renderer *r = test_oracle();

    struct wsap_vtcore *t_blank = tt_new(2, 1);
    struct wsap_vtcore *t_normal = tt_new(2, 1);
    struct wsap_vtcore *t_conceal = tt_new(2, 1);
    struct wsap_vtcore *t_blink = tt_new(2, 1);
    struct wsap_vtcore *t_underline = tt_new(2, 1);
    struct wsap_vtcore *t_none = tt_new(2, 1);
    assert(t_blank && t_normal && t_conceal && t_blink && t_underline && t_none);
    feed(t_blank, "\033[?25l");
    feed(t_normal, "\033[?25lX");
    feed(t_conceal, "\033[?25l\033[8;4;58;5;2mX");
    feed(t_blink, "\033[?25l\033[5mX");
    feed(t_underline, "\033[?25l\033[4;58;5;2mX");
    feed(t_none, "\033[?25l\033[4mX");

    draw_term(r, blank, size, t_blank, true, NULL, true);
    draw_term(r, normal, size, t_normal, true, NULL, true);
    draw_term(r, conceal, size, t_conceal, true, NULL, true);
    draw_term(r, blink, size, t_blink, true, NULL, true);
    draw_term(r, underline, size, t_underline, true, NULL, true);
    draw_term(r, underline_none, size, t_none, true, NULL, true);
    assert(memcmp(blank, normal, bytes));
    tcheck_same("conceal", conceal, blank, size);
    tcheck_same("blink on", blink, normal, size);
    draw_term(r, blink, size, t_blink, false, NULL, true);
    tcheck_same("blink off", blink, blank, size);

    uint32_t green = term_color(t_underline, wsap_vtcore_color_index(2));
    assert(green != 0);
    assert(count_color(underline, n, green) > 0);
    assert(count_color(underline_none, n, green) == 0);
    assert(memcmp(underline, underline_none, bytes));

    wsap_vtcore_free(t_blank);
    wsap_vtcore_free(t_normal);
    wsap_vtcore_free(t_conceal);
    wsap_vtcore_free(t_blink);
    wsap_vtcore_free(t_underline);
    wsap_vtcore_free(t_none);
    free(blank); free(normal); free(conceal); free(blink);
    free(underline); free(underline_none);
}

/* A blink phase change repaints the text, and it does not change the
 * snapshot. The cell cache keeps the underline color cells apart. */
static void blink_repaint_test(void)
{
    struct wsap_vtcore *t = tt_new(2, 1);
    assert(t);
    feed(t, "\033[?25l\033[4;58;5;2m\033[5mX");
    int w = 2 * CELL_W, h = CELL_H;
    wui_tk_vec2i size = { .x = w, .y = h };
    size_t bytes = (size_t)w * h * sizeof(uint32_t);
    uint32_t *px = malloc(bytes), *want = malloc(bytes), *before = malloc(bytes);
    assert(px && want && before);
    struct wsap_vtcore_snapshot *snap = test_snapshot_of(t);
    struct terminal_frame frame;
    terminal_frame_init(&frame, snap, false);
    wui_tk_renderer *r = test_renderer();
    assert(r);
    wui_tk_framebuffer_history history = {0};

    frame.blink_on = true;
    (void)draw_grid(r, px, size, &history, true, &frame, test_font());
    (void)draw_grid(r, px, size, &history, false, &frame, test_font());
    draw_term(test_oracle(), want, size, t, true, NULL, true);
    tcheck_same("styled cell cache", px, want, size);

    memcpy(before, px, bytes);
    frame.blink_on = false;
    wui_tk_grid_result result =
        draw_grid(r, px, size, &history, false, &frame, test_font());
    tcheck_damage("blink off", before, px, size, &result.damage);
    draw_term(test_oracle(), want, size, t, false, NULL, true);
    tcheck_same("blink off pixels", px, want, size);

    frame.blink_on = true;
    (void)draw_grid(r, px, size, &history, false, &frame, test_font());
    draw_term(test_oracle(), want, size, t, true, NULL, true);
    tcheck_same("blink on pixels", px, want, size);

    const struct wsap_vtcore_cell *cells = wsap_vtcore_snapshot_row(snap, 0);
    assert(cells && cells[0].text == 'X');

    wui_tk_framebuffer_history_release(&history);
    test_renderer_destroy(r);
    wsap_vtcore_snapshot_free(snap);
    free(px); free(want); free(before);
    wsap_vtcore_free(t);
}

static void theme_redraw_test(void)
{
    struct wsap_vtcore *t = tt_new(2, 1);
    assert(t);
    int w = 2 * CELL_W, h = CELL_H;
    size_t bytes = (size_t)w * h * sizeof(uint32_t);
    uint32_t *pixels = malloc(bytes), *expected = malloc(bytes);
    assert(pixels && expected);
    wui_tk_renderer *r = test_renderer();
    assert(r);
    test_renderer_paint(r, pixels, w, h, t, true);
    feed(t, "\033]12;#ff0000\007");
    test_renderer_paint(r, pixels, w, h, t, true);
    test_render_paint_full(expected, w, h, true, t);
    assert(!memcmp(pixels, expected, bytes));

    feed(t, "\033[?25l\033]10;#00ff00\007\033]11;#0000ff\007\033[0m\033[2J\033[HA");
    test_renderer_paint(r, pixels, w, h, t, true);
    wui_tk_glyph glyph = {0};
    assert(wui_tk_font_instance_render_glyph(test_font(), 'A', 0, &glyph));
    assert(!glyph.has_color && glyph.x_offset == 0 && glyph.width == CELL_W);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < CELL_W; x++) {
            double a = corrected_cov(0xff00ff00, 0xff0000ff,
                                     glyph.alpha[y][x] / 255.0);
            a = lround(a * 255) / 255.0;
            int green = (int)lround(lin_to_srgb(a) * 255);
            int blue = (int)lround(lin_to_srgb(1 - a) * 255);
            uint32_t got = pixels[(size_t)y * w + x];
            assert(((got >> 16) & 255) == 0);
            assert(abs((int)((got >> 8) & 255) - green) <= 3);
            assert(abs((int)(got & 255) - blue) <= 3);
        }
    }
    wui_tk_glyph_release(&glyph);
    test_renderer_destroy(r);
    free(pixels);
    free(expected);
    wsap_vtcore_free(t);
    wui_tk_glyph_cache_rebuild(test_font());
}

/*
 * A cell with explicit colors that equal the theme colors must look like a
 * cell with the theme colors. Cells in the theme colors use the default
 * pair tiles. Cells in explicit colors go through the cell cache or the
 * direct compose. Some of these glyphs draw into the next cell: italic
 * tips, an icon, a circle, and LCD fringes.
 */
static void explicit_theme_colors_test(wui_tk_font_aa_mode aa)
{
    enum { COLS = 96, ROWS = 5 };
    char ascii[95];
    for (int i = 0; i < 94; i++)
        ascii[i] = (char)('!' + i);
    ascii[94] = 0;
    char text[1024];
    snprintf(text, sizeof(text),
             "%s\r\n\033[1m%s\033[22m\r\n\033[3m%s\r\nWAWAVATAYA7A%%A\033[23m\r\n"
             "\xef\x84\x95" "A \xef\x84\x95" " B\xe2\x97\x8f" "C\xe2\x97\x8f\xe2\x97\x8f" "D",
             ascii, ascii, ascii);

    struct wsap_vtcore_theme theme = default_theme();
    struct wsap_vtcore_theme other = theme;
    other.fg = 0xFF305070u;
    other.bg = 0xFFD0C0B0u;
    char pen[96];
    snprintf(pen, sizeof(pen), "\033[38;2;%u;%u;%um\033[48;2;%u;%u;%um\033[2J\033[H",
             (theme.fg >> 16) & 255, (theme.fg >> 8) & 255, theme.fg & 255,
             (theme.bg >> 16) & 255, (theme.bg >> 8) & 255, theme.bg & 255);

    struct wsap_vtcore *themed = tt_new(COLS, ROWS), *explicit = tt_new(COLS, ROWS);
    assert(themed && explicit);
    wsap_vtcore_set_theme(explicit, &other);
    feed(themed, "\033[?25l");
    feed(themed, text);
    feed(explicit, "\033[?25l");
    feed(explicit, pen);
    feed(explicit, text);

    wui_tk_font_global_set_aa_mode(aa);
    int w = COLS * CELL_W, h = ROWS * CELL_H;
    wui_tk_vec2i size = { .x = w, .y = h };
    size_t bytes = (size_t)w * h * sizeof(uint32_t);
    uint32_t *want = malloc(bytes), *got = malloc(bytes);
    assert(want && got);
    test_render_paint_full(want, w, h, false, explicit);
    test_render_paint_full(got, w, h, false, themed);
    for (int i = 0; i < w * h; i++) {
        if (got[i] == want[i])
            continue;
        fprintf(stderr, "AA mode %d: cell %d,%d pixel %d,%d is %08x, explicit colors give %08x\n",
                aa, i % w / CELL_W, i / w / CELL_H, i % w % CELL_W, i / w % CELL_H,
                got[i], want[i]);
        break;
    }
    assert(!memcmp(want, got, bytes));

    /* A cached renderer: a cold compose, an admission, and a cache hit. */
    wui_tk_renderer *r = test_renderer();
    assert(r);
    struct terminal_frame frame;
    for (int i = 0; i < 3; i++) {
        test_frame_init(&frame, explicit, false);
        (void)draw_grid(r, got, size, NULL, false, &frame, test_font());
        tcheck_same("explicit colors, cached", got, want, size);
        test_frame_init(&frame, themed, false);
        (void)draw_grid(r, got, size, NULL, false, &frame, test_font());
        tcheck_same("theme colors, cached", got, want, size);
    }
    wui_tk_renderer_destroy(r);
    wui_tk_font_global_set_aa_mode(WUI_TK_FONT_AA_GRAYSCALE);
    free(want);
    free(got);
    wsap_vtcore_free(themed);
    wsap_vtcore_free(explicit);
}

/* ---- Scenes ------------------------------------------------------------- */

static void image_op_paints_and_clips_test(void)
{
    uint32_t src[4 * 3];
    for (int i = 0; i < 12; i++)
        src[i] = 0xFF000000u | (uint32_t)(i + 1);
    wui_tk_image_ref img = { .pixels = src, .size = { .x = 4, .y = 3 }, .gen = 1 };

    wui_tk_scene scene = {0};
    assert(wui_tk_scene_reset(&scene, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK);
    assert(wui_tk_scene_push_clip_px(&scene, wui_tk_rect2i_make(0, 0, 5, 10)) == WUI_TK_OK);
    assert(wui_tk_scene_add_cpu_image_px(&scene, wui_tk_vec2i_make(2, 1), &img) == WUI_TK_OK);
    assert(wui_tk_scene_pop_clip_px(&scene) == WUI_TK_OK);
    assert(wui_tk_scene_is_valid(&scene));

    uint32_t px[8 * 6] = {0};
    wui_tk_vec2i size = { .x = 8, .y = 6 };
    wui_tk_framebuffer_history history = {0};
    wui_tk_damage_tracker tracker = {0};
    wui_tk_damage damage;
    wui_tk_damage_track(&tracker, &scene, &damage);
    wui_tk_renderer *r = test_renderer();
    assert(r);
    (void)draw_scene(r, px, size, &history, true, &scene, &damage, 0);
    assert(px[1 * 8 + 2] == src[0]);
    assert(px[3 * 8 + 4] == src[2 * 4 + 2]);
    assert(px[1 * 8 + 5] == 0);
    assert(px[4 * 8 + 2] == 0);

    uint32_t before = px[1 * 8 + 2];
    src[0] = 0xFFABCDEFu;
    img.gen = 2;
    assert(wui_tk_scene_reset(&scene, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK);
    assert(wui_tk_scene_push_clip_px(&scene, wui_tk_rect2i_make(0, 0, 5, 10)) == WUI_TK_OK);
    assert(wui_tk_scene_add_cpu_image_px(&scene, wui_tk_vec2i_make(2, 1), &img) == WUI_TK_OK);
    assert(wui_tk_scene_pop_clip_px(&scene) == WUI_TK_OK);
    wui_tk_damage_track(&tracker, &scene, &damage);
    wui_tk_grid_result res = draw_scene(r, px, size, &history, false, &scene, &damage, 0);
    assert(px[1 * 8 + 2] == src[0]);
    assert(px[1 * 8 + 2] != before);
    assert(tdamage_has(&res.damage, (wui_tk_vec2i){ .x = 2, .y = 1 }));
    wui_tk_damage_tracker_destroy(&tracker);
    wui_tk_framebuffer_history_release(&history);
    wui_tk_renderer_destroy(r);

    assert(wui_tk_scene_reset(&scene, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK);
    assert(wui_tk_scene_push_clip_px(&scene, wui_tk_rect2i_make(0, 0, 2, 2)) == WUI_TK_OK);
    assert(wui_tk_scene_add_cpu_image_px(&scene, wui_tk_vec2i_make(4, 4), &img) == WUI_TK_OK);
    assert(wui_tk_scene_pop_clip_px(&scene) == WUI_TK_OK);
    uint32_t clip_px[8 * 6] = {0};
    assert(wui_tk_scene_is_valid(&scene));
    wui_tk_render_scene_cpu_clipped(&scene, test_font(), NULL, clip_px, 8, 6, 8,
                                    wui_tk_rect2i_make(0, 0, 8, 6));
    for (int i = 0; i < 48; i++)
        assert(clip_px[i] == 0);

    assert(wui_tk_scene_reset(&scene, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK);
    assert(wui_tk_scene_add_cpu_image_px(&scene, wui_tk_vec2i_make(6, 4), &img) == WUI_TK_OK);
    assert(wui_tk_scene_is_valid(&scene));
    wui_tk_render_scene_cpu_clipped(&scene, test_font(), NULL, clip_px, 8, 6, 8,
                                    wui_tk_rect2i_make(0, 0, 10, 10));
    assert(clip_px[4 * 8 + 6] == src[0]);
    assert(clip_px[4 * 8 + 7] == src[1]);
    assert(clip_px[5 * 8 + 6] == src[4]);
    assert(clip_px[5 * 8 + 7] == src[5]);
    wui_tk_scene_destroy(&scene);
}

static void blend_rect_alpha_test(void)
{
    wui_tk_scene scene = {0};
    assert(wui_tk_scene_reset(&scene, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK);
    assert(wui_tk_scene_add_blend_rect_px(&scene, wui_tk_rect2i_make(0, 0, 2, 2),
                                          wui_tk_color_from_argb32(0x112233), 255) == WUI_TK_OK);
    uint32_t px[4 * 4];
    for (int i = 0; i < 16; i++)
        px[i] = 0xFF000000u;
    assert(wui_tk_scene_is_valid(&scene));
    wui_tk_render_scene_cpu_clipped(&scene, test_font(), NULL, px, 4, 4, 4,
                                    wui_tk_rect2i_make(0, 0, 4, 4));
    assert(px[0] == 0xFF112233u && px[1 * 4 + 1] == 0xFF112233u);
    assert(px[2 * 4 + 2] == 0xFF000000u);

    assert(wui_tk_scene_reset(&scene, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK);
    assert(wui_tk_scene_add_blend_rect_px(&scene, wui_tk_rect2i_make(0, 0, 2, 2),
                                          wui_tk_color_from_argb32(0x000000), 254) == WUI_TK_OK);
    for (int i = 0; i < 16; i++)
        px[i] = 0xFFFFFFFFu;
    assert(wui_tk_scene_is_valid(&scene));
    wui_tk_render_scene_cpu_clipped(&scene, test_font(), NULL, px, 4, 4, 4,
                                    wui_tk_rect2i_make(0, 0, 4, 4));
    assert(px[0] == 0xFF000000u);
    assert(px[1 * 4 + 1] == 0xFF000000u);
    wui_tk_scene_destroy(&scene);
}

/*
 * The ink of a UI text op starts where the glyph raster puts it. Row 0 of a
 * cell raster is the top of the cell, so the painter adds no row offset to
 * the op top. A painter that adds `y_offset` draws the ink lower only when
 * the glyph has a nonzero row offset, so this test uses the real font: the
 * FreeType backend writes the row of the ink to `y_offset`, and font-test
 * checks that it does. The CoreText backend leaves `y_offset` at 0. Both
 * rules then draw the same pixels, and the test checks only where the ink
 * starts and ends.
 */
static void scene_text_row_test(void)
{
    wui_tk_font_instance *fi = test_font();
    const wui_tk_cell_metrics *m = wui_tk_font_instance_metrics(fi);
    const wui_tk_rect2i box = { .x = 16, .y = 9,
                                .width = 4 * m->cell_w, .height = m->cell_h };
    const wui_tk_glyph *g = wui_tk_glyph_cache_fetch(fi, 'H', 0);
    assert(g && g->alpha && g->width);
    /* The first row of the raster that holds ink. */
    int ink_row = -1;
    for (int y = 0; y < g->height && ink_row < 0; y++)
        for (int x = 0; x < g->width; x++)
            if (g->alpha[y][x]) {
                ink_row = y;
                break;
            }
    assert(ink_row >= 0);

    wui_tk_scene scene = {0};
    assert(wui_tk_scene_reset(&scene, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK);
    assert(wui_tk_scene_add_grid_text_px(&scene, box,
                                         (wui_tk_grid_text_style){ .advance = m->cell_w,
                                                                   .cell_h = m->cell_h },
                                         wui_tk_color_from_argb32(0xFFFFFFFFu),
                                         wui_tk_str_from("H", 1)) == WUI_TK_OK);
    enum { W = 64, H = 48 };
    uint32_t px[W * H];
    for (int i = 0; i < W * H; i++)
        px[i] = 0xFF000000u;
    assert(wui_tk_scene_is_valid(&scene));
    wui_tk_render_scene_cpu_clipped(&scene, fi, NULL, px, W, H, W,
                                    wui_tk_rect2i_make(0, 0, W, H));
    wui_tk_scene_destroy(&scene);

    int first = -1;
    for (int y = 0; y < H && first < 0; y++)
        for (int x = 0; x < W; x++)
            if (px[y * W + x] != 0xFF000000u) {
                first = y;
                break;
            }
    TCHECK(first >= 0, "the text draws no ink");
    TCHECK(first == box.y + ink_row,
           "the ink starts at row %d, the raster puts it at row %d", first,
           box.y + ink_row);

    /* The last row shows ink too: the painter clips no bottom row. */
    int last = -1;
    for (int y = H - 1; y >= 0 && last < 0; y--)
        for (int x = 0; x < W; x++)
            if (px[y * W + x] != 0xFF000000u) {
                last = y;
                break;
            }
    TCHECK(last >= 0 && last < box.y + m->cell_h,
           "the ink ends at row %d, the cell ends at row %d", last,
           box.y + m->cell_h);
}

static void uninitialized_srgb_luts_test(void)
{
    unsigned blended = wui_tk_blend_channel_u8(255, 0, 128);
    assert(blended > 180 && blended < 195);
    uint32_t px = wui_tk_blend_px_u32(0xFFFFFFFFu, 0xFF000000u, 128);
    assert((px & 0xFF) == 128);
}

static void pill_rounded_rect_symmetry_test(void)
{
    wui_tk_scene scene = {0};
    assert(wui_tk_scene_reset(&scene, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK);
    assert(wui_tk_scene_add_rounded_rect_px(&scene, wui_tk_rect2i_make(0, 0, 10, 20),
                                            5, wui_tk_color_from_argb32(0xFFFFFFFFu)) == WUI_TK_OK);
    uint32_t px[10 * 20] = {0};
    assert(wui_tk_scene_is_valid(&scene));
    wui_tk_render_scene_cpu_clipped(&scene, test_font(), NULL, px, 10, 20, 10,
                                    wui_tk_rect2i_make(0, 0, 10, 20));
    for (int y = 0; y < 20; y++) {
        for (int x = 0; x < 5; x++) {
            assert(px[y * 10 + x] == px[y * 10 + (9 - x)]);
        }
    }
    for (int y = 0; y < 10; y++) {
        for (int x = 0; x < 10; x++) {
            assert(px[y * 10 + x] == px[(19 - y) * 10 + x]);
        }
    }
    assert(px[4] != 0 && px[5] != 0);
    wui_tk_scene_destroy(&scene);
}

/* ---- render-bench ------------------------------------------------------- */

/* The renderer of the full-paint cases: the defaults, and no history. */
static wui_tk_renderer *bench_full_renderer;

static void bench_paint_full(uint32_t *px, int w, int h, bool cursor, struct wsap_vtcore *t)
{
    struct terminal_frame frame;
    test_frame_init(&frame, t, cursor);
    (void)test_draw_once(bench_full_renderer, px, w, h, &frame);
}

/* One frame on a persistent canvas, with no UI. */
static void bench_draw(wui_tk_renderer *r, wui_tk_framebuffer_history *history, uint32_t *px,
                       int w, int h, const struct terminal_frame *grid, bool fresh)
{
    wui_tk_framebuffer target = {
        .pixels = px, .size = { .x = w, .y = h }, .fresh = fresh, .history = history,
    };
    struct render_frame frame = test_grid_frame(grid, w, h);
    frame.ui_damage = &no_ui_damage;
    (void)render_draw(r, &target, &frame);
}

static void flood_benchmark(enum flood_kind kind, const char *name)
{
    int cols = 160, rows = 50, frames = getenv("FLOOD_FRAMES") ? atoi(getenv("FLOOD_FRAMES")) : 200;
    struct wsap_vtcore *t = tt_new(cols, rows);
    wui_tk_renderer *r = test_renderer();
    struct wsap_vtcore_snapshot *snap = wsap_vtcore_snapshot_new();
    int w = cols * CELL_W, h = rows * CELL_H;
    uint32_t *px = malloc((size_t)w * h * sizeof(*px));
    assert(t && r && snap && px);
    feed(t, "\033[?25l");
    uint32_t seed = 0x9e3779b9u;
    static char chunk[8192];
    wui_tk_framebuffer_history history = {0};
    double total = 0, worst = 0;
    for (int f = 0; f < frames + 10; f++) {
        tt_write(t, chunk, flood_chunk(kind, &seed, chunk, sizeof(chunk)));
        assert(wsap_vtcore_snapshot_update(snap, t));
        struct terminal_frame frame;
        terminal_frame_init(&frame, snap, false);
        double begin = now();
        bench_draw(r, &history, px, w, h, &frame, f == 0);
        double dt = now() - begin;
        if (f >= 10) {
            total += dt;
            if (dt > worst) worst = dt;
        }
    }
    printf("flood-%-10s %.3f ms/frame worst=%.3f ms\n", name, total * 1000 / frames,
           worst * 1000);
    wui_tk_framebuffer_history_release(&history);
    wsap_vtcore_snapshot_free(snap);
    wui_tk_renderer_destroy(r);
    free(px);
    wsap_vtcore_free(t);
}

static bool bench_want(const char *only, const char *name)
{
    return !only || !strcmp(only, name);
}

enum bench_kind { BENCH_PLAIN, BENCH_OVERLAY, BENCH_IMAGES, BENCH_STALE };

/* One bench case. The step function changes the terminal before each frame. */
struct bench_case {
    const char *name;
    const char *setup;
    bool code_screen;
    enum bench_kind kind;
    void (*step)(struct wsap_vtcore *t, int frame, uint32_t *seed);
};

static void bench_step_typing(struct wsap_vtcore *t, int f, uint32_t *seed)
{
    (void)seed;
    char c = (char)('a' + f % 26);
    tt_write(t, &c, 1);
}

static void bench_step_idle(struct wsap_vtcore *t, int f, uint32_t *seed)
{
    (void)t; (void)f; (void)seed;
}

static void bench_step_region(struct wsap_vtcore *t, int f, uint32_t *seed)
{
    (void)seed;
    char line[128];
    int n = snprintf(line, sizeof(line),
                     "    region line %06d: if (x != y && a <= b) return f(x);\r\n", f);
    tt_write(t, line, (size_t)n);
}

static void bench_step_scroll(struct wsap_vtcore *t, int f, uint32_t *seed)
{
    (void)seed;
    char line[128];
    int n = snprintf(line, sizeof(line),
                     "A new scrolled line in the terminal grid %06d abcdefghijklmnopqrstuvwxyz\r\n", f);
    tt_write(t, line, (size_t)n);
}

static void bench_step_italic(struct wsap_vtcore *t, int f, uint32_t *seed)
{
    (void)f;
    static char chunk[4096];
    tt_write(t, chunk, flood_chunk(FLOOD_CODE, seed, chunk, sizeof(chunk)));
}

static void bench_step_cjk(struct wsap_vtcore *t, int f, uint32_t *seed)
{
    (void)f;
    static const char *const tokens[] = {
        "日本語のテキスト", "漢字", "한국어", "🙂", "🚀", "👍", "🎉🎉", "fn main() ", "x = y + 1; ",
        "ascii text ", "中文字符", "🦀 rust ",
    };
    static char chunk[4096];
    size_t n = 0;
    while (n + 64 < sizeof(chunk)) {
        *seed ^= *seed << 13;
        *seed ^= *seed >> 17;
        *seed ^= *seed << 5;
        const char *tok = tokens[*seed % (sizeof(tokens) / sizeof(tokens[0]))];
        size_t len = strlen(tok);
        memcpy(chunk + n, tok, len);
        n += len;
        if (*seed % 9 == 0) {
            memcpy(chunk + n, "\r\n", 2);
            n += 2;
        }
    }
    tt_write(t, chunk, n);
}

static void bench_run(const struct bench_case *c)
{
    int cols = 160, rows = 50;
    int frames = getenv("BENCH_FRAMES") ? atoi(getenv("BENCH_FRAMES")) : 2000;
    int warmup = 20;
    struct wsap_vtcore *t = tt_new(cols, rows);
    wui_tk_renderer *r = test_renderer();
    struct wsap_vtcore_snapshot *snap = wsap_vtcore_snapshot_new();
    int w = cols * CELL_W, h = rows * CELL_H;
    uint32_t *px = malloc((size_t)w * h * sizeof(*px));
    assert(t && r && snap && px);
    feed(t, "\033[?25l");
    uint32_t seed = 0x9e3779b9u;
    if (c->code_screen) {
        static char chunk[8192];
        tt_write(t, chunk, flood_chunk(FLOOD_CODE, &seed, chunk, sizeof(chunk)));
        feed(t, "\033[H");
    }
    if (c->setup)
        feed(t, c->setup);

    wui_tk_scene scene = {0};
    assert(wui_tk_scene_reset(&scene, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK);
    if (c->kind == BENCH_OVERLAY) {
        /* A thin translucent rounded bar at the right edge, like the scrollbar thumb. */
        bool ok = wui_tk_scene_add_rounded_rect_px(&scene,
            wui_tk_rect2i_make(w - 6, h / 4, 4, h / 3), 2,
            wui_tk_color_from_argb32(0x80A6ADC8u)) == WUI_TK_OK;
        assert(ok);
        (void)ok;
    }
    /* The image case: one preview picture and a row of icons, as a tab
     * preview draws them. The op paints them in every frame. The scene
     * borrows the images, so they live in `bench_images` for the run. */
    enum { ICONS = 8, ICON = 24, PIC_W = 240, PIC_H = 160 };
    static uint32_t pic_px[PIC_W * PIC_H], icon_px[ICONS][ICON * ICON];
    static wui_tk_image_ref pic, icons[ICONS];
    if (c->kind == BENCH_IMAGES) {
        for (int i = 0; i < PIC_W * PIC_H; i++)
            pic_px[i] = 0xFF000000u | ((uint32_t)i * 2654435761u >> 8);
        for (int n = 0; n < ICONS; n++)
            for (int i = 0; i < ICON * ICON; i++)
                icon_px[n][i] = 0xFF000000u | ((uint32_t)(i * 40503u + (unsigned)n) >> 8);
        pic = (wui_tk_image_ref){ .pixels = pic_px, .size = { .x = PIC_W, .y = PIC_H }, .gen = 1 };
        assert(wui_tk_scene_add_cpu_image_px(&scene, wui_tk_vec2i_make(40, 40), &pic) == WUI_TK_OK);
        for (int n = 0; n < ICONS; n++) {
            icons[n] = (wui_tk_image_ref){
                .pixels = icon_px[n], .size = { .x = ICON, .y = ICON }, .gen = 1,
            };
            assert(wui_tk_scene_add_cpu_image_px(&scene,
                                                 wui_tk_vec2i_make(40 + n * (ICON + 8), 220),
                                                 &icons[n]) == WUI_TK_OK);
        }
    }

    wui_tk_framebuffer_history history = {0};
    double total = 0, worst = 0;
    for (int f = 0; f < frames + warmup; f++) {
        c->step(t, f, &seed);
        assert(wsap_vtcore_snapshot_update(snap, t));
        struct terminal_frame grid;
        terminal_frame_init(&grid, snap, false);
        /* fresh-every-frame is what the window does in this milestone. */
        wui_tk_framebuffer target = {
            .pixels = px,
            .size = { .x = w, .y = h },
            .fresh = c->kind == BENCH_STALE || f == 0,
            .history = &history,
        };
        struct render_frame frame = test_grid_frame(&grid, w, h);
        frame.ui_damage = &no_ui_damage;
        if (c->kind == BENCH_OVERLAY || c->kind == BENCH_IMAGES) {
            frame.ui = &scene;
            /* The overlay changes only in the first frame. NULL means every UI pixel changed. */
            frame.ui_damage = f && c->kind == BENCH_OVERLAY ? &no_ui_damage : NULL;
        }
        double begin = now();
        (void)render_draw(r, &target, &frame);
        double dt = now() - begin;
        if (f >= warmup) {
            total += dt;
            if (dt > worst) worst = dt;
        }
    }
    printf("%-18s %.4f ms/frame worst=%.3f ms\n", c->name, total * 1000 / frames,
           worst * 1000);
    wui_tk_scene_destroy(&scene);
    wui_tk_framebuffer_history_release(&history);
    wsap_vtcore_snapshot_free(snap);
    wui_tk_renderer_destroy(r);
    free(px);
    wsap_vtcore_free(t);
}

static void benchmark(void)
{
    bench_full_renderer = test_renderer();
    assert(bench_full_renderer);
    const char *flood = getenv("FLOOD");
    const char *only = getenv("BENCH_CASE");
    for (unsigned i = 0; i < sizeof(flood_kinds) / sizeof(flood_kinds[0]); i++) {
        char full[32];
        snprintf(full, sizeof(full), "flood-%s", flood_kinds[i].name);
        if (flood ? !strcmp(flood, flood_kinds[i].name) : bench_want(only, full))
            flood_benchmark(flood_kinds[i].kind, flood_kinds[i].name);
    }
    if (flood) {
        wui_tk_renderer_destroy(bench_full_renderer);
        return;
    }

    static const struct bench_case bench_cases[] = {
        { "typing", NULL, true, BENCH_PLAIN, bench_step_typing },
        { "idle", NULL, true, BENCH_PLAIN, bench_step_idle },
        { "scroll-region", "\033[5;45r\033[45;1H", true, BENCH_PLAIN, bench_step_region },
        { "overlay-scroll", "\033[50;1H", true, BENCH_OVERLAY, bench_step_scroll },
        { "image", NULL, true, BENCH_IMAGES, bench_step_idle },
        { "italic", "\033[3m", false, BENCH_PLAIN, bench_step_italic },
        { "cjk-emoji", NULL, false, BENCH_PLAIN, bench_step_cjk },
        { "fresh-every-frame", NULL, true, BENCH_STALE, bench_step_typing },
    };
    for (unsigned i = 0; i < sizeof(bench_cases) / sizeof(bench_cases[0]); i++)
        if (bench_want(only, bench_cases[i].name))
            bench_run(&bench_cases[i]);

    const char *cases[] = {"aaaaaaaaaaaaaaaaaaaaaaaa", "->===!=<=->===!=<=", "abc日本語->سلام🙂xyz"};
    const char *names[] = {"plain", "ligatures", "mixed"};
    for (unsigned c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
        if (!bench_want(only, names[c]))
            continue;
        struct wsap_vtcore *t = tt_new(120, 20);
        feed(t, "\033[?25l");
        for (int i = 0; i < 150; i++) feed(t, cases[c]);
        int w = 120 * CELL_W, h = 20 * CELL_H;
        uint32_t *pixels = malloc((size_t)w * h * 4);
        assert(t && pixels);
        bench_paint_full(pixels, w, h, true, t);
        double start = now();
        for (int i = 0; i < 10; i++) bench_paint_full(pixels, w, h, true, t);
        printf("%-10s %.3f ms/frame pixels=%016llx\n", names[c],
               (now() - start) * 100, (unsigned long long)hash(pixels, (size_t)w * h));
        free(pixels); wsap_vtcore_free(t);
    }
    if (bench_want(only, "random")) {
        struct wsap_vtcore *t = tt_new(120, 40);
        int w = 120 * CELL_W, h = 40 * CELL_H;
        uint32_t *pixels = malloc((size_t)w * h * sizeof(*pixels));
        assert(t && pixels);
        uint32_t seed = 1;
        uint64_t checksum = 0;
        double start = now();
        for (int frame = 0; frame < 100; frame++) {
            char bytes[8192];
            for (size_t i = 0; i < sizeof(bytes); i++) {
                seed ^= seed << 13;
                seed ^= seed >> 17;
                seed ^= seed << 5;
                bytes[i] = (char)seed;
            }
            tt_write(t, bytes, sizeof(bytes));
            bench_paint_full(pixels, w, h, true, t);
            checksum ^= hash(pixels, (size_t)w * h);
        }
        printf("random     %.3f ms/frame pixels=%016llx\n",
               (now() - start) * 10, (unsigned long long)checksum);
        free(pixels); wsap_vtcore_free(t);

    }

    if (bench_want(only, "scroll")) {
        struct wsap_vtcore *st = tt_new(120, 40);
        int sw = 120 * CELL_W, sh = 40 * CELL_H;
        uint32_t *spx = malloc((size_t)sw * sh * sizeof(*spx));
        wui_tk_renderer *sr = test_renderer();
        struct wsap_vtcore_snapshot *snap = wsap_vtcore_snapshot_new();
        uint32_t *full = malloc((size_t)sw * sh * sizeof(*full));
        assert(st && spx && sr && snap && full);
        feed(st, "\033[?25l");
        for (int i = 0; i < 40; i++)
            feed(st, "The quick brown fox jumps over the lazy dog 0123456789 ABCDEFGHIJKLMNOPQRSTUVWXYZ\r\n");
        assert(wsap_vtcore_snapshot_update(snap, st));
        struct terminal_frame frame;
        terminal_frame_init(&frame, snap, false);
        wui_tk_framebuffer_history history = {0};
        bench_draw(sr, &history, spx, sw, sh, &frame, true);
        double shift_time = 0, full_time = 0;
        for (int n = 0; n < 100; n++) {
            feed(st, "A new scrolled line in the terminal grid 0123456789 abcdefghijklmnopqrstuvwxyz\r\n");
            assert(wsap_vtcore_snapshot_update(snap, st));
            terminal_frame_init(&frame, snap, false);
            double begin = now();
            bench_draw(sr, &history, spx, sw, sh, &frame, false);
            shift_time += now() - begin;
            begin = now();
            (void)test_draw_once(bench_full_renderer, full, sw, sh, &frame);
            full_time += now() - begin;
            assert(!memcmp(spx, full, (size_t)sw * sh * sizeof(*spx)));
        }
        printf("scroll     %.3f ms/frame full=%.3f ms/frame gain=%.2fx pixels=%016llx\n",
               shift_time * 10, full_time * 10, full_time / shift_time,
               (unsigned long long)hash(spx, (size_t)sw * sh));
        wsap_vtcore_snapshot_free(snap);
        wui_tk_framebuffer_history_release(&history);
        free(full);
        wui_tk_renderer_destroy(sr);
        free(spx);
        wsap_vtcore_free(st);
    }
    wui_tk_renderer_destroy(bench_full_renderer);
    bench_full_renderer = NULL;
}

static void double_size_rows_test(void)
{
    struct wsap_vtcore *t = tt_new(20, 6);
    assert(t);
    /* Row 0: single-width 'A'. */
    feed(t, "\033[1;1HA\r\n");
    /* Row 1: double-width 'A'. */
    feed(t, "\033#6A\r\n");
    /* Row 2: double-height top half 'A'. */
    feed(t, "\033#3A\r\n");
    /* Row 3: double-height bottom half 'A'. */
    feed(t, "\033#4A");

    int w = 20 * CELL_W, h = 6 * CELL_H;
    size_t n = (size_t)w * (size_t)h;
    uint32_t *full = malloc(n * sizeof(uint32_t));
    uint32_t *inc = malloc(n * sizeof(uint32_t));
    assert(full && inc);

    test_render_paint_full(full, w, h, false, t);

    wui_tk_renderer *r = test_renderer();
    assert(r);
    test_renderer_paint(r, inc, w, h, t, false);
    tcheck_same("double size rows initial", inc, full, (wui_tk_vec2i){ .x = w, .y = h });

    /* Check ink bounds of 'A' on row 0 and row 1. */
    int min_x0 = w, max_x0 = -1;
    for (int y = 0; y < CELL_H; y++) {
        for (int x = 0; x < CELL_W; x++) {
            if (full[(size_t)y * w + x] != DEFAULT_BG) {
                if (x < min_x0) min_x0 = x;
                if (x > max_x0) max_x0 = x;
            }
        }
    }
    assert(min_x0 <= max_x0);
    int w0 = max_x0 - min_x0 + 1;

    int min_x1 = w, max_x1 = -1;
    for (int y = CELL_H; y < 2 * CELL_H; y++) {
        for (int x = 0; x < 2 * CELL_W; x++) {
            if (full[(size_t)y * w + x] != DEFAULT_BG) {
                if (x < min_x1) min_x1 = x;
                if (x > max_x1) max_x1 = x;
            }
        }
    }
    assert(min_x1 <= max_x1);
    int w1 = max_x1 - min_x1 + 1;
    /* Double-width glyph width must be 2 * w0. */
    assert(w1 == 2 * w0);

    /* Cells beyond cols / 2 (columns 2 * CELL_W to w) on row 1 must be blank. */
    for (int y = CELL_H; y < 2 * CELL_H; y++)
        for (int x = 2 * CELL_W; x < w; x++)
            assert(full[(size_t)y * w + x] == DEFAULT_BG);

    /* Verify horizontal scaling across row 2 (top) and row 3 (bottom). */
    int min_x23 = w, max_x23 = -1;
    for (int y = 2 * CELL_H; y < 4 * CELL_H; y++) {
        for (int x = 0; x < 2 * CELL_W; x++) {
            if (full[(size_t)y * w + x] != DEFAULT_BG) {
                if (x < min_x23) min_x23 = x;
                if (x > max_x23) max_x23 = x;
            }
        }
    }
    assert(min_x23 <= max_x23);
    assert(max_x23 - min_x23 + 1 == 2 * w0);

    /* Vertical 2x duplication: pairs of adjacent scanlines must be identical. */
    for (int y = 0; y < CELL_H - 1; y += 2) {
        size_t off0 = (size_t)(2 * CELL_H + y) * w;
        size_t off1 = (size_t)(2 * CELL_H + y + 1) * w;
        assert(!memcmp(&full[off0], &full[off1], 2 * CELL_W * sizeof(uint32_t)));
    }

    /* Cursor on double-width row at cell 1 (screen x: 2 * CELL_W .. 4 * CELL_W). */
    feed(t, "\033[2;2H");
    test_render_paint_full(full, w, h, true, t);
    test_renderer_paint(r, inc, w, h, t, true);
    tcheck_same("double width cursor", inc, full, (wui_tk_vec2i){ .x = w, .y = h });
    int cur_x0 = 2 * CELL_W, cur_x1 = 4 * CELL_W;
    for (int y = CELL_H; y < 2 * CELL_H; y++) {
        for (int x = cur_x0; x < cur_x1; x++) {
            assert(full[(size_t)y * w + x] != DEFAULT_BG);
        }
    }

    /* Selection on double-width row: select cell 0 (columns [0, 2 * CELL_W)). */
    tt_select(t, 0, 1, 1, 1);
    test_render_paint_full(full, w, h, false, t);
    test_renderer_paint(r, inc, w, h, t, false);
    tcheck_same("double width selection", inc, full, (wui_tk_vec2i){ .x = w, .y = h });
    for (int y = CELL_H; y < 2 * CELL_H; y++) {
        for (int x = 0; x < 2 * CELL_W; x++) {
            if (full[(size_t)y * w + x] != 0xFFFFFFFFu)
                assert(full[(size_t)y * w + x] != DEFAULT_BG);
        }
    }

    test_renderer_destroy(r);
    free(full);
    free(inc);
    wsap_vtcore_free(t);
}

/* The tests that run again with a font at 1.5 times the scale. */
static void scaled_font_pass(void)
{
    const wui_tk_font_instance_desc override_desc = {
        .size = { .pt = wui_tk_font_instance_size_pt(wui_tk_font_instance_default()), .scale_120 = 180 },
    };
    test_font_override = wui_tk_font_instance_acquire(&override_desc);
    assert(test_font_override);
    explicit_theme_colors_test(WUI_TK_FONT_AA_GRAYSCALE);
    explicit_theme_colors_test(WUI_TK_FONT_AA_RGB);
    clipped_target_test(); style_cache_test();
    scroll_pixels_test();
    suffix_ligature_test(); run_drift_test(); cache_churn_test();
    linear_blend_test();
    wui_tk_font_instance_unref(test_font_override);
    test_font_override = NULL;
}

/* ---- The cursor cells --------------------------------------------------- */

struct cursor_case {
    const char *name;
    /* Fed to a 12 x 3 terminal. It leaves the cursor on the cell to check. */
    const char *text;
    /* The cells that the cursor covers. */
    int begin, cols;
};

/*
 * render_cursor_cell() gives the pixels that a frame has at the cursor
 * cells. The frame comes from the oracle renderer. The cases cover the
 * things that change those pixels: the glyph, its style, the decorations,
 * both halves of a wide glyph, a neighbor that shapes or spills into the
 * cell, the cursor style, and the row.
 */
static void cursor_cell_matches_frame_test(wui_tk_font_aa_mode aa)
{
    static const struct cursor_case cases[] = {
        { "plain glyph", "abc\033[1;2H", 1, 1 },
        { "blank cell", "abc", 3, 1 },
        { "bold italic underline", "\033[1;3;4mxyz\033[0m\033[1;2H", 1, 1 },
        { "curly underline with a color", "\033[4:3m\033[58:2::255:0:0mqq\033[0m\033[1;1H", 0, 1 },
        { "strike and overline", "\033[9;53mmmm\033[0m\033[1;2H", 1, 1 },
        { "faint", "\033[2mdim\033[0m\033[1;2H", 1, 1 },
        { "wide glyph, left half", "a\xe6\xbc\xa2" "b\033[1;2H", 1, 2 },
        { "wide glyph, right half", "a\xe6\xbc\xa2" "b\033[1;3H", 1, 2 },
        { "color glyph", "\xf0\x9f\x98\x80\033[1;1H", 0, 2 },
        { "ligature, first cell", "a => b\033[1;3H", 2, 1 },
        { "ligature, second cell", "a => b\033[1;4H", 3, 1 },
        { "italic neighbors", "\033[3mfjf\033[0m\033[1;2H", 1, 1 },
        { "reverse video", "\033[?5hrev\033[1;2H", 1, 1 },
        { "bar cursor", "\033[6 qbar\033[1;2H", 1, 1 },
        { "underline cursor", "\033[4 qund\033[1;2H", 1, 1 },
        { "last column", "\033[1;12HZ\033[1;12H", 11, 1 },
        { "third row", "top\033[3;1Hrow\033[3;2H", 1, 1 },
    };
    wui_tk_font_global_set_aa_mode(aa);
    const int cw = CELL_W, ch = CELL_H;
    const int w = 12 * cw, h = 3 * ch;
    const size_t cell_px = (size_t)2 * (size_t)cw * (size_t)ch;
    uint32_t *full = malloc((size_t)w * (size_t)h * sizeof(*full));
    uint32_t *cell = malloc(cell_px * sizeof(*cell));
    wui_tk_renderer *r = test_renderer();
    assert(full && cell && r);

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const struct cursor_case *c = &cases[i];
        struct wsap_vtcore *t = tt_new(12, 3);
        assert(t);
        feed(t, c->text);
        struct terminal_frame f;
        test_frame_init(&f, t, true);
        TCHECK(f.cursor_y >= 0 && f.cursor_x >= c->begin && f.cursor_x < c->begin + c->cols,
               "%s: the cursor is at (%d, %d)", c->name, f.cursor_x, f.cursor_y);
        (void)test_draw_once(test_oracle(), full, w, h, &f);

        int bw = 0, bh = 0;
        TCHECK(!render_cursor_cell(r, test_font(), &f, c->begin, c->cols, cell,
                                   (size_t)c->cols * (size_t)cw * (size_t)ch - 1, &bw, &bh),
               "%s: a buffer that is too small", c->name);
        TCHECK(render_cursor_cell(r, test_font(), &f, c->begin, c->cols, cell, cell_px,
                                  &bw, &bh), "%s", c->name);
        TCHECK(bw == c->cols * cw && bh == ch, "%s: size %dx%d", c->name, bw, bh);
        for (int y = 0; y < bh; y++) {
            const uint32_t *want = full + (size_t)(f.cursor_y * ch + y) * (size_t)w + c->begin * cw;
            for (int x = 0; x < bw; x++)
                TCHECK(cell[(size_t)y * (size_t)bw + x] == want[x],
                       "%s: pixel (%d, %d) is %08x, the frame has %08x", c->name, x, y,
                       cell[(size_t)y * (size_t)bw + x], want[x]);
        }

        /* A frame with no cursor has no cursor cells. */
        test_frame_init(&f, t, false);
        TCHECK(!render_cursor_cell(r, test_font(), &f, c->begin, c->cols, cell, cell_px,
                                   &bw, &bh), "%s: no cursor", c->name);
        wsap_vtcore_free(t);
    }
    wui_tk_renderer_destroy(r);
    free(cell);
    free(full);
    wui_tk_font_global_set_aa_mode(WUI_TK_FONT_AA_GRAYSCALE);
}

int main(int argc, char **argv)
{
    uninitialized_srgb_luts_test();
#ifdef WSAP_DEV_FONTS_DIR
    wui_tk_font_set_dev_fonts_dir(WSAP_DEV_FONTS_DIR);
#endif
    wui_tk_srgb_build_luts();
    assert(wui_tk_cell_font_init());
    if (argc > 1 && !strcmp(argv[1], "--bench")) benchmark();
    else {
        /* The pixel checks expect grayscale glyphs. Set them here, so the
         * host fontconfig settings do not change the results. */
        wui_tk_font_global_set_aa_mode(WUI_TK_FONT_AA_GRAYSCALE);
        image_op_paints_and_clips_test();
        blend_rect_alpha_test();
        scene_text_row_test();
        repaint_emits_damage_test();
        null_history_draw_test();
        pill_rounded_rect_symmetry_test();
        renderer_lifecycle_test(); worker_pool_lifecycle_test();
#ifdef __linux__
        scale_respawn_test();
#endif
        clipped_target_test(); style_cache_test();
        presentation_test();
        theme_redraw_test();
        theme_recolors_existing_text_test();
        styled_cells_test();
        blink_repaint_test();
        explicit_theme_colors_test(WUI_TK_FONT_AA_GRAYSCALE);
        explicit_theme_colors_test(WUI_TK_FONT_AA_RGB);
        frame_colors_test(2);
        frame_colors_test(6);
        scroll_pixels_test();
        surface_histories_are_independent_test();
        empty_frame_clears_and_invalidates_grid_test();
        suffix_ligature_test(); run_drift_test(); cache_churn_test();
        linear_blend_test();
        color_glyph_blend_test();
        oversized_frame_test();
        popup_cleared_target_test();
        overlay_grid_repaint_test();
        double_size_rows_test();
        cursor_cell_matches_frame_test(WUI_TK_FONT_AA_GRAYSCALE);
        cursor_cell_matches_frame_test(WUI_TK_FONT_AA_RGB);
        scaled_font_pass();
        puts("PASS: renderer pixel regressions");
    }
    test_frame_helpers_fini();
    wui_tk_shadow_release_thread_cache();
    wui_tk_grid_thread_scratch_release();
    wui_tk_cell_font_shutdown();
}
