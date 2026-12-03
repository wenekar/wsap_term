#ifndef RENDER_TERM_FRAME_H
#define RENDER_TERM_FRAME_H

/*
 * The terminal grid of one frame: a snapshot and the values that render
 * reads from it. The frame has no position: the grid position is
 * render_grid.rect, and the renderer finds scrolled content through the row
 * keys. The app sets selection_fg and selection_bg; zero means the built-in
 * colors below.
 */

#include <stdbool.h>
#include <stdint.h>

#include <wui_tk/font.h>
#include <wsap_vtcore/wsap_vtcore.h>

/* The built-in selection colors. */
#define TERMINAL_FRAME_SELECTION_FG 0xFFFFFFFFu
#define TERMINAL_FRAME_SELECTION_BG 0xFF585B70u

/*
 * - `source` NULL means: no grid. terminal_frame_valid() is then false.
 * - `palette_gen` is the palette version of the snapshot view.
 * - `cursor_y` < 0 means: draw no cursor. terminal_frame_init() sets -1
 *   when the cursor is hidden or invisible.
 * - `cursor_style` is an enum wsap_vtcore_cursor_style value.
 * - `has_selection` is true when some row has a selection span. It lets
 *   rows skip the selection lookup.
 * - `blink_on` is the text blink phase. A false value hides cells with the
 *   blink attribute. The app sets it from its clock.
 */
struct terminal_frame {
    const struct wsap_vtcore_snapshot *source;
    uint64_t palette_gen;
    int cols, rows;
    uint32_t default_fg, default_bg;
    uint32_t cursor_color;
    int cursor_x, cursor_y;
    int cursor_style;
    uint32_t selection_fg, selection_bg;
    bool reverse_video;
    bool has_selection;
    bool blink_on;
};

_Static_assert(sizeof(struct terminal_frame) == 64,
               "terminal_frame must fit in exactly one 64-byte cache line");

/*
 * Fills `frame` from `snap`: the grid size, the palette values, reverse
 * video, the row selection flag, and the cursor. The frame is invalid when
 * `snap` is NULL or has an empty size.
 */
void terminal_frame_init(struct terminal_frame *frame, const struct wsap_vtcore_snapshot *snap,
                         bool cursor_visible);
bool terminal_frame_valid(const struct terminal_frame *frame);

/* The cells of one row, or NULL when the row is outside the snapshot. */
const struct wsap_vtcore_cell *terminal_frame_row(const struct terminal_frame *frame, int row);
/* The content key of one row. It is 0 when the row is outside the snapshot. */
uint64_t terminal_frame_row_key(const struct terminal_frame *frame, int row);
/* The line size of one row. An invalid row gives WSAP_VTCORE_LINE_SINGLE. */
enum wsap_vtcore_line_size terminal_frame_row_size(const struct terminal_frame *frame, int row);
/*
 * The selected columns of one row as a half-open span [begin, end),
 * clipped to the columns that the row draws. An empty span means that the
 * row has no selection.
 */
struct wsap_vtcore_span terminal_frame_row_selection(const struct terminal_frame *frame, int row);
/*
 * Converts cell text to paint text: a code point, or a grapheme handle that
 * wui_tk_grid_intern_grapheme() minted for a cluster. A single-code-point
 * cluster keeps its scalar. A cluster that the snapshot cannot expand gives
 * ' ', and one whose interning fails gives U+FFFD. Thread safe. The intern
 * table takes a lock.
 */
uint32_t terminal_frame_glyph(const struct terminal_frame *frame,
                              wui_tk_font_session *fonts, uint32_t text);

static inline uint32_t terminal_frame_selection_fg(const struct terminal_frame *frame)
{
    return frame->selection_fg ? frame->selection_fg : TERMINAL_FRAME_SELECTION_FG;
}

static inline uint32_t terminal_frame_selection_bg(const struct terminal_frame *frame)
{
    return frame->selection_bg ? frame->selection_bg : TERMINAL_FRAME_SELECTION_BG;
}

#endif
