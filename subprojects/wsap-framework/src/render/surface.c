#include "render/surface.h"

#include <stddef.h>
#include <stdlib.h>

#include <wui_tk/grid.h>

#include "render/gpu/gpu.h"

_Static_assert(sizeof(struct plan_span) == sizeof(wui_tk_plan_span) &&
               offsetof(struct plan_span, x0) == offsetof(wui_tk_plan_span, x0) &&
               offsetof(struct plan_span, x1) == offsetof(wui_tk_plan_span, x1),
               "plan_span must match wui_tk_plan_span layout");

static wui_tk_grid_surface_key surface_key_to_wui(const struct render_surface_key *k)
{
    return (wui_tk_grid_surface_key){
        .canvas = vector2i_to_wui(k->canvas),
        .grid = rect2i_to_wui(k->grid),
        .cells = vector2i_to_wui(k->cells),
        .cell = vector2i_to_wui(k->cell),
        .font_version = k->font_version,
        .palette_gen = k->palette_gen,
        .default_fg = k->default_fg,
        .default_bg = k->default_bg,
        .cursor_color = k->cursor_color,
        .selection_fg = k->selection_fg,
        .selection_bg = k->selection_bg,
        .base = k->base,
        .reverse_video = k->reverse_video,
        .blink_on = k->blink_on,
    };
}

static wui_tk_grid_surface surface_to_wui(const struct render_surface *s)
{
    return (wui_tk_grid_surface){
        .key = surface_key_to_wui(&s->key),
        .keys = s->keys,
        .ui = (wui_tk_plan_span *)s->ui,
        .reach = s->reach,
        .gpu = s->gpu,
        .ui_font_version = s->ui_font_version,
        .rows = s->rows,
        .cap = s->cap,
        .valid = s->valid,
    };
}

static void surface_from_wui(struct render_surface *s, const wui_tk_grid_surface *ws)
{
    s->keys = ws->keys;
    s->ui = (struct plan_span *)ws->ui;
    s->reach = ws->reach;
    s->rows = ws->rows;
    s->cap = ws->cap;
    s->valid = ws->valid;
}

bool render_surface_key_eq(const struct render_surface_key *a,
                           const struct render_surface_key *b)
{
    wui_tk_grid_surface_key wa = surface_key_to_wui(a);
    wui_tk_grid_surface_key wb = surface_key_to_wui(b);
    return wui_tk_grid_surface_key_eq(&wa, &wb);
}

struct render_surface *render_surface_of(struct framebuffer_history *history)
{
    if (!history)
        return NULL;
    /* Data that another owner put there is not a surface. */
    if (history->data)
        return history->destroy == render_surface_destroy ? history->data : NULL;
    struct render_surface *s = calloc(1, sizeof(*s));
    if (!s)
        return NULL;
    history->data = s;
    history->destroy = render_surface_destroy;
    return s;
}

void render_surface_init(struct render_surface *s)
{
    if (s)
        *s = (struct render_surface){0};
}

void render_surface_release(struct render_surface *s)
{
    if (!s)
        return;
    render_gpu_surface_free(s->gpu);
    wui_tk_grid_surface ws = surface_to_wui(s);
    wui_tk_grid_surface_release(&ws);
    *s = (struct render_surface){0};
}

void render_surface_destroy(void *data)
{
    if (!data)
        return;
    render_surface_release(data);
    free(data);
}

bool render_surface_reserve(struct render_surface *s, int rows)
{
    if (!s || rows < 0)
        return false;
    wui_tk_grid_surface ws = surface_to_wui(s);
    bool ok = wui_tk_grid_surface_reserve(&ws, rows);
    surface_from_wui(s, &ws);
    return ok;
}

void render_surface_invalidate(struct render_surface *s)
{
    if (!s)
        return;
    wui_tk_grid_surface ws = surface_to_wui(s);
    wui_tk_grid_surface_invalidate(&ws);
    s->valid = ws.valid;
}

void render_surface_commit(struct render_surface *s, const struct render_surface_key *key,
                           int rows, const uint64_t *keys, const struct plan_span *ui,
                           const uint16_t *reach)
{
    if (!s)
        return;
    wui_tk_grid_surface ws = surface_to_wui(s);
    if (!key) {
        wui_tk_grid_surface_commit(&ws, NULL, rows, keys,
                                   (const wui_tk_plan_span *)ui, reach);
        surface_from_wui(s, &ws);
        return;
    }
    wui_tk_grid_surface_key wk = surface_key_to_wui(key);
    wui_tk_grid_surface_commit(&ws, &wk, rows, keys,
                               (const wui_tk_plan_span *)ui, reach);
    surface_from_wui(s, &ws);
    if (ws.valid)
        s->key = *key;
}
