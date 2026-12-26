#ifndef WSAP_TEST_SETTINGS_WINDOW_H
#define WSAP_TEST_SETTINGS_WINDOW_H

#include <wui_tk/host_yasl.h>
#include <wui_tk/look.h>

#include "app/app.h"
#include "app/config/settings.h"
#include "app/style.h"

static inline bool test_settings_apply(void *ud, const struct app_config *draft)
{
    return app_apply_config(ud, draft);
}

static inline bool test_settings_save(void *ud, const struct app_config *draft,
                                      const char *const *keys, size_t count)
{
    return app_save_config(ud, draft, keys, count);
}

static inline wui_tk_yasl_window *test_open_settings(struct app *app)
{
    wui_tk_yasl_window *w = settings_find(&app->host);
    if (w)
        return w;
    w = wui_tk_yasl_window_create(&app->host, &(wui_tk_yasl_open_spec){
        .title = "Settings", .size = { .x = 980, .y = 740 }, .windowed = true,
    });
    if (!w)
        return NULL;
    if (!settings_mount(w, &(struct settings_host){
            .config = &app->config, .config_path = app->config_path,
            .look = &app->look, .apply = test_settings_apply,
            .save = test_settings_save, .ud = app,
        })) {
        wui_tk_yasl_window_close(w);
        return NULL;
    }
    wui_tk_yasl_ui_set_style(w, app_style_sheet(), wui_tk_look_sheet(&app->look),
                             app->palette.bg);
    return w;
}

#endif
