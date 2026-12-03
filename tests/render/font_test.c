#define _GNU_SOURCE
/*
 * Tests of the terminal cell policy that reaches the renderer: presentation
 * selection, cluster handling, wide cells, decorations, the row policy, and
 * the pixel behavior of the public grid rendering.
 *
 * The wui_tk font internals (glyph rasters, caches, shaping windows, and
 * descriptors) are covered by the toolkit's own tests. These tests read the
 * resolved cells of the row adapter and the pixels of render_draw().
 */
#include "helpers/render_draw.h"
#include "helpers/render_frame_helpers.h"

#include <wui_tk/grid.h>
#include <wui_tk/unicode.h>
#include "terminal/render/walk.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ZWJ          "\xe2\x80\x8d"
#define VS15         "\xef\xb8\x8e"
#define VS16         "\xef\xb8\x8f"
#define TONE_DARK    "\xf0\x9f\x8f\xbf"
#define THUMBSUP     "\xf0\x9f\x91\x8d"
#define RI_T         "\xf0\x9f\x87\xb9"
#define RI_R         "\xf0\x9f\x87\xb7"
#define RI_D         "\xf0\x9f\x87\xa9"
#define RI_E         "\xf0\x9f\x87\xaa"
#define KEYCAP       "\xe2\x83\xa3"
#define BLACK_FLAG   "\xf0\x9f\x8f\xb4"
#define TAG_G        "\xf3\xa0\x81\xa7"
#define TAG_B        "\xf3\xa0\x81\xa2"
#define TAG_E        "\xf3\xa0\x81\xa5"
#define TAG_N        "\xf3\xa0\x81\xae"
#define TAG_END      "\xf3\xa0\x81\xbf"
#define TAG_T        "\xf3\xa0\x81\xb4"
#define ENGLAND      BLACK_FLAG TAG_G TAG_B TAG_E TAG_N TAG_G TAG_END
#define COMB_ACUTE   "\xcc\x81"
#define WIDE_EXCLAM  "\xef\xbc\x81"

#define MAX_COLUMNS 24

#define CELL_W (test_font_metrics(test_font()).cell_w)
#define CELL_H (test_font_metrics(test_font()).cell_h)

static int checks, failures;

static void check(const char *what, bool ok)
{
    checks++;
    if (!ok) {
        printf("FAIL  %s\n", what);
        failures++;
    }
}

/* ---- The resolved cells of one row ------------------------------------- */

/* The adapter cells of logical row 0, one entry per column. */
static void read_row0(const struct terminal_frame *f, wui_tk_grid_cell *cells, int cols)
{
    memset(cells, 0xAA, (size_t)cols * sizeof(*cells));
    term_read_row(f, test_fonts(), 0, 0, cols, cells);
}

static void test_presentation(void)
{
    struct tterm tt;
    wui_tk_grid_cell cells[MAX_COLUMNS];

    tterm_open(&tt, MAX_COLUMNS, 2);
    tterm_feed(&tt, THUMBSUP);
    read_row0(tterm_frame(&tt, false), cells, MAX_COLUMNS);
    check("a default-emoji codepoint takes two columns",
          cells[0].flags & WUI_TK_CELL_WIDE && cells[1].flags & WUI_TK_CELL_WIDE_TAIL);
    check("a default-emoji codepoint marks the wide style",
          (cells[0].style & WUI_TK_CELL_STYLE_WIDE) != 0);

    tterm_feed(&tt, "\033[H\033[2K\xc2\xa9" VS16);
    read_row0(tterm_frame(&tt, false), cells, MAX_COLUMNS);
    check("VS16 widens a text-default character to two columns",
          cells[0].flags & WUI_TK_CELL_WIDE && cells[1].flags & WUI_TK_CELL_WIDE_TAIL);
    check("VS16 marks the wide style",
          (cells[0].style & WUI_TK_CELL_STYLE_WIDE) != 0);

    tterm_feed(&tt, "\033[H\033[2K\xe2\x98\xba" VS15);
    read_row0(tterm_frame(&tt, false), cells, MAX_COLUMNS);
    check("VS15 keeps a single column with the text style",
          !(cells[0].flags & (WUI_TK_CELL_WIDE | WUI_TK_CELL_WIDE_TAIL)) &&
          (cells[0].style & WUI_TK_CELL_STYLE_TEXT) != 0);

    tterm_feed(&tt, "\033[H\033[2KA");
    read_row0(tterm_frame(&tt, false), cells, MAX_COLUMNS);
    check("ASCII stays plain in one column",
          !(cells[0].flags & (WUI_TK_CELL_WIDE | WUI_TK_CELL_WIDE_TAIL)) &&
          cells[0].style == 0 && cells[0].text == 'A');

    tterm_feed(&tt, "\033[H\033[2KA" ZWJ "B");
    read_row0(tterm_frame(&tt, false), cells, MAX_COLUMNS);
    check("a ZWJ cluster takes one column",
          !(cells[0].flags & (WUI_TK_CELL_WIDE | WUI_TK_CELL_WIDE_TAIL)) &&
          cells[1].text == 'B');
    check("a ZWJ cluster leaves a grapheme handle",
          cells[0].text >= WUI_TK_GRAPHEME_HANDLE_BASE);

    tterm_feed(&tt, "\033[H\033[2K" THUMBSUP TONE_DARK);
    read_row0(tterm_frame(&tt, false), cells, MAX_COLUMNS);
    check("a skin-tone modifier consumes no column",
          cells[0].flags & WUI_TK_CELL_WIDE && cells[1].flags & WUI_TK_CELL_WIDE_TAIL);
    check("a toned emoji leaves a grapheme handle",
          cells[0].text >= WUI_TK_GRAPHEME_HANDLE_BASE);

    tterm_feed(&tt, "\033[H\033[2K" ENGLAND);
    read_row0(tterm_frame(&tt, false), cells, MAX_COLUMNS);
    check("tag characters consume no columns",
          cells[0].flags & WUI_TK_CELL_WIDE && cells[1].flags & WUI_TK_CELL_WIDE_TAIL);

    tterm_feed(&tt, "\033[H\033[2Ke" COMB_ACUTE);
    read_row0(tterm_frame(&tt, false), cells, MAX_COLUMNS);
    check("combining marks consume no column",
          !(cells[0].flags & (WUI_TK_CELL_WIDE | WUI_TK_CELL_WIDE_TAIL)) &&
          !(cells[1].flags & (WUI_TK_CELL_WIDE | WUI_TK_CELL_WIDE_TAIL)));

    tterm_feed(&tt, "\033[H\033[2K1" VS16 KEYCAP);
    read_row0(tterm_frame(&tt, false), cells, MAX_COLUMNS);
    check("a keycap sequence occupies two columns",
          cells[0].flags & WUI_TK_CELL_WIDE && cells[1].flags & WUI_TK_CELL_WIDE_TAIL);

    tterm_feed(&tt, "\033[H\033[2K" RI_T RI_R);
    read_row0(tterm_frame(&tt, false), cells, MAX_COLUMNS);
    check("a regional-indicator pair spans two columns",
          cells[0].flags & WUI_TK_CELL_WIDE && cells[1].flags & WUI_TK_CELL_WIDE_TAIL);
    tterm_feed(&tt, "\033[H\033[2K" RI_T);
    read_row0(tterm_frame(&tt, false), cells, MAX_COLUMNS);
    check("an unpaired regional indicator takes one column",
          !(cells[0].flags & (WUI_TK_CELL_WIDE | WUI_TK_CELL_WIDE_TAIL)));
    tterm_close(&tt);
}

static void test_wide_tail(void)
{
    struct tterm tt;
    wui_tk_grid_cell cells[MAX_COLUMNS];

    tterm_open(&tt, MAX_COLUMNS, 2);
    /* The tail keeps the head's text and style and resolves its own colors. */
    tterm_feed(&tt, "\033[38;5;196m" WIDE_EXCLAM "\033[38;5;46m ");
    read_row0(tterm_frame(&tt, false), cells, MAX_COLUMNS);
    check("a tail carries the head's text and style",
          cells[0].flags & WUI_TK_CELL_WIDE && cells[1].flags & WUI_TK_CELL_WIDE_TAIL &&
          cells[1].text == cells[0].text && cells[1].style == cells[0].style);
    check("a tail resolves its colors at its own column",
          cells[1].fg == cells[0].fg && cells[1].bg == cells[0].bg);
    tterm_close(&tt);
}

static void test_shape_breaks(void)
{
    struct tterm tt;
    wui_tk_grid_cell cells[MAX_COLUMNS];

    tterm_open(&tt, MAX_COLUMNS, 2);
    tterm_feed(&tt, "ab");
    read_row0(tterm_frame(&tt, false), cells, MAX_COLUMNS);
    check("cells of one source color carry no shape break",
          !(cells[0].flags & WUI_TK_CELL_SHAPE_BREAK) &&
          !(cells[1].flags & WUI_TK_CELL_SHAPE_BREAK));

    tterm_feed(&tt, "\033[H\033[2K\033[38;5;196ma\033[38;5;46mb");
    read_row0(tterm_frame(&tt, false), cells, MAX_COLUMNS);
    check("a source color change breaks the segment before its cell",
          !(cells[0].flags & WUI_TK_CELL_SHAPE_BREAK) &&
          (cells[1].flags & WUI_TK_CELL_SHAPE_BREAK));

    tterm_feed(&tt, "\033[H\033[2K\033[48;5;17ma\033[48;5;18mb");
    read_row0(tterm_frame(&tt, false), cells, MAX_COLUMNS);
    check("a background change breaks the segment too",
          cells[1].flags & WUI_TK_CELL_SHAPE_BREAK);

    tterm_feed(&tt, "\033[H\033[2K\033[1ma\033[22mb");
    read_row0(tterm_frame(&tt, false), cells, MAX_COLUMNS);
    check("a bold change splits the segment in wui_tk, not in the adapter",
          !(cells[0].flags & WUI_TK_CELL_SHAPE_BREAK) &&
          !(cells[1].flags & WUI_TK_CELL_SHAPE_BREAK));
    tterm_close(&tt);
}

static void test_hidden_cells(void)
{
    struct tterm tt;
    wui_tk_grid_cell cells[MAX_COLUMNS];

    tterm_open(&tt, MAX_COLUMNS, 2);
    tterm_feed(&tt, "\033[8mxy");
    read_row0(tterm_frame(&tt, false), cells, MAX_COLUMNS);
    check("a concealed cell is blank and keeps its text",
          (cells[0].flags & WUI_TK_CELL_BLANK) && cells[0].text == 'x' &&
          (cells[1].flags & WUI_TK_CELL_BLANK) && cells[1].text == 'y');

    /* A concealed cell with a decoration keeps only the blank mark. */
    tterm_feed(&tt, "\033[H\033[2K\033[8;4mx");
    read_row0(tterm_frame(&tt, false), cells, MAX_COLUMNS);
    check("a concealed cell drops its decoration",
          (cells[0].flags & WUI_TK_CELL_BLANK) &&
          !(cells[0].flags & WUI_TK_CELL_UNDERLINE_MASK));
    tterm_close(&tt);
}

static void test_decorations(void)
{
    struct tterm tt;
    wui_tk_grid_cell cells[MAX_COLUMNS];

    tterm_open(&tt, MAX_COLUMNS, 2);
    tterm_feed(&tt, "\033[4:3m\033[9m\033[53mA");
    read_row0(tterm_frame(&tt, false), cells, MAX_COLUMNS);
    check("SGR 4:3 sets the curly underline",
          wui_tk_grid_cell_underline(cells[0].flags) == WUI_TK_UNDERLINE_CURLY);
    check("strike and overline carry their flags",
          (cells[0].flags & WUI_TK_CELL_STRIKE) && (cells[0].flags & WUI_TK_CELL_OVERLINE));

    tterm_feed(&tt, "\033[H\033[2K\033[4;58;5;196mA");
    read_row0(tterm_frame(&tt, false), cells, MAX_COLUMNS);
    check("SGR 58 gives the underline its own color",
          (cells[0].flags & WUI_TK_CELL_UL_COLOR) && cells[0].ul != 0);

    tterm_feed(&tt, "\033[H\033[2K\033]8;;https://example.com\033\\a\033]8;;\033\\");
    read_row0(tterm_frame(&tt, false), cells, MAX_COLUMNS);
    check("a link sets the LINK flag and the single underline",
          (cells[0].flags & WUI_TK_CELL_LINK) &&
          wui_tk_grid_cell_underline(cells[0].flags) == WUI_TK_UNDERLINE_SINGLE);

    tterm_feed(&tt, "\033[H\033[2K \033[2m ");
    read_row0(tterm_frame(&tt, false), cells, MAX_COLUMNS);
    check("a faint space with no decoration is not faint",
          !(cells[0].flags & WUI_TK_CELL_FAINT));
    check("a faint space keeps its blank mark", cells[0].flags & WUI_TK_CELL_BLANK);
    tterm_close(&tt);
}

static void test_row_policy(void)
{
    struct tterm tt;
    wui_tk_grid_cell cells[MAX_COLUMNS];

    tterm_open(&tt, MAX_COLUMNS, 2);
    tterm_feed(&tt, "\033[?25labcdef");
    uint32_t fg = 0, bg = 0;
    const struct terminal_frame *f = tterm_frame(&tt, false);
    fg = f->default_fg;
    bg = f->default_bg;
    tt_select(tt.t, 1, 0, 3, 0);
    read_row0(tterm_frame(&tt, false), cells, MAX_COLUMNS);
    check("the selection recolors its cells",
          cells[1].fg == TERMINAL_FRAME_SELECTION_FG &&
          cells[1].bg == TERMINAL_FRAME_SELECTION_BG);
    check("the selection leaves the other cells alone",
          cells[4].fg == fg && cells[4].bg == bg);

    /* Reverse video comes from the terminal state, so the frame picks it up. */
    tterm_feed(&tt, "\033[?5h");
    read_row0(tterm_frame(&tt, false), cells, MAX_COLUMNS);
    check("reverse video swaps the colors of a plain cell",
          cells[5].fg == bg && cells[5].bg == fg);
    tterm_feed(&tt, "\033[?5l");

    /* A block cursor swaps in the cursor color and sets no mark flags. */
    tterm_feed(&tt, "\033[?25h\033[2Kabc\033[H");
    f = tterm_frame(&tt, true);
    read_row0(f, cells, MAX_COLUMNS);
    check("a block cursor recolors its cell",
          cells[0].bg == f->cursor_color &&
          !(cells[0].flags & (WUI_TK_CELL_CURSOR_BAR | WUI_TK_CELL_CURSOR_UNDERLINE)));

    tterm_feed(&tt, "\033[6 q\033[2Kabc\033[1;2H");
    read_row0(tterm_frame(&tt, true), cells, MAX_COLUMNS);
    check("a bar cursor marks only its first cell",
          (cells[1].flags & WUI_TK_CELL_CURSOR_BAR) &&
          !(cells[0].flags & (WUI_TK_CELL_CURSOR_BAR | WUI_TK_CELL_CURSOR_UNDERLINE)) &&
          !(cells[2].flags & (WUI_TK_CELL_CURSOR_BAR | WUI_TK_CELL_CURSOR_UNDERLINE)));

    tterm_feed(&tt, "\033[4 q\033[2Kabc\033[1;2H");
    read_row0(tterm_frame(&tt, true), cells, MAX_COLUMNS);
    check("an underline cursor marks the cells it covers",
          (cells[1].flags & WUI_TK_CELL_CURSOR_UNDERLINE) &&
          !(cells[0].flags & WUI_TK_CELL_CURSOR_UNDERLINE) &&
          !(cells[2].flags & WUI_TK_CELL_CURSOR_UNDERLINE));

    /* The cursor spans both halves of a wide glyph. */
    tterm_feed(&tt, "\033[4 q\033[H\033[2K" THUMBSUP "\033[H");
    read_row0(tterm_frame(&tt, true), cells, MAX_COLUMNS);
    check("a cursor on a wide glyph marks head and tail",
          (cells[0].flags & WUI_TK_CELL_CURSOR_UNDERLINE) &&
          (cells[1].flags & WUI_TK_CELL_CURSOR_UNDERLINE));
    tterm_close(&tt);
}

/* ---- Pixels ------------------------------------------------------------- */

/* The pixels of the first `cols` cells of row 0, drawn fresh. */
static uint32_t *paint_row0(struct tterm *tt, int cols)
{
    int w = cols * CELL_W, h = CELL_H;
    uint32_t *px = malloc((size_t)w * (size_t)h * sizeof(*px));
    assert(px);
    const struct terminal_frame *f = tterm_frame(tt, false);
    wui_tk_vec2i size = { .x = w, .y = h };
    struct render_frame fr = tframe(f, test_font(), size);
    tdraw_fresh(test_oracle(), px, size, &fr);
    return px;
}

static bool cells_equal(const uint32_t *a, int a_col, const uint32_t *b, int b_col,
                        int cols)
{
    int w = cols * CELL_W, h = CELL_H;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < CELL_W; x++)
            if (a[(size_t)y * w + a_col * CELL_W + x] != b[(size_t)y * w + b_col * CELL_W + x])
                return false;
    return true;
}

static bool row_differs(const uint32_t *a, const uint32_t *b, int cols, int from, int to)
{
    int w = cols * CELL_W, h = CELL_H;
    for (int y = 0; y < h; y++)
        for (int x = from * CELL_W; x < to * CELL_W; x++)
            if (a[(size_t)y * w + x] != b[(size_t)y * w + x])
                return true;
    return false;
}

static void test_pixels(void)
{
    /* A concealed glyph paints only its background. */
    struct tterm shown, hidden, blank;
    tterm_open(&shown, 8, 2);
    tterm_open(&hidden, 8, 2);
    tterm_open(&blank, 8, 2);
    tterm_feed(&shown, "A");
    tterm_feed(&hidden, "\033[8mA");
    uint32_t *a = paint_row0(&shown, 8);
    uint32_t *b = paint_row0(&hidden, 8);
    uint32_t *e = paint_row0(&blank, 8);
    check("a concealed cell paints like a blank cell", !row_differs(b, e, 8, 0, 1));
    check("a visible neighbour paints", row_differs(a, e, 8, 0, 1));
    free(a);
    free(b);
    free(e);
    tterm_close(&shown);
    tterm_close(&hidden);
    tterm_close(&blank);

    /* A source color change between adjacent cells splits the shaping
     * segment: the second cell of a color split equals a standalone glyph. */
    struct tterm split, single;
    tterm_open(&split, 8, 2);
    tterm_open(&single, 8, 2);
    tterm_feed(&split, "\033[38;5;196m-\033[38;5;46m>");
    tterm_feed(&single, "\033[38;5;46m>");
    uint32_t *ps = paint_row0(&split, 8);
    uint32_t *po = paint_row0(&single, 8);
    check("a color change between - and > keeps the cells apart",
          cells_equal(ps, 1, po, 0, 8));
    free(ps);
    free(po);
    tterm_close(&split);
    tterm_close(&single);
}

int main(void)
{
    wui_tk_srgb_build_luts();
    test_fonts_attach();
    test_font_apply(WUI_TK_FONT_AA_GRAYSCALE);

    test_presentation();
    test_wide_tail();
    test_shape_breaks();
    test_hidden_cells();
    test_decorations();
    test_row_policy();
    test_pixels();

    test_frame_helpers_fini();
    wui_tk_grid_thread_scratch_release();
    test_fonts_fini();
    if (failures) {
        printf("font_test: %d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("PASS: terminal cell policy and pixels\n");
    return 0;
}
