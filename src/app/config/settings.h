#ifndef APP_CONFIG_SETTINGS_H
#define APP_CONFIG_SETTINGS_H

#include <stdbool.h>
#include <stddef.h>

#include <wui_tk/host_yasl.h>
#include <wui_tk/look.h>

struct app_config;

struct settings_host {
    const struct app_config *config;
    const char *config_path;
    wui_tk_look *look;
    bool (*apply)(void *ud, const struct app_config *draft);
    bool (*save)(void *ud, const struct app_config *draft,
                 const char *const *keys, size_t count);
    void *ud;
};

bool settings_mount(wui_tk_yasl_window *w, const struct settings_host *host);
wui_tk_yasl_window *settings_find(wui_tk_yasl_host *host);

#endif
