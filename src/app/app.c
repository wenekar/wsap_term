#define _GNU_SOURCE

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "app/app.h"
#include "app/config/settings.h"
#include "app/menubar.h"
#include "app/style.h"
#include "app/thumbnail.h"
#include "session/latency_probe.h"
#include "runtime/runtime.h"
#include "yasl/yasl.h"
#include <wui_tk/color.h>
#include <wui_tk/damage.h>
#include <wui_tk/font.h>
#include <wui_tk/geom.h>
#include <wui_tk/grid.h>
#include <wui_tk/host_yasl.h>
#include <wui_tk/host_yasl_inspector.h>
#include <wui_tk/look.h>
#include <wui_tk/platform.h>
#include <wui_tk/render.h>
#include <wui_tk/scene.h>
#include <wui_tk/str.h>
#include <wui_tk/view.h>
#include "terminal/render/term_frame.h"
#include "session/session.h"
#include "app/tabs/tabs.h"
#include "app/tabs/terminal_content.h"
#include "terminal/terminal.h"
#include "terminal/render/term_render.h"
#include "app/identity.h"

const char *app_name(void)
{
    const wui_tk_app_identity *identity = wui_tk_app_identity_current();
    return identity ? identity->id : "";
}

static void app_stop(struct app *a);
static int run_loop(struct app *a);

static bool cursor_pixels_fit(struct app *a, size_t need_px)
{
    if (need_px <= a->cursor_px_cap)
        return true;
    uint32_t *next = realloc(a->cursor_px, need_px * sizeof(*next));
    if (!next)
        return false;
    a->cursor_px = next;
    a->cursor_px_cap = need_px;
    return true;
}

static void update_cursor_overlay(struct app *a, wui_tk_yasl_window *w,
                                  struct terminal *content,
                                  const struct terminal_frame_source *source,
                                  const wui_tk_yasl_ui_frame *ui,
                                  wui_tk_vec2i canvas_size, uint64_t now_ms,
                                  struct terminal_frame *grid)
{
    struct terminal_cursor_overlay co = {0};
    bool ok = !ui->gpu_off && !ui->suspended && content &&
              wui_tk_yasl_window_cursor_overlay_supported(w) &&
              terminal_cursor_overlay_prepare(content, source, canvas_size, now_ms, &co) &&
              !wui_tk_scene_intersects_rect(ui->scene, co.rect);
    if (!ok) {
        wui_tk_yasl_window_set_cursor_overlay(w, &(wui_tk_yasl_cursor_overlay){ .active = false });
        terminal_frame_init(grid, source->snapshot, source->cursor_visible);
        return;
    }

    const uint32_t *pixels = NULL;
    struct terminal_frame cursor_grid = {0};
    if (!co.solid_only) {
        wui_tk_vec2i want_size = wui_tk_rect2i_size(co.rect);
        if (co.cell_key != 0 && co.cell_key == a->cursor_px_key &&
            wui_tk_vec2i_eq(want_size, a->cursor_px_size) && a->cursor_px) {
            pixels = a->cursor_px;
        } else {
            size_t need = (size_t)want_size.x * (size_t)want_size.y;
            int bw = 0, bh = 0;
            terminal_frame_init(&cursor_grid, source->snapshot, true);
            if (!cursor_pixels_fit(a, need) ||
                !render_cursor_cell(a->renderer, source->font, &cursor_grid,
                                    co.span_begin, co.span_cols,
                                    a->cursor_px, a->cursor_px_cap, &bw, &bh) ||
                bw != want_size.x || bh != want_size.y) {
                a->cursor_px_key = 0;
                a->cursor_px_size = (wui_tk_vec2i){0};
                wui_tk_yasl_window_set_cursor_overlay(w, &(wui_tk_yasl_cursor_overlay){ .active = false });
                terminal_frame_init(grid, source->snapshot, source->cursor_visible);
                return;
            }
            a->cursor_px_key = co.cell_key;
            a->cursor_px_size = want_size;
            pixels = a->cursor_px;
        }
    }

    if (wui_tk_yasl_window_set_cursor_overlay(w, &(wui_tk_yasl_cursor_overlay){
            .active = true,
            .visible = co.visible,
            .rect = co.rect,
            .color = co.color,
            .pixels = pixels,
            .key = co.cell_key,
        })) {
        terminal_frame_init(grid, source->snapshot, false);
        return;
    }

    terminal_frame_init(grid, source->snapshot, source->cursor_visible);
}

static void app_compose_frame(wui_tk_yasl_window *w, wui_tk_yasl_frame *frame,
                              void *ud)
{
    struct app *a = ud;
    uint64_t now_ms = wui_tk_yasl_window_frame_time_ms(w);
    bool main = frame->surface == wui_tk_yasl_window_surface(w);
    struct terminal *content = NULL;
    wui_tk_rect2i content_bounds = {0};
    if (main) {
        wsap_latency_probe_stage(WSAP_LATENCY_STAGE_RENDER_START);
        /* The service step of the host pass already applied the tab model,
         * with the time of this frame. The UI layout comes first, then the
         * content geometry, and only then the snapshot. Nothing in a frame
         * closes a window or changes the tab model. */
        /* Settle pending stylesheet or root invalidations before taking UI
         * frame requests so initial styling does not schedule a second pass. */
        wui_tk_yasl_ui_prepare_frame(w, now_ms);
        wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));
        content = app_tabs_active(w);
        if (content) {
            terminal_commit_geometry(content);
            terminal_prepare(content, now_ms);
            content_bounds = terminal_input_widget(content)->bounds;
        }
    }

    wui_tk_yasl_ui_frame ui = {0};
    if (!wui_tk_yasl_ui_build_frame(w, frame->surface, now_ms, &ui))
        ui.repaint = true;
    /* Scene preparation can finish a deferred layout pass. Apply the new
     * content rectangle in this frame, so the snapshot matches the scene. */
    if (content) {
        wui_tk_rect2i settled = terminal_input_widget(content)->bounds;
        if (!wui_tk_rect2i_eq(content_bounds, settled)) {
            terminal_commit_geometry(content);
            terminal_prepare(content, now_ms);
            if (!wui_tk_yasl_ui_build_frame(w, frame->surface, now_ms, &ui))
                ui.repaint = true;
        }
    }

    struct render_frame render = {
        .base = ui.background,
        .ui_font = ui.font,
        .cpu_only = ui.gpu_off,
    };
    struct terminal_frame grid;
    if (ui.suspended) {
        render.cpu_only = true;
        if (main)
            wui_tk_yasl_window_set_cursor_overlay(w, &(wui_tk_yasl_cursor_overlay){ .active = false });
    } else {
        render.ui = ui.scene;
        render.ui_damage = main ? &ui.damage : NULL;
        render.repaint = ui.repaint;
        struct terminal_frame_source source = {0};
        if (content && terminal_frame_source(content, now_ms, &source)) {
            /* The terminal theme has no selection colors, so the zero values
             * from terminal_frame_init select the built-in ones. */
            update_cursor_overlay(a, w, content, &source, &ui,
                                  frame->target.size,
                                  now_ms, &grid);
            grid.blink_on = source.text_blink_on;
            render.graphics = source.graphics.above_text;
            render.behind_text = source.graphics.behind_text;
            render.behind_cells = source.graphics.behind_cells;
            render.grid = (struct render_grid){
                .frame = &grid,
                .font = source.font,
                .rect = source.rect,
            };
        } else if (main) {
            wui_tk_yasl_window_set_cursor_overlay(w, &(wui_tk_yasl_cursor_overlay){ .active = false });
        }
    }
    wui_tk_grid_result result = render_draw(a->renderer, &frame->target, &render);
    if (result.presented && !render.cpu_only)
        app_runtime_note_gpu_draw(a->runtime, now_ms);
    if (wui_tk_yasl_window_present(w, frame, &result.damage, result.presented) && main)
        wsap_latency_probe_complete();
    wui_tk_yasl_ui_frame_done(w, frame, now_ms);

    if (main)
        app_runtime_note_first_frame(a->runtime);
}

bool app_thumbnail_capture(void *ud, void **state, wui_tk_grid_font font,
                           struct wsap_vtcore *term, int width, wui_tk_image_ref *image)
{
    struct app *a = ud;
    return app_runtime_thumbnail_capture(a ? a->runtime : NULL, state, font,
                                         term, width, image);
}

void app_thumbnail_release(void *state)
{
    app_runtime_thumbnail_release(state);
}

static void style_window(struct app *a, wui_tk_yasl_window *w)
{
    if (app_tabs_is(w))
        app_tabs_set_theme(w, &a->palette);
    wui_tk_yasl_ui_set_style(w, app_style_sheet(), wui_tk_look_sheet(&a->look),
                             a->palette.bg);
}

/* The `ansi` keys of a theme data block. The theme module is generic and
   does not know them. */
static const char *const ansi_keys[] = {
    "foreground", "background",
    "color0", "color1", "color2", "color3", "color4", "color5", "color6",
    "color7", "color8", "color9", "color10", "color11", "color12", "color13",
    "color14", "color15",
};

static void refresh_palette(struct app *a)
{
    struct wsap_vtcore_theme palette = a->config.palette;
    for (size_t i = 0; i < sizeof(ansi_keys) / sizeof(ansi_keys[0]); i++) {
        const char *value = wui_tk_look_theme_value(&a->look, "ansi", ansi_keys[i]);
        if (value && !wsap_vtcore_theme_set_key(&palette, ansi_keys[i], value))
            fprintf(stderr, "[%s] theme: bad 'ansi' value for %s: %s\n",
                    app_name(), ansi_keys[i], value);
    }
    a->palette = palette;
}

static void look_changed(void *ud)
{
    struct app *a = ud;
    refresh_palette(a);
    for (int i = 0; i < a->host.count; i++)
        style_window(a, a->host.windows[i]);
}

static int picker_count(void *ud)
{
    return (int)wui_tk_look_theme_count(ud);
}

static const char *picker_label(void *ud, int index)
{
    wui_tk_look_theme theme = {0};
    if (index < 0 || !wui_tk_look_theme_at(ud, (size_t)index, &theme))
        return "";
    return theme.label.data ? theme.label.data : "";
}

static bool picker_selected(void *ud, int index)
{
    return index >= 0 && wui_tk_look_is_committed(ud, (size_t)index);
}

static int picker_previewed(void *ud)
{
    return wui_tk_look_previewed(ud);
}

static bool picker_preview(void *ud, int index)
{
    return index >= 0 && wui_tk_look_preview(ud, (size_t)index);
}

static void picker_commit(void *ud)
{
    wui_tk_look_commit(ud);
}

static void picker_cancel(void *ud)
{
    wui_tk_look_cancel(ud);
}

static int picker_rescan(void *ud)
{
    return (int)wui_tk_look_rescan(ud);
}

static struct terminal_theme_picker app_theme_picker(struct app *a)
{
    return (struct terminal_theme_picker){
        .count = picker_count,
        .label = picker_label,
        .selected = picker_selected,
        .previewed = picker_previewed,
        .preview = picker_preview,
        .commit = picker_commit,
        .cancel = picker_cancel,
        .rescan = picker_rescan,
        .ud = &a->look,
    };
}

static wui_tk_yasl_window *open_window(void *ud, app_tab_id tab, const char *cwd,
                                       wui_tk_vec2i size)
{
    return app_open_terminal(ud, tab, cwd, size);
}

static bool app_wants_cpu(const struct app *a)
{
    if (a->config.lightweight || a->config.renderer == APP_RENDERER_CPU)
        return true;
    const char *env_gpu = getenv("WSAP_RENDER_GPU");
    if (env_gpu && (!strcmp(env_gpu, "0") || !strcasecmp(env_gpu, "off")))
        return true;
    const char *env_rend = getenv("WSAP_RENDERER");
    if (env_rend && (!strcasecmp(env_rend, "cpu") || !strcasecmp(env_rend, "shm")))
        return true;
    return false;
}

static void *app_acquire_device(void *ud)
{
    struct app *a = ud;
    if (app_wants_cpu(a))
        return NULL;
    if (!wui_tk_renderer_native_gpu_device(a->renderer, &a->gpu_handles))
        return NULL;
    return &a->gpu_handles;
}

static void app_drop_unused_gpu(struct app *a, const wui_tk_yasl_window *w)
{
    if (!w || wui_tk_yasl_window_has_gpu(w))
        return;
    for (int i = 0; i < a->host.count; i++)
        if (wui_tk_yasl_window_has_gpu(a->host.windows[i]))
            return;
    wui_tk_renderer_drop_gpu(a->renderer);
}

/* Creates the terminal content of a new tab. The tab model owns the terminal,
 * and the terminal keeps the adapter state. */
static void *app_create_terminal_content(void *ud, wui_tk_yasl_window *window,
                                         const char *cwd,
                                         wui_tk_vec2i content_size,
                                         int font_size)
{
    struct app *a = ud;
    return app_terminal_content_create(window, &a->tabs, cwd, content_size,
        font_size, &(struct app_terminal_content_spec){
            .config = &a->config.terminal,
            .theme = &a->palette,
            .theme_picker = app_theme_picker(a),
            .preview_capture = app_thumbnail_capture,
            .preview_ud = a,
        });
}

wui_tk_yasl_window *app_open_terminal(struct app *a, app_tab_id tab,
                                      const char *cwd, wui_tk_vec2i size)
{
    bool cpu_mode = app_wants_cpu(a);
    /* The tab bar and the title share the system title bar band where the
     * platform has an overlay title bar. */
    wui_tk_yasl_window *w = wui_tk_yasl_window_open(&a->host, &(wui_tk_yasl_open_spec){
        .size = size,
        .acquire_device = cpu_mode ? NULL : app_acquire_device, .device_ud = a,
        .compose = app_compose_frame, .compose_ud = a,
        .titlebar_overlay = true,
    });
    if (!w)
        return NULL;
    app_drop_unused_gpu(a, w);
    if (!app_tabs_mount(w, &(struct app_tabs_spec){
            .cwd = cwd,
            .model = &a->tabs, .tab = tab,
            .theme = &a->palette,
            .create_content = app_create_terminal_content, .create_ud = a,
            .content_ops = &app_terminal_content_ops,
            .preview_release = app_thumbnail_release,
            .scene_paint = app_runtime_paint_scene, .scene_paint_ud = a->runtime,
            .open_window = open_window, .ud = a })) {
        wui_tk_yasl_window_close(w);
        return NULL;
    }
    style_window(a, w);
    return w;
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

void app_open_settings(struct app *a)
{
    wui_tk_yasl_window *w = settings_find(&a->host);
    if (w) {
#ifdef __APPLE__
        app_menubar_raise(w);
#endif
        wui_tk_yasl_window_redraw(w);
        return;
    }
    bool cpu_mode = app_wants_cpu(a);
    w = wui_tk_yasl_window_open(&a->host, &(wui_tk_yasl_open_spec){
        .title = "Settings", .size = { .x = 980, .y = 740 },
        .windowed = true,
        .acquire_device = cpu_mode ? NULL : app_acquire_device, .device_ud = a,
        .compose = app_compose_frame, .compose_ud = a,
    });
    app_drop_unused_gpu(a, w);
    if (w && !settings_mount(w, &(struct settings_host){
            .config = &a->config, .config_path = a->config_path,
            .look = &a->look, .apply = settings_apply, .save = settings_save,
            .ud = a,
        })) {
        wui_tk_yasl_window_close(w);
    } else if (w) {
        style_window(a, w);
    }
}

static bool host_command(void *ud, wui_tk_yasl_window *w, wui_tk_command_id action)
{
    (void)w;
    switch (action) {
    case WUI_TK_COMMAND_SETTINGS:
        app_open_settings(ud);
        return true;
    default:
        return false;
    }
}

static void host_empty(void *ud, wui_tk_yasl_window *last)
{
    struct app *a = ud;
    app_stats_report_final(&a->stats, last);
#ifndef __APPLE__
    yasl_loop_quit(a->loop);
#endif
}

static void host_quit(void *ud)
{
    app_stop(ud);
}

/* The tab model changes here, outside every frame and every content
 * callback. Retirement opens and closes no window, so a modal step runs it
 * too. */
static void host_service(void *ud, uint64_t now_ms, bool modal)
{
    (void)modal;
    struct app *a = ud;
    app_tabs_service(&a->tabs, now_ms);
}

static bool host_wake_window(void *ud, wui_tk_yasl_window *w, uint64_t now_ms)
{
    (void)ud;
    if (!wui_tk_yasl_window_cursor_overlay_active(w) || wui_tk_yasl_window_has_popup(w) ||
        wui_tk_surface_has_modal(wui_tk_yasl_ui_surface(w)))
        return false;
    struct terminal *content = app_tabs_active(w);
    bool visible = false;
    uint64_t next_ms = 0;
    if (!terminal_cursor_blink_only(content, now_ms, &visible, &next_ms))
        return false;
    if (!wui_tk_yasl_window_cursor_overlay_visible(w, visible))
        return false;
    wui_tk_yasl_window_wake_at(w, next_ms);
    return true;
}

static void host_reopen(void *ud)
{
    struct app *a = ud;
    if (!a->host.count)
        app_open_terminal(a, 0, NULL, (wui_tk_vec2i){0});
}

static bool host_option_set(void *ud, const char *key, const char *value)
{
    struct app *a = ud;
    struct app_config draft = {0};
    if (!wui_tk_options_copy(&app_config_spec, &draft, &a->config))
        return false;
    bool ok = wui_tk_options_set(&app_config_spec, &draft, key, value) && app_apply_config(a, &draft);
    wui_tk_options_destroy(&app_config_spec, &draft);
    return ok;
}

static bool same_look(const struct app_config *a, const struct app_config *b)
{
    const char *ta = a->theme ? a->theme : "", *tb = b->theme ? b->theme : "";
    return !strcmp(ta, tb) && !memcmp(&a->palette, &b->palette, sizeof(a->palette));
}

bool app_apply_config(struct app *a, const struct app_config *draft)
{
    struct app_config next = {0};
    if (!wui_tk_options_copy(&app_config_spec, &next, draft))
        return false;
    bool new_look = !same_look(&a->config, &next);
    struct app_config previous = a->config;
    wui_tk_font_settings pf = app_config_font_settings(&previous);
    wui_tk_font_settings nf = app_config_font_settings(&next);
    if (wui_tk_font_set_settings(a->fonts, &nf) != WUI_TK_OK) {
        wui_tk_options_destroy(&app_config_spec, &next);
        return false;
    }
    a->config = next;
    if (!new_look) {
        look_changed(a);
    } else if (wui_tk_look_apply_name(&a->look, wui_tk_cstr(a->config.theme)) != WUI_TK_OK) {
        /* The settings own copies of the family strings, so the rollback
         * reads the previous config while it is still alive. */
        if (wui_tk_font_set_settings(a->fonts, &pf) != WUI_TK_OK)
            fprintf(stderr, "[%s] the font settings did not roll back\n", app_name());
        a->config = previous;
        wui_tk_options_destroy(&app_config_spec, &next);
        return false;
    }
    wui_tk_options_destroy(&app_config_spec, &previous);
    return true;
}

bool app_save_config(struct app *a, const struct app_config *draft,
                     const char *const *keys, size_t count)
{
    return wui_tk_options_save(&app_config_spec, draft, a->config_path, keys, count);
}

static void on_signal(void *ud, int signo)
{
    struct app *a = ud;
    if (signo == SIGCHLD) {
        session_reap_exited();
    } else if (signo == SIGUSR1) {
        /* input.conf is a separate file, so it reloads even when the app
         * config reload fails. */
        wui_tk_yasl_host_reload_input(&a->host);
        struct app_config reloaded = {0};
        char *path = NULL;
        if (wui_tk_options_load(&app_config_spec, &reloaded, a->argc, a->argv, &path) != 0 ||
            !app_apply_config(a, &reloaded))
            fprintf(stderr, "[%s] the config did not reload\n", app_name());
        free(path);
        wui_tk_options_destroy(&app_config_spec, &reloaded);
    } else {
        fprintf(stderr, "[%s] signal %u, exiting\n", app_name(), (unsigned)signo);
        app_stop(a);
    }
}

bool app_watch_signals(struct app *a)
{
    static const int watched[] = { SIGINT, SIGTERM, SIGCHLD, SIGUSR1 };
    return yasl_loop_watch_signals(a->loop, watched,
                                   (int)(sizeof(watched) / sizeof(watched[0])),
                                   on_signal, a) == 0;
}

static void free_args(char **args)
{
    for (char **p = args; p && *p; p++)
        free(*p);
    free(args);
}

static char **copy_args(int argc, char **argv)
{
    char **copy = calloc((size_t)argc + 1, sizeof(*copy));
    for (int i = 0; copy && i < argc; i++) {
        if (!(copy[i] = strdup(argv[i]))) {
            free_args(copy);
            return NULL;
        }
    }
    return copy;
}

static void app_free(struct app *a)
{
    app_runtime_destroy(a->runtime);
    a->runtime = NULL;
    if (a->renderer) {
        wui_tk_renderer_destroy(a->renderer);
        a->renderer = NULL;
    }
    if (a->render_started) {
        wui_tk_shadow_release_thread_cache();
        wui_tk_grid_thread_scratch_release();
        a->render_started = false;
    }
    /* Ends the font session after the renderer and host are gone. NULL is a
     * no-op, so a startup that fails before session creation is safe. */
    wui_tk_font_done_session(a->fonts);
    a->fonts = NULL;
    if (a->look.impl) {
        wui_tk_look_set_listener(&a->look, NULL, NULL);
        wui_tk_look_destroy(&a->look);
    }
    if (a->loop)
        yasl_loop_destroy(a->loop);
    free(a->cursor_px);
    free(a->config_path);
    wui_tk_options_destroy(&app_config_spec, &a->config);
    free_args(a->argv);
    free(a);
}

static struct app *app_new(int argc, char **argv, bool gpu_first, int *status)
{
    struct app *a = calloc(1, sizeof(*a));
    if (!a) {
        *status = 1;
        return NULL;
    }
    int parsed = wui_tk_options_load(&app_config_spec, &a->config, argc, argv, &a->config_path);
    if (parsed) {
        *status = parsed == 1 ? 0 : parsed;
        app_free(a);
        return NULL;
    }
    a->argc = argc;
    a->argv = copy_args(argc, argv);
    if (!a->argv) {
        *status = 1;
        app_free(a);
        return NULL;
    }
    /* Allocate the lightweight session container before creating the renderer
     * (no Fontconfig or FreeType loads until first attach/query), so a GPU
     * device still starts while the process holds little else. */
    if (wui_tk_font_new_session(&a->fonts) != WUI_TK_OK) {
        fprintf(stderr, "wsap_term: cannot create the font session\n");
        *status = 1;
        app_free(a);
        return NULL;
    }
    bool cpu_mode = app_wants_cpu(a);
    wui_tk_renderer_desc ro = {
        .disable_gpu = cpu_mode,
        .fonts = a->fonts,
    };
    if (a->config.lightweight) {
        ro.cache_bytes = (ptrdiff_t)1 << 20;
        ro.cpu_threads = 1;
        if (a->config.terminal.scrollback == WSAP_VTCORE_SCROLLBACK_DEFAULT)
            a->config.terminal.scrollback = 2000;
    }
    a->renderer = wui_tk_renderer_create(&ro);
    if (!a->renderer) {
        fprintf(stderr, "wsap_term: cannot create the renderer\n");
        *status = 1;
        app_free(a);
        return NULL;
    }
    /* A failed start is not an error: the first window then gets a CPU
     * surface, as it does when wui_tk_renderer_native_gpu_device() fails. */
    if (gpu_first)
        wui_tk_renderer_start_gpu(a->renderer);
#ifdef WSAP_DEV_FONTS_DIR
    if (wui_tk_font_attach_dir(a->fonts, WSAP_DEV_FONTS_DIR) != WUI_TK_OK)
        fprintf(stderr, "[%s] the development fonts did not attach\n", app_name());
#endif
    wui_tk_font_settings fs = app_config_font_settings(&a->config);
    if (wui_tk_font_set_settings(a->fonts, &fs) != WUI_TK_OK) {
        fprintf(stderr, "wsap_term: cannot apply the font settings\n");
        *status = 1;
        app_free(a);
        return NULL;
    }
    wui_tk_srgb_build_luts();
    a->render_started = true;
    a->loop = yasl_loop_create();
    if (!a->loop) {
        perror("loop_create");
        *status = 1;
        app_free(a);
        return NULL;
    }
    a->runtime = app_runtime_create(a->renderer, a->fonts, a->loop);
    if (!a->runtime) {
        *status = 1;
        app_free(a);
        return NULL;
    }
    if (wui_tk_look_init_catalog(&a->look, (wui_tk_str){0}, NULL) != WUI_TK_OK) {
        *status = 1;
        app_free(a);
        return NULL;
    }
    wui_tk_look_set_identity(&a->look, wui_tk_app_identity_current());
#ifdef WSAP_DEV_THEMES_DIR
    wui_tk_look_set_dev_themes_dir(&a->look, wui_tk_cstr(WSAP_DEV_THEMES_DIR));
#endif
    if (a->config.theme) {
        wui_tk_str theme = wui_tk_str_trim(wui_tk_cstr(a->config.theme));
        if (!wui_tk_str_is_empty(theme) &&
            wui_tk_look_apply_name(&a->look, theme) != WUI_TK_OK) {
            fprintf(stderr, "[%s] unknown theme '%.*s'\n", app_name(),
                    (int)theme.len, theme.data ? theme.data : "");
        }
    }
    refresh_palette(a);
    wui_tk_yasl_host_init(&a->host, a->loop, &a->config.window,
                          &(wui_tk_yasl_host_hooks){
                              .empty = host_empty,
                              .quit = host_quit,
                              .reopen = host_reopen,
                              .command = host_command,
                              .service = host_service,
                              .wake = host_wake_window,
                              .ud = a,
                          });
    wui_tk_yasl_host_set_fonts(&a->host, a->fonts);
    wui_tk_look_set_listener(&a->look, look_changed, a);
    /* A quit ends the running shells without a question, so a refusal would
     * cancel a macOS logout and still save nothing. */
    yasl_set_quit_ready(true);
    return a;
}

struct app *app_create(int argc, char **argv, int *status)
{
    return app_new(argc, argv, false, status);
}

struct app *app_create_gpu_first(int argc, char **argv, int *status)
{
    return app_new(argc, argv, true, status);
}

void app_destroy(struct app *a)
{
    if (!a)
        return;
    wui_tk_yasl_debug_set_hooks(NULL);
#ifdef __APPLE__
    app_menubar_remove();
#endif
    app_stop(a);
    wui_tk_yasl_host_reap(&a->host);
    if (a->renderer) {
        wui_tk_renderer_destroy(a->renderer);
        a->renderer = NULL;
    }
    /* The host reaps the windows, and each window gives its tabs back to the
     * model. A destroying host runs no more service steps. The model then
     * destroys what is left, such as the tab of a drag that did not end. */
    wui_tk_yasl_host_destroy(&a->host);
    app_tab_model_fini(&a->tabs);
    yasl_loop_unwatch_signals(a->loop);
    app_free(a);
}

static void probe_on_focus(void *userdata, bool focused)
{
    (void)userdata;
    wsap_latency_probe_set_focus(focused);
}

static void probe_on_fullscreen(void *userdata, bool fullscreen)
{
    (void)userdata;
    wsap_latency_probe_fullscreen(fullscreen);
}

static void probe_on_key_input(void *userdata)
{
    (void)userdata;
    wsap_latency_probe_stage(WSAP_LATENCY_STAGE_KEY_IN);
}

static uint64_t probe_begin_present(void *userdata)
{
    (void)userdata;
    return wsap_latency_probe_frame_target();
}

static void probe_on_presented(void *userdata, const wui_tk_host_presentation *info)
{
    (void)userdata;
    if (!info)
        return;
    wsap_latency_probe_presented(
        info->token,
        info->discarded ? 0u : info->presented_ns,
        info->received_ns,
        info->refresh_ns,
        wsap_latency_probe_flags_from_host(info->flags));
}

int app_run(struct app *a)
{
    if (wsap_latency_probe_init()) {
        static const wui_tk_host_observer probe_observer = {
            .on_focus = probe_on_focus,
            .on_fullscreen = probe_on_fullscreen,
            .on_key_input = probe_on_key_input,
            .begin_present = probe_begin_present,
            .on_presented = probe_on_presented,
        };
        wui_tk_yasl_host_set_observer(&a->host, &probe_observer);
    }
    if (!app_watch_signals(a) ||
        !app_open_terminal(a, 0, NULL, (wui_tk_vec2i){0}))
        return 1;
#ifdef __APPLE__
    app_menubar_install(a);
#endif
    wui_tk_yasl_debug_set_hooks(&(wui_tk_yasl_debug_hooks){
        .option_set = host_option_set, .ud = a,
    });
    const char *sock = a->config.debug_socket;
    if (sock)
        wui_tk_yasl_debug_server_start(a->loop, &a->host, sock);
    app_runtime_trim_heap();
    int result = run_loop(a);
    if (sock)
        wui_tk_yasl_debug_server_stop();
    return result;
}

static int run_loop(struct app *a)
{
    struct sigaction old_pipe;
    unsigned stats_ms = a->config.stats_ms > 0 ? (unsigned)a->config.stats_ms : 0;
    if (!app_stats_start(&a->stats, a->loop, &a->host, stats_ms))
        return 1;
    if (!wui_tk_signal_ignore(SIGPIPE, &old_pipe)) {
        app_stats_stop(&a->stats);
        return 1;
    }
    int result = yasl_loop_run(a->loop);
    if (result < 0)
        fprintf(stderr, "[%s] loop: %s\n", app_name(), strerror(-result));
    app_stats_stop(&a->stats);
    wui_tk_signal_restore(SIGPIPE, &old_pipe);
    return result < 0 ? 1 : 0;
}

static void app_stop(struct app *a)
{
    while (a->host.count > 0)
        wui_tk_yasl_window_close(a->host.windows[a->host.count - 1]);
    yasl_loop_quit(a->loop);
}
