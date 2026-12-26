/* Rectangle and column edits: DECFRA, DECERA, DECCRA, and the column shifts
 * of DECIC, DECDC, SL, SR, DECBI, and DECFI.
 */
#include "rect.h"
#include "core.h"
#include "screen.h"

static inline int area_arg(const struct csi *csi, int i)
{
    return i < csi->nparams ? csi->params[i] : 0;
}

static inline int area_min_row(const struct wsap_vtcore *t)
{
    return t->origin_mode ? t->scroll_top : 0;
}

static inline int area_max_row(const struct wsap_vtcore *t)
{
    return t->origin_mode ? t->scroll_bottom : t->rows - 1;
}

static inline int area_min_col(const struct wsap_vtcore *t)
{
    return t->origin_mode && t->lr_margin_mode ? t->left_margin : 0;
}

static inline int area_max_col(const struct wsap_vtcore *t)
{
    int right = t->origin_mode && t->lr_margin_mode ? t->right_margin : t->cols - 1;
    return right < t->cols - 1 ? right : t->cols - 1;
}

/* Parses coordinate parameter i, defaulting to def when zero or absent.
 * Coordinates count from first and clamp to last. */
static inline int area_coord(const struct csi *csi, int i, int def, int first, int last)
{
    int v = area_arg(csi, i);
    v = (v > 0 ? v : def) - 1;
    return v < last - first ? first + v : last;
}

bool wsap_vtcore_area_parse(const struct wsap_vtcore *t, const struct csi *csi, int first,
                            struct area *a)
{
    int row0 = area_min_row(t), row1 = area_max_row(t);
    int col0 = area_min_col(t), col1 = area_max_col(t);
    *a = (struct area){
        .top = area_coord(csi, first, 1, row0, row1),
        .left = area_coord(csi, first + 1, 1, col0, col1),
        .bottom = area_coord(csi, first + 2, INT_MAX, row0, row1),
        .right = area_coord(csi, first + 3, INT_MAX, col0, col1),
    };
    return a->top <= a->bottom && a->left <= a->right;
}

void wsap_vtcore_area_row_span(const struct wsap_vtcore *t, const struct area *a, int y,
                               int *x0, int *x1)
{
    bool stream = t->decsace != 2;
    *x0 = !stream || y == a->top ? a->left : area_min_col(t);
    *x1 = !stream || y == a->bottom ? a->right : area_max_col(t);
}

void wsap_vtcore_sc_decfra(struct wsap_vtcore *t, const struct csi *csi)
{
    /* DEC allows the printable characters of GL and GR only. */
    int ch = area_arg(csi, 0);
    if (!((ch >= 32 && ch <= 126) || (ch >= 160 && ch <= 255)))
        return;
    struct area a;
    if (!wsap_vtcore_area_parse(t, csi, 1, &a))
        return;
    /* The fill takes the SGR attributes with blink and conceal, but not the
     * hyperlink, the underline color, or the protection. */
    struct cell fill = {
        .c = (uint32_t)ch,
        .fg = t->inverse ? t->cur_bg : t->cur_fg,
        .bg = t->inverse ? t->cur_fg : t->cur_bg,
        .flags = (uint16_t)(wsap_vtcore_current_flags(t) & ~CELL_LINK),
        .pad = (uint16_t)(t->cur_pad & (CELL_EXT_BLINK | CELL_EXT_CONCEAL)),
    };
    for (int y = a.top; y <= a.bottom; y++) {
        int p = phys_row(t, y);
        struct cell *cells = row_cells(t, p);
        struct srow *row = &t->scr.slot[p];
        sc_graphics_overwrite(t, row, a.left, y, a.right - a.left + 1);
        if (WSAP_VTCORE_EXPECT(row->flags & RF_WIDE, 0))
            clear_wide_edges(cells, a.left, a.right + 1, row->len);
        wsap_vtcore_row_fill_gap(row, a.left);
        for (int x = a.left; x <= a.right; x++)
            cells[x] = fill;
        if (row->len < a.right + 1)
            row->len = (uint16_t)(a.right + 1);
        row->version++;
    }
}

void wsap_vtcore_sc_decera(struct wsap_vtcore *t, const struct csi *csi)
{
    struct area a;
    if (!wsap_vtcore_area_parse(t, csi, 0, &a))
        return;
    /* Each row is erased as ECH erases it. A wide character cut by an edge
     * loses both halves. */
    for (int y = a.top; y <= a.bottom; y++) {
        int p = phys_row(t, y);
        erase_span(t, p, a.left, a.right + 1);
        t->scr.slot[p].version++;
    }
}

/* Write ext cells of src to columns x0 through x1 of a row. The cells after
 * them become blank, since the source ends there. When the row ends inside
 * the range, its length becomes x0 + ext, so the blank cells do not extend
 * it. */
static void area_put_cells(struct srow *dst, int x0, int x1, const struct cell *src, int ext)
{
    int old_len = dst->len;
    if (ext > 0) {
        wsap_vtcore_row_fill_gap(dst, x0);
        memcpy(dst->cells + x0, src, (size_t)ext * sizeof(struct cell));
    }
    int clear_end = old_len < x1 + 1 ? old_len : x1 + 1;
    if (x0 + ext < clear_end)
        clear_cells_default(dst->cells + x0 + ext, clear_end - (x0 + ext));
    if (old_len <= x1 + 1) {
        int keep = old_len < x0 ? old_len : x0;
        dst->len = (uint16_t)(ext > 0 ? x0 + ext : keep);
    }
}

static void deccra_row(struct wsap_vtcore *t, int sy, int sx, int dy, int dx, int width)
{
    /* Copy the source cells first. The source can be the destination row. */
    struct cell *tmp = t->view_row_scratch;
    int ps = phys_row(t, sy);
    const struct cell *src = row_cells(t, ps);
    const struct srow *srow = &t->scr.slot[ps];
    int ext = srow->len - sx;
    if (ext > width) ext = width;
    if (ext < 0) ext = 0;
    if (ext > 0)
        memcpy(tmp, src + sx, (size_t)ext * sizeof(struct cell));
    uint8_t content = srow->flags & (RF_WIDE | RF_CLUSTER);

    int pd = phys_row(t, dy);
    struct cell *dst = row_cells(t, pd);
    struct srow *drow = &t->scr.slot[pd];
    sc_graphics_overwrite(t, drow, dx, dy, width);
    int old_len = drow->len;
    if (WSAP_VTCORE_EXPECT(drow->flags & RF_WIDE, 0))
        clear_wide_edges(dst, dx, dx + width, old_len);
    area_put_cells(drow, dx, dx + width - 1, tmp, ext);
    if (ext > 0)
        drow->flags |= content;
    /* A row that became shorter no longer continues on the next row. */
    if (drow->len < old_len)
        row_set_wrapped(drow, false);
    /* A wide character cut by an edge of the copied cells loses its other
     * half. */
    if (WSAP_VTCORE_EXPECT(drow->flags & RF_WIDE, 0))
        repair_wide_row(dst, dx - 1, dx + width + 1, t->cols, drow->len);
    drow->version++;
}

void wsap_vtcore_sc_deccra(struct wsap_vtcore *t, const struct csi *csi)
{
    struct area src;
    if (!wsap_vtcore_area_parse(t, csi, 0, &src))
        return;
    /* Ps5 and Ps8 select pages. The core has one page, so the destination
     * comes from Ps6 and Ps7. */
    int row1 = area_max_row(t), col1 = area_max_col(t);
    int top = area_coord(csi, 5, 1, area_min_row(t), row1);
    int left = area_coord(csi, 6, 1, area_min_col(t), col1);
    /* The destination keeps the source size, clipped the same way. */
    int height = src.bottom - src.top + 1, width = src.right - src.left + 1;
    if (height > row1 - top + 1)
        height = row1 - top + 1;
    if (width > col1 - left + 1)
        width = col1 - left + 1;
    /* Copy the rows in an order that reads each source row before a copy
     * writes it. */
    bool up = top > src.top;
    for (int i = 0; i < height; i++) {
        int k = up ? height - 1 - i : i;
        deccra_row(t, src.top + k, src.left, top + k, left, width);
    }
}

void wsap_vtcore_screen_shift_cols(struct wsap_vtcore *t, int x, int count, bool insert)
{
    /* Reuse ICH and DCH for each row, so every row changes as it would there;
     * restore both cursor position and pending wrap afterward. */
    int cx = t->cursor_x, cy = t->cursor_y;
    unsigned char edge = t->edge;
    for (int y = t->scroll_top; y <= t->scroll_bottom; y++) {
        t->cursor_x = x;
        t->cursor_y = y;
        if (insert)
            wsap_vtcore_screen_insert_chars(t, count);
        else
            wsap_vtcore_screen_delete_chars(t, count);
    }
    t->cursor_x = cx;
    t->cursor_y = cy;
    t->edge = edge;
}
