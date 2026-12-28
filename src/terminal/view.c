#include "terminal/internal.h"
#include "terminal/graphics.h"

#include <wui_tk/css.h>
#include <wui_tk/dpi.h>
#include <wui_tk/input.h>
#include <wui_tk/platform.h>
#include "terminal/drop.h"
#include <wui_tk/scene.h>
#include <wui_tk/str.h>
#include <wui_tk/unicode.h>
#include <wsap_vtcore/unicode/grapheme.h>
#include <wsap_vtcore/unicode/utf8.h>

#include <stdlib.h>
#include <string.h>
#include <strings.h>

static struct terminal *view_terminal(const struct wui_tk_widget *widget)
{
    return terminal_of_view(widget);
}

static struct terminal_view *view_of(const struct wui_tk_widget *widget)
{
    return WUI_TK_CONTAINER_OF((struct wui_tk_widget *)widget,
                               struct terminal_view, widget);
}

static wui_tk_ptr_kind pointer_kind(wui_tk_pointer_kind k)
{
    switch (k) {
    case WUI_TK_POINTER_PRESS:   return WUI_TK_PTR_PRESS;
    case WUI_TK_POINTER_RELEASE: return WUI_TK_PTR_RELEASE;
    case WUI_TK_POINTER_MOTION:  return WUI_TK_PTR_MOTION;
    case WUI_TK_POINTER_SCROLL:  return WUI_TK_PTR_SCROLL;
    default:                     return WUI_TK_PTR_LEAVE;
    }
}

static void changed(struct terminal_view *view)
{
    wui_tk_widget_invalidate_flags(&view->widget,
                                   WUI_TK_WIDGET_INVALIDATE_PAINT);
}

int terminal_row_cell_width(const struct terminal *t, int row)
{
    int cw = terminal_font_metrics(t)->cell_w;
    if (t && t->snapshot && row >= 0 &&
        wsap_vtcore_snapshot_row_size(t->snapshot, row) !=
            WSAP_VTCORE_LINE_SINGLE)
        cw *= 2;
    return cw;
}

int terminal_row_cols(const struct terminal *t, int row)
{
    int cols = t && t->session.term ? wsap_vtcore_size(t->session.term).x : 1;
    if (t && t->snapshot && row >= 0 &&
        wsap_vtcore_snapshot_row_size(t->snapshot, row) !=
            WSAP_VTCORE_LINE_SINGLE)
        cols /= 2;
    return cols > 0 ? cols : 1;
}

static wui_tk_vec2i cell_at(const struct terminal *t, wui_tk_vec2i local)
{
    int ch = terminal_font_metrics(t)->cell_h;
    int y = ch > 0 && local.y >= 0 ? local.y / ch : -1;
    int cw = terminal_row_cell_width(t, y);
    int x = cw > 0 && local.x >= 0 ? local.x / cw : -1;
    /* A wide row has half as many columns as the grid. */
    if (cw > terminal_font_metrics(t)->cell_w &&
        x >= terminal_row_cols(t, y))
        x = terminal_row_cols(t, y) - 1;
    return (wui_tk_vec2i){ .x = x, .y = y };
}

bool terminal_pointer_selects_text(const struct wsap_vtcore *t)
{
    if (!t)
        return true;
    struct wsap_vtcore_modes m = wsap_vtcore_modes(t);
    return m.mouse == WSAP_VTCORE_MOUSE_OFF;
}

_Static_assert(WUI_TK_POINTER_BUTTON_NONE == (int)WSAP_VTCORE_MOUSE_BUTTON_NONE &&
               WUI_TK_POINTER_BUTTON_EXTRA_4 == (int)WSAP_VTCORE_MOUSE_BUTTON_EXTRA_4 &&
               WUI_TK_POINTER_WHEEL_UP == (int)WSAP_VTCORE_MOUSE_WHEEL_UP &&
               WUI_TK_POINTER_WHEEL_RIGHT == (int)WSAP_VTCORE_MOUSE_WHEEL_RIGHT,
               "pointer and term mouse buttons differ");

#define WHEEL_LINES 3
/* Bound PTY writes when a single input delta saturates. */
#define MAX_SCROLL_REPORTS 4096

/* Mode 1007 sends one cursor key for each wheel line. Keep each encode
 * inside the 64-byte buffer. */
#define ALT_SCROLL_CHUNK_LINES 16

static bool alternate_scroll(const struct wsap_vtcore_mouse_event *mev,
                             const struct wsap_vtcore_modes *modes)
{
    return !modes->mouse && modes->alternate && modes->alternate_scroll &&
        (mev->kind == WSAP_VTCORE_MOUSE_SCROLL || mev->kind == WSAP_VTCORE_MOUSE_PRESS) &&
        (mev->button == WSAP_VTCORE_MOUSE_WHEEL_UP ||
         mev->button == WSAP_VTCORE_MOUSE_WHEEL_DOWN);
}

static void send_alternate_scroll(struct terminal *t,
                                  struct wsap_vtcore_mouse_event mev,
                                  const struct wsap_vtcore_modes *modes)
{
    int total = mev.scroll_lines;
    unsigned left = total < 0 ? 0u - (unsigned)total : (unsigned)total;
    if (!left)
        left = 1;
    char buf[64];
    while (left) {
        unsigned chunk = left > ALT_SCROLL_CHUNK_LINES ? ALT_SCROLL_CHUNK_LINES : left;
        mev.scroll_lines = total < 0 ? -(int)chunk : (int)chunk;
        struct wsap_vtcore_input_result r =
            wsap_vtcore_input_encode_mouse(&mev, modes, buf, sizeof(buf));
        if (r.len)
            session_write_bytes(&t->session, buf, r.len);
        left -= chunk;
    }
}

static wui_tk_vec2i clamp_to_grid(const struct terminal *t, wui_tk_vec2i local)
{
    struct wsap_vtcore_vector2i size = wsap_vtcore_size(t->session.term);
    const wui_tk_grid_cell_metrics *metrics = terminal_font_metrics(t);
    int w = size.x * metrics->cell_w;
    int h = size.y * metrics->cell_h;
    if (w <= 0 || h <= 0)
        return local;
    local.x = local.x < 0 ? 0 : local.x >= w ? w - 1 : local.x;
    local.y = local.y < 0 ? 0 : local.y >= h ? h - 1 : local.y;
    return local;
}

static bool report_mouse(struct terminal *t, const wui_tk_pointer_event *p,
                         wui_tk_vec2i local, const struct wsap_vtcore_modes *modes)
{
    wui_tk_vec2i cell = cell_at(t, local);
    struct wsap_vtcore_mouse_event mev = {
        .pos = term_vec_from_geom(cell),
        .pixel = term_vec_from_geom(local),
        .button = p->button,
        .mods = p->mods,
        .scroll_lines = wui_tk_clamp_i32(p->scroll_lines, -MAX_SCROLL_REPORTS,
                                         MAX_SCROLL_REPORTS),
        .kind = (enum wsap_vtcore_mouse_event_kind)pointer_kind((wui_tk_pointer_kind)p->kind),
    };
    if (alternate_scroll(&mev, modes)) {
        send_alternate_scroll(t, mev, modes);
        return true;
    }
    char buf[64];
    struct wsap_vtcore_input_result r = wsap_vtcore_input_encode_mouse(&mev, modes, buf, sizeof(buf));
    if (r.len) {
        bool same_cell = cell.x == t->view.pointer_cell.x &&
                         cell.y == t->view.pointer_cell.y;
        /* Coalesce same-cell motion unless SGR pixel encoding (1016) is active. */
        if (mev.kind == WSAP_VTCORE_MOUSE_MOTION && same_cell &&
            modes->mouse_encoding != WSAP_VTCORE_MOUSE_ENC_SGR_PIXELS)
            return true;
        t->view.pointer_cell = cell;
        int lines = mev.kind == WSAP_VTCORE_MOUSE_SCROLL ? abs(mev.scroll_lines) : 1;
        for (int i = 0; i < lines; i++)
            session_write_bytes(&t->session, buf, r.len);
    }
    return r.status != WSAP_VTCORE_INPUT_UNHANDLED;
}

static void scroll_lines(struct terminal *t, int lines)
{
    wsap_vtcore_scroll(t->session.term, lines);
    selection_extend_to_pointer(&t->selection, t->session.term);
    terminal_show_scrollbar(t);
}

static bool view_scroll(struct terminal *t, const wui_tk_pointer_event *p,
                        wui_tk_vec2i local, const struct wsap_vtcore_modes *modes)
{
    struct terminal_view *view = &t->view;
    const wui_tk_grid_cell_metrics *metrics = terminal_font_metrics(t);
    if (metrics->cell_w <= 0 || metrics->cell_h <= 0)
        return false;

    enum terminal_scroll_target target = SCROLL_HISTORY;
    if (modes->mouse && !(p->mods & WUI_TK_INPUT_MOD_SHIFT))
        target = SCROLL_MOUSE;
    else if (!modes->mouse && modes->alternate && modes->alternate_scroll)
        target = SCROLL_ALTERNATE;
    if (view->scroll_target != target) {
        view->scroll_target = target;
        view->scroll_remainder = (wui_tk_vec2f){0};
    }

    /* A notch produces one mouse report or three history rows or cursor keys. */
    float step = p->notches && target != SCROLL_MOUSE ? WHEEL_LINES : 1;
    float cw = terminal_row_cell_width(t, local.y / metrics->cell_h);
    float ch = metrics->cell_h;
    wui_tk_vec2f delta = wui_tk_scroll_delta_px(p, wui_tk_vec2f_make(cw, ch * step));
    if (delta.y == 0.0f && (target != SCROLL_MOUSE || delta.x == 0.0f))
        return false;

    /* Terminal offsets increase toward older rows, opposite to content offsets. */
    int rows = wui_tk_scroll_accumulate_steps(&view->scroll_remainder.y, -delta.y, ch);
    if (target != SCROLL_HISTORY) {
        int cols = target == SCROLL_MOUSE
            ? wui_tk_scroll_accumulate_steps(&view->scroll_remainder.x, delta.x, cw) : 0;
        wui_tk_pointer_event wheel = { .kind = WUI_TK_POINTER_SCROLL, .mods = p->mods };
        if (cols) {
            wheel.scroll_lines = cols;
            wheel.button = cols > 0 ? WUI_TK_POINTER_WHEEL_RIGHT : WUI_TK_POINTER_WHEEL_LEFT;
            report_mouse(t, &wheel, local, modes);
        }
        if (rows) {
            wheel.scroll_lines = rows;
            wheel.button = rows > 0 ? WUI_TK_POINTER_WHEEL_UP : WUI_TK_POINTER_WHEEL_DOWN;
            report_mouse(t, &wheel, local, modes);
        }
        return true;
    }
    if (rows) {
        scroll_lines(t, rows);
        changed(view);
    }
    if (view->scroll_remainder.y != 0.0f) {
        struct wsap_vtcore_scrollback sb = wsap_vtcore_scrollback(t->session.term);
        (void)wui_tk_scroll_clamp(sb.offset, sb.total, &view->scroll_remainder.y);
    }
    return true;
}

/* The time between two steps of a drag that scrolls the text. */
#define AUTOSCROLL_STEP_NS (UINT64_C(50) * 1000000)

static uint64_t autoscroll_step(void *userdata, uint64_t id, uint64_t delay_ns)
{
    (void)id;
    struct terminal *t = userdata;
    struct terminal_view *view = &t->view;
    struct wsap_vtcore *term = t->session.term;
    if (t->selection.pressed && view->autoscroll_lines && term && t->window) {
        int offset = wsap_vtcore_scrollback(term).offset;
        scroll_lines(t, view->autoscroll_lines);
        if (wsap_vtcore_scrollback(term).offset != offset) {
            changed(view);
            wui_tk_yasl_window_redraw(t->window);
            return delay_ns;
        }
    }
    /* At the end of the history, the next pointer motion starts the timer
     * again. */
    view->autoscroll_timer = 0;
    return 0;
}

static void autoscroll_update(struct terminal *t, const wui_tk_pointer_event *p,
                              wui_tk_vec2i local)
{
    struct terminal_view *view = &t->view;
    view->autoscroll_lines = p->kind == WUI_TK_POINTER_MOTION && t->selection.pressed
        ? selection_autoscroll_lines(local.y, view->widget.bounds.height,
                                     terminal_font_metrics(t)->cell_h)
        : 0;
    if (view->autoscroll_lines && !view->autoscroll_timer && t->loop)
        view->autoscroll_timer = yasl_loop_add_timer(
            t->loop, AUTOSCROLL_STEP_NS, autoscroll_step, t);
}

void terminal_view_stop_autoscroll(struct terminal *t)
{
    t->view.autoscroll_lines = 0;
    if (t->view.autoscroll_timer && t->loop)
        yasl_loop_del_timer(t->loop, t->view.autoscroll_timer);
    t->view.autoscroll_timer = 0;
}

static void select_text(struct terminal *t, const wui_tk_pointer_event *p,
                        wui_tk_vec2i local, uint64_t now_ms)
{
    wui_tk_vec2i cell = cell_at(t, local);
    int cw = terminal_row_cell_width(t, cell.y);
    /* A wide row uses two grid columns for one cell. */
    bool double_w = cw > terminal_font_metrics(t)->cell_w;
    bool right_half;
    if (double_w && local.x >= terminal_row_cols(t, cell.y) * cw)
        right_half = true;
    else
        right_half = local.x >= 0 && cw > 0 && local.x % cw >= cw / 2;
    wui_tk_yasl_window *w = t->window;
    t->selection.double_click_ms = w ? wui_tk_yasl_window_double_click_ms(w) : 0;
    selection_handle_pointer(&t->selection, t->session.term, cell,
                             right_half, pointer_kind((wui_tk_pointer_kind)p->kind), now_ms);
    if (p->kind == WUI_TK_POINTER_RELEASE &&
        wsap_vtcore_has_selection(t->session.term)) {
        char *text = wsap_vtcore_selection_text(t->session.term);
        if (text && w && wui_tk_yasl_window_surface(w))
            wui_tk_yasl_window_copy(w, WUI_TK_YASL_PRIMARY, text);
        wsap_vtcore_text_free(text);
    }
}

static bool pointer_is_local(const struct terminal *t)
{
    wui_tk_yasl_window *w = t->window;
    return w && ((wui_tk_yasl_window_modifiers(w) & WUI_TK_INPUT_MOD_SHIFT) ||
                 terminal_pointer_selects_text(t->session.term));
}

/* Returns true when the shell gets the key of a bound edit command. Undo,
 * redo, and cut belong to the shell. Copy belongs to the shell only when
 * there is no selection. */
static bool edit_key_for_shell(const struct terminal *t,
                               wui_tk_command_id command)
{
    switch (command) {
    case WUI_TK_COMMAND_UNDO:
    case WUI_TK_COMMAND_REDO:
    case WUI_TK_COMMAND_CUT:
        return true;
    case WUI_TK_COMMAND_COPY:
        return !wsap_vtcore_has_selection(t->session.term);
    default:
        return false;
    }
}

/* Where a key event goes. Zero means that no record holds the key. */
enum held_route {
    HELD_UNKNOWN = 0,
    HELD_DECLINED,
    HELD_SHELL,
};

/* The record of the window and the record of the view. The window record
 * holds a press that another view of the window took. The view record
 * holds a press that this view took in another window. */
struct held_records {
    struct terminal_held_keys *window;
    struct terminal_held_keys *view;
};

static struct held_records held_records_of(struct terminal *t)
{
    return (struct held_records){
        .window = t->host.held_keys ? t->host.held_keys(t->host.ud, t) : NULL,
        .view = &t->view.held_keys,
    };
}

/* Returns where the press of held key `id` went. A declined press wins over
 * a press that went to the shell. */
static enum held_route held_route(struct held_records r, unsigned id)
{
    struct terminal_held_keys *keys[2] = { r.window, r.view };
    for (int i = 0; i < 2; i++)
        if (keys[i] && terminal_key_set_has(&keys[i]->declined, id))
            return HELD_DECLINED;
    for (int i = 0; i < 2; i++)
        if (keys[i] && terminal_key_set_has(&keys[i]->shell, id))
            return HELD_SHELL;
    return HELD_UNKNOWN;
}

/* Records where the press of key `id` went in both records. HELD_UNKNOWN
 * forgets the key. */
static void held_record(struct held_records r, unsigned id,
                        enum held_route route)
{
    struct terminal_held_keys *keys[2] = { r.window, r.view };
    for (int i = 0; i < 2; i++) {
        if (!keys[i])
            continue;
        terminal_key_set_put(&keys[i]->declined, id, route == HELD_DECLINED);
        terminal_key_set_put(&keys[i]->shell, id, route == HELD_SHELL);
    }
}

static bool view_event(struct wui_tk_widget *widget, const wui_tk_ui_event *event)
{
    struct terminal_view *view = view_of(widget);
    struct terminal *t = view_terminal(widget);
    wui_tk_yasl_window *w = t->window;
    struct wsap_vtcore *term = t->session.term;
    if (event->kind == WUI_TK_EVENT_CAPTURE_LOST) {
        bool opening_link = view->opening_link;
        view->opening_link = false;
        view->mouse_captured = false;
        if (!opening_link)
            t->selection.pressed = false;
        return true;
    }
    if (event->kind == WUI_TK_EVENT_KEY) {
        const wui_tk_input_key_event *key = event->data.key.native;
        /* A key that the keymap binds belongs to its command. The terminal
         * declines it, so the keymap of the window in step 3 runs the
         * command. The lookup reads the command scope of the key surface,
         * as step 3 does. A key that the shell owns goes to the encoder,
         * which sends the key that the user pressed. */
        if (key) {
            unsigned id = wui_tk_input_key_id(key);
            struct held_records records = held_records_of(t);
            /* A repeat or a release follows its press. The app copy clears
             * the selection, and a reload can bind a key while it is held,
             * so a new decision could send part of a key to the wrong
             * owner. */
            enum held_route route = HELD_UNKNOWN;
            if (key->action != WUI_TK_INPUT_PRESS) {
                route = held_route(records, id);
                if (key->action == WUI_TK_INPUT_RELEASE)
                    held_record(records, id, HELD_UNKNOWN);
            }
            /* A press always decides again, so a stale record never takes
             * a press. A repeat or a release that has no record decides by
             * itself, for example when the press went to another widget. */
            if (route == HELD_UNKNOWN) {
                wui_tk_command_id command = wui_tk_keymap_lookup_scoped(
                    wui_tk_yasl_window_keymap(w), key,
                    wui_tk_surface_command_scope(wui_tk_widget_surface(widget)));
                route = command != WUI_TK_COMMAND_NONE &&
                        !edit_key_for_shell(t, command)
                    ? HELD_DECLINED : HELD_SHELL;
                if (key->action == WUI_TK_INPUT_PRESS)
                    held_record(records, id, route);
            }
            if (route == HELD_DECLINED)
                return false;
        }
        if (!key || !terminal_key(t, key))
            wui_tk_surface_keep_key_text(wui_tk_widget_surface(widget));
        return true;
    }
    if (event->kind == WUI_TK_EVENT_TEXT) {
        terminal_text(t, event->data.text.data, event->data.text.len);
        return true;
    }
    if (event->kind != WUI_TK_EVENT_POINTER || !term || !w)
        return false;
    const wui_tk_pointer_event *p = &event->data.pointer;
    wui_tk_vec2i local = wui_tk_widget_to_local(widget, p->pos);
    if (p->kind == WUI_TK_POINTER_LEAVE) {
        view->hover_link = false;
        view->hover_cell = (wui_tk_vec2i){ .x = -1, .y = -1 };
        view->hover_snapshot_version = 0;
        view->pointer_cell = (wui_tk_vec2i){ .x = -1, .y = -1 };
        return false;
    }
    if (p->kind == WUI_TK_POINTER_PRESS && p->button == 2 && pointer_is_local(t)) {
        terminal_open_ctx_menu(t, p->pos);
        return true;
    }
    /* Keep reporting clamped motion and release to a program that accepted the press. */
    if (view->mouse_captured) {
        local = clamp_to_grid(t, local);
        if (p->kind == WUI_TK_POINTER_RELEASE) {
            view->mouse_captured = false;
            wui_tk_widget_release_pointer(widget);
        }
    }

    if (view->opening_link && p->button == 0 && p->kind == WUI_TK_POINTER_RELEASE) {
        view->opening_link = false;
        wui_tk_widget_release_pointer(widget);
        return true;
    }

    bool ctrl_click = p->button == 0 && p->kind == WUI_TK_POINTER_PRESS &&
                      (p->mods & (WUI_TK_INPUT_MOD_CTRL | WUI_TK_INPUT_MOD_SUPER));
    if (ctrl_click) {
        wui_tk_vec2i cell = cell_at(t, local);
        char *url = wsap_vtcore_link_at(term, term_vec_from_geom(cell));
        bool openable = url && wui_tk_str_url_scheme_allowed(url);
        view->hover_link = openable;
        view->hover_cell = cell;
        view->hover_snapshot_version = t->snapshot
            ? wsap_vtcore_snapshot_view(t->snapshot)->version : 0;
        if (openable) {
            wui_tk_platform_open_url(url);
            view->opening_link = true;
            wui_tk_widget_capture_pointer(widget);
            wsap_vtcore_text_free(url);
            return true;
        }
        wsap_vtcore_text_free(url);
    } else if (p->kind != WUI_TK_POINTER_MOTION ||
               (!t->selection.pressed && !view->mouse_captured)) {
        wui_tk_vec2i cell = cell_at(t, local);
        const struct wsap_vtcore_view *sv = t->snapshot
            ? wsap_vtcore_snapshot_view(t->snapshot) : NULL;
        uint64_t snap_ver = sv ? sv->version : 0;
        if (!snap_ver || snap_ver != view->hover_snapshot_version ||
            !wui_tk_vec2i_eq(cell, view->hover_cell)) {
            bool maybe_link = true;
            if (snap_ver) {
                if (cell.y < 0 || cell.y >= sv->size.y ||
                    cell.x < 0 || cell.x >= sv->size.x) {
                    maybe_link = false;
                } else {
                    const struct wsap_vtcore_cell *row =
                        wsap_vtcore_snapshot_row(t->snapshot, cell.y);
                    if (!row) {
                        maybe_link = false;
                    } else {
                        const struct wsap_vtcore_cell *c = &row[cell.x];
                        if (!(c->attrs & WSAP_VTCORE_ATTR_LINK) &&
                            !(c->text > ' ' && c->text < 127))
                            maybe_link = false;
                    }
                }
            }
            if (!maybe_link) {
                view->hover_link = false;
            } else {
                char *url = wsap_vtcore_link_at(term, term_vec_from_geom(cell));
                view->hover_link = url && wui_tk_str_url_scheme_allowed(url);
                wsap_vtcore_text_free(url);
            }
            view->hover_cell = cell;
            view->hover_snapshot_version = snap_ver;
        }
    }

    struct wsap_vtcore_modes modes = t->selection.pressed
        ? (struct wsap_vtcore_modes){0} : terminal_input_modes(t);
    if (p->kind == WUI_TK_POINTER_SCROLL)
        return view_scroll(t, p, local, &modes);
    if (!t->selection.pressed && report_mouse(t, p, local, &modes)) {
        if (wui_tk_pointer_is_button_press(p) &&
            p->button != WUI_TK_POINTER_BUTTON_NONE) {
            wui_tk_widget_capture_pointer(widget);
            view->mouse_captured = wui_tk_widget_is_captured(widget);
        }
        return true;
    }
    if (p->button == 0 && pointer_is_local(t)) {
        if (p->kind == WUI_TK_POINTER_PRESS)
            wui_tk_widget_capture_pointer(widget);
        else if (p->kind == WUI_TK_POINTER_RELEASE)
            wui_tk_widget_release_pointer(widget);
        select_text(t, p, local, event->time_ms);
        autoscroll_update(t, p, local);
        changed(view);
        return true;
    }
    if (p->button == 1 && p->kind == WUI_TK_POINTER_PRESS) {
        if (wui_tk_yasl_window_surface(w))
            wui_tk_yasl_window_paste(w, WUI_TK_YASL_PRIMARY);
        return true;
    }
    if (p->button >= WUI_TK_POINTER_WHEEL_UP)
        return true;
    if (p->kind == WUI_TK_POINTER_MOTION && p->button == 3)
        t->selection.pressed = false;
    return false;
}

static wui_tk_cursor view_cursor(const struct wui_tk_widget *widget,
                                 wui_tk_vec2i pos)
{
    (void)pos;
    const struct terminal_view *view = view_of(widget);
    struct terminal *t = view_terminal(widget);
    if (!t->session.term)
        return WUI_TK_CURSOR_ARROW;
    if (t->selection.pressed)
        return WUI_TK_CURSOR_TEXT_INPUT;
    wui_tk_yasl_window *w = t->window;
    bool local = w && ((wui_tk_yasl_window_modifiers(w) & WUI_TK_INPUT_MOD_SHIFT) ||
                       (view->cached_cursor_valid
                            ? view->cached_mouse_off
                            : terminal_pointer_selects_text(t->session.term)));
    if (!local)
        return WUI_TK_CURSOR_ARROW;
    if (view->hover_link)
        return WUI_TK_CURSOR_HAND;
    if (view->cached_cursor_valid)
        return view->cached_pointer_cursor;
    char *shape = wsap_vtcore_pointer_shape(t->session.term);
    wui_tk_cursor cursor = WUI_TK_CURSOR_TEXT_INPUT;
    if (shape && !strcmp(shape, "pointer"))
        cursor = WUI_TK_CURSOR_HAND;
    else if (shape && !strcmp(shape, "default"))
        cursor = WUI_TK_CURSOR_ARROW;
    wsap_vtcore_text_free(shape);
    return cursor;
}

static struct {
    wui_tk_part_id drop_target;
} view_parts;

static void view_parts_init(void)
{
    if (view_parts.drop_target)
        return;
    view_parts.drop_target = wui_tk_part_intern("terminal-drop-target");
}

static void paint_drop_hover(const struct wui_tk_widget *widget,
                             wui_tk_paint_context *paint)
{
    wui_tk_css_style st = wui_tk_widget_part(widget, view_parts.drop_target, 0);
    float widget_opacity = wui_tk_css_effective_opacity(&widget->style);
    float opacity = widget_opacity * wui_tk_css_effective_opacity(&st);
    wui_tk_paint_box_style box = wui_tk_paint_box_style_of(
        &st, &widget->style_scale);
    box.bg_color = wui_tk_color_opacity(
        (st.has_flags & WUI_TK_CSS_HAS_BG_COLOR) ? st.bg_color
                                                 : wui_tk_color_from_argb32(0x3389B4FAu),
        opacity);
    box.border_color = wui_tk_color_opacity(
        (st.has_flags & WUI_TK_CSS_HAS_BORDER_COLOR) ? st.border_color
                                                     : wui_tk_color_from_argb32(0xFF89B4FAu),
        opacity);
    box.border_width = wui_tk_css_resolve_int(st.border_width, 0,
                                              wui_tk_widget_px(widget, 2),
                                              &widget->style_scale, true);
    wui_tk_paint_box(paint, wui_tk_paint_bounds(paint), &box, NULL);
}

static void view_paint(const struct wui_tk_widget *widget,
                       wui_tk_paint_context *paint)
{
    struct terminal_view *view = view_of(widget);
    if (view->drop_hover)
        paint_drop_hover(widget, paint);
    if (view->visual_bell_until_ms > yasl_time_ns() / 1000000)
        wui_tk_paint_rect(paint, wui_tk_paint_bounds(paint),
                          wui_tk_color_opacity(
                              wui_tk_color_from_argb32(0x40FFFFFFu),
                              wui_tk_css_effective_opacity(&widget->style)));
    const struct terminal_preedit *p = &view->preedit;
    if (!p->text[0])
        return;
    wui_tk_grid_text_style style = {
        .advance = p->caret.width, .cell_h = p->caret.height,
    };
    size_t len = strlen(p->text);
    wui_tk_rect2i box = wui_tk_rect2i_from_pos_size(
        wui_tk_widget_to_local(widget, wui_tk_rect2i_pos(p->caret)),
        wui_tk_vec2i_make(
            wui_tk_sat_i32((int64_t)wui_tk_utf8_run_cells(wui_tk_str_from(p->text, len)) *
                           style.advance),
            style.cell_h));
    int line = style.cell_h / 16 > 1 ? style.cell_h / 16 : 1;
    wui_tk_color fg = wui_tk_color_from_argb32(p->fg);
    wui_tk_color bg = wui_tk_color_from_argb32(p->bg);
    wui_tk_paint_rect(paint, box, bg);
    wui_tk_paint_text(paint, box, style, fg, wui_tk_str_from(p->text, len));
    wui_tk_paint_rect(paint, wui_tk_rect2i_make(
        box.x, box.y + box.height - line, box.width, line), fg);
    if (p->cursor_begin < 0)
        return;
    int x0 = box.x + wui_tk_sat_i32((int64_t)wui_tk_utf8_run_cells(
                 wui_tk_str_from(p->text, (size_t)p->cursor_begin)) * style.advance);
    int x1 = box.x + wui_tk_sat_i32((int64_t)wui_tk_utf8_run_cells(
                 wui_tk_str_from(p->text, (size_t)p->cursor_end)) * style.advance);
    if (x1 > x0)
        wui_tk_paint_rect(paint, wui_tk_rect2i_make(
            x0, box.y + box.height - 3 * line, x1 - x0, 3 * line), fg);
    else
        wui_tk_paint_rect(paint, wui_tk_rect2i_make(
            x0, box.y, line, box.height), fg);
}

static inline size_t accessibility_utf8_len(uint32_t cp)
{
    if (cp < 0x80u)
        return 1;
    if (cp < 0x800u)
        return 2;
    if (cp < 0x10000u || cp > 0x10ffffu)
        return 3;
    return 4;
}

static bool accessibility_cell_blank(const struct wsap_vtcore_snapshot *snapshot,
                                     const struct wsap_vtcore_cell *cell)
{
    if (!cell || !cell->width || !cell->text || cell->text == ' ' ||
        (cell->attrs & WSAP_VTCORE_ATTR_WRAP_PAD))
        return true;
    if (!(cell->text & WSAP_VTCORE_TEXT_CLUSTER))
        return false;
    int n = 0;
    const uint32_t *cps = wsap_vtcore_snapshot_cluster_direct(snapshot, cell->text, &n);
    if (!cps || n <= 0)
        return true;
    for (int i = 0; i < n; i++)
        if (cps[i] != ' ')
            return false;
    return true;
}

static inline void accessibility_stream_bytes(const char *src, size_t len,
                                              size_t *skip, char *out,
                                              size_t *copied, size_t capacity)
{
    if (*skip >= len) {
        *skip -= len;
        return;
    }
    if (*skip > 0) {
        src += *skip;
        len -= *skip;
        *skip = 0;
    }
    size_t avail = capacity - *copied;
    size_t take = len < avail ? len : avail;
    memcpy(out + *copied, src, take);
    *copied += take;
}

static inline void accessibility_stream_cell(const struct wsap_vtcore_snapshot *snapshot,
                                             const struct wsap_vtcore_cell *cell,
                                             size_t *skip, char *out,
                                             size_t *copied, size_t capacity)
{
    if (!cell || !cell->width || (cell->attrs & WSAP_VTCORE_ATTR_WRAP_PAD))
        return;
    uint32_t text = cell->text;
    if (!text) {
        if (*skip > 0)
            (*skip)--;
        else
            out[(*copied)++] = ' ';
        return;
    }
    if (!(text & WSAP_VTCORE_TEXT_CLUSTER)) {
        if (text < 0x80u) {
            if (*skip > 0)
                (*skip)--;
            else
                out[(*copied)++] = (char)text;
            return;
        }
        char encoded[4];
        int bytes = wsap_vtcore_utf8_encode(text, encoded);
        if (bytes > 0)
            accessibility_stream_bytes(encoded, (size_t)bytes, skip, out, copied, capacity);
        return;
    }
    int n = 0;
    const uint32_t *cps = wsap_vtcore_snapshot_cluster_direct(snapshot, text, &n);
    if (!cps || n <= 0) {
        if (*skip > 0)
            (*skip)--;
        else
            out[(*copied)++] = ' ';
        return;
    }
    for (int i = 0; i < n && *copied < capacity; i++) {
        uint32_t cp = cps[i];
        if (cp < 0x80u) {
            if (*skip > 0)
                (*skip)--;
            else
                out[(*copied)++] = (char)cp;
        } else {
            char encoded[4];
            int bytes = wsap_vtcore_utf8_encode(cp, encoded);
            if (bytes > 0)
                accessibility_stream_bytes(encoded, (size_t)bytes, skip, out, copied, capacity);
        }
    }
}

/* The accessibility document of the terminal is the text of every history
 * row, then the text of the live screen. The view offset does not change
 * it. The provider keeps the byte offset of each history line and no text.
 * A read builds the rows of its range only. */

/* The count of the index lines. */
static size_t accessibility_line_total(const struct terminal_view *view)
{
    return view->accessibility_line_count - view->accessibility_line_first;
}

/* Index line i, with its offset in the document and its history row. */
static struct terminal_text_line accessibility_line(const struct terminal_view *view,
                                                    size_t i)
{
    struct terminal_text_line line =
        view->accessibility_lines[view->accessibility_line_first + i];
    line.offset -= view->accessibility_offset_origin;
    line.row -= view->accessibility_row_origin;
    return line;
}

/* Adds an index line at a document offset and a history row. A full store
 * first moves its lines to the front when a quarter of it holds dropped
 * lines, so each line moves a few times at most. */
static bool accessibility_line_add(struct terminal_view *view, size_t offset,
                                   size_t bytes, size_t row, size_t rows)
{
    if (view->accessibility_line_count == view->accessibility_line_capacity) {
        size_t first = view->accessibility_line_first;
        if (first && first >= view->accessibility_line_capacity / 4) {
            memmove(view->accessibility_lines, view->accessibility_lines + first,
                    (view->accessibility_line_count - first) *
                        sizeof(*view->accessibility_lines));
            view->accessibility_line_count -= first;
            view->accessibility_line_first = 0;
        } else {
            size_t capacity = view->accessibility_line_capacity
                ? view->accessibility_line_capacity * 2 : 256;
            void *lines = realloc(view->accessibility_lines,
                                  capacity * sizeof(*view->accessibility_lines));
            if (!lines)
                return false;
            view->accessibility_lines = lines;
            view->accessibility_line_capacity = capacity;
        }
    }
    view->accessibility_lines[view->accessibility_line_count++] =
        (struct terminal_text_line){
            .offset = offset + view->accessibility_offset_origin,
            .bytes = bytes,
            .row = row + view->accessibility_row_origin,
            .rows = rows,
        };
    return true;
}

/* Drops the first `count` index lines: they left the history. The other
 * lines keep their entries. The origins move, so their offsets and rows
 * start at zero again. Call it with fewer lines than the index holds. */
static void accessibility_lines_drop(struct terminal_view *view, size_t count)
{
    view->accessibility_line_first += count;
    const struct terminal_text_line *first =
        &view->accessibility_lines[view->accessibility_line_first];
    view->accessibility_history_length -=
        first->offset - view->accessibility_offset_origin;
    view->accessibility_rows -= first->row - view->accessibility_row_origin;
    view->accessibility_offset_origin = first->offset;
    view->accessibility_row_origin = first->row;
}

/* Splits the text of the history rows [first_row, first_row + row_count)
 * into logical lines. A soft-wrapped row joins the next row, so the text has
 * no newline between them. `wrapped[i]` is true when row `first_row + i`
 * joins the row after it. */
static bool accessibility_lines_parse(struct terminal_view *view,
                                      const char *text, size_t text_len,
                                      const bool *wrapped, size_t first_row,
                                      size_t row_count, size_t base_offset)
{
    size_t pos = 0, row = 0;
    while (row < row_count && pos <= text_len) {
        size_t line_rows = 1;
        while (row + line_rows < row_count &&
               wrapped[row + line_rows - 1])
            line_rows++;
        const char *newline = memchr(text + pos, '\n', text_len - pos);
        size_t bytes = newline ? (size_t)(newline - (text + pos)) + 1
                               : text_len - pos;
        if (!accessibility_line_add(view, base_offset + pos, bytes,
                                    first_row + row, line_rows))
            return false;
        pos += bytes;
        row += line_rows;
    }
    view->accessibility_open_line = row_count && wrapped[row_count - 1];
    /* The last line continues below the history part. Count its trailing
     * blanks: they drop when the rows below hold no text. */
    view->accessibility_open_blanks = 0;
    if (view->accessibility_open_line) {
        size_t end = text_len;
        while (end > 0 && (unsigned char)text[end - 1] <= ' ' &&
               text[end - 1] != '\n') {
            end--;
            view->accessibility_open_blanks++;
        }
    }
    return true;
}

static bool accessibility_index_rebuild(struct terminal_view *view,
                                        struct wsap_vtcore *term, size_t rows)
{
    view->accessibility_line_first = 0;
    view->accessibility_line_count = 0;
    view->accessibility_offset_origin = 0;
    view->accessibility_row_origin = 0;
    view->accessibility_history_length = 0;
    view->accessibility_open_line = false;
    view->accessibility_open_blanks = 0;
    if (!rows)
        return true;
    bool *wrapped = malloc(rows * sizeof(*wrapped));
    if (!wrapped)
        return false;
    char *text = wsap_vtcore_history_text_range(term, 0, (int)rows, wrapped);
    if (!text) {
        free(wrapped);
        return false;
    }
    size_t length = strlen(text);
    bool ok = accessibility_lines_parse(view, text, length, wrapped, 0, rows, 0);
    if (ok)
        view->accessibility_history_length = length;
    wsap_vtcore_text_free(text);
    free(wrapped);
    return ok;
}

/* Adds the history rows that came after the indexed rows. A line that
 * continues into the screen grows with the new rows, so its index entry is
 * read again from its start row. */
static bool accessibility_index_append(struct terminal_view *view,
                                       struct wsap_vtcore *term, size_t rows)
{
    size_t first = view->accessibility_rows;
    size_t base = view->accessibility_history_length;
    size_t total = accessibility_line_total(view);
    if (view->accessibility_open_line && total) {
        struct terminal_text_line last = accessibility_line(view, total - 1);
        first = last.row;
        base = last.offset;
        view->accessibility_history_length = base;
        view->accessibility_line_count--;
    }
    if (first >= rows) {
        view->accessibility_open_line = false;
        view->accessibility_open_blanks = 0;
        return true;
    }
    size_t count = rows - first;
    bool *wrapped = malloc(count * sizeof(*wrapped));
    if (!wrapped)
        return false;
    char *text = wsap_vtcore_history_text_range(term, (int)first, (int)count,
                                                wrapped);
    if (!text) {
        free(wrapped);
        return false;
    }
    size_t length = strlen(text);
    bool ok = accessibility_lines_parse(view, text, length, wrapped, first,
                                        count, base);
    if (ok)
        view->accessibility_history_length = base + length;
    wsap_vtcore_text_free(text);
    free(wrapped);
    return ok;
}

static int accessibility_history_rows(struct wsap_vtcore *term)
{
    int total = wsap_vtcore_history_rows(term);
    return total < 0 ? 0 : total;
}

/* Keeps the index of the history rows. The generation changes on any
 * history change. While the epoch stays the same, the lines that left are
 * the oldest lines, and the first line ID grows by their count. The index
 * then drops them from its front and adds the new rows. Any other change
 * rebuilds the index. The index does not depend on the screen rows or on
 * the view offset. */
static bool accessibility_rows_sync(struct terminal_view *view,
                                    struct wsap_vtcore *term)
{
    int rows = accessibility_history_rows(term);
    uint64_t generation = wsap_vtcore_history_generation(term);
    if (view->accessibility_valid &&
        generation == view->accessibility_generation &&
        (size_t)rows == view->accessibility_rows)
        return true;
    uint64_t epoch = wsap_vtcore_history_epoch(term);
    uint64_t first_line = rows > 0 ? wsap_vtcore_history_first_line(term) : 0;
    int cols = wsap_vtcore_size(term).x;
    bool rebuild = !view->accessibility_valid ||
                   epoch != view->accessibility_epoch ||
                   cols != view->accessibility_cols;
    size_t total = accessibility_line_total(view);
    if (!rebuild && total && first_line != view->accessibility_first_line) {
        uint64_t gone = first_line - view->accessibility_first_line;
        if (first_line < view->accessibility_first_line || gone >= total)
            rebuild = true;
        else
            accessibility_lines_drop(view, (size_t)gone);
    }
    if ((size_t)rows < view->accessibility_rows)
        rebuild = true;
    bool ok = rebuild
        ? accessibility_index_rebuild(view, term, (size_t)rows)
        : accessibility_index_append(view, term, (size_t)rows);
    if (ok) {
        view->accessibility_rows = (size_t)rows;
        view->accessibility_generation = generation;
        view->accessibility_epoch = epoch;
        view->accessibility_first_line = first_line;
        view->accessibility_cols = cols;
    }
    view->accessibility_valid = ok;
    return ok;
}

static inline size_t accessibility_cell_bytes(
    const struct wsap_vtcore_snapshot *snapshot,
    const struct wsap_vtcore_cell *cell)
{
    if (!cell || !cell->width || (cell->attrs & WSAP_VTCORE_ATTR_WRAP_PAD))
        return 0;
    uint32_t text = cell->text;
    if (!text)
        return 1;
    if (!(text & WSAP_VTCORE_TEXT_CLUSTER))
        return accessibility_utf8_len(text);
    int count = 0;
    const uint32_t *cps = wsap_vtcore_snapshot_cluster_direct(snapshot, text, &count);
    if (!cps || count <= 0)
        return 1;
    size_t bytes = 0;
    for (int i = 0; i < count; i++)
        bytes += accessibility_utf8_len(cps[i]);
    return bytes;
}

/* The first column after the text and the selection of row y. */
static int accessibility_row_end_col(const struct wsap_vtcore_snapshot *snapshot,
                                     int y, int cols)
{
    const struct wsap_vtcore_cell *cells = wsap_vtcore_snapshot_row(snapshot, y);
    int last_col = -1;
    for (int x = cols - 1; cells && x >= 0; x--) {
        if (!accessibility_cell_blank(snapshot, &cells[x])) {
            last_col = x;
            break;
        }
    }
    struct wsap_vtcore_span selection =
        wsap_vtcore_snapshot_row_selection(snapshot, y);
    int end_col = last_col + 1;
    if (selection.end > end_col)
        end_col = selection.end;
    if (end_col < 0)
        end_col = 0;
    if (end_col > cols)
        end_col = cols;
    return end_col;
}

/* The accessibility document has one shape. A logical line is one or more
 * rows joined at a soft wrap. A joined row keeps all of its cells, and a
 * wrap pad cell adds no bytes. The line drops its trailing blank cells, also
 * those of a joined row when the rows after it hold no text. The text of a
 * line then does not depend on the width. One '\n' ends each logical line.
 * The history part follows the same rule through
 * wsap_vtcore_history_text_range(). */
static int accessibility_line_end_row(const struct wsap_vtcore_snapshot *snapshot,
                                      int y, int last_row)
{
    while (y < last_row && wsap_vtcore_snapshot_row_wrapped(snapshot, y))
        y++;
    return y;
}

/* The last row of the line [y, line_end] with text or a selection, or y - 1
 * when no row has one. Writes that row's end column to out_end_col if set. */
static int accessibility_line_text_row(const struct wsap_vtcore_snapshot *snapshot,
                                       int y, int line_end, int cols,
                                       int *out_end_col)
{
    int row = line_end;
    while (row >= y) {
        int end_col = accessibility_row_end_col(snapshot, row, cols);
        if (end_col > 0) {
            if (out_end_col)
                *out_end_col = end_col;
            return row;
        }
        row--;
    }
    if (out_end_col)
        *out_end_col = 0;
    return row;
}

/* The last row that holds text, or the cursor row. */
static int accessibility_last_row(const struct wsap_vtcore_snapshot *snapshot)
{
    const struct wsap_vtcore_view *term_view = wsap_vtcore_snapshot_view(snapshot);
    int rows = term_view->size.y;
    int cols = term_view->size.x;
    int last_row = -1;
    for (int y = rows - 1; y >= 0; y--) {
        if (accessibility_row_end_col(snapshot, y, cols) > 0) {
            last_row = y;
            break;
        }
    }
    if (term_view->cursor.visible && term_view->cursor.pos.y >= 0 &&
        term_view->cursor.pos.y < rows &&
        term_view->cursor.pos.y > last_row)
        last_row = term_view->cursor.pos.y;
    return last_row;
}

static uint64_t accessibility_mix(uint64_t hash, uint64_t value)
{
    return (hash ^ value) * UINT64_C(1099511628211);
}

/* Updates the persistent live-screen snapshot in place. The provider does not
 * use terminal->snapshot: the render path owns that snapshot, and it follows
 * the view offset. Call with the term lock held. */
static struct wsap_vtcore_snapshot *accessibility_snapshot_refresh(
    struct terminal_view *view, struct wsap_vtcore *term)
{
    if (!view->accessibility_snapshot) {
        view->accessibility_snapshot = wsap_vtcore_snapshot_new();
        if (!view->accessibility_snapshot)
            return NULL;
        view->accessibility_measure_valid = false;
    }
    if (!wsap_vtcore_snapshot_update_live(view->accessibility_snapshot, term))
        return NULL;
    return view->accessibility_snapshot;
}

/* Takes a temporary live-screen snapshot when accessibility_snapshot is pinned
 * by an active provider lock on the same thread. */
static struct wsap_vtcore_snapshot *accessibility_snapshot_take(struct wsap_vtcore *term)
{
    struct wsap_vtcore_snapshot *snapshot = wsap_vtcore_snapshot_new();
    if (!snapshot)
        return NULL;
    if (!wsap_vtcore_snapshot_update_live(snapshot, term)) {
        wsap_vtcore_snapshot_free(snapshot);
        return NULL;
    }
    return snapshot;
}

/* The index line that holds history row `row`. */
static size_t accessibility_row_line(const struct terminal_view *view,
                                     size_t row)
{
    size_t low = 0, high = accessibility_line_total(view);
    while (low + 1 < high) {
        size_t mid = low + (high - low) / 2;
        if (accessibility_line(view, mid).row <= row)
            low = mid;
        else
            high = mid;
    }
    return low;
}

/* The document offset of column `col` of history row `row`. The cells are
 * those of the row as a snapshot shows it. The offset stops at the end of
 * the text of its line. */
static size_t accessibility_history_offset(const struct terminal_view *view,
                                           struct wsap_vtcore *term,
                                           const struct wsap_vtcore_snapshot *snapshot,
                                           int y, size_t row, int col,
                                           size_t history_length)
{
    size_t index = accessibility_row_line(view, row);
    struct terminal_text_line found = accessibility_line(view, index);
    const struct terminal_text_line *line = &found;
    size_t offset = line->offset;
    if (row > line->row) {
        char *before = wsap_vtcore_history_text_range(
            term, (int)line->row, (int)(row - line->row), NULL);
        if (before) {
            offset += strlen(before);
            wsap_vtcore_text_free(before);
        }
    }
    const struct wsap_vtcore_cell *cells = wsap_vtcore_snapshot_row(snapshot, y);
    for (int x = 0; cells && x < col; x++)
        offset += accessibility_cell_bytes(snapshot, &cells[x]);
    bool open = index + 1 == accessibility_line_total(view) &&
                view->accessibility_open_line;
    size_t end = line->offset + line->bytes - (open || !line->bytes ? 0 : 1);
    if (end > history_length)
        end = history_length;
    return offset < end ? offset : end;
}

/* Adds the selection of the history rows that a scrolled view shows. The
 * live snapshot holds the selection of the screen rows only. */
static void accessibility_history_selection(const struct terminal_view *view,
                                            struct wsap_vtcore *term,
                                            struct accessibility_document *doc)
{
    struct wsap_vtcore_scrollback scrollback = wsap_vtcore_scrollback(term);
    if (scrollback.offset <= 0 || !accessibility_line_total(view) ||
        !wsap_vtcore_has_selection(term))
        return;
    struct wsap_vtcore_snapshot *shown = wsap_vtcore_snapshot_new();
    if (!shown)
        return;
    if (wsap_vtcore_snapshot_update(shown, term)) {
        const struct wsap_vtcore_view *term_view = wsap_vtcore_snapshot_view(shown);
        int cols = term_view->size.x;
        size_t rows = view->accessibility_rows;
        long top = (long)rows - scrollback.offset;
        for (int y = 0; y < term_view->size.y; y++) {
            if (top + y < 0)
                continue;
            size_t row = (size_t)(top + y);
            if (row >= rows)
                break;
            struct wsap_vtcore_span span =
                wsap_vtcore_snapshot_row_selection(shown, y);
            int begin = span.begin < 0 ? 0 : span.begin > cols ? cols : span.begin;
            int end = span.end > cols ? cols : span.end;
            if (end <= begin)
                continue;
            size_t start = accessibility_history_offset(
                view, term, shown, y, row, begin, doc->history_length);
            if (!doc->has_selection) {
                doc->selection_start = start;
                doc->has_selection = true;
            }
            doc->selection_end = accessibility_history_offset(
                view, term, shown, y, row, end, doc->history_length);
        }
    }
    wsap_vtcore_snapshot_free(shown);
}

static bool accessibility_document_measure(struct terminal_view *view,
                                           struct wsap_vtcore *term,
                                           const struct wsap_vtcore_snapshot *snapshot,
                                           struct accessibility_document *doc)
{
    const struct wsap_vtcore_view *term_view = wsap_vtcore_snapshot_view(snapshot);
    uint64_t snap_ver = term_view->version;
    uint64_t hist_gen = wsap_vtcore_history_generation(term);
    int hist_rows = accessibility_history_rows(term);
    bool has_sel = wsap_vtcore_has_selection(term);
    int scroll_off = wsap_vtcore_scrollback(term).offset;
    if (view->accessibility_measure_valid &&
        view->accessibility_valid &&
        snapshot == view->accessibility_snapshot &&
        snap_ver != 0 &&
        snap_ver == view->accessibility_measure_snap_version &&
        hist_gen == view->accessibility_measure_history_gen &&
        hist_rows == view->accessibility_measure_history_rows &&
        has_sel == view->accessibility_measure_has_selection &&
        scroll_off == view->accessibility_measure_scroll_offset &&
        !(has_sel && scroll_off > 0)) {
        *doc = view->accessibility_measure_doc;
        return true;
    }
    if (!accessibility_rows_sync(view, term))
        return false;
    *doc = (struct accessibility_document){
        .history_length = view->accessibility_history_length,
    };
    int cols = term_view->size.x;
    int last_row = accessibility_last_row(snapshot);
    /* The last history line continues in the first view line. With no text
     * there, the line ends in the history part and drops its blanks. */
    if (view->accessibility_open_line &&
        accessibility_line_text_row(
            snapshot, 0, accessibility_line_end_row(snapshot, 0, last_row),
            cols, NULL) < 0)
        doc->history_length -= view->accessibility_open_blanks;
    if (has_sel && scroll_off > 0)
        accessibility_history_selection(view, term, doc);
    int cursor_y = term_view->cursor.pos.y;
    int cursor_x = term_view->cursor.pos.x;
    size_t offset = doc->history_length;
    for (int y = 0; y <= last_row; ) {
        int line_end = accessibility_line_end_row(snapshot, y, last_row);
        int text_end_col = 0;
        int text_row = accessibility_line_text_row(snapshot, y, line_end, cols,
                                                   &text_end_col);
        for (int row = y; row <= line_end; row++) {
            int end_col = row < text_row ? cols : row == text_row ? text_end_col : 0;
            const struct wsap_vtcore_cell *cells =
                wsap_vtcore_snapshot_row(snapshot, row);
            int caret_col = -1;
            if (term_view->cursor.visible && row == cursor_y) {
                caret_col = cursor_x < 0 ? 0 : cursor_x > end_col
                    ? end_col : cursor_x;
            }
            int sel_begin = -1, sel_end = -1;
            if (has_sel) {
                struct wsap_vtcore_span selection =
                    wsap_vtcore_snapshot_row_selection(snapshot, row);
                if (selection.end > selection.begin) {
                    sel_begin = selection.begin < 0 ? 0 : selection.begin;
                    if (sel_begin > end_col)
                        sel_begin = end_col;
                    sel_end = selection.end < sel_begin ? sel_begin : selection.end;
                    if (sel_end > end_col)
                        sel_end = end_col;
                }
            }
            if (!cells) {
                if (caret_col >= 0)
                    doc->caret_offset = offset;
                if (sel_begin >= 0) {
                    if (!doc->has_selection) {
                        doc->selection_start = offset;
                        doc->has_selection = true;
                    }
                    doc->selection_end = offset;
                }
                continue;
            }
            if (caret_col < 0 && sel_begin < 0) {
                for (int x = 0; x < end_col; x++)
                    offset += accessibility_cell_bytes(snapshot, &cells[x]);
            } else {
                for (int x = 0; x < end_col; x++) {
                    if (x == caret_col)
                        doc->caret_offset = offset;
                    if (x == sel_begin && !doc->has_selection) {
                        doc->selection_start = offset;
                        doc->has_selection = true;
                    }
                    if (x == sel_end)
                        doc->selection_end = offset;
                    offset += accessibility_cell_bytes(snapshot, &cells[x]);
                }
                if (caret_col == end_col)
                    doc->caret_offset = offset;
                if (sel_begin == end_col && !doc->has_selection) {
                    doc->selection_start = offset;
                    doc->has_selection = true;
                }
                if (sel_end == end_col)
                    doc->selection_end = offset;
            }
        }
        if (line_end < last_row)
            offset += 1;
        y = line_end + 1;
    }
    doc->length = offset;
    /* A provider node keeps its pointer, offset, and length, so the version
     * carries the document content to the publish compare. */
    uint64_t version = UINT64_C(1469598103934665603);
    version = accessibility_mix(version, view->accessibility_generation);
    version = accessibility_mix(version, doc->history_length);
    version = accessibility_mix(version, doc->length);
    version = accessibility_mix(version, doc->caret_offset);
    version = accessibility_mix(version, doc->selection_start);
    version = accessibility_mix(version, doc->selection_end);
    for (int y = 0; y <= last_row; y++) {
        version = accessibility_mix(version,
                                    wsap_vtcore_snapshot_row_key(snapshot, y));
        version = accessibility_mix(version,
                                    wsap_vtcore_snapshot_row_wrapped(snapshot, y));
    }
    doc->version = version;
    if (snapshot == view->accessibility_snapshot && snap_ver != 0) {
        view->accessibility_measure_doc = *doc;
        view->accessibility_measure_snap_version = snap_ver;
        view->accessibility_measure_history_gen = hist_gen;
        view->accessibility_measure_history_rows = hist_rows;
        view->accessibility_measure_scroll_offset = scroll_off;
        view->accessibility_measure_has_selection = has_sel;
        view->accessibility_measure_valid = true;
    }
    return true;
}

/* The line that holds byte `offset` of the history part. */
static size_t accessibility_history_line(const struct terminal_view *view,
                                         size_t offset)
{
    size_t low = 0, high = accessibility_line_total(view);
    while (low + 1 < high) {
        size_t mid = low + (high - low) / 2;
        if (accessibility_line(view, mid).offset <= offset)
            low = mid;
        else
            high = mid;
    }
    return low;
}

/* Updates the persistent snapshot and measures the provider cache. Call with
 * the term lock held. */
static void accessibility_cache_fill(struct terminal_view *view,
                                     struct wsap_vtcore *term)
{
    struct wsap_vtcore_snapshot *snapshot =
        accessibility_snapshot_refresh(view, term);
    view->accessibility_document = (struct accessibility_document){0};
    view->accessibility_document_valid = snapshot &&
        accessibility_document_measure(view, term, snapshot,
                                       &view->accessibility_document);
    view->accessibility_document_generation =
        wsap_vtcore_history_generation(term);
    view->accessibility_document_rows = accessibility_history_rows(term);
}

/* Returns the provider cache when this thread holds the provider lock, or
 * NULL when no thread holds it. Call it with the term lock held. The term
 * lock nests on one thread and the lock depth changes only under the term
 * lock, so a depth above zero means that this thread holds the cache. A
 * history change on this thread since the fill makes the history index
 * disagree with the term, so the call fills the cache again. */
static const struct accessibility_document *accessibility_cache(
    struct terminal_view *view, struct wsap_vtcore *term)
{
    if (view->accessibility_lock_depth <= 0)
        return NULL;
    if (wsap_vtcore_history_generation(term) !=
            view->accessibility_document_generation ||
        accessibility_history_rows(term) != view->accessibility_document_rows)
        accessibility_cache_fill(view, term);
    return &view->accessibility_document;
}

static void accessibility_provider_lock(void *instance)
{
    struct terminal *terminal = instance;
    if (!terminal || !terminal->session.term)
        return;
    struct terminal_view *view = &terminal->view;
    struct wsap_vtcore *term = terminal->session.term;
    wsap_vtcore_lock(term);
    view->accessibility_lock_depth++;
    if (view->accessibility_lock_depth == 1)
        accessibility_cache_fill(view, term);
}

static void accessibility_provider_unlock(void *instance)
{
    struct terminal *terminal = instance;
    if (!terminal || !terminal->session.term)
        return;
    struct terminal_view *view = &terminal->view;
    struct wsap_vtcore *term = terminal->session.term;
    /* The depth changes only under the term lock. A depth above zero then
     * means that this thread holds one provider lock. */
    wsap_vtcore_lock(term);
    if (view->accessibility_lock_depth > 0) {
        view->accessibility_lock_depth--;
        if (view->accessibility_lock_depth == 0) {
            view->accessibility_document = (struct accessibility_document){0};
            view->accessibility_document_valid = false;
        }
        wsap_vtcore_unlock(term);
    }
    wsap_vtcore_unlock(term);
}

static size_t accessibility_provider_length(void *instance)
{
    struct terminal *terminal = instance;
    if (!terminal || !terminal->session.term)
        return 0;
    struct terminal_view *view = &terminal->view;
    struct wsap_vtcore *term = terminal->session.term;
    size_t length = 0;
    wsap_vtcore_lock(term);
    const struct accessibility_document *cached =
        accessibility_cache(view, term);
    if (cached) {
        if (view->accessibility_document_valid)
            length = cached->length;
    } else {
        struct wsap_vtcore_snapshot *snapshot =
            accessibility_snapshot_refresh(view, term);
        struct accessibility_document doc = {0};
        if (snapshot &&
            accessibility_document_measure(view, term, snapshot, &doc))
            length = doc.length;
    }
    wsap_vtcore_unlock(term);
    return length;
}

static size_t accessibility_provider_read(void *instance, size_t offset,
                                          char *out, size_t capacity)
{
    struct terminal *terminal = instance;
    if (!terminal || !terminal->session.term || !out || !capacity)
        return 0;
    struct terminal_view *view = &terminal->view;
    struct wsap_vtcore *term = terminal->session.term;
    struct wsap_vtcore_snapshot *snapshot = NULL;
    const struct wsap_vtcore_view *term_view = NULL;
    struct accessibility_document doc = {0};
    size_t copied = 0;
    wsap_vtcore_lock(term);
    const struct accessibility_document *cached =
        accessibility_cache(view, term);
    if (cached) {
        if (!view->accessibility_document_valid)
            goto done;
        snapshot = view->accessibility_snapshot;
        doc = *cached;
        if (offset >= doc.length)
            goto done;
    } else {
        snapshot = accessibility_snapshot_refresh(view, term);
        if (!snapshot)
            goto done;
        if (!accessibility_document_measure(view, term, snapshot, &doc) ||
            offset >= doc.length)
            goto done;
    }
    term_view = wsap_vtcore_snapshot_view(snapshot);
    while (copied < capacity && offset + copied < doc.length) {
        size_t at = offset + copied;
        if (at < doc.history_length) {
            if (!accessibility_line_total(view))
                break;
            struct terminal_text_line first =
                accessibility_line(view, accessibility_history_line(view, at));
            size_t within = at - first.offset;
            if (within >= first.bytes)
                break;
            size_t take = doc.history_length - at;
            if (take > capacity - copied)
                take = capacity - copied;

            /* Read adjacent lines together. End a large batch at a line boundary
             * so a long wrapped line is decoded only once during this read. */
            struct terminal_text_line last = first;
            if (take > first.bytes - within) {
                const size_t batch = 64 * 1024;
                size_t extent = take < batch ? take : batch;
                last = accessibility_line(view, accessibility_history_line(view, at + extent - 1));
                size_t through_last = last.offset + last.bytes - at;
                if (take > through_last)
                    take = through_last;
            }
            size_t rows = last.row + last.rows - first.row;
            char *history = wsap_vtcore_history_text_range(
                term, (int)first.row, (int)rows, NULL);
            if (!history)
                break;
            size_t available = strlen(history);
            if (within >= available) {
                wsap_vtcore_text_free(history);
                break;
            }
            if (take > available - within)
                take = available - within;
            memcpy(out + copied, history + within, take);
            wsap_vtcore_text_free(history);
            copied += take;
            continue;
        }
        /* Stream live-screen rows in a single O(R * C) forward pass with zero
         * heap allocations. */
        size_t skip = at - doc.history_length;
        int last_row = accessibility_last_row(snapshot);
        int cols = term_view->size.x;
        for (int y = 0; y <= last_row && copied < capacity; ) {
            int line_end = accessibility_line_end_row(snapshot, y, last_row);
            int text_end_col = 0;
            int text_row = accessibility_line_text_row(snapshot, y, line_end,
                                                       cols, &text_end_col);
            for (int row = y; row <= line_end && copied < capacity; row++) {
                int end_col = row < text_row ? cols : row == text_row ? text_end_col : 0;
                const struct wsap_vtcore_cell *cells =
                    wsap_vtcore_snapshot_row(snapshot, row);
                for (int x = 0; cells && x < end_col && copied < capacity; x++)
                    accessibility_stream_cell(snapshot, &cells[x], &skip, out,
                                              &copied, capacity);
                if (row == line_end && line_end < last_row && copied < capacity) {
                    if (skip > 0)
                        skip--;
                    else
                        out[copied++] = '\n';
                }
            }
            y = line_end + 1;
        }
        break;
    }
done:
    wsap_vtcore_unlock(term);
    return copied;
}

/* The shortest time between two accessibility text builds. The text holds
 * the whole document. During a flood, a build at each frame costs more than
 * the parser. The first change after a quiet period goes out at once. A
 * timer sends the last change of a burst. */
#define ACCESSIBILITY_TEXT_INTERVAL_MS 100

static uint64_t accessibility_text_due(void *userdata, uint64_t id,
                                       uint64_t delay_ns)
{
    (void)id;
    (void)delay_ns;
    struct terminal *terminal = userdata;
    terminal->view.accessibility_timer = 0;
    if (terminal->window)
        wui_tk_yasl_window_redraw(terminal->window);
    return 0;
}

static void accessibility_node_spec_set(struct terminal_view *view,
                                        wui_tk_accessibility_node_spec *out)
{
    out->text = &view->accessibility_provider;
    out->text_offset = 0;
    out->text_length = SIZE_MAX;
    out->text_direction = WUI_TK_ACCESSIBILITY_TEXT_DIRECTION_LEFT_TO_RIGHT;
    out->text_version = view->accessibility_text_version;
    out->caret_offset = view->accessibility_caret_offset;
    out->selection_start = view->accessibility_selection_start;
    out->selection_end = view->accessibility_selection_end;
}

static bool terminal_view_accessibility_text(struct terminal_view *view,
                                             struct terminal *terminal,
                                             wui_tk_accessibility_node_spec *out)
{
    struct wsap_vtcore *term = terminal->session.term;
    if (!term)
        return false;
    view->accessibility_provider = (wui_tk_accessibility_text_provider){
        .instance = terminal,
        .length = accessibility_provider_length,
        .read = accessibility_provider_read,
        .lock = accessibility_provider_lock,
        .unlock = accessibility_provider_unlock,
    };
    wui_tk_yasl_window *window = terminal->window;
    uint64_t now_ms = window ? wui_tk_yasl_window_frame_time_ms(window) : 0;
    uint64_t due_ms = view->accessibility_built_ms + ACCESSIBILITY_TEXT_INTERVAL_MS;
    if (view->accessibility_text_valid &&
        view->accessibility_text_term == term && now_ms < due_ms) {
        const struct wsap_vtcore_view *rv = terminal->snapshot
            ? wsap_vtcore_snapshot_view(terminal->snapshot) : NULL;
        bool unchanged = rv && rv->version != 0 &&
                         rv->version == view->accessibility_built_render_version &&
                         rv->scroll_offset == 0;
        if (!unchanged && !view->accessibility_timer && window)
            view->accessibility_timer = yasl_loop_add_timer(
                wui_tk_yasl_window_host(window)->loop,
                (due_ms - now_ms) * UINT64_C(1000000),
                accessibility_text_due, terminal);
        accessibility_node_spec_set(view, out);
        return true;
    }
    /* The snapshot and the history index come from one term state, so the
     * caret and the version match the document. */
    wsap_vtcore_lock(term);
    bool temp = view->accessibility_lock_depth > 0;
    struct wsap_vtcore_snapshot *snapshot = temp
        ? accessibility_snapshot_take(term)
        : accessibility_snapshot_refresh(view, term);
    struct accessibility_document doc = {0};
    bool measured = snapshot &&
        accessibility_document_measure(view, term, snapshot, &doc);
    wsap_vtcore_unlock(term);
    if (temp)
        wsap_vtcore_snapshot_free(snapshot);
    if (!measured)
        return false;
    const struct wsap_vtcore_view *rv = terminal->snapshot
        ? wsap_vtcore_snapshot_view(terminal->snapshot) : NULL;
    view->accessibility_built_ms = now_ms;
    view->accessibility_built_render_version = (rv && rv->scroll_offset == 0) ? rv->version : 0;
    view->accessibility_text_term = term;
    view->accessibility_text_valid = true;
    view->accessibility_text_version = doc.version;
    view->accessibility_caret_offset = doc.caret_offset;
    view->accessibility_selection_start = doc.selection_start;
    view->accessibility_selection_end = doc.selection_end;
    accessibility_node_spec_set(view, out);
    return true;
}

static bool view_accessibility(const struct wui_tk_widget *widget,
                               wui_tk_accessibility_node_spec *out)
{
    struct terminal_view *view = view_of(widget);
    struct terminal *terminal = view_terminal(widget);
    struct wsap_vtcore *term = terminal->session.term;
    out->role = WUI_TK_ACCESSIBILITY_ROLE_TERMINAL;
    out->states |= WUI_TK_ACCESSIBILITY_STATE_READ_ONLY |
                   WUI_TK_ACCESSIBILITY_STATE_MULTILINE;
    if (!term || !terminal->snapshot || !terminal->window)
        return true;
    terminal_view_accessibility_text(view, terminal, out);
    return true;
}

static uint64_t view_tick(struct wui_tk_widget *widget, uint64_t now_ms)
{
    const struct terminal_view *view = view_of(widget);
    struct terminal *t = view_terminal(widget);
    uint64_t next = view->visual_bell_until_ms > now_ms
        ? view->visual_bell_until_ms : 0;
    uint64_t flip = view->blink_suppressed ? 0 : terminal_next_blink_ms(t, now_ms);
    if (flip && (!next || flip < next))
        next = flip;
    uint64_t text_flip = terminal_next_text_blink_ms(t, now_ms);
    if (text_flip && (!next || text_flip < next))
        next = text_flip;
    uint64_t frame = terminal_graphics_next_ms(t, now_ms);
    if (frame && (!next || frame < next))
        next = frame;
    return next;
}

static void view_prepare(struct wui_tk_widget *widget)
{
    struct terminal *t = view_terminal(widget);
    wui_tk_scrollview_set_metrics(t->scrollview, t->session.term
        ? terminal_scroll_metrics(t->session.term)
        : (wui_tk_scroll_metrics){0});
}

/* Pastes the payload of a typed drop. The window keeps the type negotiation
 * and sends the type that it picked. An image saves to a file first, and the
 * paste holds its path. A URI list becomes one text line. Other types are
 * left to the framework. */
static bool paste_drop(struct terminal *t, const wui_tk_drag_event *drag)
{
    if (!drag || !drag->data || !drag->len)
        return false;
    if (terminal_mime_is_image(drag->mime)) {
        char *path = terminal_save_dropped_image(drag->mime, drag->data,
                                                 drag->len);
        char *text = terminal_quote_path(path);
        free(path);
        if (text) {
            terminal_paste(t, text, strlen(text));
            free(text);
        }
        return true;
    }
    if (drag->mime && (!drag->mime[0] ||
                       !strcasecmp(drag->mime, "text/uri-list"))) {
        char *text = terminal_join_uri_lines(drag->data, drag->len);
        if (text) {
            terminal_paste(t, text, strlen(text));
            free(text);
        }
        return true;
    }
    return false;
}

/* Drops on any part of the terminal content arrive here. The view and the
 * scrollbar leave the event unhandled, so it bubbles to the content root. */
static bool view_drop_event(struct wui_tk_widget *widget,
                            const wui_tk_ui_event *event, void *userdata)
{
    (void)widget;
    if (event->kind != WUI_TK_EVENT_DROP)
        return false;
    return paste_drop(userdata, &event->data.drag);
}

static const wui_tk_widget_ops VIEW_OPS = {
    .name = "terminal-view",
    .prepare = view_prepare,
    .event_px = view_event,
    .cursor_px = view_cursor,
    .tick = view_tick,
    .paint_px = view_paint,
    .accessibility = view_accessibility,
    .key_release = true,
};

static bool scrollview_action(struct wui_tk_widget *source,
                              const wui_tk_action *action, void *userdata)
{
    (void)source;
    struct terminal *t = userdata;
    if (!t || action->kind != WUI_TK_ACTION_CHANGE || !t->session.term)
        return false;
    wsap_vtcore_scroll_to(t->session.term, action->index);
    terminal_show_scrollbar(t);
    return true;
}

bool terminal_view_init(struct terminal *t)
{
    view_parts_init();
    t->view = (struct terminal_view){0};
    t->view.pointer_cell = (wui_tk_vec2i){ .x = -1, .y = -1 };
    t->view.hover_cell = (wui_tk_vec2i){ .x = -1, .y = -1 };
    /* Grid metrics, hit tests, and preedit painting share device pixels. */
    wui_tk_widget_init(&t->view.widget, &VIEW_OPS, NULL);
    wui_tk_widget_set_accessible_name(&t->view.widget, "Terminal");
    wui_tk_widget_set_style_identity(&t->view.widget, "terminal-view", NULL,
                                     "terminal-view");
    t->scrollview = wui_tk_scrollview_new(NULL);
    if (!t->scrollview) {
        wui_tk_widget_destroy(&t->view.widget);
        return false;
    }
    wui_tk_scrollview_set_overlay(t->scrollview, true);
    wui_tk_scrollview_set_metrics(t->scrollview, (wui_tk_scroll_metrics){0});
    wui_tk_widget_add_child(wui_tk_scrollview_widget(t->scrollview), &t->view.widget);
    return true;
}

void terminal_view_attach(struct terminal *t)
{
    wui_tk_widget_set_action_handler(wui_tk_scrollview_widget(t->scrollview),
                                     scrollview_action, t);
    wui_tk_widget_set_event_handler(wui_tk_scrollview_widget(t->scrollview), view_drop_event, t);
}

void terminal_set_drop_hover(struct terminal *t, bool over)
{
    if (!t || t->view.drop_hover == over)
        return;
    t->view.drop_hover = over;
    changed(&t->view);
}

void terminal_view_set_preedit(struct terminal *t, const char *text,
                               int cursor_begin, int cursor_end,
                               wui_tk_rect2i caret, uint32_t fg, uint32_t bg)
{
    if (!t)
        return;
    struct terminal_preedit next = { .caret = caret, .fg = fg, .bg = bg };
    size_t len = text ? strlen(text) : 0;
    size_t off = 0;
    while (off < len) {
        uint32_t cp;
        int cells;
        int n = wui_tk_utf8_run_next(wui_tk_str_from(text + off, len - off), &cp, &cells);
        if (n <= 0 || off + (size_t)n >= sizeof(next.text))
            break;
        off += (size_t)n;
    }
    if (off)
        memcpy(next.text, text, off);
    else
        next = (struct terminal_preedit){0};
    bool shown = off && cursor_begin >= 0;
    next.cursor_begin = shown ? (cursor_begin < (int)off ? cursor_begin : (int)off) : -1;
    next.cursor_end = shown ? (cursor_end < (int)off ? cursor_end : (int)off) : -1;
    const struct terminal_preedit *cur = &t->view.preedit;
    if (!strcmp(next.text, cur->text) && wui_tk_rect2i_eq(next.caret, cur->caret) &&
        next.cursor_begin == cur->cursor_begin &&
        next.cursor_end == cur->cursor_end &&
        next.fg == cur->fg && next.bg == cur->bg)
        return;
    t->view.preedit = next;
    changed(&t->view);
}

wui_tk_rect2i terminal_view_rect(const struct terminal *t)
{
    return t ? t->view.widget.bounds : (wui_tk_rect2i){0};
}

wui_tk_vec2i terminal_cell_at(const struct terminal *t, wui_tk_vec2i pos)
{
    if (!t)
        return (wui_tk_vec2i){ .x = -1, .y = -1 };
    return cell_at(t, wui_tk_widget_to_local(&t->view.widget, pos));
}
