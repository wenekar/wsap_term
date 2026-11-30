#define _GNU_SOURCE
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "app/config/config.h"
#include "app/config/settings.h"
#include "app/style.h"
#include "helpers/app_fixture.h"
#include <wui_tk/audit.h>
#include <wui_tk/geom.h>
#include <wui_tk/host_yasl.h>
#include <wui_tk/host_yasl_testing.h>
#include <wui_tk/input.h>
#include <wui_tk/look.h>
#include <wui_tk/view.h>
#include <wui_tk/widgets.h>
#include <yasl/yasl.h>

/*
 * Text drops in the settings window. A text drop goes to the input at its
 * drop location, whatever has the focus. The cases feed native events
 * through wui_tk_yasl_window_native_input(), as a backend does.
 */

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
    wui_tk_yasl_window *w = wui_tk_yasl_window_create(&app->host, &(wui_tk_yasl_open_spec){
        .title = "Settings", .size = { .x = 980, .y = 740 }, .windowed = true,
    });
    assert(w);
    assert(settings_mount(w, &(struct settings_host){
        .config = &app->config, .config_path = app->config_path,
        .look = &app->look, .apply = settings_apply, .save = settings_save,
        .ud = app,
    }));
    wui_tk_yasl_ui_set_style(w, app_style_sheet(), wui_tk_look_sheet(&app->look),
                             app->palette.bg);
    wui_tk_surface_resize(wui_tk_yasl_ui_surface(w),
                          (wui_tk_vec2i){ .x = 980, .y = 740 });
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));
    return w;
}

static wui_tk_input *find_input(wui_tk_yasl_window *w, const char *selector)
{
    wui_tk_widget *widget =
        (wui_tk_widget *)wui_tk_debug_find(wui_tk_yasl_ui_root(w), selector);
    assert(widget);
    return (wui_tk_input *)widget;
}

static wui_tk_vec2i center_of(wui_tk_yasl_window *w, wui_tk_input *input)
{
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));
    return wui_tk_rect2i_center(wui_tk_input_widget(input)->bounds);
}

static void drop_event(wui_tk_yasl_window *w, enum yasl_drop_action action,
                       const char *mime, const char *data, wui_tk_vec2i pos)
{
    struct yasl_event e = {
        .type = YASL_EVENT_DROP, .action = action, .x = pos.x, .y = pos.y,
        .text = data, .length = data ? strlen(data) : 0,
    };
    if (mime)
        snprintf(e.drop.mime, sizeof e.drop.mime, "%s", mime);
    wui_tk_yasl_window_native_input(w, &e);
    wui_tk_input_event ev;
    wui_tk_input_queue *q = wui_tk_yasl_window_input_queue(w);
    while (wui_tk_input_queue_take(q, &ev)) {
        wui_tk_yasl_ui_test_route(w, &ev);
        wui_tk_input_event_release(&ev);
    }
}

/* A text drop in the Wayland order: OVER, LEAVE, then the release. */
static void text_drop(wui_tk_yasl_window *w, const char *data, wui_tk_vec2i pos)
{
    drop_event(w, YASL_DROP_OVER, "text/plain", NULL, pos);
    drop_event(w, YASL_DROP_LEAVE, NULL, NULL, pos);
    drop_event(w, YASL_DROP_RELEASE, "text/plain;charset=utf-8", data, pos);
}

/* Nothing has the focus. A text drop on the search input goes to it. */
static void text_drop_on_search_with_no_focus_test(void)
{
    struct test_app a;
    test_app_init(&a, "/bin/cat", (wui_tk_vec2i){ .x = 640, .y = 400 });
    wui_tk_yasl_window *w = open_settings(a.app);
    wui_tk_input *search = find_input(w, "#settings-search");
    wui_tk_surface_focus(wui_tk_yasl_ui_surface(w), NULL);

    text_drop(w, "font", center_of(w, search));
    assert(!strcmp(wui_tk_input_text(search), "font"));

    wui_tk_yasl_window_close(w);
    test_app_fini(&a);
}

/* The search filters the list to the font settings, so the font size input
 * is in view. Then the search input has the focus. A text drop on the font
 * size input goes to that input, not to the search. Then the font size
 * input has the focus, and a text drop on the search goes to the search. */
static void text_drop_goes_to_the_input_at_its_location_test(void)
{
    struct test_app a;
    test_app_init(&a, "/bin/cat", (wui_tk_vec2i){ .x = 640, .y = 400 });
    wui_tk_yasl_window *w = open_settings(a.app);
    struct wui_tk_surface *s = wui_tk_yasl_ui_surface(w);
    wui_tk_input *search = find_input(w, "#settings-search");
    wui_tk_input *size = find_input(w, "#font-size");
    char want[80];
    snprintf(want, sizeof want, "%s9", wui_tk_input_text(size));

    wui_tk_surface_focus(s, wui_tk_input_widget(search));
    text_drop(w, "font size", center_of(w, search));
    assert(!strcmp(wui_tk_input_text(search), "font size"));
    wui_tk_vec2i on_size = center_of(w, size);
    assert(wui_tk_surface_hit_test(s, on_size) == wui_tk_input_widget(size));

    text_drop(w, "9", on_size);
    assert(!strcmp(wui_tk_input_text(size), want));
    assert(!strcmp(wui_tk_input_text(search), "font size"));

    wui_tk_surface_focus(s, wui_tk_input_widget(size));
    text_drop(w, "!", center_of(w, search));
    assert(!strcmp(wui_tk_input_text(search), "font size!"));
    assert(!strcmp(wui_tk_input_text(size), want));

    wui_tk_yasl_window_close(w);
    test_app_fini(&a);
}

int main(void)
{
    text_drop_on_search_with_no_focus_test();
    text_drop_goes_to_the_input_at_its_location_test();
    return 0;
}
