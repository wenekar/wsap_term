#ifndef TEST_TERMINAL_WINDOW_H
#define TEST_TERMINAL_WINDOW_H

#include <assert.h>
#include <string.h>

#include <wui_tk/audit.h>
#include <wui_tk/css.h>
#include <wui_tk/geom.h>
#include <wui_tk/host_yasl.h>
#include <wui_tk/host_yasl_testing.h>
#include <wui_tk/input.h>
#include <wui_tk/look.h>
#include <wui_tk/view.h>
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

static inline void test_window_set_scale(wui_tk_yasl_window *w,
                                         wui_tk_vec2i viewport)
{
    wui_tk_surface *surface = wui_tk_yasl_ui_surface(w);
    wui_tk_surface_set_scale(surface, (wui_tk_css_scale_ctx){
        .dpi_scale = 1.0f, .cell_w = 8.0f, .cell_h = 16.0f,
    });
    wui_tk_surface_resize(surface, viewport);
}

static inline uint64_t test_window_settle(wui_tk_yasl_window *w)
{
    wui_tk_surface *surface = wui_tk_yasl_ui_surface(w);
    uint64_t now = wui_tk_yasl_window_frame_time_ms(w);
    for (uint64_t end = now + 2000; now < end;) {
        wui_tk_surface_tick(surface, now);
        wui_tk_surface_prepare(surface);
        uint64_t next = wui_tk_surface_next_deadline(surface);
        if (!next)
            break;
        now = next > now ? next : now + 16;
    }
    return now;
}

static inline wui_tk_rect2i test_tabbar_part_rect(wui_tk_yasl_window *w,
                                                  const char *name, int index)
{
    const wui_tk_widget *bar = wui_tk_debug_find(
        wui_tk_yasl_ui_root(w), "tabbar");
    assert(bar);
    wui_tk_debug_parts parts = {0};
    wui_tk_debug_collect_parts(bar, &parts);
    wui_tk_rect2i rect = {0};
    bool found = false;
    for (int i = 0; i < parts.n; i++) {
        if (parts.items[i].index == index && !strcmp(parts.items[i].name, name)) {
            rect = parts.items[i].rect;
            found = true;
            break;
        }
    }
    wui_tk_debug_parts_free(&parts);
    assert(found);
    return rect;
}

static inline void test_drain_native_queue(wui_tk_yasl_window *w)
{
    wui_tk_input_event input;
    wui_tk_input_queue *q = wui_tk_yasl_window_input_queue(w);
    while (wui_tk_input_queue_take(q, &input)) {
        wui_tk_yasl_ui_test_route(w, &input);
        wui_tk_input_event_release(&input);
    }
}

#endif
