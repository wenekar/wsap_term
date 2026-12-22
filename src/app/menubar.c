#include "app/menubar.h"

#include "app/app.h"
#include "app/tabs/tabs.h"

#define SEPARATOR { .label = NULL }
#define MENU(title_, items_, role_) \
    { .title = (title_), .items = (items_), \
      .count = sizeof(items_) / sizeof((items_)[0]), .role = (role_) }

static const struct app_menu_item app_items[] = {
    { .label = "About %s", .selector = "orderFrontStandardAboutPanel:" },
    SEPARATOR,
    { .label = "Settings…", .command = WUI_TK_COMMAND_SETTINGS },
    SEPARATOR,
    { .label = "Services", .services = true },
    SEPARATOR,
    { .label = "Hide %s", .selector = "hide:", .chord = "cmd+h" },
    { .label = "Hide Others", .selector = "hideOtherApplications:",
      .chord = "option+cmd+h" },
    { .label = "Show All", .selector = "unhideAllApplications:" },
    SEPARATOR,
    { .label = "Quit %s", .selector = "terminate:", .chord = "cmd+q" },
};

static const struct app_menu_item shell_items[] = {
    { .label = "New Window", .command = APP_TABS_NEW_WINDOW, .chord = "cmd+n" },
    { .label = "New Tab", .command = WUI_TK_COMMAND_NEW_TAB },
    SEPARATOR,
    { .label = "Close Tab", .command = WUI_TK_COMMAND_CLOSE_TAB,
      .selector = "performClose:" },
    { .label = "Close Window", .selector = "performClose:",
      .chord = "shift+cmd+w" },
};

static const struct app_menu_item edit_items[] = {
    { .label = "Copy", .command = WUI_TK_COMMAND_COPY, .selector = "copy:" },
    { .label = "Paste", .command = WUI_TK_COMMAND_PASTE, .selector = "paste:" },
    { .label = "Select All", .command = WUI_TK_COMMAND_SELECT_ALL,
      .selector = "selectAll:" },
};

static const struct app_menu_item view_items[] = {
    { .label = "Command Palette…", .command = WUI_TK_COMMAND_COMMAND_PALETTE },
    SEPARATOR,
    { .label = "Zoom In", .command = WUI_TK_COMMAND_FONT_LARGER },
    { .label = "Zoom Out", .command = WUI_TK_COMMAND_FONT_SMALLER },
    SEPARATOR,
    { .label = "Scroll to Bottom", .command = APP_TABS_SCROLL_BOTTOM },
    SEPARATOR,
    { .label = "Enter Full Screen", .selector = "toggleFullScreen:",
      .chord = "ctrl+cmd+f" },
};

static const struct app_menu_item window_items[] = {
    { .label = "Minimize", .selector = "performMiniaturize:", .chord = "cmd+m" },
    { .label = "Zoom", .selector = "performZoom:" },
    SEPARATOR,
    { .label = "Next Tab", .command = WUI_TK_COMMAND_NEXT_TAB },
    { .label = "Previous Tab", .command = WUI_TK_COMMAND_PREV_TAB },
    SEPARATOR,
    { .label = "Bring All to Front", .selector = "arrangeInFront:" },
};

static const struct app_menu menus[] = {
    MENU("%s", app_items, APP_MENU_ROLE_NONE),
    MENU("Shell", shell_items, APP_MENU_ROLE_NONE),
    MENU("Edit", edit_items, APP_MENU_ROLE_NONE),
    MENU("View", view_items, APP_MENU_ROLE_NONE),
    MENU("Window", window_items, APP_MENU_ROLE_WINDOWS),
    { .title = "Help", .role = APP_MENU_ROLE_HELP },
};

const struct app_menu *app_menubar_menus(size_t *count)
{
    *count = sizeof(menus) / sizeof(menus[0]);
    return menus;
}

static bool chord_character(uint32_t codepoint, uint16_t key, uint32_t *out)
{
    *out = key == WUI_TK_INPUT_KEY_TAB ? '\t' : codepoint;
    return *out != 0;
}

bool app_menubar_chord(const wui_tk_keymap *keymap,
                       const struct app_menu_item *item,
                       struct app_menu_chord *out)
{
    size_t count = keymap ? keymap->n : 0;
    if (item->chord) {
        uint16_t key = 0;
        uint32_t codepoint = 0;
        unsigned mods = 0;
        if (!wui_tk_input_parse_chord(item->chord, &mods, &codepoint, &key))
            return false;
        for (size_t i = 0; i < count; i++) {
            const wui_tk_keybind *bind = &keymap->binds[i];
            if (bind->mods == mods && bind->codepoint == codepoint && bind->key == key)
                return false;
        }
        out->mods = mods;
        return chord_character(codepoint, key, &out->character);
    }
    if (!item->command)
        return false;
    for (size_t i = 0; i < count; i++) {
        const wui_tk_keybind *bind = &keymap->binds[i];
        if (bind->action == item->command && bind->scope == WUI_TK_COMMAND_SCOPE_APP &&
            chord_character(bind->codepoint, bind->key, &out->character)) {
            out->mods = bind->mods;
            return true;
        }
    }
    return false;
}

bool app_menubar_enabled(const wui_tk_yasl_window *window, int command)
{
    switch (command) {
    case APP_TABS_NEW_WINDOW:
    case WUI_TK_COMMAND_NEW_TAB:
    case WUI_TK_COMMAND_SETTINGS:
        return true;
    case WUI_TK_COMMAND_COPY:
    case WUI_TK_COMMAND_PASTE:
    case WUI_TK_COMMAND_SELECT_ALL:
    case WUI_TK_COMMAND_CLOSE_TAB:
        return window != NULL;
    case WUI_TK_COMMAND_NEXT_TAB:
    case WUI_TK_COMMAND_PREV_TAB:
        return app_tabs_is(window) && app_tabs_count(window) > 1;
    default:
        return app_tabs_is(window);
    }
}

void app_menubar_run(struct app *a, wui_tk_yasl_window *window, int command)
{
    if (!app_menubar_enabled(window, command))
        return;
    bool tabs = app_tabs_is(window);
    if (command == WUI_TK_COMMAND_SETTINGS)
        app_open_settings(a);
    else if (!tabs && (command == APP_TABS_NEW_WINDOW ||
                       command == WUI_TK_COMMAND_NEW_TAB))
        (void)app_open_terminal(a, 0, NULL, (wui_tk_vec2i){0});
    else if (command >= WUI_TK_COMMAND_APP_COUNT)
        app_tabs_run(window, command);
    else
        /* The input queue gives the command the same route as its key
         * binding, so an open dialog or a text field gets it first. */
        (void)wui_tk_yasl_window_inject_input(window, &(wui_tk_input_event){
            .kind = WUI_TK_INPUT_KIND_SHORTCUT,
            .shortcut = { .action = (wui_tk_command_id)command },
        });
}
