#include "paint/damage.h"

#include <string.h>

#include <wui_tk/damage.h>

_Static_assert(UI_DAMAGE_MAX_RECTS == WUI_TK_DAMAGE_MAX_RECTS,
               "ui_damage capacity must match wui_tk_damage");

static void damage_to_wui(const struct ui_damage *d, wui_tk_damage *out)
{
    wui_tk_damage_reset(out);
    if (!d)
        return;
    out->flags = d->all ? WUI_TK_DAMAGE_ALL : WUI_TK_DAMAGE_NONE;
    int n = d->n;
    if (n > UI_DAMAGE_MAX_RECTS)
        n = UI_DAMAGE_MAX_RECTS;
    out->count = n;
    for (int i = 0; i < n; i++)
        out->rects[i] = rect2i_to_wui(d->rects[i]);
}

static void damage_from_wui(struct ui_damage *d, const wui_tk_damage *in)
{
    d->all = wui_tk_damage_is_all(in);
    d->n = in->count;
    for (int i = 0; i < in->count; i++)
        d->rects[i] = rect2i_from_wui(in->rects[i]);
}

void ui_damage_add(struct ui_damage *d, struct rect2i r)
{
    if (!d || d->all || rect2i_is_empty(r) || d->n < 0)
        return;
    wui_tk_damage wd;
    damage_to_wui(d, &wd);
    wui_tk_damage_add(&wd, rect2i_to_wui(r));
    damage_from_wui(d, &wd);
}

struct rect2i ui_damage_bounds(const struct ui_damage *d)
{
    if (!d || d->n <= 0)
        return (struct rect2i){0};
    wui_tk_damage wd;
    damage_to_wui(d, &wd);
    return rect2i_from_wui(wui_tk_damage_bounds(&wd));
}
