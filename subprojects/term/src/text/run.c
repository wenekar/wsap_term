#include <assert.h>
#include <stdalign.h>
#include "run.h"
#include "compat.h"
#include "hist/hist.h"
#include "kernels.h"
#include "simd.h"
#include "unicode/utf8.h"

uint8_t wsap_vtcore_unicode_fast_class[65536] = {0};
uint8_t wsap_vtcore_unicode_fast_class_1f[4096];
#define unicode_fast_class wsap_vtcore_unicode_fast_class
#define unicode_fast_class_1f wsap_vtcore_unicode_fast_class_1f

#define WSAP_VTCORE_WIDTH_RUNS_MAX 1024
static uint16_t width_run_lo[WSAP_VTCORE_WIDTH_RUNS_MAX];
static uint16_t width_run_hi[WSAP_VTCORE_WIDTH_RUNS_MAX];
static uint8_t width_run_class[WSAP_VTCORE_WIDTH_RUNS_MAX];
static int width_run_count;

void wsap_vtcore_text_tables_init(void)
{
    wsap_vtcore_text_init_classes(unicode_fast_class, unicode_fast_class_1f);
    for (uint32_t cp = 0; cp < 65536; ) {
        uint8_t k = unicode_fast_class[cp];
        uint32_t lo = cp;
        while (cp < 65536 && unicode_fast_class[cp] == k) cp++;
        if (width_run_count == WSAP_VTCORE_WIDTH_RUNS_MAX) {
            width_run_count = 0;
            break;
        }
        width_run_lo[width_run_count] = (uint16_t)lo;
        width_run_hi[width_run_count] = (uint16_t)(cp - 1);
        width_run_class[width_run_count] = k;
        width_run_count++;
    }
}

static WSAP_VTCORE_MAYBE_UNUSED int width_run_find(uint32_t cp)
{
    int lo = 0, hi = width_run_count - 1;
    while (lo < hi) {
        int mid = lo + (hi - lo + 1) / 2;
        if (width_run_lo[mid] > cp) hi = mid - 1;
        else lo = mid;
    }
    return width_run_count > 0 ? lo : -1;
}

static WSAP_VTCORE_MAYBE_UNUSED uint16_t width_cache_covers_n(const struct width_cache *wc,
                                                       const uint32_t *cp, int lanes)
{
    uint16_t covered = 0;
    for (int l = 0; l < lanes; l++) {
        bool hit = false;
        for (int k = 0; k < WSAP_VTCORE_WIDTH_SLOTS; k++)
            hit |= cp[l] - wc->lo[k] <= wc->span[k];
        covered |= (uint16_t)(hit << l);
    }
    return covered;
}

static WSAP_VTCORE_MAYBE_UNUSED bool width_cache_extend_n(struct width_cache *wc, const uint32_t *cp,
                                                   uint16_t covered, int lanes)
{
    unsigned all = (1u << lanes) - 1u;
    unsigned miss = (unsigned)~covered & all;
    int r = width_run_find(cp[miss ? wsap_vtcore_ctz32(miss) : 0]);
    if (r < 0) return false;
    uint8_t k = width_run_class[r];
    if (k != 1 && k != 2) return false;
    if (k != wc->klass) {
        memset(wc->lo, 0xFF, sizeof(wc->lo));
        memset(wc->span, 0, sizeof(wc->span));
        wc->klass = k;
        wc->next = 0;
    }
    for (int added = 0; added < WSAP_VTCORE_WIDTH_SLOTS; added++) {
        wc->lo[wc->next] = width_run_lo[r];
        wc->span[wc->next] = (uint32_t)(width_run_hi[r] - width_run_lo[r]);
        wc->next = (uint8_t)((wc->next + 1) % WSAP_VTCORE_WIDTH_SLOTS);
        covered = width_cache_covers_n(wc, cp, lanes);
        if (covered == all) return true;
        r = width_run_find(cp[wsap_vtcore_ctz32((unsigned)~covered & all)]);
        if (r < 0 || width_run_class[r] != k) return false;
    }
    return false;
}

#if defined(WSAP_VTCORE_KERNEL_AVX512)

static const uint8_t utf8_3byte_shuffle[64] = {
     2,  1,  0, 48,   5,  4,  3, 48,   8,  7,  6, 48,  11, 10,  9, 48,
    14, 13, 12, 48,  17, 16, 15, 48,  20, 19, 18, 48,  23, 22, 21, 48,
    26, 25, 24, 48,  29, 28, 27, 48,  32, 31, 30, 48,  35, 34, 33, 48,
    38, 37, 36, 48,  41, 40, 39, 48,  44, 43, 42, 48,  47, 46, 45, 48,
};

static const uint8_t utf8_3byte_bits[64] = {
    0xF0, 0xC0, 0xC0, 0xF0, 0xC0, 0xC0, 0xF0, 0xC0, 0xC0, 0xF0, 0xC0, 0xC0,
    0xF0, 0xC0, 0xC0, 0xF0, 0xC0, 0xC0, 0xF0, 0xC0, 0xC0, 0xF0, 0xC0, 0xC0,
    0xF0, 0xC0, 0xC0, 0xF0, 0xC0, 0xC0, 0xF0, 0xC0, 0xC0, 0xF0, 0xC0, 0xC0,
    0xF0, 0xC0, 0xC0, 0xF0, 0xC0, 0xC0, 0xF0, 0xC0, 0xC0, 0xF0, 0xC0, 0xC0,
    0xF0, 0xC0, 0xC0, 0xF0, 0xC0, 0xC0, 0xF0, 0xC0, 0xC0, 0xF0, 0xC0, 0xC0,
    0xF0, 0xC0, 0xC0, 0xF0,
};
static const uint8_t utf8_3byte_want[64] = {
    0xE0, 0x80, 0x80, 0xE0, 0x80, 0x80, 0xE0, 0x80, 0x80, 0xE0, 0x80, 0x80,
    0xE0, 0x80, 0x80, 0xE0, 0x80, 0x80, 0xE0, 0x80, 0x80, 0xE0, 0x80, 0x80,
    0xE0, 0x80, 0x80, 0xE0, 0x80, 0x80, 0xE0, 0x80, 0x80, 0xE0, 0x80, 0x80,
    0xE0, 0x80, 0x80, 0xE0, 0x80, 0x80, 0xE0, 0x80, 0x80, 0xE0, 0x80, 0x80,
    0xE0, 0x80, 0x80, 0xE0, 0x80, 0x80, 0xE0, 0x80, 0x80, 0xE0, 0x80, 0x80,
    0xE0, 0x80, 0x80, 0xE0,
};
#define UTF8_3BYTE_SPAN 0x0000FFFFFFFFFFFFull

WSAP_VTCORE_TARGET_AVX512
static inline __m512i utf8_3byte_decode(__m512i packed)
{
    __m512i b2 = _mm512_and_si512(packed, _mm512_set1_epi32(0x003F));
    __m512i b1 = _mm512_and_si512(_mm512_srli_epi32(packed, 2), _mm512_set1_epi32(0x0FC0));
    __m512i b0 = _mm512_and_si512(_mm512_srli_epi32(packed, 4), _mm512_set1_epi32(0xF000));
    return _mm512_ternarylogic_epi32(b2, b1, b0, 0xFE);
}

struct width_ranges {
    __m512i lo[WSAP_VTCORE_WIDTH_SLOTS];
    __m512i span[WSAP_VTCORE_WIDTH_SLOTS];
};

WSAP_VTCORE_TARGET_AVX512
static inline struct width_ranges width_ranges_load(const struct width_cache *wc)
{
    struct width_ranges r;
    for (int k = 0; k < WSAP_VTCORE_WIDTH_SLOTS; k++) {
        r.lo[k] = _mm512_set1_epi32((int)wc->lo[k]);
        r.span[k] = _mm512_set1_epi32((int)wc->span[k]);
    }
    return r;
}

WSAP_VTCORE_TARGET_AVX512
static inline __mmask16 width_ranges_cover(const struct width_ranges *r, __m512i cps)
{
    __mmask16 covered = 0;
    for (int k = 0; k < WSAP_VTCORE_WIDTH_SLOTS; k++)
        covered |= _mm512_cmple_epu32_mask(_mm512_sub_epi32(cps, r->lo[k]), r->span[k]);
    return covered;
}

WSAP_VTCORE_TARGET_AVX512
static inline void store_wide_cells(uint64_t * restrict dst, __m512i base, __m512i cps)
{
#define WSAP_VTCORE_WIDE_PAIR(k) _mm512_storeu_si512((void *)(dst + 8 * (k)), \
    _mm512_mask_permutexvar_epi32(base, 0x0101, \
        _mm512_setr_epi32((k) * 2, 0, 0, 0, 0, 0, 0, 0, \
                          (k) * 2 + 1, 0, 0, 0, 0, 0, 0, 0), cps))
    WSAP_VTCORE_WIDE_PAIR(0); WSAP_VTCORE_WIDE_PAIR(1); WSAP_VTCORE_WIDE_PAIR(2); WSAP_VTCORE_WIDE_PAIR(3);
    WSAP_VTCORE_WIDE_PAIR(4); WSAP_VTCORE_WIDE_PAIR(5); WSAP_VTCORE_WIDE_PAIR(6); WSAP_VTCORE_WIDE_PAIR(7);
#undef WSAP_VTCORE_WIDE_PAIR
}

WSAP_VTCORE_TARGET_AVX512
static inline void store_narrow_cells(uint64_t * restrict dst, __m512i base, __m512i cps)
{
#define WSAP_VTCORE_NARROW_QUAD(k) _mm512_storeu_si512((void *)(dst + 8 * (k)), \
    _mm512_mask_permutexvar_epi32(base, 0x1111, \
        _mm512_setr_epi32((k) * 4, 0, 0, 0, (k) * 4 + 1, 0, 0, 0, \
                          (k) * 4 + 2, 0, 0, 0, (k) * 4 + 3, 0, 0, 0), cps))
    WSAP_VTCORE_NARROW_QUAD(0); WSAP_VTCORE_NARROW_QUAD(1); WSAP_VTCORE_NARROW_QUAD(2); WSAP_VTCORE_NARROW_QUAD(3);
#undef WSAP_VTCORE_NARROW_QUAD
}

WSAP_VTCORE_TARGET_AVX512
static inline bool classify_3byte_block(__m512i in, struct width_ranges *ranges,
                                       struct width_cache *wc, __m512i *cps)
{
    if (WSAP_VTCORE_EXPECT(_mm512_test_epi8_mask(
            _mm512_xor_si512(in, _mm512_loadu_si512(utf8_3byte_want)),
            _mm512_loadu_si512(utf8_3byte_bits)) & UTF8_3BYTE_SPAN, 0))
        return false;
    *cps = utf8_3byte_decode(_mm512_permutexvar_epi8(_mm512_loadu_si512(utf8_3byte_shuffle), in));
    if (_mm512_cmplt_epu32_mask(*cps, _mm512_set1_epi32((int)WSAP_VTCORE_UTF8_3BYTE_MIN)) ||
        _mm512_cmple_epu32_mask(
            _mm512_sub_epi32(*cps, _mm512_set1_epi32((int)WSAP_VTCORE_UTF8_SURROGATE_LO)),
            _mm512_set1_epi32((int)(WSAP_VTCORE_UTF8_SURROGATE_HI - WSAP_VTCORE_UTF8_SURROGATE_LO))))
        return false;
    __mmask16 covered = width_ranges_cover(ranges, *cps);
    if (WSAP_VTCORE_EXPECT(covered != 0xFFFF || wc->klass == 0, 0)) {
        uint32_t cp[16];
        _mm512_storeu_si512(cp, *cps);
        if (!width_cache_extend_n(wc, cp, covered, 16)) return false;
        *ranges = width_ranges_load(wc);
    }
    return true;
}

WSAP_VTCORE_TARGET_AVX512
static WSAP_VTCORE_NOINLINE int
decode_3byte_blocks(uint64_t * restrict dst, const char * restrict buf, int len, int cols_left,
                   __m512i base_wide_pair, __m512i base_narrow_quad,
                   struct width_cache * restrict wc,
                   int * restrict out_cols, bool * restrict out_wide, uint32_t * restrict last_cp)
{
    struct width_ranges ranges = width_ranges_load(wc);
    uint32_t last = *last_cp;
    int i = 0, cx = 0;

    while (i + 48 <= len && cx + 32 <= cols_left &&
           ((unsigned char)buf[i + 45] & UTF8_LEAD3_MASK) == UTF8_LEAD3_TAG) {
        __m512i in = _mm512_maskz_loadu_epi8(UTF8_3BYTE_SPAN, buf + i);
        __m512i cps;
        if (!classify_3byte_block(in, &ranges, wc, &cps)) break;

        if (wc->klass == 2) {
            store_wide_cells(dst, base_wide_pair, cps);
            dst += 64;
            cx += 32;
            *out_wide = true;
        } else {
            store_narrow_cells(dst, base_narrow_quad, cps);
            dst += 32;
            cx += 16;
        }
        last = (uint32_t)_mm_extract_epi32(_mm512_extracti32x4_epi32(cps, 3), 3);
        i += 48;
    }

    *out_cols = cx;
    *last_cp = last;
    return i;
}

WSAP_VTCORE_TARGET_AVX512
static WSAP_VTCORE_NOINLINE int
text_3byte_blocks(uint8_t * restrict dst, int slack, const char * restrict buf, int len,
                  int cols_left, struct width_cache * restrict wc, int * restrict out_cols,
                  int * restrict out_bytes, bool * restrict last_wide, uint32_t * restrict last_cp)
{
    static const uint8_t spread[64] = {
         0,  0,  1,  2,   0,  3,  4,  5,   0,  6,  7,  8,   0,  9, 10, 11,
         0, 12, 13, 14,   0, 15, 16, 17,   0, 18, 19, 20,   0, 21, 22, 23,
         0, 24, 25, 26,   0, 27, 28, 29,   0, 30, 31, 32,   0, 33, 34, 35,
         0, 36, 37, 38,   0, 39, 40, 41,   0, 42, 43, 44,   0, 45, 46, 47,
    };
    struct width_ranges ranges = width_ranges_load(wc);
    __m512i idx = _mm512_loadu_si512(spread);
    __m512i prefix = _mm512_set1_epi8((char)0xF5);
    uint32_t last = *last_cp;
    int i = 0, cx = 0, o = 0;

    while (i + 48 <= len && cx + 32 <= cols_left && o - cx + 32 <= slack &&
           ((unsigned char)buf[i + 45] & UTF8_LEAD3_MASK) == UTF8_LEAD3_TAG) {
        __m512i in = _mm512_maskz_loadu_epi8(UTF8_3BYTE_SPAN, buf + i);
        __m512i cps;
        if (!classify_3byte_block(in, &ranges, wc, &cps)) break;
        if (wc->klass == 2) {
            __m512i out = _mm512_mask_mov_epi8(_mm512_permutexvar_epi8(idx, in),
                                               0x1111111111111111ull, prefix);
            _mm512_storeu_si512((void *)(dst + o), out);
            o += 64;
            cx += 32;
            *last_wide = true;
        } else {
            _mm512_mask_storeu_epi8(dst + o, UTF8_3BYTE_SPAN, in);
            o += 48;
            cx += 16;
            *last_wide = false;
        }
        last = (uint32_t)_mm_extract_epi32(_mm512_extracti32x4_epi32(cps, 3), 3);
        i += 48;
    }
    *out_cols = cx;
    *out_bytes = o;
    *last_cp = last;
    return i;
}
#endif

#if defined(WSAP_VTCORE_KERNEL_AVX2)
WSAP_VTCORE_TARGET_AVX2
static WSAP_VTCORE_NOINLINE int
text_3byte_blocks_avx2(uint8_t * restrict dst, int slack, const char * restrict buf, int len,
                       int cols_left, struct width_cache * restrict wc, int * restrict out_cols,
                       int * restrict out_bytes, bool * restrict last_wide, uint32_t * restrict last_cp)
{
    const __m256i want = _mm256_setr_epi8(
        (char)0xE0, (char)0x80, (char)0x80, (char)0xE0, (char)0x80, (char)0x80,
        (char)0xE0, (char)0x80, (char)0x80, (char)0xE0, (char)0x80, (char)0x80, 0, 0, 0, 0,
        (char)0xE0, (char)0x80, (char)0x80, (char)0xE0, (char)0x80, (char)0x80,
        (char)0xE0, (char)0x80, (char)0x80, (char)0xE0, (char)0x80, (char)0x80, 0, 0, 0, 0);
    const __m256i bits = _mm256_setr_epi8(
        (char)0xF0, (char)0xC0, (char)0xC0, (char)0xF0, (char)0xC0, (char)0xC0,
        (char)0xF0, (char)0xC0, (char)0xC0, (char)0xF0, (char)0xC0, (char)0xC0, 0, 0, 0, 0,
        (char)0xF0, (char)0xC0, (char)0xC0, (char)0xF0, (char)0xC0, (char)0xC0,
        (char)0xF0, (char)0xC0, (char)0xC0, (char)0xF0, (char)0xC0, (char)0xC0, 0, 0, 0, 0);
    const __m256i shuf = _mm256_setr_epi8(
        2, 1, 0, -1, 5, 4, 3, -1, 8, 7, 6, -1, 11, 10, 9, -1,
        2, 1, 0, -1, 5, 4, 3, -1, 8, 7, 6, -1, 11, 10, 9, -1);
    const __m256i spread = _mm256_setr_epi8(
        -1, 0, 1, 2, -1, 3, 4, 5, -1, 6, 7, 8, -1, 9, 10, 11,
        -1, 0, 1, 2, -1, 3, 4, 5, -1, 6, 7, 8, -1, 9, 10, 11);
    const __m256i prefix = _mm256_setr_epi8(
        (char)0xF5, 0, 0, 0, (char)0xF5, 0, 0, 0, (char)0xF5, 0, 0, 0, (char)0xF5, 0, 0, 0,
        (char)0xF5, 0, 0, 0, (char)0xF5, 0, 0, 0, (char)0xF5, 0, 0, 0, (char)0xF5, 0, 0, 0);
    const __m256i sign = _mm256_set1_epi32((int)0x80000000u);

    __m256i r_lo[WSAP_VTCORE_WIDTH_SLOTS], r_span[WSAP_VTCORE_WIDTH_SLOTS];
    for (int k = 0; k < WSAP_VTCORE_WIDTH_SLOTS; k++) {
        r_lo[k] = _mm256_set1_epi32((int)wc->lo[k]);
        r_span[k] = _mm256_xor_si256(_mm256_set1_epi32((int)wc->span[k]), sign);
    }

    uint32_t last = *last_cp;
    int i = 0, cx = 0, o = 0;

    while (i + 28 <= len && cx + 16 <= cols_left && o - cx + 16 <= slack &&
           ((unsigned char)buf[i + 21] & UTF8_LEAD3_MASK) == UTF8_LEAD3_TAG) {
        __m128i lo = _mm_loadu_si128((const __m128i *)(const void *)(buf + i));
        __m128i hi = _mm_loadu_si128((const __m128i *)(const void *)(buf + i + 12));
        __m256i in = _mm256_set_m128i(hi, lo);
        __m256i tag_bad = _mm256_and_si256(_mm256_xor_si256(in, want), bits);
        if (WSAP_VTCORE_EXPECT(!_mm256_testz_si256(tag_bad, tag_bad), 0))
            break;
        __m256i packed = _mm256_shuffle_epi8(in, shuf);
        __m256i cps = _mm256_or_si256(
            _mm256_or_si256(_mm256_and_si256(packed, _mm256_set1_epi32(0x003F)),
                            _mm256_and_si256(_mm256_srli_epi32(packed, 2), _mm256_set1_epi32(0x0FC0))),
            _mm256_and_si256(_mm256_srli_epi32(packed, 4), _mm256_set1_epi32(0xF000)));
        __m256i bad_cp = _mm256_or_si256(
            _mm256_cmpgt_epi32(_mm256_set1_epi32((int)WSAP_VTCORE_UTF8_3BYTE_MIN), cps),
            _mm256_cmpeq_epi32(_mm256_and_si256(cps, _mm256_set1_epi32(0xF800)),
                               _mm256_set1_epi32((int)WSAP_VTCORE_UTF8_SURROGATE_LO)));
        if (WSAP_VTCORE_EXPECT(!_mm256_testz_si256(bad_cp, bad_cp), 0))
            break;

        __m256i cov = _mm256_setzero_si256();
        for (int k = 0; k < WSAP_VTCORE_WIDTH_SLOTS; k++) {
            __m256i diff = _mm256_xor_si256(_mm256_sub_epi32(cps, r_lo[k]), sign);
            __m256i gt = _mm256_cmpgt_epi32(diff, r_span[k]);
            cov = _mm256_or_si256(cov, _mm256_xor_si256(gt, _mm256_set1_epi32(-1)));
        }
        unsigned mask = (unsigned)_mm256_movemask_ps(_mm256_castsi256_ps(cov));
        if (WSAP_VTCORE_EXPECT(mask != 0xFFu || wc->klass == 0, 0)) {
            alignas(32) uint32_t cp[8];
            _mm256_store_si256((__m256i *)(void *)cp, cps);
            if (!width_cache_extend_n(wc, cp, (uint16_t)mask, 8))
                break;
            for (int k = 0; k < WSAP_VTCORE_WIDTH_SLOTS; k++) {
                r_lo[k] = _mm256_set1_epi32((int)wc->lo[k]);
                r_span[k] = _mm256_xor_si256(_mm256_set1_epi32((int)wc->span[k]), sign);
            }
        }
        if (wc->klass == 2) {
            __m256i out = _mm256_or_si256(_mm256_shuffle_epi8(in, spread), prefix);
            _mm256_storeu_si256((__m256i *)(void *)(dst + o), out);
            o += 32;
            cx += 16;
            *last_wide = true;
        } else {
            _mm_storeu_si128((__m128i *)(void *)(dst + o), lo);
            _mm_storeu_si128((__m128i *)(void *)(dst + o + 12), hi);
            o += 24;
            cx += 8;
            *last_wide = false;
        }
        last = (uint32_t)_mm_extract_epi32(_mm256_extracti128_si256(cps, 1), 3);
        i += 24;
    }
    *out_cols = cx;
    *out_bytes = o;
    *last_cp = last;
    return i;
}
#endif

#if defined(__aarch64__)
static WSAP_VTCORE_NOINLINE int
text_3byte_blocks_neon(uint8_t * restrict dst, int slack, const char * restrict buf, int len,
                       int buf_avail, int cols_left, struct width_cache * restrict wc,
                       int * restrict out_cols, int * restrict out_bytes,
                       bool * restrict last_wide)
{
    static const uint8_t want_a[16] = {
        0xE0, 0x80, 0x80, 0xE0, 0x80, 0x80, 0xE0, 0x80, 0x80, 0xE0, 0x80, 0x80, 0, 0, 0, 0,
    };
    static const uint8_t bits_a[16] = {
        0xF0, 0xC0, 0xC0, 0xF0, 0xC0, 0xC0, 0xF0, 0xC0, 0xC0, 0xF0, 0xC0, 0xC0, 0, 0, 0, 0,
    };
    static const uint8_t shuf_a[16] = {
        2, 1, 0, 0xFF, 5, 4, 3, 0xFF, 8, 7, 6, 0xFF, 11, 10, 9, 0xFF,
    };
    static const uint8_t spread_a[16] = {
        0xFF, 0, 1, 2, 0xFF, 3, 4, 5, 0xFF, 6, 7, 8, 0xFF, 9, 10, 11,
    };
    static const uint8_t prefix_a[16] = {
        0xF5, 0, 0, 0, 0xF5, 0, 0, 0, 0xF5, 0, 0, 0, 0xF5, 0, 0, 0,
    };
    const uint8x16_t want = vld1q_u8(want_a);
    const uint8x16_t bits = vld1q_u8(bits_a);
    const uint8x16_t shuf = vld1q_u8(shuf_a);
    const uint8x16_t spread = vld1q_u8(spread_a);
    const uint8x16_t prefix = vld1q_u8(prefix_a);
    const uint32x4_t m_b2 = vdupq_n_u32(0x003Fu);
    const uint32x4_t m_b1 = vdupq_n_u32(0x0FC0u);
    const uint32x4_t m_b0 = vdupq_n_u32(0xF000u);
    const uint32x4_t v_min3 = vdupq_n_u32(WSAP_VTCORE_UTF8_3BYTE_MIN);
    const uint32x4_t v_sur_mask = vdupq_n_u32(0xF800u);
    const uint32x4_t v_sur_lo = vdupq_n_u32(WSAP_VTCORE_UTF8_SURROGATE_LO);

    uint32x4_t r_lo0 = vdupq_n_u32(wc->lo[0]), r_sp0 = vdupq_n_u32(wc->span[0]);
    uint32x4_t r_lo1 = vdupq_n_u32(wc->lo[1]), r_sp1 = vdupq_n_u32(wc->span[1]);
    uint32x4_t r_lo2 = vdupq_n_u32(wc->lo[2]), r_sp2 = vdupq_n_u32(wc->span[2]);
    uint32x4_t r_lo3 = vdupq_n_u32(wc->lo[3]), r_sp3 = vdupq_n_u32(wc->span[3]);

    int i = 0, cx = 0, o = 0;

    while (i + 24 <= len && i + 28 <= buf_avail && cx + 16 <= cols_left && o - cx + 16 <= slack) {
        uint8x16_t in0 = vld1q_u8((const uint8_t *)buf + i);
        uint8x16_t in1 = vld1q_u8((const uint8_t *)buf + i + 12);
        uint8x16_t tag_bad = vorrq_u8(vandq_u8(veorq_u8(in0, want), bits),
                                      vandq_u8(veorq_u8(in1, want), bits));
        uint32x4_t p0 = vreinterpretq_u32_u8(vqtbl1q_u8(in0, shuf));
        uint32x4_t p1 = vreinterpretq_u32_u8(vqtbl1q_u8(in1, shuf));
        uint32x4_t cps0 = vorrq_u32(
            vorrq_u32(vandq_u32(p0, m_b2), vandq_u32(vshrq_n_u32(p0, 2), m_b1)),
            vandq_u32(vshrq_n_u32(p0, 4), m_b0));
        uint32x4_t cps1 = vorrq_u32(
            vorrq_u32(vandq_u32(p1, m_b2), vandq_u32(vshrq_n_u32(p1, 2), m_b1)),
            vandq_u32(vshrq_n_u32(p1, 4), m_b0));
        uint32x4_t bad = vorrq_u32(
            vorrq_u32(vcltq_u32(cps0, v_min3),
                      vceqq_u32(vandq_u32(cps0, v_sur_mask), v_sur_lo)),
            vorrq_u32(vcltq_u32(cps1, v_min3),
                      vceqq_u32(vandq_u32(cps1, v_sur_mask), v_sur_lo)));
        uint32x4_t cov0 = vorrq_u32(
            vorrq_u32(vcleq_u32(vsubq_u32(cps0, r_lo0), r_sp0),
                      vcleq_u32(vsubq_u32(cps0, r_lo1), r_sp1)),
            vorrq_u32(vcleq_u32(vsubq_u32(cps0, r_lo2), r_sp2),
                      vcleq_u32(vsubq_u32(cps0, r_lo3), r_sp3)));
        uint32x4_t cov1 = vorrq_u32(
            vorrq_u32(vcleq_u32(vsubq_u32(cps1, r_lo0), r_sp0),
                      vcleq_u32(vsubq_u32(cps1, r_lo1), r_sp1)),
            vorrq_u32(vcleq_u32(vsubq_u32(cps1, r_lo2), r_sp2),
                      vcleq_u32(vsubq_u32(cps1, r_lo3), r_sp3)));
        uint32x4_t fail = vorrq_u32(vreinterpretq_u32_u8(tag_bad),
                                    vorrq_u32(bad, vmvnq_u32(vandq_u32(cov0, cov1))));
        if (WSAP_VTCORE_EXPECT(vmaxvq_u32(fail) != 0 || wc->klass == 0, 0)) {
            if (vmaxvq_u8(tag_bad) != 0 || vmaxvq_u32(bad) != 0)
                break;
            alignas(16) uint32_t cp[8];
            vst1q_u32(cp, cps0);
            vst1q_u32(cp + 4, cps1);
            uint16_t covered = width_cache_covers_n(wc, cp, 8);
            bool ok = width_cache_extend_n(wc, cp, covered, 8);
            /* Always resync vectors because width_cache_extend_n mutates wc even on failure. */
            r_lo0 = vdupq_n_u32(wc->lo[0]); r_sp0 = vdupq_n_u32(wc->span[0]);
            r_lo1 = vdupq_n_u32(wc->lo[1]); r_sp1 = vdupq_n_u32(wc->span[1]);
            r_lo2 = vdupq_n_u32(wc->lo[2]); r_sp2 = vdupq_n_u32(wc->span[2]);
            r_lo3 = vdupq_n_u32(wc->lo[3]); r_sp3 = vdupq_n_u32(wc->span[3]);
            if (!ok)
                break;
        }

        if (wc->klass == 2) {
            vst1q_u8(dst + o, vorrq_u8(vqtbl1q_u8(in0, spread), prefix));
            vst1q_u8(dst + o + 16, vorrq_u8(vqtbl1q_u8(in1, spread), prefix));
            o += 32;
            cx += 16;
            *last_wide = true;
        } else {
            vst1q_u8(dst + o, in0);
            vst1q_u8(dst + o + 12, in1);
            o += 24;
            cx += 8;
            *last_wide = false;
        }
        i += 24;
    }

    while (i + 12 <= len && i + 16 <= buf_avail && cx + 8 <= cols_left && o - cx + 8 <= slack) {
        uint8x16_t in = vld1q_u8((const uint8_t *)buf + i);
        uint8x16_t tag_bad = vandq_u8(veorq_u8(in, want), bits);
        uint32x4_t packed = vreinterpretq_u32_u8(vqtbl1q_u8(in, shuf));
        uint32x4_t cps = vorrq_u32(
            vorrq_u32(vandq_u32(packed, m_b2),
                      vandq_u32(vshrq_n_u32(packed, 2), m_b1)),
            vandq_u32(vshrq_n_u32(packed, 4), m_b0));
        uint32x4_t bad_cp = vorrq_u32(
            vcltq_u32(cps, v_min3),
            vceqq_u32(vandq_u32(cps, v_sur_mask), v_sur_lo));
        uint32x4_t cov = vorrq_u32(
            vorrq_u32(vcleq_u32(vsubq_u32(cps, r_lo0), r_sp0),
                      vcleq_u32(vsubq_u32(cps, r_lo1), r_sp1)),
            vorrq_u32(vcleq_u32(vsubq_u32(cps, r_lo2), r_sp2),
                      vcleq_u32(vsubq_u32(cps, r_lo3), r_sp3)));
        uint32x4_t fail = vorrq_u32(vreinterpretq_u32_u8(tag_bad),
                                    vorrq_u32(bad_cp, vmvnq_u32(cov)));
        if (WSAP_VTCORE_EXPECT(vmaxvq_u32(fail) != 0 || wc->klass == 0, 0)) {
            if (vmaxvq_u8(tag_bad) != 0 || vmaxvq_u32(bad_cp) != 0)
                break;
            alignas(16) uint32_t cp[4];
            vst1q_u32(cp, cps);
            uint16_t covered = width_cache_covers_n(wc, cp, 4);
            if (!width_cache_extend_n(wc, cp, covered, 4))
                break;
            r_lo0 = vdupq_n_u32(wc->lo[0]); r_sp0 = vdupq_n_u32(wc->span[0]);
            r_lo1 = vdupq_n_u32(wc->lo[1]); r_sp1 = vdupq_n_u32(wc->span[1]);
            r_lo2 = vdupq_n_u32(wc->lo[2]); r_sp2 = vdupq_n_u32(wc->span[2]);
            r_lo3 = vdupq_n_u32(wc->lo[3]); r_sp3 = vdupq_n_u32(wc->span[3]);
        }

        if (wc->klass == 2) {
            vst1q_u8(dst + o, vorrq_u8(vqtbl1q_u8(in, spread), prefix));
            o += 16;
            cx += 8;
            *last_wide = true;
        } else {
            vst1q_u8(dst + o, in);
            o += 12;
            cx += 4;
            *last_wide = false;
        }
        i += 12;
    }

    *out_cols = cx;
    *out_bytes = o;
    return i;
}
#endif

static inline bool run_is_ep_1f_off(uint32_t off)
{
    return ((wsap_vtcore_ep_1f000[off >> 6] >> (off & 63)) & 1u) != 0;
}

static WSAP_VTCORE_NOINLINE int
run_decode_cluster_cps(const char *buf, int raw_len, uint32_t *out)
{
    int p = 0, n = 0;
    while (p < raw_len && n < WSAP_VTCORE_GRAPHEME_MAX_LEN) {
        uint32_t cp = 0;
        int b = wsap_vtcore_utf8_decode_one(buf + p, (size_t)(raw_len - p), &cp);
        if (b <= 0)
            break;
        out[n++] = cp;
        p += b;
    }
    return n;
}

struct run_cluster_res {
    int scan_i;
    int o;
    int cx;
    int wide_delta;
    bool ok;
    bool hit_max;
};

/* Outlined general grapheme-cluster joiner so the hot UTF-8 loop keeps all
 * scalars in registers without spilling cluster_cps or &prev_cp. */
static WSAP_VTCORE_NOINLINE struct run_cluster_res
run_handle_cluster_slow(uint8_t *restrict dst, int safe_cap,
                        const char *restrict buf, int len, int max_cols,
                        int i, int cx, int prev_out, int prev_in, int prev_w,
                        uint32_t prev_cp, uint32_t cp, int bytes)
{
    bool is_comb = cp >= 0x0300 && cp <= 0x036F;
    bool fast_join = is_comb || cp == 0x200D || cp == 0xFE0F || cp == 0xFE0E;
    if (!fast_join && !wsap_vtcore_cluster_joins(&prev_cp, 1, cp))
        return (struct run_cluster_res){ .ok = false };

    uint32_t cluster_cps[WSAP_VTCORE_GRAPHEME_MAX_LEN];
    cluster_cps[0] = prev_cp;
    cluster_cps[1] = cp;
    int clen = 2;
    int raw_len = (i - prev_in) + bytes;
    int scan_i = i + bytes;
    bool all_comb = is_comb;
    bool hit_max = false;
    while (scan_i < len) {
        unsigned char nb = (unsigned char)buf[scan_i];
        if (nb < 0x80)
            break;
        uint32_t next_cp;
        int nbytes;
        if (nb >= 0xC2 && nb <= 0xDF) {
            if (scan_i + 2 > len)
                break;
            unsigned char c1 = (unsigned char)buf[scan_i + 1];
            if ((c1 & 0xC0) != 0x80)
                break;
            next_cp = ((uint32_t)(nb & 0x1F) << 6) | (uint32_t)(c1 & 0x3F);
            nbytes = 2;
        } else if (nb >= 0xE0 && nb <= 0xEF) {
            if (scan_i + 3 > len)
                break;
            unsigned char c1 = (unsigned char)buf[scan_i + 1];
            unsigned char c2 = (unsigned char)buf[scan_i + 2];
            if ((c1 & 0xC0) != 0x80 || (c2 & 0xC0) != 0x80)
                break;
            next_cp = ((uint32_t)(nb & 0x0F) << 12) | ((uint32_t)(c1 & 0x3F) << 6) |
                      (uint32_t)(c2 & 0x3F);
            if (next_cp < 0x800 || (next_cp & 0xF800) == 0xD800)
                break;
            nbytes = 3;
        } else if (nb >= 0xF0 && nb <= 0xF4) {
            if (scan_i + 4 > len)
                break;
            unsigned char c1 = (unsigned char)buf[scan_i + 1];
            unsigned char c2 = (unsigned char)buf[scan_i + 2];
            unsigned char c3 = (unsigned char)buf[scan_i + 3];
            if ((c1 & 0xC0) != 0x80 || (c2 & 0xC0) != 0x80 || (c3 & 0xC0) != 0x80)
                break;
            next_cp = ((uint32_t)(nb & 0x07) << 18) | ((uint32_t)(c1 & 0x3F) << 12) |
                      ((uint32_t)(c2 & 0x3F) << 6) | (uint32_t)(c3 & 0x3F);
            if (next_cp < 0x10000 || next_cp > 0x10FFFF)
                break;
            nbytes = 4;
        } else {
            break;
        }
        bool next_comb = next_cp >= 0x0300 && next_cp <= 0x036F;
        if (!next_comb && next_cp != 0x200D && next_cp != 0xFE0F && next_cp != 0xFE0E &&
            !wsap_vtcore_cluster_joins(cluster_cps, clen, next_cp))
            break;
        if (clen >= WSAP_VTCORE_GRAPHEME_MAX_LEN) {
            hit_max = true;
            break;
        }
        all_comb &= next_comb;
        cluster_cps[clen++] = next_cp;
        raw_len += nbytes;
        scan_i += nbytes;
    }
    uint16_t pres_flags = 0;
    int new_w = all_comb ? prev_w : wsap_vtcore_cluster_width(cluster_cps, clen, &pres_flags);
    int new_cx = cx - prev_w + new_w;
    int cluster_out = prev_out + 2 + raw_len;
    if (new_cx > max_cols || cluster_out + (max_cols - new_cx) > safe_cap)
        return (struct run_cluster_res){ .ok = false };
    dst[prev_out] = 0xF8;
    dst[prev_out + 1] = (uint8_t)((clen & 0x1f) |
                                  (new_w == 2 ? 0x80 : 0) |
                                  ((pres_flags & CELL_EMOJI) ? 0x40 : 0) |
                                  ((pres_flags & CELL_TEXT) ? 0x20 : 0));
    bytes_copy_small(dst + prev_out + 2, buf + prev_in, raw_len);
    return (struct run_cluster_res){
        .scan_i = scan_i,
        .o = cluster_out,
        .cx = new_cx,
        .wide_delta = new_w - prev_w,
        .ok = true,
        .hit_max = hit_max,
    };
}

static inline uint32_t run_decode_one_unchecked(const uint8_t *p)
{
    uint8_t c = p[0];
    if (c < 0x80u)
        return c;
    if (c < 0xE0u)
        return ((uint32_t)(c & 0x1Fu) << 6) | (uint32_t)(p[1] & 0x3Fu);
    if (c < 0xF0u)
        return ((uint32_t)(c & 0x0Fu) << 12) | ((uint32_t)(p[1] & 0x3Fu) << 6) |
               (uint32_t)(p[2] & 0x3Fu);
    return ((uint32_t)(c & 0x07u) << 18) | ((uint32_t)(p[1] & 0x3Fu) << 12) |
           ((uint32_t)(p[2] & 0x3Fu) << 6) | (uint32_t)(p[3] & 0x3Fu);
}

static inline WSAP_VTCORE_ALWAYS_INLINE struct text_run_bytes
text_run_bytes_core(uint8_t *restrict dst, int out_cap,
                    const char *restrict buf, int len, int buf_avail,
                    int max_cols, uint32_t init_last,
                    struct width_cache *restrict wc,
                    const bool no_ctrl,
                    const bool cap_guaranteed,
                    const bool buf_safe,
                    int *restrict last_cl_in_out,
                    int *restrict last_cl_len_out,
                    const bool need_last)
{
    const uint8_t *const base = (const uint8_t *)buf;
    const uint8_t *p = base;
    const uint8_t *const pend = base + len;
    const uint8_t *const buf_end = base + buf_avail;
    uint8_t *q = dst;
    uint8_t *const q_safe = dst + (out_cap - 16);
    int rem_cols = max_cols;
    int wide_cnt = 0;
    bool has_cluster = false;
    bool cap_safe = cap_guaranteed || (max_cols * 4 <= out_cap - 16);
    const uint8_t *prev_in = NULL;
    int prev_w = 0; /* 0 = not joinable (initial or cluster), 1 = narrow, 2 = wide */
    const uint8_t *const fast_bmp = unicode_fast_class;
    const uint8_t *const fast_1f = unicode_fast_class_1f;
    (void)wc;
    (void)buf_end;
    (void)q_safe;
    (void)cap_safe;
#if defined(WSAP_VTCORE_KERNEL_AVX512)
    bool use_avx512 = wsap_vtcore_use_avx512();
#endif
#if defined(WSAP_VTCORE_KERNEL_AVX2)
    bool use_avx2 = wsap_vtcore_use_avx2();
#endif

    while (p < pend && rem_cols > 0) {
        uint8_t c = *p;
        if (no_ctrl ? (c < 0x80u) : ((unsigned)(c - 0x20u) < 0x5fu)) {
            int avail = (int)(pend - p);
            if (avail > rem_cols)
                avail = rem_cols;
            if (buf_safe || WSAP_VTCORE_LIKELY(p + 8 <= buf_end)) {
                for (;;) {
                    uint64_t w;
                    memcpy(&w, p, 8);
                    uint64_t bad = no_ctrl
                        ? (w & UINT64_C(0x8080808080808080))
                        : ((w | (w - UINT64_C(0x2020202020202020)) |
                            (w + UINT64_C(0x0101010101010101))) &
                           UINT64_C(0x8080808080808080));
                    memcpy(q, &w, 8);
                    if (WSAP_VTCORE_LIKELY(bad != 0)) {
                        int n = wsap_vtcore_ctz64(bad) >> 3;
                        if (n > avail) n = avail;
                        p += n;
                        q += n;
                        rem_cols -= n;
                        prev_in = p - 1;
                        prev_w = 1;
                        break;
                    }
                    int n = avail < 8 ? avail : 8;
                    p += n;
                    q += n;
                    rem_cols -= n;
                    avail -= n;
                    prev_in = p - 1;
                    prev_w = 1;
                    if (avail <= 0 || (!buf_safe && p + 8 > buf_end))
                        break;
                }
                if (p >= pend || rem_cols <= 0)
                    break;
                c = *p;
                if (no_ctrl ? (c < 0x80u) : ((unsigned)(c - 0x20u) < 0x5fu))
                    continue;
            } else {
                int n = 1;
                q[0] = c;
                while (n < avail) {
                    uint8_t nc = p[n];
                    if (no_ctrl ? (nc >= 0x80u) : ((unsigned)(nc - 0x20u) >= 0x5fu))
                        break;
                    q[n] = nc;
                    n++;
                }
                p += n;
                q += n;
                rem_cols -= n;
                prev_in = p - 1;
                prev_w = 1;
                if (p >= pend || rem_cols <= 0)
                    break;
                c = *p;
            }
        }
        if (!no_ctrl && c < 0x20u)
            break;

        uint32_t cp;
        int bytes;

        /* Inline 2-byte UTF-8 (U+0080..U+07FF: never East Asian Wide; width is 0 or 1). */
        if ((unsigned)(c - 0xC2u) <= 0x1Du) {
            for (;;) {
                if (WSAP_VTCORE_EXPECT(p + 2 > pend, 0))
                    goto done;
                uint8_t b1 = p[1];
                if (WSAP_VTCORE_EXPECT((b1 & 0xC0u) != 0x80u, 0))
                    goto done;
                cp = ((uint32_t)(c & 0x1Fu) << 6) | (uint32_t)(b1 & 0x3Fu);
                if (WSAP_VTCORE_EXPECT(fast_bmp[cp] == 0, 0)) {
                    /* Fast path for combining diacritical marks U+0300..U+036F. */
                    if (WSAP_VTCORE_LIKELY(prev_w != 0 && (c == 0xCCu || c == 0xCDu) && cp <= 0x036Fu)) {
                        const uint8_t *sp = p + 2;
                        int clen = 2;
                        while (sp + 2 <= pend && clen < WSAP_VTCORE_GRAPHEME_MAX_LEN) {
                            uint8_t nb = sp[0];
                            if (nb != 0xCCu && nb != 0xCDu)
                                break;
                            uint8_t c1 = sp[1];
                            if (WSAP_VTCORE_EXPECT((c1 & 0xC0u) != 0x80u, 0))
                                break;
                            if (nb == 0xCDu && c1 > 0xAFu)
                                break;
                            sp += 2;
                            clen++;
                        }
                        if (WSAP_VTCORE_LIKELY((sp >= pend || *sp < 0x80u) &&
                                               clen < WSAP_VTCORE_GRAPHEME_MAX_LEN)) {
                            int prev_bytes = (int)(p - prev_in);
                            uint8_t *prev_q = q - prev_bytes - (prev_w == 2);
                            int raw_len = (int)(sp - prev_in);
                            uint8_t *cluster_end = prev_q + 2 + raw_len;
                            if (!cap_guaranteed && WSAP_VTCORE_EXPECT(cluster_end + rem_cols > q_safe, 0))
                                goto done;
                            prev_q[0] = 0xF8u;
                            prev_q[1] = (uint8_t)(clen | (prev_w == 2 ? 0x80u : 0u));
                            if (WSAP_VTCORE_LIKELY(raw_len <= 8 && (buf_safe || prev_in + 8 <= buf_end))) {
                                uint64_t tmp;
                                memcpy(&tmp, prev_in, 8);
                                memcpy(prev_q + 2, &tmp, 8);
                            } else {
                                bytes_copy_small(prev_q + 2, (const char *)prev_in, raw_len);
                            }
                            q = cluster_end;
                            has_cluster = true;
                            if (!cap_guaranteed)
                                cap_safe = false;
                            prev_w = 0;
                            p = sp;
                            break;
                        }
                    }
                    bytes = 2;
                    goto handle_cluster;
                }
                if (!cap_guaranteed && WSAP_VTCORE_EXPECT(!cap_safe, 0) && q + 1 + rem_cols > q_safe)
                    goto done;
                prev_in = p;
                prev_w = 1;
                q[0] = c;
                q[1] = b1;
                q += 2;
                rem_cols--;
                p += 2;
                if (p >= pend || rem_cols <= 0)
                    break;
                c = *p;
                if ((unsigned)(c - 0xC2u) > 0x1Du)
                    break;
            }
            continue;
        }

        /* 3-byte UTF-8 (CJK, Kana, Hangul, box drawing, ZWJ/VS15/VS16). */
        if ((c & UTF8_LEAD3_MASK) == UTF8_LEAD3_TAG) {
            int rem_in = (int)(pend - p);
            int slack = cap_guaranteed ? out_cap : (int)(q_safe - q) - rem_cols;
#if defined(WSAP_VTCORE_KERNEL_AVX512)
            if (rem_in >= 48 && rem_cols >= 32 && slack >= 32 &&
                (p[21] & UTF8_LEAD3_MASK) == UTF8_LEAD3_TAG && use_avx512) {
                int cols, obytes;
                bool lwide = false;
                uint32_t dummy_last = 0;
                int used = text_3byte_blocks(q, slack, (const char *)p, rem_in, rem_cols, wc,
                                             &cols, &obytes, &lwide, &dummy_last);
                if (used) {
                    p += used;
                    rem_cols -= cols;
                    q += obytes;
                    wide_cnt += cols - used / 3;
                    prev_in = p - 3;
                    prev_w = lwide ? 2 : 1;
                    continue;
                }
            }
#endif
#if defined(WSAP_VTCORE_KERNEL_AVX2)
            if (rem_in >= 28 && rem_cols >= 16 && slack >= 16 &&
                (p[9] & UTF8_LEAD3_MASK) == UTF8_LEAD3_TAG && use_avx2) {
                int cols, obytes;
                bool lwide = false;
                uint32_t dummy_last = 0;
                int used = text_3byte_blocks_avx2(q, slack, (const char *)p, rem_in, rem_cols, wc,
                                                  &cols, &obytes, &lwide, &dummy_last);
                if (used) {
                    p += used;
                    rem_cols -= cols;
                    q += obytes;
                    wide_cnt += cols - used / 3;
                    prev_in = p - 3;
                    prev_w = lwide ? 2 : 1;
                    continue;
                }
            }
#endif
#if defined(__aarch64__)
            if (rem_in >= 12 && (buf_safe || (int)(buf_end - p) >= 16) && rem_cols >= 8 && slack >= 8 &&
                (p[9] & UTF8_LEAD3_MASK) == UTF8_LEAD3_TAG) {
                int cols, obytes;
                bool lwide = false;
                int used = text_3byte_blocks_neon(q, slack, (const char *)p, rem_in,
                                                  buf_safe ? rem_in + 8 : (int)(buf_end - p),
                                                  rem_cols, wc, &cols, &obytes, &lwide);
                if (used) {
                    p += used;
                    rem_cols -= cols;
                    q += obytes;
                    wide_cnt += obytes - used;
                    prev_in = p - 3;
                    prev_w = lwide ? 2 : 1;
                    continue;
                }
            }
#endif
            for (;;) {
                if (WSAP_VTCORE_EXPECT(p + 3 > pend, 0))
                    goto done;
                uint8_t b1 = p[1], b2 = p[2];
                if (WSAP_VTCORE_EXPECT((((b1 ^ 0x80u) | (b2 ^ 0x80u)) & 0xC0u) != 0, 0))
                    goto done;
                cp = ((uint32_t)(c & 0x0Fu) << 12) | ((uint32_t)(b1 & 0x3Fu) << 6) | (uint32_t)(b2 & 0x3Fu);
                if (WSAP_VTCORE_EXPECT(cp < 0x800u || (cp & 0xF800u) == 0xD800u, 0))
                    goto done;
                uint8_t w = fast_bmp[cp];
                if (WSAP_VTCORE_EXPECT(w == 0, 0)) {
                    bytes = 3;
                    if (WSAP_VTCORE_LIKELY(prev_w != 0 && (cp == 0x200Du || cp == 0xFE0Fu) &&
                                           prev_in[0] == 0xF0u && prev_in[1] == 0x9Fu)) {
                        uint32_t off = (((uint32_t)prev_in[2] & 0x3Fu) << 6) | ((uint32_t)prev_in[3] & 0x3Fu);
                        if (run_is_ep_1f_off(off))
                            goto fast_emoji_cluster;
                    }
                    goto handle_cluster;
                }
                if (WSAP_VTCORE_EXPECT(w > rem_cols, 0))
                    goto done;
                if (!cap_guaranteed && WSAP_VTCORE_EXPECT(!cap_safe, 0) &&
                    q + 3 + (w == 2) + (rem_cols - w) > q_safe)
                    goto done;
                prev_in = p;
                prev_w = w;
                if (w == 2) {
                    uint32_t w4 = 0xF5u | ((uint32_t)c << 8) | ((uint32_t)b1 << 16) | ((uint32_t)b2 << 24);
                    memcpy(q, &w4, 4);
                    q += 4;
                    wide_cnt++;
                } else {
                    q[0] = c;
                    q[1] = b1;
                    q[2] = b2;
                    q += 3;
                }
                rem_cols -= w;
                p += 3;
                if (p >= pend || rem_cols <= 0)
                    break;
                c = *p;
                if ((c & UTF8_LEAD3_MASK) != UTF8_LEAD3_TAG)
                    break;
            }
            continue;
        }

        /* 4-byte UTF-8 (SMP emoji, symbols, supplementary CJK). */
        if ((unsigned)(c - 0xF0u) <= 4u) {
            if (WSAP_VTCORE_EXPECT(p + 4 > pend, 0))
                break;
            uint8_t b1 = p[1], b2 = p[2], b3 = p[3];
            if (WSAP_VTCORE_EXPECT((((b1 ^ 0x80u) | (b2 ^ 0x80u) | (b3 ^ 0x80u)) & 0xC0u) != 0, 0))
                break;
            cp = ((uint32_t)(c & 0x07u) << 18) | ((uint32_t)(b1 & 0x3Fu) << 12) |
                 ((uint32_t)(b2 & 0x3Fu) << 6) | (uint32_t)(b3 & 0x3Fu);
            if (WSAP_VTCORE_EXPECT(cp < 0x10000u || cp > 0x10FFFFu, 0))
                break;
            bytes = 4;
            int w;
            if (WSAP_VTCORE_LIKELY((cp >> 12) == 0x1Fu)) {
                w = fast_1f[cp & 0xFFFu];
                if (WSAP_VTCORE_EXPECT(w == 0, 0)) {
                    if (prev_w != 0 && cp >= 0x1F3FBu && cp <= 0x1F3FFu &&
                        prev_in[0] == 0xF0u && prev_in[1] == 0x9Fu) {
                        uint32_t off = (((uint32_t)prev_in[2] & 0x3Fu) << 6) | ((uint32_t)prev_in[3] & 0x3Fu);
                        if (run_is_ep_1f_off(off))
                            goto fast_emoji_cluster;
                    }
                    goto handle_cluster;
                }
            } else {
                w = wsap_vtcore_text_class(cp);
                if (WSAP_VTCORE_EXPECT(w <= 0 || wsap_vtcore_text_contextual(cp), 0))
                    goto handle_cluster;
            }
            if (WSAP_VTCORE_EXPECT(w > rem_cols, 0))
                break;
            if (!cap_guaranteed && WSAP_VTCORE_EXPECT(!cap_safe, 0) &&
                q + 4 + (w == 2) + (rem_cols - w) > q_safe)
                break;
            prev_in = p;
            prev_w = w;
            if (w == 2) {
                *q++ = 0xF5u;
                wide_cnt++;
            }
            memcpy(q, p, 4);
            q += 4;
            rem_cols -= w;
            p += 4;
            continue;
        }
        break;

    fast_emoji_cluster: {
        const uint8_t *sp = p + bytes;
        int clen = 2;
        bool need_ep = (cp == 0x200Du);
        bool ok = true;
        while (sp < pend && clen < WSAP_VTCORE_GRAPHEME_MAX_LEN) {
            uint8_t nb = sp[0];
            if (nb < 0x80u)
                break;
            if (nb == 0xE2u && sp + 3 <= pend && sp[1] == 0x80u && sp[2] == 0x8Du) {
                if (need_ep) {
                    ok = false;
                    break;
                }
                sp += 3;
                clen++;
                need_ep = true;
                continue;
            }
            if (nb == 0xEFu && sp + 3 <= pend && sp[1] == 0xB8u && sp[2] == 0x8Fu) {
                sp += 3;
                clen++;
                need_ep = false;
                continue;
            }
            if (nb == 0xF0u && sp + 4 <= pend && sp[1] == 0x9Fu) {
                uint8_t c2 = sp[2], c3 = sp[3];
                if ((((c2 ^ 0x80u) | (c3 ^ 0x80u)) & 0xC0u) == 0) {
                    uint32_t off = (((uint32_t)c2 & 0x3Fu) << 6) | ((uint32_t)c3 & 0x3Fu);
                    if (off >= 0x3FBu && off <= 0x3FFu) {
                        sp += 4;
                        clen++;
                        need_ep = false;
                        continue;
                    }
                    if (need_ep && run_is_ep_1f_off(off)) {
                        sp += 4;
                        clen++;
                        need_ep = false;
                        continue;
                    }
                    if (!need_ep && fast_1f[off] > 0)
                        break;
                }
            }
            ok = false;
            break;
        }
        if (WSAP_VTCORE_LIKELY(ok && clen < WSAP_VTCORE_GRAPHEME_MAX_LEN)) {
            int new_rem = rem_cols + prev_w - 2;
            int prev_bytes = (int)(p - prev_in);
            uint8_t *prev_q = q - prev_bytes - (prev_w == 2);
            int raw_len = (int)(sp - prev_in);
            uint8_t *cluster_end = prev_q + 2 + raw_len;
            if (WSAP_VTCORE_EXPECT(new_rem < 0, 0))
                break;
            if (!cap_guaranteed && WSAP_VTCORE_EXPECT(cluster_end + new_rem > q_safe, 0))
                break;
            prev_q[0] = 0xF8u;
            prev_q[1] = (uint8_t)(clen | 0xC0u);
            bytes_copy_small(prev_q + 2, (const char *)prev_in, raw_len);
            q = cluster_end;
            rem_cols = new_rem;
            wide_cnt += 2 - prev_w;
            has_cluster = true;
            if (!cap_guaranteed)
                cap_safe = false;
            prev_w = 0;
            p = sp;
            continue;
        }
    }

    handle_cluster: {
        if (prev_w == 0)
            break;
        int i_pos = (int)(p - base);
        int prev_in_off = (int)(prev_in - base);
        int prev_out_off = (int)(q - dst) - (i_pos - prev_in_off) - (prev_w == 2);
        uint32_t prev_cp = run_decode_one_unchecked(prev_in);
        struct run_cluster_res cr = run_handle_cluster_slow(
            dst, out_cap - 16, buf, len, max_cols, i_pos, max_cols - rem_cols,
            prev_out_off, prev_in_off, prev_w, prev_cp, cp, bytes);
        if (!cr.ok)
            break;
        q = dst + cr.o;
        rem_cols = max_cols - cr.cx;
        wide_cnt += cr.wide_delta;
        has_cluster = true;
        if (!cap_guaranteed)
            cap_safe = false;
        prev_w = 0;
        p = base + cr.scan_i;
        if (cr.hit_max)
            break;
    }
    }
done:;
    int cx = max_cols - rem_cols;
    int o = (int)(q - dst);
    if (last_cl_in_out) {
        if (prev_w == 0 && has_cluster && prev_in != NULL) {
            *last_cl_in_out = (int)(prev_in - base);
            *last_cl_len_out = (int)(p - prev_in);
        } else {
            *last_cl_in_out = -1;
            *last_cl_len_out = 0;
        }
    }
    uint32_t out_last = init_last;
    if (need_last && prev_in != NULL && prev_w != 0)
        out_last = run_decode_one_unchecked(prev_in);
    int chars = cx - wide_cnt;
    return (struct text_run_bytes){ (int)(p - base), cx, o, chars, out_last, wide_cnt > 0, o == cx, has_cluster };
}

WSAP_VTCORE_NOINLINE
struct text_run_bytes wsap_vtcore_text_run_bytes(uint8_t *restrict dst, int out_cap,
                                          const char *restrict buf, int len,
                                          int max_cols, uint32_t last,
                                          struct width_cache *restrict wc,
                                          uint32_t *restrict last_cluster,
                                          int *restrict last_cluster_len)
{
    if (last_cluster_len)
        *last_cluster_len = 0;
    if (WSAP_VTCORE_EXPECT(needs_cluster_context(last) || out_cap < 16, 0))
        return (struct text_run_bytes){ .last = last, .narrow = true };
    int cl_in = -1, cl_len = 0;
    struct text_run_bytes r = text_run_bytes_core(
        dst, out_cap, buf, len, len, max_cols, last, wc, false, false, false, &cl_in, &cl_len, true);
    if (cl_in >= 0 && last_cluster_len) {
        uint32_t tmp[WSAP_VTCORE_GRAPHEME_MAX_LEN];
        uint32_t *target = last_cluster ? last_cluster : tmp;
        *last_cluster_len = run_decode_cluster_cps(buf + cl_in, cl_len, target);
    }
    return r;
}

WSAP_VTCORE_NOINLINE
int wsap_vtcore_text_run_utf8_lines(uint8_t *restrict out_data,
                                    struct hist_utf8_line *restrict meta,
                                    const char *restrict buf, int buf_len,
                                    const uint16_t *restrict ends, int count,
                                    int term, int cols, int line_cap,
                                    struct width_cache *restrict wc,
                                    uint32_t *restrict last_cp_io,
                                    uint32_t *restrict last_cluster,
                                    int *restrict last_cluster_len)
{
    uint32_t out_pos = 0;
    int last_nonempty = -1;
    int valid = 0;
    const int fast_max_len = (line_cap - 16 - cols) / 2;
    const int safe_end = buf_len - 8;
    for (; valid < count; valid++) {
        int start = ends[valid];
        int end_off = ends[valid + 1];
        int line_len = end_off - start - term;
        if (WSAP_VTCORE_EXPECT(line_len == 0, 0)) {
            meta[valid] = (struct hist_utf8_line){
                .off = out_pos,
                .text_len = 0,
                .cells = 0,
                .wide = 0,
                .flags = HLINE_NARROW,
            };
            continue;
        }
        struct text_run_bytes r;
        if (WSAP_VTCORE_LIKELY(line_len <= fast_max_len && end_off <= safe_end)) {
            r = text_run_bytes_core(
                out_data + out_pos, line_cap, buf + start, line_len, line_len + 8,
                cols, 0, wc, true, true, true, NULL, NULL, false);
        } else {
            r = wsap_vtcore_text_run_bytes(
                out_data + out_pos, line_cap, buf + start, line_len, cols, 0, wc, NULL, NULL);
        }
        if (WSAP_VTCORE_EXPECT(r.bytes != line_len, 0))
            break;
        meta[valid] = (struct hist_utf8_line){
            .off = out_pos,
            .text_len = (uint16_t)r.out,
            .cells = (uint16_t)r.cols,
            .wide = (uint16_t)(r.cols - r.chars),
            .flags = (uint8_t)((r.narrow ? HLINE_NARROW : 0) |
                               (r.wide ? HLINE_HAS_WIDE : 0) |
                               (r.has_cluster ? HLINE_HAS_CLUSTER : 0)),
        };
        out_pos += (uint32_t)r.out;
        last_nonempty = valid;
    }
    if (last_cluster_len)
        *last_cluster_len = 0;
    if (last_nonempty >= 0) {
        int start = ends[last_nonempty];
        int line_len = ends[last_nonempty + 1] - start - term;
        struct text_run_bytes r = wsap_vtcore_text_run_bytes(
            out_data + meta[last_nonempty].off, line_cap, buf + start, line_len,
            cols, 0, wc, last_cluster, last_cluster_len);
        if (!last_cluster_len || *last_cluster_len == 0)
            *last_cp_io = r.last;
    }
    return valid;
}

#if defined(WSAP_VTCORE_KERNEL_AVX512)
WSAP_VTCORE_TARGET_AVX512
static inline __m512i wide_pair_base(uint32_t fg, uint32_t bg, uint32_t flags)
{
    return _mm512_setr_epi32(
        0, fg, bg, flags | CELL_WIDE,
        0, fg, bg, (flags & ~CELL_WIDE) | CELL_TRAIL,
        0, fg, bg, flags | CELL_WIDE,
        0, fg, bg, (flags & ~CELL_WIDE) | CELL_TRAIL);
}

WSAP_VTCORE_TARGET_AVX512
static inline int try_3byte_blocks(uint64_t * restrict dst, const char * restrict buf,
                                  int len, int cols_left, uint32_t fg, uint32_t bg,
                                  uint32_t flags, struct width_cache * restrict wc,
                                  int * restrict out_cols, bool * restrict out_wide,
                                  uint32_t * restrict last_cp)
{
    *out_cols = 0;
    if (len < 48 || cols_left < 32) return 0;
    if (((unsigned char)buf[0] & UTF8_LEAD3_MASK) != UTF8_LEAD3_TAG) return 0;
    if (((unsigned char)buf[21] & UTF8_LEAD3_MASK) != UTF8_LEAD3_TAG) return 0;
    if (((unsigned char)buf[45] & UTF8_LEAD3_MASK) != UTF8_LEAD3_TAG) return 0;
    __m512i base_narrow_quad = _mm512_broadcast_i32x4(_mm_set_epi32((int)flags, (int)bg, (int)fg, 0));
    return decode_3byte_blocks(dst, buf, len, cols_left, wide_pair_base(fg, bg, flags),
                              base_narrow_quad, wc, out_cols, out_wide, last_cp);
}

WSAP_VTCORE_TARGET_AVX512
static inline void store_wide_pair(uint64_t *dst, uint32_t fg, uint32_t bg, uint32_t flags,
                                   uint32_t cp, uint32_t next_cp)
{
    __m512i cells = _mm512_mask_set1_epi32(wide_pair_base(fg, bg, flags), 0x0001, (int)cp);
    cells = _mm512_mask_set1_epi32(cells, 0x0100, (int)next_cp);
    _mm512_storeu_si512((void *)dst, cells);
}
#endif

struct cell_bases {
#if defined(__x86_64__) || defined(_M_X64)
    __m128i cell, wide, trail;
#elif defined(__aarch64__)
    uint32x4_t cell, wide, trail;
#else
    uint64_t fg_shifted, high, high_wide, high_trail;
#endif
};

static inline struct cell_bases cell_bases_make(uint32_t fg, uint32_t bg, uint32_t flags)
{
    struct cell_bases b;
#if defined(__x86_64__) || defined(_M_X64)
    b.cell = _mm_set_epi32(flags, bg, fg, 0);
    b.wide = _mm_set_epi32(flags | CELL_WIDE, bg, fg, 0);
    b.trail = _mm_set_epi32((flags & ~CELL_WIDE) | CELL_TRAIL, bg, fg, 0);
#elif defined(__aarch64__)
    b.cell = (uint32x4_t){ 0, fg, bg, (uint32_t)flags };
    b.wide = (uint32x4_t){ 0, fg, bg, (uint32_t)(flags | CELL_WIDE) };
    b.trail = (uint32x4_t){ 0, fg, bg,
        (uint32_t)((flags & ~CELL_WIDE) | CELL_TRAIL) };
#else
    b.fg_shifted = (uint64_t)fg << 32;
    b.high = ((uint64_t)flags << 32) | bg;
    b.high_wide = ((uint64_t)(flags | CELL_WIDE) << 32) | bg;
    b.high_trail = ((uint64_t)((flags & ~CELL_WIDE) | CELL_TRAIL) << 32) | bg;
#endif
    return b;
}

static inline uint64_t *store_cell(uint64_t * restrict dst,
                                   const struct cell_bases *b, uint32_t cp)
{
#if defined(__x86_64__) || defined(_M_X64)
    _mm_storeu_si128((__m128i *)dst, _mm_or_si128(b->cell, _mm_cvtsi32_si128(cp)));
#elif defined(__aarch64__)
    vst1q_u32((uint32_t *)(void *)dst, vsetq_lane_u32(cp, b->cell, 0));
#else
    dst[0] = b->fg_shifted | cp;
    dst[1] = b->high;
#endif
    return dst + 2;
}

static inline uint64_t *store_cell_wide(uint64_t * restrict dst,
                                        const struct cell_bases *b, uint32_t cp)
{
#if defined(__x86_64__) || defined(_M_X64)
    _mm_storeu_si128((__m128i *)dst, _mm_or_si128(b->wide, _mm_cvtsi32_si128(cp)));
    _mm_storeu_si128((__m128i *)(dst + 2), b->trail);
#elif defined(__aarch64__)
    vst1q_u32((uint32_t *)(void *)dst, vsetq_lane_u32(cp, b->wide, 0));
    vst1q_u32((uint32_t *)(void *)(dst + 2), b->trail);
#else
    dst[0] = b->fg_shifted | cp;
    dst[1] = b->high_wide;
    dst[2] = b->fg_shifted;
    dst[3] = b->high_trail;
#endif
    return dst + 4;
}

#if defined(WSAP_VTCORE_KERNEL_AVX2)
WSAP_VTCORE_TARGET_AVX2
static inline int decode_3byte_quads(uint64_t **dst_io, const char *buf, int len,
                                     int cols_left, const struct cell_bases *b,
                                     int *out_cols, uint32_t *last)
{
    const __m128i want = _mm_setr_epi8((char)0xE0, (char)0x80, (char)0x80,
                                       (char)0xE0, (char)0x80, (char)0x80,
                                       (char)0xE0, (char)0x80, (char)0x80,
                                       (char)0xE0, (char)0x80, (char)0x80, 0, 0, 0, 0);
    const __m128i bits = _mm_setr_epi8((char)0xF0, (char)0xC0, (char)0xC0,
                                       (char)0xF0, (char)0xC0, (char)0xC0,
                                       (char)0xF0, (char)0xC0, (char)0xC0,
                                       (char)0xF0, (char)0xC0, (char)0xC0, 0, 0, 0, 0);
    const __m128i shuffle = _mm_setr_epi8(2, 1, 0, -1, 5, 4, 3, -1,
                                          8, 7, 6, -1, 11, 10, 9, -1);
    uint64_t *dst = *dst_io;
    int i = 0, cx = 0;
    while (i + 16 <= len && cx + 8 <= cols_left) {
        __m128i in = _mm_loadu_si128((const __m128i *)(buf + i));
        __m128i ok = _mm_cmpeq_epi8(_mm_and_si128(_mm_xor_si128(in, want), bits),
                                    _mm_setzero_si128());
        if (_mm_movemask_epi8(ok) != 0xFFFF)
            break;
        __m128i packed = _mm_shuffle_epi8(in, shuffle);
        __m128i cps = _mm_or_si128(
            _mm_or_si128(_mm_and_si128(packed, _mm_set1_epi32(0x003F)),
                         _mm_and_si128(_mm_srli_epi32(packed, 2), _mm_set1_epi32(0x0FC0))),
            _mm_and_si128(_mm_srli_epi32(packed, 4), _mm_set1_epi32(0xF000)));
        __m128i bad = _mm_or_si128(
            _mm_cmplt_epi32(cps, _mm_set1_epi32((int)WSAP_VTCORE_UTF8_3BYTE_MIN)),
            _mm_cmpeq_epi32(_mm_and_si128(cps, _mm_set1_epi32(0xF800)),
                            _mm_set1_epi32((int)WSAP_VTCORE_UTF8_SURROGATE_LO)));
        if (_mm_movemask_epi8(bad))
            break;
        alignas(16) uint32_t cp[4];
        _mm_store_si128((__m128i *)cp, cps);
        uint8_t k0 = unicode_fast_class[cp[0]], k1 = unicode_fast_class[cp[1]];
        uint8_t k2 = unicode_fast_class[cp[2]], k3 = unicode_fast_class[cp[3]];
        if (!k0 || !k1 || !k2 || !k3)
            break;
        if (k0 == 1) { dst = store_cell(dst, b, cp[0]); cx++; }
        else { dst = store_cell_wide(dst, b, cp[0]); cx += 2; }
        if (k1 == 1) { dst = store_cell(dst, b, cp[1]); cx++; }
        else { dst = store_cell_wide(dst, b, cp[1]); cx += 2; }
        if (k2 == 1) { dst = store_cell(dst, b, cp[2]); cx++; }
        else { dst = store_cell_wide(dst, b, cp[2]); cx += 2; }
        if (k3 == 1) { dst = store_cell(dst, b, cp[3]); cx++; }
        else { dst = store_cell_wide(dst, b, cp[3]); cx += 2; }
        *last = cp[3];
        i += 12;
    }
    *dst_io = dst;
    *out_cols = cx;
    return i;
}
#endif

#if defined(__aarch64__)
static inline int decode_3byte_quads_neon(uint64_t **dst_io, const char *buf, int len,
                                          int cols_left, const struct cell_bases *b,
                                          int *out_cols, uint32_t *last)
{
    static const uint8_t want_a[16] = {
        0xE0, 0x80, 0x80, 0xE0, 0x80, 0x80, 0xE0, 0x80, 0x80, 0xE0, 0x80, 0x80, 0, 0, 0, 0,
    };
    static const uint8_t bits_a[16] = {
        0xF0, 0xC0, 0xC0, 0xF0, 0xC0, 0xC0, 0xF0, 0xC0, 0xC0, 0xF0, 0xC0, 0xC0, 0, 0, 0, 0,
    };
    static const uint8_t shuf_a[16] = {
        2, 1, 0, 0xFF, 5, 4, 3, 0xFF, 8, 7, 6, 0xFF, 11, 10, 9, 0xFF,
    };
    const uint8x16_t want = vld1q_u8(want_a);
    const uint8x16_t bits = vld1q_u8(bits_a);
    const uint8x16_t shuf = vld1q_u8(shuf_a);
    const uint32x4_t m_b2 = vdupq_n_u32(0x003Fu);
    const uint32x4_t m_b1 = vdupq_n_u32(0x0FC0u);
    const uint32x4_t m_b0 = vdupq_n_u32(0xF000u);
    const uint32x4_t v_min3 = vdupq_n_u32(WSAP_VTCORE_UTF8_3BYTE_MIN);
    const uint32x4_t v_sur_mask = vdupq_n_u32(0xF800u);
    const uint32x4_t v_sur_lo = vdupq_n_u32(WSAP_VTCORE_UTF8_SURROGATE_LO);

    uint64_t *dst = *dst_io;
    int i = 0, cx = 0;
    while (i + 16 <= len && cx + 8 <= cols_left) {
        uint8x16_t in = vld1q_u8((const uint8_t *)buf + i);
        if (WSAP_VTCORE_EXPECT(vmaxvq_u8(vandq_u8(veorq_u8(in, want), bits)) != 0, 0))
            break;
        uint32x4_t packed = vreinterpretq_u32_u8(vqtbl1q_u8(in, shuf));
        uint32x4_t cps = vorrq_u32(
            vorrq_u32(vandq_u32(packed, m_b2),
                      vandq_u32(vshrq_n_u32(packed, 2), m_b1)),
            vandq_u32(vshrq_n_u32(packed, 4), m_b0));
        uint32x4_t bad = vorrq_u32(
            vcltq_u32(cps, v_min3),
            vceqq_u32(vandq_u32(cps, v_sur_mask), v_sur_lo));
        if (WSAP_VTCORE_EXPECT(vmaxvq_u32(bad) != 0, 0))
            break;
        alignas(16) uint32_t cp[4];
        vst1q_u32(cp, cps);
        uint8_t k0 = unicode_fast_class[cp[0]], k1 = unicode_fast_class[cp[1]];
        uint8_t k2 = unicode_fast_class[cp[2]], k3 = unicode_fast_class[cp[3]];
        if (!k0 || !k1 || !k2 || !k3)
            break;
        if (k0 == 1) { dst = store_cell(dst, b, cp[0]); cx++; }
        else { dst = store_cell_wide(dst, b, cp[0]); cx += 2; }
        if (k1 == 1) { dst = store_cell(dst, b, cp[1]); cx++; }
        else { dst = store_cell_wide(dst, b, cp[1]); cx += 2; }
        if (k2 == 1) { dst = store_cell(dst, b, cp[2]); cx++; }
        else { dst = store_cell_wide(dst, b, cp[2]); cx += 2; }
        if (k3 == 1) { dst = store_cell(dst, b, cp[3]); cx++; }
        else { dst = store_cell_wide(dst, b, cp[3]); cx += 2; }
        *last = cp[3];
        i += 12;
    }
    *dst_io = dst;
    *out_cols = cx;
    return i;
}
#endif

static inline WSAP_VTCORE_ALWAYS_INLINE struct text_run_result
text_run_body(struct cell *restrict row, const char *restrict buf, int len, int max_cols,
              uint32_t fg, uint32_t bg, uint32_t flags, uint32_t last,
              struct width_cache *restrict wc, int isa)
{
    int i = 0;
    int cx = 0;
    bool wide = false;
    if (WSAP_VTCORE_EXPECT(needs_cluster_context(last), 0))
        return (struct text_run_result){0, 0, last, false};

    const struct cell_bases bases = cell_bases_make(fg, bg, flags);
    uint64_t *dst = (uint64_t *)row;
    (void)wc;
    (void)isa;

#if defined(WSAP_VTCORE_KERNEL_AVX512)
    if (isa == WSAP_VTCORE_ISA_AVX512) {
        int cols;
        i += try_3byte_blocks(dst, buf, len, max_cols, fg, bg, flags, wc, &cols, &wide, &last);
        cx += cols;
        dst += 2 * cols;
    }
#endif

    while (i + 4 <= len && cx + 2 <= max_cols) {
        unsigned char c = (unsigned char)buf[i];
        if (c >= 0x20 && c < 0x7f) {
            int ascii_at = cx;
            dst = store_cell(dst, &bases, c);
            last = c;
            cx++;
            i++;
            while (i + 4 <= len && cx + 2 <= max_cols) {
                unsigned char next_c = (unsigned char)buf[i];
                if (next_c < 0x20 || next_c >= 0x7f) break;
                dst = store_cell(dst, &bases, next_c);
                last = next_c;
                cx++;
                i++;
            }
#if defined(WSAP_VTCORE_KERNEL_AVX512)
            if (isa == WSAP_VTCORE_ISA_AVX512 && ascii_at == 0) {
                int cols;
                i += try_3byte_blocks(dst, buf + i, len - i, max_cols - cx,
                                     fg, bg, flags, wc, &cols, &wide, &last);
                cx += cols;
                dst += 2 * cols;
            }
#endif
            (void)ascii_at;
            continue;
        }
        if (c < 0x20) {
            break;
        }

#if defined(WSAP_VTCORE_KERNEL_AVX2)
        if (isa == WSAP_VTCORE_ISA_AVX2 &&
            WSAP_VTCORE_EXPECT((c & UTF8_LEAD3_MASK) == UTF8_LEAD3_TAG && i + 16 <= len &&
                             ((unsigned char)buf[i + 9] & UTF8_LEAD3_MASK) == UTF8_LEAD3_TAG, 0)) {
            int cols;
            int used = decode_3byte_quads(&dst, buf + i, len - i, max_cols - cx,
                                          &bases, &cols, &last);
            if (used) {
                if (cols > used / 3)
                    wide = true;
                i += used;
                cx += cols;
                continue;
            }
        }
#elif defined(__aarch64__)
        if (WSAP_VTCORE_EXPECT((c & UTF8_LEAD3_MASK) == UTF8_LEAD3_TAG && i + 16 <= len &&
                               cx + 8 <= max_cols &&
                               ((unsigned char)buf[i + 9] & UTF8_LEAD3_MASK) == UTF8_LEAD3_TAG, 0)) {
            int cols;
            int used = decode_3byte_quads_neon(&dst, buf + i, len - i, max_cols - cx,
                                               &bases, &cols, &last);
            if (used) {
                if (cols > used / 3)
                    wide = true;
                i += used;
                cx += cols;
                continue;
            }
        }
#endif
        uint32_t cp;
        int bytes = wsap_vtcore_utf8_decode_one(buf + i, (size_t)(len - i), &cp);
        if (!bytes) break;
        int w = bytes < 4 ? unicode_fast_class[cp] : wsap_vtcore_text_class(cp);
        if (w <= 0 || (bytes == 4 && wsap_vtcore_text_contextual(cp))) break;
#if defined(WSAP_VTCORE_KERNEL_AVX512)
        if (isa == WSAP_VTCORE_ISA_AVX512 && bytes == 3 && w == 2 && i + 6 <= len && cx + 4 <= max_cols) {
            uint32_t next_cp;
            if (wsap_vtcore_utf8_decode_one(buf + i + 3, (size_t)(len - i - 3), &next_cp) == 3 &&
                unicode_fast_class[next_cp] == 2) {
                store_wide_pair(dst, fg, bg, flags, cp, next_cp);
                dst += 8;
                last = next_cp;
                cx += 4;
                wide = true;
                i += 6;
                continue;
            }
        }
#endif
        if (w == 1) {
            dst = store_cell(dst, &bases, cp);
            cx++;
        } else {
            dst = store_cell_wide(dst, &bases, cp);
            cx += 2;
            wide = true;
        }
        last = cp;
        i += bytes;
    }

    return (struct text_run_result){i, cx, last, wide};
}

#define TEXT_RUN_PARAMS struct cell *restrict row, const char *restrict buf, int len, \
    int max_cols, uint32_t fg, uint32_t bg, uint32_t flags, uint32_t last, \
    struct width_cache *restrict wc
#define TEXT_RUN_ARGS row, buf, len, max_cols, fg, bg, flags, last, wc

#if defined(WSAP_VTCORE_KERNEL_AVX512)
WSAP_VTCORE_TARGET_AVX512
static WSAP_VTCORE_NOINLINE struct text_run_result text_run_avx512(TEXT_RUN_PARAMS)
{
    return text_run_body(TEXT_RUN_ARGS, WSAP_VTCORE_ISA_AVX512);
}
#endif

#if defined(WSAP_VTCORE_KERNEL_AVX2)
WSAP_VTCORE_TARGET_AVX2
static WSAP_VTCORE_NOINLINE struct text_run_result text_run_avx2(TEXT_RUN_PARAMS)
{
    return text_run_body(TEXT_RUN_ARGS, WSAP_VTCORE_ISA_AVX2);
}
#endif

static WSAP_VTCORE_NOINLINE struct text_run_result text_run_base(TEXT_RUN_PARAMS)
{
    return text_run_body(TEXT_RUN_ARGS, WSAP_VTCORE_ISA_BASE);
}

struct text_run_result wsap_vtcore_text_run(TEXT_RUN_PARAMS)
{
#if defined(WSAP_VTCORE_KERNEL_AVX512)
    if (wsap_vtcore_use_avx512())
        return text_run_avx512(TEXT_RUN_ARGS);
#endif
#if defined(WSAP_VTCORE_KERNEL_AVX2)
    if (wsap_vtcore_use_avx2())
        return text_run_avx2(TEXT_RUN_ARGS);
#endif
    return text_run_base(TEXT_RUN_ARGS);
}
#undef unicode_fast_class
#undef unicode_fast_class_1f
