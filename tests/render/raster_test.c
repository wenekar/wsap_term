#define _POSIX_C_SOURCE 200809L
/*
 * Tests of the row raster through render_draw():
 * - cross-ISA parity: every level that the CPU has gives the SCALAR pixels;
 * - spills: the ink of a glyph that leaves its cell lands on the neighbour
 *   cell, over the neighbour's own pixels, and never outside the grid;
 * - clipped repaints: frames whose damage is a UI rect that cuts through
 *   spilling cells give the pixels of a fresh paint;
 * - window scan: a narrow overlay that appears and vanishes at every x over
 *   rows with italic, icon, and right-to-left overhang gives the pixels of
 *   a fresh paint, in gray and RGB anti-aliasing.
 */
#include "helpers/render_draw.h"

#include <wui_tk/color.h>
#include "terminal/render/term_render.h"

static wui_tk_grid_font font = {0};

static int cell_w(void)
{
    return test_font_metrics(font).cell_w;
}

static int cell_h(void)
{
    return test_font_metrics(font).cell_h;
}

/* ---- Cross-ISA parity ------------------------------------------------- */

static const char *const corpus[] = {
    "plain ascii text, 0123456789 ABCDEFGHIJKLMNOPQRSTUVWXYZ abcdefghijklmnopqrstuvwxyz",
    "\033[3mitalic WAVATAYA fjord\033[0m \033[1mbold\033[0m \033[1;3mbold italic\033[0m",
    "\033[2mfaint text\033[0m \033[2;3mfaint italic W\033[0m \033[38;5;196mred\033[48;5;22mon green\033[0m",
    "\033[38;2;10;200;90m\033[48;2;40;10;60mtrue color W\033[0m \033[7mreverse\033[0m",
    "fn main() -> Result<(), E> { a != b && c <= d || e >= f; x == y } // => ===",
    "日本語のテキスト 한국어 中文 🙂🚀👍🏽 🇺🇸 👨‍👩‍👧 e\xcc\x81 a\xcc\x88",
    "\xef\x84\x95 icon \xe2\x97\x8f\xe2\x97\x8f dot ─│┌┐└┘ \xee\x82\xb0 powerline",
    ("\033[4:1msingle\033[4:2mdouble\033[4:3mcurly\033[4:4mdotted\033[4:5mdashed\033[0m "
     "\033[9mstrike\033[0m \033[53mover\033[0m \033[2;4:3mfaint curly\033[0m"),
    "\033]8;;https://example.com\033\\a link\033]8;;\033\\ \033[48;5;94m   \033[4m   \033[0m",
};

/* Fills a terminal with the whole corpus, a selection, and a cursor. */
static void corpus_term(struct tterm *tt, int variant)
{
    tterm_open(tt, 72, 14);
    for (int i = 0; i < (int)(sizeof(corpus) / sizeof(corpus[0])); i++) {
        tterm_feed(tt, corpus[(i + variant) % (int)(sizeof(corpus) / sizeof(corpus[0]))]);
        tterm_feed(tt, "\r\n");
    }
    if (variant & 1)
        tt_select(tt->t, 3, 1, 20, 3);
    if (variant & 2)
        tterm_feed(tt, "\033[?5h");
    tterm_feed(tt, (variant == 0 || variant == 3) ? "\033[6 q" : "\033[4 q");
    tterm_feed(tt, "\033[5;9H");
}

static struct render_frame corpus_frame(const struct terminal_frame *f, wui_tk_vec2i size,
                                        wui_tk_scene *scene)
{
    struct render_frame fr = tframe(f, font, size);
    fr.grid.rect = trect(3, 2, size.x - 3, size.y - 2);
    fr.ui = scene;
    fr.ui_damage = NULL;
    return fr;
}

static void test_isa_parity(void)
{
    static const int levels[] = {
        WUI_TK_ISA_SCALAR, WUI_TK_ISA_AVX2, WUI_TK_ISA_AVX512, WUI_TK_ISA_NEON,
    };
    wui_tk_scene scene = {0};
    TCHECK(wui_tk_scene_reset(&scene, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK, "scene");
    TCHECK(wui_tk_scene_add_rect_px(&scene, trect(40, 30, 90, 40),
                                    wui_tk_color_from_argb32(0x80FF8040u)) == WUI_TK_OK, "rect");
    TCHECK(wui_tk_scene_add_rounded_rect_px(&scene, trect(200, 10, 60, 120), 6,
                                            wui_tk_color_from_argb32(0xC0204080u)) == WUI_TK_OK,
           "rrect");

    struct tterm terms[4];
    for (int variant = 0; variant < 4; variant++)
        corpus_term(&terms[variant], variant);
    wui_tk_renderer *renderers[4][sizeof(levels) / sizeof(levels[0])] = {0};
    for (int variant = 0; variant < 4; variant++) {
        for (unsigned li = 0; li < sizeof(levels) / sizeof(levels[0]); li++) {
            wui_tk_renderer *r = wui_tk_renderer_create(&(wui_tk_renderer_desc){
                .disable_gpu = true,
                .cpu_isa = levels[li],
                .cpu_threads = variant & 1 ? 3 : WUI_TK_RENDER_NONE,
                .cache_bytes = variant & 2 ? 64 << 10 : 0,
                .fonts = test_fonts(),
            });
            TCHECK(r, "renderer");
            if (wui_tk_renderer_isa(r) != levels[li]) {
                wui_tk_renderer_destroy(r);
                continue;
            }
            renderers[variant][li] = r;
        }
    }

    wui_tk_vec2i size = { .x = 72 * cell_w() + 9, .y = 14 * cell_h() + 7 };
    size_t n = (size_t)size.x * (size_t)size.y;
    uint32_t *want = malloc(n * sizeof(*want)), *got = malloc(n * sizeof(*got));
    TCHECK(want && got, "buffers");

    int checked = 0;
    for (int aa = 0; aa < 2; aa++) {
        test_font_apply(
                   aa ? WUI_TK_FONT_AA_RGB : WUI_TK_FONT_AA_GRAYSCALE);
        for (int variant = 0; variant < 4; variant++) {
            const struct terminal_frame *f = tterm_frame(&terms[variant], true);
            struct render_frame fr = corpus_frame(f, size, &scene);

            for (unsigned li = 0; li < sizeof(levels) / sizeof(levels[0]); li++) {
                wui_tk_renderer *r = renderers[variant][li];
                if (!r)
                    continue;
                /* A cold paint and two warm paints, so that tiles and the
                 * direct compose both run at this level. */
                for (int pass = 0; pass < 3; pass++) {
                    tdraw_fresh(r, li ? got : want, size, &fr);
                    if (li) {
                        wui_tk_str name = wui_tk_render_isa_name(levels[li]);
                        char what[96];
                        snprintf(what, sizeof(what), "%.*s aa %d variant %d pass %d",
                                 (int)name.len, name.data, aa, variant, pass);
                        tcheck_same(what, got, want, size);
                        checked++;
                    }
                }
            }
        }
    }
    free(want);
    free(got);
    for (int variant = 0; variant < 4; variant++) {
        for (unsigned li = 0; li < sizeof(levels) / sizeof(levels[0]); li++)
            wui_tk_renderer_destroy(renderers[variant][li]);
        tterm_close(&terms[variant]);
    }
    test_font_apply(WUI_TK_FONT_AA_GRAYSCALE);
    wui_tk_scene_destroy(&scene);
    wui_tk_str best_name = wui_tk_render_isa_name(wui_tk_render_isa_best());
    printf("isa parity: %d paints compared with scalar (best level %.*s)\n", checked,
           (int)best_name.len, best_name.data);
}

/* The incremental path at each level gives the scalar pixels too. */
static void test_isa_incremental(void)
{
    wui_tk_renderer *ref = wui_tk_renderer_create(&(wui_tk_renderer_desc){
        .disable_gpu = true, .cpu_isa = WUI_TK_ISA_SCALAR, .fonts = test_fonts() });
    wui_tk_renderer *best = wui_tk_renderer_create(&(wui_tk_renderer_desc){
        .disable_gpu = true, .cpu_isa = wui_tk_render_isa_best(), .fonts = test_fonts() });
    TCHECK(ref && best, "renderers");
    struct tterm tt;
    tterm_open(&tt, 60, 12);
    wui_tk_vec2i size = { .x = 60 * cell_w(), .y = 12 * cell_h() };
    struct tcanvas a, b;
    tcanvas_init(&a, size.x, size.y);
    tcanvas_init(&b, size.x, size.y);
    for (int step = 0; step < 45; step++) {
        tterm_feed(&tt, corpus[step % (int)(sizeof(corpus) / sizeof(corpus[0]))]);
        tterm_feed(&tt, step % 3 ? " " : "\r\n");
        const struct terminal_frame *f = tterm_frame(&tt, true);
        struct render_frame fr = tframe(f, font, size);
        tdraw(ref, &a, &fr);
        tdraw(best, &b, &fr);
        tcheck_same("incremental at the best level", b.px, a.px, size);
    }
    tcanvas_free(&a);
    tcanvas_free(&b);
    tterm_close(&tt);
    wui_tk_renderer_destroy(ref);
    wui_tk_renderer_destroy(best);
}

/* ---- Spills ----------------------------------------------------------- */

struct spiller {
    const char *seq;
    uint32_t cp;
    uint16_t style;
};

/*
 * Draws the spilling glyph alone in column 1, then on an empty row, then
 * beside a second one, and compares the neighbour columns:
 * - the ink of a glyph that leaves its cell lands on the neighbour cells of
 *   the empty row, and nowhere else changes;
 * - the spill of the left glyph lands over the pixels of the right one;
 * - every frame equals the paint of a renderer without a cell cache, so a
 *   blitted spill tile gives the same pixels.
 * Returns false when this font does not spill X, or when no spilled pixel
 * differs from the bg.
 */
static bool check_spill(wui_tk_renderer *r, wui_tk_renderer *oracle,
                        const struct spiller *sp, bool rgb)
{
    test_font_apply(
               rgb ? WUI_TK_FONT_AA_RGB : WUI_TK_FONT_AA_GRAYSCALE);
    struct tterm tt;
    tterm_open(&tt, 6, 1);
    char text[64];
    snprintf(text, sizeof(text), " %s  ", sp->seq);
    tterm_feed(&tt, text);
    const struct terminal_frame *f = tterm_frame(&tt, false);
    int cw = cell_w(), ch = cell_h();
    wui_tk_vec2i size = { .x = 6 * cw, .y = ch };
    uint32_t *px = malloc((size_t)size.x * (size_t)ch * sizeof(*px));
    uint32_t *plain = malloc((size_t)size.x * (size_t)ch * sizeof(*px));
    uint32_t *want = malloc((size_t)size.x * (size_t)ch * sizeof(*want));
    TCHECK(px && plain && want, "buffers");
    struct render_frame fr = tframe(f, font, size);
    tdraw_fresh(r, px, size, &fr);
    tdraw_fresh(oracle, want, size, &fr);
    tcheck_same("spill draw equals the oracle paint", px, want, size);

    /* The same row without the glyph: the neighbour columns must differ
     * where the ink leaves the cell. */
    tterm_feed(&tt, "\033[2J\033[H      ");
    f = tterm_frame(&tt, false);
    fr = tframe(f, font, size);
    tdraw_fresh(r, plain, size, &fr);
    tdraw_fresh(oracle, want, size, &fr);
    tcheck_same("the empty row equals the oracle paint", plain, want, size);
    /* Ink outside the cell can be too faint to change a pixel. CoreText
     * pads some bitmaps so. Then the glyph does not spill. */
    int left = 0, right = 0;
    for (int y = 0; y < ch; y++) {
        for (int x = 0; x < cw; x++)
            left += px[(size_t)y * size.x + x] != plain[(size_t)y * size.x + x];
        for (int x = 2 * cw; x < 3 * cw; x++)
            right += px[(size_t)y * size.x + x] != plain[(size_t)y * size.x + x];
    }
    if (!left && !right) {
        free(px);
        free(plain);
        free(want);
        tterm_close(&tt);
        return false;
    }

    /* The same glyph to the right: the left spill lies on top of it. */
    if (right) {
        tterm_feed(&tt, "\033[2J\033[H");
        tterm_feed(&tt, sp->seq);
        tterm_feed(&tt, sp->seq);
        tterm_feed(&tt, "\033[0m");
        f = tterm_frame(&tt, false);
        fr = tframe(f, font, size);
        tdraw_fresh(r, plain, size, &fr);
        tdraw_fresh(oracle, want, size, &fr);
        tcheck_same("the pair row equals the oracle paint", plain, want, size);
        tterm_feed(&tt, "\033[2J\033[H  ");
        tterm_feed(&tt, sp->seq);
        tterm_feed(&tt, "\033[0m");
        f = tterm_frame(&tt, false);
        fr = tframe(f, font, size);
        tdraw_fresh(r, px, size, &fr);
        tdraw_fresh(oracle, want, size, &fr);
        tcheck_same("the single right glyph equals the oracle paint", px, want, size);
        int over = 0;
        for (int x = 2 * cw; x < 3 * cw; x++)
            for (int y = 0; y < ch; y++)
                over += plain[(size_t)y * size.x + x] != px[(size_t)y * size.x + x];
        TCHECK(over, "U+%04X: the spill does not reach the neighbour glyph", sp->cp);
    }
    free(px);
    free(plain);
    free(want);
    tterm_close(&tt);
    return true;
}

static void test_spills(void)
{
    static const struct spiller cases[] = {
        { "\033[3mW\033[23m", 'W', WUI_TK_CELL_STYLE_ITALIC },
        { "\033[3mf\033[23m", 'f', WUI_TK_CELL_STYLE_ITALIC },
        { "\xef\x84\x95", 0xF115, 0 },
        { "\xe2\x97\x8f", 0x25CF, 0 },
        { "W", 'W', 0 },
        { "\033[1mW\033[22m", 'W', WUI_TK_CELL_STYLE_BOLD },
    };
    wui_tk_renderer *r = wui_tk_renderer_create(&(wui_tk_renderer_desc){
        .disable_gpu = true, .fonts = test_fonts() });
    wui_tk_renderer *direct = test_oracle();
    TCHECK(r && direct, "renderers");
    int alpha = 0, subpx = 0;
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        for (int rgb = 0; rgb < 2; rgb++) {
            /* Twice with the cache: the second draw blits a tile with the spill flag. */
            bool spilled = check_spill(r, direct, &cases[i], rgb);
            if (spilled) {
                TCHECK(check_spill(r, direct, &cases[i], rgb), "repeat");
                TCHECK(check_spill(direct, direct, &cases[i], rgb), "direct");
            }
            alpha += spilled && !rgb;
            subpx += spilled && rgb;
        }
    }
    test_font_apply(WUI_TK_FONT_AA_GRAYSCALE);
    printf("spills: %d grayscale and %d subpixel glyphs spill\n", alpha, subpx);
    /* The bundled font has spilling glyphs in both modes. */
    TCHECK(alpha >= 2 && subpx >= 1, "too few spilling glyphs: %d gray, %d rgb", alpha, subpx);
    wui_tk_renderer_destroy(r);
}

/* Spills clip to the cell area: the base left of the grid and the right
 * margin keep their colors. */
static void test_spill_clip(void)
{
    wui_tk_renderer *r = wui_tk_renderer_create(&(wui_tk_renderer_desc){
        .disable_gpu = true, .fonts = test_fonts() });
    TCHECK(r, "renderer");
    int cw = cell_w(), ch = cell_h();
    struct tterm tt;
    tterm_open(&tt, 8, 3);
    /* A left spill in column 0, a right spill in the last column, and a
     * wide glyph whose right half is past the last column. */
    tterm_feed(&tt, "\xe2\x97\x8f    \xef\x84\x95\r\n\033[3m     W\033[0m\r\n     🙂");
    const struct terminal_frame *f = tterm_frame(&tt, false);
    /* Six visible columns: the grid rect is narrower than the terminal. */
    wui_tk_vec2i size = { .x = 7 * cw + 20, .y = 3 * ch + 8 };
    uint32_t *px = calloc((size_t)size.x * (size_t)size.y, sizeof(*px));
    TCHECK(px, "buffer");
    struct render_frame fr = tframe(f, font, size);
    fr.grid.rect = trect(10, 4, 6 * cw + cw - 1, 3 * ch);
    fr.base = 0xFF102030u;
    tdraw_fresh(r, px, size, &fr);
    for (int y = 0; y < size.y; y++)
        for (int x = 0; x < size.x; x++) {
            uint32_t p = px[(size_t)y * size.x + x];
            bool in_grid = wui_tk_rect2i_contains(fr.grid.rect, (wui_tk_vec2i){ .x = x, .y = y });
            bool margin = in_grid && x >= 10 + 6 * cw;
            if (!in_grid)
                TCHECK(p == fr.base, "base pixel (%d, %d) is %08x", x, y, p);
            else if (margin)
                TCHECK(p == f->default_bg, "margin pixel (%d, %d) is %08x", x, y, p);
        }
    free(px);
    tterm_close(&tt);
    wui_tk_renderer_destroy(r);
}

/* ---- Clipped repaints --------------------------------------------------- */

/*
 * A UI rect moves over rows full of spilling glyphs. Its edges cut through
 * cells. The damage of each frame is the UI rect only, so the grid repaints
 * in clipped windows. Each frame must equal a fresh paint.
 */
static void test_window_repaint(void)
{
    wui_tk_renderer *r = wui_tk_renderer_create(&(wui_tk_renderer_desc){
        .disable_gpu = true, .fonts = test_fonts() });
    wui_tk_renderer *oracle = test_oracle();
    TCHECK(r && oracle, "renderers");
    int cw = cell_w(), ch = cell_h();
    wui_tk_scene scene = {0};
    for (int rgb = 0; rgb < 2; rgb++) {
        test_font_apply(
                   rgb ? WUI_TK_FONT_AA_RGB : WUI_TK_FONT_AA_GRAYSCALE);
        struct tterm tt;
        tterm_open(&tt, 40, 6);
        tterm_feed(&tt, "\033[3mWWWWfWWWWW AVAVAVA WfWfWf\033[0m \xef\x84\x95\xef\x84\x95 "
                        "\xe2\x97\x8f\xe2\x97\x8f\xe2\x97\x8f\r\n");
        tterm_feed(&tt, "\xef\x84\x95 \xef\x84\x95\xef\x84\x95 \033[38;5;214m\xef\x84\x95\033[0m "
                        "🙂🚀 日本語 \033[3;4:3mWWWW\033[0m\r\n");
        tterm_feed(&tt, "\033[2;3mfaint WWWW\033[0m \033[7m\033[3mWWW\033[0m e\xcc\x81\xe2\x97\x8f\r\n");
        tterm_feed(&tt, "\033[48;5;52m\033[3mWW  WW\033[0m \xe2\x97\x8f\033[48;5;17m\xe2\x97\x8f\033[0m");
        tt_select(tt.t, 5, 2, 12, 2);
        const struct terminal_frame *f = tterm_frame(&tt, true);
        wui_tk_vec2i size = { .x = 40 * cw + 4, .y = 6 * ch + 3 };
        struct tcanvas c;
        tcanvas_init(&c, size.x, size.y);
        uint32_t *base = malloc(tcanvas_px(&c) * sizeof(*base));
        uint32_t *want = malloc(tcanvas_px(&c) * sizeof(*want));
        uint32_t *before = malloc(tcanvas_px(&c) * sizeof(*before));
        TCHECK(base && want && before, "buffers");
        TCHECK(wui_tk_scene_reset(&scene, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK, "scene");
        struct render_frame base_fr = tframe(f, font, size);
        base_fr.ui = &scene;
        tdraw_fresh(oracle, base, size, &base_fr);

        wui_tk_rect2i old = {0};
        const uint32_t *prev = NULL;
        int windowed = 0;
        for (int step = 0; step < 2 * 40; step++) {
            /* Odd offsets put the rect edges inside cells. */
            wui_tk_rect2i now = trect((step * 7) % (size.x - 20) + 1, ((step / 3) % 5) * ch + 3,
                                      13 + step % 11, ch + 5);
            bool shown = step % 9 != 8;
            TCHECK(wui_tk_scene_reset(&scene, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK,
                   "scene");
            if (shown)
                TCHECK(wui_tk_scene_add_blend_rect_px(&scene, now,
                                                      wui_tk_color_from_argb32(0xFF30A0F0u),
                                                      120) == WUI_TK_OK,
                       "rect");
            wui_tk_damage ud = {0};
            if (!wui_tk_rect2i_is_empty(old))
                wui_tk_damage_add(&ud, old);
            if (shown)
                wui_tk_damage_add(&ud, now);
            struct render_frame fr = tframe(f, font, size);
            fr.ui = &scene;
            fr.ui_damage = step ? &ud : NULL;
            const uint32_t *expected;
            if (shown) {
                uint32_t *tmp = before;
                before = want;
                want = tmp;
                tdraw_fresh(oracle, want, size, &fr);
                expected = want;
            } else {
                expected = base;
            }
            wui_tk_grid_result res = tdraw(r, &c, &fr);
            char what[64];
            snprintf(what, sizeof(what), "window step %d rgb %d", step, rgb);
            tcheck_same(what, c.px, expected, size);
            if (step) {
                tcheck_damage(what, prev, c.px, size, &res.damage);
                /* No row repainted in full: the damage is the UI rects. */
                wui_tk_rect2i box = wui_tk_rect2i_union(old, shown ? now : (wui_tk_rect2i){0});
                TCHECK(!wui_tk_damage_is_all(&res.damage) &&
                           tdamage_area(&res.damage, size) <= (long)box.width * box.height,
                       "%s: the damage is larger than the UI rects", what);
                windowed++;
            }
            prev = expected;
            old = shown ? now : (wui_tk_rect2i){0};
        }
        printf("windows: %d clipped frames (rgb %d)\n", windowed, rgb);
        free(base);
        free(want);
        free(before);
        tcanvas_free(&c);
        tterm_close(&tt);
    }
    wui_tk_scene_destroy(&scene);
    test_font_apply(WUI_TK_FONT_AA_GRAYSCALE);
    wui_tk_renderer_destroy(r);
}

/* ---- Window scan -------------------------------------------------------- */

/*
 * An overlay of 1 to 3 px appears and then vanishes at every x. Each step
 * repaints only the damaged window of rows that the planner keeps. The
 * window must grow by the overhang of the cells next to it. If it does not,
 * the ink that spills into the window stays wrong at some x.
 */
static void scan_windows(wui_tk_renderer *r, wui_tk_grid_font f, wui_tk_renderer *oracle)
{
    wui_tk_grid_cell_metrics m = test_font_metrics(f);
    int cols = 24, rows = 4;
    wui_tk_vec2i size = { .x = cols * m.cell_w + 5, .y = rows * m.cell_h };
    struct tcanvas c;
    tcanvas_init(&c, size.x, size.y);
    struct tterm t;
    tterm_open(&t, cols, rows);
    tterm_feed(&t,
        "\033[?25l\033[3mfjfWAVfjyg\033[0m\xef\x84\x95\xef\x84\x95\xee\x82\xb0x\xee\x82\xb2\033[3m//ff\r\n"
        "\033[1;3mWWfjf\033[0m\033[48;5;52m\033[3mfjf\033[0m\xef\x84\x95 \xef\x84\x95\033[3;2mjjj\r\n"
        "\033[3m\033[38;5;196mf\033[38;5;46mf\033[38;5;21mf\033[48;5;100mj\033[0m"
        "\xe2\x97\x8f\xe2\x97\x8f\xe2\x80\x94\xe2\x80\x94\r\n"
        "\033[3m\xd8\xb3\xd9\x84\xd8\xa7\xd9\x85 fjfjfj\033[0m\xef\x84\x95\xef\x84\x95");
    size_t n = tcanvas_px(&c);
    uint32_t *base = malloc(n * sizeof(*base)), *want = malloc(n * sizeof(*want));
    TCHECK(base && want, "buffers");
    wui_tk_scene sc = {0};
    TCHECK(wui_tk_scene_reset(&sc, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK, "scene");
    const struct terminal_frame *tf = tterm_frame(&t, false);
    struct render_frame fr = {
        .base = 0xFF000000u,
        .grid = { .frame = tf, .font = f, .rect = { .width = size.x, .height = size.y } },
        .ui = &sc,
        .ui_font = (wui_tk_grid_font){0},
    };
    wui_tk_damage ud = { .flags = WUI_TK_DAMAGE_ALL };
    fr.ui_damage = &ud;
    (void)tdraw(r, &c, &fr);
    /* The terminal frame stays constant across the scan, so paint the empty-scene
     * oracle once and reuse it for every `on == 0` check and pre-step comparison. */
    tdraw_fresh(oracle, base, size, &fr);
    tcheck_same("window scan initial", c.px, base, size);
    /* Width 1 checks every pixel edge; widths 2 and 3 tile the row without overlap. */
    for (int w = 1; w <= 3; w++) {
        for (int x = -2; x < size.x; x += w) {
            for (int on = 1; on >= 0; on--) {
                TCHECK(wui_tk_scene_reset(&sc, wui_tk_rect2f_make(0, 0, 0, 0)) == WUI_TK_OK,
                       "scene");
                wui_tk_rect2i ov = trect(x, 0, w, size.y);
                if (on)
                    TCHECK(wui_tk_scene_add_blend_rect_px(&sc, ov,
                                                          wui_tk_color_from_argb32(0xFFFF00FFu),
                                                          128) == WUI_TK_OK,
                           "overlay");
                ud = (wui_tk_damage){0};
                wui_tk_damage_add(&ud, ov);
                wui_tk_grid_result res = tdraw(r, &c, &fr);
                const uint32_t *expected;
                const uint32_t *prev;
                if (on) {
                    tdraw_fresh(oracle, want, size, &fr);
                    expected = want;
                    prev = base;
                } else {
                    expected = base;
                    prev = want;
                }
                char what[96];
                snprintf(what, sizeof(what), "window w %d x %d %s", w, x, on ? "on" : "off");
                tcheck_same(what, c.px, expected, size);
                tcheck_damage(what, prev, c.px, size, &res.damage);
            }
        }
    }
    wui_tk_scene_destroy(&sc);
    free(base);
    free(want);
    tcanvas_free(&c);
    tterm_close(&t);
}

static void test_window_scan(void)
{
    wui_tk_renderer *r = wui_tk_renderer_create(&(wui_tk_renderer_desc){
        .disable_gpu = true, .cpu_threads = WUI_TK_RENDER_NONE, .fonts = test_fonts() });
    wui_tk_renderer *oracle = test_oracle();
    TCHECK(r && oracle, "renderers");
    wui_tk_grid_font big = { .size_pt = WUI_TK_FONT_DEFAULT_SIZE_PT, .scale_120 = 180 };
    for (int aa = 0; aa < 2; aa++) {
        test_font_apply(
                   aa ? WUI_TK_FONT_AA_RGB : WUI_TK_FONT_AA_GRAYSCALE);
        scan_windows(r, font, oracle);
        scan_windows(r, big, oracle);
    }
    test_font_apply(WUI_TK_FONT_AA_GRAYSCALE);
    wui_tk_renderer_destroy(r);
}

int main(void)
{
    wui_tk_srgb_build_luts();
    test_fonts_attach();
    test_font_apply(WUI_TK_FONT_AA_GRAYSCALE);
    test_isa_parity();
    test_isa_incremental();
    test_spills();
    test_spill_clip();
    test_window_repaint();
    test_window_scan();
    test_frame_helpers_fini();
    wui_tk_shadow_release_thread_cache();
    wui_tk_grid_thread_scratch_release();
    test_fonts_fini();
    puts("PASS: row raster");
    return 0;
}
