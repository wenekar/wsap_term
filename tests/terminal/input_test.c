#define _GNU_SOURCE

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "helpers/app_fixture.h"
#include "helpers/session_test.h"
#include "app/tabs/tabs.h"
#include "helpers/terminal_window.h"
#include "helpers/test_util.h"
#include "terminal/internal.h"
#include <wui_tk/audit.h>
#include <wui_tk/css.h>
#include <wui_tk/geom.h>
#include <wui_tk/host_yasl.h>
#include <wui_tk/host_yasl_testing.h>
#include <wui_tk/input.h>
#include <wui_tk/scene.h>
#include <wui_tk/view.h>
#include <yasl/yasl.h>
#include "session/session.h"

static void commit(wui_tk_yasl_window *w, const char *value, uint64_t key_id,
                    enum yasl_event_type type)
{
    assert(value != NULL);
    wui_tk_yasl_window_native_input(w, &(struct yasl_event){
        .type = type,
        .text = value,
        .length = strlen(value),
        .ime = { .key_id = key_id },
    });
}

static void text(wui_tk_yasl_window *w, const char *value)
{
    commit(w, value, 0, YASL_EVENT_TEXT_EDIT);
}

static void drain(wui_tk_yasl_window *w)
{
    test_drain_native_queue(w);
}

static void bind_pipe(struct session *session, int fds[2])
{
    test_session_bind_pipe(session, fds);
}

static void key_send(wui_tk_yasl_window *w, enum yasl_key code, unsigned mods,
                     uint32_t label, uint32_t shifted,
                     enum yasl_key_text text_input, const char *value,
                     unsigned action, enum yasl_event_type type,
                     unsigned consumed_mods)
{
    static uint64_t text_id;
    struct yasl_event event = {
        .type = YASL_EVENT_KEY,
        .action = action,
        .mods = mods,
        .key = {
            .key = code, .codepoint = label, .shifted = shifted,
            .text_input = text_input,
            .text_id = text_input == YASL_KEY_TEXT_COMMIT ? ++text_id : 0,
            .consumed_mods = consumed_mods,
        },
    };
    wui_tk_yasl_window_native_input(w, &event);
    if (event.key.text_id)
        commit(w, value, event.key.text_id, type);
    event.action = YASL_KEY_RELEASE;
    event.key.text_id = 0;
    wui_tk_yasl_window_native_input(w, &event);
    drain(w);
}

static void key_text(wui_tk_yasl_window *w, enum yasl_key code, unsigned mods,
                     uint32_t label, uint32_t shifted, const char *value,
                     unsigned action, enum yasl_event_type type)
{
    key_send(w, code, mods, label, shifted,
             value ? YASL_KEY_TEXT_COMMIT : YASL_KEY_TEXT_NONE, value, action,
             type, value ? mods & (YASL_MOD_ALT | YASL_MOD_CTRL | YASL_MOD_SUPER) : 0);
}

static void key(wui_tk_yasl_window *w, enum yasl_key code, unsigned mods,
                uint32_t label, uint32_t shifted, const char *value, unsigned action)
{
    key_text(w, code, mods, label, shifted, value, action, YASL_EVENT_TEXT_EDIT);
}

/* Sends one key in the shape that the Wayland and X11 backends send it.
 * A COMMIT key is followed by its TEXT event. A NONE key has no text event,
 * because native text input inserted nothing. */
static void native_key(wui_tk_yasl_window *w, enum yasl_key code, unsigned mods,
                       uint32_t label, uint32_t shifted,
                       enum yasl_key_text text_input, const char *value)
{
    key_send(w, code, mods, label, shifted, text_input, value, YASL_KEY_PRESS,
             YASL_EVENT_TEXT, 0);
}

/* Sends one key event with no text and drains it. A repeat sends no
 * release, as a held key does. */
static void raw_key(wui_tk_yasl_window *w, enum yasl_key code, unsigned mods,
                    uint32_t label, uint32_t shifted, unsigned action)
{
    wui_tk_yasl_window_native_input(w, &(struct yasl_event){
        .type = YASL_EVENT_KEY,
        .action = action,
        .mods = mods,
        .key = {
            .key = code, .codepoint = label, .shifted = shifted,
            .text_input = YASL_KEY_TEXT_NONE,
        },
    });
    drain(w);
}

static void composing_key(wui_tk_yasl_window *w, enum yasl_key code, const char *value)
{
    struct yasl_event event = {
        .type = YASL_EVENT_KEY, .action = YASL_KEY_PRESS,
        .key = { .key = code, .codepoint = 'e', .text_input = YASL_KEY_TEXT_COMPOSITION },
    };
    wui_tk_yasl_window_native_input(w, &event);
    if (value) text(w, value);
    event.action = YASL_KEY_RELEASE;
    wui_tk_yasl_window_native_input(w, &event);
    drain(w);
}

static void expect(int fd, const char *value)
{
    char received[128];
    ssize_t length = read(fd, received, sizeof(received));
    if (!value[0]) {
        assert(length == -1 && errno == EAGAIN);
        return;
    }
    if (length != (ssize_t)strlen(value) || memcmp(received, value, (size_t)length)) {
        fprintf(stderr, "Expected terminal input: %s\nReceived bytes:", value);
        for (ssize_t i = 0; i < length; i++)
            fprintf(stderr, " %02x", (unsigned char)received[i]);
        fputc('\n', stderr);
        assert(false);
    }
    assert(read(fd, received, sizeof(received)) == -1 && errno == EAGAIN);
}

static wui_tk_rect2i preedit_box(wui_tk_yasl_window *w, struct terminal *t)
{
    terminal_prepare(t, 1000);
    struct wui_tk_surface *ui = wui_tk_yasl_ui_surface(w);
    wui_tk_scene *scene = wui_tk_yasl_ui_scene_scratch(w);
    assert(wui_tk_surface_build_scene(ui, scene) == WUI_TK_OK);
    for (uint32_t i = 0; i < scene->op_count; i++) {
        const wui_tk_scene_op *op = &scene->ops[i];
        if (op->kind == WUI_TK_OP_GRID_TEXT &&
            wui_tk_str_eq(wui_tk_scene_op_text(scene, op), WUI_TK_LIT("preedit")))
            return wui_tk_scene_grid_text_box(scene, op);
    }
    assert(false);
    return (wui_tk_rect2i){0};
}

static void fractional_scale_preedit_test(wui_tk_yasl_window *w, struct terminal *t)
{
    wui_tk_yasl_window_test_apply_geometry(w, &(wui_tk_yasl_geometry_info){
        .width = 800, .height = 480, .pixel_width = 1200, .pixel_height = 720,
        .scale = 1.5,
    });
    wui_tk_yasl_window_native_input(w, &(struct yasl_event){
        .type = YASL_EVENT_COMPOSITION, .text = "preedit", .length = 7,
    });
    struct session *session = terminal_session(t);
    assert(wsap_vtcore_feed(session->term, "\033[H", 3, 0));
    wui_tk_rect2i first = preedit_box(w, t);
    assert(wsap_vtcore_feed(session->term, "\033[2;3H", 6, 0));
    wui_tk_rect2i next = preedit_box(w, t);
    wui_tk_font_session *fonts = wui_tk_yasl_host_fonts(wui_tk_yasl_window_host(w));
    wui_tk_grid_cell_metrics cell;
    assert(wui_tk_grid_get_cell_metrics(fonts, terminal_font(t), &cell) == WUI_TK_OK);
    assert(next.x - first.x == 2 * cell.cell_w && next.y - first.y == cell.cell_h);
    assert(next.width == 7 * cell.cell_w && next.height == cell.cell_h);
}

/* input-18: a paste above WUI_TK_TEXT_LIMIT_INPUT notifies the user and writes nothing.
 * Checks wui_tk_platform_notify() via a PATH-prepended notify-send stub because
 * struct terminal_host has no notification callback field on HEAD. */
static bool paste_over_limit_notifies_test(struct terminal *content, int read_fd)
{
#ifndef __linux__
    (void)content;
    (void)read_fd;
    return true;
#else
    char dir[PATH_MAX];
    test_make_temp_dir(dir, sizeof(dir), "wsap-notify");

    char script[PATH_MAX + 32];
    char marker[PATH_MAX + 32];
    int sn = snprintf(script, sizeof(script), "%s/notify-send", dir);
    int mn = snprintf(marker, sizeof(marker), "%s/called", dir);
    assert(sn > 0 && (size_t)sn < sizeof(script));
    assert(mn > 0 && (size_t)mn < sizeof(marker));

    FILE *fp = fopen(script, "w");
    assert(fp);
    fprintf(fp, "#!/bin/sh\nprintf '%%s\\n' \"$*\" > '%s'\n", marker);
    assert(fclose(fp) == 0);
    assert(chmod(script, 0755) == 0);

    char *saved_path = test_env_dup("PATH");
    size_t new_len = strlen(dir) + 1 + (saved_path ? strlen(saved_path) : 0) + 1;
    char *new_path = malloc(new_len);
    assert(new_path);
    snprintf(new_path, new_len, "%s:%s", dir, saved_path ? saved_path : "");
    assert(setenv("PATH", new_path, 1) == 0);
    free(new_path);

    size_t over = (size_t)WUI_TK_TEXT_LIMIT_INPUT + 1;
    char *big = malloc(over);
    assert(big);
    memset(big, 'x', over);
    terminal_paste(content, big, over);
    free(big);

    char extra[1];
    assert(read(read_fd, extra, sizeof(extra)) == -1 && errno == EAGAIN);

    bool notified = false;
    for (int i = 0; i < 150; i++) {
        if (access(marker, F_OK) == 0) {
            notified = true;
            break;
        }
        usleep(2000);
    }

    test_env_restore("PATH", saved_path);
    test_remove_tree(dir);

    if (!notified)
        fprintf(stderr, "FAIL input-18 paste-over-limit-notify: notify-send was not invoked\n");
    return notified;
#endif
}

static bool menu_has_open_link(wui_tk_yasl_window *w)
{
    wui_tk_menu *menu = wui_tk_yasl_ui_menu(w);
    if (!menu || !wui_tk_menu_is_open(menu))
        return false;
    wui_tk_widget *level = wui_tk_menu_level_widget(menu, 0);
    if (!level)
        return false;
    wui_tk_list *list = wui_tk_list_of(wui_tk_widget_child_at(level, 0));
    if (!list)
        return false;
    int32_t count = wui_tk_list_count(list);
    for (int32_t i = 0; i < count; i++) {
        const wui_tk_list_item *item = wui_tk_list_item_at(list, i);
        if (item && item->label && strcmp(item->label, "Open Link") == 0)
            return true;
    }
    return false;
}

static bool link_scheme_filter_test(wui_tk_yasl_window *w, struct terminal *content)
{
    app_tabs_select(w, 0);
    drain(w);
    assert(app_tabs_active(w) == content);
    struct session *session = terminal_session(content);
    struct wui_tk_surface *ui = wui_tk_yasl_ui_surface(w);
    static const char links[] =
        "\033c\033[H"
        "\033]8;;file:///etc/hostname\033\\FILELINK\033]8;;\033\\\r\n"
        "\033]8;;https://example.com\033\\HTTPLINK\033]8;;\033\\\r\n";
    assert(wsap_vtcore_feed(session->term, links, sizeof(links) - 1, 0));
    terminal_prepare(content, 2000);
    wui_tk_surface_prepare(ui);

    wui_tk_rect2i vrect = terminal_view_rect(content);
    const wui_tk_grid_cell_metrics *met = terminal_font_metrics(content);
    assert(met->cell_w > 0 && met->cell_h > 0);

    wui_tk_vec2i file_pt = {
        .x = vrect.x + met->cell_w + met->cell_w / 2,
        .y = vrect.y + met->cell_h / 2,
    };
    wui_tk_vec2i https_pt = {
        .x = vrect.x + met->cell_w + met->cell_w / 2,
        .y = vrect.y + met->cell_h + met->cell_h / 2,
    };

    char *file_url = wsap_vtcore_link_at(session->term,
                                         term_vec_from_geom(terminal_cell_at(content, file_pt)));
    char *https_url = wsap_vtcore_link_at(session->term,
                                          term_vec_from_geom(terminal_cell_at(content, https_pt)));
    assert(file_url && strcmp(file_url, "file:///etc/hostname") == 0);
    assert(https_url && strcmp(https_url, "https://example.com") == 0);
    wsap_vtcore_text_free(file_url);
    wsap_vtcore_text_free(https_url);

    bool ok = true;

    wui_tk_ui_event hover_file = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_MOTION, .pos = file_pt,
    }, 2010);
    wui_tk_surface_dispatch(ui, &hover_file);
    if (content->view.hover_link || wui_tk_surface_cursor(ui) == WUI_TK_CURSOR_HAND) {
        fprintf(stderr,
                "FAIL boundary-20 file-link-hover: hover_link=%d cursor=%d (expected no link hover or hand cursor)\n",
                content->view.hover_link ? 1 : 0, (int)wui_tk_surface_cursor(ui));
        ok = false;
    }

    wui_tk_ui_event rclick_file = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_PRESS,
        .pos = file_pt,
        .button = WUI_TK_POINTER_BUTTON_SECONDARY,
    }, 2020);
    assert(wui_tk_surface_dispatch(ui, &rclick_file));
    if (menu_has_open_link(w)) {
        fprintf(stderr,
                "FAIL boundary-20 file-link-menu: context menu offered \"Open Link\" for file:// URL\n");
        ok = false;
    }
    wui_tk_yasl_menu_close(w);
    wui_tk_surface_prepare(ui);

    wui_tk_ui_event hover_https = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_MOTION, .pos = https_pt,
    }, 2030);
    wui_tk_surface_dispatch(ui, &hover_https);
    if (!content->view.hover_link || wui_tk_surface_cursor(ui) != WUI_TK_CURSOR_HAND) {
        fprintf(stderr,
                "FAIL boundary-20 https-link-hover: hover_link=%d cursor=%d (expected link hover and hand cursor)\n",
                content->view.hover_link ? 1 : 0, (int)wui_tk_surface_cursor(ui));
        ok = false;
    }

    wui_tk_ui_event rclick_https = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_PRESS,
        .pos = https_pt,
        .button = WUI_TK_POINTER_BUTTON_SECONDARY,
    }, 2040);
    assert(wui_tk_surface_dispatch(ui, &rclick_https));
    if (!menu_has_open_link(w)) {
        fprintf(stderr,
                "FAIL boundary-20 https-link-menu: context menu omitted \"Open Link\" for https:// URL\n");
        ok = false;
    }
    wui_tk_yasl_menu_close(w);
    wui_tk_surface_prepare(ui);
    return ok;
}

int main(void)
{
    struct test_app app;
    test_app_init(&app, "/bin/cat", (wui_tk_vec2i){ .x = 800, .y = 480 });
    wui_tk_yasl_window *w = test_terminal_window(app.app);
    assert(w && app_tabs_new(w));
    struct terminal *content = app_tabs_active(w);
    struct session *session = terminal_session(content);
    int fds[2];
    bind_pipe(session, fds);

    /* A release that sends no bytes keeps the selection and the view.
     * A press uses the current cursor mode and returns to the live screen. */
    int rows = wsap_vtcore_size(session->term).y;
    for (int i = 0; i < rows + 2; i++)
        assert(wsap_vtcore_feed(session->term, "entry\r\n", 7, 0));
    wsap_vtcore_scroll_to(session->term, 2);
    terminal_select_all(content);
    assert(wsap_vtcore_has_selection(session->term));
    raw_key(w, YASL_KEY_UP, 0, 0, 0, YASL_KEY_RELEASE);
    expect(fds[0], "");
    assert(wsap_vtcore_has_selection(session->term));
    assert(wsap_vtcore_scrollback(session->term).offset == 2);
    key(w, YASL_KEY_UP, 0, 0, 0, NULL, YASL_KEY_PRESS);
    expect(fds[0], "\033[A");
    assert(!wsap_vtcore_has_selection(session->term));
    assert(wsap_vtcore_scrollback(session->term).offset == 0);
    /* With a steady cursor and no selection, only scrolling needs a redraw. */
    assert(wsap_vtcore_feed(session->term, "\033[?1h\033[2 q", 10, 0));
    assert(!wsap_vtcore_cursor(session->term).blink);
    wsap_vtcore_scroll_to(session->term, 1);
    key(w, YASL_KEY_UP, 0, 0, 0, NULL, YASL_KEY_PRESS);
    expect(fds[0], "\033OA");
    assert(!wsap_vtcore_scrollback(session->term).offset);
    assert(wsap_vtcore_feed(session->term, "\033[?1l\033[0 q", 10, 0));

    /* An unconsumed Alt press carries no native text, and no TEXT event
     * follows it. The Wayland and X11 backends both report it this way. The
     * key label must reach the encoder, which sends ESC and the letter. */
    native_key(w, YASL_KEY_A, YASL_MOD_ALT, 'a', 'A', YASL_KEY_TEXT_NONE, NULL);
    expect(fds[0], "\033a");

    /* A plain letter commits its text. The backends send the key as COMMIT
     * and then one TEXT event. The shell gets the letter once. */
    native_key(w, YASL_KEY_A, 0, 'a', 'A', YASL_KEY_TEXT_COMMIT, "a");
    expect(fds[0], "a");

    key_text(w, YASL_KEY_A, 0, 'a', 'A', "a", YASL_KEY_PRESS, YASL_EVENT_TEXT);
    key(w, YASL_KEY_A, YASL_MOD_SHIFT, 'a', 'A', "A", YASL_KEY_PRESS);
    key(w, YASL_KEY_A, YASL_MOD_CTRL, 'a', 'A', NULL, YASL_KEY_PRESS);
    expect(fds[0], "aA\001");

    /* TR_Q uses Option to type these symbols. Send each symbol once. */
    text(w, "before");
    key(w, YASL_KEY_ISO_BACKSLASH, YASL_MOD_ALT, '<', '>', "|", YASL_KEY_PRESS);
    key(w, YASL_KEY_8, YASL_MOD_ALT, '8', '(', "[", YASL_KEY_PRESS);
    key(w, YASL_KEY_9, YASL_MOD_ALT, '9', ')', "]", YASL_KEY_PRESS);
    key(w, YASL_KEY_8, YASL_MOD_ALT, '8', '(', "[", YASL_KEY_REPEAT);
    expect(fds[0], "before|[][");

    /* A dead key waits for the next key to commit its text. */
    composing_key(w, YASL_KEY_E, NULL);
    composing_key(w, YASL_KEY_LEFT, NULL);
    expect(fds[0], "");
    composing_key(w, YASL_KEY_E, "é");
    expect(fds[0], "é");

    key(w, YASL_KEY_A, YASL_MOD_CAPS, 'a', 'A', "ä😀", YASL_KEY_PRESS);
    expect(fds[0], "ä😀");

    key(w, YASL_KEY_LEFT, YASL_MOD_ALT, 0, 0, NULL, YASL_KEY_PRESS);
    key(w, YASL_KEY_BACKSPACE, YASL_MOD_ALT, 0, 0, NULL, YASL_KEY_PRESS);
    key(w, YASL_KEY_A, YASL_MOD_ALT | YASL_MOD_CTRL, 'a', 'A', NULL, YASL_KEY_PRESS);
    expect(fds[0], "\033[1;3D\033\177\033\001");

    assert(wsap_vtcore_feed(session->term, "\033[>1u", 5, 0));
    key(w, YASL_KEY_8, YASL_MOD_ALT, '8', '(', "[", YASL_KEY_PRESS);
    expect(fds[0], "[");
    assert(wsap_vtcore_feed(session->term, "\033[<u\033[>24u", 10, 0));
    key(w, YASL_KEY_8, YASL_MOD_ALT, '8', '(', "[", YASL_KEY_PRESS);
    expect(fds[0], "\033[56;1;91u");
    key(w, YASL_KEY_A, 0, 'a', 'A', "ä😀", YASL_KEY_PRESS);
    expect(fds[0], "\033[97;1;97:776:128512u");
    text(w, "漢字");
    drain(w);
    expect(fds[0], "\033[0;1;28450:23383u");
    assert(wsap_vtcore_feed(session->term, "\033[<u\033[>31u", 10, 0));
    key(w, YASL_KEY_8, YASL_MOD_ALT, '8', '(', "[", YASL_KEY_REPEAT);
    expect(fds[0], "\033[56;1:2;91u\033[56;1:3u");
    text(w, "123456789");
    drain(w);
    expect(fds[0], "\033[0;1;49:50:51:52:53:54:55:56:57u");
    composing_key(w, YASL_KEY_LEFT, "é");
    expect(fds[0], "\033[0;1;233u");

    /* Each window owns its keymap. A chord that one window binds runs only
     * in that window. The same chord reaches the shell of the other
     * window. */
    wui_tk_yasl_window *other = test_terminal_window(app.app);
    assert(other && app_tabs_new(other));
    struct terminal *other_content = app_tabs_active(other);
    struct session *other_session = terminal_session(other_content);
    int other_fds[2];
    bind_pipe(other_session, other_fds);

    assert(wui_tk_keymap_apply_spec(wui_tk_yasl_window_keymap_mut(w), "alt+8=debug_overlay"));
    key(w, YASL_KEY_8, YASL_MOD_ALT, '8', '(', "[", YASL_KEY_PRESS);
    expect(fds[0], "");
    key(other, YASL_KEY_8, YASL_MOD_ALT, '8', '(', "[", YASL_KEY_PRESS);
    expect(other_fds[0], "[");
    wui_tk_keymap_reset(wui_tk_yasl_window_keymap_mut(w), WUI_TK_KEYBIND_LEGACY);

    /* The legacy style binds no bare letter, so the shell gets the letter. */
    assert(wsap_vtcore_feed(session->term, "\033[<u", 5, 0));
    native_key(w, YASL_KEY_C, 0, 'c', 'C', YASL_KEY_TEXT_COMMIT, "c");
    expect(fds[0], "c");

    struct wui_tk_surface *ui = wui_tk_yasl_ui_surface(w);
    wui_tk_surface_set_scale(ui, (wui_tk_css_scale_ctx){
        .dpi_scale = 1.0f, .cell_w = 8.0f, .cell_h = 16.0f,
    });
    wui_tk_surface_resize(ui, (wui_tk_vec2i){ .x = 800, .y = 480 });
    wui_tk_scene *scene = wui_tk_yasl_ui_scene_scratch(w);
    assert(wui_tk_surface_build_scene(ui, scene) == WUI_TK_OK);
    wui_tk_debug_view view = {
        .root = wui_tk_surface_root(ui), .surface = ui, .scene = scene,
    };
    assert(wui_tk_debug_lint_scene(&view, NULL, 0) == 0);

    /* Preedit text follows a visible cursor in the viewport. When the
     * cursor scrolls offscreen, the live cursor row remains the fallback. */
    wui_tk_yasl_window_native_input(w, &(struct yasl_event){
        .type = YASL_EVENT_COMPOSITION, .text = "preedit", .length = 7,
    });
    assert(wsap_vtcore_feed(session->term, "\033[2;3H", 6, 0));
    wui_tk_rect2i live = preedit_box(w, content);
    wsap_vtcore_scroll_to(session->term, 1);
    wui_tk_rect2i visible = preedit_box(w, content);
    assert(visible.x == live.x && visible.y == live.y + live.height);
    wsap_vtcore_scroll_to(session->term, 0);
    assert(wsap_vtcore_feed(session->term, "\033[999;3H", 8, 0));
    wui_tk_rect2i bottom = preedit_box(w, content);
    wsap_vtcore_scroll_to(session->term, 1);
    assert(wui_tk_rect2i_eq(preedit_box(w, content), bottom));
    wsap_vtcore_scroll_to(session->term, 0);
    wui_tk_yasl_window_native_input(w, &(struct yasl_event){ .type = YASL_EVENT_COMPOSITION });
    drain(w);
    terminal_prepare(content, 1000);

    /* Test double-width and double-height rows in the app. */
    assert(wsap_vtcore_feed(session->term, "\033[1;1H\033#6DoubleWidth\r\n\033#3DoubleTop\r\n\033#4DoubleBottom\r\n", 53, 0));
    assert(wsap_vtcore_snapshot_update(content->snapshot, session->term));
    wui_tk_rect2i vrect = terminal_view_rect(content);
    wui_tk_grid_cell_metrics met;
    assert(wui_tk_grid_get_cell_metrics(app.app->fonts, terminal_font(content), &met) == WUI_TK_OK);
    /* Cell on row 0 (double width): x position at 2 * cw + 2 must map to column 1 */
    wui_tk_vec2i pt = { .x = vrect.x + 2 * met.cell_w + 2, .y = vrect.y + 4 };
    wui_tk_vec2i c = terminal_cell_at(content, pt);
    assert(c.x == 1 && c.y == 0);
    /* Cell on row 1 (double height top half): x position at 4 * cw + 2 must map to column 2 */
    pt.y = vrect.y + met.cell_h + 4;
    pt.x = vrect.x + 4 * met.cell_w + 2;
    c = terminal_cell_at(content, pt);
    assert(c.x == 2 && c.y == 1);

    /* A click past the right edge of a wide row stays on its last column. */
    int wide_cols = wsap_vtcore_size(session->term).x / 2;
    pt.y = vrect.y + 4;
    pt.x = vrect.x + (wide_cols + 5) * 2 * met.cell_w;
    c = terminal_cell_at(content, pt);
    assert(c.x == wide_cols - 1 && c.y == 0);

    /* The two halves of a wide cell start a different selection. The exact
     * span comes from the terminal core's half-cell rules. */
    {
        wui_tk_rect2i v = terminal_view_rect(content);
        int half = met.cell_w / 2;
        char *picked[2] = { NULL, NULL };
        for (int pass = 0; pass < 2; pass++) {
            int x = v.x + (pass ? half + 1 : 1);
            wui_tk_ui_event down = wui_tk_ui_event_pointer((wui_tk_pointer_event){
                .kind = WUI_TK_POINTER_PRESS, .pos = { .x = x, .y = v.y + 4 },
            }, 0);
            assert(wui_tk_surface_dispatch(ui, &down));
            wui_tk_ui_event drag = wui_tk_ui_event_pointer((wui_tk_pointer_event){
                .kind = WUI_TK_POINTER_MOTION,
                .pos = { .x = v.x + 4 * met.cell_w + 1, .y = v.y + 4 },
            }, 10);
            assert(wui_tk_surface_dispatch(ui, &drag));
            assert(wsap_vtcore_has_selection(session->term));
            picked[pass] = wsap_vtcore_selection_text(session->term);
            assert(picked[pass]);
            wui_tk_ui_event up = wui_tk_ui_event_pointer((wui_tk_pointer_event){
                .kind = WUI_TK_POINTER_RELEASE, .pos = drag.data.pointer.pos,
            }, 20);
            wui_tk_surface_dispatch(ui, &up);
        }
        assert(strcmp(picked[0], picked[1]) != 0);
        wsap_vtcore_text_free(picked[0]);
        wsap_vtcore_text_free(picked[1]);
    }

    /* UI inspector lint check on scene with double-size rows */
    assert(wui_tk_surface_build_scene(ui, scene) == WUI_TK_OK);
    assert(wui_tk_debug_lint_scene(&view, NULL, 0) == 0);

    /* A chord that the shell owns sends the key that the user pressed.
     * alt+u = undo sends ESC u, not ^Z. */
    assert(wui_tk_keymap_apply_spec(wui_tk_yasl_window_keymap_mut(w), "alt+u = undo"));
    native_key(w, YASL_KEY_U, YASL_MOD_ALT, 'u', 'U', YASL_KEY_TEXT_NONE, NULL);
    expect(fds[0], "\033u");

    /* TR_Q types `[` with alt+8. The terminal takes a key that the shell
     * owns, so the shell gets the text of the key also when the key is
     * bound to undo. */
    assert(wui_tk_keymap_apply_spec(wui_tk_yasl_window_keymap_mut(w), "alt+8 = undo"));
    key(w, YASL_KEY_8, YASL_MOD_ALT, '8', '(', "[", YASL_KEY_PRESS);
    expect(fds[0], "[");
    assert(wui_tk_keymap_apply_spec(wui_tk_yasl_window_keymap_mut(w), "alt+8 = none"));

    /* f5 = cut sends the f5 sequence, not ^X. */
    assert(wui_tk_keymap_apply_spec(wui_tk_yasl_window_keymap_mut(w), "f5 = cut"));
    key(w, YASL_KEY_F5, 0, 0, 0, NULL, YASL_KEY_PRESS);
    expect(fds[0], "\033[15~");

    /* Kitty keyboard mode encodes ctrl+z = undo as the kitty key. */
    assert(wui_tk_keymap_apply_spec(wui_tk_yasl_window_keymap_mut(w), "ctrl+z = undo"));
    assert(wsap_vtcore_feed(session->term, "\033[>1u", 5, 0));
    key(w, YASL_KEY_Z, YASL_MOD_CTRL, 'z', 'Z', NULL, YASL_KEY_PRESS);
    expect(fds[0], "\033[122;5u");
    assert(wsap_vtcore_feed(session->term, "\033[<u", 4, 0));

    /* A held undo key sends the key for the press and for each repeat. */
    raw_key(w, YASL_KEY_Z, YASL_MOD_CTRL, 'z', 'Z', YASL_KEY_PRESS);
    raw_key(w, YASL_KEY_Z, YASL_MOD_CTRL, 'z', 'Z', YASL_KEY_REPEAT);
    raw_key(w, YASL_KEY_Z, YASL_MOD_CTRL, 'z', 'Z', YASL_KEY_REPEAT);
    expect(fds[0], "\x1a\x1a\x1a");

    /* A shortcut with no key sends nothing. The debug socket `shortcut
     * undo` takes this path. */
    wui_tk_input_event keyless = {
        .kind = WUI_TK_INPUT_KIND_SHORTCUT,
        .shortcut = { .action = WUI_TK_COMMAND_UNDO },
    };
    wui_tk_yasl_ui_test_route(w, &keyless);
    expect(fds[0], "");

    /* f2 = copy with no selection sends the key, not SIGINT. */
    assert(!wsap_vtcore_has_selection(session->term));
    assert(wui_tk_keymap_apply_spec(wui_tk_yasl_window_keymap_mut(w), "f2 = copy"));
    key(w, YASL_KEY_F2, 0, 0, 0, NULL, YASL_KEY_PRESS);
    expect(fds[0], "\033OQ");

    /* A held copy chord with a selection copies once. The press clears the
     * selection, but its repeats and its release still belong to the copy,
     * so the shell gets no ^C. */
    assert(wui_tk_keymap_apply_spec(wui_tk_yasl_window_keymap_mut(w), "ctrl+c = copy"));
    assert(wsap_vtcore_feed(session->term, "copy me", 7, 0));
    terminal_select_all(content);
    assert(wsap_vtcore_has_selection(session->term));
    raw_key(w, YASL_KEY_C, YASL_MOD_CTRL, 'c', 'C', YASL_KEY_PRESS);
    assert(!wsap_vtcore_has_selection(session->term));
    raw_key(w, YASL_KEY_C, YASL_MOD_CTRL, 'c', 'C', YASL_KEY_REPEAT);
    raw_key(w, YASL_KEY_C, YASL_MOD_CTRL, 'c', 'C', YASL_KEY_REPEAT);
    raw_key(w, YASL_KEY_C, YASL_MOD_CTRL, 'c', 'C', YASL_KEY_RELEASE);
    expect(fds[0], "");

    /* The next press, with no selection, belongs to the shell again. */
    raw_key(w, YASL_KEY_C, YASL_MOD_CTRL, 'c', 'C', YASL_KEY_PRESS);
    raw_key(w, YASL_KEY_C, YASL_MOD_CTRL, 'c', 'C', YASL_KEY_RELEASE);
    expect(fds[0], "\x03");

    /* The kitty modes that report repeats and releases send no part of a
     * copy that the app ran. */
    assert(wsap_vtcore_feed(session->term, "\033[>3u", 5, 0));
    terminal_select_all(content);
    assert(wsap_vtcore_has_selection(session->term));
    raw_key(w, YASL_KEY_F2, 0, 0, 0, YASL_KEY_PRESS);
    raw_key(w, YASL_KEY_F2, 0, 0, 0, YASL_KEY_REPEAT);
    raw_key(w, YASL_KEY_F2, 0, 0, 0, YASL_KEY_RELEASE);
    expect(fds[0], "");
    assert(wsap_vtcore_feed(session->term, "\033[<u", 4, 0));

    /* A command scope on an ancestor of the terminal view applies to the
     * view. Its chord runs the scoped command and does not reach the
     * shell. */
    {
        struct wui_tk_surface *keys = wui_tk_yasl_ui_key_surface(w);
        struct wui_tk_widget *target = wui_tk_surface_key_target(keys);
        assert(target && target->parent);
        uint8_t scope = wui_tk_command_scope_new();
        assert(scope != WUI_TK_COMMAND_SCOPE_APP);
        wui_tk_command_registry reg;
        wui_tk_command_registry_init(&reg);
        wui_tk_command_id id = wui_tk_command_add(&reg, scope, "probe_k", "Probe K");
        assert(id != WUI_TK_COMMAND_NONE);
        assert(wui_tk_keymap_apply_spec_registry(wui_tk_yasl_window_keymap_mut(w), &reg, scope,
                                                "ctrl+k = probe_k"));
        raw_key(w, YASL_KEY_K, YASL_MOD_CTRL, 'k', 'K', YASL_KEY_PRESS);
        raw_key(w, YASL_KEY_K, YASL_MOD_CTRL, 'k', 'K', YASL_KEY_RELEASE);
        expect(fds[0], "\x0b");
        target->parent->command_scope = scope;
        assert(wui_tk_surface_command_scope(keys) == scope);
        raw_key(w, YASL_KEY_K, YASL_MOD_CTRL, 'k', 'K', YASL_KEY_PRESS);
        raw_key(w, YASL_KEY_K, YASL_MOD_CTRL, 'k', 'K', YASL_KEY_RELEASE);
        expect(fds[0], "");
        target->parent->command_scope = 0;
        assert(wui_tk_keymap_apply_spec_registry(wui_tk_yasl_window_keymap_mut(w), &reg, scope,
                                                "ctrl+k = none"));
        wui_tk_command_registry_free(&reg);
        wui_tk_command_scope_release(scope);
    }

    /* A repeat of the copy chord with no press in this view still belongs
     * to the copy while a selection exists. The shell gets no ^C, and the
     * selection stays. */
    terminal_select_all(content);
    raw_key(w, YASL_KEY_C, YASL_MOD_CTRL, 'c', 'C', YASL_KEY_REPEAT);
    raw_key(w, YASL_KEY_C, YASL_MOD_CTRL, 'c', 'C', YASL_KEY_REPEAT);
    expect(fds[0], "");
    assert(wsap_vtcore_has_selection(session->term));
    wsap_vtcore_select_clear(session->term);

    /* In the kitty mode that reports releases, a second app chord inside a
     * held copy does not drop the record of the copy. The shell gets no
     * release of either chord. */
    assert(wui_tk_keymap_apply_spec(wui_tk_yasl_window_keymap_mut(w), "f3 = font_larger"));
    assert(wsap_vtcore_feed(session->term, "\033[>2u", 5, 0));
    terminal_select_all(content);
    raw_key(w, YASL_KEY_C, YASL_MOD_CTRL, 'c', 'C', YASL_KEY_PRESS);
    raw_key(w, YASL_KEY_F3, 0, 0, 0, YASL_KEY_PRESS);
    raw_key(w, YASL_KEY_F3, 0, 0, 0, YASL_KEY_RELEASE);
    raw_key(w, YASL_KEY_C, YASL_MOD_CTRL, 'c', 'C', YASL_KEY_REPEAT);
    raw_key(w, YASL_KEY_C, YASL_MOD_CTRL, 'c', 'C', YASL_KEY_RELEASE);
    expect(fds[0], "");
    assert(wsap_vtcore_feed(session->term, "\033[<u", 4, 0));
    assert(wui_tk_keymap_apply_spec(wui_tk_yasl_window_keymap_mut(w), "f3 = none"));

    /* A held tab chord switches the tab on its press. Its repeats and its
     * release reach the view of the new tab, which did not see the press.
     * They still belong to the chord, so no shell gets the key. Tab 0 is
     * the first tab, and tabs 1 and 2 report releases. */
    {
        struct terminal *tab_content[2];
        int tab_fds[2][2];
        for (int i = 0; i < 2; i++) {
            assert(app_tabs_new(w));
            tab_content[i] = app_tabs_active(w);
            struct session *s = terminal_session(tab_content[i]);
            bind_pipe(s, tab_fds[i]);
            assert(wsap_vtcore_feed(s->term, "\033[>2u", 5, 0));
        }
        assert(wui_tk_keymap_apply_spec(wui_tk_yasl_window_keymap_mut(w), "ctrl+tab = next_tab"));
        assert(wui_tk_keymap_apply_spec(wui_tk_yasl_window_keymap_mut(w), "ctrl+shift+w = close_tab"));

        app_tabs_select(w, 0);
        drain(w);
        raw_key(w, YASL_KEY_TAB, YASL_MOD_CTRL, '\t', '\t', YASL_KEY_PRESS);
        assert(app_tabs_active(w) == tab_content[0]);
        raw_key(w, YASL_KEY_TAB, YASL_MOD_CTRL, '\t', '\t', YASL_KEY_REPEAT);
        raw_key(w, YASL_KEY_TAB, YASL_MOD_CTRL, '\t', '\t', YASL_KEY_REPEAT);
        raw_key(w, YASL_KEY_TAB, YASL_MOD_CTRL, '\t', '\t', YASL_KEY_RELEASE);
        expect(fds[0], "");
        expect(tab_fds[0][0], "");
        expect(tab_fds[1][0], "");

        /* A held close chord closes one tab. The neighbor tab gets no key. */
        app_tabs_select(w, 1);
        drain(w);
        assert(app_tabs_active(w) == tab_content[0]);
        unsigned mods = YASL_MOD_CTRL | YASL_MOD_SHIFT;
        raw_key(w, YASL_KEY_W, mods, 'w', 'W', YASL_KEY_PRESS);
        assert(app_tabs_active(w) != tab_content[0]);
        raw_key(w, YASL_KEY_W, mods, 'w', 'W', YASL_KEY_REPEAT);
        raw_key(w, YASL_KEY_W, mods, 'w', 'W', YASL_KEY_REPEAT);
        raw_key(w, YASL_KEY_W, mods, 'w', 'W', YASL_KEY_RELEASE);
        expect(fds[0], "");
        expect(tab_fds[1][0], "");

        /* A copy press in tab 0 and a tab switch while the copy is held.
         * The copy release reaches the view of the new tab. The terminals
         * of one window share the record, so the release stays with the
         * copy, and no shell gets it. */
        app_tabs_select(w, 0);
        drain(w);
        assert(app_tabs_active(w) == content);
        terminal_select_all(content);
        raw_key(w, YASL_KEY_C, YASL_MOD_CTRL, 'c', 'C', YASL_KEY_PRESS);
        raw_key(w, YASL_KEY_TAB, YASL_MOD_CTRL, '\t', '\t', YASL_KEY_PRESS);
        raw_key(w, YASL_KEY_TAB, YASL_MOD_CTRL, '\t', '\t', YASL_KEY_RELEASE);
        assert(app_tabs_active(w) == tab_content[1]);
        raw_key(w, YASL_KEY_C, YASL_MOD_CTRL, 'c', 'C', YASL_KEY_RELEASE);
        expect(fds[0], "");
        expect(tab_fds[1][0], "");

        /* A press decides again. The copy release went missing, so the
         * record still holds the key. A new press with no selection still
         * belongs to the shell. */
        app_tabs_select(w, 0);
        drain(w);
        terminal_select_all(content);
        raw_key(w, YASL_KEY_C, YASL_MOD_CTRL, 'c', 'C', YASL_KEY_PRESS);
        expect(fds[0], "");
        raw_key(w, YASL_KEY_C, YASL_MOD_CTRL, 'c', 'C', YASL_KEY_PRESS);
        raw_key(w, YASL_KEY_C, YASL_MOD_CTRL, 'c', 'C', YASL_KEY_RELEASE);
        expect(fds[0], "\x03");
        for (int i = 0; i < 2; i++) {
            close(tab_fds[i][0]);
            close(tab_fds[i][1]);
        }
    }

    /* A copy press in one window, and the tab moves to another window
     * while the copy is held. The release reaches the moved tab in the new
     * window. The terminal keeps its own record, so the release stays with
     * the copy, and no shell gets it. */
    {
        assert(app_tabs_new(w));
        struct terminal *moved = app_tabs_active(w);
        struct session *s = terminal_session(moved);
        int moved_fds[2];
        bind_pipe(s, moved_fds);
        assert(wsap_vtcore_feed(s->term, "copy me\033[>2u", 12, 0));
        terminal_select_all(moved);
        raw_key(w, YASL_KEY_C, YASL_MOD_CTRL, 'c', 'C', YASL_KEY_PRESS);
        assert(app_tabs_move(w, app_tabs_active_index(w), other, -1));
        assert(app_tabs_active(other) == moved);
        raw_key(other, YASL_KEY_C, YASL_MOD_CTRL, 'c', 'C', YASL_KEY_RELEASE);
        expect(moved_fds[0], "");
        expect(other_fds[0], "");
        expect(fds[0], "");

        /* A key that goes down unbound belongs to the shell. A binding that
         * comes while the key is held does not take its release. */
        raw_key(other, YASL_KEY_F7, 0, 0, 0, YASL_KEY_PRESS);
        expect(moved_fds[0], "\033[18;1~");
        assert(wui_tk_keymap_apply_spec(wui_tk_yasl_window_keymap_mut(other), "f7 = scroll_up"));
        raw_key(other, YASL_KEY_F7, 0, 0, 0, YASL_KEY_RELEASE);
        expect(moved_fds[0], "\033[18;1:3~");

        /* The next press of the key belongs to the binding. */
        raw_key(other, YASL_KEY_F7, 0, 0, 0, YASL_KEY_PRESS);
        raw_key(other, YASL_KEY_F7, 0, 0, 0, YASL_KEY_RELEASE);
        expect(moved_fds[0], "");
        assert(wui_tk_keymap_apply_spec(wui_tk_yasl_window_keymap_mut(other), "f7 = none"));
        close(moved_fds[0]);
        close(moved_fds[1]);
    }

    bool paste_notify_ok = paste_over_limit_notifies_test(content, fds[0]);
    bool link_scheme_ok = link_scheme_filter_test(w, content);
    fractional_scale_preedit_test(w, content);

    wui_tk_yasl_window_close(other);
    wui_tk_yasl_window_close(w);
    test_app_fini(&app);
    close(other_fds[0]);
    close(other_fds[1]);
    close(fds[0]);
    close(fds[1]);
    return (paste_notify_ok && link_scheme_ok) ? 0 : 1;
}
