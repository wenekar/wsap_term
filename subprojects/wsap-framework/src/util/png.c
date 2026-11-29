#include "util/png.h"

#include <wui_tk/png.h>

bool png_write_xrgb(const char *path, const uint32_t *px,
                    struct vector2i size, int stride)
{
    return wui_tk_png_write_xrgb(
        path, px, (wui_tk_vec2i){ .x = size.x, .y = size.y }, stride);
}
