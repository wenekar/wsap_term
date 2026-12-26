#include "compat.h"
#include "graphics/graphics.h"
#include "screen.h"
#include "unicode/grapheme.h"
#include <stdlib.h>
#include <string.h>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

enum { CLUSTER_CACHE_BITS = 6, CLUSTER_CACHE_SIZE = 1 << CLUSTER_CACHE_BITS };

struct cluster_cache_entry {
    uint32_t handle;
    uint32_t text;
};

struct wsap_vtcore_snapshot {
    struct wsap_vtcore_view view;

    // The row store is a ring. Logical row y is physical row (top + y) % view.size.y.
    // A scroll moves top. The kept rows do not move.
    struct wsap_vtcore_cell *cells;
    uint64_t *keys;
    uint32_t *row_clusters;
    // For each physical row: the arena offset of its underline colors, or ROW_NO_UL.
    uint32_t *row_ul;
    // The selection span of each logical row.
    struct wsap_vtcore_span *selection;
    // For each logical row: the RF_LINE_SIZE bits (enum
    // wsap_vtcore_line_size) and ROW_FLAG_WRAPPED.
    uint8_t *row_size;
    uint32_t *arena;
    int top;
    uint32_t arena_len;

    uint64_t source;
    uint64_t source_gen;
    /* Synchronized output frame counter captured in this snapshot, or 0 for a
     * live view. */
    uint64_t held_frame;
    // Scratch space for changed rows, packed in logical order.
    struct wsap_vtcore_cell *stage;
    size_t cell_cap, stage_cap;
    // Per-row plan buffers, resized only when the row count grows. They
    // avoid stack pressure and a heap allocation on each update.
    void *plan_buf;
    uint64_t *plan_keys;
    uint32_t *plan_words;
    uint32_t *plan_ul;
    int *plan_c0;
    int *plan_c1;
    uint8_t *plan_sizes;
    uint32_t *spare;

    int row_cap;
    uint32_t arena_cap, arena_dead;
    uint32_t spare_cap;
    uint32_t cur_cache_gen;

    uint32_t palette[WSAP_VTCORE_PALETTE_SIZE];
    struct cluster_cache_entry cluster_cache[CLUSTER_CACHE_SIZE];
    uint32_t cluster_cache_gen[CLUSTER_CACHE_SIZE];
    bool has_selection;
    bool has_sizes;
    bool last_live;
};

struct wsap_vtcore_snapshot *wsap_vtcore_snapshot_new(void)
{
    struct wsap_vtcore_snapshot *s = calloc(1, sizeof(*s));
    if (s)
        s->view.palette = s->palette;
    return s;
}

void wsap_vtcore_snapshot_free(struct wsap_vtcore_snapshot *s)
{
    if (!s)
        return;
    wsap_vtcore_aligned_free(s->cells);
    wsap_vtcore_aligned_free(s->stage);
    free(s->keys);
    free(s->row_clusters);
    free(s->row_ul);
    free(s->selection);
    free(s->row_size);
    free(s->plan_buf);
    free(s->arena);
    free(s->spare);
    free(s);
}

static bool reserve(struct wsap_vtcore_snapshot *s, int cols, int rows)
{
    size_t cells = (size_t)cols * (size_t)rows;
    if (cells > s->cell_cap) {
        struct wsap_vtcore_cell *c = wsap_vtcore_aligned_alloc(64, cells * sizeof(*c));
        if (!c)
            return false;
        // Keep the old rows. The old view must stay valid if this update fails.
        if (s->cells)
            memcpy(c, s->cells, s->cell_cap * sizeof(*c));
        wsap_vtcore_aligned_free(s->cells);
        s->cells = c;
        s->cell_cap = cells;
    }
    if (rows > s->row_cap) {
        uint64_t *k = realloc(s->keys, (size_t)rows * sizeof(*k));
        if (k)
            s->keys = k;
        uint32_t *rc = realloc(s->row_clusters, (size_t)rows * sizeof(*rc));
        if (rc)
            s->row_clusters = rc;
        struct wsap_vtcore_span *sel = realloc(s->selection, (size_t)rows * sizeof(*sel));
        if (sel) {
            memset(sel + s->row_cap, 0, (size_t)(rows - s->row_cap) * sizeof(*sel));
            s->selection = sel;
        }
        uint32_t *ul = realloc(s->row_ul, (size_t)rows * sizeof(*ul));
        if (ul)
            s->row_ul = ul;
        uint8_t *size = realloc(s->row_size, (size_t)rows * sizeof(*size));
        if (size) {
            memset(size + s->row_cap, 0, (size_t)(rows - s->row_cap) * sizeof(*size));
            s->row_size = size;
        }
        size_t plan_bytes = (size_t)rows * (sizeof(uint64_t) + 2 * sizeof(uint32_t) +
                                            2 * sizeof(int) + sizeof(uint8_t));
        void *pb = realloc(s->plan_buf, plan_bytes);
        if (pb) {
            s->plan_buf = pb;
            s->plan_keys = pb;
            s->plan_words = (uint32_t *)(s->plan_keys + rows);
            s->plan_ul = s->plan_words + rows;
            s->plan_c0 = (int *)(s->plan_ul + rows);
            s->plan_c1 = s->plan_c0 + rows;
            s->plan_sizes = (uint8_t *)(s->plan_c1 + rows);
        }
        if (!k || !rc || !sel || !ul || !size || !pb)
            return false;
        s->row_cap = rows;
    }
    return true;
}

static inline int ring_row(int top, int y, int rows)
{
    int p = top + y;
    return p >= rows ? p - rows : p;
}

struct arena_out {
    uint32_t **buf;
    uint32_t *cap;
    struct cluster_cache_entry *cache;
    uint32_t *cache_gen;
    uint32_t gen;
    uint32_t len;
    uint32_t last_handle;
    uint32_t last_text;
};

static inline struct arena_out make_arena_out(struct wsap_vtcore_snapshot *s,
                                              uint32_t **buf, uint32_t *cap, uint32_t len)
{
    uint32_t gen = ++s->cur_cache_gen;
    if (WSAP_VTCORE_EXPECT(gen == 0, 0)) {
        memset(s->cluster_cache_gen, 0, sizeof(s->cluster_cache_gen));
        gen = s->cur_cache_gen = 1;
    }
    return (struct arena_out){
        .buf = buf,
        .cap = cap,
        .cache = s->cluster_cache,
        .cache_gen = s->cluster_cache_gen,
        .gen = gen,
        .len = len,
    };
}

static bool arena_reserve(struct arena_out *a, uint64_t need)
{
    if (need > WSAP_VTCORE_TEXT_CLUSTER)
        return false;
    if (need <= *a->cap)
        return true;
    uint32_t cap = wsap_vtcore_grow_cap32(32, (uint32_t)need);
    uint32_t *grown = realloc(*a->buf, cap * sizeof(*grown));
    if (!grown)
        return false;
    *a->buf = grown;
    *a->cap = cap;
    return true;
}

static bool arena_add(struct arena_out *a, const struct gstore *g, uint32_t handle,
                      uint32_t *text)
{
    if (WSAP_VTCORE_LIKELY(handle == a->last_handle && a->last_handle != 0)) {
        *text = a->last_text;
        return true;
    }
    uint32_t slot = (handle ^ (handle >> 6)) & (CLUSTER_CACHE_SIZE - 1);
    if (a->cache_gen[slot] == a->gen && a->cache[slot].handle == handle && handle != 0) {
        a->last_handle = handle;
        a->last_text = a->cache[slot].text;
        *text = a->last_text;
        return true;
    }

    uint32_t cps[WSAP_VTCORE_GRAPHEME_MAX_LEN];
    int n = wsap_vtcore_gstore_expand(g, handle, cps, WSAP_VTCORE_GRAPHEME_MAX_LEN);
    if (n <= 0) {
        *text = ' ';
        return true;
    }
    uint64_t need = (uint64_t)a->len + (uint32_t)n + 1;
    if (!arena_reserve(a, need))
        return false;
    uint32_t off = a->len;
    (*a->buf)[off] = (uint32_t)n;
    memcpy(&(*a->buf)[off + 1], cps, (size_t)n * sizeof(*cps));
    a->len = (uint32_t)need;
    uint32_t res = WSAP_VTCORE_TEXT_CLUSTER | off;
    a->cache_gen[slot] = a->gen;
    a->cache[slot].handle = handle;
    a->cache[slot].text = res;
    a->last_handle = handle;
    a->last_text = res;
    *text = res;
    return true;
}

#define ROW_NO_UL UINT32_MAX

/* Add the underline colors of a row to the arena: one word for each column.
 * Sets *ul_off to their arena offset when a cell has an underline color, and
 * leaves it unchanged otherwise. */
static WSAP_VTCORE_NOINLINE bool convert_underline(struct arena_out *a, const struct wsap_vtcore_styles *st,
                                                   const struct cell *src, int len, int cols, uint32_t *ul_off)
{
    uint64_t need = (uint64_t)a->len + (uint32_t)cols;
    if (!arena_reserve(a, need))
        return false;
    uint32_t *out = *a->buf + a->len;
    uint32_t any = 0;
    for (int x = 0; x < len; x++) {
        const struct style_entry *e = wsap_vtcore_style_entry(st, src[x].pad);
        out[x] = e ? e->ul : WSAP_VTCORE_COLOR_NONE;
        any |= out[x];
    }
    if (any) {
        if (len < cols)
            memset(out + len, 0, (size_t)(cols - len) * sizeof(*out));
        *ul_off = a->len;
        a->len = (uint32_t)need;
    }
    return true;
}

#if (defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__) || defined(_MSC_VER)
#define CONVERT_WORDS 1
#if defined(__x86_64__) || defined(_M_X64)
#include <emmintrin.h>
#endif
/* The private and the public cell share the text, fg, and bg words. Two
 * 64-bit moves then convert a cell. The second word holds bg, flags, and pad
 * in, and bg, attrs, width, and reserved out. */
_Static_assert(offsetof(struct cell, fg) == offsetof(struct wsap_vtcore_cell, fg) &&
               offsetof(struct cell, bg) == offsetof(struct wsap_vtcore_cell, bg) &&
               offsetof(struct cell, flags) == 12 && offsetof(struct cell, pad) == 14 &&
               offsetof(struct wsap_vtcore_cell, attrs) == 12 &&
               offsetof(struct wsap_vtcore_cell, width) == 14 &&
               offsetof(struct wsap_vtcore_cell, reserved) == 15,
               "the cell words must line up");
_Static_assert(CELL_WIDE == 1u << 7 && CELL_TRAIL == 1u << 8, "width bits moved");

static inline WSAP_VTCORE_ALWAYS_INLINE uint64_t convert_word(uint64_t in)
{
    const uint64_t fast_mask = ((uint64_t)(CELL_WIDE | CELL_TRAIL | CELL_WRAP_PAD) << 32) |
                               0xFFFF000000000000ull;
    if (WSAP_VTCORE_LIKELY((in & fast_mask) == 0))
        return in | (1ull << 48);

    // A wrap pad keeps its flag: CELL_WRAP_PAD is WSAP_VTCORE_ATTR_WRAP_PAD.
    const uint64_t keep = 0xFFFFFFFFu | ((uint64_t)(uint16_t)~(CELL_WIDE | CELL_TRAIL) << 32);
    const uint64_t ext = (uint64_t)(WSAP_VTCORE_ATTR_BLINK | WSAP_VTCORE_ATTR_CONCEAL) << 32;
    uint64_t wide = (in >> 39) & 1, trail = (in >> 40) & 1;
    uint64_t width = trail ? 0 : (1 + wide);
    return (in & keep) | ((in >> (16 + CELL_EXT_ATTR_SHIFT)) & ext) | (width << 48);
}
#else
#define CONVERT_WORDS 0
#endif

/* Map a C0 control code to a space (NUL stays 0) and a cluster handle of the
 * terminal to a cluster handle of the snapshot. */
static inline WSAP_VTCORE_ALWAYS_INLINE bool convert_text(struct arena_out *a, const struct gstore *g,
                                                          uint32_t *text)
{
    if (*text < 0x20) {
        *text = *text ? ' ' : 0;
        return true;
    }
    uint32_t handle;
    if (!arena_add(a, g, *text, &handle))
        return false;
    *text = handle;
    return true;
}

static inline WSAP_VTCORE_ALWAYS_INLINE bool convert_cell(struct arena_out *a, const struct wsap_vtcore *t,
                                                          struct wsap_vtcore_cell *dst, const struct cell *src,
                                                          uint32_t plain_span, uint64_t *ext)
{
#if CONVERT_WORDS
    /* Read the cell in one load. The row is often fresh from 16-byte
     * stores, and smaller loads of it measured slower. */
    uint64_t w[2];
    memcpy(w, src, sizeof(w));
    uint32_t text = (uint32_t)w[0];
    if (WSAP_VTCORE_EXPECT(text - 0x20 >= plain_span, 0)) {
        if (!convert_text(a, t->gstore, &text))
            return false;
        w[0] = (w[0] & ~(uint64_t)0xFFFFFFFFu) | text;
    }
    *ext |= w[1];
    w[1] = convert_word(w[1]);
    memcpy(dst, w, sizeof(w));
#else
    const struct cell *c = src;
    uint16_t f = c->flags;
    uint32_t text = c->c;
    if (WSAP_VTCORE_EXPECT(text - 0x20 >= plain_span, 0) && !convert_text(a, t->gstore, &text))
        return false;
    *ext |= (uint64_t)c->pad << 48;
    *dst = (struct wsap_vtcore_cell){
        .text = text,
        .fg = c->fg,
        .bg = c->bg,
        .attrs = (uint16_t)((f & ~(CELL_WIDE | CELL_TRAIL)) |
                            ((c->pad >> CELL_EXT_ATTR_SHIFT) &
                             (WSAP_VTCORE_ATTR_BLINK | WSAP_VTCORE_ATTR_CONCEAL))),
        .width = (f & CELL_TRAIL) ? 0 : (f & CELL_WIDE) ? 2 : 1,
    };
#endif
    return true;
}

/* Keep this inline. Out of line, the loop kept text in memory, and full
 * updates measured 20% slower. */
static inline WSAP_VTCORE_ALWAYS_INLINE bool convert_row(struct arena_out *a, const struct wsap_vtcore *t,
                                                         struct wsap_vtcore_cell *dst, const struct cell *src,
                                                         int len, int cols, uint32_t *ul_off)
{
    // One unsigned compare finds both rare cases: a control code and a cluster handle.
    const uint32_t plain_span = WSAP_VTCORE_GRAPHEME_HANDLE_BASE - 0x20;
    // The pad fields of the row, in bits 48 to 63.
    uint64_t ext = 0;
    int x = 0;

#if defined(__aarch64__) && CONVERT_WORDS
    const uint32x4_t v_0x20 = vdupq_n_u32(0x20u);
    const uint32x4_t v_span = vdupq_n_u32(plain_span);
    const uint32x4_t v_bad_w3 = vdupq_n_u32(
        (uint32_t)(CELL_WIDE | CELL_TRAIL | CELL_WRAP_PAD) | 0xFFFF0000u);
    const uint32x4_t v_width_one = vdupq_n_u32(1u << 16);

    for (; x + 4 <= len; x += 4) {
        uint32x4x4_t q = vld4q_u32((const uint32_t *)(const void *)&src[x]);
        uint32x4_t bad = vorrq_u32(vcgeq_u32(vsubq_u32(q.val[0], v_0x20), v_span),
                                   vandq_u32(q.val[3], v_bad_w3));
        if (WSAP_VTCORE_LIKELY(vmaxvq_u32(bad) == 0)) {
            q.val[3] = vorrq_u32(q.val[3], v_width_one);
            vst4q_u32((uint32_t *)(void *)&dst[x], q);
        } else {
            if (!convert_cell(a, t, &dst[x],     &src[x],     plain_span, &ext) ||
                !convert_cell(a, t, &dst[x + 1], &src[x + 1], plain_span, &ext) ||
                !convert_cell(a, t, &dst[x + 2], &src[x + 2], plain_span, &ext) ||
                !convert_cell(a, t, &dst[x + 3], &src[x + 3], plain_span, &ext))
                return false;
        }
    }
    if (x + 2 <= len) {
        const uint32x4_t width_one = {0, 0, 0, 1u << 16};
        const uint32x4_t v_bad_lane3 = {
            0, 0, 0, (uint32_t)(CELL_WIDE | CELL_TRAIL | CELL_WRAP_PAD) | 0xFFFF0000u,
        };
        uint32x4_t v0 = vld1q_u32((const uint32_t *)(const void *)&src[x]);
        uint32x4_t v1 = vld1q_u32((const uint32_t *)(const void *)&src[x + 1]);
        uint32x4_t t01 = vzip1q_u32(v0, v1);
        const uint32x4_t lo_mask = { ~0u, ~0u, 0, 0 };
        uint32x4_t bad_c = vandq_u32(vcgeq_u32(vsubq_u32(t01, v_0x20), v_span), lo_mask);
        uint32x4_t bad = vorrq_u32(bad_c, vandq_u32(vorrq_u32(v0, v1), v_bad_lane3));

        if (WSAP_VTCORE_LIKELY(vmaxvq_u32(bad) == 0)) {
            vst1q_u32((uint32_t *)(void *)&dst[x],     vorrq_u32(v0, width_one));
            vst1q_u32((uint32_t *)(void *)&dst[x + 1], vorrq_u32(v1, width_one));
        } else {
            if (!convert_cell(a, t, &dst[x],     &src[x],     plain_span, &ext) ||
                !convert_cell(a, t, &dst[x + 1], &src[x + 1], plain_span, &ext))
                return false;
        }
        x += 2;
    }
#elif (defined(__x86_64__) || defined(_M_X64)) && CONVERT_WORDS
    const __m128i width_one = _mm_setr_epi32(0, 0, 0, 1 << 16);
    const uint32_t bad_mask = (uint32_t)(CELL_WIDE | CELL_TRAIL | CELL_WRAP_PAD) | 0xFFFF0000u;

    for (; x + 4 <= len; x += 4) {
        __m128i v0 = _mm_loadu_si128((const __m128i *)(const void *)&src[x]);
        __m128i v1 = _mm_loadu_si128((const __m128i *)(const void *)&src[x + 1]);
        __m128i v2 = _mm_loadu_si128((const __m128i *)(const void *)&src[x + 2]);
        __m128i v3 = _mm_loadu_si128((const __m128i *)(const void *)&src[x + 3]);
        uint32_t c0 = (uint32_t)_mm_cvtsi128_si32(v0);
        uint32_t c1 = (uint32_t)_mm_cvtsi128_si32(v1);
        uint32_t c2 = (uint32_t)_mm_cvtsi128_si32(v2);
        uint32_t c3 = (uint32_t)_mm_cvtsi128_si32(v3);
        __m128i vor = _mm_or_si128(_mm_or_si128(v0, v1), _mm_or_si128(v2, v3));
        uint32_t dw3 = (uint32_t)_mm_cvtsi128_si32(_mm_srli_si128(vor, 12));

        if (WSAP_VTCORE_LIKELY((c0 - 0x20u < plain_span) &
                               (c1 - 0x20u < plain_span) &
                               (c2 - 0x20u < plain_span) &
                               (c3 - 0x20u < plain_span) &
                               ((dw3 & bad_mask) == 0))) {
            _mm_storeu_si128((__m128i *)(void *)&dst[x],     _mm_or_si128(v0, width_one));
            _mm_storeu_si128((__m128i *)(void *)&dst[x + 1], _mm_or_si128(v1, width_one));
            _mm_storeu_si128((__m128i *)(void *)&dst[x + 2], _mm_or_si128(v2, width_one));
            _mm_storeu_si128((__m128i *)(void *)&dst[x + 3], _mm_or_si128(v3, width_one));
        } else {
            if (!convert_cell(a, t, &dst[x],     &src[x],     plain_span, &ext) ||
                !convert_cell(a, t, &dst[x + 1], &src[x + 1], plain_span, &ext) ||
                !convert_cell(a, t, &dst[x + 2], &src[x + 2], plain_span, &ext) ||
                !convert_cell(a, t, &dst[x + 3], &src[x + 3], plain_span, &ext))
                return false;
        }
    }
    for (; x + 2 <= len; x += 2) {
        __m128i v0 = _mm_loadu_si128((const __m128i *)(const void *)&src[x]);
        __m128i v1 = _mm_loadu_si128((const __m128i *)(const void *)&src[x + 1]);
        uint32_t c0 = (uint32_t)_mm_cvtsi128_si32(v0);
        uint32_t c1 = (uint32_t)_mm_cvtsi128_si32(v1);
        __m128i vor = _mm_or_si128(v0, v1);
        uint32_t dw3 = (uint32_t)_mm_cvtsi128_si32(_mm_srli_si128(vor, 12));

        if (WSAP_VTCORE_LIKELY((c0 - 0x20u < plain_span) & (c1 - 0x20u < plain_span) & ((dw3 & bad_mask) == 0))) {
            _mm_storeu_si128((__m128i *)(void *)&dst[x],     _mm_or_si128(v0, width_one));
            _mm_storeu_si128((__m128i *)(void *)&dst[x + 1], _mm_or_si128(v1, width_one));
        } else {
            if (!convert_cell(a, t, &dst[x],     &src[x],     plain_span, &ext) ||
                !convert_cell(a, t, &dst[x + 1], &src[x + 1], plain_span, &ext))
                return false;
        }
    }
#endif

    for (; x < len; x++) {
        if (!convert_cell(a, t, &dst[x], &src[x], plain_span, &ext))
            return false;
    }
    *ul_off = ROW_NO_UL;
    if (WSAP_VTCORE_EXPECT((ext >> 48) & CELL_EXT_ID, 0))
        return convert_underline(a, t->styles, src, len, cols, ul_off);
    return true;
}

static WSAP_VTCORE_NOINLINE bool
convert_row_slow(struct arena_out *a, const struct wsap_vtcore *t,
                 struct wsap_vtcore_cell *dst, const struct cell *src,
                 int len, int cols, uint32_t *ul_off)
{
    return convert_row(a, t, dst, src, len, cols, ul_off);
}

/* Convert live screen rows directly into public cells without staging through
 * view_row_scratch. Scrolled views and complex text rows fall back to the
 * general view reader. */
static inline WSAP_VTCORE_ALWAYS_INLINE bool
convert_view_row(struct arena_out *a, const struct wsap_vtcore *t,
                 struct wsap_vtcore_cell *dst, int y, int cols, uint32_t *ul_off)
{
    if (WSAP_VTCORE_LIKELY(!t->view.anchor.active)) {
        const struct srow *srow = screen_row_at(&t->scr, y);
        if (WSAP_VTCORE_LIKELY(srow != NULL)) {
            if (WSAP_VTCORE_EXPECT(srow->flags & RF_LINE_SIZE, 0)) {
                int vis = line_visible_len(srow->cells, srow->len, cols);
                if (!convert_row_slow(a, t, dst, srow->cells, vis, cols, ul_off))
                    return false;
                if (vis < cols)
                    wsap_vtcore_fill_public_cells(dst + vis, cols - vis,
                                                  WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG);
                return true;
            }
            if (srow->kind == ROW_CELLS) {
                int len = srow->len < cols ? srow->len : cols;
                if (len == 0) {
                    wsap_vtcore_fill_public_cells(dst, cols,
                                                  WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG);
                    *ul_off = ROW_NO_UL;
                    return true;
                }
                if (!convert_row(a, t, dst, srow->cells, len, cols, ul_off))
                    return false;
                if (len < cols)
                    wsap_vtcore_fill_public_cells(dst + len, cols - len,
                                                  WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG);
                return true;
            }
            if (srow->kind == ROW_ASCII) {
                int len = srow->len < cols ? srow->len : cols;
                wsap_vtcore_put_ascii_public(dst, (const char *)srow->text.text, len,
                                             WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG, 0);
                if (len < cols)
                    wsap_vtcore_fill_public_cells(dst + len, cols - len,
                                                  WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG);
                *ul_off = ROW_NO_UL;
                return true;
            }
            const struct text_row *tr = &srow->text;
            if (!(tr->flags & HLINE_HAS_LINK) && !tr->start.link) {
                int n;
                if (WSAP_VTCORE_LIKELY(tr->flags & HLINE_NARROW)) {
                    n = wsap_vtcore_hist_text_decode_public(tr, dst, cols);
                } else {
                    n = wsap_vtcore_hist_text_decode_public_ex(tr, dst, cols,
                                                               a->buf, a->cap, &a->len);
                    if (WSAP_VTCORE_EXPECT(n < 0, 0))
                        return false;
                }
                int fill = tr->fill_to < cols ? tr->fill_to : cols;
                if (n < fill) {
                    wsap_vtcore_fill_public_cells(dst + n, fill - n, tr->fill_fg, tr->fill_bg);
                    n = fill;
                }
                if (n < cols)
                    wsap_vtcore_fill_public_cells(dst + n, cols - n,
                                                  WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG);
                *ul_off = ROW_NO_UL;
                return true;
            }
        }
    }
    return convert_row_slow(a, t, dst, wsap_vtcore_screen_view_row(t, y), cols, cols, ul_off);
}

_Static_assert(RF_LINE_DOUBLE_WIDTH >> RF_LINE_SHIFT == WSAP_VTCORE_LINE_DOUBLE_WIDTH &&
               RF_LINE_DOUBLE_TOP >> RF_LINE_SHIFT == WSAP_VTCORE_LINE_DOUBLE_TOP &&
               RF_LINE_DOUBLE_BOTTOM >> RF_LINE_SHIFT == WSAP_VTCORE_LINE_DOUBLE_BOTTOM,
               "the row flags must map to the public line sizes");

#define ROW_KEPT UINT32_MAX
#define COMPACT_WORDS 4096u

struct plan {
    const uint64_t *keys;
    // For each logical row: ROW_KEPT, or the arena words of a new row.
    uint32_t *words;
    // For each new staged row: the arena offset of its underline colors.
    uint32_t *ul;
    const int *c0, *c1;
    // For each logical row: the RF_LINE_SIZE bits and ROW_FLAG_WRAPPED.
    const uint8_t *sizes;
    int scrolled;
    uint32_t arena_len;
    int staged;
    int first_dirty;
    bool all;
    bool has_sizes;
    bool live;
    // NULL if the rows fit directly in the committed grid and arena.
    const struct wsap_vtcore_cell *converted;
};

/* Keep small buffers and allow room for the next repaint. A dense frame
 * should not determine the size of a sparse snapshot indefinitely. */
static void trim_buffers(struct wsap_vtcore_snapshot *s, size_t cells)
{
    /* Compaction fires once arena_dead > COMPACT_WORDS, which pushes arena_cap
     * to 2 * COMPACT_WORDS during steady scrolling with clusters. Keep that
     * working size so scroll updates do not oscillate through realloc/stage. */
    const uint32_t keep_cap = COMPACT_WORDS * 2u;
    if (s->spare_cap > keep_cap && s->arena_len < s->spare_cap / 4) {
        free(s->spare);
        s->spare = NULL;
        s->spare_cap = 0;
    }
    if (s->arena_cap > keep_cap && s->arena_len < s->arena_cap / 4) {
        if (!s->arena_len) {
            free(s->arena);
            s->arena = NULL;
            s->arena_cap = 0;
        } else {
            uint32_t cap = wsap_vtcore_grow_cap32(32, s->arena_len);
            if (cap < keep_cap)
                cap = keep_cap;
            uint32_t *smaller = realloc(s->arena, cap * sizeof(*smaller));
            if (smaller) {
                s->arena = smaller;
                s->arena_cap = cap;
            }
        }
    }
    if (s->stage_cap && (!s->arena_len || cells < s->stage_cap / 4)) {
        wsap_vtcore_aligned_free(s->stage);
        s->stage = NULL;
        s->stage_cap = 0;
    }
}

static WSAP_VTCORE_NOINLINE bool
stage_convert_rows(struct wsap_vtcore_snapshot *s, const struct wsap_vtcore *t,
                   struct plan *p, size_t cells, int cols, int rows, bool all)
{
    struct arena_out a = all ? make_arena_out(s, &s->spare, &s->spare_cap, 0)
                             : make_arena_out(s, &s->arena, &s->arena_cap, s->arena_len);
    struct wsap_vtcore_cell *dst = s->cells;
    if (s->view.size.y) {
        if (cells > s->stage_cap) {
            wsap_vtcore_aligned_free(s->stage);
            s->stage = wsap_vtcore_aligned_alloc(64, cells * sizeof(*s->stage));
            s->stage_cap = s->stage ? cells : 0;
        }
        if (!s->stage)
            return false;
        dst = s->stage;
    }
    p->converted = dst;
    for (int y = p->first_dirty; y < rows; y++) {
        if (p->words[y] == ROW_KEPT)
            continue;
        uint32_t before = a.len;
        if (!convert_view_row(&a, t, dst, y, cols, &p->ul[y]))
            return false;
        p->words[y] = a.len - before;
        dst += cols;
    }
    p->arena_len = a.len;
    return true;
}

static inline bool keys_eq_u64(const uint64_t *a, const uint64_t *b, int n)
{
    int i = 0;
#if defined(__aarch64__)
    for (; i + 4 <= n; i += 4) {
        uint64x2_t d0 = veorq_u64(vld1q_u64(a + i), vld1q_u64(b + i));
        uint64x2_t d1 = veorq_u64(vld1q_u64(a + i + 2), vld1q_u64(b + i + 2));
        uint64x2_t d = vorrq_u64(d0, d1);
        if ((vgetq_lane_u64(d, 0) | vgetq_lane_u64(d, 1)) != 0)
            return false;
    }
#endif
    for (; i < n; i++) {
        if (a[i] != b[i])
            return false;
    }
    return true;
}

static inline bool keys_match_ring(const uint64_t *new_keys, const uint64_t *old_keys,
                                   int check_top, int count, int rows)
{
    if (count <= 0)
        return true;
    if (check_top + count <= rows)
        return keys_eq_u64(new_keys, &old_keys[check_top], count);
    int len1 = rows - check_top;
    return keys_eq_u64(new_keys, &old_keys[check_top], len1) &&
           keys_eq_u64(new_keys + len1, &old_keys[0], count - len1);
}

/* Write the plan to the snapshot. This step cannot fail. The direct path
 * converts rows here into arena room that the plan reserved. */
static void apply(struct wsap_vtcore_snapshot *s, const struct wsap_vtcore *t, const struct plan *p)
{
    int cols = t->cols, rows = t->rows;
    int k = p->scrolled;
    if (p->all) {
        if (p->converted) {
            uint32_t *arena = s->arena, cap = s->arena_cap;
            s->arena = s->spare;
            s->arena_cap = s->spare_cap;
            s->spare = arena;
            s->spare_cap = cap;
        }
        s->arena_dead = 0;
        s->top = 0;
    } else if (k > 0) {
        // The rows that scroll off become the new bottom rows. No row moves.
        s->top = ring_row(s->top, k, rows);
    }
    s->arena_len = p->arena_len;

    bool changed = p->all;
    size_t row_bytes = (size_t)cols * sizeof(struct wsap_vtcore_cell);
    const struct wsap_vtcore_cell *converted = p->converted;
    if (converted && p->staged == rows) {
        if (converted != s->cells) {
            struct wsap_vtcore_cell *cells = s->cells;
            size_t cap = s->cell_cap;
            s->cells = s->stage;
            s->cell_cap = s->stage_cap;
            s->stage = cells;
            s->stage_cap = cap;
        }
        memcpy(s->keys, p->keys, (size_t)rows * sizeof(*s->keys));
        memcpy(s->row_clusters, p->words, (size_t)rows * sizeof(*s->row_clusters));
        memcpy(s->row_ul, p->ul, (size_t)rows * sizeof(*s->row_ul));
        s->top = 0;
        changed = true;
    } else if (p->all && !converted) {
        struct arena_out a = make_arena_out(s, &s->arena, &s->arena_cap, s->arena_len);
        struct wsap_vtcore_cell *dst = s->cells;
        for (int y = 0; y < rows; y++, dst += cols) {
            uint32_t before = a.len;
            (void)convert_view_row(&a, t, dst, y, cols, &s->row_ul[y]);
            s->row_clusters[y] = a.len - before;
            s->keys[y] = p->keys[y];
        }
        s->arena_len = a.len;
        changed = true;
    } else if (p->staged) {
        struct arena_out a = make_arena_out(s, &s->arena, &s->arena_cap, s->arena_len);
        for (int y = p->first_dirty; y < rows; y++) {
            if (p->words[y] == ROW_KEPT)
                continue;
            int phys = ring_row(s->top, y, rows);
            struct wsap_vtcore_cell *dst = s->cells + (size_t)phys * cols;
            if (!p->all)
                s->arena_dead += s->row_clusters[phys];
            if (!converted) {
                // The arena has room for the entire update.
                uint32_t before = a.len;
                (void)convert_view_row(&a, t, dst, y, cols, &s->row_ul[phys]);
                s->row_clusters[phys] = a.len - before;
            } else {
                memcpy(dst, converted, row_bytes);
                converted += cols;
                s->row_clusters[phys] = p->words[y];
                s->row_ul[phys] = p->ul[y];
            }
            s->keys[phys] = p->keys[y];
            changed = true;
        }
        if (!converted)
            s->arena_len = a.len;
    }

    if (WSAP_VTCORE_EXPECT(t->selection, 0)) {
        bool any_sel = false;
        for (int y = 0; y < rows; y++) {
            struct wsap_vtcore_span span = p->c1[y] >= p->c0[y]
                ? (struct wsap_vtcore_span){ p->c0[y], p->c1[y] + 1 }
                : (struct wsap_vtcore_span){ 0 };
            if (p->all || span.begin != s->selection[y].begin || span.end != s->selection[y].end)
                changed = true;
            s->selection[y] = span;
            if (span.end > span.begin)
                any_sel = true;
        }
        if (s->has_selection && s->view.size.y > rows)
            memset(s->selection + rows, 0, (size_t)(s->view.size.y - rows) * sizeof(*s->selection));
        s->has_selection = any_sel;
    } else if (WSAP_VTCORE_EXPECT(s->has_selection, 0)) {
        memset(s->selection, 0, (size_t)s->row_cap * sizeof(*s->selection));
        s->has_selection = false;
        changed = true;
    }

    if (WSAP_VTCORE_EXPECT(p->has_sizes, 0)) {
        for (int y = 0; y < rows; y++) {
            uint8_t size = p->sizes[y];
            if (p->all || size != s->row_size[y])
                changed = true;
            s->row_size[y] = size;
        }
        if (s->has_sizes && s->view.size.y > rows)
            memset(s->row_size + rows, 0, (size_t)(s->view.size.y - rows) * sizeof(*s->row_size));
        s->has_sizes = true;
    } else if (WSAP_VTCORE_EXPECT(s->has_sizes, 0)) {
        memset(s->row_size, 0, (size_t)s->row_cap * sizeof(*s->row_size));
        s->has_sizes = false;
        changed = true;
    }

    struct wsap_vtcore_cursor cursor = {
        .pos = { .x = t->cursor_x, .y = t->cursor_y },
        .style = t->cursor_style,
        .visible = t->cursor_visible,
        .blink = t->cursor_blink || t->cursor_blink_mode,
    };
    int view_offset = t->view.anchor.active ? wsap_vtcore_view_offset(t) : 0;
    cursor.pos.y += view_offset;
    if (cursor.pos.y >= rows)
        cursor.visible = false;
    const struct wsap_vtcore_cursor *old = &s->view.cursor;
    if (cursor.pos.x != old->pos.x || cursor.pos.y != old->pos.y ||
        cursor.style != old->style || cursor.visible != old->visible ||
        cursor.blink != old->blink ||
        s->view.scroll_offset != view_offset ||
        s->view.reverse_video != t->reverse_video)
        changed = true;
    if (s->source != t->serial || s->view.palette_version != t->palette.version) {
        memcpy(s->palette, t->palette.colors, sizeof(s->palette));
        s->view.palette_version = t->palette.version;
        changed = true;
    }

    s->source = t->serial;
    s->source_gen = t->change_gen;
    s->last_live = p->live;
    s->held_frame = 0;
    s->view.size = (struct wsap_vtcore_vector2i){ .x = cols, .y = rows };
    s->view.cursor = cursor;
    s->view.scroll_offset = view_offset;
    s->view.scrolled = k;
    s->view.reverse_video = t->reverse_video;
    if (changed || k)
        s->view.version++;
}

static WSAP_VTCORE_NOINLINE bool
wsap_vtcore_snapshot_update_inner(struct wsap_vtcore_snapshot *s, struct wsap_vtcore *t,
                                  bool live)
{
    if (!s || !t)
        return false;
    int cols = t->cols, rows = t->rows;
    bool ok = false;
    bool hide_anchor = false;
    bool resized = s->view.size.x != cols || s->view.size.y != rows;
    bool all = resized || s->source != t->serial;
    int scrolled = 0;

    if (!reserve(s, cols, rows))
        return false;
    uint64_t *new_keys = s->plan_keys;
    uint32_t *words = s->plan_words, *ul = s->plan_ul;
    int *c0 = s->plan_c0, *c1 = s->plan_c1;
    uint8_t *sizes = s->plan_sizes;
    struct plan p = {
        .keys = new_keys, .words = words, .ul = ul,
        .c0 = c0, .c1 = c1, .sizes = sizes, .live = live,
    };

    if (!t->alternate) {
        const struct hist *h = &t->hist;
        bool open = hist_is_open(h);
        uint64_t stop = hist_end_id(h) - (open ? 1u : 0u);
        if (cols != h->wrap_cols || h->rows_id < stop)
            wsap_vtcore_hist_prepare_rows(&t->hist, cols);
        if (t->view.anchor.active || t->view.indexed) {
            if (!wsap_vtcore_hist_view_sync(&t->view, &t->hist, cols))
                goto done;
        } else if (t->view.index_cols != cols || t->view.epoch != h->index_epoch ||
                   t->view.first_id != hist_first_id(h) || t->view.end_id != hist_end_id(h) ||
                   t->view.head != h->head || t->view.tail != h->tail ||
                   (open && t->view.last_cells != h->last_cells)) {
            uint64_t est = !h->lines ? 0
                : (cols == h->wrap_cols && h->rows_id == hist_end_id(h)) ? h->counted_rows
                : wsap_vtcore_hist_estimated_rows(h, cols);
            // This estimate does not build or update the row lookup arrays.
            t->view.indexed = false;
            t->view.total_rows = est;
            t->view.index_cols = cols;
            t->view.epoch = h->index_epoch;
            t->view.first_id = hist_first_id(h);
            t->view.end_id = hist_end_id(h);
            t->view.head = h->head;
            t->view.tail = h->tail;
            t->view.last_cells = !h->lines ? 0
                : open ? h->last_cells
                : !h->cont_count ? h->ring[(h->head - 1) & h->ring_mask].cells
                : wsap_vtcore_hist_line_cells(h, hist_end_id(h) - 1);
        }
    }
    // A live copy reads the screen rows as the view shows them at offset
    // zero. The anchor comes back at the end, so the view does not move.
    hide_anchor = live && t->view.anchor.active;
    if (hide_anchor)
        t->view.anchor.active = false;
    p.has_sizes = wsap_vtcore_screen_view_row_keys_ex(t, new_keys, sizes);

    // Find a scroll. Compare each new key with the old key k rows lower.
    int top = s->top;
    int fast_kept = -1;
    if (!all && rows > 1) {
        uint64_t key0 = new_keys[0];
        uint64_t old_key0 = s->keys[ring_row(top, 0, rows)];
        int cand_k = 0;
        if (key0 != old_key0) {
            uint64_t key1 = (rows > 2) ? new_keys[1] : 0;
            uint64_t old_key1 = (rows > 2) ? s->keys[ring_row(top, 1, rows)] : 0;
            if (key1 == 0 || key1 != old_key1) {
                if (key0) {
                    for (int k = 1; k < rows; k++) {
                        if (s->keys[ring_row(top, k, rows)] == key0) {
                            cand_k = k;
                            break;
                        }
                    }
                }
                if (!cand_k && rows > 2 && key1) {
                    for (int k = 1; 1 + k < rows; k++) {
                        if (s->keys[ring_row(top, 1 + k, rows)] == key1) {
                            cand_k = k;
                            break;
                        }
                    }
                }
            }
        }

        if (cand_k > 0) {
            int check_top = ring_row(top, cand_k, rows);
            int total = rows - cand_k;
            /* A line feed bumps the old bottom cursor row's version before
             * scrolling it up, so its key often differs while [0..total-2] match. */
            int probe = total;
            if (total > 1 && new_keys[total - 1] != s->keys[ring_row(top, rows - 1, rows)])
                probe = total - 1;
            if (probe > total / 2 && keys_match_ring(new_keys, s->keys, check_top, probe, rows)) {
                scrolled = cand_k;
                fast_kept = probe;
            } else {
                int threshold = total / 2;
                int matches = 0, mismatches = 0;
                for (int y = 0; y < total; y++) {
                    if (new_keys[y] == s->keys[ring_row(top, y + cand_k, rows)]) {
                        if (++matches > threshold) {
                            scrolled = cand_k;
                            break;
                        }
                    } else {
                        if (++mismatches > threshold)
                            break;
                    }
                }
            }
        }
    }

    if (!all) {
        if (fast_kept < 0 && scrolled == 0 && keys_match_ring(new_keys, s->keys, top, rows, rows))
            fast_kept = rows;
        if (fast_kept >= 0) {
            int dirty = rows - fast_kept;
            if (dirty > 0) {
                for (int y = fast_kept; y < rows; y++)
                    words[y] = 0;
                p.staged = dirty;
                p.first_dirty = fast_kept;
            }
        } else {
            int first_dirty = rows;
            for (int y = 0; y < rows; y++) {
                if (y + scrolled < rows && s->keys[ring_row(top, y + scrolled, rows)] == new_keys[y]) {
                    words[y] = ROW_KEPT;
                } else {
                    if (first_dirty == rows)
                        first_dirty = y;
                    words[y] = 0;
                    p.staged++;
                }
            }
            p.first_dirty = first_dirty;
        }
    } else {
        memset(words, 0, (size_t)rows * sizeof(uint32_t));
        p.staged = rows;
    }

    // Defer compaction until a row changes. An unchanged snapshot keeps
    // its version, handles, and scrolling state.
    if (p.staged && (p.staged == rows ||
                     (s->arena_dead > COMPACT_WORDS && s->arena_dead > s->arena_len / 2))) {
        if (p.staged != rows) {
            memset(words, 0, (size_t)rows * sizeof(*words));
            p.staged = rows;
            p.first_dirty = 0;
            scrolled = 0;
        }
        all = true;
    }
    size_t cells = (size_t)p.staged * (size_t)cols;
    uint64_t bound = 0;
    if (cells) {
        if (WSAP_VTCORE_EXPECT(t->view.anchor.active, 0)) {
            bound = (t->styles ? (uint64_t)cells : 0) +
                    (uint64_t)cells * (1 + WSAP_VTCORE_GRAPHEME_MAX_LEN);
        } else {
            uint32_t handles = wsap_vtcore_gstore_count(t->gstore);
            bool any_cell_cluster = false;
            for (int y = p.first_dirty; y < rows; y++) {
                if (words[y] == ROW_KEPT)
                    continue;
                const struct srow *srow = screen_row_at(&t->scr, y);
                if (srow->kind == ROW_ASCII)
                    continue;
                if (srow->kind == ROW_TEXT) {
                    const struct text_row *tr = &srow->text;
                    if (tr->flags & HLINE_HAS_CLUSTER)
                        bound += tr->text_len;
                    if (t->styles && ((tr->flags & HLINE_HAS_LINK) || tr->start.link))
                        bound += (uint64_t)cols;
                    continue;
                }
                if (srow->len > 0) {
                    if (t->styles)
                        bound += (uint64_t)cols;
                    if (srow->flags & RF_CLUSTER) {
                        any_cell_cluster = true;
                        if (handles > 1) {
                            int len = srow->len < cols ? srow->len : cols;
                            bound += (uint64_t)len * (1 + WSAP_VTCORE_GRAPHEME_MAX_LEN);
                        }
                    }
                }
            }
            if (any_cell_cluster && handles == 1)
                bound += 1 + WSAP_VTCORE_GRAPHEME_MAX_LEN;
        }
    }
    // The bound only tests existing capacity. Grow on actual misses while
    // converting private rows, so a failed allocation leaves the view intact.
    p.arena_len = all ? 0 : s->arena_len;
    if (WSAP_VTCORE_EXPECT(bound > s->arena_cap - p.arena_len, 0)) {
        if (!stage_convert_rows(s, t, &p, cells, cols, rows, all))
            goto done;
    }

    if (WSAP_VTCORE_EXPECT(t->selection, 0) && !wsap_vtcore_selection_view_spans(t, c0, c1))
        goto done;
    p.all = all;
    p.scrolled = scrolled;
    apply(s, t, &p);
    if (all && (s->arena_cap > COMPACT_WORDS || s->spare_cap > COMPACT_WORDS || s->stage))
        trim_buffers(s, cells);
    ok = true;

done:
    if (hide_anchor)
        t->view.anchor.active = true;
    return ok;
}

static inline bool snapshot_update_fast(struct wsap_vtcore_snapshot *s, struct wsap_vtcore *t,
                                        bool live)
{
    if (WSAP_VTCORE_LIKELY(s->source == t->serial && s->source_gen == t->change_gen &&
                           s->last_live == live && s->held_frame == 0)) {
        s->view.scrolled = 0;
        return true;
    }
    return wsap_vtcore_snapshot_update_inner(s, t, live);
}

/* Copies the held view of t along with its row keys so the next live update
 * after the synchronized frame converts only changed rows. */
static bool copy_held(struct wsap_vtcore_snapshot *s, const struct wsap_vtcore *t)
{
    const struct wsap_vtcore_snapshot *from = t->held;
    if (s->source == from->source && s->held_frame == t->sync_frame) {
        s->view.scrolled = 0;
        return true;
    }
    size_t rows = (size_t)from->view.size.y, cells = rows * (size_t)from->view.size.x;
    struct arena_out arena = make_arena_out(s, &s->arena, &s->arena_cap, 0);
    if (!reserve(s, from->view.size.x, from->view.size.y) ||
        !arena_reserve(&arena, from->arena_len))
        return false;
    memcpy(s->cells, from->cells, cells * sizeof(*s->cells));
    memcpy(s->keys, from->keys, rows * sizeof(*s->keys));
    memcpy(s->row_clusters, from->row_clusters, rows * sizeof(*s->row_clusters));
    memcpy(s->row_ul, from->row_ul, rows * sizeof(*s->row_ul));
    memcpy(s->selection, from->selection, rows * sizeof(*s->selection));
    if (s->has_selection && (size_t)s->row_cap > rows)
        memset(s->selection + rows, 0, ((size_t)s->row_cap - rows) * sizeof(*s->selection));
    memcpy(s->row_size, from->row_size, rows * sizeof(*s->row_size));
    if (s->has_sizes && (size_t)s->row_cap > rows)
        memset(s->row_size + rows, 0, ((size_t)s->row_cap - rows) * sizeof(*s->row_size));
    memcpy(s->palette, from->palette, sizeof(s->palette));
    if (from->arena_len)
        memcpy(s->arena, from->arena, from->arena_len * sizeof(*s->arena));
    s->arena_len = from->arena_len;
    s->arena_dead = from->arena_dead;
    s->top = from->top;
    s->has_selection = from->has_selection;
    s->has_sizes = from->has_sizes;
    uint64_t version = s->view.version + 1;
    s->view = from->view;
    s->view.palette = s->palette;
    s->view.version = version;
    s->view.scrolled = 0;
    s->source = from->source;
    s->source_gen = 0;
    s->last_live = false;
    s->held_frame = t->sync_frame;
    return true;
}

void wsap_vtcore_sync_begin(struct wsap_vtcore *t)
{
    if (t->synchronized_output)
        return;
    if (!t->held)
        t->held = wsap_vtcore_snapshot_new();
    if (!t->held || !wsap_vtcore_snapshot_update_inner(t->held, t, false))
        return;
    t->synchronized_output = true;
    t->sync_frame++;
    wsap_vtcore_graphics_hold(t);
}

void wsap_vtcore_sync_end(struct wsap_vtcore *t)
{
    if (!t)
        return;
    wsap_vtcore_write_begin(t);
    t->synchronized_output = false;
    wsap_vtcore_write_end(t);
}

uint64_t wsap_vtcore_sync_frame(const struct wsap_vtcore *t)
{
    if (!t)
        return 0;
    wsap_vtcore_lock_acquire((struct wsap_vtcore *)t);
    uint64_t frame = t->synchronized_output ? t->sync_frame : 0;
    wsap_vtcore_lock_release((struct wsap_vtcore *)t);
    return frame;
}

bool wsap_vtcore_snapshot_update(struct wsap_vtcore_snapshot *s, struct wsap_vtcore *t)
{
    if (!s || !t)
        return false;
    wsap_vtcore_lock_acquire(t);
    bool ok = snapshot_update_fast(s, t, false);
    wsap_vtcore_lock_release(t);
    return ok;
}

bool wsap_vtcore_snapshot_update_frame(struct wsap_vtcore_snapshot *s, struct wsap_vtcore *t)
{
    if (!s || !t)
        return false;
    wsap_vtcore_lock_acquire(t);
    bool ok = t->synchronized_output ? copy_held(s, t) : snapshot_update_fast(s, t, false);
    wsap_vtcore_lock_release(t);
    return ok;
}

bool wsap_vtcore_snapshot_update_live(struct wsap_vtcore_snapshot *s, struct wsap_vtcore *t)
{
    if (!s || !t)
        return false;
    wsap_vtcore_lock_acquire(t);
    bool ok = snapshot_update_fast(s, t, true);
    wsap_vtcore_lock_release(t);
    return ok;
}

const struct wsap_vtcore_view *wsap_vtcore_snapshot_view(const struct wsap_vtcore_snapshot *s)
{
    return s ? &s->view : NULL;
}

const struct wsap_vtcore_cell *wsap_vtcore_snapshot_row(const struct wsap_vtcore_snapshot *s, int y)
{
    if (!s || y < 0 || y >= s->view.size.y)
        return NULL;
    return s->cells + (size_t)ring_row(s->top, y, s->view.size.y) * s->view.size.x;
}

uint64_t wsap_vtcore_snapshot_row_key(const struct wsap_vtcore_snapshot *s, int y)
{
    if (!s || y < 0 || y >= s->view.size.y)
        return 0;
    return s->keys[ring_row(s->top, y, s->view.size.y)];
}

enum wsap_vtcore_line_size wsap_vtcore_snapshot_row_size(const struct wsap_vtcore_snapshot *s, int y)
{
    if (!s || y < 0 || y >= s->view.size.y)
        return WSAP_VTCORE_LINE_SINGLE;
    return (enum wsap_vtcore_line_size)((s->row_size[y] & RF_LINE_SIZE) >> RF_LINE_SHIFT);
}

bool wsap_vtcore_snapshot_row_wrapped(const struct wsap_vtcore_snapshot *s, int y)
{
    if (!s || y < 0 || y >= s->view.size.y)
        return false;
    return (s->row_size[y] & ROW_FLAG_WRAPPED) != 0;
}

const wsap_vtcore_color *wsap_vtcore_snapshot_row_underline_colors(const struct wsap_vtcore_snapshot *s, int y)
{
    if (!s || y < 0 || y >= s->view.size.y)
        return NULL;
    uint32_t off = s->row_ul[ring_row(s->top, y, s->view.size.y)];
    if (off == ROW_NO_UL || off > s->arena_len || s->arena_len - off < (uint32_t)s->view.size.x)
        return NULL;
    return s->arena + off;
}

struct wsap_vtcore_span wsap_vtcore_snapshot_row_selection(const struct wsap_vtcore_snapshot *s, int y)
{
    if (!s || y < 0 || y >= s->view.size.y)
        return (struct wsap_vtcore_span){ 0 };
    return s->selection[y];
}

struct wsap_vtcore_snapshot_rows wsap_vtcore_snapshot_rows(const struct wsap_vtcore_snapshot *s)
{
    if (!s)
        return (struct wsap_vtcore_snapshot_rows){ 0 };
    return (struct wsap_vtcore_snapshot_rows){ .cells = s->cells, .keys = s->keys, .top = s->top };
}

const struct wsap_vtcore_span *wsap_vtcore_snapshot_selections(const struct wsap_vtcore_snapshot *s)
{
    return s ? s->selection : NULL;
}

int wsap_vtcore_snapshot_cluster(const struct wsap_vtcore_snapshot *s, uint32_t text, uint32_t *cps, int cap)
{
    if (!s)
        return 0;
    if (!(text & WSAP_VTCORE_TEXT_CLUSTER)) {
        if (cps && cap > 0)
            cps[0] = text;
        return 1;
    }
    uint32_t off = text & ~WSAP_VTCORE_TEXT_CLUSTER;
    if (off >= s->arena_len)
        return 0;
    uint32_t n = s->arena[off];
    if (n > WSAP_VTCORE_GRAPHEME_MAX_LEN || n > s->arena_len - off - 1)
        return 0;
    int copy = (int)n < cap ? (int)n : cap;
    if (cps && copy > 0)
        memcpy(cps, &s->arena[off + 1], (size_t)copy * sizeof(*cps));
    return (int)n;
}

const uint32_t *wsap_vtcore_snapshot_cluster_direct(const struct wsap_vtcore_snapshot *s, uint32_t text, int *out_len)
{
    if (!s || !(text & WSAP_VTCORE_TEXT_CLUSTER)) {
        if (out_len)
            *out_len = 0;
        return NULL;
    }
    uint32_t off = text & ~WSAP_VTCORE_TEXT_CLUSTER;
    if (off >= s->arena_len) {
        if (out_len)
            *out_len = 0;
        return NULL;
    }
    uint32_t n = s->arena[off];
    if (n > WSAP_VTCORE_GRAPHEME_MAX_LEN || n > s->arena_len - off - 1) {
        if (out_len)
            *out_len = 0;
        return NULL;
    }
    if (out_len)
        *out_len = (int)n;
    return &s->arena[off + 1];
}
