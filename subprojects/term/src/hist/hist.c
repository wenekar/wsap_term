#include "hist.h"
#include "compat.h"
#include "kernels.h"
#include "unicode/grapheme.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define RUN_FG   (1u << 0)
#define RUN_BG   (1u << 1)
#define RUN_ATTR (1u << 2)
#define RUN_LINK (1u << 3)
#define RUN_MAX  18

#define PREFIX_WIDE    0xF5
#define PREFIX_EMOJI   0xF6
#define PREFIX_TEXT    0xF7
#define PREFIX_CLUSTER 0xF8

#define STYLE_FLAGS (CELL_BOLD | CELL_ITALIC | CELL_ANY_UNDERLINE | CELL_STRIKE | \
                     CELL_OVERLINE | CELL_FAINT | CELL_LINK)
#define SHAPE_FLAGS (CELL_WIDE | CELL_TRAIL | CELL_WRAP_PAD | CELL_EMOJI | CELL_TEXT)

#define NO_TEXT UINT32_MAX
#define ROWS_UNKNOWN 255
#define CELL_BYTES 5
#define CLUSTER_BYTES (2 + WSAP_VTCORE_GRAPHEME_MAX_LEN * 4)

_Static_assert((STYLE_FLAGS | SHAPE_FLAGS) == 0xFFFFu,
               "STYLE_FLAGS and SHAPE_FLAGS must partition all 16 cell flag bits");
_Static_assert(offsetof(struct hline, off) == 0 &&
               offsetof(struct hline, text_len) == 4 &&
               offsetof(struct hline, cells) == 8 &&
               offsetof(struct hline, wide) == 10 &&
               offsetof(struct hline, attr_len) == 12 &&
               offsetof(struct hline, flags) == 14 &&
               offsetof(struct hline, wrap_rows) == 15,
               "struct hline layout must match SIMD lane assumptions");

static inline struct hline *part(const struct hist *h, uint64_t seq)
{
    return &h->ring[seq & h->ring_mask];
}

static inline uint8_t *part_text(const struct hist *h, const struct hline *p)
{
    return h->pages[p->off >> 16] + (p->off & 0xffff);
}

static inline struct hline *open_part(const struct hist *h)
{
    return hist_is_open(h) ? part(h, h->head - 1) : NULL;
}

static WSAP_VTCORE_NOINLINE bool ring_grow(struct hist *h, uint64_t n)
{
    uint64_t cap = h->ring ? (uint64_t)h->ring_mask + 1 : HIST_RING_MIN_CAP;
    if (cap < HIST_RING_MIN_CAP)
        cap = HIST_RING_MIN_CAP;
    cap = wsap_vtcore_grow_cap64(cap, h->head - h->tail + n);
    struct hline *ring = wsap_vtcore_aligned_alloc(64, (size_t)cap * sizeof(*ring));
    if (!ring)
        return false;
    struct hist_block *blocks = calloc((size_t)cap / 16, sizeof(*blocks));
    if (!blocks) {
        wsap_vtcore_aligned_free(ring);
        return false;
    }
    uint32_t *exact = h->exact_rows ? calloc((size_t)cap, sizeof(*exact)) : NULL;
    if (h->exact_rows && !exact) {
        free(blocks);
        wsap_vtcore_aligned_free(ring);
        return false;
    }
    for (uint64_t s = h->tail; s < h->head; s++) {
        ring[s & (cap - 1)] = *part(h, s);
        if (exact)
            exact[s & (cap - 1)] = h->exact_rows[s & h->ring_mask];
    }
    if (h->blocks) {
        uint64_t blk_start = h->tail & ~UINT64_C(15);
        for (uint64_t b = blk_start; b < h->head; b += 16) {
            const struct hist_block *old_b = &h->blocks[(b & h->ring_mask) / 16];
            if (old_b->seq == b + 1 ||
                ((old_b->seq & (UINT64_C(1) << 63)) &&
                 ((old_b->seq & ~(UINT64_C(1) << 63)) & ~UINT64_C(15)) == b)) {
                blocks[(b & (cap - 1)) / 16] = *old_b;
            }
        }
    }
    free(h->exact_rows);
    h->exact_rows = exact;
    wsap_vtcore_aligned_free(h->ring);
    free(h->blocks);
    h->blocks = blocks;
    h->ring = ring;
    h->ring_mask = (uint32_t)(cap - 1);
    h->dec.valid = false;
    return true;
}

static inline bool ring_fit(struct hist *h, uint64_t n)
{
    if (WSAP_VTCORE_EXPECT(h->ring && h->head - h->tail + n <= (uint64_t)h->ring_mask + 1, 1))
        return true;
    return ring_grow(h, n);
}

static inline uint64_t cont_at(const struct hist *h, uint32_t i)
{
    return h->cont[(h->cont_first + i) & h->cont_mask];
}

static bool cont_push(struct hist *h, uint64_t seq)
{
    if (!h->cont || h->cont_count > h->cont_mask) {
        uint32_t cap = h->cont ? (h->cont_mask + 1) * 2 : 16;
        uint64_t *cont = malloc((size_t)cap * sizeof(*cont));
        if (!cont)
            return false;
        if (h->cont) {
            uint32_t count = h->cont_count;
            uint32_t first = h->cont_first;
            uint32_t old_cap = h->cont_mask + 1;
            uint32_t chunk = old_cap - first;
            if (chunk > count)
                chunk = count;
            memcpy(cont, h->cont + first, (size_t)chunk * sizeof(*cont));
            if (count > chunk)
                memcpy(cont + chunk, h->cont, (size_t)(count - chunk) * sizeof(*cont));
            free(h->cont);
        }
        h->cont = cont;
        h->cont_mask = cap - 1;
        h->cont_first = 0;
    }
    h->cont[(h->cont_first + h->cont_count++) & h->cont_mask] = seq;
    return true;
}

static void cont_trim(struct hist *h)
{
    while (h->cont_count && cont_at(h, 0) <= h->tail) {
        h->cont_first = (h->cont_first + 1) & h->cont_mask;
        h->cont_count--;
    }
    while (h->cont_count && cont_at(h, h->cont_count - 1) >= h->head)
        h->cont_count--;
}

static uint64_t line_first(const struct hist *h, uint64_t id)
{
    uint64_t want = h->tail + (id - h->base_id);
    if (id == h->base_id || !h->cont_count)
        return want;
    uint32_t lo = 0, hi = h->cont_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (cont_at(h, mid) - mid <= want)
            lo = mid + 1;
        else
            hi = mid;
    }
    return want + lo;
}

static inline uint64_t line_end(const struct hist *h, uint64_t first)
{
    if (!h->cont_count)
        return first + 1;
    uint64_t s = first + 1;
    while (s < h->head && (part(h, s)->flags & HLINE_CONT))
        s++;
    return s;
}

static inline bool line_valid(const struct hist *h, uint64_t id)
{
    return id >= h->base_id && id < h->base_id + h->lines;
}

static WSAP_VTCORE_ALWAYS_INLINE inline void page_drop_ref(struct hist *h, uint32_t pg)
{
    if (--h->page_parts[pg] == 0) {
        if (pg == h->cur_page)
            h->page_used[pg] = 0;
        else
            h->free_pages[h->nfree++] = (uint16_t)pg;
    }
}

static void rows_uncount(struct hist *h, uint64_t id)
{
    if (id < h->rows_id)
        h->counted_rows -= wsap_vtcore_hist_line_estimate(h, id, h->wrap_cols);
}

static void line_gone(struct hist *h)
{
    h->base_id++;
    h->lines--;
    if (h->rows_id < h->base_id)
        h->rows_id = h->base_id;
}

static bool evict_part(struct hist *h)
{
    if (h->tail == h->head)
        return false;
    struct hline *p = part(h, h->tail);
    if (p->flags & HLINE_OPEN)
        return false;
    bool cut = h->tail + 1 < h->head && (part(h, h->tail + 1)->flags & HLINE_CONT);
    if (cut) {
        h->index_epoch++;
        if (h->base_cell_id != h->base_id) {
            h->base_cell_id = h->base_id;
            h->base_cell = 0;
        }
        h->base_cell += p->cells;
        if (h->lines == 1) {
            h->last_cells -= p->cells;
            h->last_wide -= p->wide;
        }
        h->rows_id = h->base_id;
        h->counted_rows = 0;
        h->walk_on = false;
    } else {
        rows_uncount(h, h->base_id);
    }
    if (p->off != NO_TEXT)
        page_drop_ref(h, p->off >> 16);
    h->tail++;
    if (cut)
        cont_trim(h);
    else
        line_gone(h);
    return true;
}

static WSAP_VTCORE_NOINLINE void evict_line_parts(struct hist *h)
{
    uint64_t end = line_end(h, h->tail);
    if (part(h, end - 1)->flags & HLINE_OPEN)
        return;
    rows_uncount(h, h->base_id);
    for (uint64_t s = h->tail; s < end; s++)
        if (part(h, s)->off != NO_TEXT)
            page_drop_ref(h, part(h, s)->off >> 16);
    h->tail = end;
    cont_trim(h);
    line_gone(h);
}

static void evict_line(struct hist *h);

static inline void page_drop_n(struct hist *h, uint32_t pg, uint32_t n)
{
    if ((h->page_parts[pg] -= n) == 0) {
        if (pg == h->cur_page)
            h->page_used[pg] = 0;
        else
            h->free_pages[h->nfree++] = (uint16_t)pg;
    }
}

#if defined(WSAP_VTCORE_KERNEL_AVX512)
/* Check count lines from p, where count is a multiple of 4. Each line must
 * be one closed part with known rows, and each text line must be on page.
 * Blank lines can be anywhere. */
WSAP_VTCORE_TARGET_AVX512
static inline bool same_page_rows_avx512(const struct hline *p, int count, uint32_t page,
                                         uint32_t *text_count, uint32_t *row_count)
{
    const __m512i pg = _mm512_set1_epi32((int)(page << 16));
    const __m512i mask = _mm512_set1_epi32((int)0xffff0000u);
    const __m512i open = _mm512_set1_epi32(0x00300000);
    const __m512i unknown = _mm512_set1_epi32((int)0xff000000u);
    const __m512i no_text = _mm512_set1_epi32(-1);
    __m512i sums = _mm512_setzero_si512();
    __mmask16 tag_fail = 0, pg_fail = 0;
    uint32_t blanks = 0;
    for (int i = 0; i < count; i += 4) {
        __m512i v = _mm512_loadu_si512((const void *)(p + i));
        __mmask16 empty = _mm512_cmpeq_epi32_mask(v, no_text) & 0x1111;
        blanks += wsap_vtcore_popcount32(empty);
        tag_fail |= (_mm512_test_epi32_mask(v, open) |
                     _mm512_cmpeq_epi32_mask(_mm512_and_si512(v, unknown), unknown)) & 0x8888;
        pg_fail |= (uint16_t)(~(_mm512_cmpeq_epi32_mask(_mm512_and_si512(v, mask), pg) | empty) & 0x1111);
        sums = _mm512_mask_add_epi32(sums, 0x8888, sums, _mm512_srli_epi32(v, 24));
    }
    *text_count = (uint32_t)count - blanks;
    *row_count = (uint32_t)_mm512_reduce_add_epi32(sums);
    return (tag_fail | pg_fail) == 0;
}
#endif

#if defined(WSAP_VTCORE_KERNEL_AVX2)
WSAP_VTCORE_TARGET_AVX2
static inline bool same_page_rows_avx2(const struct hline *p, int count, uint32_t page,
                                       uint32_t *text_count, uint32_t *row_count)
{
    const __m256i pg = _mm256_set1_epi32((int)(page << 16));
    const __m256i pg_mask = _mm256_set1_epi32((int)0xffff0000u);
    const __m256i open_mask = _mm256_set1_epi32(0x00300000);
    const __m256i unknown_mask = _mm256_set1_epi32((int)0xff000000u);
    const __m256i no_text = _mm256_set1_epi32(-1);
    __m256i sums = _mm256_setzero_si256();
    uint32_t blanks = 0;

    for (int i = 0; i < count; i += 2) {
        __m256i v = _mm256_loadu_si256((const __m256i *)(p + i));
        __m256i empty = _mm256_cmpeq_epi32(v, no_text);
        int empty_mask = _mm256_movemask_ps(_mm256_castsi256_ps(empty)) & 0x11;
        blanks += (uint32_t)((empty_mask & 1) + ((empty_mask >> 4) & 1));

        __m256i is_open = _mm256_cmpeq_epi32(_mm256_and_si256(v, open_mask), _mm256_setzero_si256());
        int open_ok = _mm256_movemask_ps(_mm256_castsi256_ps(is_open)) & 0x88;
        if (open_ok != 0x88)
            return false;

        __m256i is_unknown = _mm256_cmpeq_epi32(_mm256_and_si256(v, unknown_mask), unknown_mask);
        int unknown_fail = _mm256_movemask_ps(_mm256_castsi256_ps(is_unknown)) & 0x88;
        if (unknown_fail != 0)
            return false;

        __m256i pg_match = _mm256_cmpeq_epi32(_mm256_and_si256(v, pg_mask), pg);
        __m256i pg_valid = _mm256_or_si256(pg_match, empty);
        int pg_ok = _mm256_movemask_ps(_mm256_castsi256_ps(pg_valid)) & 0x11;
        if (pg_ok != 0x11)
            return false;

        __m256i rows = _mm256_srli_epi32(v, 24);
        rows = _mm256_and_si256(rows, _mm256_set_epi32(0xff, 0, 0, 0, 0xff, 0, 0, 0));
        sums = _mm256_add_epi32(sums, rows);
    }

    *text_count = (uint32_t)count - blanks;
    __m128i r = _mm_add_epi32(_mm256_castsi256_si128(sums), _mm256_extracti128_si256(sums, 1));
    *row_count = (uint32_t)_mm_extract_epi32(r, 3);
    return true;
}
#endif

#if defined(__aarch64__)
static inline bool same_page_rows_neon(const struct hline *p, int count, uint32_t page,
                                       uint32_t *text_count, uint32_t *row_count)
{
    const uint32x4_t pg = vdupq_n_u32(page << 16);
    const uint32x4_t pg_mask = vdupq_n_u32(0xffff0000u);
    const uint32x4_t open_mask = vdupq_n_u32(0x00300000);
    const uint32x4_t unknown_mask = vdupq_n_u32(0xff000000u);
    const uint32x4_t no_text = vdupq_n_u32(0xffffffffu);
    uint32x4_t sums = vdupq_n_u32(0);
    uint32x4_t tag_fails = vdupq_n_u32(0);
    uint32x4_t pg_fails = vdupq_n_u32(0);
    uint32x4_t blank_counts = vdupq_n_u32(0);

    for (int i = 0; i < count; i += 4) {
        uint32x4x4_t lines = vld4q_u32((const uint32_t *)(p + i));
        uint32x4_t offs = lines.val[0];
        uint32x4_t tags = lines.val[3];

        uint32x4_t empty = vceqq_u32(offs, no_text);
        blank_counts = vsubq_u32(blank_counts, empty);

        uint32x4_t is_open = vtstq_u32(tags, open_mask);
        uint32x4_t is_unknown = vceqq_u32(vandq_u32(tags, unknown_mask), unknown_mask);
        tag_fails = vorrq_u32(tag_fails, vorrq_u32(is_open, is_unknown));

        uint32x4_t pg_match = vceqq_u32(vandq_u32(offs, pg_mask), pg);
        uint32x4_t pg_valid = vorrq_u32(pg_match, empty);
        pg_fails = vorrq_u32(pg_fails, vmvnq_u32(pg_valid));

        uint32x4_t rows = vshrq_n_u32(tags, 24);
        sums = vaddq_u32(sums, rows);
    }

    uint32_t blanks = (uint32_t)vaddvq_u32(blank_counts);
    *text_count = (uint32_t)count - blanks;
    *row_count = (uint32_t)vaddvq_u32(sums);
    return vmaxvq_u32(vorrq_u32(tag_fails, pg_fails)) == 0;
}
#endif

#if !defined(__aarch64__)
static inline bool same_page_rows_scalar(const struct hline *p, int count, uint32_t page,
                                         uint32_t *text_count, uint32_t *row_count)
{
    const uint32_t target = page << 16;
    uint32_t blanks = 0;
    uint32_t rows = 0;
    for (int i = 0; i < count; i++) {
        uint32_t off = p[i].off;
        uint32_t tag = *(const uint32_t *)((const char *)&p[i] + 12);
        if ((tag & 0x00300000) != 0 || (tag >> 24) == ROWS_UNKNOWN)
            return false;
        if (off == NO_TEXT) {
            blanks++;
        } else if ((off & 0xffff0000u) != target) {
            return false;
        }
        rows += (tag >> 24);
    }
    *text_count = (uint32_t)count - blanks;
    *row_count = rows;
    return true;
}
#endif

static inline bool same_page_rows(const struct hline *p, int count, uint32_t page,
                                  uint32_t *text_count, uint32_t *row_count)
{
#if defined(WSAP_VTCORE_KERNEL_AVX512)
    if (wsap_vtcore_use_avx512())
        return same_page_rows_avx512(p, count, page, text_count, row_count);
#endif
#if defined(WSAP_VTCORE_KERNEL_AVX2)
    if (wsap_vtcore_use_avx2())
        return same_page_rows_avx2(p, count, page, text_count, row_count);
#endif
#if defined(__aarch64__)
    return same_page_rows_neon(p, count, page, text_count, row_count);
#else
    return same_page_rows_scalar(p, count, page, text_count, row_count);
#endif
}

static inline bool evict_single_line(struct hist *h, const struct hline *ring, uint32_t rmask,
                                     uint64_t *tail, uint64_t head, uint64_t *n, uint64_t counted,
                                     uint64_t *rows_take, uint32_t *page, uint32_t *run, bool *have_page)
{
    const struct hline *f = &ring[*tail & rmask];
    uint32_t tag = *(const uint32_t *)((const char *)f + 12);
    if (WSAP_VTCORE_EXPECT((tag & 0x00200000) != 0 || (tag >> 24) == ROWS_UNKNOWN, 0))
        return false;
    if (WSAP_VTCORE_EXPECT(*tail + 1 < head && (ring[(*tail + 1) & rmask].flags & HLINE_CONT), 0))
        return false;
    if (*n < counted)
        *rows_take += (tag >> 24);
    uint32_t off = f->off;
    if (off != NO_TEXT) {
        uint32_t pg = off >> 16;
        if (*have_page && pg == *page) {
            (*run)++;
        } else {
            if (*have_page)
                page_drop_n(h, *page, *run);
            *page = pg;
            *run = 1;
            *have_page = true;
        }
    }
    (*tail)++;
    (*n)++;
    return true;
}

static uint64_t evict_simple_run(struct hist *h, uint64_t k)
{
    if (k == 0 || h->tail == h->head || !h->ring)
        return 0;
    const struct hline *ring = h->ring;
    uint32_t rmask = h->ring_mask;
    uint64_t tail = h->tail, head = h->head, base = h->base_id;
    uint64_t counted = h->rows_id > base ? h->rows_id - base : 0;
    uint64_t rows_take = 0;
    uint64_t n = 0;
    uint32_t page = 0, run = 0;
    bool have_page = false;

    if ((tail & 15) != 0) {
        uint64_t to_align = 16 - (tail & 15);
        if (to_align > k - n) to_align = k - n;
        if (to_align > head - tail) to_align = head - tail;
        const struct hist_block *b = &h->blocks[(tail & rmask) / 16];
        if (b->seq == ((tail & ~UINT64_C(15)) + 1) && b->epoch == h->index_epoch &&
            b->cols == h->wrap_cols && b->refs == 16 && b->rows == 16) {
            if (have_page && page != b->page) {
                page_drop_n(h, page, run);
                run = 0;
            }
            page = b->page;
            have_page = true;
            run += (uint32_t)to_align;
            if (n < counted)
                rows_take += counted - n < to_align ? counted - n : to_align;
            tail += to_align;
            n += to_align;
        } else {
            while (to_align > 0) {
                if (!evict_single_line(h, ring, rmask, &tail, head, &n, counted,
                                       &rows_take, &page, &run, &have_page))
                    goto finish;
                to_align--;
            }
        }
    }

    if ((tail & 15) == 0) {
        uint64_t epoch = h->index_epoch;
        uint16_t wrap_cols = h->wrap_cols;
        const struct hist_block *blocks = h->blocks;
        uint32_t bmask = rmask / 16;
        while (n + 16 <= k && tail + 16 <= head) {
            const struct hist_block *b = &blocks[(tail >> 4) & bmask];
            if (b->seq != tail + 1 || b->epoch != epoch || b->cols != wrap_cols)
                break;
            if (n < counted) {
                if (WSAP_VTCORE_EXPECT(n + 16 <= counted, 1))
                    rows_take += b->rows;
                else if (b->rows == 16)
                    rows_take += counted - n;
                else
                    break;
            }
            if (WSAP_VTCORE_EXPECT(have_page && b->page == page, 1)) {
                run += b->refs;
            } else if (b->refs) {
                if (have_page)
                    page_drop_n(h, page, run);
                page = b->page;
                have_page = true;
                run = b->refs;
            }
            tail += 16;
            n += 16;
        }
    }

    while (n + 16 <= k && tail + 16 <= head) {
        wsap_vtcore_prefetch_stream(&ring[(tail + 32) & rmask]);
        if ((tail & 15) == 0) {
            const struct hist_block *b = &h->blocks[(tail & rmask) / 16];
            if (b->seq == tail + 1 && b->epoch == h->index_epoch && b->cols == h->wrap_cols &&
                (n >= counted || n + 16 <= counted || b->rows == 16)) {
                if (WSAP_VTCORE_EXPECT(have_page && b->page == page, 1)) {
                    run += b->refs;
                } else if (b->refs) {
                    if (have_page)
                        page_drop_n(h, page, run);
                    page = b->page;
                    have_page = true;
                    run = b->refs;
                }
                if (n < counted)
                    rows_take += n + 16 <= counted ? b->rows : (counted - n);
                tail += 16;
                n += 16;
                continue;
            }
        }
        if ((tail & 63) == 0 && n + 64 <= k && tail + 64 <= head &&
            ((tail & rmask) + 64 <= rmask + 1)) {
            const struct hline *f = &ring[tail & rmask];
            uint32_t pg = f->off != NO_TEXT ? (f->off >> 16) : page;
            uint32_t text_count, row_count;
            if ((f->off != NO_TEXT || have_page) &&
                (n >= counted || n + 64 <= counted) &&
                same_page_rows(f, 64, pg, &text_count, &row_count) &&
                (tail + 64 == head || !(ring[(tail + 64) & rmask].flags & HLINE_CONT))) {
                if (text_count) {
                    if (have_page && page != pg) {
                        page_drop_n(h, page, run);
                        run = 0;
                    }
                    page = pg;
                    have_page = true;
                    run += text_count;
                }
                if (n < counted) rows_take += row_count;
                tail += 64;
                n += 64;
                continue;
            }
        }
        if ((tail & 15) == 0 && ((tail & rmask) + 16 <= rmask + 1)) {
            const struct hline *f = &ring[tail & rmask];
            uint32_t pg = f->off != NO_TEXT ? (f->off >> 16) : page;
            uint32_t text_count, row_count;
            if ((f->off != NO_TEXT || have_page) &&
                (n >= counted || n + 16 <= counted) &&
                same_page_rows(f, 16, pg, &text_count, &row_count) &&
                (tail + 16 == head || !(ring[(tail + 16) & rmask].flags & HLINE_CONT))) {
                if (text_count) {
                    if (have_page && page != pg) {
                        page_drop_n(h, page, run);
                        run = 0;
                    }
                    page = pg;
                    have_page = true;
                    run += text_count;
                }
                if (n < counted) rows_take += row_count;
                tail += 16;
                n += 16;
                continue;
            }

            if ((tail + 16 == head || !(ring[(tail + 16) & rmask].flags & HLINE_CONT)) &&
                (n >= counted || n + 16 <= counted)) {
                uint32_t rows_batch = 0;
                bool ok = true;
                for (int j = 0; j < 16; j++) {
                    uint32_t tag = *(const uint32_t *)((const char *)&f[j] + 12);
                    if ((tag & 0x00300000) != 0 || (tag >> 24) == ROWS_UNKNOWN) {
                        ok = false;
                        break;
                    }
                    rows_batch += (tag >> 24);
                }
                if (ok) {
                    for (int j = 0; j < 16; j++) {
                        uint32_t o = f[j].off;
                        if (o != NO_TEXT) {
                            uint32_t lpg = o >> 16;
                            if (have_page && lpg == page) {
                                run++;
                            } else {
                                if (have_page)
                                    page_drop_n(h, page, run);
                                page = lpg;
                                run = 1;
                                have_page = true;
                            }
                        }
                    }
                    if (n < counted)
                        rows_take += rows_batch;
                    tail += 16;
                    n += 16;
                    continue;
                }
            }
        }

        if (!evict_single_line(h, ring, rmask, &tail, head, &n, counted,
                               &rows_take, &page, &run, &have_page))
            goto finish;
    }

    if (n < k && tail < head && (tail & 15) == 0) {
        uint64_t rem = k - n;
        if (rem > head - tail)
            rem = head - tail;
        const struct hist_block *b = &h->blocks[(tail & rmask) / 16];
        if (b->seq == tail + 1 && b->epoch == h->index_epoch &&
            b->cols == h->wrap_cols && b->refs == 16 && b->rows == 16) {
            if (have_page && page != b->page) {
                page_drop_n(h, page, run);
                run = 0;
            }
            page = b->page;
            have_page = true;
            run += (uint32_t)rem;
            if (n < counted)
                rows_take += counted - n < rem ? counted - n : rem;
            tail += rem;
            n += rem;
        }
    }

    while (n < k && tail < head) {
        if (!evict_single_line(h, ring, rmask, &tail, head, &n, counted,
                               &rows_take, &page, &run, &have_page))
            break;
    }

finish:
    if (n == 0)
        return 0;
    if (have_page)
        page_drop_n(h, page, run);
    h->tail = tail;
    h->base_id += n;
    h->lines -= (uint32_t)n;
    if (counted)
        h->counted_rows -= rows_take;
    if (h->rows_id < h->base_id)
        h->rows_id = h->base_id;
    return n;
}

static inline void evict_for(struct hist *h, uint64_t n)
{
    uint64_t have = h->lines;
    if (have + n <= (uint64_t)h->line_limit)
        return;
    uint64_t need = have + n - h->line_limit;
    while (need > 0) {
        uint64_t done = evict_simple_run(h, need);
        if (done >= need)
            break;
        need -= done;
        uint64_t old_lines = h->lines;
        evict_line(h);
        if (h->lines == old_lines)
            break;
        need--;
    }
}

static inline WSAP_VTCORE_ALWAYS_INLINE void evict_line(struct hist *h)
{
    if (h->tail == h->head)
        return;
    const struct hline *f = part(h, h->tail);
    if (WSAP_VTCORE_EXPECT(!(f->flags & HLINE_OPEN) &&
                         (!h->cont_count || h->tail + 1 == h->head ||
                          !(part(h, h->tail + 1)->flags & HLINE_CONT)), 1)) {
        if (h->base_id < h->rows_id)
            h->counted_rows -= f->wrap_rows != ROWS_UNKNOWN
                               ? f->wrap_rows : wsap_vtcore_hist_line_estimate(h, h->base_id, h->wrap_cols);
        if (f->off != NO_TEXT)
            page_drop_ref(h, f->off >> 16);
        h->tail++;
        line_gone(h);
        return;
    }
    evict_line_parts(h);
}

static WSAP_VTCORE_NOINLINE int page_next(struct hist *h)
{
    for (;;) {
        if (h->cur_page < h->npages && h->page_parts[h->cur_page] == 0) {
            h->page_used[h->cur_page] = 0;
            return (int)h->cur_page;
        }
        if (h->nfree) {
            uint32_t pg = h->free_pages[--h->nfree];
            h->page_used[pg] = 0;
            h->cur_page = pg;
            return (int)pg;
        }
        if (h->npages < h->max_pages) {
            uint32_t batch = 1;
            if (h->npages > 0) {
                batch = h->npages;
                if (batch > 16)
                    batch = 16;
            }
            if (batch > h->max_pages - h->npages)
                batch = h->max_pages - h->npages;
            uint8_t *chunk = wsap_vtcore_aligned_alloc(64, (size_t)batch * HIST_PAGE_SIZE);
            while (!chunk && batch > 1) {
                batch /= 2;
                chunk = wsap_vtcore_aligned_alloc(64, (size_t)batch * HIST_PAGE_SIZE);
            }
            if (!chunk)
                return -1;
            h->page_chunks[h->nchunks++] = chunk;
            uint32_t pg = h->npages++;
            h->pages[pg] = chunk;
            h->page_used[pg] = 0;
            h->page_parts[pg] = 0;
            h->cur_page = pg;
            for (uint32_t j = 1; j < batch; j++) {
                uint32_t extra = h->npages++;
                h->pages[extra] = chunk + j * HIST_PAGE_SIZE;
                h->page_used[extra] = 0;
                h->page_parts[extra] = 0;
            }
            for (uint32_t j = batch - 1; j >= 1; j--)
                h->free_pages[h->nfree++] = (uint16_t)(pg + j);
            return (int)pg;
        }
        uint64_t done = evict_simple_run(h, 16);
        if (h->nfree || (h->cur_page < h->npages && h->page_parts[h->cur_page] == 0))
            continue;
        if (!done) {
            if (!evict_part(h))
                return -1;
        }
    }
}

static inline int page_for(struct hist *h, size_t need)
{
    if (need > HIST_PAGE_USABLE)
        return -1;
    uint32_t pg = h->cur_page;
    if (WSAP_VTCORE_EXPECT(pg < h->npages && h->page_used[pg] + need <= HIST_PAGE_USABLE, 1))
        return (int)pg;
    return page_next(h);
}

static inline int put_varint(uint8_t *p, uint32_t v)
{
    if (WSAP_VTCORE_EXPECT(v < 0x80, 1)) {
        p[0] = (uint8_t)v;
        return 1;
    }
    p[0] = (uint8_t)(v | 0x80);
    if (WSAP_VTCORE_EXPECT(v < 0x4000, 1)) {
        p[1] = (uint8_t)(v >> 7);
        return 2;
    }
    p[1] = (uint8_t)((v >> 7) | 0x80);
    if (v < 0x200000) {
        p[2] = (uint8_t)(v >> 14);
        return 3;
    }
    p[2] = (uint8_t)((v >> 14) | 0x80);
    if (v < 0x10000000) {
        p[3] = (uint8_t)(v >> 21);
        return 4;
    }
    p[3] = (uint8_t)((v >> 21) | 0x80);
    p[4] = (uint8_t)(v >> 28);
    return 5;
}

static inline int get_varint(const uint8_t *p, uint32_t *v)
{
    uint8_t b0 = p[0];
    if (WSAP_VTCORE_EXPECT((b0 & 0x80) == 0, 1)) {
        *v = b0;
        return 1;
    }
    uint8_t b1 = p[1];
    if (WSAP_VTCORE_EXPECT((b1 & 0x80) == 0, 1)) {
        *v = (uint32_t)(b0 & 0x7f) | ((uint32_t)b1 << 7);
        return 2;
    }
    uint8_t b2 = p[2];
    if ((b2 & 0x80) == 0) {
        *v = (uint32_t)(b0 & 0x7f) | ((uint32_t)(b1 & 0x7f) << 7) | ((uint32_t)b2 << 14);
        return 3;
    }
    uint8_t b3 = p[3];
    if ((b3 & 0x80) == 0) {
        *v = (uint32_t)(b0 & 0x7f) | ((uint32_t)(b1 & 0x7f) << 7) |
             ((uint32_t)(b2 & 0x7f) << 14) | ((uint32_t)b3 << 21);
        return 4;
    }
    *v = (uint32_t)(b0 & 0x7f) | ((uint32_t)(b1 & 0x7f) << 7) |
         ((uint32_t)(b2 & 0x7f) << 14) | ((uint32_t)(b3 & 0x7f) << 21) |
         ((uint32_t)(p[4] & 0x7f) << 28);
    return 5;
}

static inline void put_u32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static inline void put_u16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }
static inline uint32_t get_u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline uint16_t get_u16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }

static inline uint8_t *emit_run(uint8_t *p, const struct pen_attr *base, const struct pen_attr *pen,
                                uint32_t count)
{
    if (WSAP_VTCORE_EXPECT(count < 0x80 && pen->link == base->link, 1)) {
        uint32_t dfg = pen->fg != base->fg;
        uint32_t dbg = pen->bg != base->bg;
        uint32_t dattr = pen->flags != base->flags;
        p[0] = (uint8_t)(dfg | (dbg << 1) | (dattr << 2));
        p[1] = (uint8_t)count;
        p += 2;
        put_u32(p, pen->fg);
        p += dfg * 4;
        put_u32(p, pen->bg);
        p += dbg * 4;
        put_u16(p, pen->flags);
        return p + dattr * 2;
    }
    uint8_t header = (pen->fg != base->fg ? RUN_FG : 0) |
                     (pen->bg != base->bg ? RUN_BG : 0) |
                     (pen->flags != base->flags ? RUN_ATTR : 0) |
                     (pen->link != base->link ? RUN_LINK : 0);
    *p++ = header;
    p += put_varint(p, count);
    if (header & RUN_FG) { put_u32(p, pen->fg); p += 4; }
    if (header & RUN_BG) { put_u32(p, pen->bg); p += 4; }
    if (header & RUN_ATTR) { put_u16(p, pen->flags); p += 2; }
    if (header & RUN_LINK) { put_u16(p, pen->link); p += 2; }
    return p;
}

static inline const uint8_t *read_run(const uint8_t *p, struct pen_attr *pen, uint32_t *count)
{
    uint8_t header = *p++;
    p += get_varint(p, count);
    if (header & RUN_FG) { pen->fg = get_u32(p); p += 4; }
    if (header & RUN_BG) { pen->bg = get_u32(p); p += 4; }
    if (header & RUN_ATTR) { pen->flags = get_u16(p); p += 2; }
    if (header & RUN_LINK) { pen->link = get_u16(p); p += 2; }
    return p;
}

static bool runs_reserve(struct hist_runs *r, size_t extra)
{
    if (WSAP_VTCORE_EXPECT(r->len + extra <= r->cap, 1))
        return true;
    size_t cap = wsap_vtcore_grow_cap(r->cap ? r->cap : 256, (size_t)r->len + extra);
    uint8_t *data = realloc(r->data, cap);
    if (!data)
        return false;
    r->data = data;
    r->cap = (uint32_t)cap;
    return true;
}

static inline void runs_reset(struct hist_runs *r)
{
    r->len = 0;
    r->base = pen_attr_default();
    r->pen = pen_attr_default();
    r->count = 0;
}

void wsap_vtcore_hist_runs_emit_slow(struct hist_runs *r)
{
    r->len = (uint32_t)(emit_run(r->data + r->len, &r->base, &r->pen, r->count) - r->data);
}

static void runs_finish(struct hist_runs *r)
{
    if (r->count && !pen_attr_is_default(&r->pen))
        hist_runs_switch(r, text_pen_from_attr(&r->pen));
    r->count = 0;
}

static inline WSAP_VTCORE_ALWAYS_INLINE size_t put_utf8(uint8_t *dst, uint32_t cp)
{
    if (cp < 0x80) {
        dst[0] = (uint8_t)cp;
        return 1;
    }
    if (cp < 0x800) {
        put_u16(dst, (uint16_t)(0x80C0u | (cp >> 6) | ((cp & 0x3Fu) << 8)));
        return 2;
    }
    if (cp < 0x10000) {
        put_u32(dst, 0x008080E0u | (cp >> 12) | ((cp & 0x0FC0u) << 2) | ((cp & 0x3Fu) << 16));
        return 3;
    }
    if (cp <= 0x10FFFF) {
        put_u32(dst, 0x808080F0u | (cp >> 18) | ((cp & 0x3F000u) >> 4) |
                     ((cp & 0x0FC0u) << 10) | ((cp & 0x3Fu) << 24));
        return 4;
    }
    put_u32(dst, 0x00BDBFEFu);
    return 3;
}

static inline int get_utf8(const uint8_t *s, const uint8_t *end, uint32_t *cp)
{
    uint8_t b = s[0];
    int n = b < 0xE0 ? (b < 0x80 ? 1 : 2) : b < 0xF0 ? 3 : 4;
    if (s + n > end) {
        *cp = 0xFFFD;
        return (int)(end - s);
    }
    switch (n) {
    case 1: *cp = b; break;
    case 2: *cp = ((uint32_t)(b & 0x1f) << 6) | (s[1] & 0x3f); break;
    case 3: *cp = ((uint32_t)(b & 0x0f) << 12) | ((uint32_t)(s[1] & 0x3f) << 6) | (s[2] & 0x3f); break;
    default:
        *cp = ((uint32_t)(b & 0x07) << 18) | ((uint32_t)(s[1] & 0x3f) << 12) |
              ((uint32_t)(s[2] & 0x3f) << 6) | (s[3] & 0x3f);
        break;
    }
    return n;
}

struct enc {
    uint32_t bytes;
    uint32_t cells;
    uint8_t flags;
    uint16_t wide;
};

#if defined(WSAP_VTCORE_KERNEL_AVX512)
WSAP_VTCORE_TARGET_AVX512
static inline int narrow_prefix_avx512(const struct cell *cells, int len, uint8_t *dst,
                                       __m512i keep, __m512i target, __m512i span)
{
    const __m512i idx = _mm512_setr_epi32(0, 4, 8, 12, 16, 20, 24, 28, 0, 0, 0, 0, 0, 0, 0, 0);
    int k = 0;
    for (; k < len; k += 8) {
        int left = len - k;
        __mmask16 m0 = left >= 4 ? 0xFFFF : (__mmask16)((1u << (left * 4)) - 1);
        __mmask16 m1 = left >= 8 ? 0xFFFF : left <= 4 ? 0 : (__mmask16)((1u << ((left - 4) * 4)) - 1);
        __m512i v0 = _mm512_maskz_loadu_epi32(m0, (const void *)(cells + k));
        __m512i v1 = _mm512_maskz_loadu_epi32(m1, (const void *)(cells + k + 4));
        __mmask16 ok0 = _mm512_mask_cmple_epu32_mask(m0, _mm512_sub_epi32(_mm512_and_si512(v0, keep), target), span);
        __mmask16 ok1 = _mm512_mask_cmple_epu32_mask(m1, _mm512_sub_epi32(_mm512_and_si512(v1, keep), target), span);
        __m512i cp = _mm512_permutex2var_epi32(v0, idx, v1);
        if (ok0 != m0 || ok1 != m1) {
            uint32_t bad = (uint32_t)(~ok0 & m0) | ((uint32_t)(~ok1 & m1) << 16);
            int good = wsap_vtcore_ctz32(bad) / 4;
            _mm_mask_storeu_epi8(dst + k, (__mmask16)((1u << good) - 1), _mm512_cvtepi32_epi8(cp));
            return k + good;
        }
        if (left >= 8)
            _mm_storel_epi64((__m128i *)(void *)(dst + k), _mm512_cvtepi32_epi8(cp));
        else
            _mm_mask_storeu_epi8(dst + k, (__mmask16)((1u << left) - 1), _mm512_cvtepi32_epi8(cp));
    }
    return len;
}

WSAP_VTCORE_TARGET_AVX512
static inline int narrow_any_pen_prefix_avx512(const struct cell *cells, int len, uint8_t *dst)
{
    const __m512i keep = _mm512_setr_epi32(-1, 0, 0, SHAPE_FLAGS, -1, 0, 0, SHAPE_FLAGS,
                                           -1, 0, 0, SHAPE_FLAGS, -1, 0, 0, SHAPE_FLAGS);
    const __m512i target = _mm512_setr_epi32(0x20, 0, 0, 0, 0x20, 0, 0, 0, 0x20, 0, 0, 0, 0x20, 0, 0, 0);
    const __m512i span = _mm512_setr_epi32(0x5f, 0, 0, 0, 0x5f, 0, 0, 0, 0x5f, 0, 0, 0, 0x5f, 0, 0, 0);
    return narrow_prefix_avx512(cells, len, dst, keep, target, span);
}

WSAP_VTCORE_TARGET_AVX512
static inline int narrow_uniform_prefix_avx512(const struct cell *cells, int len, uint8_t *dst)
{
    uint32_t sl = (uint32_t)(cells[0].flags & STYLE_FLAGS) | ((uint32_t)cells[0].pad << 16);
    const __m512i target = _mm512_setr_epi32(
        0x20, (int)cells[0].fg, (int)cells[0].bg, (int)sl, 0x20, (int)cells[0].fg, (int)cells[0].bg, (int)sl,
        0x20, (int)cells[0].fg, (int)cells[0].bg, (int)sl, 0x20, (int)cells[0].fg, (int)cells[0].bg, (int)sl);
    const __m512i keep = _mm512_setr_epi32(
        -1, -1, -1, (int)(STYLE_FLAGS | SHAPE_FLAGS | 0xFFFF0000u), -1, -1, -1, (int)(STYLE_FLAGS | SHAPE_FLAGS | 0xFFFF0000u),
        -1, -1, -1, (int)(STYLE_FLAGS | SHAPE_FLAGS | 0xFFFF0000u), -1, -1, -1, (int)(STYLE_FLAGS | SHAPE_FLAGS | 0xFFFF0000u));
    const __m512i span = _mm512_setr_epi32(0x5f, 0, 0, 0, 0x5f, 0, 0, 0, 0x5f, 0, 0, 0, 0x5f, 0, 0, 0);
    return narrow_prefix_avx512(cells, len, dst, keep, target, span);
}
#endif

#if defined(__aarch64__) && HIST_PUBLIC_CELL_LE
static inline int narrow_any_pen_prefix_neon(const struct cell *restrict cells, int len,
                                             uint8_t *restrict dst)
{
    const uint32x4_t v_20 = vdupq_n_u32(0x20u);
    const uint32x4_t v_60 = vdupq_n_u32(0x60u);
    const uint32x4_t v_shape = vdupq_n_u32(SHAPE_FLAGS);
    int k = 0;
    for (; k + 8 <= len; k += 8) {
        uint32x4x4_t a = vld4q_u32((const uint32_t *)(const void *)(cells + k));
        uint32x4x4_t b = vld4q_u32((const uint32_t *)(const void *)(cells + k + 4));
        uint32x4_t bad_a = vorrq_u32(vcgeq_u32(vsubq_u32(a.val[0], v_20), v_60),
                                     vandq_u32(a.val[3], v_shape));
        uint32x4_t bad_b = vorrq_u32(vcgeq_u32(vsubq_u32(b.val[0], v_20), v_60),
                                     vandq_u32(b.val[3], v_shape));
        if (WSAP_VTCORE_EXPECT(vmaxvq_u32(vorrq_u32(bad_a, bad_b)) != 0, 0))
            break;
        uint16x8_t w16 = vcombine_u16(vmovn_u32(a.val[0]), vmovn_u32(b.val[0]));
        vst1_u8(dst + k, vmovn_u16(w16));
    }
    if (k + 4 <= len) {
        uint32x4x4_t a = vld4q_u32((const uint32_t *)(const void *)(cells + k));
        uint32x4_t bad_a = vorrq_u32(vcgeq_u32(vsubq_u32(a.val[0], v_20), v_60),
                                     vandq_u32(a.val[3], v_shape));
        if (vmaxvq_u32(bad_a) == 0) {
            uint16x4_t h16 = vmovn_u32(a.val[0]);
            uint32_t packed = vget_lane_u32(
                vreinterpret_u32_u8(vmovn_u16(vcombine_u16(h16, h16))), 0);
            put_u32(dst + k, packed);
            k += 4;
        }
    }
    for (; k < len; k++) {
        if (cells[k].c - 0x20u >= 0x60u || (cells[k].flags & SHAPE_FLAGS))
            break;
        dst[k] = (uint8_t)cells[k].c;
    }
    return k;
}

static inline int narrow_uniform_prefix_neon(const struct cell *restrict cells, int len,
                                             uint8_t *restrict dst)
{
    uint32_t fg0 = cells[0].fg, bg0 = cells[0].bg;
    uint32_t sl0 = (uint32_t)(cells[0].flags & STYLE_FLAGS) | ((uint32_t)cells[0].pad << 16);
    const uint32x4_t v_fg = vdupq_n_u32(fg0);
    const uint32x4_t v_bg = vdupq_n_u32(bg0);
    const uint32x4_t v_sl = vdupq_n_u32(sl0);
    const uint32x4_t v_20 = vdupq_n_u32(0x20u);
    const uint32x4_t v_60 = vdupq_n_u32(0x60u);
    int k = 0;
    for (; k + 8 <= len; k += 8) {
        uint32x4x4_t a = vld4q_u32((const uint32_t *)(const void *)(cells + k));
        uint32x4x4_t b = vld4q_u32((const uint32_t *)(const void *)(cells + k + 4));
        uint32x4_t bad_a = vorrq_u32(
            vcgeq_u32(vsubq_u32(a.val[0], v_20), v_60),
            vorrq_u32(vorrq_u32(veorq_u32(a.val[1], v_fg), veorq_u32(a.val[2], v_bg)),
                      veorq_u32(a.val[3], v_sl)));
        uint32x4_t bad_b = vorrq_u32(
            vcgeq_u32(vsubq_u32(b.val[0], v_20), v_60),
            vorrq_u32(vorrq_u32(veorq_u32(b.val[1], v_fg), veorq_u32(b.val[2], v_bg)),
                      veorq_u32(b.val[3], v_sl)));
        if (WSAP_VTCORE_EXPECT(vmaxvq_u32(vorrq_u32(bad_a, bad_b)) != 0, 0))
            break;
        uint16x8_t w16 = vcombine_u16(vmovn_u32(a.val[0]), vmovn_u32(b.val[0]));
        vst1_u8(dst + k, vmovn_u16(w16));
    }
    if (k + 4 <= len) {
        uint32x4x4_t a = vld4q_u32((const uint32_t *)(const void *)(cells + k));
        uint32x4_t bad_a = vorrq_u32(
            vcgeq_u32(vsubq_u32(a.val[0], v_20), v_60),
            vorrq_u32(vorrq_u32(veorq_u32(a.val[1], v_fg), veorq_u32(a.val[2], v_bg)),
                      veorq_u32(a.val[3], v_sl)));
        if (vmaxvq_u32(bad_a) == 0) {
            uint16x4_t h16 = vmovn_u32(a.val[0]);
            uint32_t packed = vget_lane_u32(
                vreinterpret_u32_u8(vmovn_u16(vcombine_u16(h16, h16))), 0);
            put_u32(dst + k, packed);
            k += 4;
        }
    }
    for (; k < len; k++) {
        const struct cell *c = &cells[k];
        uint32_t csl = (uint32_t)(c->flags & (STYLE_FLAGS | SHAPE_FLAGS)) | ((uint32_t)c->pad << 16);
        if (c->c - 0x20u >= 0x60u || c->fg != fg0 || c->bg != bg0 || csl != sl0)
            break;
        dst[k] = (uint8_t)c->c;
    }
    return k;
}

/* Encodes default-pen BMP 3-byte wide+trail pairs into 4 bytes each
 * (PREFIX_WIDE + 3-byte UTF-8). Returns the count of cells consumed. */
static inline int uniform_cjk_prefix_neon(const struct cell *restrict cells, int len,
                                          uint8_t *restrict dst)
{
    const uint32x4_t v_fg = vdupq_n_u32(WSAP_VTCORE_COLOR_FG);
    const uint32x4_t v_bg = vdupq_n_u32(WSAP_VTCORE_COLOR_BG);
    const uint32x4_t v_wide = vdupq_n_u32(CELL_WIDE);
    const uint32x4_t v_trail = vdupq_n_u32(CELL_TRAIL);
    const uint32x4_t v_lo = vdupq_n_u32(0x800u);
    const uint32x4_t v_span = vdupq_n_u32(0x10000u - 0x800u);
    const uint32x4_t v_sur_mask = vdupq_n_u32(0xF800u);
    const uint32x4_t v_sur_tag = vdupq_n_u32(0xD800u);
    const uint32x4_t v_m1 = vdupq_n_u32(0x00000F00u);
    const uint32x4_t v_m2 = vdupq_n_u32(0x003F0000u);
    const uint32x4_t v_m3 = vdupq_n_u32(0x3F000000u);
    const uint32x4_t v_base = vdupq_n_u32(0x8080E0F5u);
    int k = 0;
    uint32_t bytes = 0;
    for (; k + 8 <= len; k += 8) {
        uint32x4x4_t a = vld4q_u32((const uint32_t *)(const void *)(cells + k));
        uint32x4x4_t b = vld4q_u32((const uint32_t *)(const void *)(cells + k + 4));
        uint32x4_t cp = vuzp1q_u32(a.val[0], b.val[0]);
        uint32x4_t fg = vuzp1q_u32(a.val[1], b.val[1]);
        uint32x4_t bg = vuzp1q_u32(a.val[2], b.val[2]);
        uint32x4_t lf = vuzp1q_u32(a.val[3], b.val[3]);
        uint32x4_t tf = vuzp2q_u32(a.val[3], b.val[3]);
        uint32x4_t bad = vorrq_u32(
            vorrq_u32(veorq_u32(fg, v_fg), veorq_u32(bg, v_bg)),
            vorrq_u32(veorq_u32(lf, v_wide), veorq_u32(vandq_u32(tf, v_trail), v_trail)));
        uint32x4_t bad_cp = vorrq_u32(
            vcgeq_u32(vsubq_u32(cp, v_lo), v_span),
            vceqq_u32(vandq_u32(cp, v_sur_mask), v_sur_tag));
        if (WSAP_VTCORE_EXPECT(vmaxvq_u32(vorrq_u32(bad, bad_cp)) != 0, 0))
            break;
        uint32x4_t w = vorrq_u32(
            vorrq_u32(vandq_u32(vshrq_n_u32(cp, 4), v_m1),
                      vandq_u32(vshlq_n_u32(cp, 10), v_m2)),
            vorrq_u32(vandq_u32(vshlq_n_u32(cp, 24), v_m3), v_base));
        vst1q_u32((uint32_t *)(void *)(dst + bytes), w);
        bytes += 16;
    }
    for (; k + 1 < len; k += 2) {
        const struct cell *c = &cells[k];
        uint32_t cp = c->c;
        if (c->fg != WSAP_VTCORE_COLOR_FG || c->bg != WSAP_VTCORE_COLOR_BG ||
            c->flags != CELL_WIDE || c->pad != 0 ||
            !(cells[k + 1].flags & CELL_TRAIL) ||
            cp - 0x800u >= 0x10000u - 0x800u || (cp & 0xF800u) == 0xD800u)
            break;
        uint32_t w = 0x8080E0F5u | ((cp >> 4) & 0x00000F00u) |
                     ((cp << 10) & 0x003F0000u) | ((cp << 24) & 0x3F000000u);
        put_u32(dst + bytes, w);
        bytes += 4;
    }
    return k;
}
#endif

static inline int narrow_any_pen_prefix(const struct cell *restrict cells, int len,
                                        uint8_t *restrict dst)
{
#if defined(WSAP_VTCORE_KERNEL_AVX512)
    if (wsap_vtcore_use_avx512())
        return narrow_any_pen_prefix_avx512(cells, len, dst);
#endif
#if defined(__aarch64__) && HIST_PUBLIC_CELL_LE
    return narrow_any_pen_prefix_neon(cells, len, dst);
#else
    int k = 0;
    for (; k < len; k++) {
        if (cells[k].c - 0x20u >= 0x60u || (cells[k].flags & SHAPE_FLAGS))
            break;
        dst[k] = (uint8_t)cells[k].c;
    }
    return k;
#endif
}

static WSAP_VTCORE_NOINLINE uint32_t runs_scan(struct hist_runs *r, const struct cell *cells, int n)
{
    uint32_t links = 0;
    uint32_t pfg = r->pen.fg, pbg = r->pen.bg;
    uint32_t psl = (uint32_t)r->pen.flags | ((uint32_t)r->pen.link << 16);
    uint32_t bfg = r->base.fg, bbg = r->base.bg;
    uint32_t bsl = (uint32_t)r->base.flags | ((uint32_t)r->base.link << 16);
    uint32_t count = r->count;
    uint8_t *rp = r->data + r->len;
    for (int i = 0; i < n; i++) {
        const struct cell *c = &cells[i];
        uint32_t sl = (uint32_t)(c->flags & STYLE_FLAGS) | ((uint32_t)c->pad << 16);
        links |= c->pad;
        if (WSAP_VTCORE_EXPECT(((c->fg ^ pfg) | (c->bg ^ pbg) | (sl ^ psl)) != 0, 0)) {
            if (count) {
                uint32_t header = (pfg != bfg ? RUN_FG : 0) | (pbg != bbg ? RUN_BG : 0) |
                                  ((uint16_t)psl != (uint16_t)bsl ? RUN_ATTR : 0) |
                                  ((psl >> 16) != (bsl >> 16) ? RUN_LINK : 0);
                rp[0] = (uint8_t)header;
                if (WSAP_VTCORE_EXPECT(count < 0x80, 1)) {
                    rp[1] = (uint8_t)count;
                    rp += 2;
                } else {
                    rp += 1 + put_varint(rp + 1, count);
                }
                put_u32(rp, pfg);
                rp += (header & RUN_FG) ? 4 : 0;
                put_u32(rp, pbg);
                rp += (header & RUN_BG) ? 4 : 0;
                if (WSAP_VTCORE_EXPECT(header & (RUN_ATTR | RUN_LINK), 0)) {
                    if (header & RUN_ATTR) { put_u16(rp, (uint16_t)psl); rp += 2; }
                    if (header & RUN_LINK) { put_u16(rp, (uint16_t)(psl >> 16)); rp += 2; }
                }
                bfg = pfg;
                bbg = pbg;
                bsl = psl;
            }
            pfg = c->fg;
            pbg = c->bg;
            psl = sl;
            count = 0;
        }
        count++;
    }
    r->len = (uint32_t)(rp - r->data);
    pen_set(&r->base, bfg, bbg, bsl);
    pen_set(&r->pen, pfg, pbg, psl);
    r->count = count;
    return links;
}

static inline int narrow_uniform_prefix(const struct cell *restrict cells, int len,
                                        uint8_t *restrict dst)
{
#if defined(WSAP_VTCORE_KERNEL_AVX512)
    if (wsap_vtcore_use_avx512())
        return narrow_uniform_prefix_avx512(cells, len, dst);
#endif
#if defined(__aarch64__) && HIST_PUBLIC_CELL_LE
    return narrow_uniform_prefix_neon(cells, len, dst);
#else
    uint32_t sl = (uint32_t)(cells[0].flags & STYLE_FLAGS) | ((uint32_t)cells[0].pad << 16);
    int k = 0;
    for (; k < len; k++) {
        const struct cell *c = &cells[k];
        uint32_t csl = (uint32_t)(c->flags & (STYLE_FLAGS | SHAPE_FLAGS)) | ((uint32_t)c->pad << 16);
        if (c->c - 0x20u >= 0x60u || c->fg != cells[0].fg || c->bg != cells[0].bg || csl != sl)
            break;
        dst[k] = (uint8_t)c->c;
    }
    return k;
#endif
}

#if defined(WSAP_VTCORE_KERNEL_AVX512)
WSAP_VTCORE_TARGET_AVX512
static int uniform_utf8_prefix(const struct cell *cells, int len, uint8_t *dst, struct enc *o,
                               uint32_t *runcells)
{
    uint32_t sl = (uint32_t)(cells[0].flags & STYLE_FLAGS) | ((uint32_t)cells[0].pad << 16);
    const __m512i target = _mm512_setr_epi32(
        0, (int)cells[0].fg, (int)cells[0].bg, (int)sl, 0, (int)cells[0].fg, (int)cells[0].bg, (int)sl,
        0, (int)cells[0].fg, (int)cells[0].bg, (int)sl, 0, (int)cells[0].fg, (int)cells[0].bg, (int)sl);
    const __m512i keep = _mm512_setr_epi32(
        (int)0xFFFF0000u, -1, -1, (int)(STYLE_FLAGS | CELL_WRAP_PAD | CELL_EMOJI | CELL_TEXT | 0xFFFF0000u),
        (int)0xFFFF0000u, -1, -1, (int)(STYLE_FLAGS | CELL_WRAP_PAD | CELL_EMOJI | CELL_TEXT | 0xFFFF0000u),
        (int)0xFFFF0000u, -1, -1, (int)(STYLE_FLAGS | CELL_WRAP_PAD | CELL_EMOJI | CELL_TEXT | 0xFFFF0000u),
        (int)0xFFFF0000u, -1, -1, (int)(STYLE_FLAGS | CELL_WRAP_PAD | CELL_EMOJI | CELL_TEXT | 0xFFFF0000u));
    const __m512i idx_cp = _mm512_setr_epi32(0, 4, 8, 12, 16, 20, 24, 28, 0, 0, 0, 0, 0, 0, 0, 0);
    const __m512i idx_fl = _mm512_setr_epi32(3, 7, 11, 15, 19, 23, 27, 31, 0, 0, 0, 0, 0, 0, 0, 0);
    int i = 0;
    uint32_t bytes = 0, ncells = 0, wide = 0, ascii = 0xFF, nwide = 0;
    for (; i + 8 <= len; i += 8) {
        __m512i v0 = _mm512_loadu_si512((const void *)(cells + i));
        __m512i v1 = _mm512_loadu_si512((const void *)(cells + i + 4));
        __m512i d = _mm512_or_si512(_mm512_xor_si512(_mm512_and_si512(v0, keep), target),
                                    _mm512_xor_si512(_mm512_and_si512(v1, keep), target));
        if (_mm512_test_epi32_mask(d, d))
            break;
        __m256i cp = _mm512_castsi512_si256(_mm512_permutex2var_epi32(v0, idx_cp, v1));
        __m256i fl = _mm512_castsi512_si256(_mm512_permutex2var_epi32(v0, idx_fl, v1));
        __m256i ch = _mm256_max_epu32(cp, _mm256_set1_epi32(0x20));
        __mmask8 ge80 = _mm256_cmpge_epu32_mask(ch, _mm256_set1_epi32(0x80));
        __mmask8 ge800 = _mm256_cmpge_epu32_mask(ch, _mm256_set1_epi32(0x800));
        __mmask8 m_wide = _mm256_test_epi32_mask(fl, _mm256_set1_epi32(CELL_WIDE));
        __mmask8 m_trail = _mm256_test_epi32_mask(fl, _mm256_set1_epi32(CELL_TRAIL));
        __mmask8 surrogate = _mm256_cmplt_epu32_mask(_mm256_sub_epi32(ch, _mm256_set1_epi32(0xD800)),
                                                     _mm256_set1_epi32(0x800));
        if ((m_wide & ~ge800) || (surrogate & ~m_trail))
            break;
        __m256i b1 = _mm256_and_si256(_mm256_srli_epi32(ch, 4), _mm256_set1_epi32(0x00000F00));
        __m256i b2 = _mm256_and_si256(_mm256_slli_epi32(ch, 10), _mm256_set1_epi32(0x003F0000));
        __m256i b3 = _mm256_and_si256(_mm256_slli_epi32(ch, 24), _mm256_set1_epi32(0x3F000000));
        __m256i w = _mm256_or_si256(_mm256_or_si256(b1, b2), _mm256_or_si256(b3, _mm256_set1_epi32((int)0x8080E0F5u)));
        w = _mm256_mask_or_epi32(w, (__mmask8)~ge800, w, _mm256_set1_epi32(0x00400000));
        w = _mm256_mask_mov_epi32(w, (__mmask8)~ge80, _mm256_slli_epi32(ch, 24));
        __m256i bm = _mm256_set1_epi32((int)0x80000000u);
        bm = _mm256_mask_mov_epi32(bm, ge80, _mm256_set1_epi32((int)0x80800000u));
        bm = _mm256_mask_mov_epi32(bm, ge800, _mm256_set1_epi32((int)0x80808000u));
        bm = _mm256_mask_mov_epi32(bm, m_wide, _mm256_set1_epi32((int)0x80808080u));
        bm = _mm256_maskz_mov_epi32((__mmask8)~m_trail, bm);
        __mmask32 keep_bytes = _mm256_movepi8_mask(bm);
        _mm256_storeu_si256((__m256i *)(void *)(dst + bytes), _mm256_maskz_compress_epi8(keep_bytes, w));
        bytes += (uint32_t)wsap_vtcore_popcount32(keep_bytes);
        uint32_t trails = (uint32_t)wsap_vtcore_popcount32(m_trail);
        ncells += 8u - trails + (uint32_t)wsap_vtcore_popcount32(m_wide);
        *runcells += 8u - trails;
        nwide += (uint32_t)wsap_vtcore_popcount32(m_wide);
        wide |= m_wide;
        ascii &= (uint32_t)(uint8_t)~(ge80 & ~m_trail);
    }
    o->bytes = bytes;
    o->cells = ncells;
    o->wide = (uint16_t)nwide;
    o->flags = (wide ? HLINE_HAS_WIDE : 0) | (ascii == 0xFF ? HLINE_NARROW : 0) |
               (cells[0].pad ? HLINE_HAS_LINK : 0);
    return i;
}
#endif

static WSAP_VTCORE_NOINLINE size_t encode_cluster(uint8_t *dst, const struct gstore *g,
                                                       uint32_t handle, uint16_t f)
{
    uint32_t cps[WSAP_VTCORE_GRAPHEME_MAX_LEN];
    int n = wsap_vtcore_gstore_expand(g, handle, cps, WSAP_VTCORE_GRAPHEME_MAX_LEN);
    size_t b = 0;
    dst[b++] = PREFIX_CLUSTER;
    dst[b++] = (uint8_t)((n & 0x1f) | ((f & CELL_WIDE) ? 0x80 : 0) |
                         ((f & CELL_EMOJI) ? 0x40 : 0) | ((f & CELL_TEXT) ? 0x20 : 0));
    for (int k = 0; k < n; k++)
        b += put_utf8(dst + b, cps[k]);
    return b;
}

static size_t encode_shaped(uint8_t *dst, uint32_t cp, uint16_t f, const struct gstore *g,
                            uint8_t *flags)
{
    if (wsap_vtcore_grapheme_is_handle(cp)) {
        *flags |= HLINE_HAS_CLUSTER | ((f & CELL_WIDE) ? HLINE_HAS_WIDE : 0);
        return encode_cluster(dst, g, cp, f);
    }
    if (cp < 0x20)
        cp = ' ';
    uint16_t shape = f & (CELL_WIDE | CELL_EMOJI | CELL_TEXT);
    size_t b = 0;
    if (shape == 0)
        return put_utf8(dst, cp);
    if (shape == CELL_WIDE) {
        *flags |= HLINE_HAS_WIDE;
        dst[b++] = PREFIX_WIDE;
    } else if (shape == (CELL_WIDE | CELL_EMOJI)) {
        *flags |= HLINE_HAS_WIDE;
        dst[b++] = PREFIX_EMOJI;
    } else if (shape == CELL_TEXT) {
        dst[b++] = PREFIX_TEXT;
    } else {
        *flags |= HLINE_HAS_CLUSTER | ((f & CELL_WIDE) ? HLINE_HAS_WIDE : 0);
        dst[b++] = PREFIX_CLUSTER;
        dst[b++] = (uint8_t)(1 | ((f & CELL_WIDE) ? 0x80 : 0) |
                             ((f & CELL_EMOJI) ? 0x40 : 0) | ((f & CELL_TEXT) ? 0x20 : 0));
    }
    return b + put_utf8(dst + b, cp);
}

/* Encodes a uniform-pen prefix of non-shaped BMP cells (ASCII, 0xFFFD, and
 * 2/3-byte UTF-8). Caller guarantees dst has at least len * 3 + 4 bytes. */
static inline int uniform_bmp_prefix(const struct cell *restrict cells, int len,
                                     uint8_t *restrict dst, uint32_t *out_bytes,
                                     bool *out_narrow)
{
    uint32_t fg0 = cells[0].fg, bg0 = cells[0].bg;
    uint32_t sl0 = (uint32_t)(cells[0].flags & STYLE_FLAGS) | ((uint32_t)cells[0].pad << 16);
    int k = 0;
    uint32_t bytes = 0;
    uint32_t non_ascii = 0;
#if defined(__aarch64__) && HIST_PUBLIC_CELL_LE
    const uint32x4_t v_fg = vdupq_n_u32(fg0);
    const uint32x4_t v_bg = vdupq_n_u32(bg0);
    const uint32x4_t v_sl = vdupq_n_u32(sl0);
    const uint32x4_t v_20 = vdupq_n_u32(0x20u);
    const uint32x4_t v_60 = vdupq_n_u32(0x60u);
    const uint32x4_t v_fffd = vdupq_n_u32(0xFFFDu);
    const uint32x4_t v_bmp = vdupq_n_u32(0x10000u - 0x20u);
    const uint32x4_t v_sur_mask = vdupq_n_u32(0xF800u);
    const uint32x4_t v_sur_lo = vdupq_n_u32(0xD800u);
    uint32x4_t v_non_ascii = vdupq_n_u32(0);
    for (; k + 4 <= len; k += 4) {
        uint32x4x4_t v = vld4q_u32((const uint32_t *)(const void *)(cells + k));
        uint32x4_t diff = vorrq_u32(vorrq_u32(veorq_u32(v.val[1], v_fg),
                                              veorq_u32(v.val[2], v_bg)),
                                    veorq_u32(v.val[3], v_sl));
        if (WSAP_VTCORE_EXPECT(vmaxvq_u32(diff) != 0, 0))
            break;
        uint32x4_t d20 = vsubq_u32(v.val[0], v_20);
        uint32x4_t is_asc = vcltq_u32(d20, v_60);
        uint32x4_t is_fffd = vceqq_u32(v.val[0], v_fffd);
        if (WSAP_VTCORE_LIKELY(vminvq_u32(vorrq_u32(is_asc, is_fffd)) != 0)) {
            v_non_ascii = vorrq_u32(v_non_ascii, is_fffd);
            uint32_t c0 = vgetq_lane_u32(v.val[0], 0);
            uint32_t c1 = vgetq_lane_u32(v.val[0], 1);
            uint32_t c2 = vgetq_lane_u32(v.val[0], 2);
            uint32_t c3 = vgetq_lane_u32(v.val[0], 3);
            put_u32(dst + bytes, c0 == 0xFFFDu ? 0x00BDBFEFu : c0);
            bytes += c0 == 0xFFFDu ? 3u : 1u;
            put_u32(dst + bytes, c1 == 0xFFFDu ? 0x00BDBFEFu : c1);
            bytes += c1 == 0xFFFDu ? 3u : 1u;
            put_u32(dst + bytes, c2 == 0xFFFDu ? 0x00BDBFEFu : c2);
            bytes += c2 == 0xFFFDu ? 3u : 1u;
            put_u32(dst + bytes, c3 == 0xFFFDu ? 0x00BDBFEFu : c3);
            bytes += c3 == 0xFFFDu ? 3u : 1u;
            continue;
        }
        uint32x4_t bad_cp = vorrq_u32(vcgeq_u32(d20, v_bmp),
                                      vceqq_u32(vandq_u32(v.val[0], v_sur_mask), v_sur_lo));
        if (WSAP_VTCORE_EXPECT(vmaxvq_u32(bad_cp) != 0, 0))
            break;
        non_ascii = 1;
        bytes += (uint32_t)put_utf8(dst + bytes, vgetq_lane_u32(v.val[0], 0));
        bytes += (uint32_t)put_utf8(dst + bytes, vgetq_lane_u32(v.val[0], 1));
        bytes += (uint32_t)put_utf8(dst + bytes, vgetq_lane_u32(v.val[0], 2));
        bytes += (uint32_t)put_utf8(dst + bytes, vgetq_lane_u32(v.val[0], 3));
    }
    if (!non_ascii)
        non_ascii = vmaxvq_u32(v_non_ascii);
#endif
    for (; k < len; k++) {
        const struct cell *c = &cells[k];
        uint32_t sl = (uint32_t)c->flags | ((uint32_t)c->pad << 16);
        uint32_t cp = c->c;
        if (c->fg != fg0 || c->bg != bg0 || sl != sl0 ||
            cp - 0x20u >= 0x10000u - 0x20u || (cp & 0xF800u) == 0xD800u)
            break;
        if (cp < 0x80u) {
            dst[bytes++] = (uint8_t)cp;
        } else {
            non_ascii = 1;
            bytes += (uint32_t)put_utf8(dst + bytes, cp);
        }
    }
    *out_bytes = bytes;
    *out_narrow = non_ascii == 0;
    return k;
}

static int encode_cells(struct hist_runs *r, const struct cell *cells, int n, uint8_t *dst,
                        size_t cap, const struct gstore *g, struct enc *o)
{
    o->bytes = 0;
    o->cells = 0;
    o->flags = HLINE_NARROW;
    o->wide = 0;
    int i = 0;
    if (n <= 0)
        return 0;
    const struct cell *c0 = &cells[0];
    struct pen_attr pen0 = { c0->fg, c0->bg, (uint16_t)(c0->flags & STYLE_FLAGS), c0->pad };
    bool ascii0 = !(c0->flags & SHAPE_FLAGS) && c0->c - 0x20u < 0x60u;
    if (ascii0)
        i = narrow_uniform_prefix(cells, n, dst);
    if (i == n) {
        hist_runs_add(r, &pen0, (uint32_t)n);
        *o = (struct enc){ .bytes = (uint32_t)n, .cells = (uint32_t)n,
            .flags = (uint8_t)(HLINE_NARROW | (c0->pad ? HLINE_HAS_LINK : 0)) };
        return n;
    }
    const struct cell *ci = &cells[i];
    if (i > 0 && !(ci->flags & SHAPE_FLAGS) && ci->c - 0x20u < 0x60u) {
        i += narrow_any_pen_prefix(ci, n - i, dst + i);
        uint32_t links = runs_scan(r, cells, i);
        *o = (struct enc){ .bytes = (uint32_t)i, .cells = (uint32_t)i,
            .flags = (uint8_t)(HLINE_NARROW | (links ? HLINE_HAS_LINK : 0)) };
        if (i == n)
            return n;
    } else if (i > 0) {
        hist_runs_add(r, &pen0, (uint32_t)i);
        *o = (struct enc){ .bytes = (uint32_t)i, .cells = (uint32_t)i,
            .flags = (uint8_t)(HLINE_NARROW | (c0->pad ? HLINE_HAS_LINK : 0)) };
    }
    if (i < n && !(cells[i].flags & SHAPE_FLAGS) &&
        cells[i].c >= 0x80u && cells[i].c < 0x10000u && (cells[i].c & 0xF800u) != 0xD800u &&
        o->bytes + (size_t)(n - i) * 3u + 4u <= cap) {
        uint32_t ub = 0;
        bool unarrow = false;
        const struct cell *cu = &cells[i];
        int k = uniform_bmp_prefix(cu, n - i, dst + o->bytes, &ub, &unarrow);
        if (k > 0) {
            hist_runs_add_pen(r, (struct text_pen){ cu->fg, cu->bg,
                              (uint32_t)(cu->flags & STYLE_FLAGS) | ((uint32_t)cu->pad << 16) },
                              (uint32_t)k);
            o->bytes += ub;
            o->cells += (uint32_t)k;
            if (!unarrow)
                o->flags &= (uint8_t)~HLINE_NARROW;
            if (cu->pad)
                o->flags |= HLINE_HAS_LINK;
            i += k;
            if (i == n)
                return n;
        }
    }
#if defined(WSAP_VTCORE_KERNEL_AVX512)
    if (wsap_vtcore_use_avx512() && n - i >= 8 && ((cells[i].flags & SHAPE_FLAGS) || cells[i].c >= 0x80)) {
        struct enc u;
        uint32_t runcells = 0;
        const struct cell *cu = &cells[i];
        int k = uniform_utf8_prefix(cu, n - i, dst + o->bytes, &u, &runcells);
        if (k > 0) {
            hist_runs_add_pen(r, (struct text_pen){ cu->fg, cu->bg,
                              (uint32_t)(cu->flags & STYLE_FLAGS) | ((uint32_t)cu->pad << 16) }, runcells);
            o->bytes += u.bytes;
            o->cells += u.cells;
            o->wide += u.wide;
            o->flags = (uint8_t)((o->flags & u.flags & HLINE_NARROW) |
                                 ((o->flags | u.flags) & ~HLINE_NARROW));
            i += k;
            if (i == n)
                return n;
        }
    }
#endif

    uint32_t pfg = r->pen.fg, pbg = r->pen.bg, psl = pen_sl(&r->pen);
    uint32_t bfg = r->base.fg, bbg = r->base.bg, bsl = pen_sl(&r->base);
    uint32_t count = r->count;
    uint8_t *rp = r->data + r->len;
    uint32_t bytes = o->bytes, ncells = o->cells, nwide = o->wide;
    uint8_t flags = o->flags;
    uint32_t links = 0;
    uint32_t non_ascii_or = 0;
    for (; i < n; i++) {
        const struct cell *c = &cells[i];
        uint16_t f = c->flags;
        if (WSAP_VTCORE_EXPECT((f & (CELL_TRAIL | CELL_WRAP_PAD)) != 0, 0))
            continue;
        uint32_t cp = c->c;
        uint16_t shape = f & (CELL_WIDE | CELL_EMOJI | CELL_TEXT);
        bool fast_asc_fffd = shape == 0 && (cp == 0xFFFDu || cp - 0x20u < 0x60u);
        if (!fast_asc_fffd && wsap_vtcore_grapheme_is_handle(cp) &&
            bytes + CLUSTER_BYTES + (size_t)(n - i) * CELL_BYTES > cap)
            break;
        uint32_t sl = (uint32_t)(f & STYLE_FLAGS) | ((uint32_t)c->pad << 16);
        links |= c->pad;
        if (WSAP_VTCORE_EXPECT(((c->fg ^ pfg) | (c->bg ^ pbg) | (sl ^ psl)) != 0, 0)) {
            if (count) {
                uint32_t header = (pfg != bfg ? RUN_FG : 0) | (pbg != bbg ? RUN_BG : 0) |
                                  ((uint16_t)psl != (uint16_t)bsl ? RUN_ATTR : 0) |
                                  ((psl >> 16) != (bsl >> 16) ? RUN_LINK : 0);
                *rp++ = (uint8_t)header;
                if (WSAP_VTCORE_EXPECT(count < 0x80, 1))
                    *rp++ = (uint8_t)count;
                else
                    rp += put_varint(rp, count);
                put_u32(rp, pfg);
                rp += (header & RUN_FG) ? 4 : 0;
                put_u32(rp, pbg);
                rp += (header & RUN_BG) ? 4 : 0;
                if (WSAP_VTCORE_EXPECT(header & (RUN_ATTR | RUN_LINK), 0)) {
                    if (header & RUN_ATTR) { put_u16(rp, (uint16_t)psl); rp += 2; }
                    if (header & RUN_LINK) { put_u16(rp, (uint16_t)(psl >> 16)); rp += 2; }
                }
                bfg = pfg;
                bbg = pbg;
                bsl = psl;
            }
            pfg = c->fg;
            pbg = c->bg;
            psl = sl;
            count = 0;
        }
        count++;
        if (WSAP_VTCORE_LIKELY(fast_asc_fffd)) {
            non_ascii_or |= cp;
            put_u32(dst + bytes, cp == 0xFFFDu ? 0x00BDBFEFu : cp);
            bytes += cp == 0xFFFDu ? 3u : 1u;
            ncells++;
            continue;
        }
        nwide += (f & CELL_WIDE) != 0;
        flags &= (uint8_t)~HLINE_NARROW;
        if ((shape == 0 || shape == CELL_WIDE) &&
            cp >= 0x80u && cp < 0x10000u && (cp & 0xF800u) != 0xD800u) {
            if (shape) {
                dst[bytes++] = PREFIX_WIDE;
                flags |= HLINE_HAS_WIDE;
                ncells++;
            }
            bytes += (uint32_t)put_utf8(dst + bytes, cp);
            ncells++;
            continue;
        }
        bytes += (uint32_t)encode_shaped(dst + bytes, cp, f, g, &flags);
        ncells += (f & CELL_WIDE) ? 2 : 1;
    }
    if (non_ascii_or >= 0x80u)
        flags &= (uint8_t)~HLINE_NARROW;
    r->len = (uint32_t)(rp - r->data);
    pen_set(&r->base, bfg, bbg, bsl);
    pen_set(&r->pen, pfg, pbg, psl);
    r->count = count;
    o->bytes = bytes;
    o->cells = ncells;
    o->wide = (uint16_t)nwide;
    o->flags = flags | (links ? HLINE_HAS_LINK : 0);
    return i;
}

static inline uint8_t row_count_byte(uint64_t rows)
{
    return rows < ROWS_UNKNOWN ? (uint8_t)rows : ROWS_UNKNOWN;
}

#define HLINE_NARROW_TAIL ((uint64_t)HLINE_NARROW << 48 | 1ULL << 56)

static const struct hline HLINE_BLANK = {
    .off = NO_TEXT, .flags = HLINE_NARROW, .wrap_rows = 1,
};

static inline void part_put_narrow_rows(struct hline *p, uint32_t off, uint32_t len, uint32_t rows)
{
    uint64_t v[2] = {
        (uint64_t)off | (uint64_t)len << 32,
        (uint64_t)len | ((uint64_t)HLINE_NARROW << 48) | ((uint64_t)row_count_byte(rows) << 56),
    };
    memcpy(p, v, sizeof(v));
}

static inline void part_put_narrow(struct hline *p, uint32_t off, uint32_t len)
{
    uint64_t v[2] = {
        (uint64_t)off | (uint64_t)len << 32,
        (uint64_t)len | HLINE_NARROW_TAIL,
    };
    memcpy(p, v, sizeof(v));
}

static void walk_advance(struct hist *h);

static inline uint64_t cheap_rows(uint64_t cells, uint64_t wide, int cols)
{
    return rows_narrow(cols == 1 ? cells - wide : cells, cols);
}

/* A wide glyph can leave a column unused. Resolve that ambiguity before
 * adding a closed line to the total, since it shifts every following row. */
static inline void count_closed(struct hist *h, struct hline *first, uint64_t rows,
                                uint8_t flags)
{
    if (rows && h->wrap_cols && h->rows_id == hist_end_id(h) - 1) {
        if (rows > 1 && h->wrap_cols > 1 && (flags & (HLINE_HAS_WIDE | HLINE_HAS_CLUSTER)))
            rows = (uint64_t)wsap_vtcore_hist_line_rows(h, h->rows_id, h->wrap_cols);
        first->wrap_rows = row_count_byte(rows);
        h->counted_rows += rows;
        h->rows_id++;
    }
}

static void build_wide_map(const uint8_t *t, uint32_t text_len, uint8_t *wmap, uint32_t wbytes)
{
    memset(wmap, 0, wbytes);
    const uint8_t *end = t + text_len;
    const uint8_t *safe_end = text_len >= 4 ? end - 4 : t;
    uint32_t pos = 0;
#if defined(__aarch64__)
    const int8x16_t k_cont = vdupq_n_s8(-64);
#endif
    while (t < end) {
#if defined(__aarch64__)
        /* Blocks without bytes >= PREFIX_WIDE contain only plain narrow cells;
         * every non-continuation byte advances pos by 1. */
        while (t + 64 <= end) {
            uint8x16_t v0 = vld1q_u8(t);
            uint8x16_t v1 = vld1q_u8(t + 16);
            uint8x16_t v2 = vld1q_u8(t + 32);
            uint8x16_t v3 = vld1q_u8(t + 48);
            uint8x16_t mx = vmaxq_u8(vmaxq_u8(v0, v1), vmaxq_u8(v2, v3));
            if (WSAP_VTCORE_EXPECT(vmaxvq_u8(mx) >= PREFIX_WIDE, 0))
                break;
            uint8x16_t s = vaddq_u8(
                vaddq_u8(vcgeq_s8(vreinterpretq_s8_u8(v0), k_cont),
                         vcgeq_s8(vreinterpretq_s8_u8(v1), k_cont)),
                vaddq_u8(vcgeq_s8(vreinterpretq_s8_u8(v2), k_cont),
                         vcgeq_s8(vreinterpretq_s8_u8(v3), k_cont)));
            pos += (uint32_t)(-(int8_t)vaddvq_s8(vreinterpretq_s8_u8(s)));
            t += 64;
        }
        while (t + 16 <= end) {
            uint8x16_t v = vld1q_u8(t);
            if (WSAP_VTCORE_EXPECT(vmaxvq_u8(v) >= PREFIX_WIDE, 0))
                break;
            uint8x16_t nc = vcgeq_s8(vreinterpretq_s8_u8(v), k_cont);
            pos += (uint32_t)(-(int8_t)vaddvq_s8(vreinterpretq_s8_u8(nc)));
            t += 16;
        }
        while (t < end && (*t & 0xC0u) == 0x80u)
            t++;
#endif
        while (t < safe_end) {
            uint8_t b = *t;
            if (WSAP_VTCORE_EXPECT(b >= PREFIX_WIDE, 0))
                break;
            t += 1u + (b >= 0x80u) + (b >= 0xE0u) + (b >= 0xF0u);
            pos++;
        }
        if (t >= end)
            break;
        uint8_t b = *t;
        if (b < PREFIX_WIDE) {
            t += 1u + (b >= 0x80u) + (b >= 0xE0u) + (b >= 0xF0u);
            if (t > end)
                t = end;
            pos++;
        } else if (b == PREFIX_TEXT) {
            t++;
            if (t < end) {
                uint8_t b1 = *t;
                t += 1u + (b1 >= 0x80u) + (b1 >= 0xE0u) + (b1 >= 0xF0u);
                if (t > end)
                    t = end;
            }
            pos++;
        } else if (b != PREFIX_CLUSTER) {
            wmap[pos >> 3] |= (uint8_t)(1u << (pos & 7));
            t++;
            if (t < end) {
                uint8_t b1 = *t;
                t += 1u + (b1 >= 0x80u) + (b1 >= 0xE0u) + (b1 >= 0xF0u);
                if (t > end)
                    t = end;
            }
            pos += 2;
        } else {
            if (t + 1 >= end)
                break;
            uint8_t k = t[1];
            if (k & 0x80)
                wmap[pos >> 3] |= (uint8_t)(1u << (pos & 7));
            pos += (k & 0x80) ? 2u : 1u;
            t += 2;
            uint32_t cp;
            for (int j = 0; j < (k & 0x1f) && t < end; j++)
                t += get_utf8(t, end, &cp);
        }
    }
}

static inline void part_append_wide_map(struct hist *h, struct hline *p, uint32_t *endp)
{
    if (p->wide == 0 || p->cells == 2u * p->wide)
        return;
    uint32_t wbytes = ((uint32_t)p->cells + 7u) >> 3;
    if (*endp + wbytes > HIST_PAGE_USABLE)
        return;
    uint32_t pg = p->off >> 16;
    build_wide_map(h->pages[pg] + (p->off & 0xffff), p->text_len, h->pages[pg] + *endp, wbytes);
    *endp += wbytes;
    p->flags |= HLINE_WIDE_MAP;
}

static bool push_line(struct hist *h, const struct cell *cells, int len, const char *ascii,
                      const struct pen_attr *pen, const struct gstore *g)
{
    if (h->lines >= h->line_limit)
        evict_line(h);
    size_t runs_need = ascii ? RUN_MAX * 2 : (size_t)(len + 2) * RUN_MAX;
    size_t text_need = ascii ? (size_t)len : (size_t)len * CELL_BYTES;
    int pg = page_for(h, text_need + runs_need + RUN_MAX);
    if (pg < 0 || !ring_fit(h, 1) || !runs_reserve(&h->runs, runs_need + RUN_MAX))
        return false;
    uint32_t off = h->page_used[pg];
    uint8_t *dst = h->pages[pg] + off;
    runs_reset(&h->runs);
    struct enc e;
    if (ascii) {
        bytes_copy_small(dst, ascii, len);
        hist_runs_add(&h->runs, pen, (uint32_t)len);
        e = (struct enc){ .bytes = (uint32_t)len, .cells = (uint32_t)len,
            .flags = (uint8_t)(HLINE_NARROW | (pen->link ? HLINE_HAS_LINK : 0)) };
    } else {
        size_t cap = HIST_PAGE_USABLE - off - (runs_need + RUN_MAX);
        if (encode_cells(&h->runs, cells, len, dst, cap, g, &e) < len)
            return false;
    }
    runs_finish(&h->runs);
    if (h->runs.len)
        memcpy(dst + e.bytes, h->runs.data, h->runs.len);
    struct hline *p = part(h, h->head++);
    *p = (struct hline){
        .off = ((uint32_t)pg << 16) | off,
        .text_len = e.bytes,
        .cells = (uint16_t)e.cells,
        .wide = e.wide,
        .attr_len = (uint16_t)h->runs.len,
        .flags = e.flags,
        .wrap_rows = ROWS_UNKNOWN,
    };
    uint32_t end = off + e.bytes + h->runs.len;
    part_append_wide_map(h, p, &end);
    h->page_used[pg] = end;
    h->page_parts[pg]++;
    h->lines++;
    h->all_blank = false;
    h->runs.len = 0;
    if (h->wrap_cols)
        count_closed(h, p, cheap_rows(e.cells, e.wide, h->wrap_cols), e.flags);
    return true;
}

static inline WSAP_VTCORE_ALWAYS_INLINE uint8_t *
emit_run_raw(uint8_t *rp, uint32_t bfg, uint32_t bbg, uint32_t bsl,
             uint32_t pfg, uint32_t pbg, uint32_t psl, uint32_t count)
{
    if (WSAP_VTCORE_EXPECT(count < 0x80 && (psl >> 16) == (bsl >> 16), 1)) {
        uint32_t dfg = pfg != bfg;
        uint32_t dbg = pbg != bbg;
        uint32_t dattr = (uint16_t)psl != (uint16_t)bsl;
        rp[0] = (uint8_t)(dfg | (dbg << 1) | (dattr << 2));
        rp[1] = (uint8_t)count;
        rp += 2;
        put_u32(rp, pfg);
        rp += dfg * 4;
        put_u32(rp, pbg);
        rp += dbg * 4;
        put_u16(rp, (uint16_t)psl);
        return rp + dattr * 2;
    }
    uint32_t header = (pfg != bfg ? RUN_FG : 0) | (pbg != bbg ? RUN_BG : 0) |
                      ((uint16_t)psl != (uint16_t)bsl ? RUN_ATTR : 0) |
                      ((psl >> 16) != (bsl >> 16) ? RUN_LINK : 0);
    *rp++ = (uint8_t)header;
    rp += put_varint(rp, count);
    if (header & RUN_FG) { put_u32(rp, pfg); rp += 4; }
    if (header & RUN_BG) { put_u32(rp, pbg); rp += 4; }
    if (header & RUN_ATTR) { put_u16(rp, (uint16_t)psl); rp += 2; }
    if (header & RUN_LINK) { put_u16(rp, (uint16_t)(psl >> 16)); rp += 2; }
    return rp;
}

static inline WSAP_VTCORE_ALWAYS_INLINE void
commit_closed_part(struct hist *h, uint32_t pg, uint32_t off, uint32_t text_len,
                   uint16_t ncells, uint16_t wide, uint16_t attr_len, uint8_t flags)
{
    if (WSAP_VTCORE_EXPECT(h->lines >= h->line_limit, 1)) {
        if (WSAP_VTCORE_EXPECT(!h->cont_count && h->tail < h->head, 1)) {
            const struct hline *f = part(h, h->tail);
            if (WSAP_VTCORE_EXPECT(!(f->flags & HLINE_OPEN) &&
                                   (f->wrap_rows != ROWS_UNKNOWN || !h->wrap_cols ||
                                    h->base_id >= h->rows_id), 1)) {
                if (WSAP_VTCORE_EXPECT(h->wrap_cols && h->base_id < h->rows_id, 0))
                    h->counted_rows -= f->wrap_rows;
                if (WSAP_VTCORE_EXPECT(f->off != NO_TEXT, 1))
                    page_drop_ref(h, f->off >> 16);
                h->tail++;
                h->base_id++;
                if (h->rows_id < h->base_id)
                    h->rows_id = h->base_id;
                goto store;
            }
        }
        evict_line(h);
    }
    h->lines++;
store:;
    uint64_t r = 0;
    uint8_t wbyte = ROWS_UNKNOWN;
    bool count_now = h->wrap_cols && h->rows_id == hist_end_id(h) - 1;
    if (WSAP_VTCORE_EXPECT(count_now, 0)) {
        if (wide && ncells == 2u * wide && h->wrap_cols > 1)
            r = rows_narrow(wide, h->wrap_cols >> 1);
        else
            r = cheap_rows(ncells, wide, h->wrap_cols);
        wbyte = row_count_byte(r);
    }
    struct hline *q = part(h, h->head++);
    uint64_t v[2] = {
        (uint64_t)((pg << 16) | off) | ((uint64_t)text_len << 32),
        (uint64_t)ncells | ((uint64_t)wide << 16) | ((uint64_t)attr_len << 32) |
            ((uint64_t)flags << 48) | ((uint64_t)wbyte << 56),
    };
    memcpy(q, v, sizeof(v));
    h->page_used[pg] = off + text_len + attr_len;
    h->page_parts[pg]++;
    h->all_blank = false;
    if (WSAP_VTCORE_EXPECT(count_now, 0)) {
        h->counted_rows += r;
        h->rows_id++;
    }
}

static inline bool push_closed_fast(struct hist *restrict h, const struct cell *restrict cells, int len)
{
    uint32_t pg = h->cur_page;
    bool full = h->lines >= h->line_limit;
    if (WSAP_VTCORE_EXPECT(pg >= h->npages || !h->ring ||
                           (!full && h->head - h->tail > h->ring_mask), 0))
        return false;
    uint32_t off = h->page_used[pg];
    uint8_t *dst = h->pages[pg] + off;
    const struct cell *c0 = &cells[0];

    if (WSAP_VTCORE_LIKELY(!(c0->flags & SHAPE_FLAGS) && c0->c - 0x20u < 0x60u)) {
        if (WSAP_VTCORE_EXPECT(off + (uint32_t)len + RUN_MAX > HIST_PAGE_USABLE, 0))
            return false;
        int k = narrow_uniform_prefix(cells, len, dst);
        if (k == len) {
            struct pen_attr pen = {
                c0->fg, c0->bg, (uint16_t)(c0->flags & STYLE_FLAGS), c0->pad,
            };
            uint32_t attr = 0;
            if (!pen_attr_is_default(&pen)) {
                struct pen_attr base = pen_attr_default();
                attr = (uint32_t)(emit_run(dst + len, &base, &pen, (uint32_t)len) - (dst + len));
            }
            commit_closed_part(h, pg, off, (uint32_t)len, (uint16_t)len, 0, (uint16_t)attr,
                               (uint8_t)(HLINE_NARROW | (pen.link ? HLINE_HAS_LINK : 0)));
            return true;
        }
        /* Keep dst[0..k-1] and finish ASCII + runs in a single fused pass straight into the page. */
        if (k <= 0 || (cells[k].flags & SHAPE_FLAGS) || cells[k].c - 0x20u >= 0x60u) {
            if (k > 0 && !(cells[k].flags & SHAPE_FLAGS) &&
                cells[k].c >= 0x80u && cells[k].c < 0x10000u && (cells[k].c & 0xF800u) != 0xD800u &&
                cells[k].fg == c0->fg && cells[k].bg == c0->bg &&
                cells[k].flags == c0->flags && cells[k].pad == c0->pad &&
                off + (uint32_t)k + (uint32_t)(len - k) * 3u + RUN_MAX + 4u <= HIST_PAGE_USABLE) {
                uint32_t ub = 0;
                bool unarrow = false;
                if (uniform_bmp_prefix(cells + k, len - k, dst + k, &ub, &unarrow) == len - k) {
                    uint32_t tlen = (uint32_t)k + ub;
                    struct pen_attr pen = {
                        c0->fg, c0->bg, (uint16_t)(c0->flags & STYLE_FLAGS), c0->pad,
                    };
                    uint32_t attr = 0;
                    if (!pen_attr_is_default(&pen)) {
                        struct pen_attr base = pen_attr_default();
                        attr = (uint32_t)(emit_run(dst + tlen, &base, &pen, (uint32_t)len) - (dst + tlen));
                    }
                    commit_closed_part(h, pg, off, tlen, (uint16_t)len, 0, (uint16_t)attr,
                                       (uint8_t)((unarrow ? HLINE_NARROW : 0) |
                                                 (pen.link ? HLINE_HAS_LINK : 0)));
                    return true;
                }
            }
            return false;
        }
        size_t max_runs = (size_t)(len - k + 2) * RUN_MAX;
        if (off + (size_t)len + max_runs > HIST_PAGE_USABLE)
            return false;

        uint32_t bfg = WSAP_VTCORE_COLOR_FG, bbg = WSAP_VTCORE_COLOR_BG, bsl = 0;
        uint32_t pfg = c0->fg, pbg = c0->bg;
        uint32_t psl = (uint32_t)(c0->flags & STYLE_FLAGS) | ((uint32_t)c0->pad << 16);
        uint32_t count = (uint32_t)k;
        uint32_t links = c0->pad;
        uint8_t *rp_start = dst + len, *rp = rp_start;
        int i = k;
#if defined(__aarch64__) && HIST_PUBLIC_CELL_LE
        const uint32x4_t v_20 = vdupq_n_u32(0x20u);
        const uint32x4_t v_60 = vdupq_n_u32(0x60u);
        const uint32x4_t v_shape = vdupq_n_u32(SHAPE_FLAGS);
        while (i + 4 <= len) {
            uint32x4x4_t v = vld4q_u32((const uint32_t *)(const void *)(cells + i));
            uint32x4_t bad = vorrq_u32(vcgeq_u32(vsubq_u32(v.val[0], v_20), v_60),
                                       vandq_u32(v.val[3], v_shape));
            if (WSAP_VTCORE_EXPECT(vmaxvq_u32(bad) != 0, 0))
                return false;
            uint16x4_t h16 = vmovn_u32(v.val[0]);
            uint32_t packed = vget_lane_u32(
                vreinterpret_u32_u8(vmovn_u16(vcombine_u16(h16, h16))), 0);
            put_u32(dst + i, packed);

            uint32x4_t dfg = veorq_u32(v.val[1], vdupq_n_u32(pfg));
            uint32x4_t dbg = veorq_u32(v.val[2], vdupq_n_u32(pbg));
            uint32x4_t dsl = veorq_u32(v.val[3], vdupq_n_u32(psl));
            if (vmaxvq_u32(vorrq_u32(vorrq_u32(dfg, dbg), dsl)) == 0) {
                count += 4;
                i += 4;
                continue;
            }
            if (WSAP_VTCORE_LIKELY(pbg == bbg && psl == bsl && count < 0x80 &&
                                   vmaxvq_u32(vorrq_u32(dbg, dsl)) == 0)) {
                uint32_t f0 = vgetq_lane_u32(v.val[1], 0);
                uint32_t f1 = vgetq_lane_u32(v.val[1], 1);
                uint32_t f2 = vgetq_lane_u32(v.val[1], 2);
                uint32_t f3 = vgetq_lane_u32(v.val[1], 3);
                if (WSAP_VTCORE_LIKELY(f0 != pfg && f1 != f0 && f2 != f1 && f3 != f2)) {
                    uint32_t has_fg = pfg != bfg;
                    rp[0] = (uint8_t)has_fg;
                    rp[1] = (uint8_t)count;
                    put_u32(rp + 2, pfg);
                    rp += 2 + has_fg * 4;
                    uint64_t r0 = UINT64_C(0x0101) | ((uint64_t)f0 << 16);
                    uint64_t r1 = UINT64_C(0x0101) | ((uint64_t)f1 << 16);
                    uint64_t r2 = UINT64_C(0x0101) | ((uint64_t)f2 << 16);
                    memcpy(rp,      &r0, 8);
                    memcpy(rp + 6,  &r1, 8);
                    memcpy(rp + 12, &r2, 8);
                    rp += 18;
                    bfg = f2;
                    pfg = f3;
                    count = 1;
                    i += 4;
                    continue;
                }
            }
            for (int j = 0; j < 4; j++) {
                const struct cell *c = &cells[i + j];
                uint32_t sl = (uint32_t)(c->flags & STYLE_FLAGS) | ((uint32_t)c->pad << 16);
                links |= c->pad;
                if (((c->fg ^ pfg) | (c->bg ^ pbg) | (sl ^ psl)) != 0) {
                    rp = emit_run_raw(rp, bfg, bbg, bsl, pfg, pbg, psl, count);
                    bfg = pfg; bbg = pbg; bsl = psl;
                    pfg = c->fg; pbg = c->bg; psl = sl;
                    count = 0;
                }
                count++;
            }
            i += 4;
        }
#endif
        for (; i < len; i++) {
            const struct cell *c = &cells[i];
            if (c->c - 0x20u >= 0x60u || (c->flags & SHAPE_FLAGS))
                return false;
            dst[i] = (uint8_t)c->c;
            uint32_t sl = (uint32_t)(c->flags & STYLE_FLAGS) | ((uint32_t)c->pad << 16);
            links |= c->pad;
            if (((c->fg ^ pfg) | (c->bg ^ pbg) | (sl ^ psl)) != 0) {
                rp = emit_run_raw(rp, bfg, bbg, bsl, pfg, pbg, psl, count);
                bfg = pfg; bbg = pbg; bsl = psl;
                pfg = c->fg; pbg = c->bg; psl = sl;
                count = 0;
            }
            count++;
        }
        if (count && (pfg != WSAP_VTCORE_COLOR_FG || pbg != WSAP_VTCORE_COLOR_BG || psl != 0))
            rp = emit_run_raw(rp, bfg, bbg, bsl, pfg, pbg, psl, count);
        uint32_t attr = (uint32_t)(rp - rp_start);
        commit_closed_part(h, pg, off, (uint32_t)len, (uint16_t)len, 0, (uint16_t)attr,
                           (uint8_t)(HLINE_NARROW | (links ? HLINE_HAS_LINK : 0)));
        return true;
    }

    if (!(c0->flags & SHAPE_FLAGS) &&
        c0->c >= 0x80u && c0->c < 0x10000u && (c0->c & 0xF800u) != 0xD800u &&
        off + (uint32_t)len * 3u + RUN_MAX + 4u <= HIST_PAGE_USABLE) {
        uint32_t ub = 0;
        bool unarrow = false;
        if (uniform_bmp_prefix(cells, len, dst, &ub, &unarrow) == len) {
            struct pen_attr pen = {
                c0->fg, c0->bg, (uint16_t)(c0->flags & STYLE_FLAGS), c0->pad,
            };
            uint32_t attr = 0;
            if (!pen_attr_is_default(&pen)) {
                struct pen_attr base = pen_attr_default();
                attr = (uint32_t)(emit_run(dst + ub, &base, &pen, (uint32_t)len) - (dst + ub));
            }
            commit_closed_part(h, pg, off, ub, (uint16_t)len, 0, (uint16_t)attr,
                               (uint8_t)((unarrow ? HLINE_NARROW : 0) |
                                         (pen.link ? HLINE_HAS_LINK : 0)));
            return true;
        }
    }

#if defined(__aarch64__) && HIST_PUBLIC_CELL_LE
    if (c0->flags == CELL_WIDE && c0->pad == 0 &&
        c0->fg == WSAP_VTCORE_COLOR_FG && c0->bg == WSAP_VTCORE_COLOR_BG &&
        (len & 1) == 0 && off + (uint32_t)len * 2u <= HIST_PAGE_USABLE) {
        if (uniform_cjk_prefix_neon(cells, len, dst) == len) {
            commit_closed_part(h, pg, off, (uint32_t)len * 2u, (uint16_t)len,
                               (uint16_t)(len >> 1), 0, HLINE_HAS_WIDE);
            return true;
        }
    }
#endif
    return false;
}

static struct hline *begin_line(struct hist *h, size_t need)
{
    if (h->lines >= h->line_limit)
        evict_line(h);
    int pg = page_for(h, need);
    if (pg < 0 || !ring_fit(h, 1))
        return NULL;
    struct hline *p = part(h, h->head++);
    *p = (struct hline){
        .off = ((uint32_t)pg << 16) | h->page_used[pg],
        .flags = HLINE_NARROW | HLINE_OPEN,
        .wrap_rows = ROWS_UNKNOWN,
    };
    h->page_parts[pg]++;
    h->lines++;
    h->last_id = hist_end_id(h) - 1;
    h->last_cells = h->last_wide = 0;
    h->all_blank = false;
    h->walk_on = false;
    runs_reset(&h->runs);
    return p;
}

static void close_part(struct hist *h, struct hline *p)
{
    runs_finish(&h->runs);
    uint32_t pg = p->off >> 16;
    uint32_t end = (p->off & 0xffff) + p->text_len;
    if (h->runs.len) {
        memcpy(h->pages[pg] + end, h->runs.data, h->runs.len);
        p->attr_len = (uint16_t)h->runs.len;
        end += h->runs.len;
    }
    part_append_wide_map(h, p, &end);
    h->page_used[pg] = end;
    p->flags &= (uint8_t)~HLINE_OPEN;
}

void wsap_vtcore_hist_close_open_line(struct hist *h)
{
    struct hline *p = open_part(h);
    if (!p)
        return;
    close_part(h, p);
    h->dec.valid = false;
    runs_reset(&h->runs);
    uint64_t id = hist_end_id(h) - 1;
    int cols = h->wrap_cols;
    if (!cols) {
        h->walk_on = false;
        return;
    }
    uint64_t first = line_first(h, id);
    bool one_part = first == h->head - 1;
    uint64_t rows = one_part
                    ? cheap_rows(p->cells, p->wide, cols)
                    : cheap_rows(wsap_vtcore_hist_line_cells(h, id), wsap_vtcore_hist_line_wide(h, id), cols);
    uint8_t flags = one_part ? p->flags : wsap_vtcore_hist_line_flags(h, id);
    /* The walk of the open line has the exact count of its first rows. Walk
     * the rest of the line here, so the count of the closed line reads the
     * walk and does not walk the whole line again. */
    if (h->walk_on) {
        walk_advance(h);
        if (!rows)
            rows = h->walk_rows;
    }
    count_closed(h, part(h, first), rows, flags);
    h->walk_on = false;
}

static struct hline *open_room(struct hist *h, struct hline *p, size_t text_need,
                               size_t runs_need, uint32_t add_cells)
{
    /* The decode cache can retain pointers into this line's run buffer. */
    h->dec.valid = false;
    uint32_t start = p->off & 0xffff;
    size_t runs = h->runs.len + runs_need + RUN_MAX;
    if (WSAP_VTCORE_EXPECT(start + p->text_len + text_need + runs <= HIST_PAGE_USABLE &&
                         p->cells + add_cells <= HIST_MAX_PART_CELLS &&
                         runs <= UINT16_MAX, 1))
        return p;

    if (p->text_len + text_need + runs <= HIST_PAGE_USABLE / 4 &&
        p->cells + add_cells <= HIST_MAX_PART_CELLS && start > 0) {
        uint32_t old_pg = p->off >> 16;
        int pg = h->page_parts[old_pg] == 1 ? -1 : page_next(h);
        if (pg >= 0) {
            memcpy(h->pages[pg], h->pages[old_pg] + start, p->text_len);
            if (h->page_used[old_pg] == start + p->text_len)
                h->page_used[old_pg] = start;
            page_drop_ref(h, old_pg);
            p->off = (uint32_t)pg << 16;
            h->page_parts[pg]++;
            h->page_used[pg] = p->text_len;
            return p;
        }
        if (h->page_parts[old_pg] == 1) {
            memmove(h->pages[old_pg], h->pages[old_pg] + start, p->text_len);
            p->off = old_pg << 16;
            if (h->cur_page != old_pg && h->cur_page < h->npages && !h->page_parts[h->cur_page])
                h->free_pages[h->nfree++] = (uint16_t)h->cur_page;
            h->cur_page = old_pg;
            h->page_used[old_pg] = p->text_len;
            return p;
        }
    }

    struct pen_attr pen = h->runs.pen;
    runs_finish(&h->runs);
    uint32_t pg0 = p->off >> 16;
    uint32_t end = (p->off & 0xffff) + p->text_len;
    if (h->runs.len) {
        memcpy(h->pages[pg0] + end, h->runs.data, h->runs.len);
        p->attr_len = (uint16_t)h->runs.len;
        end += h->runs.len;
    }
    h->page_used[pg0] = end;
    int pg = page_next(h);
    if (pg < 0) {
        if (h->tail + 1 != h->head || h->page_parts[pg0] != 1)
            return NULL;
        h->page_used[pg0] = 0;
        if (h->base_cell_id != h->base_id) {
            h->base_cell_id = h->base_id;
            h->base_cell = 0;
        }
        h->base_cell += p->cells;
        h->last_cells = h->last_wide = 0;
        h->index_epoch++;
        if (h->cur_page != pg0 && h->cur_page < h->npages && !h->page_parts[h->cur_page])
            h->free_pages[h->nfree++] = (uint16_t)h->cur_page;
        h->cur_page = pg0;
        *p = (struct hline){
            .off = pg0 << 16,
            .flags = HLINE_OPEN | HLINE_NARROW | (p->flags & HLINE_CONT),
            .wrap_rows = ROWS_UNKNOWN,
        };
        h->walk_on = false;
        runs_reset(&h->runs);
        h->runs.pen = pen;
        return p;
    }
    if (!ring_fit(h, 1))
        return NULL;
    p = part(h, h->head - 1);
    p->flags &= (uint8_t)~HLINE_OPEN;
    struct hline *q = part(h, h->head++);
    *q = (struct hline){
        .off = ((uint32_t)pg << 16) | h->page_used[pg],
        .flags = HLINE_OPEN | HLINE_CONT | HLINE_NARROW,
        .wrap_rows = ROWS_UNKNOWN,
    };
    h->page_parts[pg]++;
    if (!cont_push(h, h->head - 1)) {
        h->page_parts[pg]--;
        h->head--;
        p->flags |= HLINE_OPEN;
        return NULL;
    }
    runs_reset(&h->runs);
    h->runs.pen = pen;
    return q;
}

static inline void part_add(struct hist *h, struct hline *p, const struct enc *e)
{
    p->text_len += e->bytes;
    p->cells += (uint16_t)e->cells;
    p->wide += e->wide;
    h->last_cells += e->cells;
    h->last_wide += e->wide;
    p->flags = (uint8_t)((p->flags & ~HLINE_NARROW) | (e->flags & ~HLINE_NARROW) |
                         (p->flags & e->flags & HLINE_NARROW));
    h->page_used[p->off >> 16] = (p->off & 0xffff) + p->text_len;
}

void wsap_vtcore_hist_push_row(struct hist *h, const struct cell *cells, int len, bool wrapped,
                   const struct gstore *g)
{
    if (!h->line_limit)
        return;
    struct hline *p = open_part(h);
    if (!p) {
        if (len <= 0 && !wrapped) {
            wsap_vtcore_hist_push_blank(h, 1);
            return;
        }
        if (!wrapped && push_closed_fast(h, cells, len))
            return;
        if (!wrapped && push_line(h, cells, len, NULL, NULL, g))
            return;
        p = begin_line(h, (size_t)len * CELL_BYTES + (size_t)(len + 2) * RUN_MAX);
        if (!p)
            return;
    }
    for (int i = 0; i < len;) {
        int n = len - i;
        size_t runs_need = (size_t)(n + 1) * RUN_MAX;
        p = open_room(h, p, (size_t)n * CELL_BYTES, runs_need, (uint32_t)n * 2);
        if (!p || !runs_reserve(&h->runs, runs_need + RUN_MAX))
            return;
        size_t used_bytes = (p->off & 0xffff) + p->text_len;
        size_t cap = HIST_PAGE_USABLE - used_bytes - (h->runs.len + runs_need + RUN_MAX);
        struct enc e;
        i += encode_cells(&h->runs, cells + i, n, part_text(h, p) + p->text_len, cap, g, &e);
        part_add(h, p, &e);
        if (i < len && !(p = open_room(h, p, HIST_PAGE_USABLE, 0, 0)))
            return;
    }
    if (!wrapped)
        wsap_vtcore_hist_close_open_line(h);
    else if (h->wrap_cols && (h->walk_on || (p->flags & (HLINE_HAS_WIDE | HLINE_HAS_CLUSTER))))
        walk_advance(h);
}

static WSAP_VTCORE_NOINLINE void
hist_push_ascii_slow(struct hist *h, const char *bytes, int n, const struct pen_attr *pen,
                     bool wrapped)
{
    struct pen_attr def = pen_attr_default();
    if (!pen)
        pen = &def;
    struct hline *p = open_part(h);
    if (!p) {
        if (n <= 0 && !wrapped) {
            wsap_vtcore_hist_push_blank(h, 1);
            return;
        }
        if (!wrapped && (size_t)n + RUN_MAX * 3 <= HIST_PAGE_USABLE &&
            push_line(h, NULL, n, bytes, pen, NULL))
            return;
        size_t first_need = (size_t)n + RUN_MAX * 2 <= HIST_PAGE_USABLE
                            ? (size_t)n + RUN_MAX * 2 : RUN_MAX * 2;
        p = begin_line(h, first_need);
        if (!p)
            return;
    }
    while (n > 0) {
        uint32_t max_part = HIST_PAGE_USABLE - RUN_MAX * 2;
        if (max_part > HIST_MAX_PART_CELLS)
            max_part = HIST_MAX_PART_CELLS;
        int chunk = n;
        if ((uint32_t)n > max_part) {
            uint32_t start = p->off & 0xffff;
            size_t overhead = h->runs.len + RUN_MAX * 2;
            size_t used = start + p->text_len + overhead;
            uint32_t byte_room = (overhead <= UINT16_MAX && used < HIST_PAGE_USABLE)
                                 ? (uint32_t)(HIST_PAGE_USABLE - used) : 0;
            uint32_t cell_room = HIST_MAX_PART_CELLS - p->cells;
            uint32_t room = byte_room < cell_room ? byte_room : cell_room;
            chunk = room > 0 ? (int)room : (int)max_part;
        }
        p = open_room(h, p, (size_t)chunk, RUN_MAX, (uint32_t)chunk);
        if (!p || !runs_reserve(&h->runs, RUN_MAX * 2))
            return;
        memcpy(part_text(h, p) + p->text_len, bytes, (size_t)chunk);
        hist_runs_add(&h->runs, pen, (uint32_t)chunk);
        struct enc e = { .bytes = (uint32_t)chunk, .cells = (uint32_t)chunk,
            .flags = (uint8_t)(HLINE_NARROW | (pen->link ? HLINE_HAS_LINK : 0)) };
        part_add(h, p, &e);
        bytes += chunk;
        n -= chunk;
    }
    if (!wrapped)
        wsap_vtcore_hist_close_open_line(h);
    else if (h->wrap_cols && h->walk_on)
        walk_advance(h);
}

void wsap_vtcore_hist_push_ascii(struct hist *h, const char *bytes, int n, const struct pen_attr *pen,
                     bool wrapped)
{
    if (WSAP_VTCORE_EXPECT(!h->line_limit, 0))
        return;
    uint32_t pg = h->cur_page;
    if (WSAP_VTCORE_EXPECT(!wrapped && n > 0 && (!pen || pen_attr_is_default(pen)) &&
                           pg < h->npages && h->page_used[pg] + (uint32_t)n <= HIST_PAGE_USABLE &&
                           h->ring && !hist_is_open(h), 1)) {
        if (WSAP_VTCORE_EXPECT(h->lines >= h->line_limit, 1)) {
            if (WSAP_VTCORE_EXPECT(!h->cont_count && h->tail < h->head, 1)) {
                const struct hline *f = part(h, h->tail);
                if (WSAP_VTCORE_EXPECT(!(f->flags & HLINE_OPEN) &&
                                       (f->wrap_rows != ROWS_UNKNOWN || !h->wrap_cols ||
                                        h->base_id >= h->rows_id), 1)) {
                    if (WSAP_VTCORE_EXPECT(h->wrap_cols && h->base_id < h->rows_id, 0))
                        h->counted_rows -= f->wrap_rows;
                    if (WSAP_VTCORE_EXPECT(f->off != NO_TEXT, 1))
                        page_drop_ref(h, f->off >> 16);
                    h->tail++;
                    h->base_id++;
                    if (h->rows_id < h->base_id)
                        h->rows_id = h->base_id;
                    uint32_t off = h->page_used[pg];
                    bytes_copy_small(h->pages[pg] + off, bytes, n);
                    h->page_used[pg] = off + (uint32_t)n;
                    h->page_parts[pg]++;
                    uint32_t r = h->wrap_cols ? rows_narrow((uint64_t)n, h->wrap_cols) : ROWS_UNKNOWN;
                    part_put_narrow_rows(part(h, h->head++), (pg << 16) | off, (uint32_t)n, r);
                    h->all_blank = false;
                    if (WSAP_VTCORE_EXPECT(h->wrap_cols && h->rows_id == hist_end_id(h) - 1, 0)) {
                        h->counted_rows += r;
                        h->rows_id++;
                    }
                    return;
                }
            }
            goto slow;
        }
        if (WSAP_VTCORE_EXPECT(h->head - h->tail <= h->ring_mask, 1)) {
            uint32_t off = h->page_used[pg];
            bytes_copy_small(h->pages[pg] + off, bytes, n);
            h->page_used[pg] = off + (uint32_t)n;
            h->page_parts[pg]++;
            uint32_t r = h->wrap_cols ? rows_narrow((uint64_t)n, h->wrap_cols) : ROWS_UNKNOWN;
            part_put_narrow_rows(part(h, h->head++), (pg << 16) | off, (uint32_t)n, r);
            h->lines++;
            h->all_blank = false;
            if (WSAP_VTCORE_EXPECT(h->wrap_cols && h->rows_id == hist_end_id(h) - 1, 0)) {
                h->counted_rows += r;
                h->rows_id++;
            }
            return;
        }
    }
slow:
    hist_push_ascii_slow(h, bytes, n, pen, wrapped);
}

static void text_row_readd(struct hist *h, const struct text_row *row)
{
    const struct hist_runs *rr = &row->runs;
    struct pen_attr pen = row->start;
    uint32_t count;
    if (rr->len) {
        for (const uint8_t *q = rr->data, *end = rr->data + rr->len; q < end;) {
            q = read_run(q, &pen, &count);
            hist_runs_add(&h->runs, &pen, count);
        }
    }
    if (rr->count)
        hist_runs_add(&h->runs, &rr->pen, rr->count);
}

void wsap_vtcore_hist_push_text(struct hist *h, const struct text_row *row, bool wrapped)
{
    if (!h->line_limit)
        return;
    const struct hist_runs *rr = &row->runs;
    if (WSAP_VTCORE_EXPECT(!wrapped && row->cells > 0 && row->wide == 0 &&
                           pen_attr_is_default(&row->start) && !hist_is_open(h), 1)) {
        uint32_t pg = h->cur_page;
        uint32_t need = (uint32_t)row->text_len + rr->len + RUN_MAX;
        bool full = h->lines >= h->line_limit;
        if (WSAP_VTCORE_LIKELY(pg < h->npages && h->page_used[pg] + need <= HIST_PAGE_USABLE &&
                               h->ring && (full || h->head - h->tail <= h->ring_mask))) {
            uint32_t off = h->page_used[pg];
            uint8_t *dst = h->pages[pg] + off;
            bytes_copy_small(dst, (const char *)row->text, row->text_len);
            uint8_t *ap = dst + row->text_len;
            if (rr->len)
                bytes_copy_small(ap, (const char *)rr->data, (int)rr->len);
            uint8_t *end = ap + rr->len;
            if (rr->count && !pen_attr_is_default(&rr->pen))
                end = emit_run_raw(end, rr->base.fg, rr->base.bg, pen_sl(&rr->base),
                                   rr->pen.fg, rr->pen.bg, pen_sl(&rr->pen), rr->count);
            commit_closed_part(h, pg, off, row->text_len, row->cells, 0,
                               (uint16_t)(end - ap), row->flags);
            return;
        }
    }
    struct hline *p = open_part(h);
    size_t runs_need = (size_t)rr->len * RUN_MAX / 2 + 2 * RUN_MAX;
    if (!p) {
        if (row->cells == 0 && !wrapped) {
            wsap_vtcore_hist_push_blank(h, 1);
            return;
        }
        if (!wrapped && pen_attr_is_default(&row->start)) {
            if (h->lines >= h->line_limit)
                evict_line(h);
            int pg = page_for(h, (size_t)row->text_len + rr->len + RUN_MAX);
            if (pg < 0 || !ring_fit(h, 1))
                return;
            uint32_t off = h->page_used[pg];
            uint8_t *dst = h->pages[pg] + off;
            bytes_copy_small(dst, (const char *)row->text, row->text_len);
            uint8_t *ap = dst + row->text_len;
            if (rr->len)
                bytes_copy_small(ap, (const char *)rr->data, (int)rr->len);
            uint8_t *end = ap + rr->len;
            if (rr->count && !pen_attr_is_default(&rr->pen))
                end = emit_run(end, &rr->base, &rr->pen, rr->count);
            struct hline *q = part(h, h->head++);
            *q = (struct hline){
                .off = ((uint32_t)pg << 16) | off,
                .text_len = row->text_len,
                .cells = row->cells,
                .wide = row->wide,
                .attr_len = (uint16_t)(end - ap),
                .flags = row->flags,
                .wrap_rows = ROWS_UNKNOWN,
            };
            uint32_t end_off = (uint32_t)(end - h->pages[pg]);
            part_append_wide_map(h, q, &end_off);
            h->page_used[pg] = end_off;
            h->page_parts[pg]++;
            h->lines++;
            h->all_blank = false;
            if (h->wrap_cols)
                count_closed(h, q, cheap_rows(row->cells, row->wide, h->wrap_cols), q->flags);
            return;
        }
        p = begin_line(h, (size_t)row->text_len + runs_need);
        if (!p)
            return;
    }
    if (h->runs.count)
        hist_runs_switch(&h->runs, text_pen_from_attr(&h->runs.pen));
    bool copy = pen_attr_equal(&h->runs.base, &row->start);
    struct hline *q = open_room(h, p, row->text_len, copy ? rr->len + RUN_MAX : runs_need,
                                row->cells);
    if (!q || !runs_reserve(&h->runs, runs_need + RUN_MAX))
        return;
    if (q != p && !(copy = pen_attr_equal(&h->runs.base, &row->start)) &&
        !(q = open_room(h, q, row->text_len, runs_need, row->cells)))
        return;
    p = q;
    if (row->text_len)
        memcpy(part_text(h, p) + p->text_len, row->text, row->text_len);
    if (copy) {
        if (rr->len)
            memcpy(h->runs.data + h->runs.len, rr->data, rr->len);
        h->runs.len += rr->len;
        h->runs.base = rr->base;
        h->runs.pen = rr->pen;
        h->runs.count = rr->count;
    } else {
        text_row_readd(h, row);
    }
    part_add(h, p, &(struct enc){ row->text_len, row->cells, row->flags, row->wide });
    if (!wrapped)
        wsap_vtcore_hist_close_open_line(h);
    else if (h->wrap_cols && (h->walk_on || (p->flags & (HLINE_HAS_WIDE | HLINE_HAS_CLUSTER))))
        walk_advance(h);
}

struct hist_stream_state {
    uint64_t head;
    uint64_t rows;
    uint32_t text_count;
    uint32_t base;
    uint32_t pg;
    const char *first;
};

#if defined(WSAP_VTCORE_KERNEL_AVX512)
WSAP_VTCORE_TARGET_AVX512
static int lf_rows_avx512(struct hist *restrict h, const uint16_t *restrict ends, int i, int stop,
                          uint32_t cols, uint32_t term, struct hist_stream_state *state)
{
    struct hline *restrict ring = h->ring;
    struct hist_block *restrict blocks = h->blocks;
    uint32_t mask = h->ring_mask;
    uint64_t head = state->head, rows = state->rows;
    uint32_t text_count = state->text_count;
    uint32_t pg = state->pg, base = state->base;
    uint64_t epoch = h->index_epoch;
    uint16_t wrap_cols = h->wrap_cols;
    const __m512i recip = _mm512_set1_epi32((int)(UINT64_C(0x100000000) / cols + 1));
    const __m512i vterm = _mm512_set1_epi32((int)term);
    const __m512i vbase = _mm512_set1_epi32((int)base);
    const __m512i vcols = _mm512_set1_epi32((int)cols);
    const __m512i default_tags = _mm512_set1_epi32((1 << 24) | (HLINE_NARROW << 16));
    for (; i + 16 <= stop && (head & mask) + 16 <= mask + 1; i += 16, head += 16) {
        __m512i start = _mm512_cvtepu16_epi32(_mm256_loadu_si256((const __m256i *)(ends + i)));
        __m512i end = _mm512_cvtepu16_epi32(_mm256_loadu_si256((const __m256i *)(ends + i + 1)));
        __m512i lens = _mm512_sub_epi32(_mm512_sub_epi32(end, start), vterm);
        __mmask16 empty = _mm512_cmpeq_epi32_mask(lens, _mm512_setzero_si512());
        uint32_t refs = 16 - wsap_vtcore_popcount32(empty);
        text_count += refs;
        __m512i offsets = _mm512_mask_mov_epi32(_mm512_add_epi32(start, vbase),
                                               empty, _mm512_set1_epi32(-1));
        __m512i rs = _mm512_set1_epi32(1);
        __m512i tags = default_tags;
        uint32_t nr = 16;
        if (cols == 1) {
            rs = _mm512_max_epu32(lens, rs);
            nr = (uint32_t)_mm512_reduce_add_epi32(rs);
            tags = _mm512_or_si512(_mm512_slli_epi32(_mm512_min_epu32(rs, _mm512_set1_epi32(255)), 24),
                                  _mm512_set1_epi32(HLINE_NARROW << 16));
        } else if (_mm512_cmpgt_epu32_mask(lens, vcols)) {
            __m512i num = _mm512_max_epi32(_mm512_sub_epi32(lens, _mm512_set1_epi32(1)),
                                          _mm512_setzero_si512());
            __m512i even = _mm512_srli_epi64(_mm512_mul_epu32(num, recip), 32);
            __m512i odd = _mm512_mul_epu32(_mm512_srli_epi64(num, 32), recip);
            rs = _mm512_add_epi32(_mm512_mask_blend_epi32(0xaaaa, even, odd), rs);
            nr = (uint32_t)_mm512_reduce_add_epi32(rs);
            tags = _mm512_or_si512(_mm512_slli_epi32(_mm512_min_epu32(rs, _mm512_set1_epi32(255)), 24),
                                  _mm512_set1_epi32(HLINE_NARROW << 16));
        }
        rows += nr - 16;
        blocks[(head & mask) / 16] = (struct hist_block){
            .seq = head + 1, .epoch = epoch,
            .page = pg, .refs = refs, .rows = nr, .cols = wrap_cols,
        };
        __m512i a = _mm512_unpacklo_epi32(offsets, lens);
        __m512i b = _mm512_unpackhi_epi32(offsets, lens);
        __m512i c = _mm512_unpacklo_epi32(lens, tags);
        __m512i d = _mm512_unpackhi_epi32(lens, tags);
        __m512i v0 = _mm512_unpacklo_epi64(a, c);
        __m512i v1 = _mm512_unpackhi_epi64(a, c);
        __m512i v2 = _mm512_unpacklo_epi64(b, d);
        __m512i v3 = _mm512_unpackhi_epi64(b, d);
        a = _mm512_shuffle_i32x4(v0, v1, 0x44);
        b = _mm512_shuffle_i32x4(v2, v3, 0x44);
        c = _mm512_shuffle_i32x4(v0, v1, 0xee);
        d = _mm512_shuffle_i32x4(v2, v3, 0xee);
        struct hline *dst = ring + (head & mask);
        _mm512_storeu_si512(dst, _mm512_shuffle_i32x4(a, b, 0x88));
        _mm512_storeu_si512(dst + 4, _mm512_shuffle_i32x4(a, b, 0xdd));
        _mm512_storeu_si512(dst + 8, _mm512_shuffle_i32x4(c, d, 0x88));
        _mm512_storeu_si512(dst + 12, _mm512_shuffle_i32x4(c, d, 0xdd));
    }
    state->head = head;
    state->rows = rows;
    state->text_count = text_count;
    return i;
}
#endif

#if defined(WSAP_VTCORE_KERNEL_AVX2)
WSAP_VTCORE_TARGET_AVX2
static int lf_rows_avx2(struct hist *restrict h, const uint16_t *restrict ends, int i, int stop,
                        uint32_t cols, uint32_t term, struct hist_stream_state *state)
{
    struct hline *restrict ring = h->ring;
    struct hist_block *restrict blocks = h->blocks;
    uint32_t mask = h->ring_mask;
    uint64_t head = state->head, rows = state->rows;
    uint32_t text_count = state->text_count;
    uint32_t pg = state->pg, base = state->base;
    uint32_t recip = (uint32_t)(UINT64_C(0x100000000) / cols + 1);
    uint32_t block_rows = 0, block_refs = 0;
    for (; i + 4 <= stop && (head & mask) + 4 <= mask + 1; i += 4, head += 4) {
        uint32_t nr = 4, refs;
        struct hline *dst = ring + (head & mask);
        __m128i start = _mm_cvtepu16_epi32(_mm_loadl_epi64((const __m128i *)(ends + i)));
        __m128i end = _mm_cvtepu16_epi32(_mm_loadl_epi64((const __m128i *)(ends + i + 1)));
        __m128i lens = _mm_sub_epi32(_mm_sub_epi32(end, start), _mm_set1_epi32((int)term));
        __m128i empty = _mm_cmpeq_epi32(lens, _mm_setzero_si128());
        refs = 4 - wsap_vtcore_popcount32((unsigned)_mm_movemask_ps(_mm_castsi128_ps(empty)));
        __m128i offsets = _mm_or_si128(_mm_add_epi32(start, _mm_set1_epi32((int)base)), empty);
        __m128i rs = _mm_set1_epi32(1);
        if (cols == 1) rs = _mm_max_epu32(lens, rs);
        else if (_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(lens, _mm_set1_epi32((int)cols))))) {
            __m128i num = _mm_max_epi32(_mm_sub_epi32(lens, _mm_set1_epi32(1)), _mm_setzero_si128());
            __m128i even = _mm_srli_epi64(_mm_mul_epu32(num, _mm_set1_epi32((int)recip)), 32);
            __m128i odd = _mm_mul_epu32(_mm_srli_epi64(num, 32), _mm_set1_epi32((int)recip));
            rs = _mm_add_epi32(_mm_blend_epi16(even, odd, 0xcc), rs);
        }
        __m128i sum = _mm_hadd_epi32(rs, rs);
        nr = (uint32_t)_mm_cvtsi128_si32(_mm_hadd_epi32(sum, sum));
        __m128i tags = _mm_or_si128(_mm_slli_epi32(_mm_min_epu32(rs, _mm_set1_epi32(255)), 24),
                                   _mm_set1_epi32(HLINE_NARROW << 16));
        __m128i a = _mm_unpacklo_epi32(offsets, lens), b = _mm_unpackhi_epi32(offsets, lens);
        __m128i c = _mm_unpacklo_epi32(lens, tags), d = _mm_unpackhi_epi32(lens, tags);
        _mm_storeu_si128((__m128i *)(dst + 0), _mm_unpacklo_epi64(a, c));
        _mm_storeu_si128((__m128i *)(dst + 1), _mm_unpackhi_epi64(a, c));
        _mm_storeu_si128((__m128i *)(dst + 2), _mm_unpacklo_epi64(b, d));
        _mm_storeu_si128((__m128i *)(dst + 3), _mm_unpackhi_epi64(b, d));
        text_count += refs;
        rows += nr - 4;
        block_rows += nr;
        block_refs += refs;
        if ((head & 15) == 12) {
            blocks[(head & mask) / 16] = (struct hist_block){
                .seq = head - 12 + 1, .epoch = h->index_epoch,
                .page = pg, .refs = block_refs, .rows = block_rows, .cols = h->wrap_cols,
            };
            block_rows = block_refs = 0;
        }
    }
    state->head = head;
    state->rows = rows;
    state->text_count = text_count;
    return i;
}
#endif

static inline int lf_rows(struct hist *restrict h, const uint16_t *restrict ends, int i, int stop,
                          uint32_t cols, uint32_t term, struct hist_stream_state *state)
{
#if defined(WSAP_VTCORE_KERNEL_AVX512)
    if (wsap_vtcore_use_avx512())
        return lf_rows_avx512(h, ends, i, stop, cols, term, state);
#endif
#if defined(WSAP_VTCORE_KERNEL_AVX2)
    if (wsap_vtcore_use_avx2())
        return lf_rows_avx2(h, ends, i, stop, cols, term, state);
#endif
#if defined(__aarch64__) && HIST_PUBLIC_CELL_LE
    struct hline *restrict ring = h->ring;
    struct hist_block *restrict blocks = h->blocks;
    uint32_t mask = h->ring_mask;
    uint64_t head = state->head, rows = state->rows;
    uint32_t text_count = state->text_count;
    uint32_t pg = state->pg, base = state->base;
    uint64_t epoch = h->index_epoch;
    uint16_t wrap_cols = h->wrap_cols;
    uint32_t recip = (uint32_t)(UINT64_C(0x100000000) / cols + 1);
    const uint16x8_t vterm16 = vdupq_n_u16((uint16_t)term);
    const uint32x4_t vbase = vdupq_n_u32(base);
    const uint32x4_t vzero = vdupq_n_u32(0);
    const uint32x4_t vone = vdupq_n_u32(1);
    const uint32x4_t v255 = vdupq_n_u32(255);
    const uint32x4_t v_narrow_flag = vdupq_n_u32(HLINE_NARROW << 16);
    const uint32x4_t v_default_tags = vdupq_n_u32((1u << 24) | (HLINE_NARROW << 16));
    if ((head & 15) == 0) {
        for (; i + 16 <= stop && (head & mask) + 16 <= mask + 1; i += 16, head += 16) {
            struct hline *dst = ring + (head & mask);
            uint16x8_t s01 = vld1q_u16(ends + i);
            uint16x8_t e01 = vld1q_u16(ends + i + 1);
            uint16x8_t s23 = vld1q_u16(ends + i + 8);
            uint16x8_t e23 = vld1q_u16(ends + i + 9);
            uint16x8_t l01 = vsubq_u16(vsubq_u16(e01, s01), vterm16);
            uint16x8_t l23 = vsubq_u16(vsubq_u16(e23, s23), vterm16);

            if (WSAP_VTCORE_LIKELY(vmaxvq_u16(vmaxq_u16(l01, l23)) <= cols)) {
                uint32x4_t st0 = vmovl_u16(vget_low_u16(s01));
                uint32x4_t ln0 = vmovl_u16(vget_low_u16(l01));
                uint32x4_t st1 = vmovl_u16(vget_high_u16(s01));
                uint32x4_t ln1 = vmovl_u16(vget_high_u16(l01));
                uint32x4_t st2 = vmovl_u16(vget_low_u16(s23));
                uint32x4_t ln2 = vmovl_u16(vget_low_u16(l23));
                uint32x4_t st3 = vmovl_u16(vget_high_u16(s23));
                uint32x4_t ln3 = vmovl_u16(vget_high_u16(l23));
                uint32x4_t e0 = vceqq_u32(ln0, vzero);
                uint32x4_t e1 = vceqq_u32(ln1, vzero);
                uint32x4_t e2 = vceqq_u32(ln2, vzero);
                uint32x4_t e3 = vceqq_u32(ln3, vzero);
                uint32x4x4_t p0 = {{ vorrq_u32(vaddq_u32(st0, vbase), e0), ln0, ln0, v_default_tags }};
                uint32x4x4_t p1 = {{ vorrq_u32(vaddq_u32(st1, vbase), e1), ln1, ln1, v_default_tags }};
                uint32x4x4_t p2 = {{ vorrq_u32(vaddq_u32(st2, vbase), e2), ln2, ln2, v_default_tags }};
                uint32x4x4_t p3 = {{ vorrq_u32(vaddq_u32(st3, vbase), e3), ln3, ln3, v_default_tags }};
                vst4q_u32((uint32_t *)(void *)(dst + 0), p0);
                vst4q_u32((uint32_t *)(void *)(dst + 4), p1);
                vst4q_u32((uint32_t *)(void *)(dst + 8), p2);
                vst4q_u32((uint32_t *)(void *)(dst + 12), p3);
                uint32x4_t esum = vaddq_u32(vaddq_u32(e0, e1), vaddq_u32(e2, e3));
                uint32_t blk_refs = 16u + (uint32_t)vaddvq_s32(vreinterpretq_s32_u32(esum));
                text_count += blk_refs;
                blocks[(head & mask) / 16] = (struct hist_block){
                    .seq = head + 1, .epoch = epoch,
                    .page = pg, .refs = blk_refs, .rows = 16, .cols = wrap_cols,
                };
                continue;
            }

            uint32x4_t sts[4] = {
                vmovl_u16(vget_low_u16(s01)), vmovl_u16(vget_high_u16(s01)),
                vmovl_u16(vget_low_u16(s23)), vmovl_u16(vget_high_u16(s23)),
            };
            uint32x4_t lns[4] = {
                vmovl_u16(vget_low_u16(l01)), vmovl_u16(vget_high_u16(l01)),
                vmovl_u16(vget_low_u16(l23)), vmovl_u16(vget_high_u16(l23)),
            };
            uint32_t blk_refs = 0, blk_rows = 0;
            for (int q = 0; q < 4; q++) {
                uint32x4_t empty = vceqq_u32(lns[q], vzero);
                blk_refs += 4u - vaddvq_u32(vshrq_n_u32(empty, 31));
                uint32x4_t offsets = vorrq_u32(vaddq_u32(sts[q], vbase), empty);
                uint32x4_t rs = vone;
                if (cols == 1) {
                    rs = vmaxq_u32(lns[q], vone);
                } else if (vmaxvq_u32(lns[q]) > cols) {
                    uint32x4_t num = vqsubq_u32(lns[q], vone);
                    uint32x2_t lo = vshrn_n_u64(vmull_n_u32(vget_low_u32(num), recip), 32);
                    uint32x2_t hi = vshrn_n_u64(vmull_n_u32(vget_high_u32(num), recip), 32);
                    rs = vaddq_u32(vcombine_u32(lo, hi), vone);
                }
                blk_rows += vaddvq_u32(rs);
                uint32x4_t tags = vorrq_u32(vshlq_n_u32(vminq_u32(rs, v255), 24), v_narrow_flag);
                uint32x4x4_t parts = {{ offsets, lns[q], lns[q], tags }};
                vst4q_u32((uint32_t *)(void *)(dst + q * 4), parts);
            }
            text_count += blk_refs;
            rows += blk_rows - 16;
            blocks[(head & mask) / 16] = (struct hist_block){
                .seq = head + 1, .epoch = epoch,
                .page = pg, .refs = blk_refs, .rows = blk_rows, .cols = wrap_cols,
            };
        }
    }
    state->head = head;
    state->rows = rows;
    state->text_count = text_count;
#else
    (void)h;
    (void)ends;
    (void)term;
    (void)stop;
    (void)cols;
    (void)state;
#endif
    return i;
}

WSAP_VTCORE_NOINLINE
void wsap_vtcore_hist_push_ascii_lf(struct hist *restrict h, const char *restrict bytes,
                        const uint16_t *restrict ends, int count, int term)
{
    if (!h->line_limit) return;
    int i = 0;
    if (count && hist_is_open(h)) {
        wsap_vtcore_hist_push_ascii(h, bytes + ends[0], ends[1] - ends[0] - term, NULL, false);
        i++;
    }
    uint32_t cols = h->wrap_cols ? h->wrap_cols : 1;
    while (i < count) {
        int stop = count - i > (int)h->line_limit ? i + (int)h->line_limit : count;
        if (page_for(h, ends[i + 1] - ends[i]) < 0) return;
        uint32_t pg = h->cur_page;
        uint32_t room = HIST_PAGE_USABLE - h->page_used[pg];
        if ((uint32_t)(ends[stop] - ends[i]) > room) {
            int lo = i + 1, hi = stop;
            while (lo < hi) {
                int mid = lo + (hi - lo + 1) / 2;
                if ((uint32_t)(ends[mid] - ends[i]) <= room) lo = mid;
                else hi = mid - 1;
            }
            stop = lo;
        }
        uint32_t n = (uint32_t)(stop - i);
        evict_for(h, n);
        if (!ring_fit(h, n)) return;
        bool count_rows = h->wrap_cols && h->rows_id == hist_end_id(h);
        uint32_t off = h->page_used[pg];
        uint32_t base = (pg << 16) + off - ends[i];
        uint32_t span = ends[stop] - ends[i];
        memcpy(h->pages[pg] + off, bytes + ends[i], span);
        struct hist_stream_state state = {
            .head = h->head,
            .rows = n,
            .text_count = 0,
            .base = base,
            .pg = pg,
        };
        struct hline *restrict ring = h->ring;
        uint32_t mask = h->ring_mask;
        if (i < stop && (state.head & 15)) {
            uint64_t head0 = state.head;
            do {
                uint32_t len = ends[i + 1] - ends[i] - (uint32_t)term;
                struct hline *dst = ring + (state.head & mask);
                if (!len) *dst = HLINE_BLANK;
                else {
                    uint32_t r = rows_narrow(len, (int)cols);
                    part_put_narrow_rows(dst, base + ends[i], len, r);
                    state.rows += r - 1;
                    state.text_count++;
                }
                i++;
                state.head++;
            } while (i < stop && (state.head & 15));
            struct hist_block *b = &h->blocks[(head0 & mask) / 16];
            if (b->seq == (head0 | (UINT64_C(1) << 63)) &&
                b->epoch == h->index_epoch && b->page == pg && b->cols == h->wrap_cols) {
                b->refs += state.text_count;
                b->rows += (uint32_t)(state.head - head0) + (uint32_t)(state.rows - n);
                b->seq = (state.head & 15) == 0 ? state.head - 15
                                                : state.head | (UINT64_C(1) << 63);
            }
        }
        i = lf_rows(h, ends, i, stop, cols, (uint32_t)term, &state);
        while (i < stop) {
            uint64_t head0 = state.head;
            uint64_t rows0 = state.rows;
            uint32_t text0 = state.text_count;
            int chunk_end = i + (int)(16 - (head0 & 15));
            if (chunk_end > stop)
                chunk_end = stop;
            for (; i < chunk_end; i++, state.head++) {
                uint32_t len = ends[i + 1] - ends[i] - (uint32_t)term;
                struct hline *dst = ring + (state.head & mask);
                if (!len) *dst = HLINE_BLANK;
                else {
                    uint32_t r = rows_narrow(len, (int)cols);
                    part_put_narrow_rows(dst, base + ends[i], len, r);
                    state.rows += r - 1;
                    state.text_count++;
                }
            }
            uint32_t blk_refs = state.text_count - text0;
            uint32_t blk_rows = (uint32_t)(state.head - head0) + (uint32_t)(state.rows - rows0);
            uint64_t next_seq = (state.head & 15) == 0 ? state.head - 15
                                                       : state.head | (UINT64_C(1) << 63);
            struct hist_block *b = &h->blocks[(head0 & mask) / 16];
            if ((head0 & 15) == 0) {
                *b = (struct hist_block){
                    .seq = next_seq,
                    .epoch = h->index_epoch,
                    .page = pg,
                    .refs = blk_refs,
                    .rows = blk_rows,
                    .cols = h->wrap_cols,
                };
            } else if (b->seq == (head0 | (UINT64_C(1) << 63)) &&
                       b->epoch == h->index_epoch && b->page == pg && b->cols == h->wrap_cols) {
                b->refs += blk_refs;
                b->rows += blk_rows;
                b->seq = next_seq;
            }
        }
        h->head = state.head;
        h->page_used[pg] = off + (state.text_count ? span : 0);
        h->page_parts[pg] += state.text_count;
        h->lines += n;
        if (state.text_count) h->all_blank = false;
        if (count_rows) {
            h->counted_rows += state.rows;
            h->rows_id += n;
        }
    }
}

WSAP_VTCORE_NOINLINE
void wsap_vtcore_hist_push_utf8_lines(struct hist *restrict h, const uint8_t *restrict data,
                                      const struct hist_utf8_line *restrict lines, int count,
                                      int cols)
{
    if (!h->line_limit || count <= 0)
        return;
    int i = 0;
    if (hist_is_open(h)) {
        const struct hist_utf8_line *l0 = &lines[0];
        struct text_row tr = {
            .text = l0->text_len ? (uint8_t *)(uintptr_t)(data + l0->off) : NULL,
            .text_len = l0->text_len,
            .cells = l0->cells,
            .wide = l0->wide,
            .start = pen_attr_default(),
            .flags = l0->flags,
            .runs = {
                .count = (uint32_t)(l0->cells - l0->wide),
                .base = pen_attr_default(),
                .pen = pen_attr_default(),
            },
        };
        wsap_vtcore_hist_push_text(h, &tr, false);
        i++;
    }
    bool single_row = !h->wrap_cols || h->wrap_cols >= (uint16_t)cols;
    while (i < count) {
        int stop = count - i > (int)h->line_limit ? i + (int)h->line_limit : count;
        if (page_for(h, lines[i].text_len) < 0)
            return;
        uint32_t pg = h->cur_page;
        uint32_t room = HIST_PAGE_USABLE - h->page_used[pg];
        uint32_t base_src = lines[i].off;
        uint32_t total_span = (lines[stop - 1].off + lines[stop - 1].text_len) - base_src;
        if (total_span > room) {
            int lo = i + 1, hi = stop;
            while (lo < hi) {
                int mid = lo + (hi - lo + 1) / 2;
                uint32_t sp = (lines[mid - 1].off + lines[mid - 1].text_len) - base_src;
                if (sp <= room)
                    lo = mid;
                else
                    hi = mid - 1;
            }
            stop = lo;
            total_span = (lines[stop - 1].off + lines[stop - 1].text_len) - base_src;
        }
        uint32_t n = (uint32_t)(stop - i);
        evict_for(h, n);
        if (!ring_fit(h, n))
            return;
        bool count_rows = h->wrap_cols && h->rows_id == hist_end_id(h);
        uint32_t off = h->page_used[pg];
        uint32_t base = (pg << 16) + off - base_src;
        if (total_span)
            memcpy(h->pages[pg] + off, data + base_src, total_span);
        struct hline *restrict ring = h->ring;
        uint32_t mask = h->ring_mask;
        uint64_t head = h->head;
        uint32_t text_count = 0;
        uint64_t epoch = h->index_epoch;
        uint16_t wrap_cols = h->wrap_cols;

        if (WSAP_VTCORE_LIKELY(single_row)) {
            while (i < stop) {
                uint64_t head0 = head;
                int chunk_end = i + (int)(16 - (head0 & 15));
                if (chunk_end > stop)
                    chunk_end = stop;
                uint32_t blk_refs = 0;
                uint32_t blk_n = (uint32_t)(chunk_end - i);
                for (; i < chunk_end; i++, head++) {
                    const struct hist_utf8_line *l = &lines[i];
                    struct hline *dst = ring + (head & mask);
                    if (WSAP_VTCORE_EXPECT(l->text_len == 0, 0)) {
                        *dst = HLINE_BLANK;
                    } else {
                        uint64_t v[2] = {
                            (uint64_t)(base + l->off) | ((uint64_t)l->text_len << 32),
                            (uint64_t)l->cells | ((uint64_t)l->wide << 16) |
                                ((uint64_t)l->flags << 48) | (UINT64_C(1) << 56),
                        };
                        memcpy(dst, v, sizeof(v));
                        blk_refs++;
                    }
                }
                text_count += blk_refs;
                uint64_t next_seq = (head & 15) == 0 ? head - 15 : head | (UINT64_C(1) << 63);
                struct hist_block *b = &h->blocks[(head0 & mask) / 16];
                if ((head0 & 15) == 0) {
                    *b = (struct hist_block){
                        .seq = next_seq,
                        .epoch = epoch,
                        .page = pg,
                        .refs = blk_refs,
                        .rows = blk_n,
                        .cols = wrap_cols,
                    };
                } else if (b->seq == (head0 | (UINT64_C(1) << 63)) &&
                           b->epoch == epoch && b->page == pg && b->cols == wrap_cols) {
                    b->refs += blk_refs;
                    b->rows += blk_n;
                    b->seq = next_seq;
                }
            }
            h->head = head;
            h->page_used[pg] = off + (text_count ? total_span : 0);
            h->page_parts[pg] += text_count;
            h->lines += n;
            if (text_count)
                h->all_blank = false;
            if (count_rows) {
                h->counted_rows += n;
                h->rows_id += n;
            }
        } else {
            uint64_t head_start = head;
            for (; i < stop; i++, head++) {
                const struct hist_utf8_line *l = &lines[i];
                struct hline *dst = ring + (head & mask);
                if (l->text_len == 0) {
                    *dst = HLINE_BLANK;
                } else {
                    *dst = (struct hline){
                        .off = base + l->off,
                        .text_len = l->text_len,
                        .cells = l->cells,
                        .wide = l->wide,
                        .attr_len = 0,
                        .flags = l->flags,
                        .wrap_rows = ROWS_UNKNOWN,
                    };
                    text_count++;
                }
            }
            h->head = head;
            h->page_used[pg] = off + (text_count ? total_span : 0);
            h->page_parts[pg] += text_count;
            h->lines += n;
            if (text_count)
                h->all_blank = false;
            if (count_rows) {
                for (uint64_t s = head_start; s < head; s++) {
                    struct hline *q = part(h, s);
                    count_closed(h, q, cheap_rows(q->cells, q->wide, h->wrap_cols), q->flags);
                }
            }
        }
    }
}

WSAP_VTCORE_NOINLINE
void wsap_vtcore_hist_push_text_batch(struct hist *restrict h,
                                      const struct text_row *const *restrict rows,
                                      int count, int cols)
{
    if (!h->line_limit || count <= 0)
        return;
    int i = 0;
    if (hist_is_open(h)) {
        wsap_vtcore_hist_push_text(h, rows[0], false);
        i++;
    }
    bool single_row = !h->wrap_cols || h->wrap_cols >= (uint16_t)cols;
    while (i < count) {
        int max_n = count - i > (int)h->line_limit ? (int)h->line_limit : count - i;
        if (page_for(h, rows[i]->text_len) < 0)
            return;
        uint32_t pg = h->cur_page;
        uint32_t room = HIST_PAGE_USABLE - h->page_used[pg];
        uint32_t span = 0;
        int stop = i;
        while (stop < i + max_n && span + rows[stop]->text_len <= room) {
            span += rows[stop]->text_len;
            stop++;
        }
        if (stop == i)
            return;
        uint32_t n = (uint32_t)(stop - i);
        evict_for(h, n);
        if (!ring_fit(h, n))
            return;
        bool count_rows = h->wrap_cols && h->rows_id == hist_end_id(h);
        uint32_t off = h->page_used[pg];
        uint8_t *page = h->pages[pg];
        struct hline *restrict ring = h->ring;
        uint32_t mask = h->ring_mask;
        uint64_t head = h->head;
        uint32_t text_count = 0;
        uint64_t epoch = h->index_epoch;
        uint16_t wrap_cols = h->wrap_cols;

        if (WSAP_VTCORE_LIKELY(single_row)) {
            while (i < stop) {
                uint64_t head0 = head;
                int chunk_end = i + (int)(16 - (head0 & 15));
                if (chunk_end > stop)
                    chunk_end = stop;
                uint32_t blk_refs = 0;
                uint32_t blk_n = (uint32_t)(chunk_end - i);
                for (; i < chunk_end; i++, head++) {
                    const struct text_row *tr = rows[i];
                    struct hline *dst = ring + (head & mask);
                    if (WSAP_VTCORE_EXPECT(tr->cells == 0, 0)) {
                        *dst = HLINE_BLANK;
                    } else {
                        bytes_copy_small(page + off, (const char *)tr->text, (int)tr->text_len);
                        uint64_t v[2] = {
                            (uint64_t)((pg << 16) | off) | ((uint64_t)tr->text_len << 32),
                            (uint64_t)tr->cells | ((uint64_t)tr->wide << 16) |
                                ((uint64_t)tr->flags << 48) | (UINT64_C(1) << 56),
                        };
                        memcpy(dst, v, sizeof(v));
                        off += tr->text_len;
                        blk_refs++;
                    }
                }
                text_count += blk_refs;
                uint64_t next_seq = (head & 15) == 0 ? head - 15 : head | (UINT64_C(1) << 63);
                struct hist_block *b = &h->blocks[(head0 & mask) / 16];
                if ((head0 & 15) == 0) {
                    *b = (struct hist_block){
                        .seq = next_seq,
                        .epoch = epoch,
                        .page = pg,
                        .refs = blk_refs,
                        .rows = blk_n,
                        .cols = wrap_cols,
                    };
                } else if (b->seq == (head0 | (UINT64_C(1) << 63)) &&
                           b->epoch == epoch && b->page == pg && b->cols == wrap_cols) {
                    b->refs += blk_refs;
                    b->rows += blk_n;
                    b->seq = next_seq;
                }
            }
            h->head = head;
            h->page_used[pg] = off;
            h->page_parts[pg] += text_count;
            h->lines += n;
            if (text_count)
                h->all_blank = false;
            if (count_rows) {
                h->counted_rows += n;
                h->rows_id += n;
            }
        } else {
            uint64_t head_start = head;
            for (; i < stop; i++, head++) {
                const struct text_row *tr = rows[i];
                struct hline *dst = ring + (head & mask);
                if (tr->cells == 0) {
                    *dst = HLINE_BLANK;
                } else {
                    bytes_copy_small(page + off, (const char *)tr->text, (int)tr->text_len);
                    *dst = (struct hline){
                        .off = (pg << 16) | off,
                        .text_len = tr->text_len,
                        .cells = tr->cells,
                        .wide = tr->wide,
                        .attr_len = 0,
                        .flags = tr->flags,
                        .wrap_rows = ROWS_UNKNOWN,
                    };
                    off += tr->text_len;
                    text_count++;
                }
            }
            h->head = head;
            h->page_used[pg] = off;
            h->page_parts[pg] += text_count;
            h->lines += n;
            if (text_count)
                h->all_blank = false;
            if (count_rows) {
                for (uint64_t s = head_start; s < head; s++) {
                    struct hline *q = part(h, s);
                    count_closed(h, q, cheap_rows(q->cells, q->wide, h->wrap_cols), q->flags);
                }
            }
        }
    }
}

static_assert(sizeof(struct hist_ascii_line) == 16, "a line is two 64-bit lanes");
static_assert(offsetof(struct hist_ascii_line, len) == 8, "len is in the second 64-bit lane");

#if defined(WSAP_VTCORE_KERNEL_AVX512)
WSAP_VTCORE_TARGET_AVX512
static int stream_lines_avx512(struct hist *restrict h, const struct hist_ascii_line *lines,
                              int i, int stream_end, struct hist_stream_state *state)
{
    uint64_t head = state->head;
    uint32_t text_count = state->text_count;
    uint32_t base = state->base, pg = state->pg;
    const char *first = state->first;
    const __m512i even = _mm512_setr_epi64(0, 2, 4, 6, 8, 10, 12, 14);
    const __m512i odd = _mm512_setr_epi64(1, 3, 5, 7, 9, 11, 13, 15);
    for (; i + 16 <= stream_end &&
           (head & h->ring_mask) + 16 <= h->ring_mask + 1; i += 16, head += 16) {
        __m512i q0 = _mm512_loadu_si512(lines + i);
        __m512i q1 = _mm512_loadu_si512(lines + i + 4);
        __m512i q2 = _mm512_loadu_si512(lines + i + 8);
        __m512i q3 = _mm512_loadu_si512(lines + i + 12);
        __m512i p0 = _mm512_permutex2var_epi64(q0, even, q1);
        __m512i p1 = _mm512_permutex2var_epi64(q2, even, q3);
        __m512i origin = _mm512_set1_epi64((uintptr_t)first);
        __m256i lo = _mm512_cvtepi64_epi32(_mm512_sub_epi64(p0, origin));
        __m256i hi = _mm512_cvtepi64_epi32(_mm512_sub_epi64(p1, origin));
        __m512i offsets = _mm512_add_epi32(
            _mm512_inserti64x4(_mm512_castsi256_si512(lo), hi, 1),
            _mm512_set1_epi32((int)base));
        lo = _mm512_cvtepi64_epi32(_mm512_permutex2var_epi64(q0, odd, q1));
        hi = _mm512_cvtepi64_epi32(_mm512_permutex2var_epi64(q2, odd, q3));
        __m512i lens = _mm512_and_si512(
            _mm512_inserti64x4(_mm512_castsi256_si512(lo), hi, 1),
            _mm512_set1_epi32(UINT16_MAX));
        __mmask16 empty = _mm512_cmpeq_epi32_mask(lens, _mm512_setzero_si512());
        uint32_t refs = 16 - wsap_vtcore_popcount32(empty);
        text_count += refs;
        offsets = _mm512_mask_mov_epi32(offsets, empty, _mm512_set1_epi32(-1));
        __m512i tags = _mm512_set1_epi32((1u << 24) | (HLINE_NARROW << 16));
        __m512i a = _mm512_unpacklo_epi32(offsets, lens);
        __m512i b = _mm512_unpackhi_epi32(offsets, lens);
        __m512i c = _mm512_unpacklo_epi32(lens, tags);
        __m512i d = _mm512_unpackhi_epi32(lens, tags);
        __m512i v0 = _mm512_unpacklo_epi64(a, c);
        __m512i v1 = _mm512_unpackhi_epi64(a, c);
        __m512i v2 = _mm512_unpacklo_epi64(b, d);
        __m512i v3 = _mm512_unpackhi_epi64(b, d);
        a = _mm512_shuffle_i32x4(v0, v1, 0x44);
        b = _mm512_shuffle_i32x4(v2, v3, 0x44);
        c = _mm512_shuffle_i32x4(v0, v1, 0xee);
        d = _mm512_shuffle_i32x4(v2, v3, 0xee);
        struct hline *dst = h->ring + (head & h->ring_mask);
        _mm512_storeu_si512(dst, _mm512_shuffle_i32x4(a, b, 0x88));
        _mm512_storeu_si512(dst + 4, _mm512_shuffle_i32x4(a, b, 0xdd));
        _mm512_storeu_si512(dst + 8, _mm512_shuffle_i32x4(c, d, 0x88));
        _mm512_storeu_si512(dst + 12, _mm512_shuffle_i32x4(c, d, 0xdd));
        if (!(head & 15)) {
            h->blocks[(head & h->ring_mask) / 16] = (struct hist_block){
                .seq = head + 1, .epoch = h->index_epoch,
                .page = pg, .refs = refs, .rows = 16, .cols = h->wrap_cols,
            };
        }
    }
    state->head = head;
    state->text_count = text_count;
    return i;
}
#endif

#if defined(WSAP_VTCORE_KERNEL_AVX2)
WSAP_VTCORE_TARGET_AVX2
static int stream_lines_avx2(struct hist *restrict h, const struct hist_ascii_line *lines,
                            int i, int stream_end, struct hist_stream_state *state)
{
    uint64_t head = state->head;
    uint32_t text_count = state->text_count;
    uint32_t base = state->base;
    const char *first = state->first;
    for (; i + 4 <= stream_end &&
           (head & h->ring_mask) + 4 <= h->ring_mask + 1; i += 4, head += 4) {
        struct hline *dst = h->ring + (head & h->ring_mask);
        uint32_t refs;
        __m128i index = _mm_setr_epi32(0, 16, 32, 48);
        __m128i ptrs = _mm_i32gather_epi32((const int *)(lines + i), index, 1);
        __m128i lens = _mm_and_si128(
            _mm_i32gather_epi32((const int *)((const char *)(lines + i) + 8), index, 1),
            _mm_set1_epi32(UINT16_MAX));
        __m128i empty = _mm_cmpeq_epi32(lens, _mm_setzero_si128());
        refs = 4 - wsap_vtcore_popcount32((unsigned)_mm_movemask_ps(_mm_castsi128_ps(empty)));
        __m128i offsets = _mm_add_epi32(ptrs,
            _mm_set1_epi32((int)(base - (uint32_t)(uintptr_t)first)));
        offsets = _mm_or_si128(offsets, empty);
        __m128i tags = _mm_set1_epi32((1u << 24) | (HLINE_NARROW << 16));
        __m128i a = _mm_unpacklo_epi32(offsets, lens);
        __m128i b = _mm_unpackhi_epi32(offsets, lens);
        __m128i c = _mm_unpacklo_epi32(lens, tags);
        __m128i d = _mm_unpackhi_epi32(lens, tags);
        _mm256_storeu_si256((__m256i *)dst, _mm256_inserti128_si256(
            _mm256_castsi128_si256(_mm_unpacklo_epi64(a, c)), _mm_unpackhi_epi64(a, c), 1));
        _mm256_storeu_si256((__m256i *)(dst + 2), _mm256_inserti128_si256(
            _mm256_castsi128_si256(_mm_unpacklo_epi64(b, d)), _mm_unpackhi_epi64(b, d), 1));
        text_count += refs;
    }
    state->head = head;
    state->text_count = text_count;
    return i;
}
#endif

static inline int stream_lines(struct hist *restrict h, const struct hist_ascii_line *lines,
                             int i, int stream_end, struct hist_stream_state *state)
{
#if defined(WSAP_VTCORE_KERNEL_AVX512)
    if (wsap_vtcore_use_avx512())
        return stream_lines_avx512(h, lines, i, stream_end, state);
#endif
#if defined(WSAP_VTCORE_KERNEL_AVX2)
    if (wsap_vtcore_use_avx2())
        return stream_lines_avx2(h, lines, i, stream_end, state);
#endif
#if defined(__aarch64__)
    uint64_t head = state->head;
    uint32_t text_count = state->text_count;
    uint32_t base = state->base;
    const char *first = state->first;
    for (; i + 4 <= stream_end &&
           (head & h->ring_mask) + 4 <= h->ring_mask + 1; i += 4, head += 4) {
        struct hline *dst = h->ring + (head & h->ring_mask);
        uint32_t refs;
        uint32x4x4_t q = vld4q_u32((const uint32_t *)(lines + i));
        uint32x4_t lens = vandq_u32(q.val[2], vdupq_n_u32(UINT16_MAX));
        uint32x4_t empty = vceqq_u32(lens, vdupq_n_u32(0));
        refs = 4 - vaddvq_u32(vshrq_n_u32(empty, 31));
        uint32x4_t offsets = vorrq_u32(empty, vaddq_u32(q.val[0],
            vdupq_n_u32(base - (uint32_t)(uintptr_t)first)));
        uint32x4x4_t parts = { .val = {
            offsets, lens, lens, vdupq_n_u32((1u << 24) | (HLINE_NARROW << 16)),
        } };
        vst4q_u32((uint32_t *)dst, parts);
        text_count += refs;
    }
    state->head = head;
    state->text_count = text_count;
#else
    (void)h;
    (void)lines;
    (void)stream_end;
    (void)state;
#endif
    return i;
}

void wsap_vtcore_hist_push_ascii_lines(struct hist *h, const struct hist_ascii_line *lines, int count,
                           const struct pen_attr *pen)
{
    if (!h->line_limit)
        return;
    bool def = !pen || pen_attr_is_default(pen);
    uint16_t cols = h->wrap_cols ? h->wrap_cols : 1;
    for (int i = 0; i < count;) {
        const struct hist_ascii_line *l = &lines[i];
        if (l->wrapped) {
            int end = i + 1;
            int bytes = l->len;
            while (end < count && lines[end].wrapped &&
                   lines[end].ptr == l->ptr + bytes &&
                   lines[end].len <= INT32_MAX - bytes) {
                bytes += lines[end++].len;
            }
            wsap_vtcore_hist_push_ascii(h, l->ptr, bytes, pen, true);
            i = end;
            continue;
        }
        if (!def || hist_is_open(h)) {
            if (l->len == 0 && !l->wrapped)
                wsap_vtcore_hist_push_blank(h, 1);
            else
                wsap_vtcore_hist_push_ascii(h, l->ptr, l->len, pen, l->wrapped);
            i++;
            continue;
        }
        if (page_for(h, l->len) < 0)
            return;
        uint32_t pg = h->cur_page;
        uint32_t room = HIST_PAGE_USABLE - h->page_used[pg];
        int end = i;
        uint32_t bytes = 0;
        int stream_end = i;
        uint32_t extra_rows = 0;
        while (stream_end < count && stream_end - i < (int)h->line_limit) {
            const struct hist_ascii_line *next = &lines[stream_end];
            if (next->wrapped || next->len > HIST_PAGE_USABLE / 2 ||
                (stream_end > i &&
                 (next->ptr != lines[stream_end - 1].ptr + lines[stream_end - 1].len + 1 ||
                  next->ptr[-1] != '\n')))
                break;
            size_t span = (size_t)(next->ptr - l->ptr) + next->len;
            if (span > room)
                break;
            if (WSAP_VTCORE_EXPECT(next->len > (uint32_t)cols, 0))
                extra_rows += rows_narrow(next->len, cols) - 1;
            stream_end++;
        }
        if (stream_end - i >= 4) {
            uint32_t n = (uint32_t)(stream_end - i);
            uint64_t stream_rows = (uint64_t)n + extra_rows;
            const struct hist_ascii_line *last = &lines[stream_end - 1];
            uint32_t span = (uint32_t)(last->ptr - l->ptr) + last->len;
            evict_for(h, n);
            if (!ring_fit(h, n))
                return;
            uint32_t off = h->page_used[pg];
            memcpy(h->pages[pg] + off, l->ptr, span);
            uint32_t base = (pg << 16) | off;
            struct hist_stream_state state = {
                .head = h->head,
                .text_count = 0,
                .base = base,
                .pg = pg,
                .first = l->ptr,
            };
            if (!extra_rows)
                i = stream_lines(h, lines, i, stream_end, &state);
            for (; i < stream_end; i++) {
                uint32_t len = lines[i].len;
                struct hline *dst = &h->ring[state.head++ & h->ring_mask];
                if (len) {
                    uint32_t line_off = base + (uint32_t)(lines[i].ptr - l->ptr);
                    if (WSAP_VTCORE_EXPECT(len <= cols, 1)) {
                        part_put_narrow(dst, line_off, len);
                    } else {
                        part_put_narrow_rows(dst, line_off, len, rows_narrow(len, cols));
                    }
                    state.text_count++;
                } else {
                    *dst = HLINE_BLANK;
                }
            }
            if (h->wrap_cols && h->rows_id == hist_end_id(h)) {
                h->counted_rows += stream_rows;
                h->rows_id += n;
            }
            h->head = state.head;
            h->page_used[pg] = off + span;
            h->page_parts[pg] += state.text_count;
            h->lines += n;
            if (state.text_count)
                h->all_blank = false;
            continue;
        }
        int batch_max = (int)h->line_limit;
        while (end < count && !lines[end].wrapped &&
               bytes + lines[end].len <= room && end - i < batch_max) {
            bytes += lines[end].len;
            end++;
        }
        uint32_t n = (uint32_t)(end - i);
        evict_for(h, n);
        if (!ring_fit(h, n))
            return;
        bool count_rows = h->wrap_cols && h->rows_id == hist_end_id(h);
        uint64_t rows_add = 0;
        uint32_t n_text = 0;
        bool any_text = false;
        uint32_t off = h->page_used[pg];
        uint8_t *page = h->pages[pg];
        struct hline *ring = h->ring;
        uint32_t rmask = h->ring_mask;
        uint64_t head = h->head;
        uint32_t page_off = pg << 16;
        for (; i < end; i++) {
            uint32_t len = lines[i].len;
            if (WSAP_VTCORE_EXPECT(len == 0, 0)) {
                ring[head++ & rmask] = HLINE_BLANK;
                rows_add++;
                continue;
            }
            bytes_copy_small(page + off, lines[i].ptr, (int)len);
            n_text++;
            any_text = true;
            if (WSAP_VTCORE_EXPECT(len <= cols, 1)) {
                part_put_narrow(&ring[head++ & rmask], page_off | off, len);
                rows_add++;
            } else {
                uint32_t rows = rows_narrow(len, cols);
                part_put_narrow_rows(&ring[head++ & rmask], page_off | off, len, rows);
                rows_add += rows;
            }
            off += len;
        }
        h->head = head;
        h->page_used[pg] = off;
        h->page_parts[pg] += n_text;
        h->lines += n;
        if (any_text)
            h->all_blank = false;
        if (count_rows) {
            h->counted_rows += rows_add;
            h->rows_id += n;
        }
    }
}

void wsap_vtcore_hist_push_blank(struct hist *h, size_t n)
{
    if (!h->line_limit || n == 0)
        return;
    if (hist_is_open(h)) {
        wsap_vtcore_hist_close_open_line(h);
        n--;
    }
    if (n == 0)
        return;
    if (h->all_blank && h->lines == h->line_limit) {
        bool all = h->rows_id == hist_end_id(h);
        h->base_id += n;
        if (all || h->rows_id < h->base_id)
            h->rows_id = all ? hist_end_id(h) : h->base_id;
        h->counted_rows = h->rows_id - h->base_id;
        return;
    }
    if (n >= h->line_limit) {
        uint64_t end = hist_end_id(h) + n;
        wsap_vtcore_hist_clear(h);
        h->base_id = h->rows_id = end - h->line_limit;
        n = h->line_limit;
        h->all_blank = true;
    }
    evict_for(h, n);
    if (!ring_fit(h, n))
        return;
    bool count = h->wrap_cols && h->rows_id == hist_end_id(h);
    struct hline *ring = h->ring;
    uint32_t rmask = h->ring_mask;
    uint64_t head = h->head;
    for (size_t i = 0; i < n; i++)
        ring[head++ & rmask] = HLINE_BLANK;
    h->head = head;
    h->lines += n;
    if (count) {
        h->rows_id += n;
        h->counted_rows += n;
    }
}

struct runs_iter {
    const uint8_t *p, *end;
    struct pen_attr pending_pen;
    uint32_t pending_count;
    struct pen_attr pen;
    uint32_t left;
};

static void runs_iter_runs(struct runs_iter *it, const struct hist_runs *r, const struct pen_attr *start)
{
    *it = (struct runs_iter){
        .p = r->data, .end = r->data ? r->data + r->len : NULL,
        .pending_pen = r->pen, .pending_count = r->count,
        .pen = *start,
    };
}

static void runs_iter_init(struct runs_iter *it, const struct hist *h, const struct hline *p)
{
    *it = (struct runs_iter){ .pen = pen_attr_default() };
    if (p->flags & HLINE_OPEN) {
        if (h->runs.len) {
            it->p = h->runs.data;
            it->end = h->runs.data + h->runs.len;
        }
        it->pending_pen = h->runs.pen;
        it->pending_count = h->runs.count;
    } else if (p->attr_len) {
        it->p = part_text(h, p) + p->text_len;
        it->end = it->p + p->attr_len;
    }
}

static inline uint32_t runs_take(struct runs_iter *it, uint32_t n)
{
    while (WSAP_VTCORE_EXPECT(it->left == 0, 0)) {
        if (it->p < it->end) {
            it->p = read_run(it->p, &it->pen, &it->left);
        } else if (it->pending_count) {
            it->pen = it->pending_pen;
            it->left = it->pending_count;
            it->pending_count = 0;
        } else {
            it->pen = pen_attr_default();
            it->left = UINT32_MAX;
        }
    }
    if (it->left == UINT32_MAX)
        return n;
    uint32_t k = it->left < n ? it->left : n;
    it->left -= k;
    return k;
}

static inline void runs_iter_save(const struct runs_iter *it, struct hist_dec_cache *d)
{
    d->p = it->p;
    d->end = it->end;
    d->pending = it->pending_count > 0;
    d->pending_pen = it->pending_pen;
    d->pending_count = it->pending_count;
    d->pen = it->pen;
    d->left = it->left;
}

static inline void runs_iter_restore(struct runs_iter *it, const struct hist_dec_cache *d)
{
    it->p = d->p;
    it->end = d->end;
    it->pending_pen = d->pending_pen;
    it->pending_count = d->pending ? d->pending_count : 0;
    it->pen = d->pen;
    it->left = d->left;
}

static inline int text_width(const uint8_t *s)
{
    uint8_t b = s[0];
    if (b < PREFIX_WIDE || b == PREFIX_TEXT)
        return 1;
    if (b != PREFIX_CLUSTER)
        return 2;
    return (s[1] & 0x80) ? 2 : 1;
}

static inline const uint8_t *text_skip(const uint8_t *s, const uint8_t *end)
{
    uint8_t b = s[0];
    uint32_t cp;
    if (b < 0x80)
        return s + 1;
    if (b < PREFIX_WIDE)
        return s + get_utf8(s, end, &cp);
    if (b != PREFIX_CLUSTER)
        return s + 1 + get_utf8(s + 1, end, &cp);
    uint8_t k = s[1];
    s += 2;
    for (int i = 0; i < (k & 0x1f) && s < end; i++)
        s += get_utf8(s, end, &cp);
    return s;
}

static const uint8_t *text_cell(const uint8_t *s, const uint8_t *end, struct gstore *g,
                                uint32_t *cp, uint16_t *shape)
{
    uint8_t b = s[0];
    *shape = 0;
    if (b < 0x80) {
        *cp = b;
        return s + 1;
    }
    if (b < PREFIX_WIDE)
        return s + get_utf8(s, end, cp);
    if (b != PREFIX_CLUSTER) {
        *shape = b == PREFIX_WIDE ? CELL_WIDE : b == PREFIX_EMOJI ? (CELL_WIDE | CELL_EMOJI) : CELL_TEXT;
        return s + 1 + get_utf8(s + 1, end, cp);
    }
    uint8_t k = s[1];
    s += 2;
    uint32_t cps[WSAP_VTCORE_GRAPHEME_MAX_LEN];
    int n = 0;
    for (int i = 0; i < (k & 0x1f) && s < end; i++) {
        uint32_t c;
        s += get_utf8(s, end, &c);
        if (n < WSAP_VTCORE_GRAPHEME_MAX_LEN)
            cps[n++] = c;
    }
    *cp = n == 0 ? ' ' : (g && n > 1) ? wsap_vtcore_gstore_intern(g, cps, n) : cps[0];
    *shape = (uint16_t)(((k & 0x80) ? CELL_WIDE : 0) | ((k & 0x40) ? CELL_EMOJI : 0) |
                        ((k & 0x20) ? CELL_TEXT : 0));
    return s;
}

uint64_t wsap_vtcore_hist_line_cells(const struct hist *h, uint64_t id)
{
    if (!line_valid(h, id))
        return 0;
    if (id == h->last_id && h->last_cells)
        return h->last_cells;
    uint64_t first = line_first(h, id), end = line_end(h, first);
    if (first + 1 == end)
        return part(h, first)->cells;
    uint64_t cells = 0;
    for (uint64_t s = first; s < end; s++)
        cells += part(h, s)->cells;
    return cells;
}

uint64_t wsap_vtcore_hist_line_wide(const struct hist *h, uint64_t id)
{
    if (!line_valid(h, id))
        return 0;
    if (id == h->last_id && h->last_cells)
        return h->last_wide;
    uint64_t first = line_first(h, id), end = line_end(h, first);
    if (first + 1 == end)
        return part(h, first)->wide;
    uint64_t wide = 0;
    for (uint64_t seq = first; seq < end; seq++)
        wide += part(h, seq)->wide;
    return wide;
}

uint8_t wsap_vtcore_hist_line_flags(const struct hist *h, uint64_t id)
{
    if (!line_valid(h, id))
        return 0;
    uint64_t first = line_first(h, id), end = line_end(h, first);
    uint8_t flags = part(h, first)->flags;
    if (first + 1 == end)
        return flags;
    for (uint64_t s = first + 1; s < end; s++) {
        uint8_t f = part(h, s)->flags;
        flags = (uint8_t)((flags | f) & ~HLINE_NARROW) | (flags & f & HLINE_NARROW);
    }
    return flags;
}

/* A UTF-8 lead byte contributes one cell. A wide or emoji prefix supplies
 * the second cell, and a text prefix supplies none. Stop before a cluster,
 * since its encoded length and its display width are independent. */
#if defined(WSAP_VTCORE_KERNEL_AVX512) || defined(WSAP_VTCORE_KERNEL_AVX2)
WSAP_VTCORE_TARGET_AVX2
static inline void walk_cells(uint64_t lead, uint64_t wide, uint64_t stop, uint32_t cols,
                              uint32_t *col, uint32_t *rows)
{
    if (stop)
        lead &= (stop & -stop) - 1;
    uint32_t cells = (uint32_t)wsap_vtcore_popcount64(lead);
    if (*col + cells < cols) {
        *col += cells;
        return;
    }
#if defined(WSAP_VTCORE_KERNEL_AVX2)
    uint64_t starts = _pext_u64(wide, lead);
#else
    uint64_t starts = 0;
    for (wide &= lead; wide; wide &= wide - 1)
        starts |= UINT64_C(1) << wsap_vtcore_popcount64(lead & ((wide & -wide) - 1));
#endif
    /* Bit i marks a wide glyph starting at cell i. If the last cell of
     * a row starts one, move that glyph to the next row. This also works
     * when the prefix and its UTF-8 lead fall in different vectors. */
    uint32_t edge = cols - *col;
    while (edge <= cells) {
        if (edge && (starts & (UINT64_C(1) << (edge - 1))))
            edge--;
        if (edge == cells)
            break;
        (*rows)++;
        edge += cols;
    }
    *col = cols - (edge - cells);
}
#endif

#if defined(WSAP_VTCORE_KERNEL_AVX512)
WSAP_VTCORE_TARGET_AVX512
static const uint8_t *walk_avx512(const uint8_t *s, const uint8_t *end, uint32_t cols,
                                   uint32_t *col, uint32_t *rows)
{
    for (; s < end; s += 64) {
        size_t n = (size_t)(end - s);
        __mmask64 valid = n >= 64 ? ~(__mmask64)0 : ((__mmask64)1 << n) - 1;
        __m512i v = _mm512_maskz_loadu_epi8(valid, s);
        __mmask64 stop = _mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8((char)PREFIX_CLUSTER));
        __mmask64 lead = _mm512_mask_cmpgt_epi8_mask(valid, v, _mm512_set1_epi8(-65));
        lead &= ~_mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8((char)PREFIX_TEXT));
        __mmask64 wide = _mm512_cmpge_epu8_mask(v, _mm512_set1_epi8((char)PREFIX_WIDE));
        walk_cells(lead, wide, stop, cols, col, rows);
        if (stop)
            return s + wsap_vtcore_ctz64(stop);
        if (n <= 64)
            break;
    }
    return end;
}
#endif

#if defined(WSAP_VTCORE_KERNEL_AVX2)
WSAP_VTCORE_TARGET_AVX2
static const uint8_t *walk_avx2(const uint8_t *s, const uint8_t *end, uint32_t cols,
                                 uint32_t *col, uint32_t *rows)
{
    for (; end - s >= 32; s += 32) {
        __m256i v = _mm256_loadu_si256((const __m256i *)(const void *)s);
        uint32_t stop = (uint32_t)_mm256_movemask_epi8(
            _mm256_cmpeq_epi8(v, _mm256_set1_epi8((char)PREFIX_CLUSTER)));
        uint32_t lead = (uint32_t)_mm256_movemask_epi8(_mm256_andnot_si256(
            _mm256_cmpeq_epi8(v, _mm256_set1_epi8((char)PREFIX_TEXT)),
            _mm256_cmpgt_epi8(v, _mm256_set1_epi8(-65))));
        uint32_t wide = (uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(v,
            _mm256_max_epu8(v, _mm256_set1_epi8((char)PREFIX_WIDE))));
        walk_cells(lead, wide, stop, cols, col, rows);
        if (stop)
            return s + wsap_vtcore_ctz32(stop);
    }
    return s;
}
#endif

#if defined(__aarch64__) && HIST_PUBLIC_CELL_LE
static inline WSAP_VTCORE_ALWAYS_INLINE void
walk_chunk_neon(uint8x16_t v, uint8x16_t l, uint8x16_t c, uint32_t n, uint32_t cols,
                uint32_t *colp, uint32_t *rowsp)
{
    uint32_t col = *colp;
    if (WSAP_VTCORE_LIKELY(col + n < cols)) {
        *colp = col + n;
        return;
    }
    uint8x16_t w = vandq_u8(vcgeq_u8(v, vdupq_n_u8(PREFIX_WIDE)), l);
    if (vmaxvq_u8(w) == 0) {
        uint32_t sum = col + n;
        if (sum > cols) {
            uint32_t wraps = (sum - 1) / cols;
            *rowsp += wraps;
            *colp = sum - wraps * cols;
        } else {
            *colp = sum;
        }
        return;
    }
    uint8x16_t zero = vdupq_n_u8(0);
    uint8x16_t s = vaddq_u8(c, vextq_u8(zero, c, 15));
    s = vaddq_u8(s, vextq_u8(zero, s, 14));
    s = vaddq_u8(s, vextq_u8(zero, s, 12));
    s = vaddq_u8(s, vextq_u8(zero, s, 8));
    uint8x16_t exc = vsubq_u8(s, c);
    uint8x16_t wpos = vbslq_u8(w, exc, vdupq_n_u8(0xFF));
    uint32_t edge = cols - col;
    uint32_t rows = *rowsp;
    while (edge <= n) {
        if (edge && vmaxvq_u8(vceqq_u8(wpos, vdupq_n_u8((uint8_t)(edge - 1)))))
            edge--;
        if (edge == n)
            break;
        rows++;
        edge += cols;
    }
    *colp = cols - (edge - n);
    *rowsp = rows;
}

static const uint8_t *walk_neon(const uint8_t *s, const uint8_t *end, uint32_t cols,
                                 uint32_t *col, uint32_t *rows)
{
    const uint8x16_t v_cluster = vdupq_n_u8(PREFIX_CLUSTER);
    const uint8x16_t v_text = vdupq_n_u8(PREFIX_TEXT);
    const int8x16_t v_m65 = vdupq_n_s8(-65);

    for (; end - s >= 64; s += 64) {
        uint8x16_t v0 = vld1q_u8(s);
        uint8x16_t v1 = vld1q_u8(s + 16);
        uint8x16_t v2 = vld1q_u8(s + 32);
        uint8x16_t v3 = vld1q_u8(s + 48);
        uint8x16_t cl = vorrq_u8(
            vorrq_u8(vceqq_u8(v0, v_cluster), vceqq_u8(v1, v_cluster)),
            vorrq_u8(vceqq_u8(v2, v_cluster), vceqq_u8(v3, v_cluster)));
        if (WSAP_VTCORE_EXPECT(vmaxvq_u8(cl) != 0, 0))
            break;
        uint8x16_t l0 = vbicq_u8(vcgtq_s8(vreinterpretq_s8_u8(v0), v_m65), vceqq_u8(v0, v_text));
        uint8x16_t l1 = vbicq_u8(vcgtq_s8(vreinterpretq_s8_u8(v1), v_m65), vceqq_u8(v1, v_text));
        uint8x16_t l2 = vbicq_u8(vcgtq_s8(vreinterpretq_s8_u8(v2), v_m65), vceqq_u8(v2, v_text));
        uint8x16_t l3 = vbicq_u8(vcgtq_s8(vreinterpretq_s8_u8(v3), v_m65), vceqq_u8(v3, v_text));
        uint8x16_t c0 = vshrq_n_u8(l0, 7), c1 = vshrq_n_u8(l1, 7);
        uint8x16_t c2 = vshrq_n_u8(l2, 7), c3 = vshrq_n_u8(l3, 7);
        uint8x16_t q = vpaddq_u8(vpaddq_u8(c0, c1), vpaddq_u8(c2, c3));
        q = vpaddq_u8(q, q);
        q = vpaddq_u8(q, q);
        uint32_t counts = vgetq_lane_u32(vreinterpretq_u32_u8(q), 0);
        uint32_t n0 = counts & 0xFFu;
        uint32_t n1 = (counts >> 8) & 0xFFu;
        uint32_t n2 = (counts >> 16) & 0xFFu;
        uint32_t n3 = counts >> 24;
        uint32_t total = n0 + n1 + n2 + n3;
        if (*col + total < cols) {
            *col += total;
            continue;
        }
        walk_chunk_neon(v0, l0, c0, n0, cols, col, rows);
        walk_chunk_neon(v1, l1, c1, n1, cols, col, rows);
        walk_chunk_neon(v2, l2, c2, n2, cols, col, rows);
        walk_chunk_neon(v3, l3, c3, n3, cols, col, rows);
    }
    for (; end - s >= 16; s += 16) {
        uint8x16_t v = vld1q_u8(s);
        uint8x16_t cl = vceqq_u8(v, v_cluster);
        uint8x16_t l = vbicq_u8(vcgtq_s8(vreinterpretq_s8_u8(v), v_m65), vceqq_u8(v, v_text));
        if (WSAP_VTCORE_EXPECT(vmaxvq_u8(cl) != 0, 0)) {
            uint32_t pos = (uint32_t)wsap_vtcore_ctz32(wsap_vtcore_lane_bits(cl));
            if (pos > 0) {
                static const uint8_t iota_arr[16] = {
                    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
                };
                uint8x16_t keep = vcltq_u8(vld1q_u8(iota_arr), vdupq_n_u8((uint8_t)pos));
                l = vandq_u8(l, keep);
                uint8x16_t c = vshrq_n_u8(l, 7);
                walk_chunk_neon(v, l, c, vaddvq_u8(c), cols, col, rows);
            }
            return s + pos;
        }
        uint8x16_t c = vshrq_n_u8(l, 7);
        walk_chunk_neon(v, l, c, vaddvq_u8(c), cols, col, rows);
    }
    return s;
}
#endif

static inline const uint8_t *walk_vectors(const uint8_t *s, const uint8_t *end, uint32_t cols,
                                          uint32_t *col, uint32_t *rows)
{
#if defined(WSAP_VTCORE_KERNEL_AVX512)
    if (end - s >= 64 && wsap_vtcore_use_avx512())
        return walk_avx512(s, end, cols, col, rows);
#endif
#if defined(WSAP_VTCORE_KERNEL_AVX2)
    if (end - s >= 32 && wsap_vtcore_use_avx2())
        return walk_avx2(s, end, cols, col, rows);
#endif
#if defined(__aarch64__) && HIST_PUBLIC_CELL_LE
    if (end - s >= 16)
        return walk_neon(s, end, cols, col, rows);
#endif
    (void)end;
    (void)cols;
    (void)col;
    (void)rows;
    return s;
}

/* The column after a glyph can equal cols. Defer the next wrap until
 * another glyph arrives, even across an encoded part boundary. */
static inline WSAP_VTCORE_ALWAYS_INLINE void
walk_text(const uint8_t *t, const uint8_t *end, uint32_t cols,
          uint32_t *colp, uint32_t *rowsp)
{
    uint32_t col = *colp, rows = *rowsp;
    while (t < end) {
        if (cols > 1 && *t != PREFIX_CLUSTER) {
            t = walk_vectors(t, end, cols, &col, &rows);
            if (t == end)
                break;
        }
        if (*t < PREFIX_WIDE) {
            /* A vector can end inside a UTF-8 sequence. Count only leads. */
            do {
                col += (int8_t)*t++ >= -64;
            } while (t < end && *t < PREFIX_WIDE);
            if (col > cols) {
                uint32_t wraps = (col - 1) / cols;
                rows += wraps;
                col -= wraps * cols;
            }
            if (t == end)
                break;
        }
        uint32_t w = text_width(t) == 2 && cols > 1 ? 2 : 1;
        t = text_skip(t, end);
        if (col == cols || (w == 2 && col + 2 > cols)) {
            rows++;
            col = 0;
        }
        col += w;
    }
    *colp = col;
    *rowsp = rows;
}

static inline WSAP_VTCORE_ALWAYS_INLINE uint32_t
walk_wmap_one(const uint8_t *wmap, uint32_t total, uint32_t cols)
{
    if (WSAP_VTCORE_EXPECT(total <= cols, 0))
        return 1;
    uint32_t last = cols - 1;
    uint32_t limit = total - 1;
    uint32_t rows = 1;
#if HIST_PUBLIC_CELL_LE
    while (last < limit) {
        uint64_t w;
        memcpy(&w, wmap + (size_t)(last >> 6) * 8u, sizeof(w));
        last = (last + cols) - (uint32_t)((w >> (last & 63)) & 1u);
        rows++;
    }
#else
    while (last < limit) {
        uint32_t bit = (wmap[last >> 3] >> (last & 7)) & 1u;
        last = (last + cols) - bit;
        rows++;
    }
#endif
    return rows;
}

static uint32_t line_rows_walk(struct hist *h, uint64_t first, uint64_t end, int cols)
{
    h->walk_calls++;
    if (cols > 1 && first + 1 == end) {
        const struct hline *p = part(h, first);
        if (p->flags & HLINE_WIDE_MAP) {
            const uint8_t *wmap = part_text(h, p) + p->text_len + p->attr_len;
            return walk_wmap_one(wmap, p->cells, (uint32_t)cols);
        }
    }
    uint32_t rows = 1, col = 0;
    for (uint64_t s = first; s < end; s++) {
        const struct hline *p = part(h, s);
        if (p->text_len) {
            const uint8_t *t = part_text(h, p);
            walk_text(t, t + p->text_len, (uint32_t)cols, &col, &rows);
        }
    }
    if (cols == h->wrap_cols && end == h->head && hist_is_open(h)) {
        /* Continue from here if the next feed extends the same line. */
        h->walk_seq = end - 1;
        h->walk_off = part(h, end - 1)->text_len;
        h->walk_col = col;
        h->walk_rows = rows;
        h->walk_on = true;
    }
    return rows;
}

uint64_t wsap_vtcore_hist_line_estimate(const struct hist *h, uint64_t id, int cols)
{
    if (cols <= 0 || !line_valid(h, id))
        return 0;
    uint64_t first = line_first(h, id);
    const struct hline *f = part(h, first);
    if (cols == h->wrap_cols) {
        if (id < h->rows_id) {
            if (f->wrap_rows != ROWS_UNKNOWN)
                return f->wrap_rows;
            if ((f->flags & HLINE_ROWS_EXACT) && h->exact_rows)
                return h->exact_rows[first & h->ring_mask];
        }
        if (h->walk_on && id + 1 == hist_end_id(h) && h->walk_seq + 1 == h->head &&
            h->walk_off == part(h, h->walk_seq)->text_len)
            return h->walk_rows;
    }

    uint64_t end = line_end(h, first);
    uint64_t cells = f->cells, wide = f->wide;
    for (uint64_t s = first + 1; s < end; s++) {
        cells += part(h, s)->cells;
        wide += part(h, s)->wide;
    }
    if (!wide || cols == 1 || cells <= (uint64_t)cols)
        return cheap_rows(cells, wide, cols);
    if (cells == 2 * wide)
        return rows_narrow(wide, cols / 2);

    /* Only a wide glyph can waste a column. If every possible gap before
     * the last row fits in the spare columns, the lower bound is exact. */
    uint32_t rows = rows_narrow(cells, cols);
    uint64_t gaps = wide < rows ? wide : rows - 1;
    if (cells + gaps <= (uint64_t)rows * cols)
        return rows;
    /* The row cache can change through a read-only history reference. */
    return line_rows_walk((struct hist *)h, first, end, cols);
}

int wsap_vtcore_hist_line_rows(const struct hist *h, uint64_t id, int cols)
{
    return (int)wsap_vtcore_hist_line_estimate(h, id, cols);
}

static void walk_advance(struct hist *h)
{
    int cols = h->wrap_cols;
    if (!h->walk_on) {
        h->walk_seq = line_first(h, hist_end_id(h) - 1);
        h->walk_off = 0;
        h->walk_col = 0;
        h->walk_rows = 1;
        h->walk_on = true;
    }
    for (;;) {
        const struct hline *p = part(h, h->walk_seq);
        if (p->text_len) {
            const uint8_t *t0 = part_text(h, p);
            walk_text(t0 + h->walk_off, t0 + p->text_len, (uint32_t)cols,
                      &h->walk_col, &h->walk_rows);
            h->walk_off = p->text_len;
        }
        if (h->walk_seq + 1 >= h->head)
            break;
        h->walk_seq++;
        h->walk_off = 0;
    }
}

static inline void put_cell(struct cell *out, uint32_t cp, uint16_t shape, const struct pen_attr *pen)
{
    *out = (struct cell){ cp, pen->fg, pen->bg, (uint16_t)(shape | pen->flags), pen->link };
}

static bool line_narrow(const struct hist *h, uint64_t first, uint64_t end)
{
    for (uint64_t s = first; s < end; s++)
        if (!(part(h, s)->flags & HLINE_NARROW))
            return false;
    return true;
}

int wsap_vtcore_hist_decode_segments(const struct hist *h, uint64_t id, int start_seg, int count, int cols,
                         struct cell *out, int *lens, struct gstore *g)
{
    if (count <= 0 || start_seg < 0 || cols <= 0 || !line_valid(h, id))
        return 0;
    uint64_t first = line_first(h, id), end = line_end(h, first);

    if (line_narrow(h, first, end)) {
        uint64_t skip = (uint64_t)start_seg * (uint64_t)cols;
        int seg_idx = 0;
        int n = 0;
        for (uint64_t s = first; s < end; s++) {
            const struct hline *p = part(h, s);
            if (skip >= p->cells) {
                skip -= p->cells;
                continue;
            }
            uint64_t avail = p->cells - skip;
            struct runs_iter it;
            runs_iter_init(&it, h, p);
            for (uint64_t k = skip; k > 0;)
                k -= runs_take(&it, (uint32_t)k);
            const char *src = (const char *)part_text(h, p) + skip;
            while (avail > 0 && seg_idx < count) {
                int need = cols - n;
                int take = avail > (uint64_t)need ? need : (int)avail;
                struct cell *row_out = out + (size_t)seg_idx * (size_t)cols;
                for (int x = 0; x < take;) {
                    int k = (int)runs_take(&it, (uint32_t)(take - x));
                    put_ascii_chunk(row_out + n + x, src + x, k, it.pen.fg, it.pen.bg,
                                    (uint32_t)it.pen.flags | ((uint32_t)it.pen.link << 16));
                    x += k;
                }
                n += take;
                src += take;
                avail -= (uint64_t)take;
                if (n == cols) {
                    if (lens)
                        lens[seg_idx] = cols;
                    seg_idx++;
                    n = 0;
                }
            }
            skip = 0;
            if (seg_idx == count)
                return count;
        }
        if (seg_idx < count) {
            if (lens)
                lens[seg_idx] = n;
            seg_idx++;
        }
        return seg_idx;
    }

    if (g)
        wsap_vtcore_gstore_pin(g);
    int row = 0, col = 0;
    int end_seg = start_seg + count;
    uint64_t s = first;
    struct runs_iter it;
    struct hist_dec_cache *dec = &((struct hist *)(uintptr_t)h)->dec;
    bool resumed = false;

    if (dec->valid && dec->epoch == h->index_epoch && dec->id == id &&
        dec->cols == cols && dec->seg == (uint32_t)start_seg &&
        dec->seq >= first && dec->seq < end &&
        dec->off <= part(h, dec->seq)->text_len) {
        s = dec->seq;
        row = start_seg;
        col = (int)dec->col;
        runs_iter_restore(&it, dec);
        resumed = true;
    }

    for (; s < end; s++) {
        const struct hline *p = part(h, s);
        if (!p->text_len)
            continue;
        const uint8_t *t = part_text(h, p), *tend = t + p->text_len;
        if (resumed && s == dec->seq) {
            t += dec->off;
            resumed = false;
        } else {
            uint32_t skipped_cells = 0;
            if (row < start_seg) {
                while (t < tend && row < start_seg) {
                    int w = text_width(t) == 2 && cols > 1 ? 2 : 1;
                    if (col == cols || (w == 2 && col + 2 > cols)) {
                        row++;
                        col = 0;
                        if (row == start_seg)
                            break;
                    }
                    skipped_cells++;
                    col += w;
                    t = text_skip(t, tend);
                }
                if (row < start_seg)
                    continue;
            }

            runs_iter_init(&it, h, p);
            for (uint32_t k = skipped_cells; k > 0;)
                k -= runs_take(&it, k);
        }

        while (t < tend && row < end_seg) {
            int w = text_width(t) == 2 && cols > 1 ? 2 : 1;
            if (col == cols || (w == 2 && col + 2 > cols)) {
                int seg_idx = row - start_seg;
                struct cell *row_out = out + (size_t)seg_idx * (size_t)cols;
                if (col < cols)
                    row_out[col] = (struct cell){ ' ', WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG, CELL_WRAP_PAD, 0 };
                if (lens)
                    lens[seg_idx] = col < cols ? cols : col;
                row++;
                col = 0;
                if (row == end_seg) {
                    if (g)
                        wsap_vtcore_gstore_unpin(g);
                    dec->epoch = h->index_epoch;
                    dec->id = id;
                    dec->cols = (uint16_t)cols;
                    dec->seq = s;
                    dec->seg = (uint32_t)end_seg;
                    dec->off = (uint32_t)(t - part_text(h, p));
                    dec->col = 0;
                    runs_iter_save(&it, dec);
                    dec->valid = true;
                    return count;
                }
            }
            int seg_idx = row - start_seg;
            struct cell *row_out = out + (size_t)seg_idx * (size_t)cols;
            runs_take(&it, 1);
            uint32_t cp;
            uint16_t shape;
            t = text_cell(t, tend, g, &cp, &shape);
            put_cell(&row_out[col], cp, shape, &it.pen);
            if (w == 2)
                put_cell(&row_out[col + 1], 0, (uint16_t)((shape & ~CELL_WIDE) | CELL_TRAIL), &it.pen);
            col += w;
        }
        if (row == end_seg) {
            if (g)
                wsap_vtcore_gstore_unpin(g);
            dec->epoch = h->index_epoch;
            dec->id = id;
            dec->cols = (uint16_t)cols;
            dec->seq = s;
            dec->seg = (uint32_t)end_seg;
            dec->off = (uint32_t)(t - part_text(h, p));
            dec->col = (uint32_t)col;
            runs_iter_save(&it, dec);
            dec->valid = true;
            return count;
        }
    }
    int decoded = row - start_seg;
    if (row >= start_seg && row < end_seg) {
        if (lens)
            lens[decoded] = col;
        decoded++;
    }
    dec->valid = false;
    if (g)
        wsap_vtcore_gstore_unpin(g);
    return decoded;
}

int wsap_vtcore_hist_decode_segment(const struct hist *h, uint64_t id, int seg, int cols,
                        struct cell *out, struct gstore *g)
{
    int len = 0;
    int got = wsap_vtcore_hist_decode_segments(h, id, seg, 1, cols, out, &len, g);
    return got > 0 ? len : 0;
}

static uint64_t decode_line(const struct hist *h, uint64_t first, uint64_t end, uint32_t skip,
                            struct cell *out, uint64_t cap, struct gstore *g)
{
    uint64_t n = 0;
    if (g)
        wsap_vtcore_gstore_pin(g);
    for (uint64_t s = first; s < end; s++) {
        const struct hline *p = part(h, s);
        if (!p->text_len)
            continue;
        struct runs_iter it;
        runs_iter_init(&it, h, p);
        const uint8_t *t = part_text(h, p), *tend = t + p->text_len;
        while (skip) {
            t = text_skip(t, tend);
            runs_take(&it, 1);
            skip--;
        }
        while (t < tend) {
            uint32_t cp;
            uint16_t shape;
            runs_take(&it, 1);
            t = text_cell(t, tend, g, &cp, &shape);
            int w = (shape & CELL_WIDE) ? 2 : 1;
            if (n + w <= cap) {
                put_cell(&out[n], cp, shape, &it.pen);
                if (w == 2)
                    put_cell(&out[n + 1], 0, (uint16_t)((shape & ~CELL_WIDE) | CELL_TRAIL), &it.pen);
            }
            n += w;
        }
    }
    if (g)
        wsap_vtcore_gstore_unpin(g);
    return n;
}

int wsap_vtcore_hist_text_decode(const struct text_row *row, struct cell *out, int cap, struct gstore *g)
{
    if (cap <= 0 || row->text_len == 0)
        return 0;
    struct runs_iter it;
    runs_iter_runs(&it, &row->runs, &row->start);
    if (row->flags & HLINE_NARROW) {
        int take = row->text_len < cap ? row->text_len : cap;
        for (int x = 0; x < take;) {
            int k = (int)runs_take(&it, (uint32_t)(take - x));
            put_ascii_chunk(out + x, (const char *)row->text + x, k, it.pen.fg, it.pen.bg,
                            (uint32_t)it.pen.flags | ((uint32_t)it.pen.link << 16));
            x += k;
        }
        return take;
    }
    const uint8_t *t = row->text, *tend = row->text + row->text_len;
    int n = 0;
    while (t < tend) {
        uint32_t cp;
        uint16_t shape;
        runs_take(&it, 1);
        t = text_cell(t, tend, g, &cp, &shape);
        int w = (shape & CELL_WIDE) ? 2 : 1;
        if (n + w <= cap) {
            put_cell(&out[n], cp, shape, &it.pen);
            if (w == 2)
                put_cell(&out[n + 1], 0, (uint16_t)((shape & ~CELL_WIDE) | CELL_TRAIL), &it.pen);
        } else if (n < cap) {
            put_cell(&out[n], cp, shape, &it.pen);
        }
        n += w;
    }
    return n < cap ? n : cap;
}

int wsap_vtcore_hist_text_decode_public(const struct text_row *row, struct wsap_vtcore_cell *out, int cap)
{
    int take = row->text_len < cap ? row->text_len : cap;
    if (take <= 0)
        return 0;
    const struct hist_runs *r = &row->runs;
    if (r->len == 0 && r->count >= (uint32_t)take) {
        wsap_vtcore_put_ascii_public(out, (const char *)row->text, take,
                                     r->pen.fg, r->pen.bg, r->pen.flags);
        return take;
    }
    struct runs_iter it;
    runs_iter_runs(&it, r, &row->start);
    for (int x = 0; x < take;) {
        int k = (int)runs_take(&it, (uint32_t)(take - x));
        wsap_vtcore_put_ascii_public(out + x, (const char *)row->text + x, k,
                                     it.pen.fg, it.pen.bg, it.pen.flags);
        x += k;
    }
    return take;
}

static WSAP_VTCORE_NOINLINE bool pub_arena_grow(uint32_t **buf, uint32_t *cap, uint64_t need)
{
    if (need > WSAP_VTCORE_TEXT_CLUSTER)
        return false;
    uint32_t next_cap = wsap_vtcore_grow_cap32(32, (uint32_t)need);
    uint32_t *grown = realloc(*buf, next_cap * sizeof(*grown));
    if (!grown)
        return false;
    *buf = grown;
    *cap = next_cap;
    return true;
}

static inline void pub_store_cell(struct wsap_vtcore_cell *dst, uint32_t text,
                                  uint32_t fg, uint32_t bg, uint16_t attrs, uint8_t width)
{
#if defined(__aarch64__) && HIST_PUBLIC_CELL_LE
    uint32x4_t v = { text, fg, bg, (uint32_t)attrs | ((uint32_t)width << 16) };
    vst1q_u32((uint32_t *)(void *)dst, v);
#else
    *dst = (struct wsap_vtcore_cell){ text, fg, bg, attrs, width, 0 };
#endif
}

static inline WSAP_VTCORE_ALWAYS_INLINE int
decode_public_cluster(const uint8_t **tp, const uint8_t *tend,
                      uint32_t **arena_buf, uint32_t *arena_cap,
                      uint32_t *arena_len, uint32_t *out_text,
                      uint16_t *out_shape_attrs, bool *out_wide)
{
    const uint8_t *t = *tp;
    if (WSAP_VTCORE_EXPECT(t + 1 >= tend, 0))
        return 0;
    uint8_t k = t[1];
    t += 2;
    int cnt = k & 0x1f;
    uint32_t alen = *arena_len;
    int max_nc = cnt < WSAP_VTCORE_GRAPHEME_MAX_LEN ? cnt : WSAP_VTCORE_GRAPHEME_MAX_LEN;
    uint32_t text;

    if (WSAP_VTCORE_LIKELY(cnt > 1 && (uint64_t)alen + (uint32_t)max_nc + 1u <= *arena_cap)) {
        uint32_t *abuf = *arena_buf + alen;
        int nc = 0;
        for (int j = 0; j < cnt && t < tend; j++) {
            uint8_t b0 = t[0];
            uint32_t cp;
            if (b0 < 0x80) {
                cp = b0;
                t += 1;
            } else if (b0 < 0xE0) {
                if (WSAP_VTCORE_LIKELY(t + 2 <= tend)) {
                    cp = ((uint32_t)(b0 & 0x1fu) << 6) | (t[1] & 0x3fu);
                    t += 2;
                } else {
                    cp = 0xFFFD;
                    t = tend;
                }
            } else if (b0 < 0xF0) {
                if (WSAP_VTCORE_LIKELY(t + 3 <= tend)) {
                    cp = ((uint32_t)(b0 & 0x0fu) << 12) | ((uint32_t)(t[1] & 0x3fu) << 6) |
                         (t[2] & 0x3fu);
                    t += 3;
                } else {
                    cp = 0xFFFD;
                    t = tend;
                }
            } else {
                if (WSAP_VTCORE_LIKELY(t + 4 <= tend)) {
                    cp = ((uint32_t)(b0 & 0x07u) << 18) | ((uint32_t)(t[1] & 0x3fu) << 12) |
                         ((uint32_t)(t[2] & 0x3fu) << 6) | (t[3] & 0x3fu);
                    t += 4;
                } else {
                    cp = 0xFFFD;
                    t = tend;
                }
            }
            if (WSAP_VTCORE_LIKELY(nc < WSAP_VTCORE_GRAPHEME_MAX_LEN))
                abuf[1 + nc++] = cp;
        }
        if (WSAP_VTCORE_LIKELY(nc > 1)) {
            abuf[0] = (uint32_t)nc;
            *arena_len = alen + (uint32_t)nc + 1u;
            text = WSAP_VTCORE_TEXT_CLUSTER | alen;
        } else if (nc == 1) {
            uint32_t cp0 = abuf[1];
            text = cp0 < 0x20 ? (cp0 ? ' ' : 0) : cp0;
        } else {
            text = ' ';
        }
    } else {
        uint32_t cps[WSAP_VTCORE_GRAPHEME_MAX_LEN];
        int nc = 0;
        for (int j = 0; j < cnt && t < tend; j++) {
            uint32_t cp;
            t += get_utf8(t, tend, &cp);
            if (nc < WSAP_VTCORE_GRAPHEME_MAX_LEN)
                cps[nc++] = cp;
        }
        if (WSAP_VTCORE_LIKELY(nc > 1)) {
            uint64_t need = (uint64_t)alen + (uint32_t)nc + 1u;
            if (WSAP_VTCORE_EXPECT(need > *arena_cap, 0) &&
                !pub_arena_grow(arena_buf, arena_cap, need))
                return -1;
            uint32_t *abuf = *arena_buf + alen;
            abuf[0] = (uint32_t)nc;
            for (int j = 0; j < nc; j++)
                abuf[1 + j] = cps[j];
            *arena_len = (uint32_t)need;
            text = WSAP_VTCORE_TEXT_CLUSTER | alen;
        } else if (nc == 1) {
            text = cps[0] < 0x20 ? (cps[0] ? ' ' : 0) : cps[0];
        } else {
            text = ' ';
        }
    }
    *tp = t;
    *out_text = text;
    *out_shape_attrs = (uint16_t)(((k & 0x40) ? CELL_EMOJI : 0) | ((k & 0x20) ? CELL_TEXT : 0));
    *out_wide = (k & 0x80) != 0;
    return 1;
}

int wsap_vtcore_hist_text_decode_public_ex(const struct text_row *row,
                                           struct wsap_vtcore_cell *out, int cap,
                                           uint32_t **arena_buf, uint32_t *arena_cap,
                                           uint32_t *arena_len)
{
    if (cap <= 0 || row->text_len == 0)
        return 0;
    if (row->flags & HLINE_NARROW)
        return wsap_vtcore_hist_text_decode_public(row, out, cap);

    const struct hist_runs *r = &row->runs;
    const uint8_t *t = row->text, *tend = t + row->text_len;
    int n = 0;

    if (WSAP_VTCORE_LIKELY(r->len == 0 &&
                           (r->count == 0 ||
                            r->count >= (uint32_t)(row->cells - row->wide) ||
                            pen_attr_is_default(&r->pen)))) {
        struct pen_attr pen = r->count ? r->pen : pen_attr_default();
        uint32_t fg = pen.fg, bg = pen.bg;
        uint16_t base_attrs = pen.flags;
#if defined(__aarch64__) && HIST_PUBLIC_CELL_LE
        uint32x4_t cell_base = { 0, fg, bg, (uint32_t)base_attrs | (1u << 16) };
#endif
        while (t < tend && n < cap) {
            uint8_t b = *t;
            if (WSAP_VTCORE_LIKELY(b < 0x80)) {
                int rem = (int)(tend - t);
                int room = cap - n;
                if (rem > room) rem = room;
                if (rem == 1 || (uint8_t)(t[1] - 0x20u) >= 0x60u) {
                    uint32_t cp = b >= 0x20 ? b : (b ? ' ' : 0);
#if defined(__aarch64__) && HIST_PUBLIC_CELL_LE
                    vst1q_u32((uint32_t *)(void *)(out + n), vsetq_lane_u32(cp, cell_base, 0));
#else
                    out[n] = (struct wsap_vtcore_cell){ cp, fg, bg, base_attrs, 1, 0 };
#endif
                    t++;
                    n++;
                    continue;
                }
                int k = 0;
                while (k < rem && (uint8_t)(t[k] - 0x20u) < 0x60u)
                    k++;
                if (WSAP_VTCORE_LIKELY(k >= 4)) {
                    wsap_vtcore_put_ascii_public(out + n, (const char *)t, k, fg, bg, base_attrs);
                    t += k;
                    n += k;
                } else if (WSAP_VTCORE_LIKELY(k > 0)) {
                    for (int j = 0; j < k; j++) {
#if defined(__aarch64__) && HIST_PUBLIC_CELL_LE
                        vst1q_u32((uint32_t *)(void *)(out + n + j), vsetq_lane_u32(t[j], cell_base, 0));
#else
                        out[n + j] = (struct wsap_vtcore_cell){ t[j], fg, bg, base_attrs, 1, 0 };
#endif
                    }
                    t += k;
                    n += k;
                } else {
                    uint32_t cp = b ? ' ' : 0;
#if defined(__aarch64__) && HIST_PUBLIC_CELL_LE
                    vst1q_u32((uint32_t *)(void *)(out + n), vsetq_lane_u32(cp, cell_base, 0));
#else
                    out[n] = (struct wsap_vtcore_cell){ cp, fg, bg, base_attrs, 1, 0 };
#endif
                    n++;
                    t++;
                }
                continue;
            }
            if (b < PREFIX_WIDE) {
                uint32_t cp;
                t += get_utf8(t, tend, &cp);
#if defined(__aarch64__) && HIST_PUBLIC_CELL_LE
                vst1q_u32((uint32_t *)(void *)(out + n), vsetq_lane_u32(cp, cell_base, 0));
#else
                out[n] = (struct wsap_vtcore_cell){ cp, fg, bg, base_attrs, 1, 0 };
#endif
                n++;
                continue;
            }
            if (b != PREFIX_CLUSTER) {
                if (WSAP_VTCORE_EXPECT(t + 1 >= tend, 0))
                    break;
                uint32_t cp;
                t += 1 + get_utf8(t + 1, tend, &cp);
                if (WSAP_VTCORE_EXPECT(cp < 0x20, 0))
                    cp = cp ? ' ' : 0;
                if (b == PREFIX_TEXT) {
                    pub_store_cell(out + n, cp, fg, bg, (uint16_t)(base_attrs | CELL_TEXT), 1);
                    n++;
                } else {
                    uint16_t a = (uint16_t)(base_attrs | (b == PREFIX_EMOJI ? CELL_EMOJI : 0));
                    pub_store_cell(out + n, cp, fg, bg, a, 2);
                    if (WSAP_VTCORE_LIKELY(n + 1 < cap)) {
                        pub_store_cell(out + n + 1, 0, fg, bg, a, 0);
                        n += 2;
                    } else {
                        n = cap;
                    }
                }
                continue;
            }
            uint32_t text;
            uint16_t shape_attrs;
            bool is_wide;
            int rc = decode_public_cluster(&t, tend, arena_buf, arena_cap, arena_len,
                                           &text, &shape_attrs, &is_wide);
            if (rc <= 0)
                return rc < 0 ? -1 : n;
            uint16_t a = (uint16_t)(base_attrs | shape_attrs);
            if (is_wide) {
                pub_store_cell(out + n, text, fg, bg, a, 2);
                if (WSAP_VTCORE_LIKELY(n + 1 < cap)) {
                    pub_store_cell(out + n + 1, 0, fg, bg, a, 0);
                    n += 2;
                } else {
                    n = cap;
                }
            } else {
                pub_store_cell(out + n, text, fg, bg, a, 1);
                n++;
            }
        }
        return n;
    }

    struct runs_iter it;
    runs_iter_runs(&it, r, &row->start);
    while (t < tend && n < cap) {
        uint8_t b = *t;
        if (b < 0x80) {
            int rem = (int)(tend - t);
            int room = cap - n;
            if (rem > room) rem = room;
            int k = 0;
            while (k < rem && (uint8_t)(t[k] - 0x20u) < 0x60u)
                k++;
            if (k > 0) {
                for (int x = 0; x < k;) {
                    int take = (int)runs_take(&it, (uint32_t)(k - x));
                    wsap_vtcore_put_ascii_public(out + n, (const char *)(t + x), take,
                                                 it.pen.fg, it.pen.bg, it.pen.flags);
                    n += take;
                    x += take;
                }
                t += k;
            } else {
                runs_take(&it, 1);
                out[n++] = (struct wsap_vtcore_cell){
                    b ? ' ' : 0, it.pen.fg, it.pen.bg, it.pen.flags, 1, 0,
                };
                t++;
            }
            continue;
        }
        runs_take(&it, 1);
        uint32_t fg = it.pen.fg, bg = it.pen.bg;
        uint16_t base_attrs = it.pen.flags;
        if (b < PREFIX_WIDE) {
            uint32_t cp;
            t += get_utf8(t, tend, &cp);
            out[n++] = (struct wsap_vtcore_cell){ cp, fg, bg, base_attrs, 1, 0 };
            continue;
        }
        if (b != PREFIX_CLUSTER) {
            if (WSAP_VTCORE_EXPECT(t + 1 >= tend, 0))
                break;
            uint32_t cp;
            t += 1 + get_utf8(t + 1, tend, &cp);
            if (WSAP_VTCORE_EXPECT(cp < 0x20, 0))
                cp = cp ? ' ' : 0;
            if (b == PREFIX_TEXT) {
                out[n++] = (struct wsap_vtcore_cell){
                    cp, fg, bg, (uint16_t)(base_attrs | CELL_TEXT), 1, 0,
                };
            } else {
                uint16_t a = (uint16_t)(base_attrs | (b == PREFIX_EMOJI ? CELL_EMOJI : 0));
                out[n] = (struct wsap_vtcore_cell){ cp, fg, bg, a, 2, 0 };
                if (WSAP_VTCORE_LIKELY(n + 1 < cap)) {
                    out[n + 1] = (struct wsap_vtcore_cell){ 0, fg, bg, a, 0, 0 };
                    n += 2;
                } else {
                    n = cap;
                }
            }
            continue;
        }
        uint32_t text;
        uint16_t shape_attrs;
        bool is_wide;
        int rc = decode_public_cluster(&t, tend, arena_buf, arena_cap, arena_len,
                                       &text, &shape_attrs, &is_wide);
        if (rc <= 0)
            return rc < 0 ? -1 : n;
        uint16_t a = (uint16_t)(base_attrs | shape_attrs);
        if (is_wide) {
            out[n] = (struct wsap_vtcore_cell){ text, fg, bg, a, 2, 0 };
            if (WSAP_VTCORE_LIKELY(n + 1 < cap)) {
                out[n + 1] = (struct wsap_vtcore_cell){ 0, fg, bg, a, 0, 0 };
                n += 2;
            } else {
                n = cap;
            }
        } else {
            out[n++] = (struct wsap_vtcore_cell){ text, fg, bg, a, 1, 0 };
        }
    }
    return n;
}

static void mark_run_styles(struct runs_iter *it, uint64_t *used)
{
    struct pen_attr pen = it->pen;
    if (pen.link)
        cell_mark_style(used, pen.link);
    while (it->p < it->end) {
        uint32_t count;
        it->p = read_run(it->p, &pen, &count);
        if (pen.link)
            cell_mark_style(used, pen.link);
    }
    if (it->pending_count && it->pending_pen.link)
        cell_mark_style(used, it->pending_pen.link);
}

void wsap_vtcore_hist_text_mark_styles(const struct text_row *row, uint64_t *used)
{
    if (!(row->flags & HLINE_HAS_LINK) && !row->start.link)
        return;
    struct runs_iter it;
    runs_iter_runs(&it, &row->runs, &row->start);
    mark_run_styles(&it, used);
}

void wsap_vtcore_hist_mark_styles(const struct hist *h, uint64_t first, uint64_t end, uint64_t *used)
{
    for (uint64_t s = first; s < end; s++) {
        const struct hline *p = part(h, s);
        if (!(p->flags & HLINE_HAS_LINK))
            continue;
        struct runs_iter it;
        runs_iter_init(&it, h, p);
        mark_run_styles(&it, used);
    }
}

void wsap_vtcore_hist_drop_styles(struct hist *h, uint32_t want)
{
    uint64_t seen[(CELL_EXT_ID + 1u) / 64] = { 1 };
    h->dec.valid = false;
    for (uint64_t s = h->tail; s < h->head && want; s++) {
        struct hline *p = part(h, s);
        if (!(p->flags & HLINE_HAS_LINK) || (p->flags & HLINE_OPEN))
            continue;
        uint8_t *q = part_text(h, p) + p->text_len, *end = q + p->attr_len;
        uint16_t kept = 0;
        while (q < end) {
            uint8_t header = *q++;
            uint32_t count;
            q += get_varint(q, &count) + ((header & RUN_FG) ? 4 : 0) + ((header & RUN_BG) ? 4 : 0);
            if (header & RUN_ATTR) {
                put_u16(q, get_u16(q) & (uint16_t)~CELL_LINK);
                q += 2;
            }
            if (header & RUN_LINK) {
                uint16_t link = get_u16(q), id = link & CELL_EXT_ID;
                if (want && !(seen[id >> 6] >> (id & 63) & 1)) {
                    seen[id >> 6] |= UINT64_C(1) << (id & 63);
                    want--;
                }
                kept |= link & CELL_EXT_FLAGS;
                put_u16(q, link & CELL_EXT_FLAGS);
                q += 2;
            }
        }
        if (!kept)
            p->flags &= (uint8_t)~HLINE_HAS_LINK;
    }
}

static void drop_head_part(struct hist *h)
{
    struct hline *p = part(h, --h->head);
    if (p->off != NO_TEXT) {
        uint32_t pg = p->off >> 16;
        uint32_t start = p->off & 0xffff;
        uint32_t wbytes = (!(p->flags & HLINE_OPEN) && (p->flags & HLINE_WIDE_MAP))
                          ? ((uint32_t)p->cells + 7u) >> 3 : 0;
        uint32_t stop = start + p->text_len + ((p->flags & HLINE_OPEN) ? 0 : p->attr_len) + wbytes;
        if (pg == h->cur_page && h->page_used[pg] == stop)
            h->page_used[pg] = start;
        page_drop_ref(h, pg);
    }
    cont_trim(h);
}

int wsap_vtcore_hist_pop_line(struct hist *h, struct cell *out, int cap, struct gstore *g)
{
    if (h->lines == 0)
        return 0;
    uint64_t id = hist_end_id(h) - 1;
    uint64_t first = line_first(h, id);
    int n = out ? (int)decode_line(h, first, h->head, 0, out, cap > 0 ? (uint64_t)cap : 0, g)
                : (int)wsap_vtcore_hist_line_cells(h, id);
    if (id < h->rows_id) {
        rows_uncount(h, id);
        h->rows_id = id;
    }
    while (h->head > first)
        drop_head_part(h);
    h->lines--;
    h->index_epoch++;
    if (h->lines) {
        uint64_t last = hist_end_id(h) - 1;
        h->last_cells = wsap_vtcore_hist_line_cells(h, last);
        h->last_wide = wsap_vtcore_hist_line_wide(h, last);
        h->last_id = last;
    }
    runs_reset(&h->runs);
    h->walk_on = false;
    if (h->lines == 0 && h->head == h->tail) {
        h->all_blank = true;
        h->base_cell = 0;
        h->last_cells = h->last_wide = 0;
    }
    return n;
}

static bool reserve_reopen(struct hist *h, uint32_t len)
{
    if (len + RUN_MAX <= h->runs.cap)
        return true;
    /* A decoder can hold pointers into the open line's run buffer. */
    h->dec.valid = false;
    return runs_reserve(&h->runs, len + RUN_MAX - h->runs.len);
}

bool wsap_vtcore_hist_prepare_reflow(struct hist *h, uint64_t id, int cols, int rows)
{
    if (!h->line_limit || (!rows && id == hist_end_id(h)))
        return true;
    uint32_t len = h->runs.len;
    if (id < hist_end_id(h)) {
        uint64_t first = line_first(h, id), end = line_end(h, first);
        for (uint64_t seq = first; seq < end; seq++) {
            const struct hline *p = part(h, seq);
            if (p->attr_len > len)
                len = p->attr_len;
        }
    }
    if (rows) {
        /* Each cell can start a run. A new part resets the run buffer,
         * so even a tall reflow needs at most one page of runs. */
        uint64_t need = len + (uint64_t)rows * (cols + 3) * RUN_MAX;
        len = need > HIST_PAGE_USABLE ? HIST_PAGE_USABLE : (uint32_t)need;
        if (!h->npages && page_next(h) < 0)
            return false;
    }
    return reserve_reopen(h, len);
}

/* Keep the complete runs in their encoded form. The run at the cut becomes
 * the pending run, so appending in the same style extends it in place. */
static void reopen_runs(struct hist *h, const struct hline *p, uint32_t glyphs)
{
    struct runs_iter it;
    runs_iter_init(&it, h, p);
    struct hist_runs *r = &h->runs;
    const uint8_t *start = it.p;
    for (;;) {
        r->base = it.pen;
        r->len = start ? (uint32_t)(it.p - start) : 0;
        uint32_t take = runs_take(&it, glyphs);
        if (take == glyphs) {
            r->pen = it.pen;
            r->count = take;
            break;
        }
        glyphs -= take;
    }
    if (r->len && start != r->data)
        memcpy(r->data, start, r->len);
}

uint64_t wsap_vtcore_hist_pop_tail_cells(struct hist *h, uint64_t n, struct cell *out, struct gstore *g)
{
    if (!h->lines || !n)
        return 0;
    uint64_t id = hist_end_id(h) - 1;
    uint64_t total = wsap_vtcore_hist_line_cells(h, id);
    if (n >= total) {
        if (out)
            decode_line(h, line_first(h, id), h->head, 0, out, total, g);
        wsap_vtcore_hist_pop_line(h, NULL, 0, g);
        return total;
    }

    uint64_t seq = h->head - 1, left = n;
    uint64_t wide = wsap_vtcore_hist_line_wide(h, id);
    struct hline *p = part(h, seq);
    while (left >= p->cells) {
        left -= p->cells;
        wide -= p->wide;
        p = part(h, --seq);
    }
    uint32_t keep = p->cells - (uint32_t)left;
    uint32_t bytes = keep, kept_wide = 0;
    if (!(p->flags & HLINE_NARROW)) {
        const uint8_t *start = part_text(h, p), *text = start;
        uint32_t cells = 0;
        while (cells < keep) {
            int width = text_width(text);
            cells += width;
            kept_wide += width == 2;
            text = text_skip(text, start + p->text_len);
        }
        /* The cut may fall on a trailing cell. Keep the entire glyph. */
        n -= cells - keep;
        keep = cells;
        bytes = (uint32_t)(text - start);
    }
    if (!n || !reserve_reopen(h, p->attr_len))
        return 0;
    if (out)
        decode_line(h, seq, h->head, keep - kept_wide, out, n, g);

    if (id < h->rows_id) {
        rows_uncount(h, id);
        h->rows_id = id;
    }
    while (h->head > seq + 1)
        drop_head_part(h);
    reopen_runs(h, p, keep - kept_wide);
    uint32_t pg = p->off >> 16;
    if (pg != h->cur_page && h->cur_page < h->npages && !h->page_parts[h->cur_page])
        h->free_pages[h->nfree++] = (uint16_t)h->cur_page;
    h->cur_page = pg;
    h->page_used[pg] = (p->off & 0xffff) + bytes;
    h->last_id = id;
    h->last_cells = total - n;
    h->last_wide = wide - p->wide + kept_wide;
    p->text_len = bytes;
    p->cells = (uint16_t)keep;
    p->wide = (uint16_t)kept_wide;
    p->attr_len = 0;
    p->flags = (uint8_t)((p->flags | HLINE_OPEN) & ~HLINE_WIDE_MAP);
    if (!kept_wide)
        p->flags &= (uint8_t)~HLINE_HAS_WIDE;

    struct hline *first = part(h, line_first(h, id));
    first->wrap_rows = ROWS_UNKNOWN;
    first->flags &= (uint8_t)~HLINE_ROWS_EXACT;
    h->walk_on = false;
    h->dec.valid = false;
    h->index_epoch++;
    return n;
}

uint64_t wsap_vtcore_hist_total_cells(const struct hist *h)
{
    if (!h || h->tail == h->head || !h->ring)
        return 0;
    uint64_t total = 0;
    uint32_t mask = h->ring_mask;
    const struct hline *ring = h->ring;
    for (uint64_t s = h->tail; s < h->head; s++)
        total += ring[s & mask].cells;
    return total;
}

void wsap_vtcore_hist_set_width(struct hist *h, int cols)
{
    if (h->wrap_cols == cols)
        return;
    h->wrap_cols = (uint16_t)cols;
    h->rows_id = h->base_id;
    h->counted_rows = 0;
    h->walk_on = false;
}

/* Counts that do not fit in wrap_rows use the optional 32-bit table. */
static void rows_store_exact(struct hist *h, uint64_t id, uint64_t rows)
{
    uint64_t seq = line_first(h, id);
    struct hline *first = part(h, seq);
    if (rows >= ROWS_UNKNOWN) {
        if (!h->exact_rows) {
            h->exact_rows = calloc((size_t)h->ring_mask + 1, sizeof(*h->exact_rows));
            if (!h->exact_rows) {
                /* wrap_rows cannot hold this count. Clear the flag and the
                 * value, so no reader returns a count from the old width. */
                first->flags &= (uint8_t)~HLINE_ROWS_EXACT;
                first->wrap_rows = ROWS_UNKNOWN;
                return;
            }
        }
        h->exact_rows[seq & h->ring_mask] = (uint32_t)rows;
    }
    first->wrap_rows = row_count_byte(rows);
    first->flags |= HLINE_ROWS_EXACT;
}

#if defined(__aarch64__) && HIST_PUBLIC_CELL_LE
struct wmap_job {
    const uint8_t *wmap;
    struct hline *hp;
    uint64_t id;
    uint32_t limit;
};

static WSAP_VTCORE_NOINLINE uint64_t
flush_wmap_jobs_8(struct hist *h, const struct wmap_job jobs[8], uint32_t cols)
{
    const uint8_t *m0 = jobs[0].wmap, *m1 = jobs[1].wmap;
    const uint8_t *m2 = jobs[2].wmap, *m3 = jobs[3].wmap;
    const uint8_t *m4 = jobs[4].wmap, *m5 = jobs[5].wmap;
    const uint8_t *m6 = jobs[6].wmap, *m7 = jobs[7].wmap;

    uint32_t min_lim = jobs[0].limit;
    for (int k = 1; k < 8; k++) {
        if (jobs[k].limit < min_lim)
            min_lim = jobs[k].limit;
    }

    uint32_t c1 = cols - 1;
    uint32_t l0 = c1, l1 = c1, l2 = c1, l3 = c1;
    uint32_t l4 = c1, l5 = c1, l6 = c1, l7 = c1;
    uint32_t steps = min_lim / cols;
    uint32_t base_rows = 1u + steps;

#define WMAP_STEP_8() do { \
        uint64_t w0, w1, w2, w3, w4, w5, w6, w7; \
        memcpy(&w0, m0 + (size_t)(l0 >> 6) * 8u, 8); \
        memcpy(&w1, m1 + (size_t)(l1 >> 6) * 8u, 8); \
        memcpy(&w2, m2 + (size_t)(l2 >> 6) * 8u, 8); \
        memcpy(&w3, m3 + (size_t)(l3 >> 6) * 8u, 8); \
        l0 = (l0 + cols) - (uint32_t)((w0 >> (l0 & 63)) & 1u); \
        l1 = (l1 + cols) - (uint32_t)((w1 >> (l1 & 63)) & 1u); \
        l2 = (l2 + cols) - (uint32_t)((w2 >> (l2 & 63)) & 1u); \
        l3 = (l3 + cols) - (uint32_t)((w3 >> (l3 & 63)) & 1u); \
        memcpy(&w4, m4 + (size_t)(l4 >> 6) * 8u, 8); \
        memcpy(&w5, m5 + (size_t)(l5 >> 6) * 8u, 8); \
        memcpy(&w6, m6 + (size_t)(l6 >> 6) * 8u, 8); \
        memcpy(&w7, m7 + (size_t)(l7 >> 6) * 8u, 8); \
        l4 = (l4 + cols) - (uint32_t)((w4 >> (l4 & 63)) & 1u); \
        l5 = (l5 + cols) - (uint32_t)((w5 >> (l5 & 63)) & 1u); \
        l6 = (l6 + cols) - (uint32_t)((w6 >> (l6 & 63)) & 1u); \
        l7 = (l7 + cols) - (uint32_t)((w7 >> (l7 & 63)) & 1u); \
    } while (0)

    for (uint32_t s = 0; s < steps; s++)
        WMAP_STEP_8();

    for (;;) {
        uint32_t m01 = l0 > l1 ? l0 : l1;
        uint32_t m23 = l2 > l3 ? l2 : l3;
        uint32_t m45 = l4 > l5 ? l4 : l5;
        uint32_t m67 = l6 > l7 ? l6 : l7;
        uint32_t m03 = m01 > m23 ? m01 : m23;
        uint32_t m47 = m45 > m67 ? m45 : m67;
        if ((m03 > m47 ? m03 : m47) >= min_lim)
            break;
        WMAP_STEP_8();
        base_rows++;
    }
#undef WMAP_STEP_8

    uint32_t ls[8] = { l0, l1, l2, l3, l4, l5, l6, l7 };
    uint64_t added = 0;
    for (int k = 0; k < 8; k++) {
        uint32_t lk = ls[k], lim = jobs[k].limit, r = base_rows;
        if (WSAP_VTCORE_EXPECT(lk < lim, 0)) {
            const uint8_t *mk = jobs[k].wmap;
            do {
                uint64_t w;
                memcpy(&w, mk + (size_t)(lk >> 6) * 8u, 8);
                lk = (lk + cols) - (uint32_t)((w >> (lk & 63)) & 1u);
                r++;
            } while (lk < lim);
        }
        if (WSAP_VTCORE_LIKELY(r < ROWS_UNKNOWN)) {
            jobs[k].hp->wrap_rows = (uint8_t)r;
            jobs[k].hp->flags |= HLINE_ROWS_EXACT;
        } else {
            rows_store_exact(h, jobs[k].id, r);
        }
        added += r;
    }
    h->walk_calls += 8;
    return added;
}

static WSAP_VTCORE_NOINLINE uint64_t
flush_wmap_jobs_rem(struct hist *h, const struct wmap_job *jobs, int njobs, uint32_t cols)
{
    uint64_t added = 0;
    for (int k = 0; k < njobs; k++) {
        uint32_t r = walk_wmap_one(jobs[k].wmap, jobs[k].limit + 1u, cols);
        if (WSAP_VTCORE_LIKELY(r < ROWS_UNKNOWN)) {
            jobs[k].hp->wrap_rows = (uint8_t)r;
            jobs[k].hp->flags |= HLINE_ROWS_EXACT;
        } else {
            rows_store_exact(h, jobs[k].id, r);
        }
        added += r;
    }
    h->walk_calls += (uint64_t)njobs;
    return added;
}
#endif

void wsap_vtcore_hist_prepare_rows(struct hist *h, int cols)
{
    if (cols != h->wrap_cols)
        wsap_vtcore_hist_set_width(h, cols);
    if (h->rows_id < h->base_id) {
        h->rows_id = h->base_id;
        h->counted_rows = 0;
    }
    uint64_t stop = hist_end_id(h) - (hist_is_open(h) ? 1 : 0);
#if defined(__aarch64__) && HIST_PUBLIC_CELL_LE
    if (!h->cont_count && cols > 1 && h->rows_id + 4 <= stop) {
        struct hline *restrict ring = h->ring;
        uint32_t mask = h->ring_mask;
        uint64_t id = h->rows_id;
        uint64_t seq = h->tail + (id - h->base_id);
        uint64_t counted = h->counted_rows;
        uint32_t ucols = (uint32_t)cols;
        uint32_t half_cols = ucols >> 1;
        uint32_t recip = (uint32_t)(UINT64_C(0x100000000) / ucols + 1);
        uint32_t recip_half = half_cols > 1 ? (uint32_t)(UINT64_C(0x100000000) / half_cols + 1) : 0;
        const uint32x4_t v_u16 = vdupq_n_u32(0xFFFFu);
        const uint32x4_t v_one = vdupq_n_u32(1u);
        const uint32x4_t v_cols = vdupq_n_u32(ucols);
        const uint32x4_t v_tag_keep = vdupq_n_u32(0x00FFFFFFu);
        const uint32x4_t v_flag_exact = vdupq_n_u32((uint32_t)HLINE_ROWS_EXACT << 16);
        const uint32x4_t v_tag_one = vdupq_n_u32((1u << 24) | ((uint32_t)HLINE_ROWS_EXACT << 16));
        struct wmap_job jobs[8];
        int njobs = 0;

        while (id + 4 <= stop) {
            uint32_t idx = (uint32_t)(seq & mask);
            if (WSAP_VTCORE_EXPECT(idx + 4 > mask + 1, 0)) {
                if (njobs > 0) {
                    counted += flush_wmap_jobs_rem(h, jobs, njobs, ucols);
                    njobs = 0;
                }
                h->rows_id = id;
                h->counted_rows = counted;
                do {
                    uint64_t rows = wsap_vtcore_hist_line_estimate(h, id, cols);
                    rows_store_exact(h, id, rows);
                    counted += rows;
                    id++;
                    seq++;
                } while (id < stop && (seq & mask) != 0);
                h->rows_id = id;
                h->counted_rows = counted;
                continue;
            }
            wsap_vtcore_prefetch_stream(&ring[(seq + 16) & mask]);
            struct hline *p = ring + idx;
            uint32x4x4_t v = vld4q_u32((const uint32_t *)(const void *)p);
            uint32x4_t cw = v.val[2];
            uint32x4_t cells = vandq_u32(cw, v_u16);
            uint32x4_t wide = vshrq_n_u32(cw, 16);

            if (vmaxvq_u32(cells) <= ucols) {
                v.val[3] = vorrq_u32(vandq_u32(v.val[3], v_tag_keep), v_tag_one);
                vst4q_u32((uint32_t *)(void *)p, v);
                counted += 4;
                id += 4;
                seq += 4;
                continue;
            }

            uint32x4_t rs;
            if (vmaxvq_u32(wide) == 0) {
                uint32x4_t num = vqsubq_u32(cells, v_one);
                uint32x2_t lo = vshrn_n_u64(vmull_n_u32(vget_low_u32(num), recip), 32);
                uint32x2_t hi = vshrn_n_u64(vmull_n_u32(vget_high_u32(num), recip), 32);
                rs = vaddq_u32(vcombine_u32(lo, hi), v_one);
                if (WSAP_VTCORE_LIKELY(vmaxvq_u32(rs) < ROWS_UNKNOWN)) {
                    v.val[3] = vorrq_u32(vandq_u32(v.val[3], v_tag_keep),
                                         vorrq_u32(vshlq_n_u32(rs, 24), v_flag_exact));
                    vst4q_u32((uint32_t *)(void *)p, v);
                    counted += vaddvq_u32(rs);
                    id += 4;
                    seq += 4;
                    continue;
                }
                uint32_t lanes[4];
                vst1q_u32(lanes, rs);
                for (int j = 0; j < 4; j++) {
                    rows_store_exact(h, id + (uint64_t)j, lanes[j]);
                    counted += lanes[j];
                }
                id += 4;
                seq += 4;
                continue;
            }

            if (vminvq_u32(vceqq_u32(cells, vshlq_n_u32(wide, 1))) != 0) {
                if (half_cols == 1) {
                    rs = vmaxq_u32(wide, v_one);
                } else {
                    uint32x4_t num = vqsubq_u32(wide, v_one);
                    uint32x2_t lo = vshrn_n_u64(vmull_n_u32(vget_low_u32(num), recip_half), 32);
                    uint32x2_t hi = vshrn_n_u64(vmull_n_u32(vget_high_u32(num), recip_half), 32);
                    rs = vaddq_u32(vcombine_u32(lo, hi), v_one);
                }
                if (WSAP_VTCORE_LIKELY(vmaxvq_u32(rs) < ROWS_UNKNOWN)) {
                    v.val[3] = vorrq_u32(vandq_u32(v.val[3], v_tag_keep),
                                         vorrq_u32(vshlq_n_u32(rs, 24), v_flag_exact));
                    vst4q_u32((uint32_t *)(void *)p, v);
                    counted += vaddvq_u32(rs);
                    id += 4;
                    seq += 4;
                    continue;
                }
                uint32_t lanes[4];
                vst1q_u32(lanes, rs);
                for (int j = 0; j < 4; j++) {
                    rows_store_exact(h, id + (uint64_t)j, lanes[j]);
                    counted += lanes[j];
                }
                id += 4;
                seq += 4;
                continue;
            }

            uint32x4_t num = vqsubq_u32(cells, v_one);
            uint32x2_t lo = vshrn_n_u64(vmull_n_u32(vget_low_u32(num), recip), 32);
            uint32x2_t hi = vshrn_n_u64(vmull_n_u32(vget_high_u32(num), recip), 32);
            rs = vaddq_u32(vcombine_u32(lo, hi), v_one);
            uint32x4_t gaps = vminq_u32(wide, vsubq_u32(rs, v_one));
            uint32x4_t unambig = vcleq_u32(vaddq_u32(cells, gaps), vmulq_u32(rs, v_cols));
            if (vminvq_u32(unambig) != 0 && vmaxvq_u32(rs) < ROWS_UNKNOWN) {
                v.val[3] = vorrq_u32(vandq_u32(v.val[3], v_tag_keep),
                                     vorrq_u32(vshlq_n_u32(rs, 24), v_flag_exact));
                vst4q_u32((uint32_t *)(void *)p, v);
                counted += vaddvq_u32(rs);
                id += 4;
                seq += 4;
                continue;
            }
            if (id + 28 <= stop) {
                for (int j = 0; j < 4; j++) {
                    const struct hline *nxt = &ring[(seq + 24 + (uint64_t)j) & mask];
                    if (nxt->off != NO_TEXT) {
                        const uint8_t *wm = part_text(h, nxt) + nxt->text_len + nxt->attr_len;
                        wsap_vtcore_prefetch_stream(wm);
                        if (nxt->cells > 64)
                            wsap_vtcore_prefetch_stream(wm + ((nxt->cells - 1u) >> 3));
                    }
                }
            }
            uint32_t lanes[4], ok_lanes[4];
            vst1q_u32(lanes, rs);
            vst1q_u32(ok_lanes, unambig);
            for (int j = 0; j < 4; j++) {
                uint64_t r;
                if (ok_lanes[j]) {
                    r = lanes[j];
                } else if (p[j].cells == 2u * p[j].wide) {
                    r = rows_narrow(p[j].wide, (int)half_cols);
                } else if (WSAP_VTCORE_LIKELY((p[j].flags & HLINE_WIDE_MAP) && p[j].cells > ucols)) {
                    const uint8_t *wmap = part_text(h, &p[j]) + p[j].text_len + p[j].attr_len;
                    jobs[njobs++] = (struct wmap_job){
                        .wmap = wmap,
                        .hp = &p[j],
                        .id = id + (uint64_t)j,
                        .limit = (uint32_t)p[j].cells - 1u,
                    };
                    if (njobs == 8) {
                        counted += flush_wmap_jobs_8(h, jobs, ucols);
                        njobs = 0;
                    }
                    continue;
                } else {
                    r = line_rows_walk(h, seq + (uint64_t)j, seq + (uint64_t)j + 1, cols);
                }
                if (WSAP_VTCORE_LIKELY(r < ROWS_UNKNOWN)) {
                    p[j].wrap_rows = (uint8_t)r;
                    p[j].flags |= HLINE_ROWS_EXACT;
                } else {
                    rows_store_exact(h, id + (uint64_t)j, r);
                }
                counted += r;
            }
            id += 4;
            seq += 4;
        }
        if (njobs > 0)
            counted += flush_wmap_jobs_rem(h, jobs, njobs, ucols);
        h->rows_id = id;
        h->counted_rows = counted;
    }
#endif
    for (; h->rows_id < stop; h->rows_id++) {
        uint64_t rows = wsap_vtcore_hist_line_estimate(h, h->rows_id, cols);
        rows_store_exact(h, h->rows_id, rows);
        h->counted_rows += rows;
    }
}

uint64_t wsap_vtcore_hist_estimated_rows(const struct hist *h, int cols)
{
    if (!h || cols <= 0 || !h->lines)
        return 0;
    uint64_t total = cols == h->wrap_cols ? h->counted_rows : 0;
    uint64_t first = cols == h->wrap_cols ? h->rows_id : h->base_id;
    for (uint64_t id = first; id < hist_end_id(h); id++)
        total += wsap_vtcore_hist_line_estimate(h, id, cols);
    return total;
}

/* Test hook: the number of exact row walks since init. */
uint64_t wsap_vtcore_hist_walk_calls(const struct hist *h)
{
    return h ? h->walk_calls : 0;
}

uint64_t wsap_vtcore_hist_rows(const struct hist *h, int cols)
{
    if (!h || cols <= 0)
        return 0;
    uint64_t total = 0;
    for (uint64_t id = hist_first_id(h); id < hist_end_id(h); id++)
        total += (uint64_t)wsap_vtcore_hist_line_rows(h, id, cols);
    return total;
}

uint64_t wsap_vtcore_hist_segment_cell(const struct hist *h, uint64_t id, int seg, int cols)
{
    if (!line_valid(h, id))
        return 0;
    uint64_t base = id == h->base_cell_id ? h->base_cell : 0;
    if (seg <= 0)
        return base;
    if (!(wsap_vtcore_hist_line_flags(h, id) & (HLINE_HAS_WIDE | HLINE_HAS_CLUSTER)))
        return base + (uint64_t)seg * cols;
    uint64_t first = line_first(h, id), end = line_end(h, first), cells = 0;
    if (cols > 1 && first + 1 == end) {
        const struct hline *p = part(h, first);
        if (p->flags & HLINE_WIDE_MAP) {
            const uint8_t *wmap = part_text(h, p) + p->text_len + p->attr_len;
            uint32_t total = p->cells, pos = 0;
            for (int r = 0; r < seg; r++) {
                uint32_t next = pos + (uint32_t)cols;
                if (next >= total)
                    return base + total;
                uint32_t last = next - 1;
                pos = next - ((wmap[last >> 3] >> (last & 7)) & 1u);
            }
            return base + pos;
        }
    }
    int row = 0, col = 0;
    for (uint64_t seq = first; seq < end; seq++) {
        const struct hline *p = part(h, seq);
        if (!p->text_len)
            continue;
        const uint8_t *t = part_text(h, p), *stop = t + p->text_len;
        while (t < stop) {
            int natural = text_width(t);
            int width = cols == 1 ? 1 : natural;
            if (col == cols || col + width > cols) {
                if (++row == seg)
                    return base + cells;
                col = 0;
            }
            cells += natural;
            col += width;
            t = text_skip(t, stop);
        }
    }
    return base + cells;
}

int wsap_vtcore_hist_cell_segment(const struct hist *h, uint64_t id, uint64_t cell, int cols)
{
    if (!line_valid(h, id) || cols <= 0)
        return 0;
    uint64_t base = id == h->base_cell_id ? h->base_cell : 0;
    cell = cell > base ? cell - base : 0;
    if (!(wsap_vtcore_hist_line_flags(h, id) & (HLINE_HAS_WIDE | HLINE_HAS_CLUSTER))) {
        uint64_t cells = wsap_vtcore_hist_line_cells(h, id);
        if (cells && cell >= cells)
            cell = cells - 1;
        return (int)(cell / cols);
    }
    uint64_t first = line_first(h, id), end = line_end(h, first), cells = 0;
    if (cols > 1 && first + 1 == end) {
        const struct hline *p = part(h, first);
        if (p->flags & HLINE_WIDE_MAP) {
            const uint8_t *wmap = part_text(h, p) + p->text_len + p->attr_len;
            uint32_t total = p->cells, pos = 0;
            int row = 0;
            while (pos + (uint32_t)cols < total) {
                uint32_t next = pos + (uint32_t)cols;
                uint32_t last = next - 1;
                next -= (wmap[last >> 3] >> (last & 7)) & 1u;
                if (cell < next)
                    return row;
                pos = next;
                row++;
            }
            return row;
        }
    }
    int row = 0, col = 0;
    for (uint64_t seq = first; seq < end; seq++) {
        const struct hline *p = part(h, seq);
        if (!p->text_len)
            continue;
        const uint8_t *t = part_text(h, p), *stop = t + p->text_len;
        while (t < stop) {
            int natural = text_width(t);
            int width = cols == 1 ? 1 : natural;
            if (col == cols || col + width > cols) {
                row++;
                col = 0;
            }
            if (cells + (uint64_t)natural > cell)
                return row;
            cells += natural;
            col += width;
            t = text_skip(t, stop);
        }
    }
    return row;
}

static uint32_t history_page_limit(uint32_t lines, size_t bytes)
{
    if (!bytes) {
        bytes = (size_t)lines * 800;
        if (bytes < 8u * 1024 * 1024)
            bytes = 8u * 1024 * 1024;
    }
    size_t pages = bytes / HIST_PAGE_SIZE;
    return !pages ? 1 : pages > UINT16_MAX ? UINT16_MAX : (uint32_t)pages;
}

static bool reserve_page_tables(struct hist *h, uint32_t pages)
{
    if (pages <= h->max_pages)
        return true;
    uint8_t **data = calloc(pages, sizeof(*data));
    uint32_t *used = calloc(pages, sizeof(*used));
    uint32_t *parts = calloc(pages, sizeof(*parts));
    uint16_t *free_list = malloc(pages * sizeof(*free_list));
    void **chunks = malloc(pages * sizeof(*chunks));
    if (!data || !used || !parts || !free_list || !chunks) {
        free(data);
        free(used);
        free(parts);
        free(free_list);
        free(chunks);
        return false;
    }
    if (h->npages) {
        memcpy(data, h->pages, h->npages * sizeof(*data));
        memcpy(used, h->page_used, h->npages * sizeof(*used));
        memcpy(parts, h->page_parts, h->npages * sizeof(*parts));
        memcpy(chunks, h->page_chunks, h->nchunks * sizeof(*chunks));
    }
    if (h->nfree)
        memcpy(free_list, h->free_pages, h->nfree * sizeof(*free_list));
    free(h->pages);
    free(h->page_used);
    free(h->page_parts);
    free(h->free_pages);
    free(h->page_chunks);
    h->pages = data;
    h->page_used = used;
    h->page_parts = parts;
    h->free_pages = free_list;
    h->page_chunks = chunks;
    h->max_pages = pages;
    return true;
}

bool wsap_vtcore_hist_init(struct hist *h, int line_limit, size_t byte_cap)
{
    *h = (struct hist){ .all_blank = true };
    runs_reset(&h->runs);
    if (line_limit <= 0)
        return true;
    h->line_limit = (uint32_t)line_limit;
    if (!reserve_page_tables(h, history_page_limit(h->line_limit, byte_cap)) || !ring_fit(h, 1)) {
        wsap_vtcore_hist_free(h);
        return false;
    }
    return true;
}

void wsap_vtcore_hist_free(struct hist *h)
{
    for (uint32_t i = 0; i < h->nchunks; i++)
        wsap_vtcore_aligned_free(h->page_chunks[i]);
    free(h->page_chunks);
    free(h->pages);
    free(h->page_used);
    free(h->page_parts);
    free(h->free_pages);
    wsap_vtcore_aligned_free(h->ring);
    free(h->blocks);
    free(h->exact_rows);
    free(h->cont);
    free(h->runs.data);
    memset(h, 0, sizeof(*h));
}

/* A chunk owns consecutive pages. Keep a chunk if any retained part uses
 * one of its pages. This avoids copying or decoding the text and styles. */
static uint32_t map_retained_pages(const struct hist *h, uint64_t first, uint16_t *map)
{
    if (!h->npages)
        return 0;
    memset(map, 0xff, h->npages * sizeof(*map));
    for (uint64_t seq = first; seq < h->head; seq++) {
        const struct hline *p = part(h, seq);
        if (p->off != NO_TEXT)
            map[p->off >> 16] = 0;
    }
    uint32_t n = 0, pg = 0;
    for (uint32_t i = 0; i < h->nchunks; i++) {
        uint32_t begin = pg;
        bool keep = false;
        do {
            keep |= map[pg++] != UINT16_MAX;
        } while (pg < h->npages && (i + 1 == h->nchunks || h->pages[pg] != h->page_chunks[i + 1]));
        if (keep) {
            for (uint32_t j = begin; j < pg; j++)
                map[j] = (uint16_t)n++;
        }
    }
    return n;
}

static bool compact_history(struct hist *h, uint32_t limit, uint32_t pages)
{
    uint32_t lines = h->lines < limit ? h->lines : limit;
    uint64_t id = hist_end_id(h) - lines;
    uint64_t first = lines ? line_first(h, id) : h->head;
    uint16_t *map = h->npages ? malloc(h->npages * sizeof(*map)) : NULL;
    if (h->npages && !map)
        return false;
    uint32_t retained = map_retained_pages(h, first, map);
    struct hist next = {
        .base_id = id, .rows_id = id, .lines = lines, .line_limit = limit,
        .wrap_cols = h->wrap_cols, .all_blank = !retained, .walk_calls = h->walk_calls,
        .index_epoch = h->index_epoch + 1,
    };
    if (id == h->base_cell_id) {
        next.base_cell_id = id;
        next.base_cell = h->base_cell;
    }
    /* A single retained line can span more than the new page budget. */
    if (!reserve_page_tables(&next, retained > pages ? retained : pages) ||
        !ring_fit(&next, lines ? h->head - first : 1))
        goto failed;

    for (uint64_t seq = first; seq < h->head; seq++) {
        struct hline *dst = part(&next, next.head);
        *dst = *part(h, seq);
        dst->wrap_rows = ROWS_UNKNOWN;
        dst->flags &= (uint8_t)~HLINE_ROWS_EXACT;
        if (dst->off != NO_TEXT) {
            uint32_t pg = map[dst->off >> 16];
            dst->off = (pg << 16) | (dst->off & 0xffff);
            next.page_parts[pg]++;
            next.cur_page = pg;
        }
        if (next.head && (dst->flags & HLINE_CONT) && !cont_push(&next, next.head))
            goto failed;
        next.head++;
    }
    /* All allocations succeeded. Move ownership only now, so failure above
     * leaves the old descriptors, view and page owners intact. */
    uint32_t chunk = 0;
    for (uint32_t i = 0; i < h->npages; i++) {
        uint32_t pg = map[i];
        if (chunk < h->nchunks && h->pages[i] == h->page_chunks[chunk]) {
            if (pg != UINT16_MAX) {
                next.page_chunks[next.nchunks++] = h->page_chunks[chunk];
                h->page_chunks[chunk] = NULL;
            }
            chunk++;
        }
        if (pg == UINT16_MAX)
            continue;
        next.pages[pg] = h->pages[i];
        if (next.page_parts[pg])
            next.page_used[pg] = h->page_used[i];
        else
            next.free_pages[next.nfree++] = (uint16_t)pg;
    }
    next.npages = retained;
    if (hist_is_open(h)) {
        next.runs = h->runs;
        h->runs.data = NULL;
        next.last_id = h->last_id;
        next.last_cells = h->last_cells;
        next.last_wide = h->last_wide;
    } else {
        runs_reset(&next.runs);
    }
    wsap_vtcore_hist_free(h);
    *h = next;
    free(map);
    return true;

failed:
    wsap_vtcore_hist_free(&next);
    free(map);
    return false;
}

bool wsap_vtcore_hist_set_limit(struct hist *h, uint32_t limit)
{
    uint32_t pages = history_page_limit(limit, 0);
    if (limit < h->line_limit &&
        ((h->ring_mask + 1 > HIST_RING_MIN_CAP && limit <= (h->ring_mask + 1) / 4) ||
         pages <= h->max_pages / 4 || (h->nchunks > 1 && limit <= h->line_limit / 4)))
        return compact_history(h, limit, pages);
    if (!reserve_page_tables(h, pages))
        return false;
    h->line_limit = limit;
    evict_for(h, 0);
    return true;
}

void wsap_vtcore_hist_clear(struct hist *h)
{
    h->index_epoch++;
    uint64_t end = hist_end_id(h);
    h->tail = h->head = 0;
    h->base_id = end;
    h->base_cell = 0;
    h->last_cells = h->last_wide = 0;
    h->lines = 0;
    h->cont_count = 0;
    h->nfree = 0;
    for (uint32_t pg = 0; pg < h->npages; pg++) {
        h->page_used[pg] = 0;
        h->page_parts[pg] = 0;
        if (pg != h->cur_page)
            h->free_pages[h->nfree++] = (uint16_t)pg;
    }
    h->all_blank = true;
    h->rows_id = end;
    h->counted_rows = 0;
    h->walk_on = false;
    runs_reset(&h->runs);
}
