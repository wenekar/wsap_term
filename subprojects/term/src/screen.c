#include "screen.h"
#include "graphics/graphics.h"
#include "marks.h"
#include "osc/osc.h"
#include "rect.h"
#include <errno.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void *grow(struct grow_buf *b, size_t bytes)
{
    if (bytes > b->cap) {
        size_t cap = wsap_vtcore_grow_cap(b->cap ? b->cap : 256, bytes);
        void *data = realloc(b->data, cap);
        if (!data)
            return NULL;
        b->data = data;
        b->cap = cap;
    }
    return b->data;
}

static bool screen_setup(struct screen *s, int cols, int rows, uint64_t *next_uid, bool fill_slab)
{
    int stride = (cols + 15) & ~15;
    size_t text = TEXT_ROW_BYTES(stride), runs = TEXT_ROW_RUNS(stride);
    size_t ascii = (size_t)rows * (size_t)cols;
    size_t cells = (size_t)rows * (size_t)stride, bytes = ascii + (size_t)rows * (text + runs);
    struct srow *slot = rows > s->slot_cap ? calloc((size_t)rows, sizeof(*slot)) : s->slot;
    struct cell *cells_slab = cells > s->cells_cap ? wsap_vtcore_aligned_alloc(64, cells * sizeof(*cells_slab)) : s->cells_slab;
    uint8_t *text_slab = bytes > s->text_cap ? calloc(bytes, 1) : s->text_slab;
    if (!slot || !cells_slab || !text_slab) {
        if (slot != s->slot) free(slot);
        if (cells_slab != s->cells_slab) wsap_vtcore_aligned_free(cells_slab);
        if (text_slab != s->text_slab) free(text_slab);
        return false;
    }
    if (slot != s->slot) {
        free(s->slot);
        s->slot = slot;
        s->slot_cap = rows;
    }
    if (cells_slab != s->cells_slab) {
        wsap_vtcore_aligned_free(s->cells_slab);
        s->cells_slab = cells_slab;
        s->cells_cap = cells;
    }
    if (text_slab != s->text_slab) {
        free(s->text_slab);
        s->text_slab = text_slab;
        s->text_cap = bytes;
    }
    if (fill_slab)
        fill_cells(s->cells_slab, (int)cells, WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG);
    s->rows = rows;
    s->cols = cols;
    s->top = 0;
    s->stride = stride;
    s->top_id = 0;
    s->top_seg = 0;
    uint8_t init_flags = fill_slab ? RF_TAIL_PADDED : 0;
    for (int i = 0; i < rows; i++) {
        struct srow *r = &s->slot[i];
        *r = (struct srow){
            .cells = s->cells_slab + (size_t)i * stride,
            .ascii = s->text_slab + (size_t)i * cols,
            .text = {
                .text = s->text_slab + ascii + (size_t)i * (text + runs),
                .storage = s->text_slab + ascii + (size_t)i * (text + runs),
                .runs = { .data = s->text_slab + ascii + (size_t)i * (text + runs) + text,
                          .cap = (uint32_t)runs },
            },
            .uid = ++(*next_uid),
            .version = 1,
            .kind = ROW_CELLS,
            .flags = init_flags,
        };
    }
    return true;
}

static void screen_push_row_inner(struct wsap_vtcore *t, struct srow *row)
{
    srow_materialize_text(row);
    bool wrapped = (row->flags & RF_WRAPPED) != 0;
    bool line_size = (row->flags & RF_LINE_SIZE) != 0;
    int cols = t->scr.cols;
    if (WSAP_VTCORE_EXPECT(line_size, 0)) {
        /* The history has no line size. A double-size row goes in as a
         * single-width row with only the cells that it showed. The row
         * leaves the screen, so it can lose its hidden cells here. */
        int len = line_visible_len(row->cells, row->len, cols);
        if (len < row->len) {
            row->len = (uint16_t)len;
            row->flags &= (uint8_t)~RF_TAIL_PADDED;
        }
    }
    if (row->kind == ROW_TEXT && !(wrapped && row->len < cols)) {
        struct text_row *tr = &row->text;
        int fill = (tr->fill_to < cols ? tr->fill_to : cols) - tr->cells;
        if (fill > 0) {
            text_row_unshare(tr);
            memset(tr->text + tr->text_len, ' ', (size_t)fill);
            text_commit(row, fill, fill, fill, HLINE_NARROW, (struct text_pen){ tr->fill_fg, tr->fill_bg, 0 });
        }
        wsap_vtcore_hist_push_text(&t->hist, tr, wrapped);
        return;
    }
    if (WSAP_VTCORE_EXPECT(wrapped && row->len < cols, 0) && !line_size) {
        srow_settle(row, cols, t->gstore);
        if (!(row->flags & RF_TAIL_PADDED))
            fill_cells(row->cells + row->len, cols - row->len, WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG);
        row->flags |= RF_TAIL_PADDED;
        row->len = (uint16_t)cols;
    }
    wsap_vtcore_hist_push_row(&t->hist, row->cells, row->len, wrapped, t->gstore);
}

void wsap_vtcore_screen_push_row(struct wsap_vtcore *t, struct srow *row)
{
    bool graphics = (row->uid & GRAPHICS_ROW_BIT) != 0;
    if (WSAP_VTCORE_EXPECT(graphics || (row->flags & RF_MARKS), 0)) {
        struct mark_at at = wsap_vtcore_marks_hist_at(&t->hist);
        struct mark_info info = wsap_vtcore_marks_row(t, row);
        screen_push_row_inner(t, row);
        if (graphics)
            wsap_vtcore_graphics_history_add(t, at.open ? at.end - 1 : at.end, at.cell, row_uid(row));
        wsap_vtcore_marks_hist_add(t, at, info);
    } else {
        screen_push_row_inner(t, row);
    }
    if (WSAP_VTCORE_EXPECT(t->view.anchor.active, 0))
        wsap_vtcore_hist_view_note_push(&t->view, &t->hist, t->cols);
}

static void screen_free(struct screen *s)
{
    if (!s)
        return;
    free(s->slot);
    wsap_vtcore_aligned_free(s->cells_slab);
    free(s->text_slab);
    *s = (struct screen){ 0 };
}

int wsap_vtcore_screen_history_rows(struct wsap_vtcore *t)
{
    if (!t || !screen_has_history(t))
        return 0;
    /* A query after a resize can precede the first snapshot. Cache its
     * closed-line counts for later queries and the snapshot. */
    wsap_vtcore_hist_prepare_rows(&t->hist, t->cols);
    uint64_t rows = wsap_vtcore_hist_view_rows(&t->view, &t->hist, t->cols);
    return rows > INT_MAX ? INT_MAX : (int)rows;
}

int wsap_vtcore_history_rows(const struct wsap_vtcore *t)
{
    if (!t)
        return 0;
    struct wsap_vtcore *locked = (struct wsap_vtcore *)t;
    wsap_vtcore_lock_acquire(locked);
    int rows = wsap_vtcore_screen_history_rows(locked);
    wsap_vtcore_lock_release(locked);
    return rows;
}

const struct cell *wsap_vtcore_screen_view_row(const struct wsap_vtcore *t, int y)
{
    if (!t || y < 0 || y >= t->rows)
        return NULL;
    struct hist_view_pos pos;
    if (wsap_vtcore_hist_view_row_pos(&t->view, &t->hist, t->cols, t->rows, y, &pos)) {
        struct cell *out = t->view_row_scratch;
        int got = wsap_vtcore_hist_decode_segment(&t->hist, pos.id, pos.seg, t->cols, out, t->gstore);
        if (got < t->cols) {
            fill_cells(out + got, t->cols - got, WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG);
            int line_rows = wsap_vtcore_hist_line_rows(&t->hist, pos.id, t->cols);
            if (pos.seg + 1 < line_rows || (pos.id + 1 == hist_end_id(&t->hist) && hist_is_open(&t->hist)))
                set_cells_wrap_pad(out + got, t->cols - got);
        }
        return out;
    }
    const struct srow *srow = screen_row_at(&t->scr, pos.screen_y);
    if (!srow)
        return NULL;
    struct cell *out = t->view_row_scratch;
    if (WSAP_VTCORE_EXPECT(srow->flags & RF_LINE_SIZE, 0)) {
        /* A double-size row is ROW_CELLS. Show its hidden cells as blanks. */
        int len = line_visible_len(srow->cells, srow->len, t->cols);
        if (len > 0)
            memcpy(out, srow->cells, (size_t)len * sizeof(struct cell));
        fill_cells(out + len, t->cols - len, WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG);
        return out;
    }
    if (srow->kind == ROW_CELLS) {
        if (srow->len >= t->cols || (srow->flags & RF_TAIL_PADDED))
            return srow->cells;
        if (srow->len > 0)
            memcpy(out, srow->cells, (size_t)srow->len * sizeof(struct cell));
        fill_cells(out + srow->len, t->cols - srow->len, WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG);
        return out;
    }
    text_row_cells(srow, out, t->cols, t->gstore);
    return out;
}

static inline uint64_t mix64(uint64_t x)
{
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdull;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ull;
    return x ^ (x >> 33);
}

void wsap_vtcore_graphics_rows(const struct wsap_vtcore *t, bool live,
                             int first, int count, uint64_t *out)
{
    if (!out || count <= 0)
        return;
    if (!t) {
        memset(out, 0, (size_t)count * sizeof(*out));
        return;
    }
    struct wsap_vtcore *locked = (struct wsap_vtcore *)t;
    wsap_vtcore_lock(locked);
    for (int i = 0; i < count; i++) {
        int64_t y = (int64_t)first + i;
        out[i] = 0;
        if (y < 0 || y >= t->rows)
            continue;
        if (!live && t->view.anchor.active) {
            struct hist_view_pos pos;
            if (wsap_vtcore_hist_view_row_pos(&t->view, &t->hist, t->cols, t->rows,
                                             (int)y, &pos)) {
                out[i] = wsap_vtcore_graphics_history_row(t, pos.id, pos.seg, t->cols);
                continue;
            }
            y = pos.screen_y;
        }
        const struct srow *row = screen_row_at(&t->scr, (int)y);
        if (row) out[i] = row_uid(row);
    }
    wsap_vtcore_unlock(locked);
}

/* The snapshot synchronizes the row index before it requests keys. Start
 * at the anchor once and emit each visible segment of a line together. */
static int history_row_keys(const struct wsap_vtcore *t, uint64_t *keys, uint8_t *sizes,
                            uint64_t serial_mix)
{
    struct hist_view_pos pos;
    if (!wsap_vtcore_hist_view_row_pos(&t->view, &t->hist, t->cols, t->rows, 0, &pos))
        return 0;
    int y = 0;
    uint64_t end = hist_end_id(&t->hist);
    uint32_t seg = (uint32_t)pos.seg;
    for (uint64_t id = pos.id; id < end && y < t->rows; id++) {
        uint32_t rows = hist_view_line_rows(&t->view, id);
        bool open = id + 1 == end && hist_is_open(&t->hist);
        uint64_t version = open ? wsap_vtcore_hist_line_cells(&t->hist, id) << 32 : 0;
        if (id == t->hist.base_cell_id)
            version ^= mix64(t->hist.base_cell);
        uint64_t key = (id << 16) ^ version ^ 0x517cc1b727220a95ull ^ serial_mix;
        while (seg < rows && y < t->rows) {
            keys[y] = mix64(key ^ seg);
            sizes[y] = seg + 1 < rows || open ? ROW_FLAG_WRAPPED : 0;
            seg++;
            y++;
        }
        seg = 0;
    }
    return y;
}

_Static_assert((unsigned)RF_WRAPPED == (unsigned)ROW_FLAG_WRAPPED,
               "RF_WRAPPED must match ROW_FLAG_WRAPPED");

static inline uint8_t emit_live_row_keys(const struct srow *restrict row, int count,
                                         uint64_t *restrict keys, uint8_t *restrict sizes,
                                         uint64_t serial_mix)
{
    const uint8_t mask = (uint8_t)(RF_LINE_SIZE | RF_WRAPPED);
    uint8_t any = 0;
    int i = 0;
    for (; i + 4 <= count; i += 4) {
        const struct srow *r0 = &row[i], *r1 = &row[i + 1];
        const struct srow *r2 = &row[i + 2], *r3 = &row[i + 3];
        keys[i]     = mix64(row_uid(r0) ^ ((uint64_t)r0->version << 32) ^ serial_mix);
        keys[i + 1] = mix64(row_uid(r1) ^ ((uint64_t)r1->version << 32) ^ serial_mix);
        keys[i + 2] = mix64(row_uid(r2) ^ ((uint64_t)r2->version << 32) ^ serial_mix);
        keys[i + 3] = mix64(row_uid(r3) ^ ((uint64_t)r3->version << 32) ^ serial_mix);
        uint8_t s0 = (uint8_t)(r0->flags & mask);
        uint8_t s1 = (uint8_t)(r1->flags & mask);
        uint8_t s2 = (uint8_t)(r2->flags & mask);
        uint8_t s3 = (uint8_t)(r3->flags & mask);
        sizes[i] = s0;
        sizes[i + 1] = s1;
        sizes[i + 2] = s2;
        sizes[i + 3] = s3;
        any |= (uint8_t)(s0 | s1 | s2 | s3);
    }
    for (; i < count; i++) {
        const struct srow *r = &row[i];
        keys[i] = mix64(row_uid(r) ^ ((uint64_t)r->version << 32) ^ serial_mix);
        uint8_t s = (uint8_t)(r->flags & mask);
        sizes[i] = s;
        any |= s;
    }
    return any;
}

/* Keep this out of line. Inlined into the snapshot update, it moved the row
 * conversion loop there, and full repaints measured 15% slower. */
WSAP_VTCORE_NOINLINE
bool wsap_vtcore_screen_view_row_keys_ex(const struct wsap_vtcore *t, uint64_t *keys, uint8_t *sizes)
{
    uint64_t serial_mix = mix64(t->serial);
    uint8_t any = 0;
    int history = 0;
    if (WSAP_VTCORE_EXPECT(t->view.anchor.active, 0)) {
        history = history_row_keys(t, keys, sizes, serial_mix);
        for (int y = 0; y < history; y++)
            any |= sizes[y];
    }
    /* The live rows always start at the top of the screen ring. Split the ring
     * into at most two contiguous ranges so the inner loop has no wrap check. */
    int live = t->rows - history;
    if (live > 0) {
        int top = t->scr.top;
        int n1 = t->scr.rows - top;
        if (n1 > live)
            n1 = live;
        any |= emit_live_row_keys(t->scr.slot + top, n1, keys + history, sizes + history,
                                  serial_mix);
        if (live > n1)
            any |= emit_live_row_keys(t->scr.slot, live - n1, keys + history + n1,
                                      sizes + history + n1, serial_mix);
    }
    return any != 0;
}

WSAP_VTCORE_NOINLINE
void wsap_vtcore_screen_view_row_keys(const struct wsap_vtcore *t, uint64_t *keys, uint8_t *sizes)
{
    (void)wsap_vtcore_screen_view_row_keys_ex(t, keys, sizes);
}

void wsap_vtcore_screen_reset_line_sizes(struct wsap_vtcore *t)
{
    for (int p = 0; p < t->scr.rows; p++) {
        struct srow *row = &t->scr.slot[p];
        if (row->flags & RF_LINE_SIZE) {
            row->flags &= (uint8_t)~RF_LINE_SIZE;
            row->version++;
        }
    }
}

int wsap_vtcore_view_offset(const struct wsap_vtcore *t)
{
    if (!t)
        return 0;
    return wsap_vtcore_hist_view_scroll_offset(&t->view, &t->hist, t->cols);
}

void wsap_vtcore_scroll_to(struct wsap_vtcore *t, int offset)
{
    if (!t)
        return;
    wsap_vtcore_write_begin(t);
    if (t->alternate || offset < 0)
        offset = 0;
    if (offset > 0)
        wsap_vtcore_hist_prepare_rows(&t->hist, t->cols);
    struct view_anchor old = t->view.anchor;
    wsap_vtcore_hist_view_scroll_to(&t->view, &t->hist, t->cols, offset);
    if (old.active != t->view.anchor.active || old.line_id != t->view.anchor.line_id ||
        old.seg != t->view.anchor.seg)
        t->full_gen++;
    wsap_vtcore_write_end(t);
}

void wsap_vtcore_scroll(struct wsap_vtcore *t, int lines)
{
    if (!t)
        return;
    wsap_vtcore_write_begin(t);
    if (t->alternate) {
        wsap_vtcore_write_end(t);
        return;
    }
    struct view_anchor old = t->view.anchor;
    wsap_vtcore_hist_view_scroll(&t->view, &t->hist, t->cols, lines);
    if (old.active != t->view.anchor.active || old.line_id != t->view.anchor.line_id ||
        old.seg != t->view.anchor.seg)
        t->full_gen++;
    wsap_vtcore_write_end(t);
}

struct wsap_vtcore_scrollback wsap_vtcore_scrollback(const struct wsap_vtcore *t)
{
    if (!t)
        return (struct wsap_vtcore_scrollback){ 0 };
    struct wsap_vtcore *locked = (struct wsap_vtcore *)t;
    wsap_vtcore_lock_acquire(locked);
    struct wsap_vtcore_scrollback sb = { 0 };
    if (!t->alternate) {
        sb.total = wsap_vtcore_screen_history_rows(locked);
        sb.offset = wsap_vtcore_view_offset(t);
    }
    wsap_vtcore_lock_release(locked);
    return sb;
}

void wsap_vtcore_screen_erase_line(struct wsap_vtcore *t, int mode)
{
    t->edge = EDGE_NONE;
    int p = phys_row(t, t->cursor_y);
    if (mode == 0) {
        erase_span(t, p, t->cursor_x, erase_width(t, p));
    } else if (mode == 1) {
        erase_span(t, p, 0, t->cursor_x + 1);
    } else if (mode == 2) {
        erase_span(t, p, 0, erase_width(t, p));
    }
}

/* The column after the last one that ICH and DCH move cells in. On a
 * double-size row, the hidden cells do not move. */
static int edit_right(const struct wsap_vtcore *t)
{
    if (WSAP_VTCORE_EXPECT(row_is_double(t, t->cursor_y), 0))
        return line_cols(t->cols);
    return (t->lr_margin_mode && t->right_margin < t->cols) ? t->right_margin + 1 : t->cols;
}

void wsap_vtcore_screen_delete_chars(struct wsap_vtcore *t, int n)
{
    t->edge = EDGE_NONE;
    int right = edit_right(t);
    if (t->cursor_x >= right || !lr_col_in_margins(t, t->cursor_x))
        return;
    int x = t->cursor_x;
    int cols = t->cols;
    if (n > right - x)
        n = right - x;
    if (n <= 0)
        return;
    int p = phys_row(t, t->cursor_y);
    struct srow *raw = &t->scr.slot[p];
    if (WSAP_VTCORE_LIKELY(!t->lr_margin_mode && erase_is_blank(t) &&
                           !(raw->flags & RF_LINE_SIZE) &&
                           !(raw->uid & GRAPHICS_ROW_BIT))) {
        if (raw->kind == ROW_ASCII) {
            int len = raw->len;
            if (x < len) {
                if (raw->text.text != raw->ascii) {
                    memcpy(raw->ascii, raw->text.text, (size_t)len);
                    raw->text.text = raw->ascii;
                }
                if (x + n < len) {
                    memmove(raw->ascii + x, raw->ascii + x + n, (size_t)(len - (x + n)));
                    raw->len = (uint16_t)(len - n);
                } else {
                    raw->len = (uint16_t)x;
                }
            }
            row_set_wrapped(raw, false);
            raw->version++;
            return;
        }
        if (raw->kind == ROW_TEXT) {
            struct text_row *tr = &raw->text;
            if ((tr->flags & HLINE_NARROW) && tr->runs.len == 0 && tr->fill_to == 0) {
                int len = tr->cells;
                if (x < len) {
                    text_row_unshare(tr);
                    if (x + n < len) {
                        memmove(tr->text + x, tr->text + x + n, (size_t)(len - (x + n)));
                        uint16_t nl = (uint16_t)(len - n);
                        tr->text_len = tr->cells = raw->len = nl;
                        tr->runs.count = nl;
                    } else {
                        tr->text_len = tr->cells = raw->len = (uint16_t)x;
                        tr->runs.count = (uint32_t)x;
                    }
                }
                row_set_wrapped(raw, false);
                raw->version++;
                return;
            }
        }
    }
    struct cell *row = row_cells(t, p);
    struct srow *srow = &t->scr.slot[p];
    sc_graphics_overwrite(t, srow, x, t->cursor_y, right - x);
    int len = srow->len;
    if (WSAP_VTCORE_EXPECT(srow->flags & RF_WIDE, 0))
        clear_wide_edges(row, x, x + n, len);
    if (len > cols) {
        clear_cells_default(row + cols, len - cols);
        len = cols;
    }
    int bound = len < right ? len : right;
    if (bound > x + n) {
        memmove(&row[x], &row[x + n], (size_t)(bound - (x + n)) * sizeof(struct cell));
        clear_cells_default(&row[bound - n], n);
        if (len <= right)
            srow->len = (uint16_t)(len - n);
    } else if (bound > x) {
        clear_cells_default(&row[x], bound - x);
        if (len <= right)
            srow->len = (uint16_t)x;
    }
    srow->flags &= (uint8_t)~RF_TAIL_PADDED;
    bool pristine = erase_is_blank(t);
    if (!pristine) {
        int from = right - n;
        if (from < x)
            from = x;
        wsap_vtcore_row_fill_gap(srow, from);
        fill_cells(&row[from], right - from, t->cur_fg, t->cur_bg);
        if (srow->len < right)
            srow->len = (uint16_t)right;
    }
    row_set_wrapped(srow, false);
    if (WSAP_VTCORE_EXPECT(srow->flags & RF_WIDE, 0)) {
        int repair_end = len;
        if (t->lr_margin_mode && repair_end < right + 1)
            repair_end = right + 1;
        repair_wide_row(row, x - 1, repair_end, cols, srow->len);
    }
    srow->version++;
}

void wsap_vtcore_screen_insert_chars(struct wsap_vtcore *t, int n)
{
    t->edge = EDGE_NONE;
    int right = edit_right(t);
    if (t->cursor_x >= right || !lr_col_in_margins(t, t->cursor_x))
        return;
    int x = t->cursor_x;
    int cols = t->cols;
    if (n > right - x)
        n = right - x;
    if (n <= 0)
        return;
    int p = phys_row(t, t->cursor_y);
    struct cell *row = row_cells(t, p);
    struct srow *srow = wsap_vtcore_row(t, t->cursor_y);
    sc_graphics_overwrite(t, srow, x, t->cursor_y, right - x);
    wsap_vtcore_row_fill_gap(srow, x);
    int len = srow->len;
    if (x > 0 && x < len && (row[x].flags & CELL_TRAIL)) {
        fill_cells(row + x - 1, 2, t->cur_fg, t->cur_bg);
        srow->version++;
    }
    if (len > x) {
        int shift = right - (x + n);
        if (shift > len - x)
            shift = len - x;
        if (shift > 0)
            memmove(&row[x + n], &row[x], (size_t)shift * sizeof(struct cell));
    }
    fill_cells(&row[x], n, t->cur_fg, t->cur_bg);
    bool pristine = erase_is_blank(t);
    int new_len = len;
    if (len <= right) {
        new_len = len + n > right ? right : len + n;
        if (pristine && len <= x)
            new_len = len;
        else if (new_len < x + n)
            new_len = x + n;
        if (!t->lr_margin_mode && new_len < cols)
            clear_cells_default(row + new_len, cols - new_len);
        srow->len = (uint16_t)new_len;
    }
    srow->flags &= (uint8_t)~RF_TAIL_PADDED;
    row_set_wrapped(srow, false);
    if (WSAP_VTCORE_EXPECT(srow->flags & RF_WIDE, 0)) {
        int repair_end = x + n + 1 > len + 1 ? x + n + 1 : len + 1;
        if (t->lr_margin_mode && repair_end < right + 1)
            repair_end = right + 1;
        repair_wide_row(row, x - 1, repair_end, cols, srow->len);
    }
    srow->version++;
}

void wsap_vtcore_screen_erase_all(struct wsap_vtcore *t)
{
    t->edge = EDGE_NONE;
    struct screen *s = &t->scr;
    bool pristine = erase_is_blank(t);
    for (int y = 0; y < s->rows; y++) {
        int p = phys_row(t, y);
        if (pristine && row_erased(t, p))
            continue;
        erase_row(t, p);
    }
    t->full_gen++;
}

#if defined(WSAP_VTCORE_KERNEL_AVX2)
WSAP_VTCORE_TARGET_AVX2
static bool text_has_text_avx2(const uint8_t *text, int len)
{
    int x = 1;
    const __m256i vspace = _mm256_set1_epi8(' ');
    for (; x + 32 <= len - 1; x += 32) {
        __m256i chunk = _mm256_loadu_si256((const __m256i *)(text + x));
        __m256i diff = _mm256_subs_epu8(chunk, vspace);
        if (!_mm256_testz_si256(diff, diff))
            return true;
    }
    for (; x < len - 1; x++)
        if (text[x] > ' ')
            return true;
    return false;
}

WSAP_VTCORE_TARGET_AVX2
static bool cells_has_text_avx2(const struct cell *cells, int len)
{
    int x = 1;
    const __m256i vspace = _mm256_set1_epi32(0x20);
    const __m256i mask = _mm256_setr_epi32(-1, 0, 0, 0, -1, 0, 0, 0);
    for (; x + 4 <= len - 1; x += 4) {
        __m256i v0 = _mm256_loadu_si256((const __m256i *)(cells + x));
        __m256i v1 = _mm256_loadu_si256((const __m256i *)(cells + x + 2));
        __m256i cmp0 = _mm256_cmpgt_epi32(v0, vspace);
        __m256i cmp1 = _mm256_cmpgt_epi32(v1, vspace);
        __m256i hits = _mm256_and_si256(_mm256_or_si256(cmp0, cmp1), mask);
        if (!_mm256_testz_si256(hits, hits))
            return true;
    }
    for (; x < len - 1; x++)
        if (cells[x].c > ' ')
            return true;
    return false;
}
#endif

static inline bool text_has_text(const uint8_t *text, int len)
{
    if (len <= 0)
        return false;
    if (text[0] > ' ')
        return true;
    if (len == 1)
        return false;
    if (text[len - 1] > ' ')
        return true;

    int x = 1;
#if defined(__aarch64__)
    const uint8x16_t vspace = vdupq_n_u8(' ');
    for (; x + 16 <= len - 1; x += 16) {
        uint8x16_t chunk = vld1q_u8(text + x);
        uint8x16_t cmp = vcgtq_u8(chunk, vspace);
        if (vmaxvq_u8(cmp) != 0)
            return true;
    }
#elif defined(__x86_64__)
#if defined(WSAP_VTCORE_KERNEL_AVX2)
    if (wsap_vtcore_use_avx2())
        return text_has_text_avx2(text, len);
#endif
    const __m128i vspace = _mm_set1_epi8(' ');
    for (; x + 16 <= len - 1; x += 16) {
        __m128i chunk = _mm_loadu_si128((const __m128i *)(text + x));
        __m128i diff = _mm_subs_epu8(chunk, vspace);
        if (_mm_movemask_epi8(_mm_cmpeq_epi8(diff, _mm_setzero_si128())) != 0xFFFF)
            return true;
    }
#endif
    for (; x < len - 1; x++)
        if (text[x] > ' ')
            return true;
    return false;
}

static inline bool cells_has_text(const struct cell *cells, int len)
{
    if (len <= 0)
        return false;
    if (cells[0].c > ' ')
        return true;
    if (len == 1)
        return false;
    if (cells[len - 1].c > ' ')
        return true;

    int x = 1;
#if defined(__aarch64__)
    const uint32x4_t vspace = vdupq_n_u32(' ');
    for (; x + 4 <= len - 1; x += 4) {
        uint32x4x4_t v = vld4q_u32((const uint32_t *)(cells + x));
        uint32x4_t cmp = vcgtq_u32(v.val[0], vspace);
        if (vmaxvq_u32(cmp) != 0)
            return true;
    }
#elif defined(WSAP_VTCORE_KERNEL_AVX2)
    if (wsap_vtcore_use_avx2())
        return cells_has_text_avx2(cells, len);
#endif
    for (; x < len - 1; x++)
        if (cells[x].c > ' ')
            return true;
    return false;
}

static inline bool srow_has_text(const struct srow *r, int cols)
{
    int len = r->len < cols ? r->len : cols;
    if (len <= 0)
        return false;
    if (r->kind == ROW_TEXT)
        return text_has_text(r->text.text, r->text.text_len < len ? r->text.text_len : len);
    /* An ASCII row keeps one byte per cell in its text. Its cells are stale. */
    if (r->kind == ROW_ASCII)
        return text_has_text(r->text.text, len);
    return cells_has_text(r->cells, len);
}

void wsap_vtcore_screen_erase(struct wsap_vtcore *t, int mode)
{
    if (mode == 3) {
        wsap_vtcore_hist_clear(&t->hist);
        wsap_vtcore_graphics_history_free(t);
        t->view.anchor = (struct view_anchor){0};
        t->view.index_cols = 0;
        wsap_vtcore_select_clear(t);
        t->full_gen++;
        return;
    }
    t->edge = EDGE_NONE;
    if (mode == 2) {
        if (t->graphics_receive)
            wsap_vtcore_graphics_erase(t, 0, 0, t->cols, t->rows);
        int last_active = -1;
        bool tail_clean = erase_is_blank(t);
        int rows = t->rows;
        int cols = t->cols;
        int top = t->scr.top;
        const struct srow *slots = t->scr.slot;
        uint8_t dirty_flags = 0;
        /* Scan the ring backwards as two contiguous slices so the hot blank-row
         * loop avoids wrap arithmetic and per-row flag branches. */
        for (int p = top - 1; p >= 0; p--) {
            const struct srow *r = &slots[p];
            if (WSAP_VTCORE_EXPECT(r->len == 0, 1)) {
                dirty_flags |= r->flags;
                continue;
            }
            if (srow_has_text(r, cols)) {
                last_active = p + rows - top;
                goto ed2_found;
            }
            tail_clean = false;
        }
        for (int p = rows - 1; p >= top; p--) {
            const struct srow *r = &slots[p];
            if (WSAP_VTCORE_EXPECT(r->len == 0, 1)) {
                dirty_flags |= r->flags;
                continue;
            }
            if (srow_has_text(r, cols)) {
                last_active = p - top;
                break;
            }
            tail_clean = false;
        }
    ed2_found:
        if (WSAP_VTCORE_EXPECT((dirty_flags & (RF_WRAPPED | RF_LINE_SIZE | RF_MARKS)) != 0, 0))
            tail_clean = false;
        if (last_active >= 0 && !t->alternate) {
            if (WSAP_VTCORE_LIKELY(last_active == 0 && tail_clean)) {
                wsap_vtcore_screen_scroll_up(t);
                t->view.anchor = (struct view_anchor){0};
                return;
            }
            /* ED does not move the cursor, but the scroll can put a
             * double-size row under it. The erase below makes all rows single
             * width, so restore the column instead of clamping it. */
            int cursor_x = t->cursor_x;
            wsap_vtcore_screen_scroll_region(t, 0, rows - 1, last_active + 1, false, true);
            t->cursor_x = cursor_x;
            if (tail_clean) {
                t->view.anchor = (struct view_anchor){0};
                return;
            }
        }
        wsap_vtcore_screen_erase_all(t);
        t->view.anchor = (struct view_anchor){0};
        t->full_gen++;
    } else if (mode == 0) {
        int cur_p = phys_row(t, t->cursor_y);
        erase_span(t, cur_p, t->cursor_x, erase_width(t, cur_p));
        bool pristine = erase_is_blank(t);
        for (int r = t->cursor_y + 1; r < t->rows; r++) {
            int p = phys_row(t, r);
            if (!t->graphics_receive && pristine && row_erased(t, p))
                continue;
            erase_row(t, p);
        }
        t->scr.slot[cur_p].version++;
    } else if (mode == 1) {
        bool pristine = erase_is_blank(t);
        for (int r = 0; r < t->cursor_y; r++) {
            int p = phys_row(t, r);
            if (!t->graphics_receive && pristine && row_erased(t, p))
                continue;
            erase_row(t, p);
        }
        int cur_p = phys_row(t, t->cursor_y);
        erase_span(t, cur_p, 0, t->cursor_x + 1);
        t->scr.slot[cur_p].version++;
    }
}

/* Erase the cells from `from` to `to` of physical row p, except those that
 * DECSCA protected. Each run of erasable cells goes to erase_span, so it gets
 * the same blanks as EL. Cells past the row length carry no protection. */
static void erase_span_selective(struct wsap_vtcore *t, int p, int from, int to)
{
    struct srow *row = &t->scr.slot[p];
    if (to > WSAP_VTCORE_MAX_COLS)
        to = WSAP_VTCORE_MAX_COLS;
    if (from >= to)
        return;
    if (row->len == 0) {
        erase_span(t, p, from, to);
        return;
    }
    const struct cell *cells = row_cells(t, p);
    int end = row->len < to ? row->len : to;
    int x = from;
    while (x < to) {
        while (x < end && (cells[x].pad & CELL_EXT_PROTECTED))
            x++;
        if (x >= to)
            break;
        int run = x;
        while (x < end && !(cells[x].pad & CELL_EXT_PROTECTED))
            x++;
        /* Only the last run reaches the row length, so only it can shorten
         * the row. */
        if (x >= end)
            x = to;
        erase_span(t, p, run, x);
    }
}

void wsap_vtcore_screen_selective_erase(struct wsap_vtcore *t, int mode)
{
    if (mode == 3) {
        wsap_vtcore_screen_erase(t, 3);
        return;
    }
    t->edge = EDGE_NONE;
    if (mode < 0 || mode > 2)
        return;
    /* Unlike ED 2, DECSED 2 keeps the protected cells in place. No row
     * goes into the history. */
    int cur_p = phys_row(t, t->cursor_y);
    if (mode == 0)
        erase_span_selective(t, cur_p, t->cursor_x, erase_width(t, cur_p));
    int first = mode == 0 ? t->cursor_y + 1 : 0;
    int last = mode == 1 ? t->cursor_y - 1 : t->rows - 1;
    bool pristine = erase_is_blank(t);
    for (int y = first; y <= last; y++) {
        int p = phys_row(t, y);
        if (!t->graphics_receive && pristine && t->scr.slot[p].len == 0 &&
            !(t->scr.slot[p].flags & (RF_WRAPPED | RF_MARKS)))
            continue;
        erase_span_selective(t, p, 0, erase_width(t, p));
    }
    if (mode == 1)
        erase_span_selective(t, cur_p, 0, t->cursor_x + 1);
    t->scr.slot[cur_p].version++;
}

void wsap_vtcore_screen_selective_erase_line(struct wsap_vtcore *t, int mode)
{
    t->edge = EDGE_NONE;
    int p = phys_row(t, t->cursor_y);
    if (mode == 0)
        erase_span_selective(t, p, t->cursor_x, erase_width(t, p));
    else if (mode == 1)
        erase_span_selective(t, p, 0, t->cursor_x + 1);
    else if (mode == 2)
        erase_span_selective(t, p, 0, erase_width(t, p));
}

/* Replace the text of the erasable cells x0 to x1 of row y with spaces. The
 * cells keep their colors and attributes. A wide character that crosses an
 * edge becomes two spaces. */
static void wipe_cells(struct wsap_vtcore *t, int y, int x0, int x1)
{
    int p = phys_row(t, y);
    struct srow *srow = &t->scr.slot[p];
    int len = srow->len;
    if (x0 >= len)
        return;
    struct cell *row = row_cells(t, p);
    if (x1 >= len)
        x1 = len - 1;
    if (x0 > 0 && (row[x0].flags & CELL_TRAIL))
        x0--;
    if (x1 + 1 < t->cols && x1 + 1 < len && (row[x1].flags & CELL_WIDE))
        x1++;
    for (int x = x0; x <= x1; x++) {
        if (row[x].pad & CELL_EXT_PROTECTED)
            continue;
        row[x].c = ' ';
        row[x].flags &= (uint16_t)~(CELL_WIDE | CELL_TRAIL | CELL_EMOJI | CELL_TEXT);
    }
    srow->version++;
}

void wsap_vtcore_screen_selective_erase_rect(struct wsap_vtcore *t, const struct csi *csi)
{
    struct area a;
    if (!wsap_vtcore_area_parse(t, csi, 0, &a))
        return;
    for (int y = a.top; y <= a.bottom; y++)
        wipe_cells(t, y, a.left, a.right);
}

static inline void reset_scrolled_row(struct wsap_vtcore *t, struct srow *row, bool def)
{
    row->kind = ROW_CELLS;
    row->uid = ++t->next_row_uid;
    if (def) {
        row->len = 0;
        row->flags = 0;
    } else {
        fill_cells(row->cells, t->cols, t->cur_fg, t->cur_bg);
        row->len = (uint16_t)t->cols;
        row->flags = RF_TAIL_PADDED;
    }
}

static void rotate_and_clear_srows(struct wsap_vtcore *t, struct srow *base, int height,
                                   int count, bool down, bool def)
{
    struct srow tmp[64];
    struct srow *saved = (count <= 64) ? tmp : malloc((size_t)count * sizeof(struct srow));
    if (!saved)
        return;

    int kept = down ? count : 0;
    int cleared = down ? 0 : height - count;
    memcpy(saved, base + (down ? height - count : 0), (size_t)count * sizeof(struct srow));
    memmove(base + kept, base + (down ? 0 : count),
            (size_t)(height - count) * sizeof(struct srow));
    memcpy(base + cleared, saved, (size_t)count * sizeof(struct srow));
    for (int i = 0; i < height - count; i++)
        base[kept + i].version++;
    for (int i = 0; i < count; i++) {
        struct srow *dst = &base[cleared + i];
        reset_scrolled_row(t, dst, def);
        dst->version = 1;
    }
    if (saved != tmp)
        free(saved);
}

static void scroll_region(struct wsap_vtcore *t, int top, int bottom, int count,
                          bool down, bool history)
{
    t->edge = EDGE_NONE;
    if (count <= 0 || top > bottom || top < 0 || bottom >= t->rows)
        return;
    int height = bottom - top + 1;
    if (count > height)
        count = height;

    if (top == 0 && bottom == t->rows - 1) {
        struct screen *s = &t->scr;
        int rows = s->rows;
        int orig_top = s->top;
        bool def = erase_is_blank(t);

        if (!down) {
            bool has_hist = history && screen_has_history(t);
            if (WSAP_VTCORE_EXPECT(t->prompt_y >= 0, 0) && !t->alternate)
                t->prompt_y = t->prompt_y >= count ? t->prompt_y - count : -1;
            for (int i = 0; i < count; i++) {
                int p = orig_top + i;
                if (p >= rows) p -= rows;
                struct srow *row = &s->slot[p];
                if (WSAP_VTCORE_EXPECT(has_hist, 1))
                    wsap_vtcore_screen_push_row(t, row);
                else
                    screen_drop_top(s, row);
                if (history) {
                    screen_new_row(t, row);
                } else {
                    reset_scrolled_row(t, row, def);
                    row->version++;
                }
            }
            int new_top = orig_top + count;
            if (new_top >= rows) new_top -= rows;
            s->top = new_top;
            clamp_selection_after_scroll(t);
            t->full_gen++;
            return;
        } else {
            if (!t->alternate && t->prompt_y >= 0) {
                t->prompt_y += count;
                if (t->prompt_y >= rows)
                    t->prompt_y = -1;
            }
            for (int i = 0; i < rows - count; i++) {
                int p = orig_top + i;
                if (p >= rows) p -= rows;
                s->slot[p].version++;
            }
            for (int i = 0; i < count; i++) {
                int p = orig_top + (rows - count) + i;
                if (p >= rows) p -= rows;
                struct srow *row = &s->slot[p];
                reset_scrolled_row(t, row, def);
                row->version = 1;
            }
            int new_top = orig_top - count;
            if (new_top < 0) new_top += rows;
            s->top = new_top;
            t->full_gen++;
            return;
        }
    }

    if (!down && history && top == 0 && !t->alternate) {
        for (int i = 0; i < count; i++) {
            wsap_vtcore_screen_scroll_up(t);
            if (bottom + 1 < t->rows)
                wsap_vtcore_screen_scroll_region(t, bottom, t->rows - 1, 1, true, false);
        }
        return;
    }

    struct screen *s = &t->scr;
    bool def = erase_is_blank(t);

    if (count == height) {
        int start = phys_row(t, top);
        for (int i = 0; i < height; i++) {
            int p = start + i;
            struct srow *dst = &s->slot[p >= s->rows ? p - s->rows : p];
            reset_scrolled_row(t, dst, def);
            dst->version++;
        }
    } else {
        int start = phys_row(t, top);
        if (start + height <= s->rows) {
            rotate_and_clear_srows(t, s->slot + start, height, count, down, def);
        } else {
            struct srow tmp[256];
            struct srow *buf = (height <= 256) ? tmp : malloc((size_t)height * sizeof(struct srow));
            if (!buf)
                return;
            int n1 = s->rows - start;
            int n2 = height - n1;
            memcpy(buf, s->slot + start, (size_t)n1 * sizeof(struct srow));
            memcpy(buf + n1, s->slot, (size_t)n2 * sizeof(struct srow));

            rotate_and_clear_srows(t, buf, height, count, down, def);

            memcpy(s->slot + start, buf, (size_t)n1 * sizeof(struct srow));
            memcpy(s->slot, buf + n1, (size_t)n2 * sizeof(struct srow));
            if (buf != tmp)
                free(buf);
        }
    }

    if (!t->alternate && t->prompt_y >= top && t->prompt_y <= bottom) {
        t->prompt_y += down ? count : -count;
        if (t->prompt_y < top || t->prompt_y > bottom)
            t->prompt_y = -1;
    }
    t->full_gen++;
}

void wsap_vtcore_screen_scroll_region(struct wsap_vtcore *t, int top, int bottom, int count,
                                      bool down, bool history)
{
    scroll_region(t, top, bottom, count, down, history);
    /* A double-size row can move under the cursor, so clamp the column again. */
    line_clamp_cursor(t);
}

/* Copy the cells between columns left and right from src into dst. Cells
 * past the source length become blank. The row keeps its cells outside the
 * columns.
 */
static void rect_copy_row(struct srow *dst, const struct srow *src, int left, int right)
{
    int old_len = dst->len;
    int src_end = src->len < right + 1 ? src->len : right + 1;
    int ext = src_end > left ? src_end - left : 0;
    if (ext > 0) {
        wsap_vtcore_row_fill_gap(dst, left);
        memcpy(dst->cells + left, src->cells + left, (size_t)ext * sizeof(struct cell));
        dst->flags |= src->flags & (RF_WIDE | RF_CLUSTER);
    }
    int clear_end = old_len < right + 1 ? old_len : right + 1;
    if (left + ext < clear_end)
        clear_cells_default(dst->cells + left + ext, clear_end - (left + ext));
    if (old_len <= right + 1) {
        int keep = old_len < left ? old_len : left;
        dst->len = (uint16_t)(ext > 0 ? left + ext : keep);
    }
}

/* Blank the cells between columns left and right with the current
 * background. */
static void rect_blank_row(struct wsap_vtcore *t, struct srow *row, int left, int right)
{
    int old_len = row->len;
    if (erase_is_blank(t)) {
        int clear_end = old_len < right + 1 ? old_len : right + 1;
        if (left < clear_end)
            clear_cells_default(row->cells + left, clear_end - left);
        if (old_len <= right + 1 && old_len > left)
            row->len = (uint16_t)left;
        return;
    }
    wsap_vtcore_row_fill_gap(row, left);
    fill_cells(row->cells + left, right + 1 - left, t->cur_fg, t->cur_bg);
    if (row->len < right + 1)
        row->len = (uint16_t)(right + 1);
}

void wsap_vtcore_screen_scroll_rect(struct wsap_vtcore *t, int top, int bottom, int left, int right,
                                    int count, bool down)
{
    t->edge = EDGE_NONE;
    if (count <= 0 || top > bottom || top < 0 || bottom >= t->rows ||
        left > right || left < 0 || right >= t->cols)
        return;
    int height = bottom - top + 1;
    if (count > height)
        count = height;

    /* Split the wide characters that cross the edges first, so that a copy
     * between rows cannot separate half of a character. The rows no longer
     * continue each other, so none stays wrapped. */
    for (int y = top; y <= bottom; y++) {
        int p = phys_row(t, y);
        struct cell *cells = row_cells(t, p);
        struct srow *row = &t->scr.slot[p];
        sc_graphics_overwrite(t, row, left, y, right - left + 1);
        if (WSAP_VTCORE_EXPECT(row->flags & RF_WIDE, 0))
            clear_wide_edges(cells, left, right + 1, row->len);
        row_set_wrapped(row, false);
    }

    /* Each row reads its source before that source is written. */
    for (int i = 0; i < height; i++) {
        int y = down ? bottom - i : top + i;
        int from = down ? y - count : y + count;
        struct srow *dst = &t->scr.slot[phys_row(t, y)];
        if (from >= top && from <= bottom)
            rect_copy_row(dst, &t->scr.slot[phys_row(t, from)], left, right);
        else
            rect_blank_row(t, dst, left, right);
    }

    for (int y = top; y <= bottom; y++) {
        struct srow *row = &t->scr.slot[phys_row(t, y)];
        if (WSAP_VTCORE_EXPECT(row->flags & RF_WIDE, 0))
            repair_wide_row(row->cells, left - 1, right + 2, t->cols, row->len);
        row->version++;
    }
}

static bool wsap_vtcore_resize_internal(struct wsap_vtcore *t, int cols, int rows);

/* Serial numbers distinguish row keys across terminals, resizes, and style
 * reclamation passes. */
uint64_t wsap_vtcore_next_serial(void)
{
    static _Atomic uint64_t next = 1;
    return atomic_fetch_add_explicit(&next, 1, memory_order_relaxed);
}

static bool resize_inactive_screen(struct wsap_vtcore *t);

void wsap_vtcore_screen_clear_alternate(struct wsap_vtcore *t)
{
    struct screen *s = &t->alt_scr;
    for (int y = 0; y < s->rows; y++) {
        struct srow *r = &s->slot[y];
        r->kind = ROW_CELLS;
        r->len = 0;
        r->flags = 0;
        r->uid = ++t->next_row_uid;
        r->version++;
    }
    s->top = 0;
    s->top_id = 0;
    s->top_seg = 0;
}

void wsap_vtcore_screen_set_alternate(struct wsap_vtcore *t, bool enabled, bool clear, bool cursor)
{
    if (t->alternate == enabled)
        return;
    if (enabled) {
        bool resize = t->alt_scr.cols != t->cols || t->alt_scr.rows != t->rows;
        if (!t->alt_allocated || (resize && clear)) {
            if (!screen_setup(&t->alt_scr, t->cols, t->rows, &t->next_row_uid, true))
                return;
            t->alt_allocated = true;
        } else if (clear) {
            wsap_vtcore_screen_clear_alternate(t);
        } else if (resize && !resize_inactive_screen(t)) {
            return;
        }
        t->normal_saved_cursor = wsap_vtcore_cursor_save(t);
        t->normal_cursor_style = (uint8_t)t->cursor_style;
        t->normal_cursor_blink = t->cursor_blink;
        t->normal_cursor_blink_mode = t->cursor_blink_mode;
    } else if (t->graphics_receive) {
        wsap_vtcore_graphics_discard_screen(t);
    }

    struct screen tmp = t->scr;
    t->scr = t->alt_scr;
    t->alt_scr = tmp;
    t->alternate = enabled;
    struct wsap_vtcore_saved_cursor saved = t->saved;
    t->saved = t->other_saved;
    t->other_saved = saved;
    if (!enabled) {
        if (clear)
            wsap_vtcore_screen_clear_alternate(t);
        t->cursor_style = (enum wsap_vtcore_cursor_style)t->normal_cursor_style;
        t->cursor_blink = t->normal_cursor_blink;
        t->cursor_blink_mode = t->normal_cursor_blink_mode;
        struct wsap_vtcore_saved_cursor now = wsap_vtcore_cursor_save(t);
        int cols = t->cols;
        int rows = t->rows;
        t->cols = t->scr.cols;
        t->rows = t->scr.rows;
        /* A resize on the alternate screen reflows the normal screen here and
         * requires the normal screen's cursor position. */
        t->cursor_x = t->normal_saved_cursor.x;
        t->cursor_y = t->normal_saved_cursor.y;
        t->edge = t->normal_saved_cursor.edge;
        if (cols != t->cols || rows != t->rows)
            wsap_vtcore_resize_internal(t, cols, rows);
        if (cursor) {
            wsap_vtcore_cursor_apply(t, &t->normal_saved_cursor);
        } else {
            t->cursor_x = now.x < t->cols ? now.x : t->cols - 1;
            t->cursor_y = now.y < t->rows ? now.y : t->rows - 1;
            t->edge = now.edge;
        }
        line_clamp_cursor(t);
    }
    t->view.anchor = (struct view_anchor){0};
    wsap_vtcore_select_clear(t);
    t->full_gen++;
}

static atomic_int tables_state;

static void tables_init(void)
{
    if (atomic_load_explicit(&tables_state, memory_order_acquire) == 2)
        return;
    int expected = 0;
    if (atomic_compare_exchange_strong(&tables_state, &expected, 1)) {
        wsap_vtcore_isa_init();
        wsap_vtcore_text_tables_init();
        atomic_store_explicit(&tables_state, 2, memory_order_release);
        return;
    }
    while (atomic_load_explicit(&tables_state, memory_order_acquire) != 2)
        wsap_vtcore_cpu_relax();
}

bool wsap_vtcore_tables_ready(void)
{
    return atomic_load_explicit(&tables_state, memory_order_relaxed) == 2;
}

static bool name_valid(const char *s)
{
    for (size_t i = 0; s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (i >= 63 || c < 0x20 || c > 0x7e)
            return false;
    }
    return true;
}

struct wsap_vtcore *wsap_vtcore_new(const struct wsap_vtcore_options *opt)
{
    tables_init();
    static const struct wsap_vtcore_options defaults = {0};
    if (!opt)
        opt = &defaults;
    for (size_t i = 0; i < sizeof(opt->reserved) / sizeof(opt->reserved[0]); i++)
        if (opt->reserved[i])
            return NULL;
    if (opt->size.x < 0 || opt->size.y < 0 || opt->size.x > WSAP_VTCORE_MAX_COLS)
        return NULL;
    if (opt->scrollback < 0 || opt->scrollback > WSAP_VTCORE_SCROLLBACK_MAX ||
        (unsigned)opt->cursor_style > WSAP_VTCORE_CURSOR_BAR)
        return NULL;
    const char *name = opt->name && *opt->name ? opt->name : "wsap_vtcore";
    if (!name_valid(name))
        return NULL;
    int cols = opt->size.x == 0 ? 80 : opt->size.x;
    int rows = opt->size.y == 0 ? 24 : opt->size.y;

    struct wsap_vtcore *t = calloc(1, sizeof(*t));
    if (!t)
        return NULL;
    if (!wsap_vtcore_mutex_init(&t->write_lock)) {
        free(t);
        return NULL;
    }
    memcpy(t->name, name, strlen(name) + 1);
    atomic_init(&t->writer_tid, 0);
    t->write_depth = 0;
    t->serial = wsap_vtcore_next_serial();
    t->cols = cols;
    t->rows = rows;
    t->scroll_bottom = rows - 1;
    t->right_margin = cols - 1;
    t->prompt_y = -1;
    t->sb_capacity = opt->scrollback;
    t->cb = opt->callbacks;
    wsap_vtcore_palette_init(&t->palette, &opt->theme);

    t->next_row_uid = 1;
    if (!screen_setup(&t->scr, cols, rows, &t->next_row_uid, true)) {
        wsap_vtcore_mutex_destroy(&t->write_lock);
        free(t);
        return NULL;
    }
    if (!wsap_vtcore_hist_init(&t->hist, t->sb_capacity, 0)) {
        screen_free(&t->scr);
        wsap_vtcore_mutex_destroy(&t->write_lock);
        free(t);
        return NULL;
    }
    t->hist.wrap_cols = (uint16_t)cols;

    t->gstore = wsap_vtcore_gstore_new(t);
    t->view_scratch_cap = cols > 256 ? cols : 256;
    t->view_row_scratch = calloc((size_t)t->view_scratch_cap, sizeof(struct cell));
    t->tabs_cap = cols > 256 ? cols : 256;
    t->tabs = calloc((size_t)((t->tabs_cap + 63) / 64), sizeof(uint64_t));

    if (!t->gstore || !t->view_row_scratch || !t->tabs) {
        wsap_vtcore_free(t);
        return NULL;
    }

    t->cur_fg = WSAP_VTCORE_COLOR_FG;
    t->cur_bg = WSAP_VTCORE_COLOR_BG;
    t->cursor_visible = true;
    t->default_cursor_style = opt->cursor_style;
    t->default_cursor_blink = !opt->cursor_steady;
    t->cursor_style = t->default_cursor_style;
    t->cursor_blink = t->default_cursor_blink;
    t->autowrap = true;
    t->charsets = charset_state_initial();
    t->saved = t->other_saved = wsap_vtcore_saved_cursor_initial();
    memcpy(t->tcap_name, t->name, sizeof(t->name));
    wsap_vtcore_tabs_default(t);
    t->full_gen = 1;
    t->change_gen = 1;
    memset(t->text_width.lo, 0xFF, sizeof(t->text_width.lo));

    return t;
}

void wsap_vtcore_free(struct wsap_vtcore *t)
{
    if (!t)
        return;
    screen_free(&t->scr);
    screen_free(&t->alt_scr);
    screen_free(&t->spare);
    free(t->resize.row.data);
    free(t->resize.rows.data);
    free(t->resize.cells.data);
    free(t->resize.line.data);
    free(t->ascii_ends.data);
    free(t->ascii_tail.data);
    free(t->utf8_scratch.data);
    wsap_vtcore_hist_free(&t->hist);
    wsap_vtcore_hist_view_free(&t->view);
    free(t->view_row_scratch);
    free(t->tabs);
    wsap_vtcore_osc_cleanup(t);
    wsap_vtcore_kitty_abort(t);
    wsap_vtcore_graphics_history_free(t);
    wsap_vtcore_marks_free(t);
    wsap_vtcore_style_free(t);
    wsap_vtcore_gstore_free(t->gstore);
    wsap_vtcore_snapshot_free(t->held);
    wsap_vtcore_mutex_destroy(&t->write_lock);
    free(t);
}

struct reflow_out {
    uint64_t uid;
    uint32_t version;
    int len;
    int32_t mark_status;
    bool wrapped;
    uint8_t size;
    uint8_t mark_flags;
    uint8_t mark_state;
};

static inline struct mark_info reflow_out_mark(const struct reflow_out *o)
{
    return (struct mark_info){
        .status = o->mark_status,
        .flags = o->mark_flags,
        .state = o->mark_state,
    };
}

static inline void reflow_out_put_mark(struct reflow_out *o, struct mark_info mark)
{
    o->mark_status = mark.status;
    o->mark_flags = mark.flags;
    o->mark_state = mark.state;
}

struct reflow_target {
    struct cell *cells;
    struct reflow_out *out;
    struct cell *out_cells;
    struct grow_buf *out_buf, *cells_buf;
    int cols, rows;
    int x;
    int count;
    int out_cap;
    int cursor_x, cursor_y, saved_x, saved_y, prompt_y;
    uint64_t uid;
    uint32_t version;
    /* The marks of the rows in progress, and the marks that wait for the next
     * source row. A mark joins the row that holds the first cell of its source
     * row. */
    struct mark_info mark, mark_next;
    bool cursor_set, saved_set, prompt_set, pending_wrap;
    /* The line size (RF_LINE_SIZE bits) of the row that the next call to
     * reflow_target_end_row finishes. */
    uint8_t size;
};

static void trim_reflow_buffer(struct grow_buf *b, size_t need)
{
    /* Keep one extra doubling for nearby drag sizes. A large resize should
     * not pin the staging buffers after the window shrinks. */
    if (b->cap > 256 && b->cap / 4 > need) {
        free(b->data);
        *b = (struct grow_buf){0};
    }
}

static void trim_reflow_buffers(struct wsap_vtcore *t)
{
    size_t rows = t->rows < 16 ? 32 : (size_t)t->rows + 16;
    size_t row_bytes = (size_t)t->cols * sizeof(struct cell);
    trim_reflow_buffer(&t->resize.row, row_bytes);
    trim_reflow_buffer(&t->resize.rows, rows * sizeof(struct reflow_out));
    trim_reflow_buffer(&t->resize.cells, rows * row_bytes);
    trim_reflow_buffer(&t->resize.line, 2 * row_bytes);
}

static inline struct cell *reflow_out_row_cells(const struct reflow_target *r, int i)
{
    return r->out_cells + (size_t)i * (size_t)r->cols;
}

static bool reflow_target_end_row(struct reflow_target *r, bool wrapped)
{
    if (r->count == r->out_cap) {
        int cap = r->out_cap ? r->out_cap * 2 : (r->rows + 16 < 32 ? 32 : r->rows + 16);
        struct reflow_out *out = grow(r->out_buf, (size_t)cap * sizeof(struct reflow_out));
        if (!out)
            return false;
        r->out = out;
        struct cell *cells = grow(r->cells_buf, (size_t)cap * (size_t)r->cols * sizeof(struct cell));
        if (!cells)
            return false;
        r->out_cells = cells;
        r->out_cap = cap;
    }
    int idx = r->count++;
    struct reflow_out *dst = &r->out[idx];
    struct cell *dst_cells = reflow_out_row_cells(r, idx);
    int len = r->x > r->cols ? r->cols : r->x;
    memcpy(dst_cells, r->cells, (size_t)len * sizeof(struct cell));
    dst->len = len;
    dst->wrapped = wrapped;
    dst->size = r->size;
    dst->uid = r->uid;
    dst->version = r->version;
    r->size = 0;
    r->uid = 0;
    reflow_out_put_mark(dst, r->mark);
    r->mark = (struct mark_info){0};
    r->x = 0;
    return true;
}

static inline void reflow_place_mark(struct reflow_target *r)
{
    if (WSAP_VTCORE_EXPECT(r->mark_next.flags != 0, 0)) {
        mark_merge(&r->mark, r->mark_next);
        r->mark_next = (struct mark_info){0};
    }
}

static bool reflow_append_span(struct reflow_target *r, const struct cell *cells,
                               int len, int cursor, int saved)
{
    for (int i = 0; i < len;) {
        if (r->x == r->cols) {
            if (!reflow_target_end_row(r, true))
                return false;
            continue;
        }
        int room = r->cols - r->x;
        int take = len - i < room ? len - i : room;
        if (i + take < len && (cells[i + take].flags & CELL_TRAIL)) {
            if (--take == 0) {
                r->cells[r->x] = (struct cell){' ', WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG, CELL_WRAP_PAD, 0};
                r->x++;
                if (!reflow_target_end_row(r, true))
                    return false;
                continue;
            }
        }
        if (cursor >= i && cursor < i + take) {
            r->cursor_x = r->x + (cursor - i);
            r->cursor_y = r->count;
            r->cursor_set = true;
            r->pending_wrap = false;
        }
        if (saved >= i && saved < i + take) {
            r->saved_x = r->x + (saved - i);
            r->saved_y = r->count;
            r->saved_set = true;
        }
        reflow_place_mark(r);
        memcpy(r->cells + r->x, cells + i, (size_t)take * sizeof(*cells));
        r->x += take;
        i += take;
    }
    return true;
}

static bool reflow_append_wide(struct reflow_target *r, const struct cell *cells, int len,
                               int cursor, int saved)
{
    for (int i = 0; i < len;) {
        if (cells[i].flags & (CELL_WRAP_PAD | CELL_TRAIL)) {
            int at = (cells[i].flags & CELL_TRAIL) && r->x > 0 ? r->x - 1 : r->x;
            if (cursor == i) {
                r->cursor_x = at;
                r->cursor_y = r->count;
                r->cursor_set = true;
                r->pending_wrap = false;
            }
            if (saved == i) {
                r->saved_x = at;
                r->saved_y = r->count;
                r->saved_set = true;
            }
            i++;
            continue;
        }
        int source = (cells[i].flags & CELL_WIDE) && i + 1 < len &&
                     (cells[i + 1].flags & CELL_TRAIL) ? 2 : 1;
        int n = (cells[i].flags & CELL_WIDE) && r->cols > 1 ? 2 : 1;
        if (r->x + n > r->cols) {
            if (r->x < r->cols) {
                r->cells[r->x] = (struct cell){' ', WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG, CELL_WRAP_PAD, 0};
                r->x++;
            }
            if (!reflow_target_end_row(r, true))
                return false;
        }
        if (cursor >= i && cursor < i + source) {
            r->cursor_x = r->x + (cursor - i < n ? cursor - i : 0);
            r->cursor_y = r->count;
            r->cursor_set = true;
            r->pending_wrap = false;
        }
        if (saved >= i && saved < i + source) {
            r->saved_x = r->x + (saved - i < n ? saved - i : 0);
            r->saved_y = r->count;
            r->saved_set = true;
        }
        reflow_place_mark(r);
        write_cell_span(r->cells, r->x, cells[i], n);
        r->x += n;
        i += source;
    }
    return true;
}

static bool reflow_append(struct reflow_target *r, const struct cell *cells, int len,
                          int cursor, int saved)
{
    bool has_wide = false;
    const uint16_t wide_flags = CELL_WIDE | CELL_TRAIL | CELL_WRAP_PAD;
    int i = 0;
    for (; i + 4 <= len; i += 4) {
        if ((cells[i].flags | cells[i + 1].flags | cells[i + 2].flags | cells[i + 3].flags) & wide_flags) {
            has_wide = true;
            break;
        }
    }
    if (!has_wide) {
        for (; i < len; i++) {
            if (cells[i].flags & wide_flags) {
                has_wide = true;
                break;
            }
        }
    }
    bool ok = has_wide ? reflow_append_wide(r, cells, len, cursor, saved)
                       : reflow_append_span(r, cells, len, cursor, saved);
    if (!ok)
        return false;

    if (cursor == len) {
        r->cursor_x = r->x == r->cols ? r->cols - 1 : r->x;
        r->cursor_y = r->count;
        r->pending_wrap = (r->x == r->cols);
        r->cursor_set = true;
    }
    if (saved == len) {
        r->saved_x = r->x == r->cols ? r->cols - 1 : r->x;
        r->saved_y = r->count;
        r->saved_set = true;
    }
    return true;
}

/* History stores a wide glyph as two cells even on a one-column screen.
 * A pad before a wide glyph belongs to the display only. */
static uint32_t history_row_cells(const struct cell *cells, int len, int cols)
{
    while (len && (cells[len - 1].flags & CELL_WRAP_PAD))
        len--;
    if (cols == 1 && len && (cells[0].flags & CELL_WIDE))
        return 2;
    return (uint32_t)len;
}

static uint8_t resized_row_flags(const struct cell *cells, int len)
{
    uint16_t flags = 0;
    uint32_t text = 0;
    int x = 0;
#if defined(__aarch64__) && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    if (len >= 4) {
        uint32x4_t acc0 = vdupq_n_u32(0), acc1 = vdupq_n_u32(0);
        for (; x + 8 <= len; x += 8) {
            uint32x4x4_t a = vld1q_u32_x4((const uint32_t *)(const void *)(cells + x));
            uint32x4x4_t b = vld1q_u32_x4((const uint32_t *)(const void *)(cells + x + 4));
            acc0 = vorrq_u32(acc0, vorrq_u32(vorrq_u32(a.val[0], a.val[1]),
                                             vorrq_u32(a.val[2], a.val[3])));
            acc1 = vorrq_u32(acc1, vorrq_u32(vorrq_u32(b.val[0], b.val[1]),
                                             vorrq_u32(b.val[2], b.val[3])));
        }
        acc0 = vorrq_u32(acc0, acc1);
        for (; x + 4 <= len; x += 4) {
            uint32x4x4_t a = vld1q_u32_x4((const uint32_t *)(const void *)(cells + x));
            acc0 = vorrq_u32(acc0, vorrq_u32(vorrq_u32(a.val[0], a.val[1]),
                                             vorrq_u32(a.val[2], a.val[3])));
        }
        text = vgetq_lane_u32(acc0, 0);
        flags = (uint16_t)vgetq_lane_u32(acc0, 3);
    }
#endif
    for (; x < len; x++) {
        flags |= cells[x].flags;
        text |= cells[x].c;
    }
    return RF_TAIL_PADDED | ((flags & CELL_WIDE) ? RF_WIDE : 0) |
           (wsap_vtcore_grapheme_is_handle(text) ? RF_CLUSTER : 0);
}

struct reflow_join {
    int rows;
    uint64_t first_cell;
};

static uint64_t history_end_cell(const struct hist *h, uint64_t id)
{
    return wsap_vtcore_hist_line_cells(h, id) + (id == h->base_cell_id ? h->base_cell : 0);
}

/* Only the last segment at the new width can join a live row. Leave the
 * prefix compressed, including its marks, until the new grid is ready. */
static struct reflow_join reflow_append_open_line(struct wsap_vtcore *t, struct reflow_target *r)
{
    const struct hist *h = &t->hist;
    uint64_t id = hist_end_id(h) - 1;
    int rows = wsap_vtcore_hist_line_rows(h, id, r->cols);
    r->x = wsap_vtcore_hist_decode_segment(h, id, rows - 1, r->cols, r->cells, t->gstore);
    uint32_t cells = history_row_cells(r->cells, r->x, r->cols);
    return (struct reflow_join){ .rows = rows, .first_cell = history_end_cell(h, id) - cells };
}

/* At most one line will be shortened. Reserve its style runs before
 * removing any rows or marks, so failure leaves both screens intact. */
static int prepare_history_pull(struct hist *h, int cols, int want, int joined_rows, int push)
{
    int pull = 0;
    uint64_t cut = hist_end_id(h);
    for (uint64_t id = cut; (joined_rows || pull < want) && id > hist_first_id(h);) {
        id--;
        int rows = joined_rows ? joined_rows - 1 : wsap_vtcore_hist_line_rows(h, id, cols);
        joined_rows = 0;
        if (rows > want - pull) {
            cut = id;
            pull = want;
            break;
        }
        pull += rows;
    }
    return wsap_vtcore_hist_prepare_reflow(h, cut, cols, push) ? pull : -1;
}

static void pull_history_rows(struct wsap_vtcore *t, struct screen *dst_scr, int slot,
                              struct reflow_join join)
{
    struct hist *h = &t->hist;
    int cols = dst_scr->cols;
    while (join.rows || slot > 0) {
        uint64_t id = hist_end_id(h) - 1;
        int end = join.rows ? join.rows - 1 : wsap_vtcore_hist_line_rows(h, id, cols);
        int take = slot < end ? slot : end;
        int first = end - take;
        bool open = hist_is_open(h);
        slot -= take;
        for (int seg = first; seg < end; seg++) {
            struct srow *dst = &dst_scr->slot[slot + seg - first];
            int got = wsap_vtcore_hist_decode_segment(h, id, seg, cols, dst->cells, t->gstore);
            bool wrapped = seg + 1 < end || open;
            if (got < cols) {
                fill_cells(dst->cells + got, cols - got, WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG);
                if (wrapped) {
                    set_cells_wrap_pad(dst->cells + got, cols - got);
                    got = cols;
                }
            }
            dst->kind = ROW_CELLS;
            dst->len = (uint16_t)got;
            dst->flags = (wrapped ? RF_WRAPPED : 0) | resized_row_flags(dst->cells, got);
            dst->version = 1;
            uint64_t image_uid = wsap_vtcore_graphics_history_row(t, id, seg, cols);
            dst->uid = image_uid ? image_uid | GRAPHICS_ROW_BIT : ++t->next_row_uid;
        }
        /* Decode forward to reuse the iterator, then move marks backward
         * by cell offset without scanning the history prefix per mark. */
        uint64_t last = history_end_cell(h, id);
        uint64_t cell = join.rows ? join.first_cell : last;
        for (int i = slot + take; i > slot;) {
            struct srow *dst = &dst_scr->slot[--i];
            cell -= history_row_cells(dst->cells, dst->len, cols);
            if (t->marks)
                wsap_vtcore_marks_row_put(t, dst, wsap_vtcore_marks_hist_take(t, id, cell));
        }
        wsap_vtcore_graphics_history_cut(t, id, cell);
        if (!first)
            wsap_vtcore_hist_pop_line(h, NULL, 0, t->gstore);
        else
            wsap_vtcore_hist_pop_tail_cells(h, last - cell, NULL, t->gstore);
        join = (struct reflow_join){0};
    }
}

/* Selection offsets count display cells. On a one-column screen a wide
 * glyph takes one display cell and two natural cells. Use that screen for
 * both conversions, before leaving it and after entering it. */
static uint32_t one_column_offset(const struct wsap_vtcore *t, struct wsap_vtcore_sel_point pt,
                                  bool grow, bool inclusive_end)
{
    const struct hist *h = &t->hist;
    uint64_t id = pt.line_id;
    uint64_t cells = wsap_vtcore_hist_line_cells(h, id);
    uint64_t glyphs = cells - wsap_vtcore_hist_line_wide(h, id);
    uint64_t from = grow ? glyphs : cells;
    uint64_t to = grow ? cells : glyphs;
    if (pt.cell_off < from) {
        if (cells == glyphs)
            return pt.cell_off;
        uint64_t base = id == h->base_cell_id ? h->base_cell : 0;
        if (!grow)
            return (uint32_t)wsap_vtcore_hist_cell_segment(h, id, base + pt.cell_off, 1);
        int seg = (int)pt.cell_off + inclusive_end;
        return (uint32_t)(wsap_vtcore_hist_segment_cell(h, id, seg, 1) - base - inclusive_end);
    }
    struct line_pos pos = screen_top_line(t);
    for (int y = 0; y < t->rows && pos.id <= id; y++) {
        const struct srow *row = screen_row_at(&t->scr, y);
        if (pos.id == id) {
            int width = row->len && (row->cells[0].flags & CELL_WIDE) ? 2 : 1;
            from += grow ? 1 : width;
            int span = grow ? width : 1;
            if (pt.cell_off < from)
                return (uint32_t)to + (inclusive_end ? span - 1 : 0);
            to += span;
        }
        pos = line_pos_next(pos, row);
    }
    return (uint32_t)(to + pt.cell_off - from);
}

static void reflow_selection(struct wsap_vtcore *t, bool grow)
{
    if (t->selection) {
        t->sel_start.cell_off = one_column_offset(t, t->sel_start, grow, false);
        t->sel_end.cell_off = one_column_offset(t, t->sel_end, grow, true);
    }
    if (t->sel_anchor_first.cell_off)
        t->sel_anchor_first.cell_off = one_column_offset(t, t->sel_anchor_first, grow, false);
    if (t->sel_anchor_last.cell_off)
        t->sel_anchor_last.cell_off = one_column_offset(t, t->sel_anchor_last, grow, false);
}

static bool resize_target(struct wsap_vtcore *t, struct screen *out, int cols, int rows,
                          const struct screen *from)
{
    *out = t->spare;
    t->spare = (struct screen){ 0 };
    if (!screen_setup(out, cols, rows, &t->next_row_uid, false)) {
        t->spare = *out;
        return false;
    }
    out->top_id = from->top_id;
    out->top_seg = from->top_seg;
    return true;
}

static void copy_srow_resized(struct srow *dst, struct srow *src, int old_cols, int cols,
                              struct gstore *g)
{
    int new_len = src->len < cols ? src->len : cols;
    if (src->kind == ROW_TEXT && src->len <= cols &&
        (size_t)src->text.text_len + (size_t)(cols - src->text.cells) + 16 <= TEXT_ROW_BYTES(cols)) {
        struct text_row *d = &dst->text;
        const struct text_row *s = &src->text;
        memcpy(d->text, s->text, s->text_len);
        memcpy(d->runs.data, s->runs.data, s->runs.len);
        d->text_len = s->text_len;
        d->cells = s->cells;
        d->wide = s->wide;
        d->fill_to = s->fill_to < cols ? s->fill_to : (uint16_t)cols;
        d->fill_fg = s->fill_fg;
        d->fill_bg = s->fill_bg;
        d->flags = s->flags;
        d->start = s->start;
        d->runs.len = s->runs.len;
        d->runs.base = s->runs.base;
        d->runs.pen = s->runs.pen;
        d->runs.count = s->runs.count;
        dst->kind = ROW_TEXT;
        /* cells_slab is uninitialized when fill_slab is false. */
        dst->flags = (uint8_t)(src->flags & (RF_WRAPPED | RF_WIDE | RF_CLUSTER | RF_MARKS));
    } else {
        srow_settle(src, old_cols, g);
        if (new_len > 0)
            memcpy(dst->cells, src->cells, (size_t)new_len * sizeof(struct cell));
        if (cols < old_cols && new_len == cols) {
            if (src->flags & RF_WIDE)
                repair_wide_row(dst->cells, cols - 1, cols, cols, new_len);
        } else if (old_cols == 1 && cols > 1 && new_len && (dst->cells[0].flags & CELL_WIDE)) {
            /* A one-column grid keeps the lead cell without its continuation. */
            write_cell_span(dst->cells, 0, dst->cells[0], 2);
            new_len = 2;
        }
        if (new_len < cols)
            fill_cells(dst->cells + new_len, cols - new_len, WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG);
        dst->kind = ROW_CELLS;
        dst->flags = (uint8_t)((src->flags & (RF_WRAPPED | RF_WIDE | RF_CLUSTER | RF_LINE_SIZE | RF_MARKS)) |
                              RF_TAIL_PADDED);
    }
    dst->len = (uint16_t)new_len;
    dst->uid = src->uid;
    dst->version = src->version + 1;
}

/* The inactive alternate screen has no scrollback. Resize it on demand
 * so a normal-screen resize still touches only the normal screen. */
static bool resize_inactive_screen(struct wsap_vtcore *t)
{
    struct screen *old = &t->alt_scr, resized;
    if (!resize_target(t, &resized, t->cols, t->rows, old))
        return false;
    for (int y = 0; y < old->rows && y < t->rows; y++)
        copy_srow_resized(&resized.slot[y], screen_get_row(old, y), old->cols, t->cols, t->gstore);
    t->spare = *old;
    *old = resized;
    return true;
}

static bool wsap_vtcore_resize_internal(struct wsap_vtcore *t, int cols, int rows)
{
    wsap_vtcore_gstore_pin(t->gstore);
    struct screen new_scr;

    if (t->alternate || cols == t->scr.cols) {
        struct screen *active_scr = &t->scr;
        int old_cols = active_scr->cols;
        int old_rows = active_scr->rows;

        if (!resize_target(t, &new_scr, cols, rows, active_scr)) {
            wsap_vtcore_gstore_unpin(t->gstore);
            return false;
        }

        if (rows < old_rows && t->cursor_y >= rows) {
            int shift = t->cursor_y - rows + 1;
            if (screen_has_history(t)) {
                int push = 0;
                for (int i = 0; i < shift; i++) {
                    const struct srow *row = screen_row_at(active_scr, i);
                    push += row->len || (row->flags & RF_WRAPPED);
                }
                if (!wsap_vtcore_hist_prepare_reflow(&t->hist, hist_end_id(&t->hist), cols, push))
                    goto reflow_failed;
            }
            for (int i = 0; i < shift; i++)
                wsap_vtcore_screen_scroll_up(t);
            t->cursor_y -= shift;
            t->saved.y = t->saved.y >= shift ? t->saved.y - shift : 0;
        }
        new_scr.top_id = active_scr->top_id;
        new_scr.top_seg = active_scr->top_seg;

        int pull = 0;
        if (rows > old_rows && !t->alternate) {
            pull = prepare_history_pull(&t->hist, cols, rows - old_rows, 0, 0);
            if (pull < 0)
                goto reflow_failed;
            pull_history_rows(t, &new_scr, pull, (struct reflow_join){0});
        }

        int y = pull;
        int p_curr = active_scr->top;
        for (int i = 0; i < old_rows && y < rows; i++, y++) {
            struct srow *old_r = &active_scr->slot[p_curr];
            srow_materialize_text(old_r);
            p_curr = (p_curr + 1 == old_rows) ? 0 : p_curr + 1;
            copy_srow_resized(&new_scr.slot[y], old_r, old_cols, cols, t->gstore);
        }
        int first_new = y;

        t->spare = *active_scr;
        *active_scr = new_scr;
        t->cols = cols;
        t->rows = rows;

        if (rows != old_rows) {
            for (y = first_new; y < rows; y++)
                erase_row(t, phys_row(t, y));
            t->cursor_y += pull;
            t->saved.y += pull;
            if (!t->alternate && t->prompt_y >= 0)
                t->prompt_y += pull;
        }

        if (cols != old_cols)
            t->edge = EDGE_NONE;
        if (t->cursor_x >= cols) t->cursor_x = cols - 1;
        if (t->cursor_y >= rows) t->cursor_y = rows - 1;
        if (t->saved.x >= cols) t->saved.x = cols - 1;
        if (t->saved.y >= rows) t->saved.y = rows - 1;
        if (!t->alternate && t->prompt_y >= rows)
            t->prompt_y = -1;

        reset_margins(t);
        if (!t->alternate)
            wsap_vtcore_hist_view_rewrap(&t->view, &t->hist, cols);
        line_clamp_cursor(t);
        trim_reflow_buffers(t);
        t->serial = wsap_vtcore_next_serial();
        t->full_gen++;
        wsap_vtcore_gstore_unpin(t->gstore);
        return true;
    }

    int old_cols = t->scr.cols;
    int old_rows = t->scr.rows;

    if (!resize_target(t, &new_scr, cols, rows, &t->scr)) {
        wsap_vtcore_gstore_unpin(t->gstore);
        return false;
    }

    int active = old_rows;
    int min_active = t->cursor_y >= t->saved.y ? t->cursor_y + 1 : t->saved.y + 1;
    int p_scan = phys_row(t, old_rows - 1);
    while (active > min_active) {
        const struct srow *sr = &t->scr.slot[p_scan];
        if (sr->len != 0 || (sr->flags & (RF_WRAPPED | RF_LINE_SIZE | RF_MARKS)) != 0)
            break;
        active--;
        p_scan = (p_scan == 0) ? old_rows - 1 : p_scan - 1;
    }

    struct reflow_target r = {
        .cols = cols,
        .rows = rows,
        .cells = grow(&t->resize.row, (size_t)cols * sizeof(struct cell)),
        .out_buf = &t->resize.rows,
        .cells_buf = &t->resize.cells,
    };
    if (!r.cells)
        goto reflow_failed;
    if (!t->prompt_ends)
        t->prompt_y = -1;
    struct reflow_join join = {0};
    if (hist_is_open(&t->hist) && t->prompt_y != 0)
        join = reflow_append_open_line(t, &r);

    int p_src = t->scr.top;
    for (int y = 0; y < active; y++) {
        struct srow *src = &t->scr.slot[p_src];
        srow_materialize_text(src);
        p_src = (p_src + 1 == old_rows) ? 0 : p_src + 1;
        int len = src->len;
        bool wrapped = (src->flags & RF_WRAPPED) != 0;

        if (src->kind != ROW_CELLS)
            srow_settle(src, old_cols, t->gstore);
        const struct cell *cells = src->cells;
        if (WSAP_VTCORE_EXPECT(src->flags & RF_MARKS, 0))
            mark_merge(&r.mark_next, wsap_vtcore_marks_row(t, src));

        /* Rows from the prompt on keep their cells. A double-size row also
         * stays one row, and it takes no cells from the row after it. It still
         * continues a wrapped row before it. */
        bool keep_row = t->prompt_y >= 0 && y >= t->prompt_y;
        uint8_t size = src->flags & RF_LINE_SIZE;
        if (keep_row || size) {
            if (r.x && !reflow_target_end_row(&r, !keep_row))
                goto reflow_failed;
            reflow_place_mark(&r);
            if (y == t->prompt_y) {
                r.prompt_y = r.count;
                r.prompt_set = true;
            }
            if (y == t->cursor_y) {
                r.cursor_y = r.count;
                r.cursor_x = t->cursor_x < cols ? t->cursor_x : cols - 1;
                r.pending_wrap = false;
                r.cursor_set = true;
            }
            if (y == t->saved.y) {
                r.saved_y = r.count;
                r.saved_x = t->saved.x < cols ? t->saved.x : cols - 1;
                r.saved_set = true;
            }
            if (t->graphics_receive) {
                r.uid = src->uid;
                r.version = src->version + 1;
            }
            int keep = len > cols ? cols : len;
            memcpy(r.cells, cells, (size_t)keep * sizeof(struct cell));
            r.x = keep;
            r.size = size;
            if (!reflow_target_end_row(&r, wrapped))
                goto reflow_failed;
            continue;
        }

        if (wrapped && len < old_cols)
            len = old_cols;
        if (y == t->cursor_y) {
            int pos = t->cursor_x + (t->edge == EDGE_WRAP ? 1 : 0);
            if (len < pos)
                len = pos;
        }
        if (y == t->saved.y && len <= t->saved.x)
            len = t->saved.x + 1;

        if (len > src->len && src->len < old_cols && !(src->flags & RF_TAIL_PADDED)) {
            fill_cells(src->cells + src->len, old_cols - src->len,
                       WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG);
            src->flags |= RF_TAIL_PADDED;
        }

        const struct cell *in_cells = cells;
        if (len > old_cols) {
            struct cell *line_buf = grow(&t->resize.line, (size_t)len * sizeof(struct cell));
            if (!line_buf)
                goto reflow_failed;
            memcpy(line_buf, cells, (size_t)old_cols * sizeof(struct cell));
            fill_cells(line_buf + old_cols, len - old_cols, WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG);
            in_cells = line_buf;
        }

        int cur_x = (y == t->cursor_y) ? t->cursor_x + (t->edge == EDGE_WRAP ? 1 : 0) : -1;
        int sav_x = (y == t->saved.y) ? t->saved.x : -1;
        /* A row that maps to one row keeps its graphics anchor. Bump its
         * version because reflow can add padding or clip the row. */
        if (t->graphics_receive && !r.x && !wrapped && len <= cols) {
            r.uid = src->uid;
            r.version = src->version + 1;
        }
        if (!reflow_append(&r, in_cells, len, cur_x, sav_x))
            goto reflow_failed;
        /* An empty row places no cell. Its marks stay on its own row. */
        reflow_place_mark(&r);

        if ((!wrapped || y + 1 == active) && !reflow_target_end_row(&r, false))
            goto reflow_failed;
    }
    if (r.x && !reflow_target_end_row(&r, false))
        goto reflow_failed;

    int visible = rows - (cols > old_cols ? old_rows - active : 0);
    if (visible < 1)
        visible = 1;
    int want = r.count < visible ? visible - r.count : 0;
    int screen_start = r.count > visible ? r.count - visible : 0;
    if (screen_start > r.cursor_y)
        screen_start = r.cursor_y;
    /* Blank lines need neither a text page nor a run buffer. */
    int push = 0;
    for (int i = 0; i < screen_start; i++)
        push += r.out[i].len || r.out[i].wrapped;
    int pull = prepare_history_pull(&t->hist, cols, want, join.rows, push);
    if (pull < 0)
        goto reflow_failed;

    if (old_cols == 1)
        reflow_selection(t, true);
    if (t->prompt_y == 0)
        wsap_vtcore_hist_close_open_line(&t->hist);
    wsap_vtcore_marks_rows_clear(t);
    if (join.rows && t->marks) {
        uint64_t id = hist_end_id(&t->hist) - 1;
        struct mark_info mark = wsap_vtcore_marks_hist_take(t, id, join.first_cell);
        mark_merge(&mark, reflow_out_mark(r.out));
        reflow_out_put_mark(r.out, mark);
    }
    pull_history_rows(t, &new_scr, pull, join);
    wsap_vtcore_hist_set_width(&t->hist, cols);

    for (int i = 0; i < screen_start; i++) {
        struct cell *out = reflow_out_row_cells(&r, i);
        int len = r.out[i].len;
        if (WSAP_VTCORE_EXPECT(r.out[i].size, 0)) {
            /* As on a scroll, the history gets only the visible cells. */
            len = line_visible_len(out, len, cols);
        }
        /* A double-size row keeps its visible length. Other wrapped rows
         * pad to the full width, as a scroll does. */
        int push_len = (r.out[i].wrapped && len < cols && !r.out[i].size) ? cols : len;
        if (push_len > len)
            fill_cells(out + len, push_len - len, WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG);
        struct mark_at at = wsap_vtcore_marks_hist_at(&t->hist);
        wsap_vtcore_hist_push_row(&t->hist, out, push_len, r.out[i].wrapped, t->gstore);
        if (r.out[i].uid & GRAPHICS_ROW_BIT)
            wsap_vtcore_graphics_history_add(t, at.open ? at.end - 1 : at.end, at.cell,
                                              r.out[i].uid & ~GRAPHICS_ROW_BIT);
        wsap_vtcore_marks_hist_add(t, at, reflow_out_mark(&r.out[i]));
    }

    int out_idx = 0;
    for (int i = screen_start; i < r.count && (pull + out_idx) < rows; i++) {
        struct srow *dst = &new_scr.slot[pull + out_idx++];
        int len = r.out[i].len;
        memcpy(dst->cells, reflow_out_row_cells(&r, i), (size_t)len * sizeof(struct cell));
        if (len < cols)
            fill_cells(dst->cells + len, cols - len, WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG);
        dst->kind = ROW_CELLS;
        dst->len = (uint16_t)len;
        dst->flags = (uint8_t)((r.out[i].wrapped ? RF_WRAPPED : 0) | r.out[i].size |
                               resized_row_flags(dst->cells, len));
        dst->version = r.out[i].uid ? r.out[i].version : 1;
        dst->uid = r.out[i].uid ? r.out[i].uid : ++t->next_row_uid;
        wsap_vtcore_marks_row_put(t, dst, reflow_out_mark(&r.out[i]));
    }
    if (t->graphics_receive) {
        /* Trailing blank rows can still hold images. Match them to the
         * blank tail of the new screen rather than the reflow buffer. */
        int tail = pull + out_idx;
        for (int y = active; y < old_rows && tail < rows; y++, tail++) {
            const struct srow *src = screen_row_at(&t->scr, y);
            struct srow *dst = &new_scr.slot[tail];
            dst->uid = src->uid;
            dst->version = src->version + 1;
        }
    }

    t->spare = t->scr;
    t->scr = new_scr;
    t->cols = cols;
    t->rows = rows;
    t->cursor_x = r.cursor_x < cols ? r.cursor_x : cols - 1;
    t->cursor_y = (r.cursor_y - screen_start) + pull;
    if (t->cursor_y < 0) t->cursor_y = 0;
    if (t->cursor_y >= rows) t->cursor_y = rows - 1;
    t->edge = r.pending_wrap && t->autowrap ? EDGE_WRAP : EDGE_NONE;

    if (t->prompt_y >= 0) {
        int new_prompt = (r.prompt_y - screen_start) + pull;
        if (!r.prompt_set || new_prompt >= rows)
            t->prompt_y = -1;
        else
            t->prompt_y = new_prompt > 0 ? new_prompt : 0;
    }

    if (r.saved_set && (r.saved_y - screen_start) + pull < rows) {
        t->saved.x = r.saved_x < cols ? r.saved_x : cols - 1;
        int new_saved_y = (r.saved_y - screen_start) + pull;
        t->saved.y = new_saved_y < 0 ? 0 : new_saved_y;
    } else {
        t->saved.y = rows - 1;
    }
    if (t->saved.x >= cols) t->saved.x = cols - 1;
    if (t->saved.y >= rows) t->saved.y = rows - 1;
    /* A saved wrap follows the last printed cell as the line grows wider. */
    if (t->saved.edge != EDGE_NONE) {
        int right = row_is_double(t, t->saved.y) ? line_last_col(cols) : cols - 1;
        if (t->saved.x < right) {
            if (t->saved.edge == EDGE_WRAP)
                t->saved.x++;
            t->saved.edge = EDGE_NONE;
        }
    }

    reset_margins(t);
    wsap_vtcore_hist_view_rewrap(&t->view, &t->hist, cols);
    line_clamp_cursor(t);
    if (cols == 1)
        reflow_selection(t, false);
    trim_reflow_buffers(t);
    /* Resizing can reclaim history lines and recycle row IDs, so bump the
     * serial to prevent stale cache key matches in reused snapshots. */
    t->serial = wsap_vtcore_next_serial();
    t->full_gen++;
    wsap_vtcore_gstore_unpin(t->gstore);
    return true;

reflow_failed:
    t->spare = new_scr;
    trim_reflow_buffers(t);
    wsap_vtcore_gstore_unpin(t->gstore);
    return false;
}

bool wsap_vtcore_resize(struct wsap_vtcore *t, struct wsap_vtcore_vector2i size)
{
    if (!t)
        return false;
    int cols = size.x;
    int rows = size.y;
    if (cols < 1 || rows < 1 || cols > WSAP_VTCORE_MAX_COLS)
        return false;
    wsap_vtcore_write_begin(t);
    if (cols == t->cols && rows == t->rows) {
        wsap_vtcore_write_end(t);
        return true;
    }

    if (cols > t->view_scratch_cap) {
        int new_cap = cols + 64;
        struct cell *new_scratch = realloc(t->view_row_scratch, (size_t)new_cap * sizeof(struct cell));
        if (!new_scratch) {
            wsap_vtcore_write_end(t);
            return false;
        }
        memset(new_scratch + t->view_scratch_cap, 0, (size_t)(new_cap - t->view_scratch_cap) * sizeof(struct cell));
        t->view_row_scratch = new_scratch;
        t->view_scratch_cap = new_cap;
    }

    if (cols > t->tabs_cap) {
        int old_words = (t->tabs_cap + 63) / 64;
        int new_cap = cols + 64;
        int new_words = (new_cap + 63) / 64;
        uint64_t *new_tabs = (uint64_t *)realloc(t->tabs, (size_t)new_words * sizeof(uint64_t));
        if (!new_tabs) {
            wsap_vtcore_write_end(t);
            return false;
        }
        uint64_t fill = t->custom_tabs ? 0ULL : 0x0101010101010101ULL;
        for (int i = old_words; i < new_words; i++)
            new_tabs[i] = fill;
        t->tabs = new_tabs;
        t->tabs_cap = new_cap;
    }

    bool ok = wsap_vtcore_resize_internal(t, cols, rows);
    /* The held view has the old dimensions; the application redraws on resize. */
    if (ok)
        t->synchronized_output = false;
    if (ok && t->resize_reports)
        wsap_vtcore_report_size(t);
    wsap_vtcore_write_end(t);
    return ok;
}
