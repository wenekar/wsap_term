#ifndef WSAP_TERM_HIST_H
#define WSAP_TERM_HIST_H

#include "cell.h"
#include "gstore.h"
#include "compat.h"
#include "pen.h"
#include "simd.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define HIST_PAGE_SIZE 65536
#define HIST_PAGE_SLACK 64
#define HIST_PAGE_USABLE (HIST_PAGE_SIZE - HIST_PAGE_SLACK)
#define HIST_MAX_PART_CELLS 65535
#define HIST_RING_MIN_CAP 256

enum hline_flags {
    HLINE_NARROW      = 1 << 0,
    HLINE_HAS_WIDE    = 1 << 1,
    HLINE_HAS_CLUSTER = 1 << 2,
    HLINE_HAS_LINK    = 1 << 3,
    HLINE_CONT        = 1 << 4,
    HLINE_OPEN        = 1 << 5,
    HLINE_ROWS_EXACT  = 1 << 6,
    HLINE_WIDE_MAP    = 1 << 7,
};

struct hline {
    uint32_t off;
    uint32_t text_len;
    uint16_t cells;
    uint16_t wide;
    uint16_t attr_len;
    uint8_t flags;
    uint8_t wrap_rows;
};

_Static_assert(sizeof(struct hline) == 16, "struct hline must stay 16 bytes");

struct hist_runs {
    uint8_t *data;
    uint32_t len, cap;
    uint32_t count;
    struct pen_attr base;
    struct pen_attr pen;
};

struct hist_block {
    uint64_t seq, epoch;
    uint32_t page, refs, rows;
    uint16_t cols;
};

struct hist_ascii_line {
    const char *ptr;
    uint16_t len;
    uint8_t wrapped;
};

struct hist_utf8_line {
    uint32_t off;
    uint16_t text_len;
    uint16_t cells;
    uint16_t wide;
    uint8_t flags;
    uint8_t pad;
};

struct text_row {
    uint8_t *text;
    uint8_t *storage;
    uint16_t text_len;
    uint16_t cells;
    uint16_t wide;
    uint16_t fill_to;
    struct pen_attr start;
    uint32_t fill_fg;
    uint32_t fill_bg;
    uint8_t flags;
    struct hist_runs runs;
};

_Static_assert(sizeof(struct text_row) == 96, "struct text_row must stay 96 bytes");
_Static_assert(offsetof(struct text_row, start) + 16 <= offsetof(struct text_row, runs),
               "the 16-byte SIMD store at start must stay before runs");

#define TEXT_ROW_BYTES(cols) ((size_t)(cols) * 4 + 16)
#define TEXT_ROW_RUNS(cols) (((size_t)(cols) + 2) * 22)

void wsap_vtcore_hist_runs_emit_slow(struct hist_runs *r);

static inline void hist_runs_switch(struct hist_runs *r, struct text_pen pen)
{
    if (r->count) {
        uint32_t psl = pen_sl(&r->pen);
        if (WSAP_VTCORE_EXPECT(r->count < 0x80 && r->pen.link == r->base.link, 1)) {
            uint8_t *p = r->data + r->len;
            uint32_t dfg = r->pen.fg != r->base.fg;
            uint32_t dbg = r->pen.bg != r->base.bg;
            uint32_t dattr = r->pen.flags != r->base.flags;
            p[0] = (uint8_t)(dfg | (dbg << 1) | (dattr << 2));
            p[1] = (uint8_t)r->count;
            p += 2;
            memcpy(p, &r->pen.fg, 4);
            p += dfg * 4;
            memcpy(p, &r->pen.bg, 4);
            p += dbg * 4;
            memcpy(p, &r->pen.flags, 2);
            r->len = (uint32_t)(p + dattr * 2 - r->data);
        } else {
            wsap_vtcore_hist_runs_emit_slow(r);
        }
        pen_set(&r->base, r->pen.fg, r->pen.bg, psl);
    }
    pen_set_text(&r->pen, pen);
    r->count = 0;
}

static inline void hist_runs_add_pen(struct hist_runs *r, struct text_pen pen,
                                     uint32_t n)
{
    if (pen.fg != r->pen.fg || pen.bg != r->pen.bg || pen.sl != pen_sl(&r->pen))
        hist_runs_switch(r, pen);
    r->count += n;
}

static inline void hist_runs_add(struct hist_runs *r, const struct pen_attr *pen, uint32_t n)
{
    hist_runs_add_pen(r, text_pen_from_attr(pen), n);
}

static inline void text_row_start(struct text_row *row, const struct pen_attr *start)
{
    if (row->storage) row->text = row->storage;
    struct text_pen pen = text_pen_from_attr(start);
    row->text_len = 0;
    row->cells = 0;
    row->wide = 0;
    row->fill_to = 0;
    row->flags = HLINE_NARROW;
    pen_set_text(&row->start, pen);
    row->runs.len = 0;
    row->runs.count = 0;
    pen_set_text(&row->runs.base, pen);
    pen_set_text(&row->runs.pen, pen);
}

static inline void text_row_unshare(struct text_row *row)
{
    if (row->storage && row->text != row->storage) {
        if (row->text_len)
            memcpy(row->storage, row->text, row->text_len);
        row->text = row->storage;
    }
}

#if (defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__) || defined(_MSC_VER)
#define HIST_PUBLIC_CELL_LE 1
#else
#define HIST_PUBLIC_CELL_LE 0
#endif

static inline void wsap_vtcore_fill_public_cells(struct wsap_vtcore_cell *restrict dst, int count,
                                                 uint32_t fg, uint32_t bg)
{
    if (count <= 0)
        return;
#if defined(__aarch64__) && HIST_PUBLIC_CELL_LE
    uint32x4_t blank = { ' ', fg, bg, 1u << 16 };
    uint32x4x4_t b4 = {{ blank, blank, blank, blank }};
    int c = 0;
    for (; c + 8 <= count; c += 8) {
        vst1q_u32_x4((uint32_t *)(void *)(dst + c), b4);
        vst1q_u32_x4((uint32_t *)(void *)(dst + c + 4), b4);
    }
    for (; c + 4 <= count; c += 4)
        vst1q_u32_x4((uint32_t *)(void *)(dst + c), b4);
    for (; c < count; c++)
        vst1q_u32((uint32_t *)(void *)(dst + c), blank);
    return;
#elif (defined(__x86_64__) || defined(_M_X64)) && HIST_PUBLIC_CELL_LE
    __m128i blank = _mm_setr_epi32(' ', (int)fg, (int)bg, 1 << 16);
    int c = 0;
    for (; c + 4 <= count; c += 4) {
        _mm_storeu_si128((__m128i *)(void *)(dst + c), blank);
        _mm_storeu_si128((__m128i *)(void *)(dst + c + 1), blank);
        _mm_storeu_si128((__m128i *)(void *)(dst + c + 2), blank);
        _mm_storeu_si128((__m128i *)(void *)(dst + c + 3), blank);
    }
    for (; c < count; c++)
        _mm_storeu_si128((__m128i *)(void *)(dst + c), blank);
    return;
#else
    struct wsap_vtcore_cell fill = {
        .text = ' ', .fg = fg, .bg = bg, .attrs = 0, .width = 1, .reserved = 0,
    };
    for (int c = 0; c < count; c++)
        dst[c] = fill;
#endif
}

#if defined(__aarch64__) && HIST_PUBLIC_CELL_LE
static inline void hist_store_pub_quad_neon(struct wsap_vtcore_cell *dst, uint32x4_t cps,
                                            uint32x4_t fg, uint32x4_t bg_flags)
{
    uint64x2_t lo = vreinterpretq_u64_u32(vzip1q_u32(cps, fg));
    uint64x2_t hi = vreinterpretq_u64_u32(vzip2q_u32(cps, fg));
    uint64x2_t tail = vreinterpretq_u64_u32(bg_flags);
    uint32x4x4_t cells = {{
        vreinterpretq_u32_u64(vzip1q_u64(lo, tail)),
        vreinterpretq_u32_u64(vzip2q_u64(lo, tail)),
        vreinterpretq_u32_u64(vzip1q_u64(hi, tail)),
        vreinterpretq_u32_u64(vzip2q_u64(hi, tail)),
    }};
    vst1q_u32_x4((uint32_t *)(void *)dst, cells);
}

static inline void hist_store_pub_oct_neon(struct wsap_vtcore_cell *dst, uint16x8_t cps,
                                           uint32x4_t fg, uint32x4_t bg_flags)
{
    hist_store_pub_quad_neon(dst, vmovl_u16(vget_low_u16(cps)), fg, bg_flags);
    hist_store_pub_quad_neon(dst + 4, vmovl_u16(vget_high_u16(cps)), fg, bg_flags);
}

static inline void hist_put_pub_quad_neon(struct wsap_vtcore_cell *dst, const char *src,
                                          uint32x4_t fg, uint32x4_t bg_flags)
{
    uint32_t bytes;
    memcpy(&bytes, src, sizeof(bytes));
    uint16x4_t cps = vget_low_u16(vmovl_u8(vreinterpret_u8_u32(vdup_n_u32(bytes))));
    hist_store_pub_quad_neon(dst, vmovl_u16(cps), fg, bg_flags);
}
#endif

static inline WSAP_VTCORE_ALWAYS_INLINE void
wsap_vtcore_put_ascii_public(struct wsap_vtcore_cell *restrict dst, const char *restrict src, int n,
                             uint32_t fg, uint32_t bg, uint16_t attrs)
{
    int k = 0;
#if defined(__aarch64__) && HIST_PUBLIC_CELL_LE
    uint32_t w3 = (uint32_t)attrs | (1u << 16);
    uint32x4_t fg4 = vdupq_n_u32(fg);
    uint32x4_t bg_flags = vcombine_u32(vcreate_u32(((uint64_t)w3 << 32) | bg),
                                       vcreate_u32(((uint64_t)w3 << 32) | bg));
    if (n >= 16) {
        for (; k + 16 <= n; k += 16) {
            uint8x16_t bytes = vld1q_u8((const uint8_t *)src + k);
            hist_store_pub_oct_neon(dst + k, vmovl_u8(vget_low_u8(bytes)), fg4, bg_flags);
            hist_store_pub_oct_neon(dst + k + 8, vmovl_u8(vget_high_u8(bytes)), fg4, bg_flags);
        }
        if (k + 8 <= n) {
            hist_store_pub_oct_neon(dst + k, vmovl_u8(vld1_u8((const uint8_t *)src + k)), fg4,
                                    bg_flags);
            k += 8;
        }
    } else if (n >= 8) {
        hist_store_pub_oct_neon(dst + k, vmovl_u8(vld1_u8((const uint8_t *)src + k)), fg4,
                                bg_flags);
        k += 8;
    }
    if (k + 4 <= n) {
        hist_put_pub_quad_neon(dst + k, src + k, fg4, bg_flags);
        k += 4;
    }
    if (k < n && n >= 4) {
        hist_put_pub_quad_neon(dst + n - 4, src + n - 4, fg4, bg_flags);
        k = n;
    }
#elif (defined(__x86_64__) || defined(_M_X64)) && HIST_PUBLIC_CELL_LE
    uint32_t w3 = (uint32_t)attrs | (1u << 16);
    const __m128i zero = _mm_setzero_si128();
    const __m128i fg4 = _mm_set1_epi32((int)fg);
    const __m128i bg_flags = _mm_setr_epi32((int)bg, (int)w3, (int)bg, (int)w3);
    for (; k + 8 <= n; k += 8) {
        __m128i cp16 = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(const void *)(src + k)), zero);
        __m128i lo = _mm_unpacklo_epi16(cp16, zero);
        __m128i hi = _mm_unpackhi_epi16(cp16, zero);
        __m128i c01 = _mm_unpacklo_epi32(lo, fg4), c23 = _mm_unpackhi_epi32(lo, fg4);
        _mm_storeu_si128((__m128i *)(void *)(dst + k + 0), _mm_unpacklo_epi64(c01, bg_flags));
        _mm_storeu_si128((__m128i *)(void *)(dst + k + 1), _mm_unpackhi_epi64(c01, bg_flags));
        _mm_storeu_si128((__m128i *)(void *)(dst + k + 2), _mm_unpacklo_epi64(c23, bg_flags));
        _mm_storeu_si128((__m128i *)(void *)(dst + k + 3), _mm_unpackhi_epi64(c23, bg_flags));
        __m128i c45 = _mm_unpacklo_epi32(hi, fg4), c67 = _mm_unpackhi_epi32(hi, fg4);
        _mm_storeu_si128((__m128i *)(void *)(dst + k + 4), _mm_unpacklo_epi64(c45, bg_flags));
        _mm_storeu_si128((__m128i *)(void *)(dst + k + 5), _mm_unpackhi_epi64(c45, bg_flags));
        _mm_storeu_si128((__m128i *)(void *)(dst + k + 6), _mm_unpacklo_epi64(c67, bg_flags));
        _mm_storeu_si128((__m128i *)(void *)(dst + k + 7), _mm_unpackhi_epi64(c67, bg_flags));
    }
#endif
    for (; k < n; k++) {
        dst[k] = (struct wsap_vtcore_cell){
            .text = (unsigned char)src[k],
            .fg = fg,
            .bg = bg,
            .attrs = attrs,
            .width = 1,
            .reserved = 0,
        };
    }
}

int wsap_vtcore_hist_text_decode(const struct text_row *row, struct cell *out, int cap, struct gstore *g);
/* Decodes a narrow non-link compressed screen row directly into public cells. */
int wsap_vtcore_hist_text_decode_public(const struct text_row *row, struct wsap_vtcore_cell *out, int cap);
/* Decodes any non-link compressed screen row directly into public cells,
 * appending multi-codepoint clusters to the snapshot arena. Returns the number
 * of columns written, or -1 on arena allocation failure. */
int wsap_vtcore_hist_text_decode_public_ex(const struct text_row *row,
                                           struct wsap_vtcore_cell *out, int cap,
                                           uint32_t **arena_buf, uint32_t *arena_cap,
                                           uint32_t *arena_len);
/* Marks every style used in a compressed screen row. */
void wsap_vtcore_hist_text_mark_styles(const struct text_row *row, uint64_t *used);

struct hist_dec_cache {
    const uint8_t *p, *end;
    struct pen_attr pending_pen;
    struct pen_attr pen;
    uint64_t epoch;
    uint64_t id;
    uint64_t seq;
    uint32_t seg;
    uint32_t off;
    uint32_t col;
    uint32_t pending_count;
    uint32_t left;
    uint16_t cols;
    bool pending;
    bool valid;
};

struct hist {
    struct hline *ring;
    struct hist_block *blocks;
    uint64_t tail, head;
    uint64_t base_id;
    uint64_t index_epoch;
    uint32_t ring_mask;
    uint32_t lines;
    uint32_t line_limit;
    uint16_t wrap_cols;
    bool all_blank;
    bool walk_on;

    uint64_t *cont;
    uint8_t **pages;
    uint32_t *page_used;
    uint32_t *page_parts;
    uint16_t *free_pages;
    uint32_t *exact_rows;
    void **page_chunks;

    uint64_t rows_id;
    uint64_t counted_rows;
    /* Exact row walks since init. The tests read this count to prove that a
     * width change walks each wide line once and that a frame at a fixed
     * size walks none. */
    uint64_t walk_calls;
    uint64_t walk_seq;
    uint64_t base_cell_id, base_cell;
    uint64_t last_id, last_cells, last_wide;

    uint32_t cont_first, cont_count, cont_mask;
    uint32_t npages, max_pages, nfree, cur_page;
    uint32_t nchunks;
    uint32_t walk_off, walk_col, walk_rows;

    struct hist_runs runs;
    struct hist_dec_cache dec;
};

static inline uint32_t rows_narrow(uint64_t cells, int cols)
{
    return cells <= (uint64_t)cols ? 1 :
        (uint32_t)((cells + (uint64_t)cols - 1) / (uint64_t)cols);
}

bool wsap_vtcore_hist_init(struct hist *h, int line_limit, size_t byte_cap);
void wsap_vtcore_hist_free(struct hist *h);
void wsap_vtcore_hist_clear(struct hist *h);
/* Changes a positive limit, keeping the newest lines and their IDs.
 * Returns false without changing the history if allocation fails. */
bool wsap_vtcore_hist_set_limit(struct hist *h, uint32_t limit);

void wsap_vtcore_hist_push_row(struct hist *h, const struct cell *cells, int len, bool wrapped,
                   const struct gstore *g);
void wsap_vtcore_hist_push_ascii(struct hist *h, const char *bytes, int n,
                     const struct pen_attr *pen, bool wrapped);
void wsap_vtcore_hist_push_ascii_lines(struct hist *h, const struct hist_ascii_line *lines,
                           int count, const struct pen_attr *pen);
/* Push complete lines. ends holds count + 1 offsets. Line j is the text at
 * bytes + ends[j] without the term bytes that end at ends[j + 1]: 1 for LF,
 * 2 for CRLF.
 */
void wsap_vtcore_hist_push_ascii_lf(struct hist *h, const char *bytes, const uint16_t *ends, int count,
                                    int term);
/* Push complete single-row default-pen UTF-8 lines pre-encoded in data. */
void wsap_vtcore_hist_push_utf8_lines(struct hist *h, const uint8_t *data,
                                      const struct hist_utf8_line *lines, int count, int cols);
/* Push complete single-row default-pen text_row pointers as one batch. */
void wsap_vtcore_hist_push_text_batch(struct hist *h, const struct text_row *const *rows,
                                      int count, int cols);
void wsap_vtcore_hist_push_text(struct hist *h, const struct text_row *row, bool wrapped);
void wsap_vtcore_hist_push_blank(struct hist *h, size_t n);
void wsap_vtcore_hist_close_open_line(struct hist *h);

int wsap_vtcore_hist_pop_line(struct hist *h, struct cell *out, int cap, struct gstore *g);
/* Reserves the run buffer for shortening line id and pushing rows at
 * width cols. Pass hist_end_id(h) when no line will be shortened. */
bool wsap_vtcore_hist_prepare_reflow(struct hist *h, uint64_t id, int cols, int rows);
/* Removes up to n natural cells from the last line and leaves any prefix
 * open. Returns the number removed, skipping a wide glyph that would split.
 * If out is present, it must hold n cells. */
uint64_t wsap_vtcore_hist_pop_tail_cells(struct hist *h, uint64_t n, struct cell *out, struct gstore *g);

static inline uint64_t hist_first_id(const struct hist *h)
{
    return h->base_id;
}

static inline uint64_t hist_end_id(const struct hist *h)
{
    return h->base_id + h->lines;
}

static inline bool hist_is_open(const struct hist *h)
{
    return h->head != h->tail && (h->ring[(h->head - 1) & h->ring_mask].flags & HLINE_OPEN);
}

uint64_t wsap_vtcore_hist_line_cells(const struct hist *h, uint64_t id);
uint64_t wsap_vtcore_hist_line_wide(const struct hist *h, uint64_t id);
uint8_t wsap_vtcore_hist_line_flags(const struct hist *h, uint64_t id);
int wsap_vtcore_hist_line_rows(const struct hist *h, uint64_t id, int cols);
int wsap_vtcore_hist_decode_segment(const struct hist *h, uint64_t id, int seg, int cols,
                        struct cell *out, struct gstore *g);
int wsap_vtcore_hist_decode_segments(const struct hist *h, uint64_t id, int start_seg, int count, int cols,
                         struct cell *out, int *lens, struct gstore *g);

/* Anchors use natural cell offsets at every width, including one column. */
uint64_t wsap_vtcore_hist_segment_cell(const struct hist *h, uint64_t id, int seg, int cols);
/* Maps a natural cell offset back to the row that displays it. */
int wsap_vtcore_hist_cell_segment(const struct hist *h, uint64_t id, uint64_t cell, int cols);

/* Marks styles used by retained history parts in [first, end). */
void wsap_vtcore_hist_mark_styles(const struct hist *h, uint64_t first, uint64_t end, uint64_t *used);
/* Strips links and underline colors from the oldest closed history parts until
 * at least want distinct styles have been cleared. */
void wsap_vtcore_hist_drop_styles(struct hist *h, uint32_t want);

void wsap_vtcore_hist_set_width(struct hist *h, int cols);

uint64_t wsap_vtcore_hist_rows(const struct hist *h, int cols);
uint64_t wsap_vtcore_hist_total_cells(const struct hist *h);
/* Return the exact row count, scanning only when cell totals leave it ambiguous. */
uint64_t wsap_vtcore_hist_line_estimate(const struct hist *h, uint64_t id, int cols);
/* Return the history height without building a row index. */
uint64_t wsap_vtcore_hist_estimated_rows(const struct hist *h, int cols);
uint64_t wsap_vtcore_hist_walk_calls(const struct hist *h);
/* Cache exact closed-line counts and their sum at the requested width. */
void wsap_vtcore_hist_prepare_rows(struct hist *h, int cols);

#endif
