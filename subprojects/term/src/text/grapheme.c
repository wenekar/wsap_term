#include "compat.h"
#include "run.h"
#include "grapheme_data.inc"

#include <assert.h>

enum { GCB_MASK = 15, INCB_MASK = 48 };

/* The bottom two bits store width + 1. Keep the BMP and SMP emoji caches at
 * one byte per scalar. */
static uint8_t text_info[65536];
static uint8_t text_info_1f[4096];
static uint64_t ep_2000[76];
uint64_t wsap_vtcore_ep_1f000[64];
#define ep_1f000 wsap_vtcore_ep_1f000

static inline uint8_t break_property(uint32_t cp)
{
    if (WSAP_VTCORE_EXPECT(cp < 65536, 1))
        return text_info[cp] >> 2;
    if (WSAP_VTCORE_EXPECT((cp >> 12) == 0x1F, 1))
        return text_info_1f[cp & 0xFFFu] >> 2;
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

void wsap_vtcore_text_init_classes(uint8_t fast[65536], uint8_t fast_1f[4096])
{
    size_t nbreaks = sizeof(grapheme_breaks) / sizeof(grapheme_breaks[0]);
    size_t i = 0;
    for (uint32_t cp = 0; cp < 65536; cp++) {
        while (i + 1 < nbreaks && (grapheme_breaks[i + 1] >> 8) <= cp)
            i++;
        uint8_t prop = (uint8_t)grapheme_breaks[i];
        if (cp >= 0xAC00 && cp <= 0xD7A3)
            prop = (cp - 0xAC00) % 28 == 0 ? GCB_LV : GCB_LVT;
        int w = wsap_vtcore_unicode_width(cp);
        text_info[cp] = (uint8_t)((prop << 2) | (w + 1));
        fast[cp] = w > 0 && !contextual(prop) ? (uint8_t)w : 0;
    }
    for (uint32_t cp = 0x1F000; cp <= 0x1FFFF; cp++) {
        while (i + 1 < nbreaks && (grapheme_breaks[i + 1] >> 8) <= cp)
            i++;
        uint8_t prop = (uint8_t)grapheme_breaks[i];
        int w = wsap_vtcore_unicode_width(cp);
        text_info_1f[cp - 0x1F000] = (uint8_t)((prop << 2) | (w + 1));
        fast_1f[cp - 0x1F000] = w > 0 && !contextual(prop) ? (uint8_t)w : 0;
    }
    size_t nep = sizeof(wsap_vtcore_extended_pictographic) /
                 sizeof(wsap_vtcore_extended_pictographic[0]);
    for (size_t k = 0; k < nep; k++) {
        uint32_t lo = wsap_vtcore_extended_pictographic[k].lo;
        uint32_t hi = wsap_vtcore_extended_pictographic[k].hi;
        for (uint32_t cp = lo; cp <= hi; cp++) {
            if (cp >= 0x1F000 && cp <= 0x1FFFF) {
                uint32_t off = cp - 0x1F000;
                ep_1f000[off >> 6] |= UINT64_C(1) << (off & 63);
            } else if (cp >= 0x2000 && cp <= 0x32FF) {
                uint32_t off = cp - 0x2000;
                ep_2000[off >> 6] |= UINT64_C(1) << (off & 63);
            }
        }
    }
}

bool wsap_vtcore_text_extended_pictographic(uint32_t cp)
{
    if (WSAP_VTCORE_EXPECT((cp >> 12) == 0x1F, 1)) {
        uint32_t off = cp & 0xFFFu;
        return ((ep_1f000[off >> 6] >> (off & 63)) & 1u) != 0;
    }
    if (cp >= 0x2000 && cp <= 0x32FF) {
        uint32_t off = cp - 0x2000;
        return ((ep_2000[off >> 6] >> (off & 63)) & 1u) != 0;
    }
    if (cp > 0x1FFFF)
        return wsap_vtcore_unicode_extended_pictographic(cp);
    return cp == 0x00A9 || cp == 0x00AE;
}

uint16_t wsap_vtcore_cluster_presentation(const uint32_t *cps, int len)
{
    if (len <= 1)
        return 0;
    bool emoji = false;
    for (int i = 1; i < len; i++) {
        uint32_t c = cps[i];
        if (c == 0xFE0F)
            return CELL_EMOJI;
        if (c == 0xFE0E)
            return CELL_TEXT;
        if (c == 0x20E3 || wsap_vtcore_grapheme_regional_indicator(c) ||
            ((c == 0x200D || wsap_vtcore_grapheme_emoji_modifier(c) ||
              (c >= 0xE0020 && c <= 0xE007F)) &&
             wsap_vtcore_text_extended_pictographic(cps[0])))
            emoji = true;
    }
    return emoji ? CELL_EMOJI : 0;
}

int wsap_vtcore_cluster_width(const uint32_t *cps, int len, uint16_t *flags)
{
    while (len > 1 && *cps >= 0x600 && wsap_vtcore_text_prepend(*cps)) {
        cps++;
        len--;
    }
    uint16_t f = (uint16_t)((*flags & ~(CELL_EMOJI | CELL_TEXT)) |
                            wsap_vtcore_cluster_presentation(cps, len));
    *flags = f;
    int w = wsap_vtcore_text_class(*cps);
    return !(f & CELL_TEXT) && (w == 2 || (f & CELL_EMOJI)) ? 2 : 1;
}

int wsap_vtcore_text_class(uint32_t cp)
{
    assert(wsap_vtcore_tables_ready());
    if (WSAP_VTCORE_EXPECT(cp < 65536, 1))
        return (text_info[cp] & 3) - 1;
    if (WSAP_VTCORE_EXPECT((cp >> 12) == 0x1F, 1))
        return (text_info_1f[cp & 0xFFFu] & 3) - 1;
    return wsap_vtcore_unicode_width(cp);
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
    if (left == GCB_ZWJ && wsap_vtcore_text_extended_pictographic(cp)) {
        int i = len - 2;
        while (i >= 0 && (break_property(cps[i]) & GCB_MASK) == GCB_EXTEND)
            i--;
        return i >= 0 && wsap_vtcore_text_extended_pictographic(cps[i]);
    }
    if (left == GCB_REGIONAL_INDICATOR && right == GCB_REGIONAL_INDICATOR) {
        int count = 1;
        while (count < len && wsap_vtcore_grapheme_regional_indicator(cps[len - 1 - count]))
            count++;
        return (count & 1) != 0;
    }
    return false;
}
#undef ep_1f000
