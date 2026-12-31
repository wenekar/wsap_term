#ifndef WSAP_TERM_PEN_H
#define WSAP_TERM_PEN_H

#include "wsap_vtcore.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define PEN_ATTR_BOLD     (1u << 0)
#define PEN_ATTR_FAINT    (1u << 1)
#define PEN_ATTR_ITALIC   (1u << 2)
#define PEN_ATTR_STRIKE   (1u << 3)
#define PEN_ATTR_OVERLINE (1u << 4)
#define PEN_ATTR_INVERSE  (1u << 5)
#define PEN_ATTR_BLINK    (1u << 6)
#define PEN_ATTR_CONCEAL  (1u << 7)

struct wsap_vtcore_pen {
    uint32_t fg;
    uint32_t bg;
    uint32_t ul;
    uint8_t underline;
    uint8_t attrs;
};

struct pen_attr {
    uint32_t fg;
    uint32_t bg;
    uint16_t flags;
    uint16_t link;
};

struct text_pen {
    uint32_t fg;
    uint32_t bg;
    uint32_t sl;
};

static inline uint32_t pen_sl(const struct pen_attr *p)
{
    uint32_t sl;
    memcpy(&sl, &p->flags, 4);
    return sl;
}

static inline struct text_pen text_pen_from_attr(const struct pen_attr *p)
{
    return (struct text_pen){ p->fg, p->bg, pen_sl(p) };
}

static inline void pen_set(struct pen_attr *p, uint32_t fg, uint32_t bg, uint32_t sl)
{
    p->fg = fg;
    p->bg = bg;
    memcpy(&p->flags, &sl, 4);
}

static inline void pen_set_text(struct pen_attr *p, struct text_pen pen)
{
    p->fg = pen.fg;
    p->bg = pen.bg;
    memcpy(&p->flags, &pen.sl, 4);
}

static inline struct pen_attr pen_attr_default(void)
{
    return (struct pen_attr){ .fg = WSAP_VTCORE_COLOR_FG, .bg = WSAP_VTCORE_COLOR_BG };
}

static inline bool pen_attr_is_default(const struct pen_attr *a)
{
    return a->fg == WSAP_VTCORE_COLOR_FG && a->bg == WSAP_VTCORE_COLOR_BG && a->flags == 0 && a->link == 0;
}

static inline bool pen_attr_equal(const struct pen_attr *a, const struct pen_attr *b)
{
    return a->fg == b->fg && a->bg == b->bg && a->flags == b->flags && a->link == b->link;
}

static inline uint32_t wsap_vtcore_rgb(int r, int g, int b)
{
    return wsap_vtcore_color_rgb((uint8_t)r, (uint8_t)g, (uint8_t)b);
}

static inline void pen_reset(struct wsap_vtcore_pen *p)
{
    p->fg = WSAP_VTCORE_COLOR_FG;
    p->bg = WSAP_VTCORE_COLOR_BG;
    p->ul = 0;
    p->underline = 0;
    p->attrs = 0;
}

/* Index immediately after params[i] and any colon-separated subparameters. */
static inline int sgr_group_end(int nparams, uint32_t subparams, int i)
{
    do i++; while (i < nparams && ((subparams >> i) & 1u));
    return i;
}

/* Parses an extended color after SGR 38, 48, or 58 at params[i] and returns
 * the index after the last parameter consumed. Matching xterm, an incomplete
 * or unrecognized color leaves the pen unchanged without reinterpreting its
 * parameters as separate SGR codes. */
static inline int sgr_extended_color(const int *params, int nparams, uint32_t subparams, int i,
                                     uint32_t *color, bool *assigned)
{
    int end = sgr_group_end(nparams, subparams, i);
    bool colon = end > i + 1;
    if (!colon && end < nparams) {
        /* "38;2:R:G:B": colon subparameters belong to the color type. */
        end = sgr_group_end(nparams, subparams, end);
        colon = end > i + 2;
    }
    int type = i + 1 < end ? params[i + 1] : 0;
    int need = type == 5 ? 1 : type == 2 ? 3 : 0;
    int first = i + 2;
    if (!colon)
        end = first + need < nparams ? first + need : nparams;
    else if (type == 2 && end - first > 3)
        first++; /* Skip the leading color space ID in ITU-T T.416 form. */
    *assigned = false;
    if (need && first + need <= end) {
        if (type == 2) {
            *color = wsap_vtcore_rgb(params[first], params[first + 1], params[first + 2]);
            *assigned = true;
        } else if ((unsigned)params[first] <= 255u) {
            *color = wsap_vtcore_color_index(params[first]);
            *assigned = true;
        }
    }
    return end;
}

enum wsap_vtcore_sgr_act {
    SGR_ACT_NOP = 0,
    SGR_ACT_RESET,
    SGR_ACT_ATTR,
    SGR_ACT_UL_STYLE,
    SGR_ACT_UL_VAL,
    SGR_ACT_FG_IDX,
    SGR_ACT_BG_IDX,
    SGR_ACT_FG_DEF,
    SGR_ACT_BG_DEF,
    SGR_ACT_UL_DEF,
    SGR_ACT_EXT_FG,
    SGR_ACT_EXT_BG,
    SGR_ACT_EXT_UL,
};

struct wsap_vtcore_sgr_entry {
    uint8_t act;
    uint8_t clr_mask;
    uint8_t set_mask;
    uint8_t val;
};

/* The table maps SGR codes 0 through 109 to actions. An unset entry or a code
 * above 109 does nothing, and a table keeps the hot loop free of a branch
 * ladder. */
static const struct wsap_vtcore_sgr_entry wsap_vtcore_sgr_actions[110] = {
    [0] = { SGR_ACT_RESET, 0, 0, 0 },
    [1] = { SGR_ACT_ATTR, 0, PEN_ATTR_BOLD, 0 },
    [2] = { SGR_ACT_ATTR, 0, PEN_ATTR_FAINT, 0 },
    [3] = { SGR_ACT_ATTR, 0, PEN_ATTR_ITALIC, 0 },
    [4] = { SGR_ACT_UL_STYLE, 0, 0, 1 },
    [5] = { SGR_ACT_ATTR, 0, PEN_ATTR_BLINK, 0 },
    [6] = { SGR_ACT_ATTR, 0, PEN_ATTR_BLINK, 0 },
    [7] = { SGR_ACT_ATTR, 0, PEN_ATTR_INVERSE, 0 },
    [8] = { SGR_ACT_ATTR, 0, PEN_ATTR_CONCEAL, 0 },
    [9] = { SGR_ACT_ATTR, 0, PEN_ATTR_STRIKE, 0 },
    [21] = { SGR_ACT_UL_VAL, 0, 0, 2 },
    [22] = { SGR_ACT_ATTR, PEN_ATTR_BOLD | PEN_ATTR_FAINT, 0, 0 },
    [23] = { SGR_ACT_ATTR, PEN_ATTR_ITALIC, 0, 0 },
    [24] = { SGR_ACT_UL_VAL, 0, 0, 0 },
    [25] = { SGR_ACT_ATTR, PEN_ATTR_BLINK, 0, 0 },
    [27] = { SGR_ACT_ATTR, PEN_ATTR_INVERSE, 0, 0 },
    [28] = { SGR_ACT_ATTR, PEN_ATTR_CONCEAL, 0, 0 },
    [29] = { SGR_ACT_ATTR, PEN_ATTR_STRIKE, 0, 0 },

    [30] = { SGR_ACT_FG_IDX, 0, 0, 0 },
    [31] = { SGR_ACT_FG_IDX, 0, 0, 1 },
    [32] = { SGR_ACT_FG_IDX, 0, 0, 2 },
    [33] = { SGR_ACT_FG_IDX, 0, 0, 3 },
    [34] = { SGR_ACT_FG_IDX, 0, 0, 4 },
    [35] = { SGR_ACT_FG_IDX, 0, 0, 5 },
    [36] = { SGR_ACT_FG_IDX, 0, 0, 6 },
    [37] = { SGR_ACT_FG_IDX, 0, 0, 7 },
    [38] = { SGR_ACT_EXT_FG, 0, 0, 0 },
    [39] = { SGR_ACT_FG_DEF, 0, 0, 0 },

    [40] = { SGR_ACT_BG_IDX, 0, 0, 0 },
    [41] = { SGR_ACT_BG_IDX, 0, 0, 1 },
    [42] = { SGR_ACT_BG_IDX, 0, 0, 2 },
    [43] = { SGR_ACT_BG_IDX, 0, 0, 3 },
    [44] = { SGR_ACT_BG_IDX, 0, 0, 4 },
    [45] = { SGR_ACT_BG_IDX, 0, 0, 5 },
    [46] = { SGR_ACT_BG_IDX, 0, 0, 6 },
    [47] = { SGR_ACT_BG_IDX, 0, 0, 7 },
    [48] = { SGR_ACT_EXT_BG, 0, 0, 0 },
    [49] = { SGR_ACT_BG_DEF, 0, 0, 0 },

    [53] = { SGR_ACT_ATTR, 0, PEN_ATTR_OVERLINE, 0 },
    [55] = { SGR_ACT_ATTR, PEN_ATTR_OVERLINE, 0, 0 },
    [58] = { SGR_ACT_EXT_UL, 0, 0, 0 },
    [59] = { SGR_ACT_UL_DEF, 0, 0, 0 },

    [90] = { SGR_ACT_FG_IDX, 0, 0, 8 },
    [91] = { SGR_ACT_FG_IDX, 0, 0, 9 },
    [92] = { SGR_ACT_FG_IDX, 0, 0, 10 },
    [93] = { SGR_ACT_FG_IDX, 0, 0, 11 },
    [94] = { SGR_ACT_FG_IDX, 0, 0, 12 },
    [95] = { SGR_ACT_FG_IDX, 0, 0, 13 },
    [96] = { SGR_ACT_FG_IDX, 0, 0, 14 },
    [97] = { SGR_ACT_FG_IDX, 0, 0, 15 },

    [100] = { SGR_ACT_BG_IDX, 0, 0, 8 },
    [101] = { SGR_ACT_BG_IDX, 0, 0, 9 },
    [102] = { SGR_ACT_BG_IDX, 0, 0, 10 },
    [103] = { SGR_ACT_BG_IDX, 0, 0, 11 },
    [104] = { SGR_ACT_BG_IDX, 0, 0, 12 },
    [105] = { SGR_ACT_BG_IDX, 0, 0, 13 },
    [106] = { SGR_ACT_BG_IDX, 0, 0, 14 },
    [107] = { SGR_ACT_BG_IDX, 0, 0, 15 },
};

static inline void sgr_apply(struct wsap_vtcore_pen *pen, const int *params, int nparams, uint32_t subparams)
{
    if (nparams == 0) {
        pen_reset(pen);
        return;
    }
    /* Colon subparameters belong to their leading code and are never treated
     * as standalone SGR codes. */
    for (int i = 0, next; i < nparams; i = next) {
        int p = params[i];
        next = sgr_group_end(nparams, subparams, i);
        if ((unsigned)p >= 110)
            continue;
        const struct wsap_vtcore_sgr_entry *entry = &wsap_vtcore_sgr_actions[p];
        switch (entry->act) {
        case SGR_ACT_NOP: break;
        case SGR_ACT_ATTR:
            pen->attrs = (uint8_t)((pen->attrs & ~entry->clr_mask) | entry->set_mask);
            break;
        case SGR_ACT_FG_IDX:
            pen->fg = wsap_vtcore_color_index(entry->val);
            break;
        case SGR_ACT_BG_IDX:
            pen->bg = wsap_vtcore_color_index(entry->val);
            break;
        case SGR_ACT_RESET:
            pen_reset(pen);
            break;
        case SGR_ACT_UL_VAL:
            pen->underline = entry->val;
            break;
        case SGR_ACT_UL_STYLE: {
            int style = next > i + 1 ? params[i + 1] : 1;
            pen->underline = (uint8_t)((unsigned)style <= 5u ? style : 1);
            break;
        }
        case SGR_ACT_FG_DEF: pen->fg = WSAP_VTCORE_COLOR_FG; break;
        case SGR_ACT_BG_DEF: pen->bg = WSAP_VTCORE_COLOR_BG; break;
        case SGR_ACT_UL_DEF: pen->ul = 0; break;
        case SGR_ACT_EXT_FG: {
            uint32_t c; bool ok;
            next = sgr_extended_color(params, nparams, subparams, i, &c, &ok);
            if (ok) pen->fg = c;
            break;
        }
        case SGR_ACT_EXT_BG: {
            uint32_t c; bool ok;
            next = sgr_extended_color(params, nparams, subparams, i, &c, &ok);
            if (ok) pen->bg = c;
            break;
        }
        case SGR_ACT_EXT_UL: {
            uint32_t c; bool ok;
            next = sgr_extended_color(params, nparams, subparams, i, &c, &ok);
            if (ok) pen->ul = c;
            break;
        }
        }
    }
}

#endif
