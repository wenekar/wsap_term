#ifndef APP_TABS_TABS_H
#define APP_TABS_TABS_H

#include <stdbool.h>
#include <stdint.h>

#include <wsap_vtcore/wsap_vtcore.h>
#include "app/tabs/model.h"
#include <wui_tk/font.h>
#include <wui_tk/geom.h>
#include <wui_tk/host_yasl.h>
#include <wui_tk/input.h>
#include <wui_tk/scene.h>

struct app_tabs;

/* The time that a closing tab keeps its bar entry. The app retires the
 * entry and its content after this time. */
#define APP_TABS_CLOSE_MS 200

typedef void (*app_tabs_preview_release_fn)(void *state);
typedef bool (*app_tabs_scene_paint_fn)(void *ud, wui_tk_grid_font font,
                                        uint32_t *pixels,
                                        wui_tk_vec2i size,
                                        const wui_tk_scene *scene);

/*
 * Creates the content of a new tab. The model owns the result. `font_size`
 * is the size of the active tab, or 0. Returns NULL on failure.
 */
typedef void *(*app_tabs_create_content_fn)(void *ud, wui_tk_yasl_window *window,
                                            const char *cwd,
                                            wui_tk_vec2i content_size,
                                            int font_size);

struct app_tabs_spec {
    const struct wsap_vtcore_theme *theme;
    /* The initial directory of the first tab of the mount. */
    const char *cwd;
    /* The tab table of the app. It owns every content. The window holds tab
     * IDs only. */
    struct app_tab_model *model;
    app_tabs_create_content_fn create_content;
    void *create_ud;
    /* The content calls that every tab of the window uses. */
    const struct app_tab_content_ops *content_ops;
    app_tabs_open_window_fn open_window;
    app_tabs_preview_release_fn preview_release;
    app_tabs_scene_paint_fn scene_paint;
    void *scene_paint_ud;
    void *ud;
    /* A tab of the model that no window holds. The window holds it only on
     * success. */
    app_tab_id tab;
    /* When true, the mount creates no initial tab. */
    bool empty;
};

bool app_tabs_mount(wui_tk_yasl_window *window, const struct app_tabs_spec *spec);
bool app_tabs_is(const wui_tk_yasl_window *window);

/* The active content, or NULL. The model owns it. */
void *app_tabs_active(const wui_tk_yasl_window *window);
/* Returns the count of live tabs. */
int app_tabs_count(const wui_tk_yasl_window *window);
int app_tabs_active_index(const wui_tk_yasl_window *window);
/* Returns the height in pixels that the window reserves above the content:
 * the title bar strip of a window whose content covers the system title bar,
 * or else the tab bar, which is 0 while the bar is hidden. */
int app_tabs_bar_height(const wui_tk_yasl_window *window);

bool app_tabs_new(wui_tk_yasl_window *window);
bool app_tabs_new_window(wui_tk_yasl_window *window);
void app_tabs_close(wui_tk_yasl_window *window, int index);
void app_tabs_select(wui_tk_yasl_window *window, int index);
void app_tabs_reorder(wui_tk_yasl_window *window, int from, int to);

/*
 * Moves the tab at `index` from window `from` to window `to` at `slot`.
 * Appends to the end when `slot` is negative.
 * Returns true on success, or false on transfer failure.
 */
bool app_tabs_move(wui_tk_yasl_window *from, int index, wui_tk_yasl_window *to, int slot);
/*
 * Detaches the tab at `index` from `window` into a newly created window.
 * Returns the new window pointer, or NULL on failure.
 */
wui_tk_yasl_window *app_tabs_detach(wui_tk_yasl_window *window, int index);

void app_tabs_set_theme(wui_tk_yasl_window *window,
                        const struct wsap_vtcore_theme *theme);
/* Runs the tab management shortcut `sc` for `window`. */
void app_tabs_shortcut(wui_tk_yasl_window *window, wui_tk_command_id sc);
/* The commands of a terminal window that the toolkit has no ID for. They
 * start above the range of wui_tk_command_id. */
enum app_tabs_command {
    APP_TABS_SCROLL_BOTTOM = 1 << 16,
    APP_TABS_NEW_WINDOW,
    APP_TABS_COMMAND_END,
};
/* Runs `command`, an enum app_tabs_command or a wui_tk_command_id, in
 * `window`. Does nothing for another value or another kind of window. */
void app_tabs_run(wui_tk_yasl_window *window, int command);
/*
 * Retires expired closing tabs in `model` relative to `now_ms`.
 * Destroys associated content and releases bar entries.
 */
void app_tabs_service(struct app_tab_model *model, uint64_t now_ms);
/* Updates UI layout and content mount geometry for the active tab in `window`. */
void app_tabs_relayout(wui_tk_yasl_window *window);

#endif
