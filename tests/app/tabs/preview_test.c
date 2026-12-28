#define _GNU_SOURCE

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "app/style.h"
#include "app/tabs/tabs.h"
#include "app/tabs/terminal_content.h"
#include "app/thumbnail.h"
#include "helpers/app_fixture.h"
#include "helpers/terminal_window.h"
#include <wui_tk/audit.h>
#include <wui_tk/css.h>
#include <wui_tk/geom.h>
#include <wui_tk/host_yasl.h>
#include <wui_tk/look.h>
#include <wui_tk/scene.h>
#include <wui_tk/view.h>

struct preview_fixture {
    struct app *app;
    wui_tk_yasl_window *w;
    wui_tk_scene scene;
};

static void *create_preview_content(void *ud, wui_tk_yasl_window *window,
                                    const char *cwd,
                                    wui_tk_vec2i content_size, int font_size)
{
    struct app *app = ud;
    return app_terminal_content_create(window, &app->tabs, cwd, content_size,
        font_size, &(struct app_terminal_content_spec){
            .config = &app->config.terminal,
            .theme = &app->palette,
            .preview_capture = app_thumbnail_capture,
            .preview_ud = app,
        });
}

static wui_tk_yasl_window *create_preview_window(struct app *app)
{
    wui_tk_yasl_window *w = wui_tk_yasl_window_create(
        &app->host, &(wui_tk_yasl_open_spec){0});
    assert(w);
    assert(app_tabs_mount(w, &(struct app_tabs_spec){
        .model = &app->tabs,
        .create_content = create_preview_content,
        .create_ud = app,
        .content_ops = &app_terminal_content_ops,
        .preview_release = app_thumbnail_release,
        .empty = true,
    }));
    return w;
}

static void setup_fixture(struct preview_fixture *f, struct app *app,
                          wui_tk_vec2i size, int tabs)
{
    *f = (struct preview_fixture){ .app = app };
    f->w = create_preview_window(app);
    /* The tab preview is an app screen, so its rules come from the theme
       sheet, as in app.c. */
    wui_tk_yasl_ui_set_style(f->w, app_style_sheet(),
                             wui_tk_look_sheet(&app->look), app->palette.bg);
    if (size.x > 0 && size.y > 0)
        test_window_set_scale(f->w, size);
    else
        wui_tk_surface_set_scale(wui_tk_yasl_ui_surface(f->w), (wui_tk_css_scale_ctx){
            .dpi_scale = 1.0f, .cell_w = 8.0f, .cell_h = 16.0f,
        });
    for (int i = 0; i < tabs; i++)
        assert(app_tabs_new(f->w));
    app_tabs_relayout(f->w);
}

static void teardown_fixture(struct preview_fixture *f)
{
    wui_tk_scene_destroy(&f->scene);
    wui_tk_yasl_window_close(f->w);
    wui_tk_yasl_host_reap(&f->app->host);
}

static void settle_surface(struct preview_fixture *f)
{
    uint64_t now = test_window_settle(f->w);
    app_tabs_service(&f->app->tabs, now + APP_TABS_CLOSE_MS);
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(f->w));
}

static wui_tk_rect2i bar_part_rect(wui_tk_yasl_window *w, const char *name,
                                   int index)
{
    return test_tabbar_part_rect(w, name, index);
}

static void pointer(wui_tk_yasl_window *w, wui_tk_pointer_kind kind,
                    wui_tk_vec2i pos, int button, uint64_t time_ms)
{
    struct wui_tk_surface *ui = wui_tk_yasl_ui_surface(w);
    wui_tk_ui_event ev = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = kind, .pos = pos, .button = (uint32_t)button,
    }, time_ms);
    wui_tk_surface_dispatch(ui, &ev);
    wui_tk_surface_tick(ui, time_ms);
    wui_tk_surface_prepare(ui);
}

static void hover_tab(wui_tk_yasl_window *w, int index)
{
    wui_tk_rect2i tab = bar_part_rect(w, "tab", index);
    pointer(w, WUI_TK_POINTER_MOTION, wui_tk_rect2i_center(tab), 0,
            wui_tk_yasl_window_frame_time_ms(w));
}

static void click_at(wui_tk_yasl_window *w, wui_tk_vec2i pos)
{
    uint64_t now = wui_tk_yasl_window_frame_time_ms(w);
    pointer(w, WUI_TK_POINTER_MOTION, pos, 0, now);
    pointer(w, WUI_TK_POINTER_PRESS, pos, 0, now);
    pointer(w, WUI_TK_POINTER_RELEASE, pos, 0, now);
}

static const struct wui_tk_widget *preview_widget(wui_tk_yasl_window *w)
{
    const struct wui_tk_widget *preview = wui_tk_debug_find(
        wui_tk_yasl_ui_root(w), "tab-preview");
    assert(preview);
    return preview;
}

static bool preview_shown(wui_tk_yasl_window *w)
{
    const struct wui_tk_widget *preview = preview_widget(w);
    if (wui_tk_rect2i_is_empty(preview->bounds))
        return false;
    wui_tk_debug_parts parts = {0};
    wui_tk_debug_collect_parts(preview, &parts);
    bool has_parts = parts.n > 0;
    wui_tk_debug_parts_free(&parts);
    return has_parts;
}

static const wui_tk_scene_op *find_image_op(const wui_tk_scene *scene)
{
    for (uint32_t i = 0; i < scene->op_count; i++)
        if (scene->ops[i].kind == WUI_TK_OP_IMAGE)
            return &scene->ops[i];
    return NULL;
}

static void render_and_lint(struct preview_fixture *f)
{
    struct wui_tk_surface *ui = wui_tk_yasl_ui_surface(f->w);
    (void)wui_tk_surface_take_frame_request(ui);
    assert(wui_tk_surface_build_scene(ui, &f->scene) == WUI_TK_OK);
    assert(!wui_tk_surface_frame_pending(ui));
    wui_tk_debug_view view = {
        .root = wui_tk_yasl_ui_root(f->w),
        .scene = &f->scene,
        .surface = ui,
    };
    assert(wui_tk_debug_lint_scene(&view, NULL, 0) == 0);
}

static void show_hovered_preview(struct preview_fixture *f, int index)
{
    struct wui_tk_surface *ui = wui_tk_yasl_ui_surface(f->w);
    hover_tab(f->w, index);
    /* The window asks for a frame at each animation step, such as the hover
     * fade of the tab bar. Draw them until the preview shows. */
    uint64_t now = wui_tk_yasl_window_frame_time_ms(f->w);
    for (int frame = 0; frame < 200; frame++) {
        uint64_t due = wui_tk_surface_next_deadline(ui);
        if (!due)
            break;
        now = due > now ? due : now + 16;
        wui_tk_surface_tick(ui, now);
        wui_tk_surface_prepare(ui);
        if (preview_shown(f->w))
            break;
    }
    render_and_lint(f);
    assert(preview_shown(f->w));
}

static void zero_width_window_shows_no_preview_test(struct app *app)
{
    struct preview_fixture f;
    setup_fixture(&f, app, (wui_tk_vec2i){0}, 2);
    struct wui_tk_surface *ui = wui_tk_yasl_ui_surface(f.w);
    pointer(f.w, WUI_TK_POINTER_MOTION, (wui_tk_vec2i){0}, 0,
            wui_tk_yasl_window_frame_time_ms(f.w));
    wui_tk_surface_tick(ui, wui_tk_yasl_window_frame_time_ms(f.w) + 600);
    wui_tk_surface_prepare(ui);
    assert(wui_tk_surface_build_scene(ui, &f.scene) == WUI_TK_OK);
    assert(!preview_shown(f.w));
    assert(!find_image_op(&f.scene));

    wui_tk_surface_resize(ui, (wui_tk_vec2i){ .x = 800, .y = 480 });
    settle_surface(&f);
    show_hovered_preview(&f, 0);
    assert(find_image_op(&f.scene) != NULL);
    teardown_fixture(&f);
}

static void thumbnail_minimum_tracks_surface_scale_test(struct app *app)
{
    struct preview_fixture f;
    setup_fixture(&f, app, (wui_tk_vec2i){ .x = 800, .y = 480 }, 1);
    void *content = app_tabs_active(f.w);
    void *state = NULL;
    wui_tk_image_ref image = {0};
    wui_tk_vec2i budget = { .x = 256, .y = 35 };
    assert(app_terminal_content_ops.thumbnail(content, budget, &state, &image));
    assert(image.pixels && image.size.y <= budget.y);

    /* At 1.5x, the same budget is one pixel short of the 24 dp minimum. */
    wui_tk_surface_set_scale(wui_tk_yasl_ui_surface(f.w), (wui_tk_css_scale_ctx){
        .dpi_scale = 1.5f, .cell_w = 12.0f, .cell_h = 24.0f,
    });
    image = (wui_tk_image_ref){0};
    assert(app_terminal_content_ops.thumbnail(content, budget, &state, &image));
    assert(!image.pixels);
    app_thumbnail_release(state);
    teardown_fixture(&f);
}

static void height_budget_and_anchor_refresh_test(struct app *app)
{
    struct preview_fixture f;
    setup_fixture(&f, app, (wui_tk_vec2i){ .x = 800, .y = 480 }, 2);
    settle_surface(&f);

    struct wui_tk_surface *ui = wui_tk_yasl_ui_surface(f.w);
    const struct wui_tk_widget *preview = preview_widget(f.w);
    show_hovered_preview(&f, 0);

    const wui_tk_scene_op *op = find_image_op(&f.scene);
    const wui_tk_image_ref *src = op ? wui_tk_scene_op_cpu_image(&f.scene, op) : NULL;
    assert(op && src);
    wui_tk_vec2i full_thumb = src->size;
    wui_tk_rect2i tab0 = bar_part_rect(f.w, "tab", 0);
    assert(full_thumb.x > 0 && full_thumb.y > 0);
    assert(preview->bounds.y >= wui_tk_rect2i_end(tab0).y);

    /* Shrink vertically so thumbnail scales down to fit budget. */
    int short_h = wui_tk_rect2i_end(tab0).y + 96;
    wui_tk_surface_resize(ui, (wui_tk_vec2i){ .x = 800, .y = short_h });
    render_and_lint(&f);
    assert(preview_shown(f.w));
    op = find_image_op(&f.scene);
    src = op ? wui_tk_scene_op_cpu_image(&f.scene, op) : NULL;
    assert(op && src);
    assert(src->size.x < full_thumb.x && src->size.y < full_thumb.y);
    assert(wui_tk_rect2i_end(preview->bounds).y <= short_h);

    /* Tiny max_height (< 24dp) drops sliver thumbnail to title-only card. */
    int sliver_h = wui_tk_rect2i_end(tab0).y + 56;
    wui_tk_surface_resize(ui, (wui_tk_vec2i){ .x = 800, .y = sliver_h });
    render_and_lint(&f);
    assert(preview_shown(f.w));
    assert(!find_image_op(&f.scene));
    assert(wui_tk_rect2i_end(preview->bounds).y <= sliver_h);

    /* Zero max_height keeps title-only card. A window that ends at the bottom
     * of the title-only card leaves no height for the thumbnail; the card is
     * as tall as the title line of the UI font. */
    int title_only_h = wui_tk_rect2i_end(preview->bounds).y;
    assert(title_only_h < sliver_h);
    wui_tk_surface_resize(ui, (wui_tk_vec2i){ .x = 800, .y = title_only_h });
    render_and_lint(&f);
    assert(preview_shown(f.w));
    assert(!find_image_op(&f.scene));
    assert(wui_tk_rect2i_end(preview->bounds).y <= title_only_h);

    /* Too small for title card hides preview cleanly. */
    wui_tk_surface_resize(ui, (wui_tk_vec2i){
        .x = 800, .y = wui_tk_rect2i_end(tab0).y + 20,
    });
    render_and_lint(&f);
    assert(!preview_shown(f.w));
    assert(!find_image_op(&f.scene));

    /* Grow back, switch active tab to 0, hover tab 1, then widen window. */
    wui_tk_surface_resize(ui, (wui_tk_vec2i){ .x = 800, .y = 480 });
    render_and_lint(&f);
    assert(preview_shown(f.w));
    assert(find_image_op(&f.scene) != NULL);

    app_tabs_select(f.w, 0);
    settle_surface(&f);
    show_hovered_preview(&f, 1);

    wui_tk_rect2i narrow_tab1 = bar_part_rect(f.w, "tab", 1);
    wui_tk_rect2i narrow_preview = preview->bounds;

    /* Widening moves tab 1 right; preview anchor follows without mouse move. */
    wui_tk_surface_resize(ui, (wui_tk_vec2i){ .x = 1200, .y = 480 });
    render_and_lint(&f);
    wui_tk_rect2i wide_tab1 = bar_part_rect(f.w, "tab", 1);
    assert(wide_tab1.x > narrow_tab1.x);
    assert(preview->bounds.x > narrow_preview.x);
    assert(preview->bounds.x == wide_tab1.x);

    /* Doubling DPI scale without moving pointer moves preview below 2x tabbar. */
    wui_tk_surface_set_scale(ui, (wui_tk_css_scale_ctx){
        .dpi_scale = 2.0f, .cell_w = 16.0f, .cell_h = 32.0f,
    });
    render_and_lint(&f);
    wui_tk_rect2i scaled_tab1 = bar_part_rect(f.w, "tab", 1);
    assert(wui_tk_rect2i_end(scaled_tab1).y > wui_tk_rect2i_end(wide_tab1).y);
    assert(preview_shown(f.w));
    assert(preview->bounds.y >= wui_tk_rect2i_end(scaled_tab1).y);
    assert(wui_tk_rect2i_end(preview->bounds).y <= 480);

    teardown_fixture(&f);
}

static void click_suppress_survives_resize_and_restyle_test(struct app *app)
{
    struct preview_fixture f;
    setup_fixture(&f, app, (wui_tk_vec2i){ .x = 800, .y = 480 }, 3);
    app_tabs_select(f.w, 0);
    settle_surface(&f);

    struct wui_tk_surface *ui = wui_tk_yasl_ui_surface(f.w);
    show_hovered_preview(&f, 1);

    /* Activating tab 1 suppresses preview and must survive resize and scale. */
    click_at(f.w, wui_tk_rect2i_center(bar_part_rect(f.w, "tab", 1)));
    assert(app_tabs_active_index(f.w) == 1);
    render_and_lint(&f);
    assert(!preview_shown(f.w));

    wui_tk_surface_resize(ui, (wui_tk_vec2i){ .x = 1000, .y = 480 });
    wui_tk_surface_set_scale(ui, (wui_tk_css_scale_ctx){
        .dpi_scale = 2.0f, .cell_w = 16.0f, .cell_h = 32.0f,
    });
    render_and_lint(&f);
    assert(!preview_shown(f.w));

    app_tabs_select(f.w, 0);
    wui_tk_surface_prepare(ui);
    render_and_lint(&f);
    wui_tk_surface_tick(ui, wui_tk_yasl_window_frame_time_ms(f.w) + 1000);
    render_and_lint(&f);
    assert(!preview_shown(f.w));

    /* Moving within inactive tab 1 stays suppressed until leaving tabs. */
    hover_tab(f.w, 1);
    wui_tk_surface_tick(ui, wui_tk_yasl_window_frame_time_ms(f.w) + 2000);
    wui_tk_surface_prepare(ui);
    render_and_lint(&f);
    assert(!preview_shown(f.w));

    /* Moving off and back onto inactive tab 1 restores hover preview. */
    pointer(f.w, WUI_TK_POINTER_LEAVE, (wui_tk_vec2i){0}, 0,
            wui_tk_yasl_window_frame_time_ms(f.w));
    show_hovered_preview(&f, 1);
    teardown_fixture(&f);
}

static void close_and_reorder_clear_stale_hover_test(struct app *app)
{
    struct preview_fixture f;
    setup_fixture(&f, app, (wui_tk_vec2i){ .x = 800, .y = 480 }, 3);
    app_tabs_select(f.w, 0);
    settle_surface(&f);

    /* Clicking close on tab 1 suppresses preview and avoids neighbor popup. */
    struct wui_tk_surface *ui = wui_tk_yasl_ui_surface(f.w);
    show_hovered_preview(&f, 1);
    click_at(f.w, wui_tk_rect2i_center(bar_part_rect(f.w, "tab-close", 1)));
    assert(app_tabs_count(f.w) == 2);
    render_and_lint(&f);
    assert(!preview_shown(f.w));

    wui_tk_surface_tick(ui, wui_tk_yasl_window_frame_time_ms(f.w) + APP_TABS_CLOSE_MS + 600);
    app_tabs_service(&f.app->tabs,
                     wui_tk_yasl_window_frame_time_ms(f.w) + APP_TABS_CLOSE_MS + 600);
    wui_tk_surface_prepare(ui);
    render_and_lint(&f);
    assert(!preview_shown(f.w));

    /* Nudging pointer over the shifted neighbor still stays suppressed. */
    hover_tab(f.w, 1);
    wui_tk_surface_tick(ui, wui_tk_yasl_window_frame_time_ms(f.w) + 600);
    wui_tk_surface_prepare(ui);
    render_and_lint(&f);
    assert(!preview_shown(f.w));

    /* Leaving and hovering tab 1 shows preview; programmatic close hides it. */
    pointer(f.w, WUI_TK_POINTER_LEAVE, (wui_tk_vec2i){0}, 0,
            wui_tk_yasl_window_frame_time_ms(f.w));
    assert(app_tabs_new(f.w));
    app_tabs_select(f.w, 0);
    settle_surface(&f);
    show_hovered_preview(&f, 1);

    app_tabs_close(f.w, 1);
    wui_tk_surface_tick(ui, wui_tk_yasl_window_frame_time_ms(f.w) + 600);
    wui_tk_surface_prepare(ui);
    render_and_lint(&f);
    assert(!preview_shown(f.w));

    app_tabs_service(&f.app->tabs,
                     wui_tk_yasl_window_frame_time_ms(f.w) + APP_TABS_CLOSE_MS + 600);
    wui_tk_surface_prepare(ui);
    render_and_lint(&f);
    assert(!preview_shown(f.w));

    /* Reordering hovered tab 1 away hides preview cleanly. */
    show_hovered_preview(&f, 1);
    app_tabs_reorder(f.w, 1, 0);
    wui_tk_surface_prepare(ui);
    render_and_lint(&f);
    assert(!preview_shown(f.w));

    teardown_fixture(&f);
}

int main(void)
{
    struct test_app a;
    test_app_init(&a, "/bin/cat", (wui_tk_vec2i){ .x = 800, .y = 480 });
    zero_width_window_shows_no_preview_test(a.app);
    thumbnail_minimum_tracks_surface_scale_test(a.app);
    height_budget_and_anchor_refresh_test(a.app);
    click_suppress_survives_resize_and_restyle_test(a.app);
    close_and_reorder_clear_stale_hover_test(a.app);
    test_app_fini(&a);
    puts("PASS: app tabs preview tests");
    return 0;
}
