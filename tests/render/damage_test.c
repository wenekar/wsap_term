#define _POSIX_C_SOURCE 200809L
/*
 * Tests of the damage that render_draw() returns.
 *
 * Each case draws real terminal frames into a persistent canvas and
 * checks the exact damage rects. Every case also checks that the damage
 * covers every pixel that changed, and that the canvas equals a fresh
 * paint of the frame.
 */
#include "helpers/render_draw.h"

static wui_tk_font_instance *font;
static wui_tk_renderer *rend, *oracle;
static int cw, ch;

/* The grid sits inside the canvas, so that a band and the canvas differ. */
#define GRID_X 6
#define GRID_Y 4
#define COLS 30
#define ROWS 10

struct fixture {
    struct tterm tt;
    struct tcanvas canvas;
    wui_tk_scene scene;
    wui_tk_damage ui_damage;
    bool use_ui_damage;
    bool cursor;
    uint32_t *before, *want;
};

static wui_tk_vec2i canvas_size(void)
{
    return (wui_tk_vec2i){ .x = GRID_X + COLS * cw + 9, .y = GRID_Y + ROWS * ch + 7 };
}

static wui_tk_rect2i grid_rect(void)
{
    wui_tk_vec2i c = canvas_size();
    return trect(GRID_X, GRID_Y, c.x - GRID_X - 3, c.y - GRID_Y - 2);
}

/* The canvas band of grid rows [r0, r1). */
static wui_tk_rect2i band(int r0, int r1)
{
    wui_tk_rect2i g = grid_rect();
    return trect(g.x, g.y + r0 * ch, g.width, (r1 - r0) * ch);
}

static void fx_open(struct fixture *f)
{
    *f = (struct fixture){ .use_ui_damage = true };
    tterm_open(&f->tt, COLS, ROWS);
    for (int i = 0; i < ROWS; i++) {
        char line[64];
        snprintf(line, sizeof(line), "line %d: \033[3mWf\033[0m -> \033[38;5;%dmcolor\033[0m%s", i,
                 100 + i, i + 1 < ROWS ? "\r\n" : "");
        tterm_feed(&f->tt, line);
    }
    wui_tk_vec2i c = canvas_size();
    tcanvas_init(&f->canvas, c.x, c.y);
    TCHECK(wui_tk_scene_reset(&f->scene, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK, "scene");
    f->before = malloc(tcanvas_px(&f->canvas) * sizeof(uint32_t));
    f->want = malloc(tcanvas_px(&f->canvas) * sizeof(uint32_t));
    TCHECK(f->before && f->want, "buffers");
}

static void fx_close(struct fixture *f)
{
    free(f->before);
    free(f->want);
    wui_tk_scene_destroy(&f->scene);
    tcanvas_free(&f->canvas);
    tterm_close(&f->tt);
}

/* Draws one frame and checks the pixels and the damage coverage. */
static wui_tk_damage fx_draw(struct fixture *f, const char *what)
{
    memcpy(f->before, f->canvas.px, tcanvas_px(&f->canvas) * sizeof(uint32_t));
    const struct terminal_frame *tf = tterm_frame(&f->tt, f->cursor);
    struct render_frame fr = {
        .base = 0xFF282A36u,
        .grid = { .frame = tf, .font = font, .rect = grid_rect() },
        .ui = &f->scene,
        .ui_font = font,
        .ui_damage = f->use_ui_damage ? &f->ui_damage : NULL,
    };
    wui_tk_grid_result res = tdraw(rend, &f->canvas, &fr);
    tdraw_fresh(oracle, f->want, f->canvas.size, &fr);
    tcheck_same(what, f->canvas.px, f->want, f->canvas.size);
    tcheck_damage(what, f->before, f->canvas.px, f->canvas.size, &res.damage);
    TCHECK(res.damage.count >= 0 && res.damage.count <= WUI_TK_DAMAGE_MAX_RECTS,
           "%s: rect count %d", what, res.damage.count);
    f->ui_damage = (wui_tk_damage){0};
    return res.damage;
}

static void check_rects(const char *what, const wui_tk_damage *d, const wui_tk_rect2i *want,
                        int n)
{
    TCHECK(!wui_tk_damage_is_empty(d) && !wui_tk_damage_is_all(d),
           "%s: empty %d all %d", what, wui_tk_damage_is_empty(d), wui_tk_damage_is_all(d));
    if (d->count != n)
        for (int i = 0; i < d->count; i++)
            fprintf(stderr, "%s: rect %d: %d,%d %dx%d (row %d..%d)\n", what, i,
                    d->rects[i].x, d->rects[i].y, d->rects[i].width, d->rects[i].height,
                    (d->rects[i].y - GRID_Y) / ch,
                    (d->rects[i].y + d->rects[i].height - GRID_Y) / ch);
    TCHECK(d->count == n, "%s: %d rects, want %d", what, d->count, n);
    for (int i = 0; i < n; i++)
        TCHECK(wui_tk_rect2i_eq(d->rects[i], want[i]),
               "%s: rect %d is %d,%d %dx%d, want %d,%d %dx%d", what, i,
               d->rects[i].x, d->rects[i].y, d->rects[i].width, d->rects[i].height,
               want[i].x, want[i].y, want[i].width, want[i].height);
}

static void check_all(const char *what, const wui_tk_damage *d)
{
    wui_tk_vec2i c = canvas_size();
    TCHECK(!wui_tk_damage_is_empty(d) && wui_tk_damage_is_all(d),
           "%s: empty %d all %d", what, wui_tk_damage_is_empty(d), wui_tk_damage_is_all(d));
    TCHECK(d->count == 1 && wui_tk_rect2i_eq(d->rects[0], trect(0, 0, c.x, c.y)),
           "%s: full damage must hold the canvas rect", what);
}

static void test_first_and_idle(void)
{
    struct fixture f;
    fx_open(&f);
    wui_tk_damage d = fx_draw(&f, "first frame");
    check_all("first frame", &d);
    for (int i = 0; i < 5; i++) {
        d = fx_draw(&f, "idle");
        TCHECK(wui_tk_damage_is_empty(&d) && !d.count,
               "an idle frame damages (%d rects)", d.count);
    }
    /* A scene that does not change is still idle. */
    TCHECK(wui_tk_scene_add_rect_px(&f.scene, trect(20, 10, 40, 30),
                                    wui_tk_color_from_argb32(0x80FFFFFFu)) == WUI_TK_OK, "rect");
    wui_tk_damage_add(&f.ui_damage, trect(20, 10, 40, 30));
    d = fx_draw(&f, "overlay appears");
    for (int i = 0; i < 3; i++) {
        d = fx_draw(&f, "idle with overlay");
        TCHECK(wui_tk_damage_is_empty(&d), "an idle frame with a scene damages");
    }
    fx_close(&f);
}

static void test_typing(void)
{
    struct fixture f;
    fx_open(&f);
    f.cursor = true;
    tterm_feed(&f.tt, "\033[4;3H");
    fx_draw(&f, "setup");
    for (int i = 0; i < 6; i++) {
        tterm_feed(&f.tt, i % 2 ? "x" : "\033[3mW\033[23m");
        wui_tk_damage d = fx_draw(&f, "typing");
        wui_tk_rect2i want = band(3, 4);
        check_rects("typing", &d, &want, 1);
    }
    /* The cursor moves to another row: both rows change. */
    tterm_feed(&f.tt, "\033[8;1H");
    wui_tk_damage d = fx_draw(&f, "cursor move");
    wui_tk_rect2i want[2] = { band(3, 4), band(7, 8) };
    check_rects("cursor move", &d, want, 2);
    /* A hidden cursor changes its row only. */
    f.cursor = false;
    d = fx_draw(&f, "cursor hide");
    check_rects("cursor hide", &d, &want[1], 1);
    fx_close(&f);
}

static void test_scroll(void)
{
    struct fixture f;
    fx_open(&f);
    tterm_feed(&f.tt, "\033[10;1H");
    fx_draw(&f, "setup");
    /* A full scroll moves every row: all rows change. */
    tterm_feed(&f.tt, "\r\nnew line\033[3m W\033[0m");
    wui_tk_damage d = fx_draw(&f, "scroll");
    wui_tk_rect2i rows = band(0, ROWS);
    check_rects("scroll", &d, &rows, 1);

    /* A scroll region changes only its own rows. The term touches the rows
     * that the cursor visits, so the cursor moves in a frame of its own. */
    tterm_feed(&f.tt, "\033[3;7r\033[7;1H");
    fx_draw(&f, "region setup");
    tterm_feed(&f.tt, "\r\nregion line");
    d = fx_draw(&f, "region scroll");
    wui_tk_rect2i region = band(2, 7);
    check_rects("region scroll", &d, &region, 1);

    /* Delete one line in the middle: the rows from there to the bottom of
     * the region change. */
    tterm_feed(&f.tt, "\033[r\033[5;1H");
    fx_draw(&f, "delete setup");
    tterm_feed(&f.tt, "\033[M");
    d = fx_draw(&f, "delete line");
    wui_tk_rect2i tail = band(4, ROWS);
    check_rects("delete line", &d, &tail, 1);
    fx_close(&f);
}

static void test_overlay(void)
{
    struct fixture f;
    fx_open(&f);
    fx_draw(&f, "setup");
    wui_tk_rect2i a = trect(30, 15, 50, 2 * ch + 3);
    TCHECK(wui_tk_scene_add_blend_rect_px(&f.scene, a,
                                          wui_tk_color_from_argb32(0xFF3060C0u), 140) == WUI_TK_OK,
           "rect");
    wui_tk_damage_add(&f.ui_damage, a);
    wui_tk_damage d = fx_draw(&f, "overlay appears");
    check_rects("overlay appears", &d, &a, 1);

    /* It moves: the old and the new rect. */
    wui_tk_rect2i b = trect(a.x + 3 * cw + 1, a.y + 2 * ch, a.width, a.height);
    TCHECK(wui_tk_scene_reset(&f.scene, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK, "scene");
    TCHECK(wui_tk_scene_add_blend_rect_px(&f.scene, b,
                                          wui_tk_color_from_argb32(0xFF3060C0u), 140) == WUI_TK_OK,
           "rect");
    wui_tk_damage_add(&f.ui_damage, a);
    wui_tk_damage_add(&f.ui_damage, b);
    d = fx_draw(&f, "overlay moves");
    TCHECK(!wui_tk_damage_is_empty(&d) && !wui_tk_damage_is_all(&d),
           "overlay moves: empty %d all %d", wui_tk_damage_is_empty(&d), wui_tk_damage_is_all(&d));
    wui_tk_rect2i both = wui_tk_rect2i_union(a, b);
    TCHECK(wui_tk_rect2i_eq(wui_tk_damage_bounds(&d), both), "overlay moves: bounds");

    /* It vanishes: its rect, and the pixels under it equal the grid again. */
    TCHECK(wui_tk_scene_reset(&f.scene, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK, "scene");
    wui_tk_damage_add(&f.ui_damage, b);
    d = fx_draw(&f, "overlay vanishes");
    check_rects("overlay vanishes", &d, &b, 1);

    /* An overlay outside the grid, over the base. */
    wui_tk_rect2i c = trect(0, 0, GRID_X + 4, GRID_Y + 3);
    TCHECK(wui_tk_scene_add_rect_px(&f.scene, c,
                                    wui_tk_color_from_argb32(0xFFE0E040u)) == WUI_TK_OK, "rect");
    wui_tk_damage_add(&f.ui_damage, c);
    d = fx_draw(&f, "base overlay");
    check_rects("base overlay", &d, &c, 1);
    TCHECK(wui_tk_scene_reset(&f.scene, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK, "scene");
    wui_tk_damage_add(&f.ui_damage, c);
    d = fx_draw(&f, "base overlay vanishes");
    check_rects("base overlay vanishes", &d, &c, 1);

    /* No ui_damage: all of the UI changed. */
    f.use_ui_damage = false;
    d = fx_draw(&f, "null ui damage");
    wui_tk_vec2i size = canvas_size();
    wui_tk_rect2i canvas = trect(0, 0, size.x, size.y);
    check_rects("null ui damage", &d, &canvas, 1);
    fx_close(&f);
}

static void test_full(void)
{
    struct fixture f;
    fx_open(&f);
    fx_draw(&f, "setup");
    fx_draw(&f, "idle");

    f.canvas.fresh = true;
    wui_tk_damage d = fx_draw(&f, "fresh");
    check_all("fresh", &d);

    const struct terminal_frame *tf = tterm_frame(&f.tt, false);
    struct render_frame fr = tframe(tf, font, f.canvas.size);
    fr.grid.rect = grid_rect();
    fr.base = 0xFF282A36u;
    fr.ui = &f.scene;
    fr.ui_damage = &f.ui_damage;
    fr.repaint = true;
    wui_tk_grid_result res = tdraw(rend, &f.canvas, &fr);
    check_all("repaint", &res.damage);

    /* A palette change repaints everything. */
    tterm_feed(&f.tt, "\033]11;rgb:10/20/30\033\\");
    d = fx_draw(&f, "palette");
    check_all("palette", &d);

    /* No history: every frame is full. */
    wui_tk_framebuffer fb = { .pixels = f.canvas.px, .size = f.canvas.size };
    fr.repaint = false;
    res = render_draw(rend, &fb, &fr);
    check_all("no history", &res.damage);

    /* No pixels: full damage, and the next frame with pixels is full too. */
    wui_tk_framebuffer empty = {
        .size = f.canvas.size,
        .history = &f.canvas.history,
    };
    res = render_draw(rend, &empty, &fr);
    TCHECK(!wui_tk_damage_is_empty(&res.damage) && wui_tk_damage_is_all(&res.damage),
           "no pixels: full damage");
    d = fx_draw(&f, "after no pixels");
    check_all("after no pixels", &d);
    fx_close(&f);
}

static void test_line_size(void)
{
    struct fixture f;
    fx_open(&f);
    fx_draw(&f, "setup");

    /* Move cursor to row 3 (0-indexed row 2) in its own frame. */
    tterm_feed(&f.tt, "\033[3;1H");
    fx_draw(&f, "move cursor to row 2");

    /* Change row 2 to double-width (DECDWL). */
    tterm_feed(&f.tt, "\033#6");
    wui_tk_damage d = fx_draw(&f, "double width change");
    wui_tk_rect2i b2 = band(2, 3);
    check_rects("double width change", &d, &b2, 1);

    /* Move cursor to row 5 in its own frame. */
    tterm_feed(&f.tt, "\033[5;1H");
    fx_draw(&f, "move cursor to row 4");

    /* Change row 4 to top half and row 5 to bottom half (DECDHL). */
    tterm_feed(&f.tt, "\033#3\033[6;1H\033#4");
    d = fx_draw(&f, "double height change");
    wui_tk_rect2i b45 = band(4, 6);
    check_rects("double height change", &d, &b45, 1);

    /* Scroll one line up: verify moved rows and damage. */
    tterm_feed(&f.tt, "\033[10;1H\r\n");
    d = fx_draw(&f, "scroll double-size rows");
    TCHECK(!wui_tk_damage_is_empty(&d), "scroll must emit damage");

    fx_close(&f);
}

int main(void)
{
#ifdef WSAP_DEV_FONTS_DIR
    wui_tk_font_set_dev_fonts_dir(WSAP_DEV_FONTS_DIR);
#endif
    wui_tk_srgb_build_luts();
    TCHECK(wui_tk_cell_font_init(), "wui_tk_cell_font_init");
    wui_tk_font_global_set_aa_mode(WUI_TK_FONT_AA_GRAYSCALE);
    font = wui_tk_font_instance_default();
    TCHECK(font, "font");
    cw = wui_tk_font_instance_metrics(font)->cell_w;
    ch = wui_tk_font_instance_metrics(font)->cell_h;
    rend = wui_tk_renderer_create(NULL);
    oracle = wui_tk_renderer_create(&(wui_tk_renderer_desc){
        .cpu_threads = WUI_TK_RENDER_NONE, .cache_bytes = WUI_TK_RENDER_NONE });
    TCHECK(rend && oracle, "renderers");
    test_first_and_idle();
    test_typing();
    test_scroll();
    test_overlay();
    test_full();
    test_line_size();
    wui_tk_renderer_destroy(rend);
    wui_tk_renderer_destroy(oracle);
    wui_tk_shadow_release_thread_cache();
    wui_tk_grid_thread_scratch_release();
    wui_tk_cell_font_shutdown();
    puts("PASS: damage");
    return 0;
}
