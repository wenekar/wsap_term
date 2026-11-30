#include "app/config/config.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <wui_tk/platform.h>
#include "app/identity.h"

/* The wrapper option types of the hinting and antialiasing fields read the
 * raster mode tables of the active wui_tk font backend on every call, so the
 * accepted names and UI choices follow the backend that is linked in. */

/* True when `v` is 0 (auto) or inside the range of `o`. */
static bool mode_in_range(const wui_tk_opt *o, int v)
{
    return !v || (v >= o->min && v <= o->max);
}

/* The raster mode table of `o`: hinting for the hinting option, antialiasing
 * for every other option that this file wraps. */
static const wui_tk_enum_name *mode_table(const wui_tk_opt *o, bool hinting)
{
    wui_tk_font_raster_modes modes;
    if (wui_tk_font_get_raster_modes(&modes) != WUI_TK_OK)
        return NULL;
    return hinting ? modes.hinting : modes.antialias;
}

static bool parse_mode_field(const wui_tk_opt *o, const char *val, void *field,
                             bool hinting)
{
    if (!val)
        return false;
    const wui_tk_enum_name *names = mode_table(o, hinting);
    if (!names)
        return false;
    for (const wui_tk_enum_name *e = names; e->name; e++) {
        if (!strcasecmp(val, e->name)) {
            if (!mode_in_range(o, e->value))
                return false;
            memcpy(field, &e->value, sizeof(e->value));
            return true;
        }
    }
    return false;
}

static bool parse_hint_style_field(const wui_tk_opt *o, const char *val, void *field)
{
    return parse_mode_field(o, val, field, true);
}

static bool parse_aa_mode_field(const wui_tk_opt *o, const char *val, void *field)
{
    return parse_mode_field(o, val, field, false);
}

static void format_mode(const wui_tk_opt *o, const void *field, char *buf, size_t n,
                        bool hinting)
{
    (void)o;
    const wui_tk_enum_name *names = mode_table(o, hinting);
    int v = *(const int *)field;
    if (names) {
        for (const wui_tk_enum_name *e = names; e->name; e++) {
            if (e->value == v) {
                snprintf(buf, n, "%s", e->name);
                return;
            }
        }
        snprintf(buf, n, "%s", names[0].name);
        return;
    }
    snprintf(buf, n, "%d", v);
}

static void format_hint_style(const wui_tk_opt *o, const void *field, char *buf, size_t n)
{
    format_mode(o, field, buf, n, true);
}

static void format_aa_mode(const wui_tk_opt *o, const void *field, char *buf, size_t n)
{
    format_mode(o, field, buf, n, false);
}

/* The choice at `index`, skipping the alias names of values that an earlier
 * entry already reported, like the enum options of wui_tk do. */
static const char *mode_choice(const wui_tk_opt *o, size_t index, bool hinting)
{
    const wui_tk_enum_name *names = mode_table(o, hinting);
    if (!names)
        return NULL;
    for (const wui_tk_enum_name *e = names; e->name; e++) {
        bool alias = false;
        for (const wui_tk_enum_name *p = names; p < e; p++)
            alias |= p->value == e->value;
        if (!alias && !index--)
            return e->name;
    }
    return NULL;
}

static const char *hint_style_choice(const wui_tk_opt *o, size_t index)
{
    return mode_choice(o, index, true);
}

static const char *aa_mode_choice(const wui_tk_opt *o, size_t index)
{
    return mode_choice(o, index, false);
}

static bool parse_color(const wui_tk_opt *o, const char *val, void *field)
{
    (void)o;
    return wsap_vtcore_color_parse(val, field);
}

static void format_color(const wui_tk_opt *o, const void *field, char *buf, size_t n)
{
    (void)o;
    snprintf(buf, n, "#%06x", *(const uint32_t *)field & 0xFFFFFFu);
}

static const wui_tk_opt_type OPT_TYPE_HINT_STYLE = {
    .parse = parse_hint_style_field,
    .format = format_hint_style,
    .size = sizeof(wui_tk_font_hint_style),
    .kind = WUI_TK_OPT_KIND_CHOICE,
    .choice = hint_style_choice,
};

static const wui_tk_opt_type OPT_TYPE_AA_MODE = {
    .parse = parse_aa_mode_field,
    .format = format_aa_mode,
    .size = sizeof(wui_tk_font_aa_mode),
    .kind = WUI_TK_OPT_KIND_CHOICE,
    .choice = aa_mode_choice,
};

static const wui_tk_opt_type OPT_TYPE_COLOR = {
    .parse = parse_color,
    .format = format_color,
    .size = sizeof(uint32_t),
    .kind = WUI_TK_OPT_KIND_COLOR,
};

static const wui_tk_enum_name CURSOR_NAMES[] = {
    { "block", WSAP_VTCORE_CURSOR_BLOCK },
    { "line", WSAP_VTCORE_CURSOR_BAR },
    { "bar", WSAP_VTCORE_CURSOR_BAR },
    { "underline", WSAP_VTCORE_CURSOR_UNDERLINE },
    { 0 },
};

static const wui_tk_enum_name RENDERER_NAMES[] = {
    { "auto", APP_RENDERER_AUTO },
    { "vulkan", APP_RENDERER_VULKAN },
    { "gpu", APP_RENDERER_VULKAN },
    { "cpu", APP_RENDERER_CPU },
    { "shm", APP_RENDERER_CPU },
    { 0 },
};

static void set_defaults(void *base)
{
    struct app_config *c = base;
    bool sys_contrast = wui_tk_platform_prefers_high_contrast();
    c->window.font_size = WUI_TK_FONT_DEFAULT_SIZE_PT;
    c->window.menu_hover_delay_ms = 250;
    c->terminal.scrollback = WSAP_VTCORE_SCROLLBACK_DEFAULT;
    c->terminal.cursor_blink = true;
    c->high_contrast = sys_contrast;
    if (sys_contrast)
        wsap_vtcore_theme_high_contrast(&c->palette);
    else
        wsap_vtcore_theme_default(&c->palette);
}

static const char *app_config_name(void)
{
    return app_name();
}

#define F(field) offsetof(struct app_config, field)
#define COLOR(i) \
    { .key = "color" #i, .type = &OPT_TYPE_COLOR, .off = F(palette.ansi[i]) }

static const wui_tk_opt OPTS[] = {
    { .key = "font", .type = &WUI_TK_OPT_TYPE_TEXT, .off = F(window.font_family),
      .doc = "fontconfig pattern for the terminal font", .example = "monospace" },
    { .key = "font-size", .type = &WUI_TK_OPT_TYPE_INT, .off = F(window.font_size),
      .min = WUI_TK_FONT_MIN_SIZE_PT, .max = WUI_TK_FONT_MAX_SIZE_PT,
      .doc = "font size in points" },
    { .key = "hinting", .type = &OPT_TYPE_HINT_STYLE, .off = F(hinting),
#if defined(__APPLE__) && !defined(WSAP_USE_FREETYPE)
      .min = WUI_TK_FONT_HINT_NONE, .max = WUI_TK_FONT_HINT_NONE,
      .doc = "pixel positioning: none (unquantized), auto (native)" },
#else
      .min = WUI_TK_FONT_HINT_NONE, .max = WUI_TK_FONT_HINT_FULL,
      .doc = "hinting strength: none, slight, medium, full, auto" },
#endif
    { .key = "antialias", .type = &OPT_TYPE_AA_MODE, .off = F(antialias),
      .min = WUI_TK_FONT_AA_GRAYSCALE, .max = WUI_TK_FONT_AA_MONO,
#if defined(__APPLE__) && !defined(WSAP_USE_FREETYPE)
      .doc = "antialiasing: mono, grayscale, auto" },
#else
      .doc = "antialiasing: mono, grayscale, rgb, bgr, vrgb, vbgr, auto" },
#endif
#if defined(__APPLE__) && !defined(WSAP_USE_FREETYPE)
    { .key = "font-smoothing", .type = &WUI_TK_OPT_TYPE_BOOL, .off = F(font_smoothing),
      .doc = "enable native font smoothing" },
#endif
    { .key = "foreground", .type = &OPT_TYPE_COLOR, .off = F(palette.fg),
      .doc = "colors accept #rrggbb, #rgb, or rgb:rr/gg/bb" },
    { .key = "background", .type = &OPT_TYPE_COLOR, .off = F(palette.bg) },
    COLOR(0), COLOR(1), COLOR(2), COLOR(3), COLOR(4), COLOR(5), COLOR(6),
    COLOR(7), COLOR(8), COLOR(9), COLOR(10), COLOR(11), COLOR(12), COLOR(13),
    COLOR(14), COLOR(15),
    { .key = "renderer", .type = &WUI_TK_OPT_TYPE_ENUM, .off = F(renderer),
      .names = RENDERER_NAMES, .doc = "renderer backend: auto, vulkan (gpu), cpu (shm)" },
    { .key = "lightweight", .type = &WUI_TK_OPT_TYPE_BOOL, .off = F(lightweight),
      .doc = "lightweight memory-saving mode (CPU/SHM renderer, compact caches)" },
    { .key = "cursor-style", .type = &WUI_TK_OPT_TYPE_ENUM, .off = F(terminal.cursor_style),
      .names = CURSOR_NAMES, .doc = "cursor style: block, line, underline" },
    { .key = "cursor-blink", .type = &WUI_TK_OPT_TYPE_BOOL, .off = F(terminal.cursor_blink),
      .doc = "blink the cursor" },
    { .key = "visual-bell", .type = &WUI_TK_OPT_TYPE_BOOL, .off = F(terminal.visual_bell),
      .doc = "flash the screen on terminal bell" },
    { .key = "high-contrast", .type = &WUI_TK_OPT_TYPE_BOOL, .off = F(high_contrast),
      .doc = "use high-contrast palette and controls" },
    { .key = "scrollback", .type = &WUI_TK_OPT_TYPE_INT, .off = F(terminal.scrollback),
      .min = 0, .max = 1000000,
      .doc = "history lines retained; 0 to 1000000 (default 10000)" },
    { .key = "vsync", .type = &WUI_TK_OPT_TYPE_NOT_BOOL, .off = F(window.tearing),
      .doc = "false enables tearing (uncapped FPS)" },
    { .key = "fullscreen", .type = &WUI_TK_OPT_TYPE_BOOL, .off = F(window.fullscreen),
      .doc = "open windows fullscreen" },
    { .key = "width", .type = &WUI_TK_OPT_TYPE_SIZE, .off = F(window.size.x), .min = 64, .max = 1 << 15,
      .doc = "window size in pixels; 0 derives 132x42 cells" },
    { .key = "height", .type = &WUI_TK_OPT_TYPE_SIZE, .off = F(window.size.y), .min = 64, .max = 1 << 15 },
    { .key = "command", .type = &WUI_TK_OPT_TYPE_TEXT, .off = F(terminal.command),
      .doc = "program to run; default is the login shell ($SHELL)",
      .example = "/bin/sh" },
    { .key = "locale", .type = &WUI_TK_OPT_TYPE_TEXT, .off = F(terminal.locale),
      .doc = "child process locale; empty or auto for system default",
      .example = "en_US.UTF-8" },
    { .key = "theme", .type = &WUI_TK_OPT_TYPE_TEXT, .off = F(theme),
      .doc = "chrome theme name (see assets/themes) or path to a .css file",
      .example = "breeze-dark" },
    { .key = "css-path", .type = &WUI_TK_OPT_TYPE_TEXT, .off = F(theme), .unlisted = true },
    { .key = "menu-hover-delay", .type = &WUI_TK_OPT_TYPE_INT, .off = F(window.menu_hover_delay_ms),
      .max = 10000, .doc = "context menu submenu hover delay in milliseconds" },
    { .key = "debug-socket", .type = &WUI_TK_OPT_TYPE_TEXT, .off = F(debug_socket),
      .unlisted = true,
      .doc = "serve the UI inspector on a Unix socket; see scripts/wsap-debug" },
    { .key = "stats-ms", .type = &WUI_TK_OPT_TYPE_INT, .off = F(stats_ms), .max = 1 << 30,
      .unlisted = true, .doc = "print frame stats every N ms" },
};

#undef COLOR
#undef F

const wui_tk_opts_spec app_config_spec = {
    .table = OPTS,
    .count = sizeof(OPTS) / sizeof(OPTS[0]),
    .size = sizeof(struct app_config),
    .defaults = set_defaults,
    .name = app_config_name,
    .env_prefix = "WSAP_",
    .config_env = "WSAP_CONFIG",
    .config_file = "wsap_term/term.conf",
    .file_note =
        "# WSAP_<KEY> environment variables override this file, and --key\n"
        "# arguments override both (font-size: WSAP_FONT_SIZE, --font-size).\n",
    .usage_tail =
        "  --background, --color0 .. --color15 set the other colors.\n"
        "Every option also reads WSAP_<KEY>, e.g. WSAP_FONT_SIZE.\n"
        "Precedence: defaults < term.conf < environment < arguments.\n",
};

void app_config_defaults(struct app_config *c)
{
    set_defaults(c);
}

wui_tk_font_settings app_config_font_settings(const struct app_config *c)
{
    return (wui_tk_font_settings){
        .cell_family = c->window.font_family,
        .cell_size_pt = c->window.font_size,
        .hinting = c->hinting,
        .antialias = c->antialias,
#if defined(__APPLE__) && !defined(WSAP_USE_FREETYPE)
        .smoothing = c->font_smoothing,
#endif
    };
}
