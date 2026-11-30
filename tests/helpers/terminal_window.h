#ifndef TEST_TERMINAL_WINDOW_H
#define TEST_TERMINAL_WINDOW_H

#include <wui_tk/geom.h>
#include <wui_tk/host_yasl.h>
#include <wui_tk/look.h>
#include "app/app.h"
#include "app/style.h"
#include "app/tabs/tabs.h"
#include "app/tabs/terminal_content.h"
#include "terminal/terminal.h"

/* Creates the terminal content of a new tab of `app`. */
static inline void *test_terminal_content(void *ud, wui_tk_yasl_window *window,
                                          const char *cwd,
                                          wui_tk_vec2i content_size,
                                          int font_size)
{
    struct app *app = ud;
    return app_terminal_content_create(window, &app->tabs, cwd, content_size,
        font_size, &(struct app_terminal_content_spec){
            .config = &app->config.terminal, .theme = &app->palette,
        });
}

/* A window that shows the tabbed app root. The tab table of the app owns its
 * terminals. It opens no tab, so the test adds the first one. The window
 * takes the style of the app, as a window that the app opens does. */
static inline wui_tk_yasl_window *test_terminal_window(struct app *app)
{
    wui_tk_yasl_window *w =
        wui_tk_yasl_window_create(&app->host, &(wui_tk_yasl_open_spec){0});
    if (!w)
        return NULL;
    if (!app_tabs_mount(w, &(struct app_tabs_spec){
            .model = &app->tabs,
            .create_content = test_terminal_content, .create_ud = app,
            .content_ops = &app_terminal_content_ops,
            .empty = true })) {
        wui_tk_yasl_window_close(w);
        return NULL;
    }
    app_tabs_set_theme(w, &app->palette);
    wui_tk_yasl_ui_set_style(w, app_style_sheet(), wui_tk_look_sheet(&app->look),
                             app->palette.bg);
    return w;
}

#endif
