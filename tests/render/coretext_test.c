/*
 * Tests of the native font backend of macOS.
 *
 * The tests draw terminal text with render_draw() and read the pixels: ink,
 * color glyphs, orientation, display scales, family and antialiasing changes,
 * grapheme clusters, script shaping, and render workers. The text is white on
 * black, so a pixel with unequal channels belongs to a color glyph.
 */
#include "helpers/render_draw.h"
#include "helpers/render_frame_helpers.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __APPLE__
#define FAMILY "Menlo"
#define OTHER_FAMILY "Courier"
#else
#define FAMILY "DejaVu Sans Mono"
#define OTHER_FAMILY "JetBrains Mono"
#endif

#define WHITE_ON_BLACK "\033[38;2;255;255;255;48;2;0;0;0m"
#define COMB_ACUTE "\xcc\x81"
#define CJK "\xe4\xb8\xad"
#define BOX_LINE "\xe2\x94\x80"
#define GRIN "\xf0\x9f\x98\x80"
#define QUESTION "\xe2\x9d\x93"
#define THUMBS_UP "\xf0\x9f\x91\x8d"
#define TONE_DARK "\xf0\x9f\x8f\xbf"
#define ZWJ "\xe2\x80\x8d"
#define WHITE_FLAG "\xf0\x9f\x8f\xb3\xef\xb8\x8f"
#define RAINBOW "\xf0\x9f\x8c\x88"
#define RI_T "\xf0\x9f\x87\xb9"
#define RI_R "\xf0\x9f\x87\xb7"
#define KEYCAP "\xef\xb8\x8f\xe2\x83\xa3"

/* The pixels of one drawn terminal row. */
struct shot {
    uint32_t *px;
    int width, height, cell_w;
};

/* Pixel columns of a shot, from the first to one past the last. */
struct span {
    int from, to;
};

static void apply_settings(const char *family, wui_tk_font_aa_mode aa)
{
    const wui_tk_font_settings settings = {
        .cell_family = family,
        .antialias = aa,
        .hinting = WUI_TK_FONT_HINT_NONE,
    };
    assert(wui_tk_font_set_settings(test_fonts(), &settings) == WUI_TK_OK);
}

/* Draws `text` with `r` into a row of `cols` cells in the test font. */
static struct shot shot_with(wui_tk_renderer *r, const char *text, int cols)
{
    wui_tk_grid_cell_metrics m = test_font_metrics(test_font());
    struct shot s = { .width = cols * m.cell_w, .height = m.cell_h, .cell_w = m.cell_w };
    s.px = calloc((size_t)s.width * (size_t)s.height, sizeof(*s.px));
    assert(s.px);
    struct tterm tt;
    tterm_open(&tt, cols, 2);
    tterm_feed(&tt, WHITE_ON_BLACK "\033[2J\033[H");
    tterm_feed(&tt, text);
    wui_tk_vec2i size = { .x = s.width, .y = s.height };
    struct render_frame frame = tframe(tterm_frame(&tt, false), test_font(), size);
    tdraw_fresh(r, s.px, size, &frame);
    tterm_close(&tt);
    return s;
}

static struct shot shot(const char *text, int cols)
{
    return shot_with(test_oracle(), text, cols);
}

static void shot_free(struct shot *s)
{
    free(s->px);
    *s = (struct shot){0};
}

static struct span cells(const struct shot *s, int first, int count)
{
    return (struct span){ first * s->cell_w, (first + count) * s->cell_w };
}

static uint32_t pixel(const struct shot *s, int x, int y)
{
    return s->px[(size_t)y * (size_t)s->width + (size_t)x] & 0xFFFFFFu;
}

static unsigned brightness(uint32_t rgb)
{
    unsigned r = rgb >> 16, g = rgb >> 8 & 0xFF, b = rgb & 0xFF;
    unsigned top = r > g ? r : g;
    return top > b ? top : b;
}

static bool has_ink(const struct shot *s, struct span at)
{
    for (int y = 0; y < s->height; y++)
        for (int x = at.from; x < at.to; x++)
            if (pixel(s, x, y)) return true;
    return false;
}

static bool has_color(const struct shot *s, struct span at)
{
    for (int y = 0; y < s->height; y++) {
        for (int x = at.from; x < at.to; x++) {
            uint32_t p = pixel(s, x, y);
            if (p >> 16 != (p & 0xFF) || p >> 16 != (p >> 8 & 0xFF)) return true;
        }
    }
    return false;
}

static bool has_partial_coverage(const struct shot *s, struct span at)
{
    for (int y = 0; y < s->height; y++)
        for (int x = at.from; x < at.to; x++)
            if (pixel(s, x, y) && pixel(s, x, y) != 0xFFFFFFu) return true;
    return false;
}

static bool same_cells(const struct shot *a, struct span at, const struct shot *b, struct span bt)
{
    if (a->height != b->height || at.to - at.from != bt.to - bt.from)
        return false;
    for (int y = 0; y < a->height; y++)
        for (int x = 0; x < at.to - at.from; x++)
            if (pixel(a, at.from + x, y) != pixel(b, bt.from + x, y)) return false;
    return true;
}

/* True when the widest pixel row of the upper half of the ink has more ink
 * than the widest row of the lower half, as in an upright F. */
static bool upper_ink_wider(const struct shot *s, struct span at)
{
    int top = -1, bottom = -1;
    unsigned *rows = calloc((size_t)s->height, sizeof(*rows));
    assert(rows);
    for (int y = 0; y < s->height; y++) {
        for (int x = at.from; x < at.to; x++)
            rows[y] += brightness(pixel(s, x, y));
        if (rows[y]) {
            top = top < 0 ? y : top;
            bottom = y;
        }
    }
    unsigned upper = 0, lower = 0;
    for (int y = top; top >= 0 && y <= bottom; y++) {
        if (2 * y < top + bottom && rows[y] > upper)
            upper = rows[y];
        else if (2 * y > top + bottom && rows[y] > lower)
            lower = rows[y];
    }
    free(rows);
    return upper > lower;
}

static void metrics_test(void)
{
    wui_tk_grid_cell_metrics m = test_font_metrics((wui_tk_grid_font){0});
    assert(m.cell_w > 0 && m.cell_h > 0);
    wui_tk_grid_cell_metrics base = test_font_metrics((wui_tk_grid_font){ .size_pt = 20, .scale_120 = 120 });
    wui_tk_grid_cell_metrics retina = test_font_metrics((wui_tk_grid_font){ .size_pt = 20, .scale_120 = 240 });
    assert(retina.cell_w >= base.cell_w * 2 - 2 && retina.cell_w <= base.cell_w * 2 + 2);
    assert(retina.cell_h >= base.cell_h * 2 - 2 && retina.cell_h <= base.cell_h * 2 + 2);
}

static void glyphs_test(void)
{
    static const struct {
        const char *text;
        int cols;
        bool color;
    } cases[] = {
        { "A", 1, false }, { CJK, 2, false }, { GRIN, 2, true }, { BOX_LINE, 1, false },
        { "\033[1mg", 1, false }, { "\033[1;3mA", 1, false },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        struct shot s = shot(cases[i].text, 4);
        assert(has_ink(&s, cells(&s, 0, cases[i].cols)));
        assert(has_color(&s, cells(&s, 0, 4)) == cases[i].color);
        assert(!has_ink(&s, cells(&s, 3, 1)));
        shot_free(&s);
    }
    struct shot regular = shot("g", 2), bold = shot("\033[1mg", 2), italic = shot("\033[3mg", 2);
    assert(!same_cells(&regular, cells(&regular, 0, 2), &bold, cells(&bold, 0, 2)));
    assert(!same_cells(&regular, cells(&regular, 0, 2), &italic, cells(&italic, 0, 2)));
    shot_free(&regular);
    shot_free(&bold);
    shot_free(&italic);
}

static void orientation_test(void)
{
    static const char *const upright[] = { "F", "\033[1mF", ("F" COMB_ACUTE), QUESTION };
    for (uint32_t scale = 120; scale <= 240; scale += 120) {
        test_font_override = (wui_tk_grid_font){ .size_pt = 20, .scale_120 = scale };
        for (size_t i = 0; i < sizeof(upright) / sizeof(upright[0]); i++) {
            struct shot s = shot(upright[i], 3);
            assert(upper_ink_wider(&s, cells(&s, 0, 2)));
            shot_free(&s);
        }
    }
    test_font_override = (wui_tk_grid_font){0};
}

static void family_change_test(void)
{
    struct shot first = shot("M", 1);
    apply_settings(OTHER_FAMILY, WUI_TK_FONT_AA_GRAYSCALE);
    struct shot other = shot("M", 1);
    assert(has_ink(&first, cells(&first, 0, 1)) && has_ink(&other, cells(&other, 0, 1)));
    assert(!same_cells(&first, cells(&first, 0, 1), &other, cells(&other, 0, 1)));
    apply_settings(FAMILY, WUI_TK_FONT_AA_GRAYSCALE);
    struct shot again = shot("M", 1);
    assert(same_cells(&first, cells(&first, 0, 1), &again, cells(&again, 0, 1)));
    shot_free(&first);
    shot_free(&other);
    shot_free(&again);
}

static void clusters_test(void)
{
    static const struct {
        const char *cluster, *base;
        bool color;
    } cases[] = {
        { "e" COMB_ACUTE, "e", false },
        { THUMBS_UP TONE_DARK, THUMBS_UP, true },
        { WHITE_FLAG ZWJ RAINBOW, WHITE_FLAG, true },
        { RI_T RI_R, RI_T, true },
        { "1" KEYCAP, "1", true },
    };
    for (uint32_t scale = 120; scale <= 240; scale += 120) {
        test_font_override = (wui_tk_grid_font){ .size_pt = 20, .scale_120 = scale };
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
            struct shot cluster = shot(cases[i].cluster, 3), base = shot(cases[i].base, 3);
            struct span at = cells(&cluster, 0, 2);
            assert(has_ink(&cluster, at));
            assert(has_color(&cluster, at) == cases[i].color);
            assert(!same_cells(&cluster, at, &base, at));
            shot_free(&cluster);
            shot_free(&base);
        }
    }
    test_font_override = (wui_tk_grid_font){0};
}

/* The letters of an Arabic word join, so they differ from single letters. */
static void script_shaping_test(void)
{
    static const char *const letters[] = { "\xd8\xb3", "\xd9\x84", "\xd8\xa7", "\xd9\x85" };
    struct shot word = shot("A\xd8\xb3\xd9\x84\xd8\xa7\xd9\x85"
                            "B", 8);
    assert(has_ink(&word, cells(&word, 0, 1)) && has_ink(&word, cells(&word, 5, 1)));
    bool joined = false;
    for (int i = 0; i < 4; i++) {
        struct shot letter = shot(letters[i], 8);
        assert(has_ink(&letter, cells(&letter, 0, 1)));
        joined |= !same_cells(&word, cells(&word, i + 1, 1), &letter, cells(&letter, 0, 1));
        shot_free(&letter);
    }
    assert(joined);
    shot_free(&word);
}

static void antialias_test(void)
{
    static const char *const texts[] = { "S", ("F" COMB_ACUTE), ("F" COMB_ACUTE "\xcc\x82\xcc\x83") };
    static const wui_tk_font_aa_mode modes[] = {
        WUI_TK_FONT_AA_GRAYSCALE, WUI_TK_FONT_AA_MONO, WUI_TK_FONT_AA_GRAYSCALE,
    };
    for (size_t m = 0; m < sizeof(modes) / sizeof(modes[0]); m++) {
        apply_settings(FAMILY, modes[m]);
        for (size_t i = 0; i < sizeof(texts) / sizeof(texts[0]); i++) {
            struct shot s = shot(texts[i], 2);
            struct span at = cells(&s, 0, 2);
            assert(has_ink(&s, at));
            assert(has_partial_coverage(&s, at) == (modes[m] != WUI_TK_FONT_AA_MONO));
            shot_free(&s);
        }
    }
}

/* Render workers draw the same pixels as the calling thread, and a renderer
 * leaves no font state behind on threads that end with it. */
static void workers_test(void)
{
    const char *text = "F" COMB_ACUTE "Ag" CJK GRIN;
    struct shot want = shot(text, 10);
    for (int pass = 0; pass < 4; pass++) {
        wui_tk_renderer *r = wui_tk_renderer_create(&(wui_tk_renderer_desc){
            .disable_gpu = true, .cpu_threads = 3, .fonts = test_fonts(),
        });
        assert(r);
        for (int frame = 0; frame < 3; frame++) {
            struct shot got = shot_with(r, text, 10);
            tcheck_same("a renderer with workers", got.px, want.px,
                        (wui_tk_vec2i){ .x = want.width, .y = want.height });
            shot_free(&got);
        }
        wui_tk_renderer_destroy(r);
    }
    shot_free(&want);
}

static void family_list_test(void)
{
    wui_tk_font_family_list *list = NULL;
    assert(wui_tk_font_new_family_list(test_fonts(), &list) == WUI_TK_OK);
    assert(list && list->count > 0);
    bool found = false;
    for (size_t i = 0; i < list->count; i++) {
        assert(list->names[i] && list->names[i][0]);
        assert(!i || strcmp(list->names[i - 1], list->names[i]) != 0);
        found |= !strcmp(list->names[i], FAMILY);
    }
    assert(found);
    wui_tk_font_done_family_list(list);
}

int main(void)
{
    test_fonts_attach();
    apply_settings(FAMILY, WUI_TK_FONT_AA_GRAYSCALE);

    metrics_test();
    glyphs_test();
    orientation_test();
    family_change_test();
    clusters_test();
    script_shaping_test();
    antialias_test();
    workers_test();
    family_list_test();

    test_frame_helpers_fini();
    test_fonts_fini();
    puts("PASS: native font backend");
    return 0;
}
