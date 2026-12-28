#include <stdlib.h>
#include <string.h>

#include "terminal/internal.h"
#include "terminal/render/term_render.h"
#include <wui_tk/dpi.h>

wui_tk_scroll_metrics terminal_scroll_metrics(struct wsap_vtcore *term)
{
    wsap_vtcore_lock(term);
    struct wsap_vtcore_scrollback sb = wsap_vtcore_scrollback(term);
    int rows = wsap_vtcore_size(term).y;
    wsap_vtcore_unlock(term);
    return (wui_tk_scroll_metrics){
        .history_lines = sb.total,
        .visible_lines = rows,
        .view_offset = sb.offset,
    };
}

bool terminal_cursor_visible(const struct terminal *t, uint64_t now_ms)
{
    if (!t || !t->session.term)
        return false;
    const struct wsap_vtcore_view *view = wsap_vtcore_snapshot_view(t->snapshot);
    if (!view || !view->cursor.visible)
        return false;
    if (!t->focused || !view->cursor.blink)
        return true;
    uint64_t last_key = session_last_keystroke_ms(&t->session);
    uint64_t elapsed = last_key > 0 && now_ms >= last_key ? now_ms - last_key : now_ms;
    return (elapsed / 500) % 2 == 0;
}

void terminal_show_scrollbar(struct terminal *t)
{
    if (t)
        wui_tk_scrollview_flash(t->scrollview);
}

void terminal_update_ime(struct terminal *t)
{
    wui_tk_yasl_window *w = t->window;
    const struct wsap_vtcore_view *view = wsap_vtcore_snapshot_view(t->snapshot);
    if (!w || !view)
        return;
    int ch = terminal_font_metrics(t)->cell_h;
    /* Snapshot coordinates include scrollback. Keep the IME at the live
     * cursor row when the viewport has scrolled past that cursor. */
    int row = view->cursor.pos.y;
    if (row < 0 || row >= view->size.y)
        row -= view->scroll_offset;
    int cw = terminal_row_cell_width(t, row);
    wui_tk_vec2i pos = wui_tk_vec2i_add(
        wui_tk_rect2i_pos(terminal_view_rect(t)),
        wui_tk_vec2i_make(view->cursor.pos.x * cw, row * ch));
    wui_tk_rect2i caret = wui_tk_rect2i_from_pos_size(
        pos, wui_tk_vec2i_make(cw, ch));
    int begin = -1, end = -1;
    struct yasl_surface *s = wui_tk_yasl_window_surface(w);
    if (s) {
        float scale = wui_tk_yasl_ui_display_scale(w, NULL);
        if (t->ime_scale != scale || !wui_tk_rect2i_eq(t->ime_caret, caret)) {
            t->ime_scale = scale;
            t->ime_caret = caret;
            wui_tk_rect2f logical = wui_tk_rect_from_px(scale, caret);
            yasl_surface_set_text_input(s, &(struct yasl_text_input){
                .purpose = YASL_TEXT_NORMAL,
                .text = "",
                .caret_x = logical.x,
                .caret_y = logical.y,
                .caret_width = logical.width,
                .caret_height = logical.height,
            });
        }
        begin = wui_tk_yasl_window_ime_preedit_begin(w);
        end = wui_tk_yasl_window_ime_preedit_end(w);
    }
    terminal_view_set_preedit(t, wui_tk_yasl_window_ime_preedit(w), begin, end, caret,
                              view->palette[WSAP_VTCORE_PALETTE_FG],
                              view->palette[WSAP_VTCORE_PALETTE_BG]);
}

static bool row_has_blink(const struct wsap_vtcore_cell *cells, int cols)
{
    if (!cells)
        return false;
    for (int x = 0; x < cols; x++) {
        if (cells[x].attrs & WSAP_VTCORE_ATTR_BLINK)
            return true;
    }
    return false;
}

/* Scans only rows whose content key changed since the last frame, rotating the
 * per-row cache by v->scrolled so scrolling scans only the newly exposed rows. */
void terminal_scan_blink(struct terminal_view *view,
                         const struct wsap_vtcore_snapshot *snap)
{
    const struct wsap_vtcore_view *v = wsap_vtcore_snapshot_view(snap);
    if (v->version == view->blink_version)
        return;
    view->blink_version = v->version;
    int rows = v->size.y;
    int cols = v->size.x;
    if (rows <= 0 || cols <= 0) {
        view->blink_cells = false;
        view->blink_row_count = 0;
        return;
    }
    if (rows > view->blink_row_cap) {
        uint64_t *keys = realloc(view->blink_row_keys, (size_t)rows * sizeof(*keys));
        if (!keys)
            goto fallback;
        view->blink_row_keys = keys;
        uint8_t *flags = realloc(view->blink_row_flags, (size_t)rows * sizeof(*flags));
        if (!flags) {
            view->blink_row_count = 0;
            goto fallback;
        }
        view->blink_row_flags = flags;
        view->blink_row_cap = rows;
        view->blink_row_count = 0;
    }
    if (view->blink_row_count != rows) {
        memset(view->blink_row_keys, 0, (size_t)rows * sizeof(*view->blink_row_keys));
        memset(view->blink_row_flags, 0, (size_t)rows * sizeof(*view->blink_row_flags));
        view->blink_row_count = rows;
    } else if (v->scrolled != 0) {
        int k = v->scrolled;
        if (k >= rows || k <= -rows) {
            memset(view->blink_row_keys, 0, (size_t)rows * sizeof(*view->blink_row_keys));
            memset(view->blink_row_flags, 0, (size_t)rows * sizeof(*view->blink_row_flags));
        } else if (k > 0) {
            memmove(view->blink_row_keys, view->blink_row_keys + k,
                    (size_t)(rows - k) * sizeof(*view->blink_row_keys));
            memmove(view->blink_row_flags, view->blink_row_flags + k,
                    (size_t)(rows - k) * sizeof(*view->blink_row_flags));
            memset(view->blink_row_keys + (rows - k), 0,
                   (size_t)k * sizeof(*view->blink_row_keys));
            memset(view->blink_row_flags + (rows - k), 0,
                   (size_t)k * sizeof(*view->blink_row_flags));
        } else {
            int d = -k;
            memmove(view->blink_row_keys + d, view->blink_row_keys,
                    (size_t)(rows - d) * sizeof(*view->blink_row_keys));
            memmove(view->blink_row_flags + d, view->blink_row_flags,
                    (size_t)(rows - d) * sizeof(*view->blink_row_flags));
            memset(view->blink_row_keys, 0,
                   (size_t)d * sizeof(*view->blink_row_keys));
            memset(view->blink_row_flags, 0,
                   (size_t)d * sizeof(*view->blink_row_flags));
        }
    }

    bool any_blink = false;
    for (int y = 0; y < rows; y++) {
        uint64_t key = wsap_vtcore_snapshot_row_key(snap, y);
        if (key == 0 || key != view->blink_row_keys[y]) {
            view->blink_row_keys[y] = key;
            view->blink_row_flags[y] =
                row_has_blink(wsap_vtcore_snapshot_row(snap, y), cols) ? 1u : 0u;
        }
        any_blink |= view->blink_row_flags[y] != 0;
    }
    view->blink_cells = any_blink;
    return;

fallback:
    view->blink_cells = false;
    for (int y = 0; y < rows; y++) {
        if (row_has_blink(wsap_vtcore_snapshot_row(snap, y), cols)) {
            view->blink_cells = true;
            return;
        }
    }
}

static uint64_t mix_hash(uint64_t h, uint64_t v)
{
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h;
}

bool terminal_cursor_overlay_prepare(const struct terminal *t,
                                     const struct terminal_frame_source *source,
                                     wui_tk_vec2i canvas_size, uint64_t now_ms,
                                     struct terminal_cursor_overlay *out)
{
    if (!out)
        return false;
    *out = (struct terminal_cursor_overlay){0};
    /* The bell time stays set after the bell ends, so compare it. */
    if (!t || !t->focused || !source || !source->snapshot || !source->font.size_pt ||
        t->view.drop_hover || t->view.preedit.text[0] ||
        t->view.visual_bell_until_ms > now_ms || t->view.blink_cells)
        return false;

    const struct wsap_vtcore_view *v = wsap_vtcore_snapshot_view(source->snapshot);
    if (!v || !v->cursor.visible || !v->cursor.blink)
        return false;

    const wui_tk_grid_cell_metrics *m = terminal_font_metrics(t);
    int cw = m->cell_w, ch = m->cell_h;
    if (cw <= 0 || ch <= 0)
        return false;

    wui_tk_rect2i grid = source->rect;
    if (grid.x < 0 || grid.y < 0 || !wui_tk_rect2i_clip(&grid, canvas_size))
        return false;
    int cols = wui_tk_min_i32(grid.width / cw, v->size.x);
    int rows = wui_tk_min_i32(grid.height / ch, v->size.y);
    int cx = v->cursor.pos.x, cy = v->cursor.pos.y;
    if (cx < 0 || cx >= cols || cy < 0 || cy >= rows)
        return false;
    if (wsap_vtcore_snapshot_row_size(source->snapshot, cy) != WSAP_VTCORE_LINE_SINGLE)
        return false;

    const struct wsap_vtcore_cell *cells = wsap_vtcore_snapshot_row(source->snapshot, cy);
    int span_begin = cx, span_cols = 1;
    if (cells) {
        if (cells[cx].width == 2 && cx + 1 < cols && cells[cx + 1].width == 0)
            span_cols = 2;
        else if (cells[cx].width == 0 && cx > 0 && cells[cx - 1].width == 2) {
            span_begin = cx - 1;
            span_cols = 2;
        }
    }

    wui_tk_vec2i cell_pos = {
        .x = grid.x + span_begin * cw,
        .y = grid.y + cy * ch,
    };
    int t_px = (m->pixel_size * 3 + 32) / 64;
    if (t_px < 1)
        t_px = 1;
    if (t_px > ch)
        t_px = ch;

    wui_tk_rect2i rect = {0};
    bool solid_only = true;
    uint32_t color = v->palette[WSAP_VTCORE_PALETTE_CURSOR];
    switch (v->cursor.style) {
    case WSAP_VTCORE_CURSOR_BAR:
        rect = wui_tk_rect2i_from_pos_size(
            cell_pos, wui_tk_vec2i_make(wui_tk_min_i32(cw, 2 * t_px), ch));
        break;
    case WSAP_VTCORE_CURSOR_UNDERLINE: {
        int cu = ch < 2 * t_px ? ch : 2 * t_px;
        rect = wui_tk_rect2i_make(cell_pos.x, cell_pos.y + ch - cu,
                                  span_cols * cw, cu);
        break;
    }
    case WSAP_VTCORE_CURSOR_BLOCK: {
        rect = wui_tk_rect2i_from_pos_size(
            cell_pos, wui_tk_vec2i_make(span_cols * cw, ch));
        /* A link draws an underline, also on a blank cell. */
        const uint32_t decor_mask = WSAP_VTCORE_ATTR_UNDERLINE_MASK |
            WSAP_VTCORE_ATTR_STRIKE | WSAP_VTCORE_ATTR_OVERLINE |
            WSAP_VTCORE_ATTR_LINK;
        if (cells) {
            for (int i = 0; i < span_cols; i++) {
                const struct wsap_vtcore_cell *c = &cells[span_begin + i];
                bool blank_glyph = !c->text || c->text == ' ' ||
                    (c->attrs & WSAP_VTCORE_ATTR_CONCEAL);
                if (!blank_glyph || (c->attrs & decor_mask)) {
                    solid_only = false;
                    break;
                }
            }
        }
        break;
    }
    default:
        return false;
    }

    if (rect.x + rect.width > grid.x + grid.width ||
        rect.y + rect.height > grid.y + grid.height)
        return false;

    /* The pixels of the cursor cell depend on the whole row: a neighbor can
     * change the glyph, and the underline colors are not in the cell. The
     * row key covers all of that. A row without a key gives key 0, and the
     * window then takes new pixels at each frame. */
    uint64_t key = 0;
    uint64_t row_key = solid_only ? 0 : wsap_vtcore_snapshot_row_key(source->snapshot, cy);
    if (row_key) {
        struct wsap_vtcore_span sel = wsap_vtcore_snapshot_row_selection(source->snapshot, cy);
        bool selected = sel.end > sel.begin &&
            span_begin < sel.end && span_begin + span_cols > sel.begin;
        key = mix_hash(0x123456789abcdef0ull,
                       terminal_font_version(t->fonts, source->font));
        key = mix_hash(key, v->palette_version);
        key = mix_hash(key, color);
        key = mix_hash(key, (uint64_t)rect.width << 32 | (uint32_t)rect.height);
        key = mix_hash(key, row_key);
        key = mix_hash(key, (uint64_t)(uint32_t)span_begin << 2 |
                            (uint64_t)v->reverse_video << 1 | (uint64_t)selected);
        if (!key)
            key = 1;
    }

    *out = (struct terminal_cursor_overlay){
        .visible = source->cursor_visible,
        .solid_only = solid_only,
        .rect = rect,
        .color = color,
        .span_begin = span_begin,
        .span_cols = span_cols,
        .cell_key = key,
    };
    return true;
}

bool terminal_cursor_blink_only(struct terminal *t, uint64_t now_ms,
                                bool *out_visible, uint64_t *out_next_ms)
{
    if (!t || !t->window || !out_visible || !out_next_ms ||
        t->view.visual_bell_until_ms > now_ms || t->view.blink_cells)
        return false;
    uint64_t next_blink = terminal_next_blink_ms(t, now_ms);
    if (!next_blink)
        return false;

    struct wui_tk_surface *ui = wui_tk_yasl_ui_surface(t->window);
    t->view.blink_suppressed = true;
    bool due = wui_tk_surface_tick(ui, now_ms);
    t->view.blink_suppressed = false;
    if (due || wui_tk_surface_frame_pending(ui))
        return false;

    uint64_t ui_next = wui_tk_surface_next_deadline(ui);
    *out_visible = terminal_cursor_visible(t, now_ms);
    *out_next_ms = (ui_next && ui_next < next_blink) ? ui_next : next_blink;
    return true;
}
