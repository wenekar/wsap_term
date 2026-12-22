#include <assert.h>
#include <stdio.h>
#include <string.h>

#include <wui_tk/host_yasl.h>
#include <wui_tk/input.h>

#include "app/menubar.h"
#include "app/tabs/tabs.h"
#include "helpers/app_fixture.h"
#include "helpers/terminal_window.h"
#include "session/session.h"

static const struct app_menu_item *find_item(const char *label)
{
    size_t count = 0;
    const struct app_menu *menus = app_menubar_menus(&count);
    for (size_t i = 0; i < count; i++)
        for (size_t j = 0; j < menus[i].count; j++)
            if (menus[i].items[j].label && !strcmp(menus[i].items[j].label, label))
                return &menus[i].items[j];
    return NULL;
}

/* Every entry does one thing, and separators only stand between entries. */
static void menus_are_well_formed_test(void)
{
    size_t count = 0;
    const struct app_menu *menus = app_menubar_menus(&count);
    assert(count == 6);
    for (size_t i = 0; i < count; i++) {
        const struct app_menu *menu = &menus[i];
        assert(menu->title && menu->title[0]);
        assert(menu->count || menu->role == APP_MENU_ROLE_HELP);
        for (size_t j = 0; j < menu->count; j++) {
            const struct app_menu_item *item = &menu->items[j];
            if (!item->label) {
                assert(j > 0 && j + 1 < menu->count && menu->items[j + 1].label);
                assert(!item->command && !item->selector && !item->services);
                continue;
            }
            assert(item->label[0]);
            assert(item->services == (!item->command && !item->selector));
            struct app_menu_chord chord;
            assert(!item->chord || app_menubar_chord(NULL, item, &chord));
        }
    }
}

/* A menu shows the live key bindings. */
static void chords_follow_the_keymap_test(void)
{
    const struct app_menu_item *new_tab = find_item("New Tab");
    const struct app_menu_item *next_tab = find_item("Next Tab");
    const struct app_menu_item *new_window = find_item("New Window");
    const struct app_menu_item *zoom = find_item("Zoom");
    assert(new_tab && next_tab && new_window && zoom);

    wui_tk_keymap keymap;
    wui_tk_keymap_init(&keymap);
    struct app_menu_chord chord = {0};
    assert(!app_menubar_chord(&keymap, new_tab, &chord));
    assert(!app_menubar_chord(NULL, new_tab, &chord));
    assert(!app_menubar_chord(&keymap, zoom, &chord));

    /* A menu cannot show a function key, so the next chord counts. */
    assert(wui_tk_keymap_apply_spec(&keymap, "ctrl+f5 = new_tab"));
    assert(!app_menubar_chord(&keymap, new_tab, &chord));
    assert(wui_tk_keymap_apply_spec(&keymap, "cmd+shift+t = new_tab"));
    assert(app_menubar_chord(&keymap, new_tab, &chord));
    assert(chord.mods == (WUI_TK_INPUT_MOD_SUPER | WUI_TK_INPUT_MOD_SHIFT));
    assert(chord.character == 't');

    assert(wui_tk_keymap_apply_spec(&keymap, "ctrl+tab = next_tab"));
    assert(app_menubar_chord(&keymap, next_tab, &chord));
    assert(chord.mods == WUI_TK_INPUT_MOD_CTRL && chord.character == '\t');

    /* The user can take the chord of an entry that has no command binding. */
    assert(app_menubar_chord(&keymap, new_window, &chord));
    assert(chord.mods == WUI_TK_INPUT_MOD_SUPER && chord.character == 'n');
    assert(wui_tk_keymap_apply_spec(&keymap, "cmd+n = new_tab"));
    assert(!app_menubar_chord(&keymap, new_window, &chord));
    wui_tk_keymap_free(&keymap);
}

static void commands_run_in_the_window_test(void)
{
    struct test_app app;
    test_app_init(&app, "/bin/cat", (wui_tk_vec2i){ .x = 800, .y = 480 });
    wui_tk_yasl_window *w = test_terminal_window(app.app);
    assert(w);
    assert(app_tabs_new(w));

    /* Without a window, only the commands that can open one are on. */
    assert(app_menubar_enabled(NULL, APP_TABS_NEW_WINDOW));
    assert(app_menubar_enabled(NULL, WUI_TK_COMMAND_NEW_TAB));
    assert(app_menubar_enabled(NULL, WUI_TK_COMMAND_SETTINGS));
    assert(!app_menubar_enabled(NULL, WUI_TK_COMMAND_COPY));
    assert(!app_menubar_enabled(NULL, WUI_TK_COMMAND_CLOSE_TAB));
    assert(!app_menubar_enabled(NULL, APP_TABS_SCROLL_BOTTOM));
    app_menubar_run(app.app, NULL, WUI_TK_COMMAND_COPY);
    app_menubar_run(app.app, NULL, APP_TABS_SCROLL_BOTTOM);

    assert(app_tabs_count(w) == 1);
    assert(!app_menubar_enabled(w, WUI_TK_COMMAND_NEXT_TAB));
    app_tabs_run(w, WUI_TK_COMMAND_NEW_TAB);
    assert(app_tabs_count(w) == 2 && app_tabs_active_index(w) == 1);
    assert(app_menubar_enabled(w, WUI_TK_COMMAND_NEXT_TAB));
    app_tabs_run(w, WUI_TK_COMMAND_NEXT_TAB);
    assert(app_tabs_active_index(w) == 0);
    app_tabs_run(w, APP_TABS_COMMAND_END);
    app_tabs_run(NULL, WUI_TK_COMMAND_NEW_TAB);
    assert(app_tabs_count(w) == 2 && app_tabs_active_index(w) == 0);

    struct wsap_vtcore *term = terminal_session(app_tabs_active(w))->term;
    for (int i = 0; i < 100; i++)
        assert(wsap_vtcore_feed(term, "line\r\n", 6, 0));
    wsap_vtcore_scroll(term, 20);
    assert(wsap_vtcore_scrollback(term).offset == 20);
    app_menubar_run(app.app, w, APP_TABS_SCROLL_BOTTOM);
    assert(wsap_vtcore_scrollback(term).offset == 0);

    wui_tk_yasl_window_close(w);
    test_app_fini(&app);
}

int main(void)
{
    menus_are_well_formed_test();
    chords_follow_the_keymap_test();
    commands_run_in_the_window_test();
    puts("PASS: menu bar tests");
    return 0;
}
