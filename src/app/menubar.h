#ifndef APP_MENUBAR_H
#define APP_MENUBAR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <wui_tk/host_yasl.h>
#include <wui_tk/input.h>

struct app;

/* What AppKit does with a menu, apart from showing its entries. */
enum app_menu_role {
    APP_MENU_ROLE_NONE = 0,
    /* AppKit lists the open windows in the menu. */
    APP_MENU_ROLE_WINDOWS,
    /* AppKit adds a field that searches every menu. */
    APP_MENU_ROLE_HELP,
};

/* One entry of a system menu. An entry with a NULL label is a separator. */
struct app_menu_item {
    /* `%s` stands for the name of the application. */
    const char *label;
    /* The command that app_menubar_run() takes, or 0. */
    int command;
    /* The AppKit action of an entry without a command. An entry with both
     * sends this action when a system panel has the keyboard, such as the
     * name field of a file dialog. */
    const char *selector;
    /* A chord in the syntax of input.conf, for an entry whose command has no
     * key binding. NULL shows the chord that the keymap binds. */
    const char *chord;
    /* The entry opens the Services menu of the system. */
    bool services;
};

/* One menu of the system menu bar. */
struct app_menu {
    const char *title;
    const struct app_menu_item *items;
    size_t count;
    enum app_menu_role role;
};

/* A menu shortcut: modifiers of enum wui_tk_input_mod and the character that
 * the key types without Shift. */
struct app_menu_chord {
    unsigned mods;
    uint32_t character;
};

/* Returns the menus of the system menu bar from left to right and writes
 * their number to `count`. The first menu is the application menu. */
const struct app_menu *app_menubar_menus(size_t *count);

/* Writes the shortcut of `item` to `out`. Returns false when the entry has no
 * shortcut that a menu can show, and when `keymap` binds the fixed chord of
 * the entry to a command, because the binding of the user wins. */
bool app_menubar_chord(const wui_tk_keymap *keymap,
                       const struct app_menu_item *item,
                       struct app_menu_chord *out);

/* Returns true when `command` can run while `window` has the keyboard. A NULL
 * window means that no window of the app has it. */
bool app_menubar_enabled(const wui_tk_yasl_window *window, int command);

/* Runs `command` in `window`, or in a new window when it is NULL and the
 * command can open one. It can open a window, so call it outside a frame and
 * outside an input callback. */
void app_menubar_run(struct app *a, wui_tk_yasl_window *window, int command);

#ifdef __APPLE__
/* Replaces the main menu of the process with the menus of the app. Call it
 * after the first window opens, because the display installs its own menu. */
void app_menubar_install(struct app *a);
/* Removes the menus. Call it before the app frees its windows. */
void app_menubar_remove(void);
/* Shows `window` in front of the other windows and gives it the keyboard. */
void app_menubar_raise(wui_tk_yasl_window *window);
#endif

#endif
