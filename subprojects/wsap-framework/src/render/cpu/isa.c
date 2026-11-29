#include "render/cpu/isa.h"

#include <stdlib.h>
#include <string.h>

#include <wui_tk/render.h>

_Static_assert((int)RENDER_ISA_AUTO == (int)WUI_TK_ISA_AUTO &&
               (int)RENDER_ISA_SCALAR == (int)WUI_TK_ISA_SCALAR &&
               (int)RENDER_ISA_AVX2 == (int)WUI_TK_ISA_AVX2 &&
               (int)RENDER_ISA_AVX512 == (int)WUI_TK_ISA_AVX512 &&
               (int)RENDER_ISA_NEON == (int)WUI_TK_ISA_NEON,
               "render_isa enum values must match wui_tk_render_isa");

int render_isa_best(void)
{
    return wui_tk_render_isa_best();
}

static int env_level(void)
{
    const char *want = getenv("WSAP_RENDER_ISA");
    if (!want)
        return RENDER_ISA_AUTO;
    for (int i = RENDER_ISA_SCALAR; i <= RENDER_ISA_NEON; i++) {
        wui_tk_str name = wui_tk_render_isa_name(i);
        if (name.data && !strcmp(want, name.data))
            return i;
    }
    return RENDER_ISA_AUTO;
}

int render_isa_resolve(int requested)
{
    if (requested == RENDER_ISA_AUTO)
        requested = env_level();
    if (requested != RENDER_ISA_AUTO &&
        (requested < RENDER_ISA_SCALAR || requested > RENDER_ISA_NEON))
        return wui_tk_render_isa_best();
    return wui_tk_render_isa_resolve(requested);
}

const char *render_isa_name(int isa)
{
    if (isa < RENDER_ISA_AUTO || isa > RENDER_ISA_NEON)
        return "unknown";
    if (isa == RENDER_ISA_AUTO)
        return "auto";
    wui_tk_str name = wui_tk_render_isa_name(isa);
    return name.data ? name.data : "unknown";
}
