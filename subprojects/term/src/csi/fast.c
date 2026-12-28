#include "compat.h"
#include "core.h"
#include "kernels.h"
#include "pen.h"
#include "screen.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

WSAP_VTCORE_ALWAYS_INLINE
static inline const char *parse_byte_delim(const char *s, const char *end, char delim, uint32_t *val)
{
    if (WSAP_VTCORE_EXPECT(s + 4 <= end, 1)) {
        unsigned d0 = (unsigned char)s[0] - '0';
        if (WSAP_VTCORE_EXPECT(d0 > 9, 0)) return NULL;
        if (s[1] == delim) {
            *val = d0;
            return s + 2;
        }
        unsigned d1 = (unsigned char)s[1] - '0';
        if (WSAP_VTCORE_EXPECT(d1 > 9, 0)) return NULL;
        if (s[2] == delim) {
            *val = d0 * 10 + d1;
            return s + 3;
        }
        unsigned d2 = (unsigned char)s[2] - '0';
        if (WSAP_VTCORE_EXPECT(d2 > 9 || s[3] != delim, 0)) return NULL;
        unsigned v = d0 * 100 + d1 * 10 + d2;
        if (WSAP_VTCORE_EXPECT(v > 255, 0)) return NULL;
        *val = v;
        return s + 4;
    }
    if (s >= end) return NULL;
    unsigned char d0 = (unsigned char)(*s++ - '0');
    if (d0 > 9) return NULL;
    if (s < end && *s == delim) {
        *val = d0;
        return s + 1;
    }
    if (s >= end) return NULL;
    unsigned char d1 = (unsigned char)(*s++ - '0');
    if (d1 > 9) return NULL;
    if (s < end && *s == delim) {
        *val = d0 * 10 + d1;
        return s + 1;
    }
    if (s >= end) return NULL;
    unsigned char d2 = (unsigned char)(*s++ - '0');
    if (d2 > 9 || s >= end || *s++ != delim) return NULL;
    unsigned v = d0 * 100 + d1 * 10 + d2;
    if (v > 255) return NULL;
    *val = v;
    return s;
}

WSAP_VTCORE_ALWAYS_INLINE
static inline const char *parse_byte_delim2(const char *s, const char *end, char delim1, char delim2,
                                            uint32_t *val, char *found_delim)
{
    if (WSAP_VTCORE_EXPECT(s + 4 <= end, 1)) {
        unsigned d0 = (unsigned char)s[0] - '0';
        if (WSAP_VTCORE_EXPECT(d0 > 9, 0)) return NULL;
        if (s[1] == delim1 || s[1] == delim2) {
            *val = d0;
            if (found_delim) *found_delim = s[1];
            return s + 2;
        }
        unsigned d1 = (unsigned char)s[1] - '0';
        if (WSAP_VTCORE_EXPECT(d1 > 9, 0)) return NULL;
        if (s[2] == delim1 || s[2] == delim2) {
            *val = d0 * 10 + d1;
            if (found_delim) *found_delim = s[2];
            return s + 3;
        }
        unsigned d2 = (unsigned char)s[2] - '0';
        if (WSAP_VTCORE_EXPECT(d2 > 9 || (s[3] != delim1 && s[3] != delim2), 0)) return NULL;
        unsigned v = d0 * 100 + d1 * 10 + d2;
        if (WSAP_VTCORE_EXPECT(v > 255, 0)) return NULL;
        *val = v;
        if (found_delim) *found_delim = s[3];
        return s + 4;
    }
    if (s >= end) return NULL;
    unsigned char d0 = (unsigned char)(*s++ - '0');
    if (d0 > 9) return NULL;
    if (s < end && (*s == delim1 || *s == delim2)) {
        *val = d0;
        if (found_delim) *found_delim = *s;
        return s + 1;
    }
    if (s >= end) return NULL;
    unsigned char d1 = (unsigned char)(*s++ - '0');
    if (d1 > 9) return NULL;
    if (s < end && (*s == delim1 || *s == delim2)) {
        *val = d0 * 10 + d1;
        if (found_delim) *found_delim = *s;
        return s + 1;
    }
    if (s >= end) return NULL;
    unsigned char d2 = (unsigned char)(*s++ - '0');
    if (d2 > 9 || s >= end || (*s != delim1 && *s != delim2)) return NULL;
    unsigned v = d0 * 100 + d1 * 10 + d2;
    if (v > 255) return NULL;
    *val = v;
    if (found_delim) *found_delim = *s;
    return s + 1;
}

#if defined(__x86_64__) || defined(_M_X64)
/* Parses a 1- to 3-digit decimal number at p where all len bytes are already
 * known to be ASCII digits and 3 bytes are readable at p. */
WSAP_VTCORE_ALWAYS_INLINE
static inline uint32_t parse_digits_123(const char *p, int len)
{
    uint32_t d0 = (unsigned char)p[0] - '0';
    uint32_t d1 = (unsigned char)p[1] - '0';
    uint32_t d2 = (unsigned char)p[2] - '0';
    uint32_t v = d0;
    if (len >= 2) v = v * 10u + d1;
    if (len >= 3) v = v * 10u + d2;
    return v;
}

WSAP_VTCORE_NOINLINE
static const char *parse_color_sequence_scalar(const char *s, const char *end,
                                               uint32_t *color, char *out_delim)
{
    uint32_t r, g, b;
    s = parse_byte_delim(s, end, ';', &r);
    if (!s) return NULL;
    s = parse_byte_delim(s, end, ';', &g);
    if (!s) return NULL;
    s = parse_byte_delim2(s, end, 'm', ';', &b, out_delim);
    if (!s) return NULL;
    *color = wsap_vtcore_rgb((int)r, (int)g, (int)b);
    return s;
}
#endif

/* Parses "R;G;Bm" after the "38;2;" or "48;2;" at p. Optimized for the common
 * single-color CSI ending in 'm'. */
WSAP_VTCORE_ALWAYS_INLINE
static inline const char *parse_color_rgb_m(const char *p, const char *end, uint32_t *color)
{
    const char *s = p + 5;
#if defined(__x86_64__) || defined(_M_X64)
    if (WSAP_VTCORE_EXPECT(s + 16 <= end, 1)) {
        __m128i v = _mm_loadu_si128((const __m128i *)s);
        __m128i sub = _mm_sub_epi8(v, _mm_set1_epi8((char)('0' + 0x80)));
        unsigned nd = (unsigned)_mm_movemask_epi8(
            _mm_cmpgt_epi8(sub, _mm_set1_epi8((char)(9 - 0x80))));
        unsigned nd1 = nd & (nd - 1);
        unsigned nd2 = nd1 & (nd1 - 1);
        if (WSAP_VTCORE_LIKELY(nd2 != 0)) {
            int p0 = (int)wsap_vtcore_ctz32(nd);
            int p1 = (int)wsap_vtcore_ctz32(nd1);
            int p2 = (int)wsap_vtcore_ctz32(nd2);
            int l0 = p0;
            int l1 = p1 - p0 - 1;
            int l2 = p2 - p1 - 1;
            if (WSAP_VTCORE_LIKELY(((unsigned)(l0 - 1) <= 2) &
                                   ((unsigned)(l1 - 1) <= 2) &
                                   ((unsigned)(l2 - 1) <= 2) &
                                   (p2 <= 11) &
                                   (s[p0] == ';') & (s[p1] == ';') & (s[p2] == 'm'))) {
                uint32_t r = parse_digits_123(s, l0);
                uint32_t g = parse_digits_123(s + p0 + 1, l1);
                uint32_t b = parse_digits_123(s + p1 + 1, l2);
                if (WSAP_VTCORE_LIKELY((r | g | b) <= 255)) {
                    *color = wsap_vtcore_rgb((int)r, (int)g, (int)b);
                    return s + p2 + 1;
                }
            }
        }
    }
#endif
    uint32_t r, g, b;
    s = parse_byte_delim(s, end, ';', &r);
    if (WSAP_VTCORE_EXPECT(!s, 0)) return NULL;
    s = parse_byte_delim(s, end, ';', &g);
    if (WSAP_VTCORE_EXPECT(!s, 0)) return NULL;
    s = parse_byte_delim(s, end, 'm', &b);
    if (WSAP_VTCORE_EXPECT(!s, 0)) return NULL;
    *color = wsap_vtcore_rgb((int)r, (int)g, (int)b);
    return s;
}

/* Parses "R;G;Bm" or "R;G;B;" after the "38;2;" or "48;2;" at p and writes the
 * terminating delimiter to *out_delim. */
WSAP_VTCORE_ALWAYS_INLINE
static inline const char *parse_color_sequence_delim(const char *p, const char *end,
                                                     uint32_t *color, char *out_delim)
{
    const char *s = p + 5;
#if defined(__x86_64__) || defined(_M_X64)
    if (WSAP_VTCORE_EXPECT(s + 16 <= end, 1)) {
        __m128i v = _mm_loadu_si128((const __m128i *)s);
        __m128i sub = _mm_sub_epi8(v, _mm_set1_epi8((char)('0' + 0x80)));
        unsigned nd = (unsigned)_mm_movemask_epi8(
            _mm_cmpgt_epi8(sub, _mm_set1_epi8((char)(9 - 0x80))));
        unsigned nd1 = nd & (nd - 1);
        unsigned nd2 = nd1 & (nd1 - 1);
        if (WSAP_VTCORE_LIKELY(nd2 != 0)) {
            int p0 = (int)wsap_vtcore_ctz32(nd);
            int p1 = (int)wsap_vtcore_ctz32(nd1);
            int p2 = (int)wsap_vtcore_ctz32(nd2);
            int l0 = p0;
            int l1 = p1 - p0 - 1;
            int l2 = p2 - p1 - 1;
            if (WSAP_VTCORE_LIKELY(((unsigned)(l0 - 1) <= 2) &
                                   ((unsigned)(l1 - 1) <= 2) &
                                   ((unsigned)(l2 - 1) <= 2) &
                                   (p2 <= 11))) {
                char d0 = s[p0], d1 = s[p1], d2 = s[p2];
                if (WSAP_VTCORE_LIKELY(d0 == ';' && d1 == ';' && (d2 == 'm' || d2 == ';'))) {
                    uint32_t r = parse_digits_123(s, l0);
                    uint32_t g = parse_digits_123(s + p0 + 1, l1);
                    uint32_t b = parse_digits_123(s + p1 + 1, l2);
                    if (WSAP_VTCORE_LIKELY((r | g | b) <= 255)) {
                        *color = wsap_vtcore_rgb((int)r, (int)g, (int)b);
                        *out_delim = d2;
                        return s + p2 + 1;
                    }
                }
            }
        }
    }
    return parse_color_sequence_scalar(s, end, color, out_delim);
#else
    uint32_t r, g, b;
    s = parse_byte_delim(s, end, ';', &r);
    if (WSAP_VTCORE_EXPECT(!s, 0)) return NULL;
    s = parse_byte_delim(s, end, ';', &g);
    if (WSAP_VTCORE_EXPECT(!s, 0)) return NULL;
    s = parse_byte_delim2(s, end, 'm', ';', &b, out_delim);
    if (WSAP_VTCORE_EXPECT(!s, 0)) return NULL;
    *color = wsap_vtcore_rgb((int)r, (int)g, (int)b);
    return s;
#endif
}

/* Parses "Nm" or "N;" after the "5;" at p and writes the delimiter to *out_delim. */
WSAP_VTCORE_ALWAYS_INLINE
static inline const char *parse_256color_delim(const char *p, const char *end,
                                               uint32_t *color, char *out_delim)
{
    uint32_t v;
    const char *s = parse_byte_delim2(p + 2, end, 'm', ';', &v, out_delim);
    if (!s) return NULL;
    *color = wsap_vtcore_color_index(v);
    return s;
}

/* Tests for "38;2;", "38;5;", "48;2;", or "48;5;" at p. A lead of '3' or '4'
 * requires that first byte; 0 accepts either. */
static inline bool is_ext_color(const char *p, const char *end, char lead)
{
    return p + 5 <= end && (lead ? p[0] == lead : (p[0] == '3' || p[0] == '4')) &&
           p[1] == '8' && p[2] == ';' && (p[3] == '2' || p[3] == '5') && p[4] == ';';
}

/* Tests for a CSI that starts with an extended color at p, such as "\033[38;2;". */
static inline bool is_ext_color_csi(const char *p, const char *end, char lead)
{
    return p + 2 <= end && p[0] == '\033' && p[1] == '[' && is_ext_color(p + 2, end, lead);
}

/* Fast check for "\033[38;2;" or "\033[48;2;" using one 64-bit load on
 * little-endian hosts when 8 bytes remain. */
static inline bool is_rgb_csi(const char *p, const char *end, char lead)
{
#if HIST_PUBLIC_CELL_LE
    if (WSAP_VTCORE_LIKELY(p + 8 <= end)) {
        uint64_t w;
        memcpy(&w, p, 8);
        w &= UINT64_C(0x00FFFFFFFFFFFFFF);
        if (lead == '3')
            return w == UINT64_C(0x003B323B38335B1B);
        if (lead == '4')
            return w == UINT64_C(0x003B323B38345B1B);
        return w == UINT64_C(0x003B323B38335B1B) || w == UINT64_C(0x003B323B38345B1B);
    }
#endif
    return p + 7 <= end && p[0] == '\033' && p[1] == '[' &&
           (lead ? p[2] == lead : (p[2] == '3' || p[2] == '4')) &&
           p[3] == '8' && p[4] == ';' && p[5] == '2' && p[6] == ';';
}

/* Parses one or two semicolon-chained extended colors at p up to 'm'. Leaves
 * *fg and *bg unchanged on failure. */
WSAP_VTCORE_NOINLINE
static const char *parse_sgr_colors_fast(const char *p, const char *end,
                                         uint32_t *fg, uint32_t *bg)
{
    bool is_fg = p[0] == '3';
    uint32_t c1, c2;
    char delim = 0;
    const char *next = p[3] == '2' ? parse_color_sequence_delim(p, end, &c1, &delim)
                                   : parse_256color_delim(p + 3, end, &c1, &delim);
    if (WSAP_VTCORE_EXPECT(!next, 0))
        return NULL;
    if (WSAP_VTCORE_EXPECT(delim == ';', 0)) {
        if (!is_ext_color(next, end, is_fg ? '4' : '3'))
            return NULL;
        const char *next2 = next[3] == '2' ? parse_color_sequence_delim(next, end, &c2, &delim)
                                           : parse_256color_delim(next + 3, end, &c2, &delim);
        if (!next2 || delim != 'm')
            return NULL;
        if (is_fg) { *fg = c1; *bg = c2; } else { *bg = c1; *fg = c2; }
        return next2;
    }
    if (is_fg) *fg = c1; else *bg = c1;
    return next;
}

/* Parses the extended color at p (including a semicolon-chained opposite color)
 * and any immediately following opposite-color CSI. Leaves *fg and *bg
 * unchanged if the first sequence fails to parse. */
WSAP_VTCORE_ALWAYS_INLINE
static inline const char *parse_color_pair_inline(const char *p, const char *end,
                                                  uint32_t *fg, uint32_t *bg)
{
    bool is_fg = p[0] == '3';
    uint32_t c1, c2;
    char delim = 0;
    const char *next = WSAP_VTCORE_LIKELY(p[3] == '2')
        ? parse_color_sequence_delim(p, end, &c1, &delim)
        : parse_256color_delim(p + 3, end, &c1, &delim);
    if (WSAP_VTCORE_EXPECT(!next, 0))
        return NULL;
    if (WSAP_VTCORE_EXPECT(delim == ';', 0)) {
        uint32_t sfg = *fg, sbg = *bg;
        const char *res = parse_sgr_colors_fast(p, end, &sfg, &sbg);
        if (res) { *fg = sfg; *bg = sbg; }
        return res;
    }
    if (is_fg) *fg = c1; else *bg = c1;
    p = next;
    if (is_ext_color_csi(p, end, is_fg ? '4' : '3')) {
        char delim2 = 0;
        const char *next2 = WSAP_VTCORE_LIKELY(p[5] == '2')
            ? parse_color_sequence_delim(p + 2, end, &c2, &delim2)
            : parse_256color_delim(p + 5, end, &c2, &delim2);
        if (WSAP_VTCORE_LIKELY(next2 && delim2 == 'm')) {
            if (is_fg) *bg = c2; else *fg = c2;
            p = next2;
        }
    }
    return p;
}

WSAP_VTCORE_NOINLINE
static const char *parse_color_pair_slow(const char *p, const char *end,
                                         uint32_t *fg, uint32_t *bg)
{
    return parse_color_pair_inline(p, end, fg, bg);
}

/* Scans the tail of a printable run longer than 16 bytes out of line so the
 * wide vector scanner does not inflate the fast CSI dispatcher. */
WSAP_VTCORE_NOINLINE
static int scan_long_ascii_run(const char *p, int len)
{
    return scan_ascii_run(p, len);
}

/* Returns the printable ASCII run length starting at p (p[0] is already known
 * to be printable and limit >= 1). */
WSAP_VTCORE_ALWAYS_INLINE
static inline int tail_ascii_run(const char *p, int limit)
{
    if (limit == 1 || (unsigned char)(p[1] - 0x20) >= 0x5f)
        return 1;
    if (limit >= 16) {
#if defined(__aarch64__)
        uint8x16_t v = vld1q_u8((const uint8_t *)p);
        uint8x16_t bad = vcgeq_u8(vsubq_u8(v, vdupq_n_u8(0x20)), vdupq_n_u8(0x5f));
        uint64_t mask = vget_lane_u64(vreinterpret_u64_u8(
            vshrn_n_u16(vreinterpretq_u16_u8(bad), 4)), 0);
        if (mask)
            return (int)(wsap_vtcore_ctz64(mask) >> 2);
        if (limit == 16)
            return 16;
        return 16 + scan_long_ascii_run(p + 16, limit - 16);
#elif defined(__x86_64__) || defined(_M_X64)
        __m128i v = _mm_loadu_si128((const __m128i *)p);
        __m128i sub = _mm_sub_epi8(v, _mm_set1_epi8((char)(0x20 + 0x80)));
        int mask = _mm_movemask_epi8(_mm_cmpgt_epi8(sub, _mm_set1_epi8((char)(0x7f - 0xa1))));
        if (mask != 0)
            return (int)wsap_vtcore_ctz32((unsigned)mask);
        if (limit == 16)
            return 16;
        return 16 + scan_long_ascii_run(p + 16, limit - 16);
#else
        return scan_long_ascii_run(p, limit);
#endif
    }
    int run = 2;
    while (run < limit && (unsigned char)(p[run] - 0x20) < 0x5f)
        run++;
    return run;
}

static inline uint32_t base_flags_pad_of(const struct wsap_vtcore *t)
{
    return ((t->base_pad & CELL_EXT_ID) ? (uint32_t)CELL_LINK : 0u) |
           ((uint32_t)t->base_pad << 16);
}

static inline struct text_pen fast_pen(const struct wsap_vtcore *t, uint32_t fg, uint32_t bg,
                                       uint32_t flags_pad)
{
    return WSAP_VTCORE_EXPECT(t->inverse, 0)
        ? (struct text_pen){ bg, fg, flags_pad }
        : (struct text_pen){ fg, bg, flags_pad };
}

/* Applies SGR 1, 2, 3, 4, 7, or 9 and updates *flags_pad. Returns false for
 * other codes. */
static inline bool sgr_attr_on(struct wsap_vtcore *t, char code, uint32_t *flags_pad)
{
    switch (code) {
    case '1': t->bold = true; *flags_pad |= CELL_BOLD; return true;
    case '2': t->faint = true; *flags_pad |= CELL_FAINT; return true;
    case '3': t->italic = true; *flags_pad |= CELL_ITALIC; return true;
    case '4':
        t->underline = 1;
        *flags_pad = (*flags_pad & ~(uint32_t)CELL_ANY_UNDERLINE) | CELL_UNDERLINE;
        return true;
    case '7': t->inverse = true; return true;
    case '9': t->strike = true; *flags_pad |= CELL_STRIKE; return true;
    default: return false;
    }
}

/* Applies SGR 30..37, 39, 40..47, 49, or 90..97. Returns false for other codes. */
static inline bool sgr_color2(char a, char b, uint32_t *fg, uint32_t *bg)
{
    unsigned d = (unsigned)(b - '0');
    if (d < 8) {
        if (a == '3') { *fg = wsap_vtcore_color_index((int)d); return true; }
        if (a == '4') { *bg = wsap_vtcore_color_index((int)d); return true; }
        if (a == '9') { *fg = wsap_vtcore_color_index((int)d + 8); return true; }
    } else if (d == 9) {
        if (a == '3') { *fg = WSAP_VTCORE_COLOR_FG; return true; }
        if (a == '4') { *bg = WSAP_VTCORE_COLOR_BG; return true; }
    }
    return false;
}

/* Applies 2-digit non-color SGR codes (21..24, 27, 29, 53, 55) and updates
 * *flags_pad. Returns false for other codes. */
static inline bool sgr_attr2(struct wsap_vtcore *t, char a, char b, uint32_t *flags_pad)
{
    if (a == '2') {
        switch (b) {
        case '1':
            t->underline = 2;
            *flags_pad = (*flags_pad & ~(uint32_t)CELL_ANY_UNDERLINE) | CELL_DOUBLE_UNDERLINE;
            return true;
        case '2':
            t->bold = false;
            t->faint = false;
            *flags_pad &= ~(uint32_t)(CELL_BOLD | CELL_FAINT);
            return true;
        case '3': t->italic = false; *flags_pad &= ~(uint32_t)CELL_ITALIC; return true;
        case '4': t->underline = 0; *flags_pad &= ~(uint32_t)CELL_ANY_UNDERLINE; return true;
        case '7': t->inverse = false; return true;
        case '9': t->strike = false; *flags_pad &= ~(uint32_t)CELL_STRIKE; return true;
        default: return false;
        }
    }
    if (a == '5') {
        if (b == '3') { t->overline = true; *flags_pad |= CELL_OVERLINE; return true; }
        if (b == '5') { t->overline = false; *flags_pad &= ~(uint32_t)CELL_OVERLINE; return true; }
    }
    return false;
}

/* Returns true when s..end contains a matching CSI ? 2026 l within 4096 bytes
 * and every intervening byte and CSI is guaranteed to invoke no callback, emit
 * no reply, and accumulate no feed_cost. Because wsap_vtcore_feed() holds the
 * write lock across the entire span, eliding the held snapshot is unobservable. */
static bool sync_frame_elidable(const char *s, const char *end)
{
    const char *limit = (end - s > 4096) ? s + 4096 : end;
    while (s < limit) {
        unsigned char c = (unsigned char)*s++;
        if (c >= 0x20)
            continue;
        if (c == '\r' || c == '\n' || c == '\t' || c == '\b' || c == 0x0b || c == 0x0c)
            continue;
        if (c != 0x1b || s >= limit || *s != '[')
            return false;
        s++;
        if (s + 6 <= limit && s[0] == '?' && s[1] == '2' && s[2] == '0' &&
            s[3] == '2' && s[4] == '6' && s[5] == 'l')
            return true;
        bool priv = false;
        if (s < limit && *s == '?') {
            priv = true;
            s++;
        }
        const char *pstart = s;
        while (s < limit && ((*s >= '0' && *s <= '9') || *s == ';'))
            s++;
        if (s >= limit)
            return false;
        char fin = *s++;
        if (priv) {
            if (fin != 'h' && fin != 'l')
                return false;
            const char *q = pstart;
            while (q < s - 1) {
                int m = 0;
                while (q < s - 1 && *q != ';') {
                    if (m < 100000) m = m * 10 + (*q - '0');
                    q++;
                }
                if (fin == 'h' && m == 2048)
                    return false;
                if (fin == 'l' && m == 2026)
                    return true;
                if (q < s - 1) q++;
            }
        } else {
            switch (fin) {
            case 'm': case 'H': case 'f': case 'A': case 'B': case 'C': case 'D':
            case 'E': case 'F': case 'G': case '`': case 'a': case 'd': case 'e':
            case 'J': case 'K': case 'X': case 'P': case '@': case 'L': case 'M':
            case 'S': case 'T': case 'I': case 'Z': case 's': case 'u': case 'r':
                break;
            default:
                return false;
            }
        }
    }
    return false;
}

WSAP_VTCORE_NOINLINE
static uint8_t *emit_hoisted_run_slow(struct hist_runs *r, uint8_t *rp,
                                      uint32_t bfg, uint32_t bbg, uint32_t bsl,
                                      uint32_t pfg, uint32_t pbg, uint32_t psl,
                                      uint32_t rcount)
{
    r->len = (uint32_t)(rp - r->data);
    pen_set(&r->base, bfg, bbg, bsl);
    pen_set(&r->pen, pfg, pbg, psl);
    r->count = rcount;
    wsap_vtcore_hist_runs_emit_slow(r);
    return r->data + r->len;
}

/* Streams extended-color SGR + printable ASCII runs directly into one ROW_TEXT
 * row with minimal live state so every hot variable stays in registers. */
WSAP_VTCORE_NOINLINE
static const char *try_color_run_text_row(struct wsap_vtcore *t, struct srow *row,
                                          const char *p, const char *end, const char **esc_io,
                                          uint32_t *fg_io, uint32_t *bg_io, uint32_t flags_pad,
                                          bool *bad_seq_out)
{
    struct text_row *tr = &row->text;
    text_row_unshare(tr);
    struct hist_runs *r = &tr->runs;
    uint8_t *tp = tr->text + tr->text_len;
    uint8_t *tp0 = tp;
    uint8_t *rp = r->data + r->len;
    uint32_t bfg = r->base.fg, bbg = r->base.bg, bsl = pen_sl(&r->base);
    uint32_t pfg = r->pen.fg, pbg = r->pen.bg, psl = pen_sl(&r->pen);
    uint32_t rcount = r->count;
    uint32_t fg = *fg_io, bg = *bg_io;
    const int cols = t->cols;
    int cx = t->cursor_x;
    const char *esc = *esc_io;
    bool bad_seq = false;

    if (WSAP_VTCORE_LIKELY(bsl == flags_pad && psl == flags_pad && p[3] == '2')) {
        for (;;) {
            bool is_fg = p[0] == '3';
            uint32_t c1;
            const char *next = parse_color_rgb_m(p, end, &c1);
            if (WSAP_VTCORE_EXPECT(!next, 0)) {
                uint32_t sfg = fg, sbg = bg;
                next = parse_sgr_colors_fast(p, end, &sfg, &sbg);
                if (WSAP_VTCORE_EXPECT(!next, 0)) {
                    bad_seq = true;
                    p = esc;
                    break;
                }
                fg = sfg;
                bg = sbg;
                p = next;
            } else {
                if (is_fg) fg = c1; else bg = c1;
                p = next;
                if (is_rgb_csi(p, end, is_fg ? '4' : '3')) {
                    uint32_t c2;
                    const char *next2 = parse_color_rgb_m(p + 2, end, &c2);
                    if (WSAP_VTCORE_LIKELY(next2 != NULL)) {
                        if (is_fg) bg = c2; else fg = c2;
                        p = next2;
                    }
                }
            }
            if (WSAP_VTCORE_EXPECT(p >= end, 0))
                break;
            unsigned char ch = (unsigned char)*p;
            if (WSAP_VTCORE_EXPECT(ch < 0x20 || ch >= 0x7f, 0))
                break;

            int run;
            if (WSAP_VTCORE_LIKELY(p + 1 < end && p[1] == '\033')) {
                *tp++ = ch;
                p++;
                run = 1;
            } else if (p + 1 >= end || (unsigned char)(p[1] - 0x20) >= 0x5f) {
                *tp++ = ch;
                p++;
                run = 1;
            } else {
                int avail = cols - cx;
                int lim = end - p < (ptrdiff_t)avail ? (int)(end - p) : avail;
                run = tail_ascii_run(p, lim);
                bytes_copy_small(tp, p, run);
                tp += run;
                p += run;
            }

            if (WSAP_VTCORE_LIKELY(((fg ^ pfg) | (bg ^ pbg)) != 0)) {
                if (WSAP_VTCORE_LIKELY(rcount != 0)) {
                    if (WSAP_VTCORE_EXPECT(rcount < 0x80, 1)) {
                        uint32_t dfg = pfg != bfg;
                        uint32_t dbg = pbg != bbg;
#if HIST_PUBLIC_CELL_LE
                        uint64_t w0 = (uint64_t)(dfg | (dbg << 1)) |
                                      ((uint64_t)rcount << 8) | ((uint64_t)pfg << 16);
                        memcpy(rp, &w0, 8);
                        rp += 2 + dfg * 4;
                        memcpy(rp, &pbg, 4);
                        rp += dbg * 4;
#else
                        rp[0] = (uint8_t)(dfg | (dbg << 1));
                        rp[1] = (uint8_t)rcount;
                        rp += 2;
                        memcpy(rp, &pfg, 4);
                        rp += dfg * 4;
                        memcpy(rp, &pbg, 4);
                        rp += dbg * 4;
#endif
                    } else {
                        rp = emit_hoisted_run_slow(r, rp, bfg, bbg, flags_pad,
                                                   pfg, pbg, flags_pad, rcount);
                    }
                    bfg = pfg;
                    bbg = pbg;
                }
                pfg = fg;
                pbg = bg;
                rcount = (uint32_t)run;
            } else {
                rcount += (uint32_t)run;
            }
            cx += run;

            if (WSAP_VTCORE_LIKELY(cx < cols && is_rgb_csi(p, end, 0))) {
                esc = p;
                p += 2;
                continue;
            }
            if (cx < cols && is_ext_color_csi(p, end, 0)) {
                /* Hand off to the general loop for 256-color continuation. */
                break;
            }
            break;
        }
    } else {
        for (;;) {
            const char *next = parse_color_pair_inline(p, end, &fg, &bg);
            if (WSAP_VTCORE_EXPECT(!next, 0)) {
                bad_seq = true;
                p = esc;
                break;
            }
            p = next;
            if (WSAP_VTCORE_EXPECT(p >= end, 0))
                break;
            unsigned char ch = (unsigned char)*p;
            if (WSAP_VTCORE_EXPECT(ch < 0x20 || ch >= 0x7f, 0))
                break;

            int run;
            if (WSAP_VTCORE_LIKELY(p + 1 >= end || (unsigned char)(p[1] - 0x20) >= 0x5f)) {
                *tp++ = ch;
                p++;
                run = 1;
            } else {
                int avail = cols - cx;
                int lim = end - p < (ptrdiff_t)avail ? (int)(end - p) : avail;
                run = tail_ascii_run(p, lim);
                bytes_copy_small(tp, p, run);
                tp += run;
                p += run;
            }

            if (WSAP_VTCORE_LIKELY(((fg ^ pfg) | (bg ^ pbg) | (flags_pad ^ psl)) != 0)) {
                if (WSAP_VTCORE_LIKELY(rcount != 0)) {
                    if (WSAP_VTCORE_EXPECT(rcount < 0x80 && (psl >> 16) == (bsl >> 16), 1)) {
                        uint32_t dfg = pfg != bfg;
                        uint32_t dbg = pbg != bbg;
                        uint32_t dattr = (uint16_t)psl != (uint16_t)bsl;
                        rp[0] = (uint8_t)(dfg | (dbg << 1) | (dattr << 2));
                        rp[1] = (uint8_t)rcount;
                        rp += 2;
                        memcpy(rp, &pfg, 4);
                        rp += dfg * 4;
                        memcpy(rp, &pbg, 4);
                        rp += dbg * 4;
                        uint16_t pf = (uint16_t)psl;
                        memcpy(rp, &pf, 2);
                        rp += dattr * 2;
                    } else {
                        rp = emit_hoisted_run_slow(r, rp, bfg, bbg, bsl, pfg, pbg, psl, rcount);
                    }
                    bfg = pfg;
                    bbg = pbg;
                    bsl = psl;
                }
                pfg = fg;
                pbg = bg;
                psl = flags_pad;
                rcount = (uint32_t)run;
            } else {
                rcount += (uint32_t)run;
            }
            cx += run;

            if (WSAP_VTCORE_LIKELY(cx < cols && is_ext_color_csi(p, end, 0))) {
                esc = p;
                p += 2;
                continue;
            }
            break;
        }
    }

    if (tp != tp0) {
        r->len = (uint32_t)(rp - r->data);
        pen_set(&r->base, bfg, bbg, bsl);
        pen_set(&r->pen, pfg, pbg, psl);
        r->count = rcount;
        tr->text_len = (uint16_t)(tp - tr->text);
        tr->cells = (uint16_t)cx;
        if (flags_pad >> 16)
            tr->flags |= HLINE_HAS_LINK;
        if (cx > row->len)
            row->len = (uint16_t)cx;
        row->version++;
        sc_graphics_overwrite(t, row, t->cursor_x, t->cursor_y, cx - t->cursor_x);
        t->last_char = tp[-1];
        if (WSAP_VTCORE_LIKELY(cx < cols)) {
            t->cursor_x = cx;
            t->edge = EDGE_NONE;
        } else {
            t->cursor_x = cols - 1;
            sc_reach_margin(t);
        }
    }
    *fg_io = fg;
    *bg_io = bg;
    *esc_io = esc;
    *bad_seq_out = bad_seq;
    return p;
}

WSAP_VTCORE_NOINLINE
static const char *try_color_run_text(struct wsap_vtcore *t, struct srow *row,
                                      const char *p, const char *end, const char **esc_io,
                                      uint32_t *fg_io, uint32_t *bg_io, uint32_t flags_pad,
                                      bool *bad_seq_out)
{
    for (;;) {
        p = try_color_run_text_row(t, row, p, end, esc_io, fg_io, bg_io, flags_pad, bad_seq_out);
        if (*bad_seq_out || t->edge != EDGE_WRAP || !t->autowrap ||
            t->cursor_y != t->rows - 1 || t->scroll_top != 0 ||
            t->scroll_bottom != t->rows - 1 || !screen_has_history(t) ||
            !is_ext_color_csi(p, end, 0))
            return p;
        uint32_t nfg = *fg_io, nbg = *bg_io;
        const char *after = parse_color_pair_slow(p + 2, end, &nfg, &nbg);
        if (!after || after >= end || (unsigned char)(*after - 0x20) >= 0x5f)
            return p;
        row_set_wrapped(row, true);
        t->cur_fg = nfg;
        t->cur_bg = nbg;
        sc_linefeed(t, 1);
        t->cursor_x = 0;
        t->edge = EDGE_NONE;
        row = text_append_row(t);
        if (!row)
            return p;
        *esc_io = p;
        p += 2;
    }
}

/* Streams extended-color SGR + printable ASCII runs into a ROW_CELLS row. */
#if defined(WSAP_VTCORE_KERNEL_AVX2)
#define RGB_SHUF_ROW(l0, l1, l2) { \
    (uint8_t)((l0) >= 3 ? 0 : 0x80), \
    (uint8_t)((l0) >= 2 ? (l0) - 2 : 0x80), \
    (uint8_t)((l0) - 1), \
    0x80, \
    (uint8_t)((l1) >= 3 ? (l0) + 1 : 0x80), \
    (uint8_t)((l1) >= 2 ? (l0) + (l1) - 1 : 0x80), \
    (uint8_t)((l0) + (l1)), \
    0x80, \
    (uint8_t)((l2) >= 3 ? (l0) + (l1) + 2 : 0x80), \
    (uint8_t)((l2) >= 2 ? (l0) + (l1) + (l2) : 0x80), \
    (uint8_t)((l0) + (l1) + (l2) + 1), \
    0x80, 0x80, 0x80, 0x80, 0x80 \
}

static const alignas(16) uint8_t rgb_shuf_lut[27][16] = {
    RGB_SHUF_ROW(1, 1, 1), RGB_SHUF_ROW(1, 1, 2), RGB_SHUF_ROW(1, 1, 3),
    RGB_SHUF_ROW(1, 2, 1), RGB_SHUF_ROW(1, 2, 2), RGB_SHUF_ROW(1, 2, 3),
    RGB_SHUF_ROW(1, 3, 1), RGB_SHUF_ROW(1, 3, 2), RGB_SHUF_ROW(1, 3, 3),
    RGB_SHUF_ROW(2, 1, 1), RGB_SHUF_ROW(2, 1, 2), RGB_SHUF_ROW(2, 1, 3),
    RGB_SHUF_ROW(2, 2, 1), RGB_SHUF_ROW(2, 2, 2), RGB_SHUF_ROW(2, 2, 3),
    RGB_SHUF_ROW(2, 3, 1), RGB_SHUF_ROW(2, 3, 2), RGB_SHUF_ROW(2, 3, 3),
    RGB_SHUF_ROW(3, 1, 1), RGB_SHUF_ROW(3, 1, 2), RGB_SHUF_ROW(3, 1, 3),
    RGB_SHUF_ROW(3, 2, 1), RGB_SHUF_ROW(3, 2, 2), RGB_SHUF_ROW(3, 2, 3),
    RGB_SHUF_ROW(3, 3, 1), RGB_SHUF_ROW(3, 3, 2), RGB_SHUF_ROW(3, 3, 3),
};
#undef RGB_SHUF_ROW

#define RGB_CSI_FG_MAGIC UINT64_C(0x003B323B38335B1B) /* "\033[38;2;" */
#define RGB_CSI_BG_MAGIC UINT64_C(0x003B323B38345B1B) /* "\033[48;2;" */
#define RGB_CSI_MASK     UINT64_C(0x00FFFFFFFFFFFFFF)

/* Parses "R;G;Bm" or "R;G;B;" at s (requires s + 16 <= end) using SSSE3/BMI1
 * branchless digit packing. Returns NULL if malformed, out of range, or short. */
WSAP_VTCORE_TARGET_AVX2
WSAP_VTCORE_ALWAYS_INLINE
static inline const char *parse_rgb_avx2(
    const char *s, const char *end, uint32_t *out_color, bool *out_semi,
    __m128i v_p50, __m128i v_m119, __m128i v_0, __m128i v_semi, __m128i v_m,
    __m128i v_w, __m128i v_one, __m128i v_over, __m128i v_pack)
{
    if (WSAP_VTCORE_EXPECT(s + 16 > end, 0))
        return NULL;
    __m128i v = _mm_loadu_si128((const __m128i *)s);
    unsigned nd = (unsigned)_mm_movemask_epi8(
        _mm_cmpgt_epi8(_mm_sub_epi8(v, v_p50), v_m119));
    unsigned d1 = _blsr_u32(nd);
    unsigned d2 = _blsr_u32(d1);
    if (WSAP_VTCORE_EXPECT(d2 == 0u, 0))
        return NULL;
    unsigned d3 = _blsr_u32(d2);
    unsigned b0 = nd ^ d1;
    unsigned b1 = d1 ^ d2;
    unsigned b2 = d2 ^ d3;
    unsigned semi_m = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(v, v_semi));
    unsigned m_m = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(v, v_m));
    if (WSAP_VTCORE_EXPECT((semi_m & (b0 | b1)) != (b0 | b1) ||
                           ((semi_m | m_m) & b2) == 0u, 0))
        return NULL;
    unsigned p0 = _tzcnt_u32(nd);
    unsigned p1 = _tzcnt_u32(d1);
    unsigned p2 = _tzcnt_u32(d2);
    unsigned l0m1 = p0 - 1u;
    unsigned l1m1 = p1 - p0 - 2u;
    unsigned l2m1 = p2 - p1 - 2u;
    if (WSAP_VTCORE_EXPECT((l0m1 > 2u) | (l1m1 > 2u) | (l2m1 > 2u), 0))
        return NULL;
    uint32_t idx = l0m1 * 9u + l1m1 * 3u + l2m1;
    __m128i x = _mm_shuffle_epi8(_mm_sub_epi8(v, v_0),
                                 _mm_load_si128((const __m128i *)rgb_shuf_lut[idx]));
    __m128i rgb = _mm_madd_epi16(_mm_maddubs_epi16(x, v_w), v_one);
    if (WSAP_VTCORE_EXPECT(!_mm_testz_si128(rgb, v_over), 0))
        return NULL;
    *out_color = (uint32_t)_mm_cvtsi128_si32(_mm_shuffle_epi8(rgb, v_pack)) | 0xFF000000u;
    *out_semi = (m_m & b2) == 0u;
    return s + p2 + 1u;
}

WSAP_VTCORE_TARGET_AVX2
WSAP_VTCORE_NOINLINE
static const char *parse_rgb_pair_semi_avx2(
    const char *next, const char *end, bool is_fg, uint32_t c1,
    uint32_t *fg_out, uint32_t *bg_out)
{
    char opp = is_fg ? '4' : '3';
    if (next + 21 > end || next[0] != opp || next[1] != '8' ||
        next[2] != ';' || next[3] != '2' || next[4] != ';')
        return NULL;
    const __m128i v_p50 = _mm_set1_epi8((char)('0' + 0x80));
    const __m128i v_m119 = _mm_set1_epi8((char)(9 - 0x80));
    const __m128i v_0 = _mm_set1_epi8('0');
    const __m128i v_semi = _mm_set1_epi8(';');
    const __m128i v_m = _mm_set1_epi8('m');
    const __m128i v_w = _mm_setr_epi8(100, 10, 1, 0, 100, 10, 1, 0, 100, 10, 1, 0, 0, 0, 0, 0);
    const __m128i v_one = _mm_set1_epi16(1);
    const __m128i v_over = _mm_set1_epi32(~255);
    const __m128i v_pack = _mm_setr_epi8(
        8, 4, 0, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1);
    uint32_t c2 = 0u;
    bool is_semi2 = false;
    const char *next2 = parse_rgb_avx2(
        next + 5, end, &c2, &is_semi2,
        v_p50, v_m119, v_0, v_semi, v_m, v_w, v_one, v_over, v_pack);
    if (!next2 || is_semi2)
        return NULL;
    if (is_fg) { *fg_out = c1; *bg_out = c2; } else { *bg_out = c1; *fg_out = c2; }
    return next2;
}

WSAP_VTCORE_TARGET_AVX2
WSAP_VTCORE_NOINLINE
static const char *try_color_run_cells_avx2(
    struct wsap_vtcore *t, struct srow *row, const char *p, const char *end,
    const char **esc_io, uint32_t *fg_io, uint32_t *bg_io, uint32_t flags_pad,
    bool *cont_slow_out)
{
    static const alignas(16) uint8_t k_w[16] = {
        100, 10, 1, 0, 100, 10, 1, 0, 100, 10, 1, 0, 0, 0, 0, 0
    };
    static const alignas(16) uint8_t k_pack[16] = {
        8, 4, 0, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80
    };
    const __m128i v_p50 = _mm_set1_epi8((char)('0' + 0x80));
    const __m128i v_m119 = _mm_set1_epi8((char)(9 - 0x80));
    const __m128i v_0 = _mm_set1_epi8('0');
    const __m128i v_semi = _mm_set1_epi8(';');
    const __m128i v_m = _mm_set1_epi8('m');
    const __m128i v_w = _mm_load_si128((const __m128i *)k_w);
    const __m128i v_one = _mm_set1_epi16(1);
    const __m128i v_over = _mm_set1_epi32(~255);
    const __m128i v_pack = _mm_load_si128((const __m128i *)k_pack);

    const int cols = t->cols;
    struct cell *const cells = row->cells;
    const int orig_row_len = row->len;
    struct cell *out = cells + t->cursor_x;
    struct cell *const col_end = cells + cols;
    struct cell *const orig_end = cells + orig_row_len;
    const struct cell *const start_out = out;
    uint32_t fg = *fg_io;
    uint32_t bg = *bg_io;
    uint32_t last_char = t->last_char;
    const char *esc = *esc_io;
    bool row_dirty = false;
    bool cont_slow = false;
    bool is_fg = p[0] == '3';
    const char *seq_start = p;

    for (;;) {
        uint32_t c1 = 0u;
        bool is_semi = false;
        const char *next = parse_rgb_avx2(
            p + 5, end, &c1, &is_semi, v_p50, v_m119, v_0, v_semi, v_m, v_w, v_one, v_over, v_pack);
        if (WSAP_VTCORE_EXPECT(!next, 0)) {
            p = seq_start;
            cont_slow = true;
            break;
        }
        uint32_t nfg = fg;
        uint32_t nbg = bg;
        if (WSAP_VTCORE_EXPECT(is_semi, 0)) {
            const char *next2 = parse_rgb_pair_semi_avx2(next, end, is_fg, c1, &nfg, &nbg);
            if (WSAP_VTCORE_EXPECT(!next2, 0)) {
                p = seq_start;
                cont_slow = true;
                break;
            }
            p = next2;
        } else {
            if (is_fg) nfg = c1; else nbg = c1;
            p = next;
            if (p + 23 <= end) {
                uint64_t w2;
                memcpy(&w2, p, 8);
                uint64_t opp_magic = is_fg ? RGB_CSI_BG_MAGIC : RGB_CSI_FG_MAGIC;
                if ((w2 & RGB_CSI_MASK) == opp_magic) {
                    uint32_t c2 = 0u;
                    bool is_semi2 = false;
                    const char *next2 = parse_rgb_avx2(
                        p + 7, end, &c2, &is_semi2,
                        v_p50, v_m119, v_0, v_semi, v_m, v_w, v_one, v_over, v_pack);
                    if (WSAP_VTCORE_LIKELY(next2 && !is_semi2)) {
                        if (is_fg) nbg = c2; else nfg = c2;
                        p = next2;
                    }
                }
            }
        }
        fg = nfg;
        bg = nbg;

        if (WSAP_VTCORE_EXPECT(p >= end, 0))
            break;
        unsigned char ch = (unsigned char)*p;
        if (WSAP_VTCORE_EXPECT((unsigned char)(ch - 0x20u) >= 0x5fu, 0))
            break;
        if (WSAP_VTCORE_LIKELY(p + 1 >= end || (unsigned char)((unsigned char)p[1] - 0x20u) >= 0x5fu)) {
            if (WSAP_VTCORE_EXPECT(out < orig_end &&
                                   ((out[0].flags & CELL_TRAIL) ||
                                    (out + 1 < orig_end && (out[1].flags & CELL_TRAIL))), 0))
                break;
            p++;
            __m128i cell_v = _mm_set_epi32((int)flags_pad, (int)bg, (int)fg, (int)ch);
            _mm_storeu_si128((__m128i *)(void *)out, cell_v);
            out++;
            last_char = ch;
        } else {
            int avail = (int)(col_end - out);
            int lim = end - p < (ptrdiff_t)avail ? (int)(end - p) : avail;
            int run = tail_ascii_run(p, lim);
            if (WSAP_VTCORE_EXPECT((out < orig_end && (out[0].flags & CELL_TRAIL)) ||
                                   (out + run < orig_end && (out[run].flags & CELL_TRAIL)), 0))
                break;
            put_ascii_chunk(out, p, run, fg, bg, flags_pad);
            out += run;
            p += run;
            last_char = (unsigned char)p[-1];
        }
        row_dirty = true;

        if (WSAP_VTCORE_LIKELY(out < col_end)) {
            if (WSAP_VTCORE_LIKELY(p + 23 <= end)) {
                uint64_t wn;
                memcpy(&wn, p, 8);
                wn &= RGB_CSI_MASK;
                if (wn == RGB_CSI_FG_MAGIC) {
                    esc = p;
                    seq_start = p + 2;
                    p = seq_start;
                    is_fg = true;
                    continue;
                }
                if (wn == RGB_CSI_BG_MAGIC) {
                    esc = p;
                    seq_start = p + 2;
                    p = seq_start;
                    is_fg = false;
                    continue;
                }
            }
            if (is_ext_color_csi(p, end, 0)) {
                esc = p;
                p += 2;
                cont_slow = true;
            }
        }
        break;
    }

    if (row_dirty) {
        int cx = (int)(out - cells);
        int start_cx = (int)(start_out - cells);
        row->len = (uint16_t)(cx > orig_row_len ? cx : orig_row_len);
        row->version++;
        sc_graphics_overwrite(t, row, start_cx, t->cursor_y, cx - start_cx);
        t->last_char = last_char;
        if (cx < cols) {
            t->cursor_x = cx;
            t->edge = EDGE_NONE;
        } else {
            t->cursor_x = cols - 1;
            sc_reach_margin(t);
        }
    }
    *fg_io = fg;
    *bg_io = bg;
    *esc_io = esc;
    *cont_slow_out = cont_slow;
    return p;
}
#endif

WSAP_VTCORE_NOINLINE
static const char *try_color_run_cells(struct wsap_vtcore *t, struct srow *row,
                                       const char *p, const char *end, const char **esc_io,
                                       uint32_t *fg_io, uint32_t *bg_io, uint32_t flags_pad,
                                       bool *bad_seq_out)
{
#if defined(WSAP_VTCORE_KERNEL_AVX2)
    if (WSAP_VTCORE_LIKELY(p[3] == '2' && wsap_vtcore_use_avx2())) {
        bool cont_slow = false;
        p = try_color_run_cells_avx2(t, row, p, end, esc_io, fg_io, bg_io, flags_pad, &cont_slow);
        if (!cont_slow) {
            *bad_seq_out = false;
            return p;
        }
    }
#endif
    const int cols = t->cols;
    struct cell *cells = row->cells;
    int row_len = row->len;
    int cx = t->cursor_x;
    int start_cx = cx;
    uint32_t fg = *fg_io;
    uint32_t bg = *bg_io;
    uint32_t last_char = t->last_char;
    const char *esc = *esc_io;
    bool row_dirty = false;
    bool bad_seq = false;

    for (;;) {
        const char *next = parse_color_pair_inline(p, end, &fg, &bg);
        if (WSAP_VTCORE_EXPECT(!next, 0)) {
            bad_seq = true;
            p = esc;
            break;
        }
        p = next;
        if (WSAP_VTCORE_EXPECT(p >= end, 0)) break;
        unsigned char ch = (unsigned char)*p;
        if (WSAP_VTCORE_EXPECT(ch < 0x20 || ch >= 0x7f, 0)) break;
        if (WSAP_VTCORE_LIKELY(p + 1 >= end || (unsigned char)(p[1] - 0x20) >= 0x5f)) {
            if (WSAP_VTCORE_EXPECT(cx < row_len &&
                                   ((cells[cx].flags & CELL_TRAIL) ||
                                    (cx + 1 < row_len && (cells[cx + 1].flags & CELL_TRAIL))), 0))
                break;
            p++;
            cells[cx] = (struct cell){ (uint32_t)ch, fg, bg,
                                       (uint16_t)flags_pad, (uint16_t)(flags_pad >> 16) };
            cx++;
            last_char = ch;
        } else {
            int avail = cols - cx;
            int lim = end - p < (ptrdiff_t)avail ? (int)(end - p) : avail;
            int run = tail_ascii_run(p, lim);
            if (WSAP_VTCORE_EXPECT((cx < row_len && (cells[cx].flags & CELL_TRAIL)) ||
                                   (cx + run < row_len && (cells[cx + run].flags & CELL_TRAIL)), 0))
                break;
            put_ascii_chunk(cells + cx, p, run, fg, bg, flags_pad);
            cx += run;
            p += run;
            last_char = (unsigned char)p[-1];
        }
        if (cx > row_len)
            row_len = cx;
        row_dirty = true;

        if (cx < cols && is_ext_color_csi(p, end, 0)) {
            esc = p;
            p += 2;
            continue;
        }
        break;
    }

    if (row_dirty) {
        row->len = (uint16_t)row_len;
        row->version++;
        sc_graphics_overwrite(t, row, start_cx, t->cursor_y, cx - start_cx);
        t->last_char = last_char;
        if (cx < cols) {
            t->cursor_x = cx;
            t->edge = EDGE_NONE;
        } else {
            t->cursor_x = cols - 1;
            sc_reach_margin(t);
        }
    }
    *fg_io = fg;
    *bg_io = bg;
    *esc_io = esc;
    *bad_seq_out = bad_seq;
    return p;
}

/* Parses a common SGR sequence at p (after "\033[") into hoisted registers
 * without touching struct wsap_vtcore. Returns the pointer past 'm', or NULL
 * if the sequence is unrecognized or truncated. */
WSAP_VTCORE_ALWAYS_INLINE
static inline const char *parse_sgr_hoisted(const char *p, const char *end,
                                            uint32_t *fg, uint32_t *bg,
                                            uint16_t *attrs, bool *inv)
{
    if (WSAP_VTCORE_EXPECT(p >= end, 0))
        return NULL;
    char c0 = *p;
    if (c0 == 'm') {
        *fg = WSAP_VTCORE_COLOR_FG;
        *bg = WSAP_VTCORE_COLOR_BG;
        *attrs = 0;
        *inv = false;
        return p + 1;
    }
    if (WSAP_VTCORE_LIKELY(p + 1 < end)) {
        char c1 = p[1];
        if (c1 == 'm') {
            switch (c0) {
            case '0':
                *fg = WSAP_VTCORE_COLOR_FG;
                *bg = WSAP_VTCORE_COLOR_BG;
                *attrs = 0;
                *inv = false;
                return p + 2;
            case '1': *attrs |= CELL_BOLD; return p + 2;
            case '2': *attrs |= CELL_FAINT; return p + 2;
            case '3': *attrs |= CELL_ITALIC; return p + 2;
            case '4': *attrs = (uint16_t)((*attrs & ~CELL_ANY_UNDERLINE) | CELL_UNDERLINE); return p + 2;
            case '7': *inv = true; return p + 2;
            case '9': *attrs |= CELL_STRIKE; return p + 2;
            default: return NULL;
            }
        }
        if (p + 2 < end && p[2] == 'm') {
            if (sgr_color2(c0, c1, fg, bg))
                return p + 3;
            if (c0 == '2') {
                switch (c1) {
                case '1': *attrs = (uint16_t)((*attrs & ~CELL_ANY_UNDERLINE) | CELL_DOUBLE_UNDERLINE); return p + 3;
                case '2': *attrs &= (uint16_t)~(CELL_BOLD | CELL_FAINT); return p + 3;
                case '3': *attrs &= (uint16_t)~CELL_ITALIC; return p + 3;
                case '4': *attrs &= (uint16_t)~CELL_ANY_UNDERLINE; return p + 3;
                case '7': *inv = false; return p + 3;
                case '9': *attrs &= (uint16_t)~CELL_STRIKE; return p + 3;
                default: return NULL;
                }
            }
            if (c0 == '5') {
                if (c1 == '3') { *attrs |= CELL_OVERLINE; return p + 3; }
                if (c1 == '5') { *attrs &= (uint16_t)~CELL_OVERLINE; return p + 3; }
            }
            return NULL;
        }
        if (p + 3 < end && p[3] == 'm' && c0 == '1' && c1 == '0' && (unsigned)(p[2] - '0') < 8u) {
            *bg = wsap_vtcore_color_index(p[2] - '0' + 8);
            return p + 4;
        }
        if ((c0 == '3' || c0 == '4') && p + 5 <= end &&
            c1 == '8' && p[2] == ';' && (p[3] == '2' || p[3] == '5') && p[4] == ';') {
            if (p[3] == '2') {
                uint32_t col;
                const char *next = parse_color_rgb_m(p, end, &col);
                if (WSAP_VTCORE_LIKELY(next != NULL)) {
                    if (c0 == '3') *fg = col; else *bg = col;
                    return next;
                }
            }
            return parse_sgr_colors_fast(p, end, fg, bg);
        }
        if ((c0 == '0' || c0 == '1') && c1 == ';') {
            if (p + 4 < end && p[4] == 'm') {
                uint32_t nfg = c0 == '0' ? WSAP_VTCORE_COLOR_FG : *fg;
                uint32_t nbg = c0 == '0' ? WSAP_VTCORE_COLOR_BG : *bg;
                if (sgr_color2(p[2], p[3], &nfg, &nbg)) {
                    if (c0 == '0') { *attrs = 0; *inv = false; }
                    else { *attrs |= CELL_BOLD; }
                    *fg = nfg;
                    *bg = nbg;
                    return p + 5;
                }
            }
            if (is_ext_color(p + 2, end, 0)) {
                uint32_t nfg = c0 == '0' ? WSAP_VTCORE_COLOR_FG : *fg;
                uint32_t nbg = c0 == '0' ? WSAP_VTCORE_COLOR_BG : *bg;
                const char *next = parse_sgr_colors_fast(p + 2, end, &nfg, &nbg);
                if (next) {
                    if (c0 == '0') { *attrs = 0; *inv = false; }
                    else { *attrs |= CELL_BOLD; }
                    *fg = nfg;
                    *bg = nbg;
                    return next;
                }
            }
            return NULL;
        }
        if (c0 == '0' && c1 == '1' && p + 5 < end && p[2] == ';' && p[5] == 'm' &&
            sgr_color2(p[3], p[4], fg, bg)) {
            *attrs |= CELL_BOLD;
            return p + 6;
        }
        if (p + 4 < end && p[2] == ';' && p[3] == '1' && p[4] == 'm' &&
            sgr_color2(c0, c1, fg, bg)) {
            *attrs |= CELL_BOLD;
            return p + 5;
        }
    }
    return NULL;
}

static inline void sync_hoisted_sgr(struct wsap_vtcore *t, uint32_t fg, uint32_t bg,
                                    uint16_t attrs, bool inv)
{
    t->cur_fg = fg;
    t->cur_bg = bg;
    t->bold = (attrs & CELL_BOLD) != 0;
    t->faint = (attrs & CELL_FAINT) != 0;
    t->italic = (attrs & CELL_ITALIC) != 0;
    t->strike = (attrs & CELL_STRIKE) != 0;
    t->overline = (attrs & CELL_OVERLINE) != 0;
    t->inverse = inv;
    t->underline = (attrs & CELL_DOUBLE_UNDERLINE) ? 2 : (attrs & CELL_UNDERLINE) ? 1 : 0;
}

/* Streams SGR + printable ASCII runs (including CRLF/LF-in-LNM line scrolls at
 * the bottom row) with all pen and text_row run state hoisted in registers. */
WSAP_VTCORE_NOINLINE
static const char *try_sgr_text_lines(struct wsap_vtcore *t, const char *p, const char *end,
                                      uint32_t *fg_io, uint32_t *bg_io, uint32_t *flags_pad_io)
{
    struct srow *row = text_append_row(t);
    if (WSAP_VTCORE_EXPECT(!row || (row->flags & (RF_LINE_SIZE | RF_WRAPPED)) ||
                           (row->uid & GRAPHICS_ROW_BIT), 0))
        return p;
    struct text_row *tr = &row->text;
    struct hist_runs *r = &tr->runs;
    if (WSAP_VTCORE_EXPECT(r->base.link != 0 || r->pen.link != 0, 0))
        return p;

    const int cols = t->cols;
    const int rows = t->rows;
    const bool can_scroll = t->cursor_y == rows - 1 && t->scroll_top == 0 &&
                            t->scroll_bottom == rows - 1 && screen_has_history(t);
    const bool lnm = wsap_vtcore_lnm(t);
    uint32_t fg = *fg_io, bg = *bg_io;
    uint16_t attrs = (uint16_t)*flags_pad_io;
    bool inv = t->inverse;

    uint8_t *tp = tr->text + tr->text_len;
    uint8_t *tp0 = tp;
    uint8_t *rp = r->data + r->len;
    uint32_t bfg = r->base.fg, bbg = r->base.bg;
    uint16_t battr = r->base.flags;
    uint32_t pfg = r->pen.fg, pbg = r->pen.bg;
    uint16_t pattr = r->pen.flags;
    uint32_t rcount = r->count;
    int cx = t->cursor_x;
    uint32_t last_char = t->last_char;
    const char *start_p = p;

    for (;;) {
        const char *next = parse_sgr_hoisted(p, end, &fg, &bg, &attrs, &inv);
        if (WSAP_VTCORE_EXPECT(!next, 0))
            break;
        p = next;

    after_sgr:
        if (p + 2 < end && p[0] == '\033' && p[1] == '[') {
            const char *s2 = parse_sgr_hoisted(p + 2, end, &fg, &bg, &attrs, &inv);
            if (WSAP_VTCORE_LIKELY(s2 != NULL)) {
                p = s2;
                goto after_sgr;
            }
            break;
        }

        if (WSAP_VTCORE_LIKELY(p < end && (unsigned char)(*p - 0x20) < 0x5f && cx < cols)) {
            int avail = cols - cx;
            int lim = end - p < (ptrdiff_t)avail ? (int)(end - p) : avail;
            int run = 0;
            int fast_lim = lim < 16 ? lim : 16;
            while (run < fast_lim) {
                unsigned char ch = (unsigned char)p[run];
                if ((unsigned char)(ch - 0x20) >= 0x5f)
                    break;
                tp[run] = ch;
                run++;
            }
            if (WSAP_VTCORE_EXPECT(run == 16 && run < lim, 0)) {
                int extra = scan_long_ascii_run(p + 16, lim - 16);
                if (extra > 0) {
                    bytes_copy_small(tp + 16, p + 16, extra);
                    run += extra;
                }
            }

            uint32_t efg = inv ? bg : fg;
            uint32_t ebg = inv ? fg : bg;
            if (WSAP_VTCORE_LIKELY(((efg ^ pfg) | (ebg ^ pbg) | (attrs ^ pattr)) != 0)) {
                if (WSAP_VTCORE_LIKELY(rcount != 0)) {
                    if (WSAP_VTCORE_EXPECT(rcount < 0x80, 1)) {
                        uint32_t dfg = pfg != bfg;
                        uint32_t dbg = pbg != bbg;
                        uint32_t dattr = pattr != battr;
#if HIST_PUBLIC_CELL_LE
                        uint64_t w0 = (uint64_t)(dfg | (dbg << 1) | (dattr << 2)) |
                                      ((uint64_t)rcount << 8) | ((uint64_t)pfg << 16);
                        memcpy(rp, &w0, 8);
                        rp += 2 + dfg * 4;
                        memcpy(rp, &pbg, 4);
                        rp += dbg * 4;
                        memcpy(rp, &pattr, 2);
                        rp += dattr * 2;
#else
                        rp[0] = (uint8_t)(dfg | (dbg << 1) | (dattr << 2));
                        rp[1] = (uint8_t)rcount;
                        rp += 2;
                        memcpy(rp, &pfg, 4);
                        rp += dfg * 4;
                        memcpy(rp, &pbg, 4);
                        rp += dbg * 4;
                        memcpy(rp, &pattr, 2);
                        rp += dattr * 2;
#endif
                    } else {
                        rp = emit_hoisted_run_slow(r, rp, bfg, bbg, battr, pfg, pbg, pattr, rcount);
                    }
                    bfg = pfg;
                    bbg = pbg;
                    battr = pattr;
                }
                pfg = efg;
                pbg = ebg;
                pattr = attrs;
                rcount = (uint32_t)run;
            } else {
                rcount += (uint32_t)run;
            }
            tp += run;
            p += run;
            cx += run;
            last_char = tp[-1];

            if (WSAP_VTCORE_LIKELY(cx < cols)) {
                if (p + 2 < end && p[0] == '\033' && p[1] == '[') {
                    const char *s2 = parse_sgr_hoisted(p + 2, end, &fg, &bg, &attrs, &inv);
                    if (WSAP_VTCORE_LIKELY(s2 != NULL)) {
                        p = s2;
                        goto after_sgr;
                    }
                    break;
                }
            }
        }

        int eol = 0;
        if (p + 1 < end && p[0] == '\r' && p[1] == '\n')
            eol = 2;
        else if (lnm && p < end && p[0] == '\n')
            eol = 1;

        if (WSAP_VTCORE_LIKELY(eol > 0 && can_scroll && bg == WSAP_VTCORE_COLOR_BG)) {
            if (tp != tp0) {
                r->len = (uint32_t)(rp - r->data);
                pen_set(&r->base, bfg, bbg, battr);
                pen_set(&r->pen, pfg, pbg, pattr);
                r->count = rcount;
                tr->text_len = (uint16_t)(tp - tr->text);
                tr->cells = (uint16_t)cx;
                if (cx > row->len)
                    row->len = (uint16_t)cx;
            }
            row->version++;
            t->cur_bg = WSAP_VTCORE_COLOR_BG;
            t->edge = EDGE_NONE;
            t->cursor_x = 0;
            wsap_vtcore_screen_scroll_up(t);
            p += eol;

            row = raw_row(t, rows - 1);
            tr = &row->text;
            r = &tr->runs;
            row->kind = ROW_TEXT;
            row->len = 0;
            tr->text = tr->storage;
            tr->text_len = 0;
            tr->cells = 0;
            tr->wide = 0;
            tr->fill_to = 0;
            tr->flags = HLINE_NARROW;
            pen_set(&tr->start, WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG, 0);
            r->len = 0;
            r->count = 0;
            bfg = pfg = WSAP_VTCORE_COLOR_FG;
            bbg = pbg = WSAP_VTCORE_COLOR_BG;
            battr = pattr = 0;
            pen_set(&r->base, bfg, bbg, 0);
            pen_set(&r->pen, pfg, pbg, 0);
            tp = tp0 = tr->text;
            rp = r->data;
            rcount = 0;
            cx = 0;

            if (p + 2 < end && p[0] == '\033' && p[1] == '[') {
                const char *s2 = parse_sgr_hoisted(p + 2, end, &fg, &bg, &attrs, &inv);
                if (WSAP_VTCORE_LIKELY(s2 != NULL)) {
                    p = s2;
                    goto after_sgr;
                }
                break;
            }
            if (p < end && (unsigned char)(*p - 0x20) < 0x5f)
                goto after_sgr;
            break;
        }
        break;
    }

    if (p == start_p)
        return p;

    if (tp != tp0) {
        r->len = (uint32_t)(rp - r->data);
        pen_set(&r->base, bfg, bbg, battr);
        pen_set(&r->pen, pfg, pbg, pattr);
        r->count = rcount;
        tr->text_len = (uint16_t)(tp - tr->text);
        tr->cells = (uint16_t)cx;
        if (cx > row->len)
            row->len = (uint16_t)cx;
        row->version++;
        t->last_char = last_char;
        if (WSAP_VTCORE_LIKELY(cx < cols)) {
            t->cursor_x = cx;
            t->edge = EDGE_NONE;
        } else {
            t->cursor_x = cols - 1;
            sc_reach_margin(t);
        }
    } else {
        t->last_char = last_char;
    }
    sync_hoisted_sgr(t, fg, bg, attrs, inv);
    *fg_io = fg;
    *bg_io = bg;
    *flags_pad_io = attrs;
    return p;
}

WSAP_VTCORE_NOINLINE
int wsap_vtcore_try_fast_csi(struct wsap_vtcore *t, const char *buf, size_t rem)
{
    const char *end = buf + rem;
    const char *p = buf;
    const char *esc = buf;
    const int cols = t->cols;
    const int rows = t->rows;
    uint32_t fg = t->cur_fg;
    uint32_t bg = t->cur_bg;
    uint32_t flags_pad = wsap_vtcore_flags_pad(t);

    while (p < end) {
        unsigned char c0 = (unsigned char)*p;
        switch (c0) {
        case 'm':
            if (WSAP_VTCORE_LIKELY(!t->insert_mode && !t->lr_partial && !t->lr_margin_mode &&
                                   t->edge != EDGE_WRAP && t->cur_pad == 0 && t->base_pad == 0 &&
                                   t->cur_ul == 0 && t->underline <= 2 &&
                                   t->cursor_x == raw_row(t, t->cursor_y)->len)) {
                const char *after = try_sgr_text_lines(t, p, end, &fg, &bg, &flags_pad);
                if (after != p) {
                    p = after;
                    if (p + 2 <= end && p[0] == '\033' && p[1] == '[') {
                        esc = p;
                        p += 2;
                        continue;
                    }
                    goto tail;
                }
            }
            reset_sgr(t);
            fg = WSAP_VTCORE_COLOR_FG;
            bg = WSAP_VTCORE_COLOR_BG;
            flags_pad = base_flags_pad_of(t);
            p++;
            goto tail;

        case 'H':
            if (WSAP_VTCORE_EXPECT(t->origin_mode || t->lr_partial, 0)) {
                p = esc;
                goto done;
            }
            sc_move(t, 0, 0);
            p++;
            goto tail;

        case 'C':
            if (WSAP_VTCORE_EXPECT(t->origin_mode || t->lr_partial, 0)) {
                p = esc;
                goto done;
            }
            sc_move(t, t->cursor_x < cols - 1 ? t->cursor_x + 1 : cols - 1, t->cursor_y);
            p++;
            goto tail;

        case 'D':
            if (WSAP_VTCORE_EXPECT(t->origin_mode || t->lr_partial, 0)) {
                p = esc;
                goto done;
            }
            sc_move(t, t->cursor_x > 0 ? t->cursor_x - 1 : 0, t->cursor_y);
            p++;
            goto tail;

        case 'B':
            if (WSAP_VTCORE_EXPECT(t->origin_mode || t->lr_partial ||
                                   t->scroll_top != 0 || t->scroll_bottom != rows - 1, 0)) {
                p = esc;
                goto done;
            }
            sc_move(t, t->cursor_x, t->cursor_y < rows - 1 ? t->cursor_y + 1 : rows - 1);
            p++;
            goto tail;

        case 'A':
            if (WSAP_VTCORE_EXPECT(t->origin_mode || t->lr_partial ||
                                   t->scroll_top != 0 || t->scroll_bottom != rows - 1, 0)) {
                p = esc;
                goto done;
            }
            sc_move(t, t->cursor_x, t->cursor_y > 0 ? t->cursor_y - 1 : 0);
            p++;
            goto tail;

        case 'J':
            t->cur_fg = fg;
            t->cur_bg = bg;
            wsap_vtcore_screen_erase(t, 0);
            p++;
            goto tail;

        case 'K':
            t->cur_fg = fg;
            t->cur_bg = bg;
            wsap_vtcore_screen_erase_line(t, 0);
            p++;
            goto tail;

        case '?': {
            const char *q = p + 1;
            int mode = 0;
            while (q < end && *q >= '0' && *q <= '9') {
                if (mode < 100000)
                    mode = mode * 10 + (*q - '0');
                q++;
            }
            if (q < end && (*q == 'h' || *q == 'l')) {
                bool enabled = (*q == 'h');
                switch (mode) {
                case 25: t->cursor_visible = enabled; break;
                case 2004: t->bracketed_paste = enabled; break;
                case 1: t->application_cursor = enabled; break;
                case 12: t->cursor_blink_mode = enabled; break;
                case 1004: t->focus_events = enabled; break;
                case 7:
                    t->autowrap = enabled;
                    t->edge = EDGE_NONE;
                    break;
                case 2026:
                    if (!enabled) {
                        t->synchronized_output = false;
                    } else if (!t->synchronized_output) {
                        if (!t->graphics_receive && !t->cb.trace && t->feed_cost == 0 &&
                            sync_frame_elidable(q + 1, end)) {
                            t->synchronized_output = true;
                            t->sync_frame++;
                        } else {
                            p = esc;
                            goto done;
                        }
                    }
                    break;
                default:
                    p = esc;
                    goto done;
                }
                p = q + 1;
                goto tail;
            }
            p = esc;
            goto done;
        }

        case '0': case '1': case '2': case '3': case '4':
        case '5': case '6': case '7': case '8': case '9': {
            /* Extended 24-bit / 256-color SGR: 38;2; / 38;5; / 48;2; / 48;5;. */
            if ((c0 == '3' || c0 == '4') && p + 5 <= end &&
                p[1] == '8' && p[2] == ';' && (p[3] == '2' || p[3] == '5') && p[4] == ';') {
                if (WSAP_VTCORE_LIKELY(t->edge != EDGE_WRAP && !t->insert_mode &&
                                       !t->lr_partial && !t->inverse)) {
                    int cx = t->cursor_x;
                    struct srow *row = raw_row(t, t->cursor_y);
                    if (row->kind == ROW_ASCII && cx == row->len && cx < cols)
                        srow_materialize_text(row);
                    if (row->kind == ROW_CELLS && row->len == 0 && cx == 0 &&
                        t->cursor_y == rows - 1 && t->scroll_top == 0 &&
                        t->scroll_bottom == rows - 1 && screen_has_history(t) &&
                        !(row->flags & RF_LINE_SIZE)) {
                        text_append_row(t);
                    } else if (row->kind == ROW_TEXT && row->text.cells == 0 && cx == 0) {
                        text_append_row(t);
                    }
                    if (row->kind == ROW_TEXT && cx == row->text.cells && cx < cols) {
                        bool bad_seq = false;
                        p = try_color_run_text(t, row, p, end, &esc, &fg, &bg, flags_pad, &bad_seq);
                        if (WSAP_VTCORE_EXPECT(bad_seq, 0))
                            goto done;
                        if (p + 2 <= end && p[0] == '\033' && p[1] == '[') {
                            esc = p;
                            p += 2;
                            continue;
                        }
                        goto tail;
                    }
                    if (row->kind == ROW_CELLS && !(row->flags & RF_LINE_SIZE) &&
                        cx <= row->len && cx < cols) {
                        bool bad_seq = false;
                        p = try_color_run_cells(t, row, p, end, &esc, &fg, &bg, flags_pad, &bad_seq);
                        if (WSAP_VTCORE_EXPECT(bad_seq, 0))
                            goto done;
                        if (p + 2 <= end && p[0] == '\033' && p[1] == '[') {
                            esc = p;
                            p += 2;
                            continue;
                        }
                        goto tail;
                    }
                }
                const char *next = parse_color_pair_slow(p, end, &fg, &bg);
                if (!next) {
                    p = esc;
                    goto done;
                }
                p = next;
                if (p < end && (unsigned char)(*p - 0x20) < 0x5f) {
                    int avail = t->edge == EDGE_WRAP ? cols : cols - t->cursor_x;
                    int limit = end - p < (ptrdiff_t)avail ? (int)(end - p) : avail;
                    int run = tail_ascii_run(p, limit);
                    struct text_pen pen = fast_pen(t, fg, bg, flags_pad);
                    if (run == 1 && sc_put1_fast(t, *p, pen)) {
                        p++;
                    } else {
                        t->cur_fg = fg;
                        t->cur_bg = bg;
                        sc_print_ascii(t, p, run);
                        p += run;
                    }
                    if (p + 2 <= end && p[0] == '\033' && p[1] == '[') {
                        esc = p;
                        p += 2;
                        continue;
                    }
                }
                goto tail;
            }

            /* Fast 2-parameter CUP: R;CH with 1- or 2-digit row and column. */
            if (!t->origin_mode && !t->lr_partial && p + 3 < end &&
                (p[1] == ';' || (unsigned)(p[1] - '0') <= 9u)) {
                const char *q = p + 1;
                int ry = (int)(c0 - '0');
                if ((unsigned)(*q - '0') <= 9u) {
                    ry = ry * 10 + (*q - '0');
                    q++;
                }
                if (q + 2 < end && *q == ';') {
                    q++;
                    unsigned d0 = (unsigned)(*q - '0');
                    if (d0 <= 9u) {
                        int rx = (int)d0;
                        q++;
                        if (q < end && (unsigned)(*q - '0') <= 9u) {
                            rx = rx * 10 + (*q - '0');
                            q++;
                        }
                        if (q < end && *q == 'H') {
                            sc_move(t, rx > 0 ? rx - 1 : 0, ry > 0 ? ry - 1 : 0);
                            p = q + 1;
                            goto tail;
                        }
                    }
                }
            }

            /* Hoisted SGR+text streaming for short/paired/prefixed SGR rows. */
            if (((p + 1 < end && p[1] == 'm') ||
                 (p + 2 < end && p[2] == 'm') ||
                 (p + 3 < end && p[3] == 'm') ||
                 ((c0 == '0' || c0 == '1') && p + 2 <= end && p[1] == ';' &&
                  ((p + 4 < end && p[4] == 'm') || is_ext_color(p + 2, end, 0))) ||
                 (c0 == '0' && p + 5 < end && p[1] == '1' && p[2] == ';' && p[5] == 'm') ||
                 (p + 4 < end && p[2] == ';' && p[3] == '1' && p[4] == 'm')) &&
                !t->insert_mode && !t->lr_partial && !t->lr_margin_mode &&
                t->edge != EDGE_WRAP && t->cur_pad == 0 && t->base_pad == 0 &&
                t->cur_ul == 0 && t->underline <= 2 &&
                t->cursor_x == raw_row(t, t->cursor_y)->len) {
                const char *after = try_sgr_text_lines(t, p, end, &fg, &bg, &flags_pad);
                if (after != p) {
                    p = after;
                    if (p + 2 <= end && p[0] == '\033' && p[1] == '[') {
                        esc = p;
                        p += 2;
                        continue;
                    }
                    goto tail;
                }
            }

            /* 1-digit parameter + final byte: 0m, 1m..9m, 0..3J, 0..2K, 1..9 A/B/C/D/P. */
            if (p + 1 < end) {
                char c1 = p[1];
                if (c1 == 'm') {
                    if (c0 == '0') {
                        reset_sgr(t);
                        fg = WSAP_VTCORE_COLOR_FG;
                        bg = WSAP_VTCORE_COLOR_BG;
                        flags_pad = base_flags_pad_of(t);
                        p += 2;
                        goto tail;
                    }
                    if (sgr_attr_on(t, (char)c0, &flags_pad)) {
                        p += 2;
                        goto tail;
                    }
                } else if (c1 == 'J' && c0 <= '3') {
                    t->cur_fg = fg;
                    t->cur_bg = bg;
                    wsap_vtcore_screen_erase(t, c0 - '0');
                    p += 2;
                    goto tail;
                } else if (c1 == 'K' && c0 <= '2') {
                    t->cur_fg = fg;
                    t->cur_bg = bg;
                    wsap_vtcore_screen_erase_line(t, c0 - '0');
                    p += 2;
                    goto tail;
                } else if (!t->origin_mode && !t->lr_partial) {
                    int n = c0 > '0' ? (int)(c0 - '0') : 1;
                    if (c1 == 'C') {
                        sc_move(t, t->cursor_x + n, t->cursor_y);
                        p += 2;
                        goto tail;
                    }
                    if (c1 == 'D') {
                        sc_move(t, t->cursor_x - n, t->cursor_y);
                        p += 2;
                        goto tail;
                    }
                    if (c1 == 'A' && t->scroll_top == 0 && t->scroll_bottom == rows - 1) {
                        sc_move(t, t->cursor_x, t->cursor_y - n);
                        p += 2;
                        goto tail;
                    }
                    if (c1 == 'B' && t->scroll_top == 0 && t->scroll_bottom == rows - 1) {
                        sc_move(t, t->cursor_x, t->cursor_y + n);
                        p += 2;
                        goto tail;
                    }
                    if (c1 == 'P') {
                        t->cur_fg = fg;
                        t->cur_bg = bg;
                        wsap_vtcore_screen_delete_chars(t, n);
                        p += 2;
                        goto tail;
                    }
                }
            }

            /* 2-digit SGR: 30..37m, 39m, 40..47m, 49m, 90..97m, 21..24m, 27m, 29m, 53m, 55m. */
            if (p + 2 < end && p[2] == 'm') {
                if (sgr_color2((char)c0, p[1], &fg, &bg) ||
                    sgr_attr2(t, (char)c0, p[1], &flags_pad)) {
                    p += 3;
                    goto tail;
                }
            }

            /* 3-digit bright background SGR: 100..107m. */
            if (p + 3 < end && p[3] == 'm' && c0 == '1' && p[1] == '0' &&
                (unsigned)(p[2] - '0') < 8) {
                bg = wsap_vtcore_color_index(p[2] - '0' + 8);
                p += 4;
                goto tail;
            }

            /* 2-parameter SGR prefixes & pairs: 0;38/48, 1;38/48, 0;XXm, 1;XXm, 01;XXm, XX;1m. */
            if ((c0 == '0' || c0 == '1') && p + 2 <= end && p[1] == ';') {
                if (is_ext_color(p + 2, end, 0)) {
                    uint32_t nfg = c0 == '0' ? WSAP_VTCORE_COLOR_FG : fg;
                    uint32_t nbg = c0 == '0' ? WSAP_VTCORE_COLOR_BG : bg;
                    const char *next = parse_sgr_colors_fast(p + 2, end, &nfg, &nbg);
                    if (!next) {
                        p = esc;
                        goto done;
                    }
                    if (c0 == '0') {
                        reset_sgr(t);
                        flags_pad = base_flags_pad_of(t);
                    } else {
                        t->bold = true;
                        flags_pad |= CELL_BOLD;
                    }
                    fg = nfg;
                    bg = nbg;
                    p = next;
                    goto tail;
                }
                if (p + 4 < end && p[4] == 'm') {
                    uint32_t nfg = c0 == '0' ? WSAP_VTCORE_COLOR_FG : fg;
                    uint32_t nbg = c0 == '0' ? WSAP_VTCORE_COLOR_BG : bg;
                    if (sgr_color2(p[2], p[3], &nfg, &nbg)) {
                        if (c0 == '0') {
                            reset_sgr(t);
                            flags_pad = base_flags_pad_of(t);
                        } else {
                            t->bold = true;
                            flags_pad |= CELL_BOLD;
                        }
                        fg = nfg;
                        bg = nbg;
                        p += 5;
                        goto tail;
                    }
                }
            }
            if (c0 == '0' && p + 5 < end && p[1] == '1' && p[2] == ';' && p[5] == 'm' &&
                sgr_color2(p[3], p[4], &fg, &bg)) {
                t->bold = true;
                flags_pad |= CELL_BOLD;
                p += 6;
                goto tail;
            }
            if (p + 4 < end && p[2] == ';' && p[3] == '1' && p[4] == 'm' &&
                sgr_color2((char)c0, p[1], &fg, &bg)) {
                t->bold = true;
                flags_pad |= CELL_BOLD;
                p += 5;
                goto tail;
            }

            goto general_csi;
        }

        default:
            goto general_csi;
        }

general_csi:
        if (!t->origin_mode && !t->lr_partial &&
            ((*p >= '0' && *p <= '9') || *p == ';' ||
             *p == 'A' || *p == 'B' || *p == 'C' || *p == 'D' ||
             *p == 'E' || *p == 'F' || *p == 'G' || *p == '`' ||
             *p == 'a' || *p == 'd' || *p == 'e' ||
             *p == 'H' || *p == 'f' || *p == 'm' ||
             *p == 'J' || *p == 'K' || *p == 'X' ||
             *p == 'P' || *p == '@' || *p == 's' || *p == 'u')) {
            const char *q = p;
            int pv[12];
            pv[0] = 0;
            int np = 0;
            while (q < end && ((*q >= '0' && *q <= '9') || *q == ';')) {
                if (*q == ';') {
                    if (np == 11) { q = NULL; break; }
                    np++;
                    pv[np] = 0;
                    q++;
                    continue;
                }
                if (pv[np] < 100000)
                    pv[np] = pv[np] * 10 + (*q - '0');
                q++;
            }
            if (!q || q >= end) {
                p = esc;
                break;
            }
            int nparams = q > p ? np + 1 : 0;
            int n = pv[0] > 0 ? pv[0] : 1;
            int nx = t->cursor_x, ny = t->cursor_y;
            switch (*q) {
            case 'A': ny -= n; goto vmove;
            case 'B': case 'e': ny += n; goto vmove;
            case 'E': ny += n; nx = 0; goto vmove;
            case 'F': ny -= n; nx = 0; goto vmove;
            vmove:
                if (WSAP_VTCORE_EXPECT(t->scroll_top != 0 || t->scroll_bottom != rows - 1, 0)) {
                    p = esc;
                    goto done;
                }
                goto move;
            case 'C': case 'a': nx += n; goto move;
            case 'D': nx -= n; goto move;
            case 'G': case '`': nx = n - 1; goto move;
            case 'd': ny = n - 1; goto move;
            case 'H': case 'f':
                ny = n - 1;
                nx = np && pv[1] > 0 ? pv[1] - 1 : 0;
                goto move;
            move:
                sc_move(t, nx, ny);
                p = q + 1;
                break;
            case 'm': {
                for (int j = 0; j < nparams; j++) {
                    int v = pv[j];
                    switch (v) {
                    case 0:
                        reset_sgr(t);
                        fg = WSAP_VTCORE_COLOR_FG;
                        bg = WSAP_VTCORE_COLOR_BG;
                        flags_pad = base_flags_pad_of(t);
                        break;
                    case 1: t->bold = true; flags_pad |= CELL_BOLD; break;
                    case 2: t->faint = true; flags_pad |= CELL_FAINT; break;
                    case 3: t->italic = true; flags_pad |= CELL_ITALIC; break;
                    case 4:
                        t->underline = 1;
                        flags_pad = (flags_pad & ~(uint32_t)CELL_ANY_UNDERLINE) | CELL_UNDERLINE;
                        break;
                    case 7: t->inverse = true; break;
                    case 9: t->strike = true; flags_pad |= CELL_STRIKE; break;
                    case 21:
                        t->underline = 2;
                        flags_pad = (flags_pad & ~(uint32_t)CELL_ANY_UNDERLINE) | CELL_DOUBLE_UNDERLINE;
                        break;
                    case 22:
                        t->bold = false;
                        t->faint = false;
                        flags_pad &= ~(uint32_t)(CELL_BOLD | CELL_FAINT);
                        break;
                    case 23: t->italic = false; flags_pad &= ~(uint32_t)CELL_ITALIC; break;
                    case 24: t->underline = 0; flags_pad &= ~(uint32_t)CELL_ANY_UNDERLINE; break;
                    case 27: t->inverse = false; break;
                    case 29: t->strike = false; flags_pad &= ~(uint32_t)CELL_STRIKE; break;
                    case 38: case 48: {
                        uint32_t *slot = v == 38 ? &fg : &bg;
                        if (j + 2 < nparams && pv[j + 1] == 5) {
                            if (pv[j + 2] >= 0 && pv[j + 2] <= 255)
                                *slot = wsap_vtcore_color_index(pv[j + 2]);
                            j += 2;
                        } else if (j + 1 < nparams && pv[j + 1] == 2 &&
                                   j + 4 < nparams) {
                            if ((pv[j + 2] | pv[j + 3] | pv[j + 4]) >= 100000) {
                                p = esc;
                                goto done;
                            }
                            *slot = wsap_vtcore_rgb(pv[j + 2], pv[j + 3], pv[j + 4]);
                            j += 4;
                        } else {
                            p = esc;
                            goto done;
                        }
                        break;
                    }
                    case 39: fg = WSAP_VTCORE_COLOR_FG; break;
                    case 49: bg = WSAP_VTCORE_COLOR_BG; break;
                    case 53: t->overline = true; flags_pad |= CELL_OVERLINE; break;
                    case 55: t->overline = false; flags_pad &= ~(uint32_t)CELL_OVERLINE; break;
                    case 5: case 6: case 8: case 25: case 28: case 58: case 59:
                        p = esc;
                        goto done;
                    case 30: case 31: case 32: case 33: case 34: case 35: case 36: case 37:
                        fg = wsap_vtcore_color_index((uint8_t)(v - 30));
                        break;
                    case 40: case 41: case 42: case 43: case 44: case 45: case 46: case 47:
                        bg = wsap_vtcore_color_index((uint8_t)(v - 40));
                        break;
                    case 90: case 91: case 92: case 93: case 94: case 95: case 96: case 97:
                        fg = wsap_vtcore_color_index((uint8_t)(v - 90 + 8));
                        break;
                    case 100: case 101: case 102: case 103: case 104: case 105: case 106: case 107:
                        bg = wsap_vtcore_color_index((uint8_t)(v - 100 + 8));
                        break;
                    default:
                        break;
                    }
                }
                p = q + 1;
                break;
            }
            case 'J':
                t->cur_fg = fg;
                t->cur_bg = bg;
                wsap_vtcore_screen_erase(t, pv[0]);
                p = q + 1;
                break;
            case 'K':
                t->cur_fg = fg;
                t->cur_bg = bg;
                wsap_vtcore_screen_erase_line(t, pv[0]);
                p = q + 1;
                break;
            case 'X':
                t->cur_fg = fg;
                t->cur_bg = bg;
                sc_erase_span(t, t->cursor_y, t->cursor_x,
                              n > cols - t->cursor_x ? cols : t->cursor_x + n);
                p = q + 1;
                break;
            case 'P':
                t->cur_fg = fg;
                t->cur_bg = bg;
                wsap_vtcore_screen_delete_chars(t, n);
                p = q + 1;
                break;
            case '@':
                t->cur_fg = fg;
                t->cur_bg = bg;
                wsap_vtcore_screen_insert_chars(t, n);
                p = q + 1;
                break;
            case 's':
                if (t->lr_margin_mode) {
                    p = esc;
                    goto done;
                }
                t->cur_fg = fg;
                t->cur_bg = bg;
                t->saved = wsap_vtcore_cursor_save(t);
                p = q + 1;
                break;
            case 'u':
                t->cur_fg = fg;
                t->cur_bg = bg;
                sc_restore_cursor(t, &t->saved);
                fg = t->cur_fg;
                bg = t->cur_bg;
                flags_pad = wsap_vtcore_flags_pad(t);
                p = q + 1;
                if (t->origin_mode || t->translate)
                    goto done;
                break;
            default:
                p = esc;
                goto done;
            }
        } else {
            p = esc;
            break;
        }

tail:
        if (p < end && (unsigned char)(*p - 0x20) < 0x5f) {
            if (WSAP_VTCORE_EXPECT(t->edge == EDGE_WRAP, 0)) {
                int limit = end - p < (ptrdiff_t)cols ? (int)(end - p) : cols;
                int run = tail_ascii_run(p, limit);
                t->cur_fg = fg;
                t->cur_bg = bg;
                sc_print_ascii(t, p, run);
                p += run;
            } else {
                int cx = t->cursor_x;
                int avail = cols - cx;
                int limit = end - p < (ptrdiff_t)avail ? (int)(end - p) : avail;
                int run = tail_ascii_run(p, limit);
                struct text_pen tail_pen = fast_pen(t, fg, bg, flags_pad);
                struct srow *row = raw_row(t, t->cursor_y);
                bool def_pen = tail_pen.fg == WSAP_VTCORE_COLOR_FG &&
                               tail_pen.bg == WSAP_VTCORE_COLOR_BG &&
                               tail_pen.sl == 0;
                if (cx == 0 && run >= row->len && def_pen &&
                    !(row->flags & (RF_LINE_SIZE | RF_WRAPPED)) &&
                    !(row->uid & GRAPHICS_ROW_BIT)) {
                    bytes_copy_small(row->ascii, p, run);
                    row->text.text = row->ascii;
                    row->kind = ROW_ASCII;
                    row->len = (uint16_t)run;
                    row->flags &= (uint8_t)RF_MARKS;
                    row->version++;
                    t->last_char = (unsigned char)p[run - 1];
                    sc_text_advance(t, 0, run, cols);
                } else if (row->kind == ROW_ASCII && def_pen && cx <= row->len &&
                           !(row->uid & GRAPHICS_ROW_BIT)) {
                    if (row->text.text != row->ascii) {
                        memcpy(row->ascii, row->text.text, row->len);
                        row->text.text = row->ascii;
                    }
                    bytes_copy_small(row->ascii + cx, p, run);
                    if (cx + run > row->len)
                        row->len = (uint16_t)(cx + run);
                    row->version++;
                    t->last_char = (unsigned char)p[run - 1];
                    sc_text_advance(t, cx, run, avail);
                } else if (row->kind == ROW_TEXT && (row->text.flags & HLINE_NARROW) &&
                           row->text.runs.len == 0 && row->text.fill_to == 0 &&
                           row->text.cells > 0 && cx <= row->text.cells &&
                           tail_pen.fg == row->text.runs.pen.fg &&
                           tail_pen.bg == row->text.runs.pen.bg &&
                           tail_pen.sl == pen_sl(&row->text.runs.pen)) {
                    struct text_row *tr = &row->text;
                    text_row_unshare(tr);
                    sc_graphics_overwrite(t, row, cx, t->cursor_y, run);
                    bytes_copy_small(tr->text + cx, p, run);
                    if (cx + run > tr->cells) {
                        uint16_t nl = (uint16_t)(cx + run);
                        tr->text_len = tr->cells = row->len = nl;
                        tr->runs.count = nl;
                    }
                    row->version++;
                    t->last_char = (unsigned char)p[run - 1];
                    sc_text_advance(t, cx, run, avail);
                } else if (row->kind == ROW_TEXT && cx == row->text.cells && row->text.cells > 0) {
                    struct text_row *tr = &row->text;
                    text_row_unshare(tr);
                    sc_graphics_overwrite(t, row, cx, t->cursor_y, run);
                    bytes_copy_small(tr->text + tr->text_len, p, run);
                    tr->text_len = (uint16_t)(tr->text_len + run);
                    tr->cells = (uint16_t)(tr->cells + run);
                    hist_runs_add_pen(&tr->runs, tail_pen, (uint32_t)run);
                    if (tail_pen.sl >> 16)
                        tr->flags |= HLINE_HAS_LINK;
                    if (tr->cells > row->len)
                        row->len = tr->cells;
                    row->version++;
                    t->last_char = (unsigned char)p[run - 1];
                    sc_text_advance(t, cx, run, avail);
                } else if (row->kind == ROW_CELLS && row->len == 0 && cx == 0 &&
                           t->cursor_y == rows - 1 && t->scroll_top == 0 &&
                           t->scroll_bottom == rows - 1 && screen_has_history(t) &&
                           !(row->flags & RF_LINE_SIZE) &&
                           (rows <= 1 || !(raw_row(t, rows - 2)->flags & RF_WRAPPED))) {
                    struct pen_attr start = pen_attr_default();
                    row->kind = ROW_TEXT;
                    text_row_start(&row->text, &start);
                    sc_graphics_overwrite(t, row, 0, t->cursor_y, run);
                    text_append(row, (const uint8_t *)p, run, run, run, HLINE_NARROW, tail_pen);
                    t->last_char = (unsigned char)p[run - 1];
                    sc_text_advance(t, 0, run, cols);
                } else if (!sc_ascii_fast(t, p, run, tail_pen)) {
                    t->cur_fg = fg;
                    t->cur_bg = bg;
                    sc_print_ascii(t, p, run);
                }
                p += run;
            }
        }
        if (p + 2 <= end && p[0] == '\033' && p[1] == '[') {
            esc = p;
            p += 2;
            continue;
        }
        if (p < end && *p == '\r') {
            sc_cr(t);
            p++;
            if (p < end && *p == '\n') {
                t->cur_fg = fg;
                t->cur_bg = bg;
                sc_linefeed(t, 1);
                p++;
                if (p + 2 <= end && p[0] == '\033' && p[1] == '[') {
                    esc = p;
                    p += 2;
                    continue;
                }
            }
            goto tail;
        }
        if (p < end && *p == '\n') {
            t->cur_fg = fg;
            t->cur_bg = bg;
            sc_linefeed(t, 1);
            if (wsap_vtcore_lnm(t)) sc_cr(t);
            p++;
            if (p + 2 <= end && p[0] == '\033' && p[1] == '[') {
                esc = p;
                p += 2;
                continue;
            }
            goto tail;
        }
        break;
    }
done:
    if (p == end && esc != buf && esc == p - 2)
        p = esc;
    t->cur_fg = fg;
    t->cur_bg = bg;
    if (p > buf)
        return (int)(p - buf);
    return 0;
}
