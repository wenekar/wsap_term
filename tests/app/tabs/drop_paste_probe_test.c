#define _GNU_SOURCE
#include "wui_tk/audit.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "app/style.h"
#include "app/tabs/internal.h"
#include "session/session.h"
#include "terminal/terminal.h"
#include "helpers/app_fixture.h"
#include "helpers/terminal_window.h"
#include <wui_tk/css.h>
#include <wui_tk/geom.h>
#include <wui_tk/host_yasl.h>
#include <wui_tk/host_yasl_testing.h>
#include <wui_tk/input.h>
#include <wui_tk/look.h>
#include <wui_tk/view.h>
#include <wui_tk/widgets.h>
#include <yasl/yasl.h>
#include <wsap_vtcore/wsap_vtcore.h>

/*
 * Paste and drop in the app window. The cases feed native events through
 * wui_tk_yasl_window_native_input(), as a backend does.
 *
 * Decision of the codebase owner (2026-11-19):
 * - A paste always goes to the focused widget.
 * - A drop release goes to the widget at its drop location, and it bubbles up
 *   from there. It never falls back to the focused widget. A text drop
 *   follows the same rule as a file drop.
 * - While a modal is open, a release outside the modal reaches nothing.
 * - Every release ends the drag, and it clears the drop highlight of every
 *   tab.
 *
 * The terminal content is wrapped, so the test sees what reaches the
 * terminal.
 */

static int pastes;
static char last_paste[64];
static struct app_tab_content_ops ops;

static void wrap_paste(void *content, const char *text, size_t len)
{
    pastes++;
    snprintf(last_paste, sizeof last_paste, "%.*s", (int)len, text);
    app_terminal_content_ops.paste(content, text, len);
}

static int file_pastes;

static void wrap_paste_files(void *content, const char *paths, size_t len)
{
    file_pastes++;
    snprintf(last_paste, sizeof last_paste, "%.*s", (int)len, paths);
    app_terminal_content_ops.paste_files(content, paths, len);
}

static int file_drops;
static bool hover_on;

static void wrap_drop_files(void *content, const char *data, size_t len)
{
    file_drops++;
    app_terminal_content_ops.drop_files(content, data, len);
}

/* The last drop highlight state of each content, by content. */
static struct { void *content; bool over; } highlights[8];

static bool highlighted(void *content)
{
    for (size_t i = 0; i < sizeof highlights / sizeof highlights[0]; i++)
        if (highlights[i].content == content)
            return highlights[i].over;
    return false;
}

static void wrap_drop_hover(void *content, bool over)
{
    size_t i = 0;
    while (i < sizeof highlights / sizeof highlights[0] - 1 &&
           highlights[i].content && highlights[i].content != content)
        i++;
    highlights[i].content = content;
    highlights[i].over = over;
    hover_on = over;
    app_terminal_content_ops.drop_hover(content, over);
}

static const wui_tk_vec2i viewport = { .x = 640, .y = 400 };
static const wui_tk_vec2i over_terminal = { .x = 320, .y = 300 };

static void reset_counters(void)
{
    pastes = 0;
    last_paste[0] = 0;
    file_pastes = 0;
    file_drops = 0;
    hover_on = false;
    memset(highlights, 0, sizeof highlights);
}

/* Opens an app window with `tab_count` terminal tabs. */
static wui_tk_yasl_window *open_window(struct app *app, int tab_count)
{
    ops = app_terminal_content_ops;
    ops.paste = wrap_paste;
    ops.paste_files = wrap_paste_files;
    ops.drop_files = wrap_drop_files;
    ops.drop_hover = wrap_drop_hover;
    wui_tk_yasl_window *w = wui_tk_yasl_window_create(
        &app->host, &(wui_tk_yasl_open_spec){0});
    assert(w);
    assert(app_tabs_mount(w, &(struct app_tabs_spec){
        .model = &app->tabs, .create_content = test_terminal_content,
        .create_ud = app, .content_ops = &ops, .empty = true }));
    app_tabs_set_theme(w, &app->palette);
    wui_tk_yasl_ui_set_style(w, app_style_sheet(), wui_tk_look_sheet(&app->look),
                             app->palette.bg);
    test_window_set_scale(w, viewport);
    for (int i = 0; i < tab_count; i++)
        assert(app_tabs_new(w));
    if (tab_count > 1) {
        test_window_settle(w);
        assert(app_tabs_bar_height(w) > 0);
    }
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));
    reset_counters();
    return w;
}

/* Returns the center of the tab bar. The hit test there finds the bar. */
static wui_tk_vec2i over_tab_bar(wui_tk_yasl_window *w)
{
    struct wui_tk_widget *bar = wui_tk_tabbar_widget(app_tabs_of(w)->tabbar);
    wui_tk_vec2i pos = wui_tk_rect2i_center(bar->bounds);
    bool on_bar = false;
    for (struct wui_tk_widget *x = wui_tk_surface_hit_test(wui_tk_yasl_ui_surface(w), pos);
         x; x = x->parent)
        on_bar = on_bar || x == bar;
    assert(on_bar);
    return pos;
}

static void drain(wui_tk_yasl_window *w)
{
    wui_tk_input_event ev;
    wui_tk_input_queue *q = wui_tk_yasl_window_input_queue(w);
    while (wui_tk_input_queue_take(q, &ev)) {
        wui_tk_yasl_ui_test_route(w, &ev);
        wui_tk_input_event_release(&ev);
    }
}

/* Sends one native drop event at `pos`. A NULL `data` sends no payload. */
static void drop_event(wui_tk_yasl_window *w, enum yasl_drop_action action,
                       const char *mime, const char *data, wui_tk_vec2i pos)
{
    struct yasl_event e = {
        .type = YASL_EVENT_DROP, .action = action, .x = pos.x, .y = pos.y,
        .text = data, .length = data ? strlen(data) : 0,
    };
    if (mime)
        snprintf(e.drop.mime, sizeof e.drop.mime, "%s", mime);
    wui_tk_yasl_window_native_input(w, &e);
    drain(w);
}

/* A text drop in the Wayland order: OVER, LEAVE, then the release. */
static void text_drop(wui_tk_yasl_window *w, const char *data, wui_tk_vec2i pos)
{
    drop_event(w, YASL_DROP_OVER, "text/plain", NULL, pos);
    drop_event(w, YASL_DROP_LEAVE, NULL, NULL, pos);
    drop_event(w, YASL_DROP_RELEASE, "text/plain;charset=utf-8", data, pos);
}

/* Sets the keyboard focus of the app window. 0 is no focus, 1 is the tab
 * bar, and 2 is the active terminal. */
static void focus_state(wui_tk_yasl_window *w, int state)
{
    struct wui_tk_surface *s = wui_tk_yasl_ui_surface(w);
    struct wui_tk_widget *widget = NULL;
    if (state == 1)
        widget = wui_tk_tabbar_widget(app_tabs_of(w)->tabbar);
    else if (state == 2)
        widget = terminal_input_widget(app_tabs_active(w));
    wui_tk_surface_focus(s, widget);
    assert(wui_tk_surface_focused(s) == widget);
}

static void clipboard_content(wui_tk_yasl_window *w, const char *text,
                              enum yasl_clipboard_content content)
{
    wui_tk_yasl_window_native_input(w, &(struct yasl_event){
        .type = YASL_EVENT_CLIPBOARD, .action = YASL_TRANSFER_OK,
        .text = text, .length = strlen(text), .clipboard.content = content,
    });
    drain(w);
}

static void clipboard(wui_tk_yasl_window *w, const char *text)
{
    clipboard_content(w, text, YASL_CLIPBOARD_TEXT);
}

static void reset_window(wui_tk_yasl_window *w)
{
    wui_tk_cmd_palette_close(app_tabs_of(w)->palette);
    wui_tk_surface_focus(wui_tk_yasl_ui_surface(w), NULL);
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));
    reset_counters();
}

/* A file drag over the terminal loses its LEAVE, as when its source dies.
 * Then the palette opens. A paste goes to the palette, which has the focus,
 * and not to the terminal under the old drag. */
static void palette_paste_after_a_lost_drag_test(wui_tk_yasl_window *w)
{
    reset_window(w);
    struct app_tabs *tabs = app_tabs_of(w);

    drop_event(w, YASL_DROP_OVER, "text/uri-list", NULL, over_terminal);

    wui_tk_palette_cmd cmds[1] = { { .label = "Alpha", .action = 1 } };
    assert(wui_tk_cmd_palette_open(tabs->palette, cmds, 1));
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));
    assert(wui_tk_input_of(wui_tk_surface_focused(wui_tk_yasl_ui_surface(w))));

    clipboard(w, "zz");
    assert(!strcmp(wui_tk_cmd_palette_query(tabs->palette), "zz"));
    assert(pastes == 0);
}

/* With no drag, a paste reaches the terminal. */
static void plain_paste_reaches_the_terminal_test(wui_tk_yasl_window *w)
{
    reset_window(w);
    clipboard(w, "p1");
    assert(pastes == 1 && !strcmp(last_paste, "p1"));
}

/* Copied files take the path that quotes them, and never the plain paste,
 * which would send each line break as Return. */
static void file_paste_is_quoted_test(wui_tk_yasl_window *w)
{
    reset_window(w);
    clipboard_content(w, "/tmp/a b\n/tmp/c", YASL_CLIPBOARD_FILE_PATHS);
    assert(file_pastes == 1 && !pastes && !strcmp(last_paste, "/tmp/a b\n/tmp/c"));
}

/* A text drop on the terminal bubbles up to the tabs root, which pastes it
 * into the active tab. The focus does not change this: no focus, the tab
 * bar, or the terminal. */
static void text_drop_on_the_terminal_reaches_it_test(wui_tk_yasl_window *w)
{
    reset_window(w);
    for (int state = 0; state < 3; state++) {
        focus_state(w, state);
        pastes = 0;
        text_drop(w, "td", over_terminal);
        assert(pastes == 1 && !strcmp(last_paste, "td"));
    }
}

/* A text drop on the tab bar bubbles up to the tabs root, which pastes it
 * into the active tab, with any focus. */
static void text_drop_on_the_tab_bar_pastes_into_the_terminal_test(wui_tk_yasl_window *w)
{
    reset_window(w);
    for (int state = 0; state < 3; state++) {
        focus_state(w, state);
        pastes = 0;
        text_drop(w, "tb", over_tab_bar(w));
        assert(pastes == 1 && !strcmp(last_paste, "tb"));
    }
}

/* The terminal has scrollback, so its scroll bar shows on the right edge. A
 * text drop or a file drop on the bar reaches the active terminal. */
static void drop_on_the_scroll_bar_reaches_the_terminal_test(struct app *app)
{
    wui_tk_yasl_window *w = open_window(app, 1);
    struct wui_tk_surface *s = wui_tk_yasl_ui_surface(w);
    struct terminal *term = app_tabs_active(w);
    for (int i = 0; i < 200; i++)
        wsap_vtcore_feed(terminal_session(term)->term, "line\r\n", 6, 0);
    wui_tk_scrollview *sv = (wui_tk_scrollview *)terminal_widget(term);
    wui_tk_scrollview_flash(sv);
    wui_tk_surface_prepare(s);
    assert(wui_tk_scrollview_is_shown(sv));
    const wui_tk_widget *bar = wui_tk_debug_find(wui_tk_scrollview_widget(sv), "scrollbar");
    assert(bar);
    wui_tk_vec2i on_bar = wui_tk_rect2i_center(wui_tk_widget_bounds(bar));
    assert(wui_tk_surface_hit_test(s, on_bar) == bar);

    for (int state = 0; state < 3; state += 2) {
        focus_state(w, state);
        pastes = 0;
        text_drop(w, "sb", on_bar);
        assert(pastes == 1 && !strcmp(last_paste, "sb"));
    }
    file_drops = 0;
    drop_event(w, YASL_DROP_OVER, "text/uri-list", NULL, on_bar);
    drop_event(w, YASL_DROP_LEAVE, NULL, NULL, on_bar);
    drop_event(w, YASL_DROP_RELEASE, "text/uri-list", "file:///tmp/a\r\n",
               on_bar);
    assert(file_drops == 1);

    wui_tk_yasl_window_close(w);
    wui_tk_yasl_host_reap(&app->host);
}

/* The palette is open. A text drop on its input goes to the query. A drop
 * outside the palette reaches nothing: no paste and no file drop reach the
 * terminal under it. */
static void drop_with_the_palette_open_test(wui_tk_yasl_window *w)
{
    reset_window(w);
    struct app_tabs *tabs = app_tabs_of(w);
    wui_tk_palette_cmd cmds[2] = {
        { .label = "Alpha", .action = 1 }, { .label = "Beta", .action = 2 },
    };
    assert(wui_tk_cmd_palette_open(tabs->palette, cmds, 2));
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));
    struct wui_tk_widget *palette = wui_tk_cmd_palette_widget(tabs->palette);
    assert(!wui_tk_rect2i_contains(palette->bounds, over_terminal));

    text_drop(w, "pi", wui_tk_rect2i_center(
        wui_tk_widget_bounds(wui_tk_surface_focused(wui_tk_yasl_ui_surface(w)))));
    assert(!strcmp(wui_tk_cmd_palette_query(tabs->palette), "pi"));
    assert(pastes == 0);

    text_drop(w, "out", over_terminal);
    drop_event(w, YASL_DROP_RELEASE, "text/uri-list", "file:///tmp/a\r\n",
               over_terminal);
    assert(!strcmp(wui_tk_cmd_palette_query(tabs->palette), "pi"));
    assert(wui_tk_cmd_palette_is_open(tabs->palette));
    assert(pastes == 0 && file_drops == 0);

    wui_tk_cmd_palette_close(tabs->palette);
}

/* A file drag over the terminal turns on its drop highlight. The release
 * comes with no LEAVE, as when the LEAVE is lost. The release ends the drag,
 * so the highlight turns off. */
static void release_with_no_leave_clears_the_highlight_test(wui_tk_yasl_window *w)
{
    reset_window(w);
    drop_event(w, YASL_DROP_OVER, "text/uri-list", NULL, over_terminal);
    assert(hover_on);
    drop_event(w, YASL_DROP_RELEASE, "text/uri-list", "file:///tmp/a\r\n",
               over_terminal);
    assert(file_drops == 1);
    assert(!hover_on);
}

/* A file drag over the first tab highlights it. The active tab changes
 * during the drag, and the release comes with no LEAVE. No tab keeps its
 * highlight. */
static void tab_switch_during_a_drag_clears_every_highlight_test(wui_tk_yasl_window *w)
{
    reset_window(w);
    struct app_tabs *tabs = app_tabs_of(w);
    int first = tabs->active;
    void *first_content = app_tabs_active(w);

    drop_event(w, YASL_DROP_OVER, "text/uri-list", NULL, over_terminal);
    assert(highlighted(first_content));
    app_tabs_select(w, first == 0 ? 1 : 0);
    void *second_content = app_tabs_active(w);
    assert(second_content != first_content);
    drop_event(w, YASL_DROP_RELEASE, "text/uri-list", "file:///tmp/a\r\n",
               over_terminal);
    assert(!highlighted(first_content));
    assert(!highlighted(second_content));
}

/* Two stand-ins for native surfaces: the window surface and a menu popup.
 * The test never draws on them. */
static char fake_root_surface, fake_popup_surface;
#define FAKE_ROOT ((struct yasl_surface *)&fake_root_surface)
#define FAKE_POPUP ((struct yasl_surface *)&fake_popup_surface)

/* Sends one native drop event on the fake popup, then routes what it
 * queued. The fake surfaces are gone before the route. */
static void popup_drop_event(wui_tk_yasl_window *w, enum yasl_drop_action action,
                             const char *data)
{
    assert(wui_tk_yasl_window_native_add(w, FAKE_ROOT));
    assert(wui_tk_yasl_window_native_add(w, FAKE_POPUP));
    struct yasl_event e = {
        .type = YASL_EVENT_DROP, .action = action, .x = 10, .y = 10,
        .surface = FAKE_POPUP, .text = data,
        .length = data ? strlen(data) : 0,
    };
    snprintf(e.drop.mime, sizeof e.drop.mime, "text/uri-list");
    wui_tk_yasl_window_native_input(w, &e);
    wui_tk_yasl_window_native_remove(w, FAKE_POPUP);
    wui_tk_yasl_window_native_remove(w, FAKE_ROOT);
    drain(w);
}

/* A file drag over the terminal moves onto a menu popup and lands there, as
 * X11 and Cocoa report it. The highlight turns off, and no file drop
 * reaches the terminal. */
static void drop_on_a_popup_clears_the_highlight_test(wui_tk_yasl_window *w)
{
    reset_window(w);
    drop_event(w, YASL_DROP_OVER, "text/uri-list", NULL, over_terminal);
    assert(hover_on);
    popup_drop_event(w, YASL_DROP_OVER, NULL);
    assert(!hover_on);
    popup_drop_event(w, YASL_DROP_RELEASE, "file:///tmp/a\r\n");
    assert(!hover_on);
    assert(file_drops == 0);
}

int main(void)
{
    struct test_app a;
    test_app_init(&a, "/bin/cat", viewport);

    wui_tk_yasl_window *one = open_window(a.app, 1);
    plain_paste_reaches_the_terminal_test(one);
    file_paste_is_quoted_test(one);
    drop_with_the_palette_open_test(one);
    release_with_no_leave_clears_the_highlight_test(one);
    drop_on_a_popup_clears_the_highlight_test(one);
    palette_paste_after_a_lost_drag_test(one);
    wui_tk_yasl_window_close(one);
    wui_tk_yasl_host_reap(&a.app->host);

    drop_on_the_scroll_bar_reaches_the_terminal_test(a.app);

    wui_tk_yasl_window *two = open_window(a.app, 2);
    text_drop_on_the_terminal_reaches_it_test(two);
    text_drop_on_the_tab_bar_pastes_into_the_terminal_test(two);
    tab_switch_during_a_drag_clears_every_highlight_test(two);
    wui_tk_yasl_window_close(two);

    test_app_fini(&a);
    return 0;
}
