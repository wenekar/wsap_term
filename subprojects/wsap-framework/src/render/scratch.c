#include "render/scratch.h"

#include <wui_tk/grid.h>

void render_thread_scratch_release(void)
{
    wui_tk_grid_thread_scratch_release();
}

uint32_t *render_thread_scratch(int words)
{
    return wui_tk_grid_thread_scratch(words);
}

bool render_thread_scratch_reserve(int words)
{
    return wui_tk_grid_thread_scratch_reserve(words);
}
