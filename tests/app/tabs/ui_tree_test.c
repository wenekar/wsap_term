#define _GNU_SOURCE

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "app/tabs/internal.h"
#include "helpers/app_fixture.h"
#include "helpers/terminal_window.h"
#include <wui_tk/audit.h>
#include <wui_tk/geom.h>
#include <wui_tk/host_yasl.h>
#include <wui_tk/host_yasl_testing.h>
#include <wui_tk/scene.h>
#include <wui_tk/view.h>
#include <wui_tk/widgets.h>
#include <yasl/yasl.h>
#include <wsap_vtcore/wsap_vtcore.h>
#include "session/session.h"

static void apply_test_scale(wui_tk_yasl_window *w, wui_tk_vec2i viewport)
{
    wui_tk_surface_set_scale(wui_tk_yasl_ui_surface(w), (wui_tk_css_scale_ctx){
        .dpi_scale = 1.0f, .cell_w = 8.0f, .cell_h = 16.0f,
    });
    wui_tk_surface_resize(wui_tk_yasl_ui_surface(w), viewport);
}

static wui_tk_yasl_window *open_terminal_window(struct test_app *a,
                                           wui_tk_vec2i viewport)
{
    test_app_init(a, "/bin/cat", viewport);
    wui_tk_yasl_window *w = test_terminal_window(a->app);
    assert(w);
    apply_test_scale(w, viewport);
    return w;
}

static void close_terminal_window(wui_tk_yasl_window *w, struct test_app *a)
{
    wui_tk_yasl_window_close(w);
    test_app_fini(a);
}

static void settle_tabbar(wui_tk_yasl_window *w, wui_tk_vec2i viewport)
{
    (void)viewport;
    uint64_t now = wui_tk_yasl_window_frame_time_ms(w);
    uint64_t end = now + 2000;
    while (now < end) {
        wui_tk_surface_tick(wui_tk_yasl_ui_surface(w), now);
        wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));
        uint64_t next = wui_tk_surface_next_deadline(wui_tk_yasl_ui_surface(w));
        if (!next)
            break;
        now = next > now ? next : now + 16;
    }
}

static wui_tk_yasl_window *open_two_tabs(struct test_app *a, wui_tk_vec2i viewport)
{
    wui_tk_yasl_window *w = open_terminal_window(a, viewport);
    assert(app_tabs_new(w));
    assert(app_tabs_new(w));
    settle_tabbar(w, viewport);
    apply_test_scale(w, viewport);
    return w;
}

static void fill_scrollback(wui_tk_yasl_window *w)
{
    struct terminal *content = app_tabs_active(w);
    assert(content);
    for (int i = 0; i < 300; i++)
        wsap_vtcore_feed(terminal_session(content)->term, "line\r\n", 6, 0);
}

/* Returns true when `widget` is `subtree` or one of its descendants. */
static bool in_subtree(const wui_tk_widget *subtree,
                       const wui_tk_widget *widget)
{
    for (const wui_tk_widget *w = widget; w; w = w->parent)
        if (w == subtree)
            return true;
    return false;
}

/* Returns true when scene operation `index` belongs to `subtree`. */
static bool op_in_subtree(const wui_tk_debug_view *view, int index,
                          const wui_tk_widget *subtree)
{
    return in_subtree(subtree, wui_tk_debug_op_owner(view, index));
}

/* Returns the count of scene operations of `subtree`, and writes the first and
 * last index to `first` and `last`. Both are -1 when the subtree paints
 * nothing. It also requires the operations to form one contiguous block, since
 * a subtree paints in one pass.
 *
 * The subtree is a child of the window root, so it cannot mount on a second
 * surface to build a standalone scene: a widget belongs to one surface. The
 * composed block is thus the whole check, and it does not compare operation
 * fields with a second build. */
static int subtree_ops(const wui_tk_debug_view *view,
                       const wui_tk_widget *subtree, int *first, int *last)
{
    int count = 0;
    *first = -1;
    *last = -1;
    for (uint32_t i = 0; i < view->scene->op_count; i++) {
        if (!op_in_subtree(view, (int)i, subtree))
            continue;
        if (*first < 0)
            *first = (int)i;
        *last = (int)i;
        count++;
    }
    assert(count == 0 || *last - *first + 1 == count);
    return count;
}

static void open_menu(wui_tk_yasl_window *w, const wui_tk_menu_item *items, int n,
                      wui_tk_vec2i at, wui_tk_action_fn fn, void *userdata,
                      wui_tk_menu_submenu_provider_fn submenu)
{
    wui_tk_menu_set_action_handler(wui_tk_yasl_ui_menu(w), fn, userdata);
    wui_tk_menu_set_submenu_provider(wui_tk_yasl_ui_menu(w), submenu, NULL);
    assert(wui_tk_menu_open(wui_tk_yasl_ui_menu(w), items, n));
    wui_tk_menu_layer_set_origin(wui_tk_yasl_ui_menu_layer(w), at);
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));
}

static wui_tk_vec2i center(wui_tk_rect2i r)
{
    return (wui_tk_vec2i){ .x = r.x + r.width / 2, .y = r.y + r.height / 2 };
}

/* The view holds the pointer while it selects text. A press that reaches the
 * view captures the pointer on the input widget. */
static bool view_has_pointer(wui_tk_yasl_window *w, struct terminal *content)
{
    return wui_tk_surface_captured(wui_tk_yasl_ui_surface(w)) ==
           terminal_input_widget(content);
}

/* The selection spans of the snapshot that the content gives the frame. */
static const struct wsap_vtcore_span *selection_rows(struct terminal *content)
{
    static struct terminal_frame_source source;
    assert(terminal_frame_source(content, 0, &source));
    return wsap_vtcore_snapshot_selections(source.snapshot);
}

static wui_tk_ui_event make_pointer(wui_tk_pointer_kind kind,
                                     wui_tk_vec2i pos, int button)
{
    return wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = kind, .pos = pos, .button = button,
    }, 0);
}

static wui_tk_list *menu_list(wui_tk_yasl_window *w, int depth)
{
    wui_tk_widget *level = wui_tk_menu_level_widget(wui_tk_yasl_ui_menu(w), depth);
    return wui_tk_list_of(wui_tk_widget_child_at(level, 0));
}

static void composed_root_exists_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 800, .y = 600 };
    wui_tk_yasl_window *w = open_terminal_window(&a, viewport);

    assert(wui_tk_surface_root(wui_tk_yasl_ui_surface(w)) == wui_tk_yasl_ui_root(w));

    close_terminal_window(w, &a);
}

static void layout_places_children_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 800, .y = 600 };
    wui_tk_yasl_window *w = open_two_tabs(&a, viewport);
    struct app_tabs *tabs = app_tabs_of(w);
    struct terminal *content = app_tabs_active(w);

    int tab_h = app_tabs_bar_height(w);
    assert(tab_h > 0);
    assert(tab_h == wui_tk_tabbar_bar_height(tabs->tabbar));

    wui_tk_widget *tb = wui_tk_tabbar_widget(tabs->tabbar);
    assert(tb->bounds.x == 0 && tb->bounds.y == 0);
    assert(tb->bounds.width == viewport.x && tb->bounds.height == tab_h);

    wui_tk_rect2i want_content = {
        .x = 0, .y = tab_h,
        .width = viewport.x,
        .height = viewport.y - tab_h,
    };
    wui_tk_widget *sv = terminal_widget(content);
    assert(sv->bounds.x == want_content.x);
    assert(sv->bounds.y == want_content.y);
    assert(sv->bounds.width == want_content.width);
    assert(sv->bounds.height == want_content.height);
    assert(wui_tk_rect2i_eq(terminal_input_widget(content)->bounds, want_content));

    close_terminal_window(w, &a);
}

/* Returns true when no title bar area of `w` meets `r`. */
static bool areas_avoid(wui_tk_yasl_window *w, wui_tk_rect2i r)
{
    int n;
    const wui_tk_rect2i *areas = wui_tk_yasl_window_titlebar_areas(w, &n);
    for (int i = 0; i < n; i++)
        if (!wui_tk_rect2i_is_empty(wui_tk_rect2i_intersect(areas[i], r)))
            return false;
    return true;
}

/* Returns true when a title bar area of `w` holds `p`. */
static bool areas_hold(wui_tk_yasl_window *w, wui_tk_vec2i p)
{
    int n;
    const wui_tk_rect2i *areas = wui_tk_yasl_window_titlebar_areas(w, &n);
    for (int i = 0; i < n; i++)
        if (wui_tk_rect2i_contains(areas[i], p))
            return true;
    return false;
}

/* A window whose content covers the system title bar keeps a title bar strip
 * that shows through the system title bar. While one tab is open, the strip
 * is as tall as the system title bar, and the system draws the window title.
 * With two tabs, the tab bar takes the place of the title, right of the
 * window buttons. The strip is a title bar area except where the tabs and the
 * new tab button take presses. Without the overlay, the window removes the
 * strip and its areas, and the system draws its whole title bar. */
static void titlebar_overlay_strip_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 1200, .y = 800 };
    wui_tk_yasl_window *w = open_terminal_window(&a, viewport);
    assert(app_tabs_new(w));
    settle_tabbar(w, viewport);
    struct app_tabs *tabs = app_tabs_of(w);
    wui_tk_yasl_titlebar tb = {
        .height = 56, .controls = { .x = 14, .y = 16, .width = 108, .height = 24 },
    };
    wui_tk_yasl_window_test_set_titlebar(w, tb);
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));

    assert(app_tabs_bar_height(w) == tb.height);
    assert(wui_tk_yasl_window_titlebar_style(w) == WUI_TK_YASL_TITLEBAR_TRANSPARENT);
    wui_tk_widget *content = terminal_widget(app_tabs_active(w));
    assert(content->bounds.y == tb.height && content->bounds.height == viewport.y - tb.height);
    int n;
    const wui_tk_rect2i *areas = wui_tk_yasl_window_titlebar_areas(w, &n);
    assert(n == 1 && wui_tk_rect2i_eq(areas[0], (wui_tk_rect2i){ .width = viewport.x, .height = tb.height }));

    assert(app_tabs_new(w));
    settle_tabbar(w, viewport);
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));
    int strip = app_tabs_bar_height(w);
    assert(strip == wui_tk_max_i32(tb.height, wui_tk_tabbar_bar_height(tabs->tabbar)));
    assert(wui_tk_yasl_window_titlebar_style(w) == WUI_TK_YASL_TITLEBAR_BUTTONS);
    content = terminal_widget(app_tabs_active(w));
    assert(content->bounds.y == strip && content->bounds.height == viewport.y - strip);
    int inset = tb.controls.x * 2 + tb.controls.width;
    wui_tk_rect2i r;
    int right = 0;
    for (int i = 0; i < 2; i++) {
        assert(wui_tk_tabbar_tab_rect(tabs->tabbar, i, &r));
        assert(r.x >= inset && r.y >= 0 && r.y + r.height <= strip);
        assert(areas_avoid(w, r));
        right = wui_tk_max_i32(right, r.x + r.width);
    }
    assert(wui_tk_tabbar_new_tab_rect(tabs->tabbar, &r) && areas_avoid(w, r));
    right = wui_tk_max_i32(right, r.x + r.width);
    /* The window buttons, the gap before the tabs, and the empty strip end
     * move the window. */
    assert(areas_hold(w, (wui_tk_vec2i){ .x = 1, .y = 1 }));
    assert(areas_hold(w, (wui_tk_vec2i){ .x = inset - 1, .y = strip / 2 }));
    assert(areas_hold(w, (wui_tk_vec2i){ .x = right + 1, .y = strip / 2 }));
    assert(areas_hold(w, (wui_tk_vec2i){ .x = viewport.x - 1, .y = strip - 1 }));
    assert(!areas_hold(w, (wui_tk_vec2i){ .x = viewport.x / 2, .y = strip }));

    wui_tk_yasl_window_test_set_titlebar(w, (wui_tk_yasl_titlebar){0});
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));
    assert(wui_tk_yasl_window_titlebar_style(w) == WUI_TK_YASL_TITLEBAR_SYSTEM);
    int bar = app_tabs_bar_height(w);
    assert(bar > 0 && bar == wui_tk_tabbar_bar_height(tabs->tabbar));
    assert(wui_tk_tabbar_widget(tabs->tabbar)->bounds.x == 0);
    assert(terminal_widget(app_tabs_active(w))->bounds.y == bar);
    wui_tk_yasl_window_titlebar_areas(w, &n);
    assert(n == 0);

    close_terminal_window(w, &a);
}

/* A move to a display of another scale reports the new size, scale, and
 * title bar in one WINDOW event. The title bar keeps its height in logical
 * units, so its height in device pixels changes too. The UI fonts follow the
 * new scale, and the content stays below the strip. */
static void scale_change_with_titlebar_test(void)
{
    struct test_app a;
    wui_tk_yasl_window *w = open_terminal_window(&a, (wui_tk_vec2i){ .x = 1200, .y = 800 });
    assert(app_tabs_new(w));
    wui_tk_yasl_geometry_info info = {
        .width = 600, .height = 400, .pixel_width = 1200, .pixel_height = 800, .scale = 2.0,
        .titlebar_height = 32,
        .controls_x = 9, .controls_y = 9, .controls_width = 60, .controls_height = 14,
    };
    wui_tk_yasl_window_test_apply_geometry(w, &info);
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));
    float cell_2x = wui_tk_yasl_ui_scale(w).cell_h;
    assert(wui_tk_yasl_window_titlebar(w).height == 64);

    info.pixel_width = 600;
    info.pixel_height = 400;
    info.scale = 1.0;
    wui_tk_yasl_window_test_apply_geometry(w, &info);
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));
    assert(wui_tk_surface_scale(wui_tk_yasl_ui_surface(w)).dpi_scale == 1.0f);
    float cell_1x = wui_tk_yasl_ui_scale(w).cell_h;
    assert(cell_1x > 0 && cell_1x * 1.5f < cell_2x);
    assert(wui_tk_yasl_window_titlebar(w).height == 32);
    int strip = app_tabs_bar_height(w);
    assert(strip >= 32);
    wui_tk_widget *content = terminal_widget(app_tabs_active(w));
    assert(content->bounds.y == strip && content->bounds.height == 400 - strip);

    info.pixel_width = 1200;
    info.pixel_height = 800;
    info.scale = 2.0;
    wui_tk_yasl_window_test_apply_geometry(w, &info);
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));
    assert(wui_tk_yasl_ui_scale(w).cell_h == cell_2x);
    assert(wui_tk_yasl_window_titlebar(w).height == 64);

    close_terminal_window(w, &a);
}

static void tabbar_scene_in_chrome_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 640, .y = 400 };
    wui_tk_yasl_window *w = open_two_tabs(&a, viewport);
    struct app_tabs *tabs = app_tabs_of(w);
    int tab_h = app_tabs_bar_height(w);
    assert(tab_h > 0);

    static wui_tk_scene composed;
    assert(wui_tk_surface_build_scene(wui_tk_yasl_ui_surface(w), &composed) == WUI_TK_OK);
    wui_tk_debug_view view = {
        .root = wui_tk_surface_root(wui_tk_yasl_ui_surface(w)),
        .surface = wui_tk_yasl_ui_surface(w),
        .scene = &composed,
    };
    wui_tk_widget *tabbar = wui_tk_tabbar_widget(tabs->tabbar);
    int first, last;
    int ops = subtree_ops(&view, tabbar, &first, &last);
    assert(ops > 0);
    for (int i = first; i <= last; i++) {
        assert(op_in_subtree(&view, i, tabbar));
        assert(composed.ops[i].bounds_px.y < tab_h);
    }

    close_terminal_window(w, &a);
}

static void scrollbar_scene_in_chrome_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 640, .y = 400 };
    wui_tk_yasl_window *w = open_terminal_window(&a, viewport);
    assert(app_tabs_new(w));
    fill_scrollback(w);
    struct terminal *content = app_tabs_active(w);
    terminal_show_scrollbar(content);
    apply_test_scale(w, viewport);
    int tab_h = app_tabs_bar_height(w);

    wui_tk_scene prepared = {0};
    assert(wui_tk_surface_build_scene(wui_tk_yasl_ui_surface(w), &prepared) == WUI_TK_OK);
    wui_tk_scene_destroy(&prepared);
    static wui_tk_scene composed;
    assert(wui_tk_surface_build_scene(wui_tk_yasl_ui_surface(w), &composed) == WUI_TK_OK);
    wui_tk_debug_view view = {
        .root = wui_tk_surface_root(wui_tk_yasl_ui_surface(w)),
        .surface = wui_tk_yasl_ui_surface(w),
        .scene = &composed,
    };
    wui_tk_widget *sv = terminal_widget(content);
    assert(sv->bounds.y == tab_h);
    int first, last;
    int ops = subtree_ops(&view, sv, &first, &last);
    assert(ops > 0);
    for (int i = first; i <= last; i++) {
        assert(op_in_subtree(&view, i, sv));
        assert(composed.ops[i].bounds_px.y >= tab_h);
    }

    close_terminal_window(w, &a);
}

static void palette_scene_at_rect_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 640, .y = 400 };
    wui_tk_yasl_window *w = open_terminal_window(&a, viewport);
    struct app_tabs *tabs = app_tabs_of(w);
    assert(app_tabs_new(w));

    wui_tk_palette_cmd cmds[1] = { { .label = "Test Command", .action = 1 } };
    assert(wui_tk_cmd_palette_open(tabs->palette, cmds, 1));

    static wui_tk_scene composed;
    assert(wui_tk_surface_build_scene(wui_tk_yasl_ui_surface(w), &composed) == WUI_TK_OK);

    wui_tk_widget *palette = wui_tk_cmd_palette_widget(tabs->palette);
    wui_tk_rect2i prect = palette->bounds;
    /* The palette is centered, so a zero size means it is invisible. */
    assert(prect.width > 0 && prect.height > 0);
    assert(prect.x >= 0 && prect.y >= 0);
    assert(prect.x + prect.width <= viewport.x);
    assert(prect.y + prect.height <= viewport.y);

    wui_tk_debug_view view = {
        .root = wui_tk_surface_root(wui_tk_yasl_ui_surface(w)),
        .surface = wui_tk_yasl_ui_surface(w),
        .scene = &composed,
    };
    int first, last;
    int ops = subtree_ops(&view, palette, &first, &last);
    assert(ops > 0);
    /* The palette floats above the window, so its operations come last. */
    assert(last == (int)composed.op_count - 1);
    for (int i = first; i <= last; i++)
        assert(op_in_subtree(&view, i, palette));
    assert(composed.ops[first].bounds_px.x >= prect.x);
    assert(composed.ops[first].bounds_px.y >= prect.y);

    close_terminal_window(w, &a);
}

static void dispatch_reaches_tabbar_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 640, .y = 400 };
    wui_tk_yasl_window *w = open_two_tabs(&a, viewport);
    struct app_tabs *tabs = app_tabs_of(w);
    app_tabs_select(w, 1);
    assert(app_tabs_active_index(w) == 1);

    int tab_h = app_tabs_bar_height(w);
    assert(tab_h > 0);
    wui_tk_rect2i tab0_rect;
    assert(wui_tk_tabbar_tab_rect(tabs->tabbar, 0, &tab0_rect));

    wui_tk_ui_event ev = make_pointer(WUI_TK_POINTER_PRESS, center(tab0_rect), 0);
    assert(wui_tk_surface_dispatch(wui_tk_yasl_ui_surface(w), &ev));
    assert(app_tabs_active_index(w) == 0);

    close_terminal_window(w, &a);
}

static void dispatch_reaches_term_view_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 640, .y = 400 };
    wui_tk_yasl_window *w = open_terminal_window(&a, viewport);
    assert(app_tabs_new(w));
    apply_test_scale(w, viewport);
    struct terminal *content = app_tabs_active(w);
    assert(!view_has_pointer(w, content));

    wui_tk_ui_event ev = make_pointer(WUI_TK_POINTER_PRESS,
                                       (wui_tk_vec2i){ .x = 10, .y = 100 }, 0);
    assert(wui_tk_surface_dispatch(wui_tk_yasl_ui_surface(w), &ev));
    assert(view_has_pointer(w, content));

    close_terminal_window(w, &a);
}

static void primary_grid_press_selects_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 640, .y = 400 };
    wui_tk_yasl_window *w = open_terminal_window(&a, viewport);
    assert(app_tabs_new(w));
    apply_test_scale(w, viewport);
    struct terminal *content = app_tabs_active(w);

    /* Mouse reporting is off, so a plain press selects text. */
    wui_tk_ui_event ev = make_pointer(WUI_TK_POINTER_PRESS,
                                       (wui_tk_vec2i){ .x = 10, .y = 100 }, 0);
    assert(wui_tk_surface_dispatch(wui_tk_yasl_ui_surface(w), &ev));
    assert(view_has_pointer(w, content));
    assert(wui_tk_surface_cursor(wui_tk_yasl_ui_surface(w)) == WUI_TK_CURSOR_TEXT_INPUT);

    close_terminal_window(w, &a);
}

static void terminal_pointer_shape_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 640, .y = 400 };
    wui_tk_yasl_window *w = open_terminal_window(&a, viewport);
    assert(app_tabs_new(w));
    apply_test_scale(w, viewport);
    struct wsap_vtcore *t = terminal_session(app_tabs_active(w))->term;
    static const struct {
        const char *sequence;
        wui_tk_cursor cursor;
    } cases[] = {
        { "", WUI_TK_CURSOR_TEXT_INPUT },
        { "\033]22;pointer\033\\", WUI_TK_CURSOR_HAND },
        { "\033]22;default\033\\", WUI_TK_CURSOR_ARROW },
        { "\033]22;\033\\", WUI_TK_CURSOR_TEXT_INPUT },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        wsap_vtcore_feed(t, cases[i].sequence, strlen(cases[i].sequence), 0);
        wui_tk_ui_event ev = make_pointer(WUI_TK_POINTER_MOTION,
            (wui_tk_vec2i){ .x = 10, .y = 100 }, 0);
        wui_tk_surface_dispatch(wui_tk_yasl_ui_surface(w), &ev);
        assert(wui_tk_surface_cursor(wui_tk_yasl_ui_surface(w)) == cases[i].cursor);
    }
    close_terminal_window(w, &a);
}

static bool menu_test_activate(wui_tk_widget *source,
                              const wui_tk_action *action, void *ud)
{
    (void)source;
    if (action->kind != WUI_TK_ACTION_ACTIVATE)
        return false;
    *(int *)ud = action->id;
    return true;
}

static void palette_text_event_updates_query_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 640, .y = 400 };
    wui_tk_yasl_window *w = open_terminal_window(&a, viewport);
    struct app_tabs *tabs = app_tabs_of(w);
    assert(app_tabs_new(w));

    wui_tk_palette_cmd cmds[2] = {
        { .label = "Alpha", .action = 1 },
        { .label = "Beta", .action = 2 },
    };
    assert(wui_tk_cmd_palette_open(tabs->palette, cmds, 2));
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));
    assert(wui_tk_input_of(wui_tk_surface_focused(wui_tk_yasl_ui_surface(w))));

    wui_tk_ui_event ev = wui_tk_ui_event_text("z", 1, 0);
    assert(wui_tk_surface_dispatch(wui_tk_yasl_ui_surface(w), &ev));
    assert(!strcmp(wui_tk_cmd_palette_query(tabs->palette), "z"));

    close_terminal_window(w, &a);
}

static void focused_menu_level_key_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 640, .y = 400 };
    wui_tk_yasl_window *w = open_terminal_window(&a, viewport);
    assert(app_tabs_new(w));

    wui_tk_menu_item items[2] = {
        { .label = "Copy", .action = 1 },
        { .label = "Paste", .action = 2 },
    };
    open_menu(w, items, 2, (wui_tk_vec2i){ .x = 10, .y = 10 }, NULL, NULL,
              NULL);
    wui_tk_widget *lvl = wui_tk_menu_level_widget(wui_tk_yasl_ui_menu(w), 0);
    assert(wui_tk_surface_focused(wui_tk_yasl_ui_surface(w)) == lvl);

    wui_tk_ui_event ev = wui_tk_ui_event_key(
        (wui_tk_key_event){ .key = WUI_TK_UI_KEY_DOWN }, 0);
    assert(wui_tk_surface_dispatch(wui_tk_yasl_ui_surface(w), &ev));
    assert(wui_tk_surface_dispatch(wui_tk_yasl_ui_surface(w), &ev));
    assert(wui_tk_list_selected(menu_list(w, 0)) == 1);

    close_terminal_window(w, &a);
}

static void menu_level_pointer_consumed_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 640, .y = 400 };
    wui_tk_yasl_window *w = open_terminal_window(&a, viewport);
    assert(app_tabs_new(w));

    static int activated;
    activated = -1;
    wui_tk_menu_item items[1] = { { .label = "Copy", .action = 7 } };
    open_menu(w, items, 1, (wui_tk_vec2i){ .x = 10, .y = 10 },
              menu_test_activate, &activated, NULL);
    wui_tk_vec2i at = center(wui_tk_list_item_rect(menu_list(w, 0), 0));
    wui_tk_ui_event press = make_pointer(WUI_TK_POINTER_PRESS, at, 0);
    wui_tk_ui_event release = make_pointer(WUI_TK_POINTER_RELEASE, at, 0);
    assert(wui_tk_surface_dispatch(wui_tk_yasl_ui_surface(w), &press));
    assert(wui_tk_surface_dispatch(wui_tk_yasl_ui_surface(w), &release));
    assert(activated == 7);

    close_terminal_window(w, &a);
}

static void captured_pointer_translation_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 640, .y = 400 };
    wui_tk_yasl_window *w = open_two_tabs(&a, viewport);
    int tab_h = app_tabs_bar_height(w);
    assert(tab_h > 0);
    struct terminal *content = app_tabs_active(w);

    int y0 = tab_h + 8, y1 = tab_h + 24;
    wui_tk_ui_event press = make_pointer(WUI_TK_POINTER_PRESS,
                                          (wui_tk_vec2i){ .x = 10, .y = y0 }, 0);
    wui_tk_ui_event move = make_pointer(WUI_TK_POINTER_MOTION,
                                         (wui_tk_vec2i){ .x = 10, .y = y1 }, 0);
    assert(wui_tk_surface_dispatch(wui_tk_yasl_ui_surface(w), &press));
    assert(view_has_pointer(w, content));
    assert(wui_tk_surface_dispatch(wui_tk_yasl_ui_surface(w), &move));
    const struct wsap_vtcore_span *spans = selection_rows(content);
    assert(spans);
    assert(spans[0].end > spans[0].begin);
    assert(spans[1].end > spans[1].begin);

    close_terminal_window(w, &a);
}

static const wui_tk_menu_item *menu_test_submenu(void *ud, int action, int32_t *n)
{
    (void)ud; (void)action;
    static const wui_tk_menu_item items[] = {
        { .label = "Sub A", .action = 10 },
        { .label = "Sub B", .action = 11 },
    };
    *n = 2;
    return items;
}

static void menu_hover_reaches_parent_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 640, .y = 400 };
    wui_tk_yasl_window *w = open_terminal_window(&a, viewport);
    assert(app_tabs_new(w));

    wui_tk_menu_item items[2] = {
        { .label = "Copy", .action = 1 },
        { .label = "More", .action = 2, .flags = WUI_TK_LIST_ITEM_SUBMENU },
    };
    open_menu(w, items, 2, (wui_tk_vec2i){ .x = 10, .y = 10 }, NULL, NULL,
              menu_test_submenu);
    wui_tk_list_select(menu_list(w, 0), 1);
    wui_tk_ui_event right = wui_tk_ui_event_key(
        (wui_tk_key_event){ .key = WUI_TK_UI_KEY_RIGHT }, 0);
    wui_tk_surface_dispatch(wui_tk_yasl_ui_surface(w), &right);
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));
    assert(wui_tk_menu_level_count(wui_tk_yasl_ui_menu(w)) == 2);

    wui_tk_ui_event mv = make_pointer(WUI_TK_POINTER_MOTION,
                                       center(wui_tk_list_item_rect(menu_list(w, 0), 0)), 0);
    wui_tk_surface_dispatch(wui_tk_yasl_ui_surface(w), &mv);
    assert(wui_tk_list_hovered(menu_list(w, 0)) == 0);

    close_terminal_window(w, &a);
}

static void inline_submenu_holds_focus_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 640, .y = 400 };
    wui_tk_yasl_window *w = open_terminal_window(&a, viewport);
    assert(app_tabs_new(w));

    wui_tk_menu_item items[2] = {
        { .label = "Copy", .action = 1 },
        { .label = "More", .action = 2, .flags = WUI_TK_LIST_ITEM_SUBMENU },
    };
    open_menu(w, items, 2, (wui_tk_vec2i){ .x = 10, .y = 10 }, NULL, NULL,
              menu_test_submenu);
    wui_tk_list_select(menu_list(w, 0), 1);
    wui_tk_surface *keys = wui_tk_yasl_ui_key_surface(w);
    assert(keys == wui_tk_yasl_ui_surface(w));
    wui_tk_ui_event right = wui_tk_ui_event_key(
        (wui_tk_key_event){ .key = WUI_TK_UI_KEY_RIGHT }, 0);
    assert(wui_tk_surface_dispatch(keys, &right));
    wui_tk_yasl_menu_sync(w);
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));
    assert(wui_tk_menu_level_count(wui_tk_yasl_ui_menu(w)) == 2);
    assert(wui_tk_yasl_ui_menu_popups(w) == 0);

    wui_tk_widget *top = wui_tk_menu_level_widget(wui_tk_yasl_ui_menu(w), 1);
    assert(top);
    assert(wui_tk_widget_surface(top) == wui_tk_yasl_ui_surface(w));
    assert(wui_tk_widget_has_focus(wui_tk_menu_level_widget(wui_tk_yasl_ui_menu(w), 0)));
    wui_tk_ui_event down = wui_tk_ui_event_key(
        (wui_tk_key_event){ .key = WUI_TK_UI_KEY_DOWN }, 0);
    assert(wui_tk_surface_dispatch(keys, &down));
    assert(wui_tk_list_selected(menu_list(w, 1)) == 1);

    wui_tk_yasl_menu_close(w);
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));
    assert(wui_tk_surface_focused(wui_tk_yasl_ui_surface(w)) == NULL);

    close_terminal_window(w, &a);
}

static void close_tab_releases_scrollbar_capture_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 640, .y = 400 };
    wui_tk_yasl_window *w = open_terminal_window(&a, viewport);
    assert(app_tabs_new(w));
    assert(app_tabs_new(w));
    fill_scrollback(w);
    settle_tabbar(w, viewport);
    struct terminal *content = app_tabs_active(w);
    terminal_show_scrollbar(content);
    apply_test_scale(w, viewport);
    int tab_h = app_tabs_bar_height(w);
    assert(tab_h > 0);

    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));
    wui_tk_widget *sv = terminal_widget(content);
    assert(sv->bounds.y == tab_h);
    wui_tk_ui_event press = make_pointer(WUI_TK_POINTER_PRESS,
        (wui_tk_vec2i){ .x = wui_tk_rect2i_end(sv->bounds).x - 2,
                           .y = sv->bounds.y + sv->bounds.height / 2 }, 0);
    assert(wui_tk_surface_dispatch(wui_tk_yasl_ui_surface(w), &press));
    assert(wui_tk_surface_captured(wui_tk_yasl_ui_surface(w)) == sv);

    app_tabs_close(w, app_tabs_active_index(w));
    assert(wui_tk_surface_captured(wui_tk_yasl_ui_surface(w)) == NULL);
    settle_tabbar(w, viewport);
    app_tabs_service(&a.app->tabs, wui_tk_yasl_window_frame_time_ms(w) + APP_TABS_CLOSE_MS);
    assert(app_tabs_count(w) == 1);
    assert(wui_tk_surface_captured(wui_tk_yasl_ui_surface(w)) == NULL);

    wui_tk_ui_event move = make_pointer(WUI_TK_POINTER_MOTION,
                                         (wui_tk_vec2i){ .x = 10, .y = 100 }, 0);
    wui_tk_surface_dispatch(wui_tk_yasl_ui_surface(w), &move);

    close_terminal_window(w, &a);
}

static void closed_window_frees_queued_paste_test(void)
{
    struct test_app a;
    wui_tk_yasl_window *w = open_terminal_window(&a, (wui_tk_vec2i){ .x = 640, .y = 400 });
    wui_tk_yasl_window_native_input(w, &(struct yasl_event){
        .type = YASL_EVENT_CLIPBOARD, .action = YASL_TRANSFER_OK,
        .text = "queued paste", .length = 12,
    });
    close_terminal_window(w, &a);
}

static void right_press_reaches_term_view_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 640, .y = 400 };
    wui_tk_yasl_window *w = open_terminal_window(&a, viewport);
    assert(app_tabs_new(w));

    wui_tk_ui_event press = make_pointer(WUI_TK_POINTER_PRESS,
                                          (wui_tk_vec2i){ .x = 10, .y = 100 }, 2);
    assert(wui_tk_surface_dispatch(wui_tk_yasl_ui_surface(w), &press));

    close_terminal_window(w, &a);
}

static void surface_tick_reaches_tabbar_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 800, .y = 600 };
    wui_tk_yasl_window *w = open_terminal_window(&a, viewport);
    struct app_tabs *tabs = app_tabs_of(w);
    assert(app_tabs_new(w));
    assert(app_tabs_new(w));

    uint64_t now = wui_tk_yasl_window_frame_time_ms(w);
    int steady = wui_tk_tabbar_steady_height(tabs->tabbar);
    assert(steady > 0);
    assert(wui_tk_surface_tick(wui_tk_yasl_ui_surface(w), now + WUI_TK_TABBAR_RESIZE_ANIM_MS / 2));
    int growing = wui_tk_tabbar_height(tabs->tabbar);
    assert(growing > 0 && growing < steady);
    wui_tk_surface_tick(wui_tk_yasl_ui_surface(w), now + WUI_TK_TABBAR_RESIZE_ANIM_MS);
    assert(wui_tk_tabbar_height(tabs->tabbar) == steady);

    close_terminal_window(w, &a);
}

static void menu_level_fresh_bounds_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 640, .y = 400 };
    wui_tk_yasl_window *w = open_terminal_window(&a, viewport);
    assert(app_tabs_new(w));
    struct terminal *content = app_tabs_active(w);

    wui_tk_menu_item items[1] = { { .label = "Copy", .action = 1 } };
    open_menu(w, items, 1, (wui_tk_vec2i){ .x = 100, .y = 100 }, NULL, NULL,
              NULL);
    wui_tk_widget *lvl = wui_tk_menu_level_widget(wui_tk_yasl_ui_menu(w), 0);
    assert(lvl);
    wui_tk_rect2i want = lvl->bounds;
    assert(want.x == 100 && want.y == 100);
    assert(want.width > 0 && want.height > 0);
    wui_tk_ui_event ev = make_pointer(WUI_TK_POINTER_PRESS, center(want), 0);
    assert(wui_tk_surface_dispatch(wui_tk_yasl_ui_surface(w), &ev));
    assert(lvl->bounds.x == want.x && lvl->bounds.y == want.y);
    assert(lvl->bounds.width == want.width &&
           lvl->bounds.height == want.height);
    assert(!view_has_pointer(w, content));
    wui_tk_menu_close(wui_tk_yasl_ui_menu(w));

    close_terminal_window(w, &a);
}

static wui_tk_widget *rebuild_child(wui_tk_widget *parent, wui_tk_yasl_window *w,
                                       size_t index)
{
    static wui_tk_scene scene;
    assert(wui_tk_surface_build_scene(wui_tk_yasl_ui_surface(w), &scene) == WUI_TK_OK);
    return wui_tk_widget_child_at(parent, index);
}

static void chrome_is_in_widget_tree_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 640, .y = 400 };
    wui_tk_yasl_window *w = open_terminal_window(&a, viewport);
    struct app_tabs *tabs = app_tabs_of(w);
    assert(app_tabs_new(w));
    assert(app_tabs_new(w));
    settle_tabbar(w, viewport);
    struct terminal *content = app_tabs_active(w);

    wui_tk_widget *root = &tabs->root;
    wui_tk_widget *palette = wui_tk_cmd_palette_widget(tabs->palette);
    assert(rebuild_child(wui_tk_yasl_ui_root(w), w, 0) == root);
    wui_tk_widget *sv = terminal_widget(content);
    assert(rebuild_child(root, w, 0) == sv);
    assert(rebuild_child(root, w, 1) == wui_tk_tabbar_widget(tabs->tabbar));
    assert(rebuild_child(sv, w, 0) == terminal_input_widget(content));
    assert(wui_tk_widget_child_count(root) == 2);
    /* The tab preview and the palette float above the root. The surface
     * places, paints, and hit-tests them. */
    wui_tk_surface *screen = wui_tk_yasl_ui_surface(w);
    assert(wui_tk_surface_overlay_count(screen) == 2);
    assert(wui_tk_surface_overlay_at(screen, 0) ==
           wui_tk_tab_preview_widget(tabs->preview));
    assert(wui_tk_surface_overlay_at(screen, 1) == palette);
    assert(wui_tk_widget_is_hidden(palette));
    wui_tk_palette_cmd cmd = { .label = "Test", .action = 1 };
    assert(wui_tk_cmd_palette_open(tabs->palette, &cmd, 1));
    assert(!wui_tk_widget_is_hidden(palette));
    wui_tk_cmd_palette_close(tabs->palette);
    assert(wui_tk_widget_is_hidden(palette));

    app_tabs_select(w, 0);
    struct terminal *first = app_tabs_active(w);
    assert(first != content);
    assert(rebuild_child(sv, w, 0) == terminal_input_widget(content));
    wui_tk_widget *swapped = rebuild_child(root, w, 0);
    assert(swapped == terminal_widget(first));
    assert(swapped != sv);

    wui_tk_widget *layer = wui_tk_menu_layer_widget(wui_tk_yasl_ui_menu_layer(w));
    assert(rebuild_child(wui_tk_yasl_ui_root(w), w, 1) == layer);
    assert(wui_tk_widget_is_hidden(layer));
    wui_tk_menu_item items[1] = { { .label = "Copy", .action = 1 } };
    open_menu(w, items, 1, (wui_tk_vec2i){ .x = 10, .y = 10 }, NULL, NULL,
              NULL);
    wui_tk_widget *level = wui_tk_menu_level_widget(wui_tk_yasl_ui_menu(w), 0);
    assert(rebuild_child(layer, w, 0) == level && !wui_tk_widget_is_hidden(layer));

    wui_tk_menu_close(wui_tk_yasl_ui_menu(w));
    assert(rebuild_child(wui_tk_yasl_ui_root(w), w, 0) == root);
    assert(wui_tk_widget_child_count(layer) == 0 && wui_tk_widget_is_hidden(layer));

    close_terminal_window(w, &a);
}

static void idle_window_requests_no_frame(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 640, .y = 400 };
    wui_tk_yasl_window *w = open_terminal_window(&a, viewport);
    assert(app_tabs_new(w));
    settle_tabbar(w, viewport);

    static wui_tk_scene scene;
    assert(wui_tk_surface_build_scene(wui_tk_yasl_ui_surface(w), &scene) == WUI_TK_OK);
    (void)wui_tk_surface_take_frame_request(wui_tk_yasl_ui_surface(w));
    for (int i = 0; i < 3; i++) {
        assert(wui_tk_surface_build_scene(wui_tk_yasl_ui_surface(w), &scene) == WUI_TK_OK);
        assert(!wui_tk_surface_frame_pending(wui_tk_yasl_ui_surface(w)));
    }
    assert(wui_tk_surface_build_scene(wui_tk_yasl_ui_surface(w), &scene) == WUI_TK_OK);
    assert(!wui_tk_surface_frame_pending(wui_tk_yasl_ui_surface(w)));

    assert(app_tabs_new(w));
    settle_tabbar(w, viewport);
    assert(wui_tk_surface_build_scene(wui_tk_yasl_ui_surface(w), &scene) == WUI_TK_OK);
    assert(wui_tk_surface_frame_pending(wui_tk_yasl_ui_surface(w)));
    close_terminal_window(w, &a);
}

static wui_tk_yasl_window *open_scrolled_terminal(struct test_app *a,
                                             wui_tk_vec2i viewport)
{
    wui_tk_yasl_window *w = open_terminal_window(a, viewport);
    assert(app_tabs_new(w));
    fill_scrollback(w);
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));
    return w;
}

static bool send_pointer(wui_tk_yasl_window *w, wui_tk_pointer_kind kind,
                         wui_tk_vec2i pos, int button, unsigned mods)
{
    wui_tk_ui_event ev = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = kind, .pos = pos, .button = button, .mods = mods,
    }, 0);
    bool handled = wui_tk_surface_dispatch(wui_tk_yasl_ui_surface(w), &ev);
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));
    return handled;
}

static wui_tk_vec2i bar_point(wui_tk_yasl_window *w)
{
    struct terminal *content = app_tabs_active(w);
    wui_tk_rect2i sv = terminal_widget(content)->bounds;
    return (wui_tk_vec2i){ .x = wui_tk_rect2i_end(sv).x - 4,
                              .y = sv.y + sv.height / 2 };
}

static void hover_reveals_bar_in_every_mode_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 640, .y = 400 };
    wui_tk_yasl_window *w = open_scrolled_terminal(&a, viewport);
    struct terminal *content = app_tabs_active(w);
    struct wsap_vtcore *t = terminal_session(content)->term;
    wui_tk_vec2i on_bar = bar_point(w);
    assert(!terminal_scrollbar_visible(content));

    send_pointer(w, WUI_TK_POINTER_MOTION, on_bar, 0, 0);
    assert(terminal_scrollbar_visible(content));
    assert(wui_tk_surface_cursor(wui_tk_yasl_ui_surface(w)) == WUI_TK_CURSOR_ARROW);
    send_pointer(w, WUI_TK_POINTER_LEAVE, on_bar, 0, 0);
    terminal_hide_scrollbar(content);

    const char mouse_any[] = "\x1b[?1003h\x1b[?1006h";
    wsap_vtcore_feed(t, mouse_any, strlen(mouse_any), 0);
    assert(wsap_vtcore_modes(t).mouse != WSAP_VTCORE_MOUSE_OFF);
    send_pointer(w, WUI_TK_POINTER_MOTION, on_bar, 0, 0);
    assert(terminal_scrollbar_visible(content));
    send_pointer(w, WUI_TK_POINTER_LEAVE, on_bar, 0, 0);
    terminal_hide_scrollbar(content);

    send_pointer(w, WUI_TK_POINTER_MOTION, on_bar, 0, WUI_TK_UI_MOD_SHIFT);
    assert(terminal_scrollbar_visible(content));

    close_terminal_window(w, &a);
}

static void hidden_bar_press_reaches_view_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 640, .y = 400 };
    wui_tk_yasl_window *w = open_scrolled_terminal(&a, viewport);
    struct terminal *content = app_tabs_active(w);
    wui_tk_widget *view = terminal_input_widget(content);
    assert(!terminal_scrollbar_visible(content));

    assert(send_pointer(w, WUI_TK_POINTER_PRESS, bar_point(w), 0, 0));
    assert(wui_tk_surface_captured(wui_tk_yasl_ui_surface(w)) == view);
    assert(view_has_pointer(w, content));
    assert(!terminal_scrollbar_visible(content));
    assert(wsap_vtcore_scrollback(terminal_session(content)->term).offset == 0);
    send_pointer(w, WUI_TK_POINTER_RELEASE, bar_point(w), 0, 0);

    close_terminal_window(w, &a);
}

static void shown_bar_press_scrolls_view_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 640, .y = 400 };
    wui_tk_yasl_window *w = open_scrolled_terminal(&a, viewport);
    struct terminal *content = app_tabs_active(w);
    struct wsap_vtcore *t = terminal_session(content)->term;
    terminal_show_scrollbar(content);
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));
    assert(terminal_scrollbar_visible(content));
    assert(wsap_vtcore_scrollback(t).offset == 0);

    wui_tk_vec2i top = { .x = bar_point(w).x,
                            .y = terminal_widget(content)->bounds.y + 2 };
    assert(send_pointer(w, WUI_TK_POINTER_PRESS, top, 0, 0));
    assert(wui_tk_surface_captured(wui_tk_yasl_ui_surface(w)) == terminal_widget(content));
    assert(wsap_vtcore_scrollback(t).offset > 0);
    assert(terminal_scrollbar_visible(content));
    send_pointer(w, WUI_TK_POINTER_RELEASE, top, 0, 0);

    close_terminal_window(w, &a);
}

static void shown_bar_shift_and_secondary_press_reach_view_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 640, .y = 400 };
    wui_tk_yasl_window *w = open_scrolled_terminal(&a, viewport);
    struct terminal *content = app_tabs_active(w);
    wui_tk_widget *view = terminal_input_widget(content);
    struct wsap_vtcore *term = terminal_session(content)->term;
    terminal_show_scrollbar(content);
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));

    assert(send_pointer(w, WUI_TK_POINTER_PRESS, bar_point(w), 0, WUI_TK_UI_MOD_SHIFT));
    assert(wui_tk_surface_captured(wui_tk_yasl_ui_surface(w)) == view);
    assert(view_has_pointer(w, content));
    assert(wsap_vtcore_scrollback(term).offset == 0);
    send_pointer(w, WUI_TK_POINTER_RELEASE, bar_point(w), 0, WUI_TK_UI_MOD_SHIFT);
    assert(wui_tk_surface_captured(wui_tk_yasl_ui_surface(w)) == NULL);

    assert(send_pointer(w, WUI_TK_POINTER_PRESS, bar_point(w), 2, 0));
    assert(wui_tk_surface_captured(wui_tk_yasl_ui_surface(w)) != terminal_widget(content));
    assert(wsap_vtcore_scrollback(term).offset == 0);
    send_pointer(w, WUI_TK_POINTER_RELEASE, bar_point(w), 2, 0);
    wui_tk_yasl_menu_close(w);
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));

    const char mouse_on[] = "\x1b[?1000h\x1b[?1006h";
    wsap_vtcore_feed(term, mouse_on, strlen(mouse_on), 0);
    /* The mouse is reported to the program, so no local text selection. */
    assert(send_pointer(w, WUI_TK_POINTER_PRESS, (wui_tk_vec2i){ .x = 10, .y = 100 }, 0, 0));
    assert(!view_has_pointer(w, content));
    send_pointer(w, WUI_TK_POINTER_RELEASE, (wui_tk_vec2i){ .x = 10, .y = 100 }, 0, 0);

    close_terminal_window(w, &a);
}

static void bar_press_keeps_tab_focus_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 640, .y = 400 };
    wui_tk_yasl_window *w = open_scrolled_terminal(&a, viewport);
    struct app_tabs *tabs = app_tabs_of(w);
    assert(app_tabs_new(w));
    settle_tabbar(w, viewport);
    app_tabs_select(w, 0);
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));
    wui_tk_widget *bar = wui_tk_tabbar_widget(tabs->tabbar);
    struct terminal *content = app_tabs_active(w);

    wui_tk_surface_focus(wui_tk_yasl_ui_surface(w), bar);
    terminal_show_scrollbar(content);
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));
    assert(send_pointer(w, WUI_TK_POINTER_PRESS, bar_point(w), 0, 0));
    assert(wui_tk_surface_focused(wui_tk_yasl_ui_surface(w)) == bar);
    send_pointer(w, WUI_TK_POINTER_RELEASE, bar_point(w), 0, 0);

    terminal_hide_scrollbar(content);
    assert(send_pointer(w, WUI_TK_POINTER_PRESS, bar_point(w), 0, 0));
    assert(wui_tk_surface_focused(wui_tk_yasl_ui_surface(w)) == bar);
    send_pointer(w, WUI_TK_POINTER_RELEASE, bar_point(w), 0, 0);

    assert(send_pointer(w, WUI_TK_POINTER_PRESS, (wui_tk_vec2i){ .x = 10, .y = 100 }, 0, 0));
    assert(wui_tk_surface_focused(wui_tk_yasl_ui_surface(w)) == NULL);
    send_pointer(w, WUI_TK_POINTER_RELEASE, (wui_tk_vec2i){ .x = 10, .y = 100 }, 0, 0);

    close_terminal_window(w, &a);
}

static void wheel_over_bar_scrolls_view_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 640, .y = 400 };
    wui_tk_yasl_window *w = open_scrolled_terminal(&a, viewport);
    struct terminal *content = app_tabs_active(w);
    struct wsap_vtcore *t = terminal_session(content)->term;
    assert(!terminal_scrollbar_visible(content));

    wui_tk_ui_event wheel = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_SCROLL, .pos = bar_point(w), .scroll_lines = 3,
    }, 0);
    assert(wui_tk_surface_dispatch(wui_tk_yasl_ui_surface(w), &wheel));
    assert(wsap_vtcore_scrollback(t).offset == 3);
    assert(terminal_scrollbar_visible(content));

    close_terminal_window(w, &a);
}

/* The scrollbar belongs to the content. A tab change shows the bar state of
 * the content that becomes active. */
static void tab_change_hides_bar_test(void)
{
    struct test_app a;
    wui_tk_vec2i viewport = { .x = 640, .y = 400 };
    wui_tk_yasl_window *w = open_scrolled_terminal(&a, viewport);
    struct terminal *first = app_tabs_active(w);
    terminal_show_scrollbar(first);
    assert(terminal_scrollbar_visible(first));

    assert(app_tabs_new(w));
    struct terminal *second = app_tabs_active(w);
    assert(second != first);
    assert(!terminal_scrollbar_visible(second));
    terminal_show_scrollbar(second);
    assert(terminal_scrollbar_visible(second));

    app_tabs_select(w, 0);
    assert(app_tabs_active(w) == first);
    assert(!terminal_scrollbar_visible(second));

    close_terminal_window(w, &a);
}

int main(void)
{
    idle_window_requests_no_frame();
    composed_root_exists_test();
    chrome_is_in_widget_tree_test();
    layout_places_children_test();
    titlebar_overlay_strip_test();
    scale_change_with_titlebar_test();
    tabbar_scene_in_chrome_test();
    scrollbar_scene_in_chrome_test();
    palette_scene_at_rect_test();
    dispatch_reaches_tabbar_test();
    dispatch_reaches_term_view_test();
    primary_grid_press_selects_test();
    terminal_pointer_shape_test();
    surface_tick_reaches_tabbar_test();
    menu_level_fresh_bounds_test();
    palette_text_event_updates_query_test();
    focused_menu_level_key_test();
    menu_level_pointer_consumed_test();
    captured_pointer_translation_test();
    menu_hover_reaches_parent_test();
    inline_submenu_holds_focus_test();
    close_tab_releases_scrollbar_capture_test();
    closed_window_frees_queued_paste_test();
    right_press_reaches_term_view_test();
    hover_reveals_bar_in_every_mode_test();
    hidden_bar_press_reaches_view_test();
    shown_bar_press_scrolls_view_test();
    shown_bar_shift_and_secondary_press_reach_view_test();
    bar_press_keeps_tab_focus_test();
    wheel_over_bar_scrolls_view_test();
    tab_change_hides_bar_test();
    puts("PASS: window ui tree (composed root, popup surface lifecycle)");
    return 0;
}
