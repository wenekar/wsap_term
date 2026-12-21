#define _GNU_SOURCE
#include <stdlib.h>

#include "terminal/internal.h"

struct wsap_vtcore_modes terminal_input_modes(const struct terminal *t)
{
    if (!t || !t->session.term)
        return (struct wsap_vtcore_modes){0};
    return wsap_vtcore_modes(t->session.term);
}

/* The caller holds the terminal lock. Keep redraws and writes outside it. */
static bool prepare_input(struct wsap_vtcore *term)
{
    bool redraw = wsap_vtcore_cursor(term).blink;
    if (wsap_vtcore_has_selection(term)) {
        wsap_vtcore_select_clear(term);
        redraw = true;
    }
    /* Resetting an already live view is cheap. Only ask for the history
     * height if a scroll would be the sole reason to redraw. */
    if (!redraw && !wsap_vtcore_scrollback(term).offset)
        return false;
    wsap_vtcore_scroll_to(term, 0);
    return true;
}

static void write_input(struct terminal *t, const char *data, size_t len, bool redraw)
{
    session_on_keystroke(&t->session, yasl_time_ns() / 1000000);
    if (redraw && t->window)
        wui_tk_yasl_window_redraw(t->window);
    session_write_bytes(&t->session, data, len);
}

static void send_input(struct terminal *t, const char *data, size_t len)
{
    if (!t || !len || !t->session.term)
        return;
    struct wsap_vtcore *term = t->session.term;
    wsap_vtcore_lock(term);
    bool redraw = prepare_input(term);
    wsap_vtcore_unlock(term);
    write_input(t, data, len, redraw);
}

void terminal_copy(struct terminal *t)
{
    if (!t || !t->session.term || !t->window)
        return;
    char *text = wsap_vtcore_selection_text(t->session.term);
    if (text) {
        wui_tk_yasl_window_copy(t->window, WUI_TK_YASL_CLIPBOARD, text);
        wsap_vtcore_text_free(text);
    }
}

static void scroll_view_lines(struct terminal *t, int delta_lines)
{
    if (!t || !t->session.term)
        return;
    wsap_vtcore_scroll(t->session.term, delta_lines);
    selection_extend_to_pointer(&t->selection, t->session.term);
    terminal_show_scrollbar(t);
    if (t->window)
        wui_tk_yasl_window_redraw(t->window);
}

void terminal_handle_shortcut(struct terminal *t, wui_tk_command_id sc)
{
    if (!t)
        return;
    wui_tk_yasl_window *w = t->window;
    switch (sc) {
    case WUI_TK_COMMAND_FONT_LARGER:  terminal_adjust_font_size(t, 1); break;
    case WUI_TK_COMMAND_FONT_SMALLER: terminal_adjust_font_size(t, -1); break;
    case WUI_TK_COMMAND_COPY:
        if (t->session.term && wsap_vtcore_has_selection(t->session.term)) {
            terminal_copy(t);
            wsap_vtcore_select_clear(t->session.term);
            if (w)
                wui_tk_yasl_window_redraw(w);
        }
        break;
    case WUI_TK_COMMAND_PASTE:
        if (w)
            wui_tk_yasl_window_paste(w, WUI_TK_YASL_CLIPBOARD);
        break;
    case WUI_TK_COMMAND_SELECT_ALL:   terminal_select_all(t); break;
    case WUI_TK_COMMAND_KILL_LINE:    send_input(t, "\x15", 1); break;
    case WUI_TK_COMMAND_SCROLL_UP:    scroll_view_lines(t, 15); break;
    case WUI_TK_COMMAND_SCROLL_DOWN:  scroll_view_lines(t, -15); break;
    case WUI_TK_COMMAND_SETTINGS:
        if (w)
            wui_tk_yasl_host_command(w, WUI_TK_COMMAND_SETTINGS);
        break;
    default:
        break;
    }
}

_Static_assert(WUI_TK_INPUT_KEY_COUNT == (int)WSAP_VTCORE_KEY_COUNT &&
               WUI_TK_INPUT_KEY_F1 == (int)WSAP_VTCORE_KEY_F1 && WUI_TK_INPUT_KEY_KP_0 == (int)WSAP_VTCORE_KEY_KP_0 &&
               WUI_TK_INPUT_KEY_CAPS_LOCK == (int)WSAP_VTCORE_KEY_CAPS_LOCK &&
               WUI_TK_INPUT_KEY_MEDIA_PLAY == (int)WSAP_VTCORE_KEY_MEDIA_PLAY &&
               WUI_TK_INPUT_KEY_LSHIFT == (int)WSAP_VTCORE_KEY_LSHIFT &&
               WUI_TK_INPUT_RELEASE == (int)WSAP_VTCORE_KEY_RELEASE,
               "input and term key codes differ");

bool terminal_key(struct terminal *t, const wui_tk_input_key_event *key)
{
    wui_tk_yasl_window *w = t ? t->window : NULL;
    if (!w || !t->session.term)
        return false;
    if (key->action != WUI_TK_INPUT_RELEASE)
        wui_tk_yasl_ui_hide_pointer(w);
    char local[128];
    size_t capacity = sizeof(local);
    char *buf = local;
    if (key->text_len > (SIZE_MAX - 64) / 8)
        return false;
    size_t needed = 64 + 8 * key->text_len;
    if (needed > capacity) {
        capacity = needed;
        buf = malloc(capacity);
        if (!buf) return false;
    }
    struct wsap_vtcore_key_event tkey = {
        .action = (enum wsap_vtcore_key_action)key->action,
        .key = (uint16_t)key->key,
        .keypad = (uint16_t)key->keypad,
        .mods = key->mods & ~key->consumed_mods,
        .codepoint = key->codepoint,
        .shifted = key->shifted,
        .base = key->base,
        .text = key->text,
        .text_deferred = key->text_deferred,
        .text_utf8 = key->text_utf8,
        .text_len = key->text_len,
    };
    const struct wsap_vtcore_keyboard_state *keyboard =
        (const struct wsap_vtcore_keyboard_state *)wui_tk_yasl_window_keyboard(w);
    struct wsap_vtcore *term = t->session.term;
    /* Batch ordinary keys, but let the worker run while encoding long commits. */
    if (buf == local)
        wsap_vtcore_lock(term);
    struct wsap_vtcore_modes modes = wsap_vtcore_modes(term);
    struct wsap_vtcore_input_result r =
        wsap_vtcore_input_encode_key(keyboard, &tkey, &modes, buf, capacity);
    bool sent = r.status == WSAP_VTCORE_INPUT_BYTES;
    if (buf == local) {
        bool redraw = sent && prepare_input(term);
        wsap_vtcore_unlock(term);
        if (sent)
            write_input(t, buf, r.len, redraw);
    } else {
        if (sent)
            send_input(t, buf, r.len);
        free(buf);
    }
    return sent;
}

void terminal_text(struct terminal *t, const char *text, size_t len)
{
    struct wsap_vtcore_modes modes = terminal_input_modes(t);
    unsigned text_flags = WSAP_VTCORE_KEYBOARD_ALL_KEYS | WSAP_VTCORE_KEYBOARD_ASSOCIATED_TEXT;
    if ((modes.keyboard & text_flags) == text_flags) {
        wui_tk_input_key_event key = {
            .action = WUI_TK_INPUT_PRESS, .text_utf8 = (char *)text, .text_len = len,
        };
        if (terminal_key(t, &key)) return;
    }
    send_input(t, text, len);
}
