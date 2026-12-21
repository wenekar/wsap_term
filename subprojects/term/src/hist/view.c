#include "view.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>

void wsap_vtcore_hist_view_free(struct hist_view *v)
{
    if (!v)
        return;
    free(v->fenwick);
    free(v->counts);
    *v = (struct hist_view){0};
}

static uint64_t prefix(const struct hist_view *v, uint32_t n)
{
    uint64_t sum = 0;
    for (; n; n &= n - 1)
        sum += v->fenwick[n];
    return sum;
}

static void set_count(struct hist_view *v, uint64_t id, uint32_t count)
{
    uint32_t slot = (uint32_t)id & (v->cap - 1);
    int64_t delta = (int64_t)count - v->counts[slot];
    if (!delta)
        return;
    v->counts[slot] = count;
    v->total_rows = (uint64_t)((int64_t)v->total_rows + delta);
    for (uint32_t i = slot + 1; i <= v->cap; i += i & -i)
        v->fenwick[i] = (uint64_t)((int64_t)v->fenwick[i] + delta);
}

static bool view_matches(const struct hist_view *v, const struct hist *h, int cols)
{
    return v->index_cols == cols && v->epoch == h->index_epoch &&
           v->first_id == hist_first_id(h) && v->end_id == hist_end_id(h) &&
           v->head == h->head && v->tail == h->tail &&
           v->last_cells == (h->lines ? wsap_vtcore_hist_line_cells(h, hist_end_id(h) - 1) : 0);
}

static bool current(const struct hist_view *v, const struct hist *h, int cols)
{
    if (!v->indexed || !view_matches(v, h, cols))
        return false;
    if (h->lines == 0)
        return true;
    return v->cap && v->fenwick && v->counts;
}

static uint32_t index_capacity(uint32_t lines)
{
    return wsap_vtcore_next_pow2_32(lines < 16 ? 16 : lines);
}

void wsap_vtcore_hist_view_trim(struct hist_view *v, const struct hist *h, int cols)
{
    if (!h->lines) {
        wsap_vtcore_hist_view_free(v);
        return;
    }
    if (index_capacity(h->lines) <= v->cap / 4) {
        struct view_anchor anchor = v->anchor;
        wsap_vtcore_hist_view_free(v);
        v->anchor = anchor;
    }
    wsap_vtcore_hist_view_rewrap(v, h, cols);
}

bool wsap_vtcore_hist_view_sync(struct hist_view *v, const struct hist *h, int cols)
{
    if (current(v, h, cols))
        return true;
    uint64_t first = hist_first_id(h), end = hist_end_id(h);
    if (h->lines == 0) {
        free(v->fenwick);
        free(v->counts);
        v->fenwick = NULL;
        v->counts = NULL;
        v->cap = 0;
        v->total_rows = 0;
        v->first_id = first;
        v->end_id = end;
        v->index_cols = cols;
        v->epoch = h->index_epoch;
        v->head = h->head;
        v->tail = h->tail;
        v->last_cells = 0;
        v->indexed = true;
        return true;
    }

    bool rebuild = !v->indexed || v->index_cols != cols || v->epoch != h->index_epoch ||
                   first < v->first_id || first >= v->end_id || end < v->end_id;
    if (!rebuild) {
        uint64_t changed = first - v->first_id + end - v->end_id;
        rebuild = changed > v->cap / 4;
    }
    uint32_t target_cap = index_capacity(h->lines);
    if (target_cap == UINT32_MAX)
        return false;
    bool need_resize = !v->cap || h->lines > v->cap || target_cap <= v->cap / 4;
    if (need_resize) {
        if (h->lines > (UINT32_C(1) << 31))
            return false;
        uint64_t *tree = malloc(((size_t)target_cap + 1) * sizeof(*tree));
        uint32_t *counts = malloc((size_t)target_cap * sizeof(*counts));
        if (!tree || !counts) {
            free(tree);
            free(counts);
            return false;
        }
        free(v->fenwick);
        free(v->counts);
        v->fenwick = tree;
        v->counts = counts;
        v->cap = target_cap;
        rebuild = true;
    }
    if (rebuild) {
        memset(v->counts, 0, (size_t)v->cap * sizeof(*v->counts));
        memset(v->fenwick, 0, ((size_t)v->cap + 1) * sizeof(*v->fenwick));
        for (uint64_t id = first; id < end; id++)
            v->counts[(uint32_t)id & (v->cap - 1)] = (uint32_t)wsap_vtcore_hist_line_estimate(h, id, cols);
        for (uint32_t i = 1; i <= v->cap; i++) {
            v->fenwick[i] += v->counts[i - 1];
            uint32_t parent = i + (i & -i);
            if (parent <= v->cap)
                v->fenwick[parent] += v->fenwick[i];
        }
        v->total_rows = v->fenwick[v->cap];
    } else {
        for (uint64_t id = v->first_id; id < first; id++)
            set_count(v, id, 0);
        if (v->end_id > first && wsap_vtcore_hist_line_cells(h, v->end_id - 1) != v->last_cells)
            set_count(v, v->end_id - 1, (uint32_t)wsap_vtcore_hist_line_estimate(h, v->end_id - 1, cols));
        for (uint64_t id = v->end_id; id < end; id++)
            set_count(v, id, (uint32_t)wsap_vtcore_hist_line_estimate(h, id, cols));
    }
    v->first_id = first;
    v->end_id = end;
    v->index_cols = cols;
    v->epoch = h->index_epoch;
    v->head = h->head;
    v->tail = h->tail;
    v->last_cells = h->lines ? wsap_vtcore_hist_line_cells(h, end - 1) : 0;
    v->indexed = true;
    return true;
}

uint64_t wsap_vtcore_hist_view_rows(const struct hist_view *v, const struct hist *h, int cols)
{
    return view_matches(v, h, cols) ? v->total_rows : wsap_vtcore_hist_estimated_rows(h, cols);
}

static uint64_t before(const struct hist_view *v, uint64_t id)
{
    if (id <= v->first_id)
        return 0;
    uint32_t start = (uint32_t)v->first_id & (v->cap - 1);
    uint32_t stop = start + (uint32_t)(id - v->first_id);
    uint64_t p_start = prefix(v, start);
    if (stop <= v->cap)
        return prefix(v, stop) - p_start;
    return v->total_rows - p_start + prefix(v, stop - v->cap);
}

static uint32_t select_slot(const struct hist_view *v, uint64_t row, int *seg)
{
    uint32_t slot = 0;
    for (uint32_t bit = v->cap >> 1; bit; bit >>= 1) {
        uint32_t next = slot + bit;
        if (v->fenwick[next] <= row) {
            row -= v->fenwick[next];
            slot = next;
        }
    }
    *seg = (int)row;
    return slot;
}

static void indexed_row(const struct hist_view *v, uint64_t row, uint64_t *id, int *seg)
{
    uint32_t start = (uint32_t)v->first_id & (v->cap - 1);
    uint64_t low = prefix(v, start), high = v->total_rows - low;
    uint64_t physical = row < high ? low + row : row - high;
    uint32_t slot = select_slot(v, physical, seg);
    *id = v->first_id + ((slot - start) & (v->cap - 1));
}

bool wsap_vtcore_hist_view_find_row(const struct hist_view *v, const struct hist *h, int row,
                        int cols, uint64_t *id, int *seg)
{
    if (!current(v, h, cols)) {
        if (row < 0)
            return false;
        uint64_t target = (uint64_t)row;
        for (uint64_t line = hist_first_id(h); line < hist_end_id(h); line++) {
            uint64_t count = wsap_vtcore_hist_line_estimate(h, line, cols);
            if (target < count) {
                *id = line;
                *seg = (int)target;
                return true;
            }
            target -= count;
        }
        return false;
    }
    uint64_t total = v->total_rows;
    if (row < 0 || (uint64_t)row >= total)
        return false;
    indexed_row(v, (uint64_t)row, id, seg);
    return true;
}

static int rows_as_int(uint64_t rows)
{
    return rows > INT_MAX ? INT_MAX : (int)rows;
}

int wsap_vtcore_hist_view_scroll_offset(const struct hist_view *v, const struct hist *h, int cols)
{
    if (!v->anchor.active || !h->lines)
        return 0;
    uint64_t id = v->anchor.line_id;
    if (id < hist_first_id(h))
        return rows_as_int(wsap_vtcore_hist_view_rows(v, h, cols));
    if (id >= hist_end_id(h))
        return 0;
    int seg = v->cols == cols ? (int)v->anchor.seg :
              wsap_vtcore_hist_cell_segment(h, id, v->anchor.cell, cols);
    uint64_t rows = 0;
    if (current(v, h, cols))
        rows = v->total_rows - before(v, id);
    else
        for (; id < hist_end_id(h); id++)
            rows += wsap_vtcore_hist_line_estimate(h, id, cols);
    return rows > (uint64_t)seg ? rows_as_int(rows - seg) : 0;
}

void wsap_vtcore_hist_view_note_push(struct hist_view *v, const struct hist *h, int cols)
{
    if (!v->anchor.active)
        return;
    if (v->anchor.line_id < hist_first_id(h))
        v->anchor = (struct view_anchor){ .line_id = hist_first_id(h), .active = true };
    uint64_t base = wsap_vtcore_hist_segment_cell(h, v->anchor.line_id, 0, cols);
    if (v->anchor.base_cell != base) {
        if (v->anchor.cell < base)
            v->anchor.cell = base;
        v->anchor.seg = (uint32_t)wsap_vtcore_hist_cell_segment(h, v->anchor.line_id, v->anchor.cell, cols);
        v->anchor.base_cell = base;
    }
}

void wsap_vtcore_hist_view_rewrap(struct hist_view *v, const struct hist *h, int cols)
{
    wsap_vtcore_hist_view_note_push(v, h, cols);
    if (v->anchor.active) {
        if (v->anchor.line_id >= hist_end_id(h))
            v->anchor = (struct view_anchor){0};
        else
            v->anchor.seg = (uint32_t)wsap_vtcore_hist_cell_segment(h, v->anchor.line_id, v->anchor.cell, cols);
    }
    v->cols = cols;
    v->index_cols = 0;
}

void wsap_vtcore_hist_view_scroll_to(struct hist_view *v, const struct hist *h, int cols, int offset)
{
    if (offset <= 0 || cols <= 0 || !h->lines) {
        v->anchor = (struct view_anchor){0};
        return;
    }
    uint64_t total = wsap_vtcore_hist_view_rows(v, h, cols);
    if ((uint64_t)offset > total)
        offset = rows_as_int(total);
    uint64_t id;
    int seg;
    uint64_t row = total - offset;
    if (row > INT_MAX || !wsap_vtcore_hist_view_find_row(v, h, (int)row, cols, &id, &seg))
        return;
    v->anchor = (struct view_anchor){ .line_id = id, .seg = (uint32_t)seg,
        .cell = wsap_vtcore_hist_segment_cell(h, id, seg, cols),
        .base_cell = wsap_vtcore_hist_segment_cell(h, id, 0, cols), .active = true };
    v->cols = cols;
}

void wsap_vtcore_hist_view_scroll(struct hist_view *v, const struct hist *h, int cols, int lines)
{
    if (!lines || cols <= 0 || !h->lines)
        return;
    uint64_t id;
    int64_t seg;
    if (v->anchor.active) {
        id = v->anchor.line_id;
        if (id < hist_first_id(h))
            id = hist_first_id(h);
        if (id >= hist_end_id(h))
            id = hist_end_id(h) - 1;
        seg = v->cols == cols ? (int64_t)v->anchor.seg : wsap_vtcore_hist_cell_segment(h, id, v->anchor.cell, cols);
    } else {
        if (lines < 0)
            return;
        id = hist_end_id(h) - 1;
        seg = wsap_vtcore_hist_line_rows(h, id, cols);
    }
    seg -= (int64_t)lines;
    if (lines > 0) {
        while (seg < 0 && id > hist_first_id(h))
            seg += wsap_vtcore_hist_line_rows(h, --id, cols);
        if (seg < 0)
            seg = 0;
    } else {
        for (;;) {
            int count = wsap_vtcore_hist_line_rows(h, id, cols);
            if (seg < count)
                break;
            seg -= count;
            if (++id == hist_end_id(h)) {
                v->anchor = (struct view_anchor){0};
                return;
            }
        }
    }
    v->anchor = (struct view_anchor){ .line_id = id, .seg = (uint32_t)seg,
        .cell = wsap_vtcore_hist_segment_cell(h, id, (int)seg, cols),
        .base_cell = wsap_vtcore_hist_segment_cell(h, id, 0, cols), .active = true };
    v->cols = cols;
}

bool wsap_vtcore_hist_view_row_pos(const struct hist_view *v, const struct hist *h, int cols,
                                  int screen_rows, int y, struct hist_view_pos *pos)
{
    if (!v->anchor.active || !h->lines) {
        pos->screen_y = y;
        return false;
    }
    uint64_t id = v->anchor.line_id;
    int seg = v->cols == cols ? (int)v->anchor.seg :
              wsap_vtcore_hist_cell_segment(h, id, v->anchor.cell, cols);
    if (id < hist_first_id(h)) {
        id = hist_first_id(h);
        seg = 0;
    }
    int64_t target = (int64_t)seg + y;
    if (id < hist_end_id(h) && target >= 0 && current(v, h, cols)) {
        if ((uint64_t)target < hist_view_line_rows(v, id)) {
            pos->id = id;
            pos->seg = (int)target;
            return true;
        }
        uint64_t row = before(v, id) + (uint64_t)target;
        if (row < v->total_rows) {
            indexed_row(v, row, &pos->id, &pos->seg);
            return true;
        }
        target = (int64_t)(row - v->total_rows);
    } else {
        /* A lookup between a feed and the next snapshot can precede the
         * index update. Walk forward from the anchor in that case. */
        for (; id < hist_end_id(h); id++) {
            int count = wsap_vtcore_hist_line_rows(h, id, cols);
            if (target < count) {
                pos->id = id;
                pos->seg = (int)target;
                return true;
            }
            target -= count;
        }
    }
    pos->screen_y = target < screen_rows ? (int)target : screen_rows - 1;
    return false;
}
