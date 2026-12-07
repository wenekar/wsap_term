#define _GNU_SOURCE
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "app/config/config.h"
#include "app/style.h"
#include "app/config/settings.h"
#include "helpers/app_fixture.h"
#include <wui_tk/audit.h>
#include <wui_tk/color.h>
#include <wui_tk/css.h>
#include <wui_tk/geom.h>
#include <wui_tk/host_yasl.h>
#include <wui_tk/host_yasl_testing.h>
#include <wui_tk/input.h>
#include <wui_tk/look.h>
#include <wui_tk/platform.h>
#include <wui_tk/png.h>
#include <wui_tk/render.h>
#include <wui_tk/scene.h>
#include <wui_tk/view.h>
#include <wui_tk/widgets.h>

static wui_tk_widget *find(wui_tk_yasl_window *window, const char *selector)
{
    wui_tk_widget *widget = (wui_tk_widget *)wui_tk_debug_find(
        wui_tk_yasl_ui_root(window), selector);
    assert(widget);
    return widget;
}

static bool settings_apply(void *ud, const struct app_config *draft)
{
    return app_apply_config(ud, draft);
}

static bool settings_save(void *ud, const struct app_config *draft,
                          const char *const *keys, size_t count)
{
    return app_save_config(ud, draft, keys, count);
}

static wui_tk_yasl_window *open_settings(struct app *app)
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
            .look = &app->look, .apply = settings_apply, .save = settings_save,
            .ud = app,
        })) {
        wui_tk_yasl_window_close(w);
        return NULL;
    }
    wui_tk_yasl_ui_set_style(w, app_style_sheet(), wui_tk_look_sheet(&app->look),
                             app->palette.bg);
    return w;
}

static void key(wui_tk_yasl_window *window, wui_tk_ui_key key_code, unsigned mods)
{
    wui_tk_ui_event event = wui_tk_ui_event_key(
        (wui_tk_key_event){ .key = key_code, .mods = mods }, 0);
    assert(wui_tk_surface_dispatch(wui_tk_yasl_ui_surface(window), &event));
}

static void click(wui_tk_yasl_window *window, const char *selector)
{
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(window));
    wui_tk_widget *widget = find(window, selector);
    wui_tk_vec2i center = wui_tk_rect2i_center(widget->bounds);
    wui_tk_ui_event event = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_PRESS, .pos = center,
    }, 0);
    assert(wui_tk_surface_dispatch(wui_tk_yasl_ui_surface(window), &event));
    event.data.pointer.kind = WUI_TK_POINTER_RELEASE;
    assert(wui_tk_surface_dispatch(wui_tk_yasl_ui_surface(window), &event));
}

static wui_tk_widget *row_dropdown(wui_tk_yasl_window *window, const char *row_selector)
{
    wui_tk_widget *dropdown = (wui_tk_widget *)wui_tk_debug_find(
        find(window, row_selector), "dropdown");
    assert(dropdown);
    return dropdown;
}

static void open_dropdown(wui_tk_yasl_window *window, wui_tk_widget *dropdown)
{
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(window));
    wui_tk_widget *button = (wui_tk_widget *)wui_tk_debug_find(dropdown, "button");
    assert(button);
    wui_tk_surface_focus(wui_tk_yasl_ui_surface(window), button);
    key(window, WUI_TK_UI_KEY_ENTER, 0);
    assert(wui_tk_surface_has_modal(wui_tk_yasl_ui_surface(window)));
}

static void choose(wui_tk_yasl_window *window, wui_tk_widget *dropdown, const char *query)
{
    open_dropdown(window, dropdown);
    wui_tk_ui_event text = wui_tk_ui_event_text(query, strlen(query), 0);
    assert(wui_tk_surface_dispatch(wui_tk_yasl_ui_surface(window), &text));
    key(window, WUI_TK_UI_KEY_ENTER, 0);
    assert(!wui_tk_surface_has_modal(wui_tk_yasl_ui_surface(window)));
}

static void edit(wui_tk_yasl_window *window, const char *selector, const char *value)
{
    wui_tk_surface_focus(wui_tk_yasl_ui_surface(window), find(window, selector));
    wui_tk_ui_event select = wui_tk_ui_event_key((wui_tk_key_event){
        .key = WUI_TK_UI_KEY_CHAR, .text = 'a', .mods = WUI_TK_UI_MOD_CTRL,
        .edit_command = wui_tk_edit_command_for_key(
            WUI_TK_UI_KEY_CHAR, 'a', WUI_TK_UI_MOD_CTRL,
            WUI_TK_EDIT_BINDINGS_DEFAULT),
    }, 0);
    assert(wui_tk_surface_dispatch(wui_tk_yasl_ui_surface(window), &select));
    wui_tk_ui_event text = wui_tk_ui_event_text(value, strlen(value), 0);
    assert(wui_tk_surface_dispatch(wui_tk_yasl_ui_surface(window), &text));
}

static bool painted(wui_tk_yasl_window *window, const char *text)
{
    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(wui_tk_yasl_ui_surface(window), &scene) == WUI_TK_OK);
    bool found = false;
    for (uint32_t i = 0; i < scene.op_count; i++) {
        const wui_tk_scene_op *op = &scene.ops[i];
        wui_tk_str txt = wui_tk_scene_op_text(&scene, op);
        /* Retained widgets draw proportional text runs when the window
         * surface has a font session, and cell-grid text without one. */
        bool is_text = op->kind == WUI_TK_OP_GRID_TEXT || op->kind == WUI_TK_OP_TEXT_RUN;
        if (is_text && txt.len == strlen(text) && !memcmp(txt.data, text, strlen(text)))
            found = true;
    }
    wui_tk_debug_view view = {
        .root = wui_tk_yasl_ui_root(window),
        .surface = wui_tk_yasl_ui_surface(window),
        .scene = &scene,
    };
    assert(wui_tk_debug_lint_scene(&view, NULL, 0) == 0);
    wui_tk_scene_destroy(&scene);
    return found;
}

static void snapshot(struct app *app, wui_tk_yasl_window *window, const char *name)
{
    const char *dir = getenv("WSAP_UI_SNAPSHOT_DIR");
    if (!dir)
        return;
    char path[1024];
    int n = snprintf(path, sizeof(path), "%s/%s.png", dir, name);
    assert(n > 0 && (size_t)n < sizeof(path));
    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(wui_tk_yasl_ui_surface(window), &scene) == WUI_TK_OK);
    wui_tk_debug_view view = {
        .root = wui_tk_yasl_ui_root(window),
        .surface = wui_tk_yasl_ui_surface(window),
        .scene = &scene,
    };
    assert(wui_tk_debug_lint_scene(&view, NULL, 0) == 0);
    wui_tk_vec2i size = wui_tk_surface_viewport(wui_tk_yasl_ui_surface(window));
    size_t count = (size_t)size.x * (size_t)size.y;
    uint32_t *pixels = malloc(count * sizeof(*pixels));
    assert(pixels);
    uint32_t background = app->palette.bg;
    for (size_t i = 0; i < count; i++)
        pixels[i] = background;
    assert(wui_tk_scene_is_valid(&scene));
    wui_tk_grid_font paint_font = {0};
    wui_tk_render_scene_cpu_clipped(
        &scene, app->fonts, &paint_font, pixels, size.x, size.y, size.x,
        wui_tk_rect2i_make(0, 0, 0, 0));
    assert(wui_tk_png_write_xrgb(path, pixels, size, size.x));
    free(pixels);
    wui_tk_scene_destroy(&scene);
}

/* A row explains itself. Only color rows talk about the palette. */
static void row_help_text_test(wui_tk_yasl_window *window)
{
    const wui_tk_label *bell = (const wui_tk_label *)find(window,
                                                          "@help-visual-bell");
    const wui_tk_label *contrast = (const wui_tk_label *)find(window,
                                                              "@help-high-contrast");
    const wui_tk_label *color = (const wui_tk_label *)find(window,
                                                           "@help-color0");
    assert(!strcmp(wui_tk_label_text(bell),
                   "Flash the screen when the terminal bell rings."));
    assert(!strcmp(wui_tk_label_text(contrast),
                   "Use the high-contrast palette and controls."));
    assert(strstr(wui_tk_label_text(color), "ANSI palette"));
}

static void editor_resize_test(wui_tk_yasl_window *window)
{
    wui_tk_widget *input = find(window, "#font");
    int width = input->bounds.width;
    wui_tk_surface_resize(wui_tk_yasl_ui_surface(window), (wui_tk_vec2i){ .x = 720, .y = 740 });
    assert(painted(window, "Font family"));
    assert(input->bounds.width > 0 && input->bounds.width < width);
    assert(input->bounds.x >= 0 && input->bounds.x + input->bounds.width <= 720);
    wui_tk_surface_resize(wui_tk_yasl_ui_surface(window), (wui_tk_vec2i){ .x = 1400, .y = 740 });
    assert(painted(window, "Font family"));
    assert(input->bounds.width > width);
    wui_tk_surface_resize(wui_tk_yasl_ui_surface(window), (wui_tk_vec2i){ .x = 980, .y = 740 });
    assert(painted(window, "Font family"));

    /* A narrow window keeps the layout clean. Text wraps and the editor
     * stays inside the viewport. */
    wui_tk_surface_resize(wui_tk_yasl_ui_surface(window), (wui_tk_vec2i){ .x = 360, .y = 740 });
    assert(painted(window, "Settings"));
    assert(input->bounds.width > 0);
    assert(input->bounds.x >= 0 &&
           input->bounds.x + input->bounds.width <= 360);
    wui_tk_surface_resize(wui_tk_yasl_ui_surface(window), (wui_tk_vec2i){ .x = 980, .y = 740 });
    assert(painted(window, "Font family"));
}

int main(void)
{
    char path[] = "/tmp/wsap-settings-test-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    FILE *file = fdopen(fd, "w");
    assert(file);
    int written = fputs("# Keep this note.\nfont-size = 10\nunknown-key = keep\n", file);
    int closed = fclose(file);
    assert(written >= 0 && closed == 0);
    struct test_app app;
    test_app_init(&app, NULL, (wui_tk_vec2i){0});
    app.app->config_path = strdup(path);
    assert(app.app->config_path);
    wui_tk_yasl_window *window = open_settings(app.app);
    assert(window);
    assert(open_settings(app.app) == window);
    wui_tk_surface_resize(wui_tk_yasl_ui_surface(window), (wui_tk_vec2i){ .x = 980, .y = 740 });
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(window));
    assert(painted(window, "Settings"));
    row_help_text_test(window);
    editor_resize_test(window);
    snapshot(app.app, window, "settings");

    edit(window, "#settings-search", "font size");
    assert(painted(window, "Font size"));
    assert(!painted(window, "Foreground"));
    edit(window, "#font-size", "invalid");
    assert(painted(window, "Fix 1 invalid value."));
    assert(app.app->config.window.font_size == 10);
    edit(window, "#font-size", "14");
    click(window, "#settings-save");
    assert(app.app->config.window.font_size == 14);
    file = fopen(path, "r");
    assert(file);
    char contents[512] = {0};
    assert(fread(contents, 1, sizeof(contents) - 1, file) > 0);
    fclose(file);
    assert(strstr(contents, "# Keep this note.\n"));
    assert(strstr(contents, "font-size = 14\n"));
    assert(strstr(contents, "unknown-key = keep\n"));

    free((char *)app.app->config_path);
    app.app->config_path = strdup("/tmp");
    edit(window, "#font-size", "16");
    click(window, "#settings-save");
    assert(app.app->config.window.font_size == 14);
    assert(painted(window, "Save failed: Invalid argument"));
    free((char *)app.app->config_path);
    app.app->config_path = strdup(path);
    edit(window, "#font-size", "14");

    edit(window, "#settings-search", "cursor shape");
    wui_tk_widget *dropdown = find(window, "#cursor-style");
    wui_tk_surface_focus(wui_tk_yasl_ui_surface(window), dropdown->first_child);
    key(window, WUI_TK_UI_KEY_ENTER, 0);
    assert(wui_tk_surface_has_modal(wui_tk_yasl_ui_surface(window)));
    snapshot(app.app, window, "dropdown");
    wui_tk_ui_event text = wui_tk_ui_event_text("underline", 9, 0);
    assert(wui_tk_surface_dispatch(wui_tk_yasl_ui_surface(window), &text));
    key(window, WUI_TK_UI_KEY_ENTER, 0);
    assert(!wui_tk_surface_has_modal(wui_tk_yasl_ui_surface(window)));
    assert(painted(window, "underline  v"));
    click(window, "#settings-save");
    assert(app.app->config.terminal.cursor_style == WSAP_VTCORE_CURSOR_UNDERLINE);

    edit(window, "#settings-search", "cursor shape");
    wui_tk_surface_focus(wui_tk_yasl_ui_surface(window), find(window, "#cursor-style")->first_child);
    key(window, WUI_TK_UI_KEY_ENTER, 0);
    assert(wui_tk_surface_has_modal(wui_tk_yasl_ui_surface(window)));
    key(window, WUI_TK_UI_KEY_ESCAPE, 0);
    assert(!wui_tk_surface_has_modal(wui_tk_yasl_ui_surface(window)));
    assert(!wui_tk_yasl_window_closed(window));

    edit(window, "#settings-search", "no such option");
    assert(painted(window, "No matching settings. Try another search."));
    click(window, "#settings-reset");
    assert(app.app->config.window.font_size == 14);
    click(window, "#settings-cancel");
    wui_tk_yasl_host_reap(&app.app->host);
    assert(app.app->host.count == 0);
    window = open_settings(app.app);
    assert(window);
    wui_tk_surface_resize(wui_tk_yasl_ui_surface(window), (wui_tk_vec2i){ .x = 720, .y = 520 });
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(window));
    edit(window, "#settings-search", "font size");
    assert(painted(window, "14"));
    snapshot(app.app, window, "settings-small");
    wui_tk_input_event focus_search = { .kind = WUI_TK_INPUT_KIND_KEY,
        .key = { .action = WUI_TK_INPUT_PRESS, .codepoint = 'f', .mods = WUI_TK_INPUT_MOD_CTRL } };
    wui_tk_yasl_ui_test_route(window, &focus_search);
    assert(wui_tk_surface_focused(wui_tk_yasl_ui_surface(window)) == find(window, "#settings-search"));
    wui_tk_input_event escape = { .kind = WUI_TK_INPUT_KIND_KEY,
        .key = { .action = WUI_TK_INPUT_PRESS, .key = WUI_TK_INPUT_KEY_ESCAPE } };
    wui_tk_yasl_ui_test_route(window, &escape);
    assert(wui_tk_yasl_window_closed(window));

    wui_tk_yasl_host_reap(&app.app->host);
    window = open_settings(app.app);
    assert(window);
    wui_tk_surface_resize(wui_tk_yasl_ui_surface(window), (wui_tk_vec2i){ .x = 980, .y = 740 });
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(window));
    edit(window, "#settings-search", "font size");
    edit(window, "#font-size", "18");
    assert(painted(window, "1 unsaved change."));
    struct app_config draft = {0};
    assert(wui_tk_options_copy(&app_config_spec, &draft, &app.app->config));
    assert(wui_tk_options_set(&app_config_spec, &draft, "font-size", "16"));
    assert(wui_tk_options_set(&app_config_spec, &draft, "scrollback", "2500"));
    assert(app_apply_config(app.app, &draft));
    wui_tk_options_destroy(&app_config_spec, &draft);
    assert(painted(window, "18"));
    assert(painted(window, "1 unsaved change."));
    edit(window, "#settings-search", "history");
    assert(painted(window, "2500"));
    click(window, "#settings-save");
    assert(app.app->config.window.font_size == 18);
    assert(app.app->config.terminal.scrollback == 2500);
    assert(painted(window, "Saved."));
    assert(wui_tk_button_is_disabled((wui_tk_button *)find(window, "#settings-save")));
    click(window, "#settings-cancel");
    wui_tk_yasl_host_reap(&app.app->host);
    assert(app.app->host.count == 0);

    window = open_settings(app.app);
    assert(window);
    wui_tk_surface_resize(wui_tk_yasl_ui_surface(window), (wui_tk_vec2i){ .x = 980, .y = 740 });
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(window));

    /* The font list keeps its fixed entries next to the installed families. */
    edit(window, "#settings-search", "font family");
    open_dropdown(window, row_dropdown(window, "#row-font"));
    assert(painted(window, "Default font"));
    assert(painted(window, "System monospace"));
    key(window, WUI_TK_UI_KEY_ESCAPE, 0);
    assert(!wui_tk_surface_has_modal(wui_tk_yasl_ui_surface(window)));

    /* The locale list starts with a heading that names the system default. */
    char default_locale[128], locale_heading[160];
    wui_tk_platform_locale_default(default_locale, sizeof(default_locale));
    snprintf(locale_heading, sizeof(locale_heading), "Default (%s)", default_locale);
    edit(window, "#settings-search", "locale");
    open_dropdown(window, row_dropdown(window, "#row-locale"));
    assert(painted(window, locale_heading));
    key(window, WUI_TK_UI_KEY_ESCAPE, 0);

    /* Antialiasing mono drops the hinting steps that it cannot use. */
    edit(window, "#settings-search", "antialiasing");
    choose(window, find(window, "#antialias"), "mono");
    edit(window, "#settings-search", "hinting");
    open_dropdown(window, find(window, "#hinting"));
    assert(painted(window, "none"));
#if defined(__APPLE__) && !defined(WSAP_USE_FREETYPE)
    assert(!painted(window, "slight"));
#else
    assert(painted(window, "full"));
    assert(!painted(window, "slight"));
#endif
    key(window, WUI_TK_UI_KEY_ESCAPE, 0);
    click(window, "#settings-cancel");
    wui_tk_yasl_host_reap(&app.app->host);
    assert(app.app->host.count == 0);

    window = open_settings(app.app);
    assert(window);
    wui_tk_input_event close_tab = { .kind = WUI_TK_INPUT_KIND_SHORTCUT,
        .shortcut = { .action = WUI_TK_COMMAND_CLOSE_TAB } };
    wui_tk_yasl_ui_test_route(window, &close_tab);
    assert(wui_tk_yasl_window_closed(window));
    test_app_fini(&app);
    unlink(path);
    puts("PASS: settings window search, dropdowns, validation, save, reset, and cancel");
    return 0;
}
