#include "internal.h"
#include "marks.h"
#include "screen.h"
#include "unicode/unicode.h"
#include <stdio.h>

_Thread_local char wsap_vtcore_thread_anchor;

const char *wsap_vtcore_unicode_version(void)
{
    return WSAP_VTCORE_UNICODE_DATA_VERSION;
}

bool wsap_vtcore_unicode_is_emoji_presentation(uint32_t cp)
{
    return wsap_vtcore_unicode_emoji_presentation(cp);
}

unsigned wsap_vtcore_version(void)
{
    return WSAP_VTCORE_VERSION_CODE;
}

void wsap_vtcore_lock(struct wsap_vtcore *t)
{
    wsap_vtcore_write_begin(t);
}

void wsap_vtcore_unlock(struct wsap_vtcore *t)
{
    wsap_vtcore_write_end(t);
}

struct wsap_vtcore_vector2i wsap_vtcore_size(const struct wsap_vtcore *t)
{
    if (!t)
        return (struct wsap_vtcore_vector2i){ 0 };
    wsap_vtcore_write_begin((struct wsap_vtcore *)t);
    struct wsap_vtcore_vector2i size = { .x = t->cols, .y = t->rows };
    wsap_vtcore_write_end((struct wsap_vtcore *)t);
    return size;
}

struct wsap_vtcore_modes wsap_vtcore_modes(const struct wsap_vtcore *t)
{
    if (!t)
        return (struct wsap_vtcore_modes){ 0 };
    wsap_vtcore_write_begin((struct wsap_vtcore *)t);
    struct wsap_vtcore_modes m = {
        .keyboard = t->keyboard[t->alternate].flags,
        .modify_other_keys = t->modify_other_keys,
        .format_other_keys = t->format_other_keys,
        .mouse = (enum wsap_vtcore_mouse)t->mouse_mode,
        .mouse_encoding = (enum wsap_vtcore_mouse_encoding)t->mouse_encoding,
        .grid = { .x = t->cols, .y = t->rows },
        .app_cursor = t->application_cursor,
        .app_keypad = t->application_keypad,
        .backarrow_bs = t->backarrow_sends_bs,
        .bracketed_paste = t->bracketed_paste,
        .focus_events = t->focus_events,
        .alternate = t->alternate,
        .reverse_video = t->reverse_video,
        .synchronized = t->synchronized_output,
        .alternate_scroll = t->alternate_scroll,
        .newline = t->lnm,
    };
    wsap_vtcore_write_end((struct wsap_vtcore *)t);
    return m;
}

struct wsap_vtcore_cursor wsap_vtcore_cursor(const struct wsap_vtcore *t)
{
    if (!t)
        return (struct wsap_vtcore_cursor){ .visible = true };
    wsap_vtcore_write_begin((struct wsap_vtcore *)t);
    struct wsap_vtcore_cursor c = {
        .pos = { .x = t->cursor_x, .y = t->cursor_y },
        .style = t->cursor_style,
        .visible = t->cursor_visible,
        .blink = t->cursor_blink || t->cursor_blink_mode,
    };
    wsap_vtcore_write_end((struct wsap_vtcore *)t);
    return c;
}

void wsap_vtcore_set_cursor_default(struct wsap_vtcore *t, enum wsap_vtcore_cursor_style style, bool steady)
{
    if (!t)
        return;
    wsap_vtcore_write_begin(t);
    if (style > WSAP_VTCORE_CURSOR_BAR)
        style = WSAP_VTCORE_CURSOR_BLOCK;
    if (t->cursor_style != style || t->cursor_blink == steady) {
        struct srow *cur = wsap_vtcore_row(t, t->cursor_y);
        if (cur) cur->version++;
    }
    t->default_cursor_style = t->cursor_style = style;
    t->default_cursor_blink = t->cursor_blink = !steady;
    wsap_vtcore_write_end(t);
}

static unsigned term_luma(uint32_t argb)
{
    return 299u * ((argb >> 16) & 0xff) + 587u * ((argb >> 8) & 0xff) + 114u * (argb & 0xff);
}

/* Return the host color scheme, or light when the theme background is
 * brighter than the theme foreground. */
static enum wsap_vtcore_color_scheme term_color_scheme(const struct wsap_vtcore *t)
{
    if (t->color_scheme)
        return (enum wsap_vtcore_color_scheme)t->color_scheme;
    return term_luma(t->palette.theme.bg) > term_luma(t->palette.theme.fg)
        ? WSAP_VTCORE_COLOR_SCHEME_LIGHT : WSAP_VTCORE_COLOR_SCHEME_DARK;
}

void wsap_vtcore_report_color_scheme(struct wsap_vtcore *t)
{
    send_response(t, term_color_scheme(t) == WSAP_VTCORE_COLOR_SCHEME_LIGHT
                     ? "\033[?997;2n" : "\033[?997;1n");
}

void wsap_vtcore_report_size(struct wsap_vtcore *t)
{
    char reply[96];
    snprintf(reply, sizeof(reply), "\033[48;%d;%d;%lld;%lldt", t->rows, t->cols,
             (long long)t->rows * t->cell_pixels.y, (long long)t->cols * t->cell_pixels.x);
    send_response(t, reply);
}

void wsap_vtcore_set_cell_pixels(struct wsap_vtcore *t, struct wsap_vtcore_vector2i size)
{
    if (!t)
        return;
    if (size.x <= 0 || size.y <= 0)
        size = (struct wsap_vtcore_vector2i){ 0 };
    wsap_vtcore_write_begin(t);
    bool changed = size.x != t->cell_pixels.x || size.y != t->cell_pixels.y;
    t->cell_pixels = size;
    if (changed && t->resize_reports)
        wsap_vtcore_report_size(t);
    wsap_vtcore_write_end(t);
}

void wsap_vtcore_set_color_scheme(struct wsap_vtcore *t, enum wsap_vtcore_color_scheme scheme)
{
    if (!t || (unsigned)scheme > WSAP_VTCORE_COLOR_SCHEME_LIGHT)
        return;
    wsap_vtcore_write_begin(t);
    enum wsap_vtcore_color_scheme old = term_color_scheme(t);
    t->color_scheme = (uint8_t)scheme;
    if (t->color_scheme_reports && term_color_scheme(t) != old)
        wsap_vtcore_report_color_scheme(t);
    wsap_vtcore_write_end(t);
}

void wsap_vtcore_set_theme(struct wsap_vtcore *t, const struct wsap_vtcore_theme *theme)
{
    if (!t)
        return;
    wsap_vtcore_write_begin(t);
    enum wsap_vtcore_color_scheme old = term_color_scheme(t);
    struct palette next = { .version = t->palette.version };
    wsap_vtcore_palette_init(&next, theme);
    if (memcmp(&next.theme, &t->palette.theme, sizeof(next.theme)))
        t->palette = next;
    if (t->color_scheme_reports && term_color_scheme(t) != old)
        wsap_vtcore_report_color_scheme(t);
    wsap_vtcore_write_end(t);
}

static void trim_selection_point(struct wsap_vtcore_sel_point *p, uint64_t id, uint64_t cells)
{
    if (p->line_id < id)
        *p = (struct wsap_vtcore_sel_point){ .line_id = id };
    else if (p->line_id == id)
        p->cell_off = p->cell_off > cells ? (uint32_t)(p->cell_off - cells) : 0;
}

static void trim_selection(struct wsap_vtcore *t, uint64_t id, uint64_t cells)
{
    if (t->alternate)
        return;
    if (t->selection) {
        if (t->sel_end.line_id < id || (t->sel_end.line_id == id && t->sel_end.cell_off < cells))
            t->selection = false;
        else {
            trim_selection_point(&t->sel_start, id, cells);
            trim_selection_point(&t->sel_end, id, cells);
        }
    }
    trim_selection_point(&t->sel_anchor_first, id, cells);
    trim_selection_point(&t->sel_anchor_last, id, cells);
}

/* When a line crosses the history boundary, the first live row becomes
 * the start of the retained text. Keep its ID and rebase the selection. */
static bool toggle_history(struct wsap_vtcore *t, struct screen *screen, int lines)
{
    struct hist next;
    if (!wsap_vtcore_hist_init(&next, lines, 0))
        return false;
    struct hist *h = &t->hist;
    uint64_t id = screen->top_id;
    uint64_t cells = (uint64_t)screen->top_seg * screen->cols;
    if (!lines) {
        id = hist_end_id(h);
        cells = 0;
        if (hist_is_open(h)) {
            id--;
            cells = wsap_vtcore_hist_line_cells(h, id);
            if (screen->cols == 1)
                cells -= wsap_vtcore_hist_line_wide(h, id);
        }
        wsap_vtcore_marks_history_clear(t);
        wsap_vtcore_graphics_history_free(t);
    }
    trim_selection(t, id, cells);
    screen->top_id = id;
    screen->top_seg = 0;
    next.base_id = next.rows_id = id;
    next.index_epoch = h->index_epoch + 1;
    next.wrap_cols = (uint16_t)screen->cols;
    wsap_vtcore_hist_free(h);
    *h = next;
    return true;
}

bool wsap_vtcore_set_scrollback_limit(struct wsap_vtcore *t, int lines)
{
    if (!t || lines < 0 || lines > WSAP_VTCORE_SCROLLBACK_MAX)
        return false;
    wsap_vtcore_write_begin(t);
    bool ok = true;
    if (t->sb_capacity != lines) {
        struct screen *screen = t->alternate ? &t->alt_scr : &t->scr;
        bool shrink = lines < t->sb_capacity;
        if (!lines || !t->sb_capacity)
            ok = toggle_history(t, screen, lines);
        else {
            uint64_t epoch = t->hist.index_epoch;
            ok = wsap_vtcore_hist_set_limit(&t->hist, (uint32_t)lines);
            if (ok && shrink) {
                /* A page remap invalidates internal caches. Public readers
                 * see only whole-line eviction and can keep their index. */
                if (t->history_epoch_index == epoch)
                    t->history_epoch_index = t->hist.index_epoch;
                trim_selection(t, hist_first_id(&t->hist), 0);
            }
        }
        if (ok) {
            t->sb_capacity = lines;
            if (shrink)
                wsap_vtcore_hist_view_trim(&t->view, &t->hist, screen->cols);
            t->full_gen++;
        }
    }
    wsap_vtcore_write_end(t);
    return ok;
}

void wsap_vtcore_focus(struct wsap_vtcore *t, bool focused)
{
    if (!t)
        return;
    wsap_vtcore_write_begin(t);
    if (t->focus_events)
        send_response(t, focused ? "\033[I" : "\033[O");
    wsap_vtcore_write_end(t);
}

char *wsap_vtcore_cwd(const struct wsap_vtcore *t)
{
    if (!t) return NULL;
    wsap_vtcore_write_begin((struct wsap_vtcore *)t);
    char *text = t->cwd ? wsap_vtcore_strdup(t->cwd) : NULL;
    wsap_vtcore_write_end((struct wsap_vtcore *)t);
    return text;
}

char *wsap_vtcore_pointer_shape(const struct wsap_vtcore *t)
{
    if (!t) return NULL;
    wsap_vtcore_write_begin((struct wsap_vtcore *)t);
    char *text = t->pointer_shape ? wsap_vtcore_strdup(t->pointer_shape) : NULL;
    wsap_vtcore_write_end((struct wsap_vtcore *)t);
    return text;
}

void wsap_vtcore_text_free(char *text)
{
    free(text);
}
