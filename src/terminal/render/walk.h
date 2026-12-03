#ifndef RENDER_FRAME_WALK_H
#define RENDER_FRAME_WALK_H

/*
 * The terminal row adapter for the cell-grid renderer. It resolves each cell
 * of a logical row to the final values that a rasterizer draws: colors,
 * glyph text, decorations, and cursor. All terminal cell policy is here.
 * The shaping, the blank-run batching, and the glyph fetching happen in
 * wui_tk on top of these rows.
 */

#include <stdbool.h>
#include <stdint.h>

#include <wui_tk/grid.h>

/*
 * Fills out_cells[i] with the resolved cell of column c0 + i of logical row
 * `row` of `source`, a struct terminal_frame. [c0, c1) lies within the row:
 * a single-width row has frame->cols columns, and a double-width or
 * double-height row has max(1, frame->cols / 2) of them.
 *
 * - The output for a column does not depend on c0 and c1. A row outside the
 *   snapshot gives blank cells in the default colors, after reverse video.
 * - A cell with the conceal attribute, or with the blink attribute and a
 *   false frame->blink_on, carries WUI_TK_CELL_BLANK and keeps its
 *   underlying code point and style, so shaping keeps its context.
 * - A wide glyph occupies a WUI_TK_CELL_WIDE head followed by a
 *   WUI_TK_CELL_WIDE_TAIL. The tail carries the head's text and style and
 *   its own resolved colors.
 * - LINK with no underline kind sets the SINGLE kind.
 * - An underline uses the SGR 58 color of its column when the snapshot has
 *   one. Then WUI_TK_CELL_UL_COLOR is set and `ul` holds the resolved
 *   color.
 * - WUI_TK_CELL_FAINT is set only on a cell that has a glyph or a
 *   decoration.
 * - WUI_TK_CELL_SHAPE_BREAK marks the columns where the source foreground
 *   or background changes between adjacent shapeable cells, so wui_tk
 *   shapes across a color change only when the source colors are equal.
 * - The cursor exists when frame->cursor_y == row and
 *   0 <= frame->cursor_x < cols. The cells that it covers are the cell at
 *   cursor_x, plus the other half when that cell is half of a two-column
 *   glyph. A block cursor changes the colors of each covered cell.
 *   CURSOR_UNDERLINE goes on each covered cell. CURSOR_BAR goes only on the
 *   left covered cell.
 * - Reverse video, the selection, and the cursor apply in this order.
 *
 * Threads: any paint worker thread. read_row takes no font lock; grapheme
 * interning runs inside wui_tk.
 */
void term_read_row(const void *source, wui_tk_font_session *fonts, int32_t row,
                   int32_t c0, int32_t c1, wui_tk_grid_cell *out_cells);

#endif
