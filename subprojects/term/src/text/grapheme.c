#include "compat.h"
#include "run.h"
#include "grapheme_data.inc"

#include <assert.h>

enum { GCB_MASK = 15, INCB_MASK = 48 };

/* The bottom two bits store width + 1. Keep the BMP cache at one byte per scalar. */
static uint8_t text_info[65536];

static inline uint8_t break_property(uint32_t cp)
{
    if (cp < 65536)
        return text_info[cp] >> 2;
    size_t lo = 0, hi = sizeof(grapheme_breaks) / sizeof(grapheme_breaks[0]);
    while (hi - lo > 1) {
        size_t mid = (lo + hi) / 2;
        if ((grapheme_breaks[mid] >> 8) <= cp)
            lo = mid;
        else
            hi = mid;
    }
    return (uint8_t)grapheme_breaks[lo];
}

static inline bool contextual(uint8_t prop)
{
    unsigned gcb = prop & GCB_MASK;
    return (gcb != GCB_OTHER && gcb != GCB_LV && gcb != GCB_LVT) ||
           (prop & INCB_MASK) == INCB_LINKER;
}

void wsap_vtcore_text_init_classes(uint8_t fast[65536])
{
    size_t i = 0;
    for (uint32_t cp = 0; cp < 65536; cp++) {
        while (i + 1 < sizeof(grapheme_breaks) / sizeof(grapheme_breaks[0]) &&
               (grapheme_breaks[i + 1] >> 8) <= cp)
            i++;
        uint8_t prop = (uint8_t)grapheme_breaks[i];
        if (cp >= 0xAC00 && cp <= 0xD7A3)
            prop = (cp - 0xAC00) % 28 == 0 ? GCB_LV : GCB_LVT;
        int w = wsap_vtcore_unicode_width(cp);
        text_info[cp] = (uint8_t)((prop << 2) | (w + 1));
        fast[cp] = w > 0 && !contextual(prop) ? (uint8_t)w : 0;
    }
}

int wsap_vtcore_text_class(uint32_t cp)
{
    assert(wsap_vtcore_tables_ready());
    return WSAP_VTCORE_EXPECT(cp < 65536, 1) ? (text_info[cp] & 3) - 1 : wsap_vtcore_unicode_width(cp);
}

bool wsap_vtcore_text_contextual(uint32_t cp)
{
    return contextual(break_property(cp));
}

bool wsap_vtcore_text_prepend(uint32_t cp)
{
    return (break_property(cp) & GCB_MASK) == GCB_PREPEND;
}

bool wsap_vtcore_text_prefix(uint32_t cp)
{
    uint8_t prop = break_property(cp);
    unsigned gcb = prop & GCB_MASK;
    return gcb == GCB_L || gcb == GCB_PREPEND || (prop & INCB_MASK) == INCB_LINKER;
}

static inline bool break_control(unsigned gcb)
{
    return gcb >= GCB_CONTROL && gcb <= GCB_LF;
}

bool wsap_vtcore_cluster_joins(const uint32_t *cps, int len, uint32_t cp)
{
    uint8_t prop = break_property(cp);
    unsigned right = prop & GCB_MASK;
    unsigned left = break_property(cps[len - 1]) & GCB_MASK;
    if (left == GCB_CR && right == GCB_LF)
        return true;
    if (break_control(left) || break_control(right))
        return false;
    if (right == GCB_EXTEND || right == GCB_ZWJ || right == GCB_SPACINGMARK || left == GCB_PREPEND)
        return true;

    /* GB6–GB8 also cover decomposed syllables next to precomposed Hangul. */
    if (left == GCB_L && (right == GCB_L || right == GCB_V || right == GCB_LV || right == GCB_LVT))
        return true;
    if ((left == GCB_LV || left == GCB_V) && (right == GCB_V || right == GCB_T))
        return true;
    if ((left == GCB_LVT || left == GCB_T) && right == GCB_T)
        return true;

    if ((prop & INCB_MASK) == INCB_CONSONANT) {
        for (int i = len - 1; i >= 0; i--) {
            unsigned prior = break_property(cps[i]) & INCB_MASK;
            if (prior != INCB_EXTEND)
                return prior == INCB_LINKER;
        }
    }
    if (left == GCB_ZWJ && wsap_vtcore_unicode_extended_pictographic(cp)) {
        int i = len - 2;
        while (i >= 0 && (break_property(cps[i]) & GCB_MASK) == GCB_EXTEND)
            i--;
        return i >= 0 && wsap_vtcore_unicode_extended_pictographic(cps[i]);
    }
    if (left == GCB_REGIONAL_INDICATOR && right == GCB_REGIONAL_INDICATOR) {
        int count = 1;
        while (count < len && wsap_vtcore_grapheme_regional_indicator(cps[len - 1 - count]))
            count++;
        return (count & 1) != 0;
    }
    return false;
}
