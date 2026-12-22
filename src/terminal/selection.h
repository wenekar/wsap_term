#ifndef TERMINAL_SELECTION_H
#define TERMINAL_SELECTION_H
#include <wui_tk/geom.h>
#include <wui_tk/input.h>
#include <wsap_vtcore/wsap_vtcore.h>

struct text_selection {
    uint64_t time_ms;
    wui_tk_vec2i pointer;
    int clicks, x, y, view_offset;
    uint32_t double_click_ms;
    bool pressed;
    bool right_half;
};

void selection_handle_pointer(struct text_selection *s, struct wsap_vtcore *t, wui_tk_vec2i cell,
                       bool right_half, wui_tk_ptr_kind kind, uint64_t time_ms);

void selection_extend_to_pointer(const struct text_selection *s, struct wsap_vtcore *t);

/* Returns the number of lines that one autoscroll step moves a view of
 * `height` pixels while a selection drag holds the pointer at `y`, relative
 * to the top of the view. A positive count shows older lines, a negative
 * count shows newer lines, and 0 means that the pointer is inside the view.
 * The count grows by one for each cell height of distance, up to one page.
 * The first and the last pixel row count as outside, because the pointer
 * cannot leave a view that touches the edge of the screen. */
int selection_autoscroll_lines(int y, int height, int cell_height);
#endif
