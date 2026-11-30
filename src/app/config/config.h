#ifndef APP_CONFIG_CONFIG_H
#define APP_CONFIG_CONFIG_H

#include <stdbool.h>

#include <wui_tk/font.h>
#include <wui_tk/host_yasl.h>
#include <wsap_vtcore/wsap_vtcore.h>
#include "terminal/terminal.h"
#include <wui_tk/platform.h>

enum app_renderer_mode {
    APP_RENDERER_AUTO = 0,
    APP_RENDERER_VULKAN,
    APP_RENDERER_CPU,
};

struct app_config {
    wui_tk_yasl_config window;
    struct terminal_config terminal;
    struct wsap_vtcore_theme palette;
    char *theme;
    char *debug_socket;
    wui_tk_font_hint_style hinting;
    wui_tk_font_aa_mode antialias;
    enum app_renderer_mode renderer;
    bool lightweight;
    int stats_ms;
#if defined(__APPLE__) && !defined(WSAP_USE_FREETYPE)
    bool font_smoothing;
#endif
    bool high_contrast;
};

extern const wui_tk_opts_spec app_config_spec;

void app_config_defaults(struct app_config *c);
wui_tk_font_settings app_config_font_settings(const struct app_config *c);

#endif
