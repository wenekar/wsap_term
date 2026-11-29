#include "render/cpu/pair_lut.h"

#include <stddef.h>
#include <wui_tk/render.h>

_Static_assert(PAIR_LUT_SLOTS == WUI_TK_PAIR_LUT_SLOTS,
               "pair_lut slot count must match wui_tk_pair_lut");
_Static_assert(sizeof(struct subpx_lut) == sizeof(wui_tk_subpx_lut) &&
                   offsetof(struct subpx_lut, g) == offsetof(wui_tk_subpx_lut, g) &&
                   offsetof(struct subpx_lut, b) == offsetof(wui_tk_subpx_lut, b),
               "subpx_lut layout must match wui_tk_subpx_lut");
_Static_assert(sizeof(struct pair_lut_tag) == sizeof(wui_tk_pair_lut_tag) &&
                   offsetof(struct pair_lut_tag, bg) == offsetof(wui_tk_pair_lut_tag, bg) &&
                   offsetof(struct pair_lut_tag, faint) == offsetof(wui_tk_pair_lut_tag, faint) &&
                   offsetof(struct pair_lut_tag, used) == offsetof(wui_tk_pair_lut_tag, used),
               "pair_lut_tag layout must match wui_tk_pair_lut_tag");
_Static_assert(offsetof(struct pair_lut, alpha) == offsetof(wui_tk_pair_lut, alpha) &&
                   offsetof(struct pair_lut, subpx) == offsetof(wui_tk_pair_lut, subpx) &&
                   offsetof(struct pair_lut, alpha_tags) == offsetof(wui_tk_pair_lut, alpha_tags) &&
                   offsetof(struct pair_lut, alpha_pending) == offsetof(wui_tk_pair_lut, alpha_pending) &&
                   offsetof(struct pair_lut, subpx_tags) == offsetof(wui_tk_pair_lut, subpx_tags) &&
                   offsetof(struct pair_lut, subpx_pending) == offsetof(wui_tk_pair_lut, subpx_pending),
               "pair_lut layout must match wui_tk_pair_lut");

const uint32_t *pair_lut_alpha(struct pair_lut *c, uint32_t fg, uint32_t bg, bool faint)
{
    return wui_tk_pair_lut_alpha((wui_tk_pair_lut *)c, fg, bg, faint);
}

const struct subpx_lut *pair_lut_subpx(struct pair_lut *c, uint32_t fg, uint32_t bg, bool faint)
{
    return (const struct subpx_lut *)wui_tk_pair_lut_subpx(
        (wui_tk_pair_lut *)c, fg, bg, faint);
}

void pair_lut_destroy(struct pair_lut *c)
{
    wui_tk_pair_lut_destroy((wui_tk_pair_lut *)c);
}
