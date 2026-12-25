#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>

#include "app/tabs/internal.h"
#include <wui_tk/host_yasl.h>
#include <wui_tk/input.h>
#include <wui_tk/view.h>
#include <wui_tk/widgets.h>

/* The palette action of the first tab row. The rows of other tabs follow it. */
#define PALETTE_ACT_TAB_BASE APP_TABS_COMMAND_END

static void fmt_shortcut(const wui_tk_yasl_window *w, wui_tk_command_id sc,
                         char *out, size_t sz)
{
    out[0] = '\0';
    const wui_tk_keymap *km = wui_tk_yasl_window_keymap(w);
    if (km)
        wui_tk_keymap_format_action_chord(km, sc, out, sz);
}

static int add_cmd(wui_tk_palette_cmd *cmds, char (*sc)[64], int n,
                   const wui_tk_yasl_window *w, const char *label, int action,
                   wui_tk_command_id sc_of)
{
    fmt_shortcut(w, sc_of, sc[n], sizeof(sc[n]));
    cmds[n] = (wui_tk_palette_cmd){
        .label = label,
        .shortcut = sc[n][0] ? sc[n] : NULL,
        .action = action,
    };
    return n + 1;
}

static void palette_toggle(struct app_tabs *tabs)
{
    wui_tk_yasl_window *w = tabs->window;
    if (!w || wui_tk_yasl_window_closed(w))
        return;
    if (wui_tk_cmd_palette_is_open(tabs->palette)) {
        wui_tk_cmd_palette_close(tabs->palette);
        return;
    }
    if (!wui_tk_yasl_window_surface(w))
        return;
    wui_tk_yasl_menu_close(w);

    enum { TAB_CMDS = 8, MAX_CMDS = 5 + TAB_CMDS + 8 };
    wui_tk_palette_cmd cmds[MAX_CMDS];
    char sc[MAX_CMDS][64];
    char *tab_labels[TAB_CMDS] = {0};
    int n = 0;

    n = add_cmd(cmds, sc, n, w, "New Tab", WUI_TK_COMMAND_NEW_TAB,
                WUI_TK_COMMAND_NEW_TAB);
    n = add_cmd(cmds, sc, n, w, "Close Tab", WUI_TK_COMMAND_CLOSE_TAB,
                WUI_TK_COMMAND_CLOSE_TAB);
    n = add_cmd(cmds, sc, n, w, "Next Tab", WUI_TK_COMMAND_NEXT_TAB,
                WUI_TK_COMMAND_NEXT_TAB);
    n = add_cmd(cmds, sc, n, w, "Previous Tab", WUI_TK_COMMAND_PREV_TAB,
                WUI_TK_COMMAND_PREV_TAB);
    n = add_cmd(cmds, sc, n, w, "Last Tab", WUI_TK_COMMAND_LAST_TAB,
                WUI_TK_COMMAND_LAST_TAB);

    int listed = 0;
    for (int i = 0; i < tabs->count && listed < TAB_CMDS; i++) {
        const struct app_tab *entry = app_tabs_entry(tabs, i);
        if (!entry || !entry->content)
            continue;
        if (asprintf(&tab_labels[listed], "Switch to Tab %d: %s", listed + 1,
                     app_tab_title(entry)) < 0) {
            tab_labels[listed] = NULL;
            continue;
        }
        n = add_cmd(cmds, sc, n, w, tab_labels[listed],
                    PALETTE_ACT_TAB_BASE + i, WUI_TK_COMMAND_NONE);
        listed++;
    }

    n = add_cmd(cmds, sc, n, w, "Copy", WUI_TK_COMMAND_COPY,
                WUI_TK_COMMAND_COPY);
    n = add_cmd(cmds, sc, n, w, "Paste", WUI_TK_COMMAND_PASTE,
                WUI_TK_COMMAND_PASTE);
    n = add_cmd(cmds, sc, n, w, "Select All", WUI_TK_COMMAND_SELECT_ALL,
                WUI_TK_COMMAND_SELECT_ALL);
    n = add_cmd(cmds, sc, n, w, "Zoom In", WUI_TK_COMMAND_FONT_LARGER,
                WUI_TK_COMMAND_FONT_LARGER);
    n = add_cmd(cmds, sc, n, w, "Zoom Out", WUI_TK_COMMAND_FONT_SMALLER,
                WUI_TK_COMMAND_FONT_SMALLER);
    n = add_cmd(cmds, sc, n, w, "Scroll to Bottom", APP_TABS_SCROLL_BOTTOM,
                WUI_TK_COMMAND_NONE);
    n = add_cmd(cmds, sc, n, w, "New Window", APP_TABS_NEW_WINDOW,
                WUI_TK_COMMAND_NONE);
    n = add_cmd(cmds, sc, n, w, "Settings", WUI_TK_COMMAND_SETTINGS,
                WUI_TK_COMMAND_SETTINGS);

    wui_tk_cmd_palette_open(tabs->palette, cmds, n);
    for (int i = 0; i < TAB_CMDS; i++)
        free(tab_labels[i]);
}

static bool palette_action(wui_tk_widget *source,
                           const wui_tk_action *action, void *ud)
{
    (void)source;
    struct app_tabs *tabs = ud;
    wui_tk_yasl_window *w = tabs ? tabs->window : NULL;
    if (!w || wui_tk_yasl_window_closed(w))
        return false;
    if (action->kind != WUI_TK_ACTION_ACTIVATE)
        return false;
    int id = action->id;
    if (id >= PALETTE_ACT_TAB_BASE) {
        app_tabs_select(w, id - PALETTE_ACT_TAB_BASE);
        return true;
    }
    app_tabs_run(w, id);
    return true;
}

static bool palette_swallow(wui_tk_widget *widget,
                            const wui_tk_ui_event *event, void *userdata)
{
    (void)widget;
    (void)userdata;
    switch (event->kind) {
    case WUI_TK_EVENT_PASTE:
    case WUI_TK_EVENT_DROP_FILES:
        return true;
    case WUI_TK_EVENT_SHORTCUT:
        return event->data.shortcut.action != WUI_TK_COMMAND_COMMAND_PALETTE;
    default:
        return false;
    }
}

static void tab_moved(struct app_tabs *tabs, const wui_tk_action *action)
{
    wui_tk_yasl_window *w = tabs->window;
    wui_tk_tab_preview_suppress(tabs->preview);
    if (action->arg >= 0) {
        app_tabs_reorder(w, action->index, action->arg);
        return;
    }
    wui_tk_yasl_window *next = app_tabs_detach(w, action->index);
    if (next && wui_tk_yasl_window_surface(next))
        wui_tk_yasl_window_place_under_pointer(next,
            wui_tk_yasl_window_logical(w, (wui_tk_vec2i){ .x = action->pos.x }));
}

static bool handle_action(struct app_tabs *tabs, const wui_tk_action *action)
{
    wui_tk_yasl_window *w = tabs->window;
    /* The switch holds core kinds and the tab kinds, which start at
     * WUI_TK_ACTION_USER. */
    switch ((int)action->kind) {
    case WUI_TK_ACTION_ACTIVATE:
        wui_tk_tab_preview_suppress(tabs->preview);
        if (action->id == WUI_TK_TABBAR_NEW_TAB)
            (void)app_tabs_new(w);
        else
            app_tabs_select(w, action->index);
        return true;
    case WUI_TK_ACTION_CLOSE:
        wui_tk_tab_preview_suppress(tabs->preview);
        app_tabs_close(w, action->index);
        return true;
    case WUI_TK_ACTION_HIGHLIGHT:
        app_tabs_preview_hover(tabs, action->index);
        return true;
    case WUI_TK_TAB_ACTION_DRAG:
        app_tabs_preview_drag(tabs, action);
        return true;
    case WUI_TK_TAB_ACTION_TEAR_OFF:
        return app_tabs_drag_begin(w, action->index, action->pos);
    case WUI_TK_TAB_ACTION_MOVE:
        tab_moved(tabs, action);
        return true;
    default:
        return false;
    }
}

static bool tabbar_action(wui_tk_widget *source, const wui_tk_action *action,
                          void *userdata)
{
    (void)source;
    struct app_tabs *tabs = userdata;
    if (!tabs)
        return false;
    return handle_action(tabs, action);
}

void app_tabs_actions_init(struct app_tabs *tabs)
{
    wui_tk_widget_set_action_handler(wui_tk_tabbar_widget(tabs->tabbar),
                                     tabbar_action, tabs);
    wui_tk_widget_set_action_handler(wui_tk_cmd_palette_widget(tabs->palette),
                                     palette_action, tabs);
    wui_tk_widget_set_event_handler(wui_tk_cmd_palette_widget(tabs->palette),
                                    palette_swallow, NULL);
    app_tabs_preview_init(tabs);
}

static int next_live(const struct app_tabs *tabs, int from)
{
    for (int step = 1; step < tabs->count; step++)
        if (app_tab_is_live(app_tabs_entry(tabs, (from + step) % tabs->count)))
            return (from + step) % tabs->count;
    return from;
}

static int previous_live(const struct app_tabs *tabs, int from)
{
    for (int step = 1; step < tabs->count; step++)
        if (app_tab_is_live(app_tabs_entry(
                tabs, (from - step + tabs->count) % tabs->count)))
            return (from - step + tabs->count) % tabs->count;
    return from;
}

static int last_live(const struct app_tabs *tabs)
{
    for (int i = tabs->count - 1; i >= 0; i--)
        if (app_tab_is_live(app_tabs_entry(tabs, i)))
            return i;
    return -1;
}

void app_tabs_shortcut(wui_tk_yasl_window *w, wui_tk_command_id sc)
{
    struct app_tabs *tabs = app_tabs_of(w);
    if (!tabs)
        return;
    int live = app_tabs_live_count(tabs);
    switch (sc) {
    case WUI_TK_COMMAND_NEW_TAB:
        (void)app_tabs_new(w);
        return;
    case WUI_TK_COMMAND_CLOSE_TAB:
        app_tabs_close(w, tabs->active);
        return;
    case WUI_TK_COMMAND_NEXT_TAB:
        if (live > 1)
            app_tabs_select(w, next_live(tabs, tabs->active));
        return;
    case WUI_TK_COMMAND_PREV_TAB:
        if (live > 1)
            app_tabs_select(w, previous_live(tabs, tabs->active));
        return;
    case WUI_TK_COMMAND_LAST_TAB:
        app_tabs_select(w, last_live(tabs));
        return;
    case WUI_TK_COMMAND_TAB_1:
    case WUI_TK_COMMAND_TAB_2:
    case WUI_TK_COMMAND_TAB_3:
    case WUI_TK_COMMAND_TAB_4:
    case WUI_TK_COMMAND_TAB_5:
    case WUI_TK_COMMAND_TAB_6:
    case WUI_TK_COMMAND_TAB_7:
    case WUI_TK_COMMAND_TAB_8:
        app_tabs_select(w, (int)sc - WUI_TK_COMMAND_TAB_1);
        return;
    case WUI_TK_COMMAND_COMMAND_PALETTE:
        palette_toggle(tabs);
        return;
    case WUI_TK_COMMAND_FOCUS_TABS: {
        if (live > 1) {
            wui_tk_widget *bar = wui_tk_tabbar_widget(tabs->tabbar);
            wui_tk_surface *surface = wui_tk_yasl_ui_surface(w);
            wui_tk_surface_focus(surface,
                wui_tk_surface_focused(surface) == bar ? NULL : bar);
        }
        return;
    }
    default:
        break;
    }
    const struct app_tab *entry = app_tabs_entry(tabs, tabs->active);
    if (entry && entry->content && entry->ops->shortcut &&
        entry->ops->shortcut(entry->content, sc))
        app_tabs_relayout(w);
}

void app_tabs_run(wui_tk_yasl_window *w, int command)
{
    struct app_tabs *tabs = app_tabs_of(w);
    if (!tabs)
        return;
    switch (command) {
    case APP_TABS_SCROLL_BOTTOM: {
        const struct app_tab *entry = app_tabs_entry(tabs, tabs->active);
        if (entry && entry->content && entry->ops->scroll_bottom) {
            entry->ops->scroll_bottom(entry->content);
            if (wui_tk_yasl_window_surface(w))
                wui_tk_yasl_window_redraw(w);
        }
        return;
    }
    case APP_TABS_NEW_WINDOW:
        (void)app_tabs_new_window(w);
        return;
    default:
        if (command > WUI_TK_COMMAND_NONE && command < WUI_TK_COMMAND_APP_COUNT)
            app_tabs_shortcut(w, (wui_tk_command_id)command);
        return;
    }
}
