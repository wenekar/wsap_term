#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <wui_tk/audit.h>
#include <wui_tk/color.h>
#include <wui_tk/css.h>
#include <wui_tk/damage.h>
#include <wui_tk/geom.h>
#include <wui_tk/scene.h>
#include <wui_tk/str.h>
#include <wui_tk/view.h>
#include <wui_tk/widgets.h>
#include "app/style.h"
#include <wsap_vtcore/unicode/utf8.h>

#ifdef __APPLE__
#define TAB_BADGE "\xe2\x8c\x98"
#else
#define TAB_BADGE "^"
#endif

#define MAX_ACTIONS 256
#define MAX_TABS 64

static const wui_tk_css_scale_ctx SCALE = {
    .dpi_scale = 1, .cell_w = 8, .cell_h = 16,
};

struct fixture {
    wui_tk_surface surface;
    wui_tk_widget root;
    wui_tk_tabbar *tb;
    wui_tk_scene scene;
    wui_tk_vec2i origin;
    wui_tk_action log[MAX_ACTIONS];
    int n_log;
    bool take_tear_off;
    wui_tk_tab_label labels[MAX_TABS];
    char names[MAX_TABS][16];
};

static wui_tk_vec2i root_measure(const wui_tk_widget *widget,
                                    wui_tk_constraints constraints)
{
    struct fixture *f = widget->userdata;
    wui_tk_widget_measure(wui_tk_tabbar_widget(f->tb),
                      (wui_tk_constraints){ .max = constraints.max });
    return wui_tk_constraints_clamp(constraints, constraints.max);
}

static void root_layout(wui_tk_widget *widget, wui_tk_rect2i bounds)
{
    struct fixture *f = widget->userdata;
    wui_tk_widget *bar = wui_tk_tabbar_widget(f->tb);
    int h = bar->measured_size.y;
    if (h > bounds.height - f->origin.y)
        h = bounds.height - f->origin.y;
    wui_tk_widget_place(bar, wui_tk_rect2i_from_pos_size(
        wui_tk_vec2i_add(wui_tk_rect2i_pos(bounds), f->origin),
        (wui_tk_vec2i){ .x = bounds.width - f->origin.x, .y = h }));
}

static const wui_tk_widget_ops ROOT_OPS = {
    .name = "tabbar-test-root",
    .measure_px = root_measure,
    .layout_px = root_layout,
};

static bool on_action(wui_tk_widget *source, const wui_tk_action *action,
                      void *userdata)
{
    (void)source;
    struct fixture *f = userdata;
    if (f->n_log < MAX_ACTIONS)
        f->log[f->n_log++] = *action;
    if ((int)action->kind == (int)WUI_TK_TAB_ACTION_TEAR_OFF)
        return f->take_tear_off;
    return true;
}

static void setup_with(struct fixture *f, const wui_tk_css_sheet *sheet,
                       wui_tk_vec2i viewport, wui_tk_vec2i origin)
{
    *f = (struct fixture){ .origin = origin };
    wui_tk_widget_init(&f->root, &ROOT_OPS, f);
    f->tb = wui_tk_tabbar_new(&f->root);
    assert(f->tb);
    /* The app names the fallback title and the shortcut key of the platform.
       The tab bar holds no default text. */
    wui_tk_tabbar_set_empty_title(f->tb, "shell");
    wui_tk_tabbar_set_shortcut_prefix(f->tb, TAB_BADGE);
    wui_tk_widget_set_action_handler(wui_tk_tabbar_widget(f->tb), on_action, f);
    wui_tk_surface_set_sheet(&f->surface, sheet ? sheet : app_style_sheet());
    wui_tk_surface_set_scale(&f->surface, SCALE);
    wui_tk_surface_set_root(&f->surface, &f->root);
    wui_tk_surface_resize(&f->surface, viewport);
    wui_tk_surface_prepare(&f->surface);
}

static void teardown(struct fixture *f)
{
    wui_tk_surface_destroy(&f->surface);
    wui_tk_widget_destroy(&f->root);
    wui_tk_scene_destroy(&f->scene);
}

static void set_tabs(struct fixture *f, const wui_tk_tab_label *labels,
                     int n)
{
    wui_tk_tabbar_set_tabs(f->tb, labels, n);
    wui_tk_surface_prepare(&f->surface);
}

static void show(struct fixture *f, int n, int active)
{
    assert(n <= MAX_TABS);
    for (int i = 0; i < n; i++) {
        snprintf(f->names[i], sizeof(f->names[i]), "tab%d", i);
        f->labels[i] = (wui_tk_tab_label){
            .text = f->names[i], .active = i == active,
        };
    }
    set_tabs(f, f->labels, n);
}

static void setup(struct fixture *f, int n, int width)
{
    setup_with(f, NULL, (wui_tk_vec2i){ .x = width, .y = 300 },
               (wui_tk_vec2i){0});
    show(f, n, -1);
}

static bool tick(struct fixture *f, uint64_t now_ms)
{
    bool more = wui_tk_surface_tick(&f->surface, now_ms);
    wui_tk_surface_prepare(&f->surface);
    return more;
}

static bool pointer(struct fixture *f, wui_tk_pointer_kind kind,
                    wui_tk_vec2i pos, int button, uint64_t time_ms)
{
    wui_tk_ui_event e = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = kind, .pos = pos, .button = button,
    }, time_ms);
    bool handled = wui_tk_surface_dispatch(&f->surface, &e);
    wui_tk_surface_prepare(&f->surface);
    return handled;
}

static void press(struct fixture *f, wui_tk_vec2i pos, int button,
                  uint64_t time_ms)
{
    pointer(f, WUI_TK_POINTER_PRESS, pos, button, time_ms);
}

static void release(struct fixture *f, wui_tk_vec2i pos, uint64_t time_ms)
{
    pointer(f, WUI_TK_POINTER_RELEASE, pos, 0, time_ms);
}

static void motion(struct fixture *f, wui_tk_vec2i pos, uint64_t time_ms)
{
    pointer(f, WUI_TK_POINTER_MOTION, pos, 0, time_ms);
}

static void click(struct fixture *f, wui_tk_vec2i pos, uint64_t time_ms)
{
    press(f, pos, 0, time_ms);
    release(f, pos, time_ms + 16);
}

static void clear_log(struct fixture *f)
{
    f->n_log = 0;
}

static int count(const struct fixture *f, int kind)
{
    int n = 0;
    for (int i = 0; i < f->n_log; i++)
        if ((int)f->log[i].kind == kind)
            n++;
    return n;
}

static const wui_tk_action *last(const struct fixture *f, int kind)
{
    for (int i = f->n_log - 1; i >= 0; i--)
        if ((int)f->log[i].kind == kind)
            return &f->log[i];
    return NULL;
}

static bool logged_index(const struct fixture *f, int index)
{
    for (int i = 0; i < f->n_log; i++)
        if (f->log[i].index == index)
            return true;
    return false;
}

static wui_tk_widget *bar(struct fixture *f)
{
    return wui_tk_tabbar_widget(f->tb);
}

static wui_tk_rect2i tab_rect(const struct fixture *f, int index)
{
    wui_tk_rect2i r;
    assert(wui_tk_tabbar_tab_rect(f->tb, index, &r));
    return r;
}

static wui_tk_rect2i close_rect(const struct fixture *f, int index)
{
    wui_tk_rect2i r;
    assert(wui_tk_tabbar_close_rect(f->tb, index, &r));
    return r;
}

static wui_tk_rect2i new_tab_rect(const struct fixture *f)
{
    wui_tk_rect2i r;
    assert(wui_tk_tabbar_new_tab_rect(f->tb, &r));
    return r;
}

static wui_tk_vec2i center(wui_tk_rect2i r)
{
    return (wui_tk_vec2i){ .x = r.x + r.width / 2, .y = r.y + r.height / 2 };
}

static wui_tk_vec2i at(wui_tk_rect2i r, int dx, int dy)
{
    return (wui_tk_vec2i){ .x = r.x + dx, .y = r.y + dy };
}

static const wui_tk_scene *build(struct fixture *f)
{
    assert(wui_tk_surface_build_scene(&f->surface, &f->scene) == WUI_TK_OK);
    assert(wui_tk_scene_is_valid(&f->scene));
    return &f->scene;
}

static int lint(struct fixture *f)
{
    wui_tk_debug_view view = {
        .name = "tabbar", .root = &f->root, .surface = &f->surface,
        .scene = &f->scene,
    };
    wui_tk_debug_lint findings[16];
    return wui_tk_debug_lint_scene(&view, findings, 16);
}

static bool find_part(struct fixture *f, const char *name, int index,
                      wui_tk_rect2i *out)
{
    wui_tk_debug_parts parts = {0};
    wui_tk_debug_collect_parts(bar(f), &parts);
    bool found = false;
    for (int i = 0; i < parts.n && !found; i++) {
        if (!strcmp(parts.items[i].name, name) &&
            parts.items[i].index == index) {
            *out = parts.items[i].rect;
            found = true;
        }
    }
    wui_tk_debug_parts_free(&parts);
    return found;
}

static bool is_fill(const wui_tk_scene_op *op)
{
    return op->kind == WUI_TK_OP_RECT;
}

static uint32_t first_rect_color(const wui_tk_scene *scene)
{
    for (uint32_t i = 0; i < scene->op_count; i++)
        if (is_fill(&scene->ops[i]))
            return wui_tk_color_to_argb32(scene->ops[i].color0);
    return 0;
}

/* Returns the first icon stroke that the scene draws inside `box`, or NULL. */
static const wui_tk_scene_op *find_icon(const wui_tk_scene *scene,
                                        wui_tk_rect2i box)
{
    for (uint32_t i = 0; i < scene->op_count; i++)
        if (scene->ops[i].kind == WUI_TK_OP_PATH &&
            wui_tk_rect2i_contains(box, center(scene->ops[i].bounds_px)))
            return &scene->ops[i];
    return NULL;
}

/* Returns the fill that covers exactly `box`, or NULL. */
static const wui_tk_scene_op *find_fill(const wui_tk_scene *scene,
                                        wui_tk_rect2i box)
{
    for (uint32_t i = 0; i < scene->op_count; i++)
        if (is_fill(&scene->ops[i]) &&
            wui_tk_rect2i_eq(scene->ops[i].bounds_px, box))
            return &scene->ops[i];
    return NULL;
}

static bool scene_has_color(const wui_tk_scene *scene, uint32_t color)
{
    for (uint32_t i = 0; i < scene->op_count; i++)
        if ((is_fill(&scene->ops[i]) ||
             scene->ops[i].kind == WUI_TK_OP_CIRCLE) &&
            wui_tk_color_to_argb32(scene->ops[i].color0) == color)
            return true;
    return false;
}

static const wui_tk_scene_op *find_text(const wui_tk_scene *scene,
                                        const char *s)
{
    size_t len = strlen(s);
    for (uint32_t i = 0; i < scene->op_count; i++) {
        const wui_tk_scene_op *op = &scene->ops[i];
        wui_tk_str txt = wui_tk_scene_op_text(scene, op);
        if (op->kind == WUI_TK_OP_GRID_TEXT && txt.len == len &&
            !memcmp(txt.data, s, len))
            return op;
    }
    return NULL;
}

static int count_ops(const wui_tk_scene *scene, wui_tk_scene_op_kind kind)
{
    int n = 0;
    for (uint32_t i = 0; i < scene->op_count; i++)
        if (scene->ops[i].kind == kind)
            n++;
    return n;
}

static int count_separators(const wui_tk_scene *scene, uint32_t color)
{
    int n = 0;
    for (uint32_t i = 0; i < scene->op_count; i++)
        if (scene->ops[i].kind == WUI_TK_OP_RECT &&
            wui_tk_color_to_argb32(scene->ops[i].color0) == color &&
            scene->ops[i].bounds_px.width == 1)
            n++;
    return n;
}

static wui_tk_rect2i settled_rect(int n, int width, int index)
{
    struct fixture f;
    setup(&f, n, width);
    wui_tk_rect2i r = tab_rect(&f, index);
    teardown(&f);
    return r;
}

static void open_tab(struct fixture *f, int slot, int n_after, uint64_t now_ms)
{
    assert(wui_tk_tabbar_insert_tab(f->tb, slot));
    show(f, n_after, -1);
    assert(wui_tk_tabbar_begin_open(f->tb, slot, now_ms));
    wui_tk_surface_prepare(&f->surface);
}

static bool near(int a, int b)
{
    return a >= b - 1 && a <= b + 1;
}

static void parse_sheet(wui_tk_css_sheet *sheet, const char *css)
{
    *sheet = (wui_tk_css_sheet){0};
    assert(wui_tk_css_parse(sheet, wui_tk_cstr(css)) == WUI_TK_OK);
}

static void expect_action(const struct fixture *f, int kind, int index)
{
    assert(f->n_log == 1 && (int)f->log[0].kind == kind &&
           f->log[0].index == index);
}

static void expect_action_id(const struct fixture *f, int kind, int id, int index)
{
    assert(f->n_log == 1 && (int)f->log[0].kind == kind &&
           f->log[0].id == id && f->log[0].index == index);
}

static bool key_press(struct fixture *f, wui_tk_ui_key key, uint64_t time_ms)
{
    wui_tk_ui_event ev = wui_tk_ui_event_key((wui_tk_key_event){
        .key = key, .action = WUI_TK_UI_KEY_PRESS,
    }, time_ms);
    return wui_tk_surface_dispatch(&f->surface, &ev);
}

static uint64_t tick_to_idle(struct fixture *f, uint64_t t)
{
    while (tick(f, t))
        t += 16;
    return t;
}

/* A theme sheet starts on the core rules and the app rules, and then
 * overrides them. */
static void css_theme_drives_layout_and_scene(void)
{
    wui_tk_css_sheet sheet = {0};
    assert(wui_tk_css_sheet_append(&sheet, app_style_sheet()) == WUI_TK_OK);
    assert(wui_tk_css_parse(&sheet, wui_tk_cstr(".tab-bar { height: 24px; padding: 2px 6px; gap: 4px;"
        " background: #101820; border-color: #304050; }"
        ".tab { height: 18px; background: #203040; color: #90a0b0;"
        " border-radius: 3px; padding: 0 8px; }"
        ".tab.active { background: #405060; color: #ffffff; }"
        ".tab-close { width: 10px; height: 10px; color: #708090; }"
        ".tab-close:hover { background: #ff0000; }")) == WUI_TK_OK);

    struct fixture f;
    setup_with(&f, &sheet, (wui_tk_vec2i){ .x = 220, .y = 100 },
               (wui_tk_vec2i){0});
    show(&f, 1, 0);
    assert(wui_tk_tabbar_height(f.tb) == 0);
    const wui_tk_tab_label labels[] = {
        {.text = "one", .active = false}, {.text = "two", .active = true},
    };
    set_tabs(&f, labels, 2);
    assert(wui_tk_tabbar_height(f.tb) == 24);
    assert(bar(&f)->bounds.height == 24);

    wui_tk_rect2i first = tab_rect(&f, 0), second = tab_rect(&f, 1);
    assert(first.x == 6 && first.y == 3 && first.width == 90 && first.height == 18);
    assert(second.x == 100 && second.y == 3 && second.width == 90 && second.height == 18);
    wui_tk_rect2i close = close_rect(&f, 0);
    assert(close.width == 10 && close.height == 10);
    wui_tk_rect2i nr = new_tab_rect(&f);
    assert(nr.x == wui_tk_rect2i_end(second).x + 4);

    const wui_tk_scene *scene = build(&f);
    assert(scene->op_count > 4);
    assert(first_rect_color(scene) == 0xFF101820u);
    assert(scene_has_color(scene, 0xFF405060u));
    assert(scene_has_color(scene, 0xFF203040u));
    assert(find_text(scene, "one") && find_text(scene, "two"));
    assert(lint(&f) == 0);

    wui_tk_rect2i part;
    assert(find_part(&f, "bar", -1, &part));
    assert(wui_tk_rect2i_eq(part, (wui_tk_rect2i){ .width = 220, .height = 24 }));
    assert(find_part(&f, "tab", 0, &part) && wui_tk_rect2i_eq(part, first));
    assert(find_part(&f, "tab", 1, &part) && wui_tk_rect2i_eq(part, second));
    assert(find_part(&f, "tab-close", 0, &part) && wui_tk_rect2i_eq(part, close));
    assert(find_part(&f, "tab-new", -1, &part) && wui_tk_rect2i_eq(part, nr));

    click(&f, at(close, 1, 1), 1000);
    expect_action(&f, WUI_TK_ACTION_CLOSE, 0);
    clear_log(&f);
    click(&f, at(second, 1, 1), 1100);
    expect_action(&f, WUI_TK_ACTION_ACTIVATE, 1);
    clear_log(&f);
    click(&f, (wui_tk_vec2i){ .x = nr.x + 2, .y = second.y + 1 }, 1200);
    expect_action_id(&f, WUI_TK_ACTION_ACTIVATE, WUI_TK_TABBAR_NEW_TAB, -1);
    teardown(&f);
    wui_tk_css_sheet_destroy(&sheet);
}

static void tabbar_edge_cases(void)
{
    struct fixture f;
    setup(&f, 0, 200);
    wui_tk_rect2i r;
    assert(wui_tk_tabbar_height(f.tb) == 0);
    assert(!wui_tk_tabbar_tab_rect(f.tb, 0, &r));
    assert(!wui_tk_tabbar_close_rect(f.tb, 0, &r));
    assert(!wui_tk_tabbar_new_tab_rect(f.tb, &r));

    show(&f, 1, 0);
    assert(wui_tk_tabbar_height(f.tb) == 0);
    click(&f, (wui_tk_vec2i){ .x = 50, .y = 10 }, 1000);
    assert(f.n_log == 0);

    show(&f, 2, 0);
    assert(!wui_tk_tabbar_tab_rect(f.tb, -1, &r));
    assert(!wui_tk_tabbar_tab_rect(f.tb, 2, &r));
    assert(!wui_tk_tabbar_close_rect(f.tb, -1, &r));
    assert(!wui_tk_tabbar_close_rect(f.tb, 2, &r));
    static const wui_tk_vec2i misses[] = {
        { .x = -5, .y = 10 }, { .x = 500, .y = 10 },
        { .x = 50, .y = -5 }, { .x = 50, .y = 100 },
    };
    for (size_t i = 0; i < sizeof(misses) / sizeof(misses[0]); i++)
        click(&f, misses[i], 1100);
    assert(f.n_log == 0);
    teardown(&f);

    setup(&f, 16, 320);
    show(&f, 16, 3);
    build(&f);
    for (int i = 0; i < 16; i++) {
        r = tab_rect(&f, i);
        assert(r.width > 0 && r.height > 0);
        clear_log(&f);
        click(&f, center(r), 2000 + (uint64_t)i * 100);
        assert(f.n_log == 1 && f.log[0].index == i);
        assert(f.log[0].kind == WUI_TK_ACTION_ACTIVATE ||
               f.log[0].kind == WUI_TK_ACTION_CLOSE);
    }
    teardown(&f);
}

static void tab_click_and_close_activation(void)
{
    struct fixture f;
    setup(&f, 3, 400);
    click(&f, center(tab_rect(&f, 0)), 1000);
    expect_action(&f, WUI_TK_ACTION_ACTIVATE, 0);
    clear_log(&f);
    click(&f, center(close_rect(&f, 1)), 1100);
    expect_action(&f, WUI_TK_ACTION_CLOSE, 1);
    clear_log(&f);
    press(&f, center(close_rect(&f, 1)), 0, 1200);
    expect_action(&f, WUI_TK_ACTION_CLOSE, 1);
    assert(wui_tk_surface_captured(&f.surface) == NULL);
    clear_log(&f);
    press(&f, center(new_tab_rect(&f)), 0, 1300);
    expect_action_id(&f, WUI_TK_ACTION_ACTIVATE, WUI_TK_TABBAR_NEW_TAB, -1);
    assert(wui_tk_surface_captured(&f.surface) == NULL);
    clear_log(&f);
    press(&f, at(tab_rect(&f, 2), 5, 5), 1, 1400);
    expect_action(&f, WUI_TK_ACTION_CLOSE, 2);
    assert(wui_tk_surface_captured(&f.surface) == NULL);
    teardown(&f);
}

static void tabbar_keyboard_navigation_test(void)
{
    struct fixture f;
    setup(&f, 3, 400);
    show(&f, 3, 0);

    wui_tk_surface_focus(&f.surface, wui_tk_tabbar_widget(f.tb));
    clear_log(&f);

    assert(key_press(&f, WUI_TK_UI_KEY_RIGHT, 100));
    assert(f.n_log == 0);
    assert(key_press(&f, WUI_TK_UI_KEY_ENTER, 200));
    expect_action(&f, WUI_TK_ACTION_ACTIVATE, 1);
    teardown(&f);
}

static void tabbar_key_requests_frame_test(void)
{
    struct fixture f;
    setup(&f, 3, 400);
    show(&f, 3, 0);
    wui_tk_surface_focus(&f.surface, wui_tk_tabbar_widget(f.tb));
    wui_tk_surface_take_frame_request(&f.surface);

    assert(key_press(&f, WUI_TK_UI_KEY_RIGHT, 100));
    assert(wui_tk_surface_frame_pending(&f.surface));
    wui_tk_surface_take_frame_request(&f.surface);

    assert(key_press(&f, WUI_TK_UI_KEY_ESCAPE, 200));
    assert(wui_tk_surface_focused(&f.surface) == NULL);
    assert(wui_tk_surface_frame_pending(&f.surface));
    teardown(&f);
}

static void close_hover_crossfade_is_visible(void)
{
    struct fixture f;
    setup(&f, 2, 220);
    show(&f, 2, 0);
    const wui_tk_scene *scene = build(&f);
    wui_tk_rect2i close = close_rect(&f, 0);
    assert(find_text(scene, TAB_BADGE "1"));
    assert(!find_icon(scene, close));

    motion(&f, center(close), 1000);
    assert(last(&f, WUI_TK_ACTION_HIGHLIGHT)->index == 0);
    assert(tick(&f, 1075));
    /* The close mark crossfades and the tab background fades. */
    assert(tick(&f, 1200));
    assert(!tick(&f, 1300));
    scene = build(&f);
    assert(find_icon(scene, close));
    assert(!find_text(scene, TAB_BADGE "1"));
    assert(scene_has_color(scene, 0xFFF38BA8u));

    motion(&f, (wui_tk_vec2i){ .x = 100, .y = 200 }, 2000);
    assert(last(&f, WUI_TK_ACTION_HIGHLIGHT)->index == -1);
    assert(tick(&f, 2075));
    assert(tick(&f, 2200));
    assert(!tick(&f, 2300));
    scene = build(&f);
    assert(find_text(scene, TAB_BADGE "1"));
    assert(!find_icon(scene, close));
    teardown(&f);
}

/* The hover color of a tab fades in over the transition-duration of the tab
 * part. */
static void tab_hover_fades_over_the_transition(void)
{
    wui_tk_css_sheet sheet;
    parse_sheet(&sheet, ".tab-bar { height: 24px; padding: 4px; gap: 4px; }"
        ".tab { background: #202020; transition-duration: 200ms; }"
        ".tab:hover { background: #E0E0E0; }");
    struct fixture f;
    setup_with(&f, &sheet, (wui_tk_vec2i){ .x = 400, .y = 100 },
               (wui_tk_vec2i){0});
    show(&f, 2, 0);

    motion(&f, center(tab_rect(&f, 1)), 1000);
    /* The fade asks for the next frame. */
    assert(tick(&f, 1000));
    const wui_tk_scene *scene = build(&f);
    assert(!scene_has_color(scene, 0xFFE0E0E0));

    /* Halfway, the tab paints a color between the two. */
    assert(tick(&f, 1100));
    scene = build(&f);
    bool blended = false;
    for (uint32_t i = 0; i < scene->op_count; i++) {
        uint32_t c = wui_tk_color_to_argb32(scene->ops[i].color0);
        if (scene->ops[i].kind != WUI_TK_OP_RECT ||
            scene->ops[i].corner_radii[0] <= 0.0f || (c >> 24) != 0xFF)
            continue;
        uint32_t r = (c >> 16) & 0xFF;
        if (r > 0x20 && r < 0xE0)
            blended = true;
    }
    assert(blended);

    /* The fade ends at the duration. */
    assert(!tick(&f, 1200));
    scene = build(&f);
    assert(scene_has_color(scene, 0xFFE0E0E0));

    /* A tab that the pointer leaves fades back over the same duration. The
     * background must not snap to the idle color, so the tab keeps a color
     * between the hover color and the idle color. */
    wui_tk_rect2i hot = tab_rect(&f, 1);
    motion(&f, (wui_tk_vec2i){ .x = 2, .y = 90 }, 1200);
    assert(tick(&f, 1200));
    assert(tick(&f, 1300));
    scene = build(&f);
    uint32_t fresh = 0;
    for (uint32_t i = 0; i < scene->op_count; i++) {
        const wui_tk_scene_op *op = &scene->ops[i];
        if (op->kind == WUI_TK_OP_RECT && op->corner_radii[0] > 0.0f &&
            wui_tk_rect2i_contains(op->bounds_px,
                (wui_tk_vec2i){ .x = hot.x + hot.width / 2,
                                   .y = hot.y + hot.height / 2 }))
            fresh = wui_tk_color_to_argb32(op->color0);
    }
    uint32_t red = (fresh >> 16) & 0xFF;
    assert(red > 0x20 && red < 0xE0);
    teardown(&f);
    wui_tk_css_sheet_destroy(&sheet);
}

static void hover_and_active_styling_in_scene(void)
{
    struct fixture f;
    setup(&f, 2, 400);
    const wui_tk_tab_label labels[] = {
        {.text = "a", .active = true}, {.text = "b", .active = false},
    };
    set_tabs(&f, labels, 2);
    motion(&f, center(tab_rect(&f, 1)), 1000);
    expect_action(&f, WUI_TK_ACTION_HIGHLIGHT, 1);
    /* The hover color fades in over the 300 ms of the default sheet. */
    assert(!tick(&f, 1300));

    const wui_tk_scene *scene = build(&f);
    assert(scene_has_color(scene, 0xFF45475Au));
    assert(scene_has_color(scene, 0xFF313244u));
    const wui_tk_scene_op *a = find_text(scene, "a");
    const wui_tk_scene_op *b = find_text(scene, "b");
    assert(a && (a->grid_text.flags & WUI_TK_GRID_TEXT_BOLD));
    assert(b && !(b->grid_text.flags & WUI_TK_GRID_TEXT_BOLD));
    teardown(&f);
}

static void height_scales_with_dpi(void)
{
    struct fixture f;
    setup(&f, 2, 400);
    int base = wui_tk_tabbar_height(f.tb);
    assert(base > 0 && bar(&f)->bounds.height == base);

    wui_tk_surface_set_scale(&f.surface, (wui_tk_css_scale_ctx){
        .dpi_scale = 2, .cell_w = 16, .cell_h = 32,
    });
    wui_tk_surface_prepare(&f.surface);
    assert(wui_tk_tabbar_height(f.tb) > base);
    assert(bar(&f)->bounds.height == wui_tk_tabbar_height(f.tb));

    wui_tk_css_sheet sheet;
    parse_sheet(&sheet, ".tab-bar { height: 10px; }");
    wui_tk_surface_set_sheet(&f.surface, &sheet);
    wui_tk_surface_prepare(&f.surface);
    assert(wui_tk_tabbar_height(f.tb) == 20);
    assert(bar(&f)->bounds.height == 20);
    teardown(&f);
    wui_tk_css_sheet_destroy(&sheet);
}

static void restyled_bar_repaints_test(void)
{
    struct fixture f;
    setup(&f, 2, 400);
    show(&f, 2, 0);
    assert(first_rect_color(build(&f)) != 0xFF0A0B0Cu);

    wui_tk_tabbar_set_bg_color(f.tb, wui_tk_color_from_argb32(0xFF0A0B0Cu));
    wui_tk_surface_prepare(&f.surface);
    assert(first_rect_color(build(&f)) == 0xFF0A0B0Cu);

    wui_tk_css_sheet sheet;
    parse_sheet(&sheet, ".tab-bar { height: 24px; background: #204060; }"
        ".tab { background: #304050; }");
    wui_tk_surface_set_sheet(&f.surface, &sheet);
    wui_tk_surface_prepare(&f.surface);
    const wui_tk_scene *scene = build(&f);
    assert(first_rect_color(scene) == 0xFF204060u);
    assert(scene_has_color(scene, 0xFF304050u));
    teardown(&f);
    wui_tk_css_sheet_destroy(&sheet);
}

static void bg_color_requests_frame_test(void)
{
    struct fixture f;
    setup(&f, 2, 400);
    show(&f, 2, 0);
    build(&f);
    wui_tk_surface_take_frame_request(&f.surface);
    assert(!wui_tk_surface_frame_pending(&f.surface));

    wui_tk_tabbar_set_bg_color(f.tb, wui_tk_color_from_argb32(0xFF0A0B0Cu));
    assert(wui_tk_surface_frame_pending(&f.surface));
    wui_tk_surface_take_frame_request(&f.surface);
    wui_tk_surface_prepare(&f.surface);
    assert(first_rect_color(build(&f)) == 0xFF0A0B0Cu);
    teardown(&f);
}

static void sheet_swap_relayouts_bar_test(void)
{
    wui_tk_css_sheet tall, high;
    parse_sheet(&tall, ".tab-bar { height: 24px; padding: 4px; } .tab { height: 100px; }");
    parse_sheet(&high, ".tab-bar { height: 40px; padding: 4px; } .tab { height: 100px; }");
    struct fixture f;
    setup_with(&f, &tall, (wui_tk_vec2i){ .x = 400, .y = 300 },
               (wui_tk_vec2i){0});
    show(&f, 2, 0);
    assert(bar(&f)->bounds.height == 24);
    assert(tab_rect(&f, 0).height == 16);

    wui_tk_surface_set_sheet(&f.surface, &high);
    wui_tk_surface_prepare(&f.surface);
    assert(wui_tk_tabbar_height(f.tb) == 40);
    assert(bar(&f)->bounds.height == 40);
    assert(tab_rect(&f, 0).height == 32);
    wui_tk_rect2i part;
    assert(find_part(&f, "bar", -1, &part) && part.height == 40);
    assert(lint(&f) == 0);
    teardown(&f);
    wui_tk_css_sheet_destroy(&high);
    wui_tk_css_sheet_destroy(&tall);
}

struct restyle_on_highlight {
    struct fixture *f;
    const wui_tk_css_sheet *next;
    wui_tk_rect2i tab_after;
};

static bool restyle_on_highlight(wui_tk_widget *source,
                                 const wui_tk_action *action,
                                 void *userdata)
{
    (void)source;
    struct restyle_on_highlight *r = userdata;
    if (action->kind == WUI_TK_ACTION_HIGHLIGHT && r->next) {
        wui_tk_surface_set_sheet(&r->f->surface, r->next);
        r->next = NULL;
        bool ok = wui_tk_tabbar_tab_rect(r->f->tb, 1, &r->tab_after);
        assert(ok);
    }
    return true;
}

static void host_restyle_during_motion_test(void)
{
    wui_tk_css_sheet tall, low;
    parse_sheet(&tall, ".tab-bar { height: 24px; }");
    parse_sheet(&low, ".tab-bar { height: 10px; }");
    struct fixture f;
    setup_with(&f, &tall, (wui_tk_vec2i){ .x = 400, .y = 300 },
               (wui_tk_vec2i){0});
    show(&f, 2, 0);
    struct restyle_on_highlight r = { .f = &f, .next = &low };
    wui_tk_widget_set_action_handler(bar(&f), restyle_on_highlight, &r);

    bool handled = pointer(&f, WUI_TK_POINTER_MOTION, center(tab_rect(&f, 1)),
                           0, 1000);
    assert(r.next == NULL);
    assert(wui_tk_tabbar_height(f.tb) == 10);
    assert(r.tab_after.height > 0);
    assert(!handled);
    teardown(&f);
    wui_tk_css_sheet_destroy(&low);
    wui_tk_css_sheet_destroy(&tall);
}

static void last_tab_claims_trailing_space(void)
{
    struct fixture f;
    setup(&f, 2, 1200);
    wui_tk_rect2i last_tab = tab_rect(&f, 1);
    wui_tk_rect2i close = close_rect(&f, 1);
    assert(last_tab.width > 0);

    int y = last_tab.y + last_tab.height / 2;
    uint64_t t = 1000;
    for (int x = last_tab.x; x < wui_tk_rect2i_end(last_tab).x; x += 17) {
        clear_log(&f);
        click(&f, (wui_tk_vec2i){ .x = x, .y = y }, t += 100);
        assert(f.n_log == 1 && f.log[0].index == 1);
    }
    clear_log(&f);
    click(&f, center(close), t += 100);
    expect_action(&f, WUI_TK_ACTION_CLOSE, 1);

    clear_log(&f);
    click(&f, (wui_tk_vec2i){ .x = wui_tk_rect2i_end(last_tab).x, .y = y }, t + 100);
    assert(!logged_index(&f, 1));
    teardown(&f);
}

static void text_runs_stay_on_codepoint_boundaries(void)
{
    const char *title = "\xe9\x85\x8d\xe7\xbd\xae \xc3\xa9" "diteur \xe2\x80\x94 log";
    const wui_tk_tab_label labels[] = {
        {.text = title, .active = true}, {.text = "caf\xc3\xa9", .active = false},
    };
    struct fixture f;
    setup(&f, 0, 220);
    set_tabs(&f, labels, 2);
    motion(&f, center(close_rect(&f, 1)), 1000);
    assert(tick(&f, 1075));

    const wui_tk_scene *scene = build(&f);
    int runs = 0;
    const wui_tk_scene_op *label = NULL;
    for (uint32_t i = 0; i < scene->op_count; i++) {
        const wui_tk_scene_op *op = &scene->ops[i];
        if (op->kind != WUI_TK_OP_GRID_TEXT)
            continue;
        if (!label)
            label = op;
        wui_tk_str txt = wui_tk_scene_op_text(scene, op);
        assert(txt.data);
        for (uint32_t off = 0; off < txt.len;) {
            uint32_t cp;
            int n = wsap_vtcore_utf8_decode_one(txt.data + off, txt.len - off, &cp);
            assert(n > 0);
            off += (uint32_t)n;
        }
        runs++;
    }
    assert(runs >= 3);
    wui_tk_str label_txt = label ? wui_tk_scene_op_text(scene, label) : (wui_tk_str){0};
    assert(label && label_txt.len > 0 && label_txt.len < strlen(title));
    assert(!memcmp(label_txt.data, title, label_txt.len));
    teardown(&f);
}

static void tabbar_drag_sort_detach_attach_test(void)
{
    struct fixture f;
    setup(&f, 3, 400);
    show(&f, 3, 1);
    wui_tk_rect2i r0 = tab_rect(&f, 0), r1 = tab_rect(&f, 1);
    wui_tk_vec2i to = at(r1, 10, 5);

    press(&f, at(r0, 10, 5), 0, 50);
    expect_action(&f, WUI_TK_ACTION_ACTIVATE, 0);
    assert(!wui_tk_tabbar_is_dragging(f.tb));
    assert(wui_tk_surface_captured(&f.surface) == bar(&f));
    motion(&f, at(r0, 12, 6), 60);
    assert(!wui_tk_tabbar_is_dragging(f.tb));
    assert(count(&f, WUI_TK_TAB_ACTION_DRAG) == 0);

    motion(&f, to, 70);
    assert(wui_tk_tabbar_is_dragging(f.tb));
    const wui_tk_action *drag = last(&f, WUI_TK_TAB_ACTION_DRAG);
    assert(drag && drag->id == WUI_TK_TAB_DRAG_REORDER && drag->index == 0);
    assert(wui_tk_vec2i_eq(drag->pos, to));
    assert(count(&f, WUI_TK_TAB_ACTION_TEAR_OFF) == 0);

    assert(tick(&f, 100));
    const wui_tk_scene *scene = build(&f);
    bool displaced = false;
    for (uint32_t i = 0; i < scene->op_count; i++) {
        const wui_tk_scene_op *op = &scene->ops[i];
        if (is_fill(op) && op->bounds_px.width == r1.width &&
            op->bounds_px.height == r1.height &&
            op->bounds_px.x < r1.x && op->bounds_px.x >= r0.x)
            displaced = true;
    }
    assert(displaced);

    release(&f, to, 120);
    assert(count(&f, WUI_TK_TAB_ACTION_MOVE) == 1);
    const wui_tk_action *move = last(&f, WUI_TK_TAB_ACTION_MOVE);
    assert(move && move->index == 0 && move->arg == 1);
    assert(!wui_tk_tabbar_is_dragging(f.tb));
    assert(wui_tk_surface_captured(&f.surface) == NULL);

    clear_log(&f);
    press(&f, at(r1, 5, 5), 0, 200);
    wui_tk_vec2i far = { .x = r1.x + 10, .y = 100 };
    motion(&f, far, 210);
    assert(wui_tk_tabbar_is_dragging(f.tb));
    drag = last(&f, WUI_TK_TAB_ACTION_DRAG);
    assert(drag && drag->index == 1 && drag->id == WUI_TK_TAB_DRAG_DETACH);
    assert(wui_tk_vec2i_eq(drag->pos, far));
    assert(last(&f, WUI_TK_TAB_ACTION_TEAR_OFF)->index == 1);
    assert(wui_tk_surface_captured(&f.surface) == bar(&f));
    release(&f, far, 220);
    assert(count(&f, WUI_TK_TAB_ACTION_MOVE) == 1);
    move = last(&f, WUI_TK_TAB_ACTION_MOVE);
    assert(move && move->index == 1 && move->arg == -1 && move->pos.x == 5);
    assert(wui_tk_surface_captured(&f.surface) == NULL);

    wui_tk_tabbar_set_external_drag(f.tb, true,
        (wui_tk_vec2i){ .x = r1.x + 10, .y = 10 });
    assert(wui_tk_tabbar_external_slot(f.tb) >= 0);
    wui_tk_tabbar_set_external_drag(f.tb, true,
        (wui_tk_vec2i){ .x = r1.x + 10, .y = 100 });
    assert(wui_tk_tabbar_external_slot(f.tb) == -1);
    wui_tk_tabbar_set_external_drag(f.tb, true,
        (wui_tk_vec2i){ .x = -1, .y = 10 });
    assert(wui_tk_tabbar_external_slot(f.tb) == -1);
    wui_tk_tabbar_set_external_drag(f.tb, false, (wui_tk_vec2i){0});
    assert(wui_tk_tabbar_external_slot(f.tb) == -1);
    teardown(&f);
}

/* A tab drag reports kinds that the core action enum does not define, so no
 * core handler can take them for its own. */
static void tab_actions_stay_out_of_the_core_kinds(void)
{
    struct fixture f;
    setup(&f, 3, 400);
    show(&f, 3, 1);
    wui_tk_rect2i r0 = tab_rect(&f, 0), r1 = tab_rect(&f, 1);

    press(&f, at(r0, 10, 5), 0, 50);
    motion(&f, at(r1, 10, 5), 60);
    motion(&f, (wui_tk_vec2i){ .x = r1.x + 10, .y = 100 }, 70);
    assert(count(&f, WUI_TK_TAB_ACTION_DRAG) > 0);
    assert(count(&f, WUI_TK_TAB_ACTION_TEAR_OFF) > 0);

    for (int i = 0; i < f.n_log; i++) {
        int kind = (int)f.log[i].kind;
        assert(kind < WUI_TK_ACTION_USER || kind >= WUI_TK_TAB_ACTION_MOVE);
        if (kind < WUI_TK_ACTION_USER) {
            assert(kind == WUI_TK_ACTION_ACTIVATE || kind == WUI_TK_ACTION_CHANGE ||
                   kind == WUI_TK_ACTION_HIGHLIGHT || kind == WUI_TK_ACTION_CLOSE ||
                   kind == WUI_TK_ACTION_MENU || kind == WUI_TK_ACTION_NONE);
        }
    }
    assert((int)WUI_TK_TAB_ACTION_DRAG != (int)WUI_TK_ACTION_MENU);
    release(&f, (wui_tk_vec2i){ .x = r1.x + 10, .y = 100 }, 80);
    teardown(&f);
}

static void sideways_exit_detaches_test(void)
{
    struct fixture f;
    setup_with(&f, NULL, (wui_tk_vec2i){ .x = 600, .y = 400 },
               (wui_tk_vec2i){0});
    show(&f, 3, 0);
    wui_tk_vec2i grab = at(tab_rect(&f, 2), 10, 5);
    press(&f, grab, 0, 1000);

    motion(&f, (wui_tk_vec2i){ .x = 595, .y = grab.y }, 1010);
    assert(last(&f, WUI_TK_TAB_ACTION_DRAG)->id == WUI_TK_TAB_DRAG_REORDER);
    motion(&f, (wui_tk_vec2i){ .x = 640, .y = grab.y }, 1020);
    assert(last(&f, WUI_TK_TAB_ACTION_DRAG)->id == WUI_TK_TAB_DRAG_DETACH);
    motion(&f, (wui_tk_vec2i){ .x = 595, .y = grab.y }, 1030);
    assert(last(&f, WUI_TK_TAB_ACTION_DRAG)->id == WUI_TK_TAB_DRAG_REORDER);
    motion(&f, (wui_tk_vec2i){ .x = -40, .y = grab.y }, 1040);
    assert(last(&f, WUI_TK_TAB_ACTION_DRAG)->id == WUI_TK_TAB_DRAG_DETACH);
    wui_tk_surface_cancel_capture(&f.surface);
    teardown(&f);
}

static void external_drag_reveals_single_tab_target_test(void)
{
    struct fixture f;
    setup(&f, 1, 400);
    assert(wui_tk_tabbar_steady_height(f.tb) == 0);
    assert(wui_tk_tabbar_height(f.tb) == 0);

    wui_tk_tabbar_set_external_drag(f.tb, true,
        (wui_tk_vec2i){ .x = 200, .y = 10 });
    wui_tk_surface_prepare(&f.surface);
    assert(wui_tk_tabbar_external_slot(f.tb) >= 0);
    assert(wui_tk_tabbar_steady_height(f.tb) == 0);
    tick(&f, 1000);
    tick(&f, 1300);
    int full = wui_tk_tabbar_height(f.tb);
    assert(full > 0);
    assert(bar(&f)->bounds.height == full);
    assert(wui_tk_tabbar_steady_height(f.tb) == 0);
    wui_tk_rect2i drop;
    assert(find_part(&f, "drop-preview", -1, &drop));
    assert(drop.width > 0 && drop.height > 0);

    wui_tk_tabbar_set_external_drag(f.tb, false, (wui_tk_vec2i){0});
    tick(&f, 1400);
    assert(wui_tk_tabbar_external_slot(f.tb) == -1);
    assert(wui_tk_tabbar_steady_height(f.tb) == 0);
    assert(wui_tk_tabbar_height(f.tb) == 0);
    teardown(&f);
}

static void incoming_tab_has_translucent_drop_preview(void)
{
    struct fixture f;
    setup(&f, 2, 400);
    wui_tk_tabbar_set_external_drag(f.tb, true,
        (wui_tk_vec2i){ .x = 380, .y = 10 });
    assert(wui_tk_tabbar_external_slot(f.tb) == 2);

    const wui_tk_scene *scene = build(&f);
    wui_tk_rect2i drop;
    assert(find_part(&f, "drop-preview", -1, &drop));
    bool preview = false;
    for (uint32_t i = 0; i < scene->op_count; i++) {
        const wui_tk_scene_op *op = &scene->ops[i];
        uint32_t col = wui_tk_color_to_argb32(op->color0);
        if (op->kind != WUI_TK_OP_RECT || op->corner_radii[0] <= 0.0f ||
            (col & 0xFFFFFFu) != 0x89B4FAu)
            continue;
        assert((col >> 24) > 0 && (col >> 24) < 255);
        assert(op->bounds_px.width > 0 && op->bounds_px.x > 200);
        assert(wui_tk_rect2i_eq(op->bounds_px, drop));
        preview = true;
    }
    assert(preview);

    wui_tk_tabbar_set_external_drag(f.tb, false, (wui_tk_vec2i){0});
    scene = build(&f);
    assert(!find_part(&f, "drop-preview", -1, &drop));
    for (uint32_t i = 0; i < scene->op_count; i++)
        assert((wui_tk_color_to_argb32(scene->ops[i].color0) & 0xFFFFFFu) !=
               0x89B4FAu);
    teardown(&f);
}

static void bar_away_from_the_origin_uses_surface_space(void)
{
    struct fixture f;
    setup_with(&f, NULL, (wui_tk_vec2i){ .x = 430, .y = 300 },
               (wui_tk_vec2i){ .x = 30, .y = 40 });
    show(&f, 3, 1);
    struct fixture g;
    setup(&g, 3, 400);
    for (int i = 0; i < 3; i++) {
        wui_tk_rect2i r = tab_rect(&f, i), part;
        assert(wui_tk_rect2i_eq(r, wui_tk_rect2i_translate(tab_rect(&g, i),
                                             f.origin)));
        assert(find_part(&f, "tab", i, &part) && wui_tk_rect2i_eq(part, r));
        assert(find_part(&f, "tab-close", i, &part) &&
               wui_tk_rect2i_eq(part, close_rect(&f, i)));
    }
    teardown(&g);

    click(&f, center(tab_rect(&f, 2)), 1000);
    expect_action(&f, WUI_TK_ACTION_ACTIVATE, 2);
    clear_log(&f);
    click(&f, center(close_rect(&f, 0)), 1100);
    expect_action(&f, WUI_TK_ACTION_CLOSE, 0);
    clear_log(&f);
    click(&f, center(new_tab_rect(&f)), 1200);
    assert(f.n_log == 1 && f.log[0].id == WUI_TK_TABBAR_NEW_TAB);

    const wui_tk_scene *scene = build(&f);
    wui_tk_rect2i bar_rect = wui_tk_rect2i_from_pos_size(
        f.origin, (wui_tk_vec2i){ .x = 400, .y = wui_tk_tabbar_height(f.tb) });
    wui_tk_rect2i part;
    assert(find_part(&f, "bar", -1, &part) && wui_tk_rect2i_eq(part, bar_rect));
    const wui_tk_scene_op *bg = NULL;
    for (uint32_t i = 0; i < scene->op_count && !bg; i++)
        if (is_fill(&scene->ops[i]))
            bg = &scene->ops[i];
    assert(bg && wui_tk_rect2i_eq(bg->bounds_px, bar_rect));
    teardown(&f);
}

static void tabbar_build_drag_preview_test(void)
{
    struct fixture f;
    setup_with(&f, NULL, (wui_tk_vec2i){ .x = 430, .y = 240 },
               (wui_tk_vec2i){ .x = 30, .y = 40 });
    show(&f, 3, 1);
    wui_tk_rect2i tab = tab_rect(&f, 1);
    press(&f, at(tab, 10, 5), 0, 1000);

    wui_tk_scene preview = {0};
    wui_tk_vec2i size, hotspot;
    assert(wui_tk_tabbar_build_drag_scene(f.tb, 1, NULL, &preview, &size,
                                      &hotspot));
    assert(wui_tk_scene_is_valid(&preview));
    assert(wui_tk_vec2i_eq(size, wui_tk_rect2i_size(tab)));
    assert(wui_tk_vec2i_eq(hotspot, (wui_tk_vec2i){ .x = 10, .y = 5 }));
    assert(find_text(&preview, "tab1"));
    wui_tk_scene_destroy(&preview);

    uint32_t pixels[20 * 20] = {0};
    wui_tk_image_ref img = { .pixels = pixels, .size = { .x = 20, .y = 20 } };
    wui_tk_scene with_image = {0};
    wui_tk_vec2i size_img, hotspot_img;
    assert(wui_tk_tabbar_build_drag_scene(f.tb, 1, &img, &with_image, &size_img,
                                      &hotspot_img));
    assert(wui_tk_scene_is_valid(&with_image));
    assert(size_img.y > size.y);
    assert(count_ops(&with_image, WUI_TK_OP_IMAGE) == 1);
    wui_tk_scene_destroy(&with_image);
    release(&f, at(tab, 10, 5), 1016);
    teardown(&f);
}

static void drag_image_card_follows_the_sheet_test(void)
{
    wui_tk_css_sheet sheet;
    parse_sheet(&sheet, ".tab-bar { height: 24px; padding: 4px; }"
        ".tab-preview { background: #7f849c; border-radius: 3px; "
        "padding: 2px; gap: 3px; box-shadow: 0 1px 2px #000000ff; }");
    struct fixture f;
    setup_with(&f, &sheet, (wui_tk_vec2i){ .x = 800, .y = 300 },
               (wui_tk_vec2i){0});
    show(&f, 2, 0);
    wui_tk_rect2i tab;
    assert(wui_tk_tabbar_tab_rect(f.tb, 1, &tab));

    uint32_t pixels[20 * 20] = {0};
    wui_tk_image_ref img = { .pixels = pixels, .size = { .x = 20, .y = 20 } };
    wui_tk_scene scene = {0};
    wui_tk_vec2i size, hotspot;
    assert(wui_tk_tabbar_build_drag_scene(f.tb, 1, &img, &scene, &size, &hotspot));

    bool card = false, shadow = false;
    for (uint32_t i = 0; i < scene.op_count; i++) {
        const wui_tk_scene_op *op = &scene.ops[i];
        uint32_t col = wui_tk_color_to_argb32(op->color0);
        if (op->kind == WUI_TK_OP_RECT && op->corner_radii[0] == 3.0f &&
            (col & 0xFFFFFFu) == 0x7F849Cu) {
            assert(op->bounds_px.y == tab.height + 3);
            assert(op->bounds_px.width == 24 && op->bounds_px.height == 24);
            card = true;
        }
        if (op->kind == WUI_TK_OP_SHADOW && col == 0xFF000000u &&
            op->stroke_width == 2.0f)
            shadow = true;
    }
    assert(card && shadow);
    wui_tk_scene_destroy(&scene);
    teardown(&f);
    wui_tk_css_sheet_destroy(&sheet);
}

static void detaching_tab_still_has_drag_image_test(void)
{
    struct fixture f;
    setup_with(&f, NULL, (wui_tk_vec2i){ .x = 800, .y = 600 },
               (wui_tk_vec2i){0});
    show(&f, 2, 0);
    wui_tk_rect2i r1 = tab_rect(&f, 1);
    press(&f, at(r1, 5, 5), 0, 1000);
    motion(&f, (wui_tk_vec2i){ .x = 500, .y = 400 }, 1010);
    assert(last(&f, WUI_TK_TAB_ACTION_DRAG)->id == WUI_TK_TAB_DRAG_DETACH);

    wui_tk_scene scene = {0};
    wui_tk_vec2i image, hotspot;
    assert(wui_tk_tabbar_build_drag_scene(f.tb, 1, NULL, &scene, &image,
                                      &hotspot));
    assert(wui_tk_vec2i_eq(image, wui_tk_rect2i_size(r1)));
    wui_tk_scene_destroy(&scene);
    teardown(&f);
}

static void detach_drag_chip_bounds_test(void)
{
    struct fixture f;
    setup_with(&f, NULL, (wui_tk_vec2i){ .x = 1000, .y = 700 },
               (wui_tk_vec2i){0});
    const wui_tk_tab_label labels[] = {
        {.text = "/home/berke/src/clernen_pi - fish", .active = true},
        {.text = "tab1", .active = false},
        {.text = "tab2", .active = false},
    };
    set_tabs(&f, labels, 3);
    int bar_h = wui_tk_tabbar_height(f.tb);
    assert(bar_h > 0);
    wui_tk_rect2i r1 = tab_rect(&f, 1);

    press(&f, at(r1, 10, 5), 0, 50);
    motion(&f, (wui_tk_vec2i){ .x = 500, .y = 400 }, 60);
    assert(last(&f, WUI_TK_TAB_ACTION_DRAG)->id == WUI_TK_TAB_DRAG_DETACH);
    tick(&f, 100);

    const wui_tk_scene *scene = build(&f);
    assert(lint(&f) == 0);
    int below = 0;
    for (uint32_t i = 0; i < scene->op_count; i++) {
        const wui_tk_scene_op *op = &scene->ops[i];
        if (op->kind == WUI_TK_OP_PUSH_CLIP ||
            op->kind == WUI_TK_OP_POP_CLIP || op->bounds_px.y < bar_h)
            continue;
        assert(op->bounds_px.height <= r1.height + 8);
        assert(op->bounds_px.width <= r1.width + 8);
        assert(op->kind != WUI_TK_OP_RECT ||
               op->corner_radii[0] <= 0.0f ||
               (wui_tk_color_to_argb32(op->color0) & 0xFFFFFFu) != 0x89B4FAu);
        below++;
    }
    assert(below > 0);
    teardown(&f);
}

static void title_and_close_do_not_overlap(void)
{
    const wui_tk_tab_label labels[] = {
        {.text = "a-very-long-tab-title-that-gets-truncated", .active = true},
        {.text = "second", .active = false},
    };
    struct fixture f;
    setup(&f, 0, 220);
    set_tabs(&f, labels, 2);

    const wui_tk_scene *scene = build(&f);
    wui_tk_rect2i boxes[2] = {0};
    int found = 0;
    for (uint32_t i = 0; i < scene->op_count && found < 2; i++) {
        const wui_tk_scene_op *op = &scene->ops[i];
        wui_tk_str txt = wui_tk_scene_op_text(scene, op);
        if (op->kind == WUI_TK_OP_GRID_TEXT && txt.len >= 4 &&
            !memcmp(txt.data, labels[found].text, 4))
            boxes[found++] = wui_tk_scene_grid_text_box(scene, op);
    }
    assert(found == 2);
    for (int i = 0; i < 2; i++)
        assert(wui_tk_rect2i_is_empty(wui_tk_rect2i_intersect(boxes[i], close_rect(&f, i))));

    click(&f, at(boxes[0], 2, boxes[0].height / 2), 1000);
    expect_action(&f, WUI_TK_ACTION_ACTIVATE, 0);
    teardown(&f);
}

static void new_tab_hover_animates(void)
{
    struct fixture f;
    setup(&f, 2, 400);
    wui_tk_rect2i nr = new_tab_rect(&f);
    assert(nr.width > 0 && nr.height > 0);
    assert(find_icon(build(&f), nr) && !find_fill(build(&f), nr));

    motion(&f, center(nr), 1000);
    assert(wui_tk_surface_cursor(&f.surface) == WUI_TK_CURSOR_ARROW);
    assert(tick(&f, 1050));
    const wui_tk_scene_op *fill = find_fill(build(&f), nr);
    assert(fill && fill->opacity > 0 && fill->opacity < 255);

    assert(!tick(&f, 1200));
    fill = find_fill(build(&f), nr);
    assert(fill && fill->opacity == 255);

    motion(&f, (wui_tk_vec2i){ .x = 200, .y = 200 }, 2000);
    assert(tick(&f, 2050));
    assert(!tick(&f, 2200));
    assert(!find_fill(build(&f), nr));
    teardown(&f);
}

static void new_tabbar_is_idle(void)
{
    wui_tk_tabbar *tb = wui_tk_tabbar_new(NULL);
    assert(tb);
    wui_tk_rect2i r;
    assert(wui_tk_tabbar_closing_tab(tb) == -1);
    assert(!wui_tk_tabbar_closing_done(tb));
    assert(!wui_tk_tabbar_is_closing(tb, 0));
    assert(!wui_tk_tabbar_is_dragging(tb));
    assert(wui_tk_tabbar_external_slot(tb) == -1);
    assert(wui_tk_tabbar_height(tb) == 0 && wui_tk_tabbar_steady_height(tb) == 0);
    assert(!wui_tk_tabbar_tab_rect(tb, 0, &r));
    assert(!wui_tk_tabbar_new_tab_rect(tb, &r));
    wui_tk_widget_destroy(wui_tk_tabbar_widget(tb));
}

static void dropping_to_one_tab_clears_the_focusable_bar(void)
{
    struct fixture f;
    setup(&f, 2, 400);
    assert(wui_tk_widget_is_focusable(wui_tk_tabbar_widget(f.tb)));

    /* The label set of the surviving tab is the same before and after the
     * removal, so the setter must update the focus flag on its own. */
    wui_tk_tab_label keep[] = { { .text = "tab0", .active = false } };
    assert(wui_tk_tabbar_remove_tab(f.tb, 1));
    set_tabs(&f, keep, 1);
    assert(!wui_tk_widget_is_focusable(wui_tk_tabbar_widget(f.tb)));
    teardown(&f);
}

static void closing_tab_tracks_through_remove(void)
{
    struct fixture f;
    setup(&f, 3, 400);
    assert(wui_tk_tabbar_begin_close(f.tb, 2, 1000));
    assert(wui_tk_tabbar_closing_tab(f.tb) == 2);
    assert(wui_tk_tabbar_is_closing(f.tb, 2) && !wui_tk_tabbar_is_closing(f.tb, 0));

    assert(wui_tk_tabbar_remove_tab(f.tb, 0));
    show(&f, 2, -1);
    assert(wui_tk_tabbar_closing_tab(f.tb) == 1);
    assert(!wui_tk_tabbar_closing_done(f.tb));
    tick(&f, 1200);
    assert(wui_tk_tabbar_closing_done(f.tb));
    teardown(&f);
}

static void open_tab_grows_in(void)
{
    struct fixture f;
    setup(&f, 3, 400);
    wui_tk_rect2i full = tab_rect(&f, 2);
    assert(wui_tk_tabbar_begin_open(f.tb, 2, 1000));

    assert(tick(&f, 1040));
    wui_tk_rect2i mid = tab_rect(&f, 2);
    assert(mid.width < full.width);
    assert(mid.x > full.x);

    assert(!tick(&f, 1200));
    assert(wui_tk_rect2i_eq(tab_rect(&f, 2), full));
    teardown(&f);
}

static void open_tab_reflows_siblings(void)
{
    wui_tk_rect2i settle0 = settled_rect(3, 400, 0);
    struct fixture f;
    setup(&f, 2, 400);
    tick(&f, 1000);
    wui_tk_rect2i before0 = tab_rect(&f, 0);
    assert(before0.width > settle0.width);

    open_tab(&f, 2, 3, 1000);
    assert(tab_rect(&f, 0).width == before0.width);

    assert(tick(&f, 1040));
    wui_tk_rect2i r0 = tab_rect(&f, 0);
    assert(r0.width < before0.width && r0.width > settle0.width);

    assert(!tick(&f, 1250));
    r0 = tab_rect(&f, 0);
    assert(r0.x == settle0.x && r0.width == settle0.width);
    teardown(&f);
}

static void new_tab_button_works_at(struct fixture *f, uint64_t t)
{
    wui_tk_rect2i nr = new_tab_rect(f);
    assert(nr.width > 0 && nr.height > 0);
    assert(wui_tk_rect2i_end(nr).x <= wui_tk_surface_viewport(&f->surface).x);
    clear_log(f);
    click(f, center(nr), t);
    expect_action_id(f, WUI_TK_ACTION_ACTIVATE, WUI_TK_TABBAR_NEW_TAB, -1);
}

static void check_new_chip_hittable(struct fixture *f, uint64_t start_ms)
{
    for (int step = 0; step <= 6; step++) {
        uint64_t t = start_ms + (uint64_t)step * 40;
        tick(f, t);
        new_tab_button_works_at(f, t);
    }
}

static void open_tab_keeps_new_chip_hittable(void)
{
    struct fixture f;
    setup(&f, 2, 400);
    open_tab(&f, 2, 3, 1000);
    check_new_chip_hittable(&f, 1000);
    teardown(&f);
}

static void close_tab_keeps_new_chip_hittable(void)
{
    struct fixture f;
    setup(&f, 3, 400);
    assert(wui_tk_tabbar_begin_close(f.tb, 0, 1000));
    check_new_chip_hittable(&f, 1000);
    teardown(&f);
}

static void close_tab_reflows_siblings(void)
{
    wui_tk_rect2i s2 = settled_rect(2, 400, 0);
    struct fixture f;
    setup(&f, 3, 400);
    tick(&f, 1000);
    wui_tk_rect2i s3 = tab_rect(&f, 1);
    assert(s2.width > s3.width);

    assert(wui_tk_tabbar_begin_close(f.tb, 0, 1000));
    assert(tick(&f, 1100));
    wui_tk_rect2i mid1 = tab_rect(&f, 1);
    assert(mid1.width > s3.width && mid1.width < s2.width);

    tick(&f, 1400);
    assert(wui_tk_tabbar_closing_done(f.tb));
    wui_tk_rect2i pre = tab_rect(&f, 1);
    assert(pre.width == s2.width);

    assert(wui_tk_tabbar_remove_tab(f.tb, 0));
    show(&f, 2, -1);
    wui_tk_rect2i post = tab_rect(&f, 0);
    assert(post.x == pre.x && post.width == pre.width);
    teardown(&f);
}

static void open_close_widths_are_continuous(void)
{
    const int width = 1000;
    wui_tk_rect2i landing = settled_rect(3, width, 0);
    struct fixture f;
    setup(&f, 2, width);
    tick(&f, 1000);
    wui_tk_rect2i before = tab_rect(&f, 0);
    assert(landing.width < before.width);

    open_tab(&f, 2, 3, 2000);
    assert(near(tab_rect(&f, 0).width, before.width));
    assert(tick(&f, 2016));
    assert(near(tab_rect(&f, 0).width, before.width));
    for (int step = 1; step <= 5; step++) {
        tick(&f, 2000 + (uint64_t)step * 40);
        wui_tk_rect2i r = tab_rect(&f, 0);
        assert(r.width >= landing.width - 1 && r.width <= before.width + 1);
    }
    assert(!tick(&f, 2300));
    for (int i = 0; i < 3; i++) {
        wui_tk_rect2i landed = tab_rect(&f, i);
        wui_tk_rect2i settled = settled_rect(3, width, i);
        assert(near(landed.width, settled.width) && near(landed.x, settled.x));
    }
    teardown(&f);

    wui_tk_rect2i s2 = settled_rect(2, width, 1);
    setup(&f, 3, width);
    int prev_w = tab_rect(&f, 2).width;
    assert(s2.width > prev_w);
    assert(wui_tk_tabbar_begin_close(f.tb, 0, 2000));
    for (int step = 1; step <= 6; step++) {
        tick(&f, 2000 + (uint64_t)step * 40);
        wui_tk_rect2i r = tab_rect(&f, 2);
        assert(r.width >= prev_w - 1 && r.width <= s2.width + 1);
        prev_w = r.width;
    }
    tick(&f, 2400);
    assert(wui_tk_tabbar_closing_done(f.tb));
    assert(near(tab_rect(&f, 2).width, s2.width));
    teardown(&f);
}

static void vertical_padding_is_clamped(void)
{
    wui_tk_css_sheet sheet;
    parse_sheet(&sheet, ".tab-bar { height: 24px; padding: 30px 4px; }");
    struct fixture f;
    setup_with(&f, &sheet, (wui_tk_vec2i){ .x = 220, .y = 100 },
               (wui_tk_vec2i){0});
    show(&f, 2, 0);
    assert(wui_tk_tabbar_height(f.tb) == 24);
    for (int i = 0; i < 2; i++) {
        wui_tk_rect2i r = tab_rect(&f, i);
        assert(r.y >= 0 && r.y + r.height <= 24);
    }
    teardown(&f);
    wui_tk_css_sheet_destroy(&sheet);
}

static void tab_marks_are_vertically_centered(void)
{
    struct fixture f;
    setup(&f, 2, 400);
    show(&f, 2, 0);
    wui_tk_rect2i close = close_rect(&f, 0);
    int close_cy = close.y + close.height / 2;

    const wui_tk_scene *scene = build(&f);
    const wui_tk_scene_op *badge = find_text(scene, TAB_BADGE "1");
    assert(badge);
    assert(badge->bounds_px.y + badge->bounds_px.height / 2 == close_cy);
    assert(lint(&f) == 0);

    motion(&f, center(close), 1000);
    assert(!tick(&f, 1300));
    scene = build(&f);
    const wui_tk_scene_op *mark = find_icon(scene, close);
    assert(mark);
    assert(center(mark->bounds_px).x == center(close).x &&
           center(mark->bounds_px).y == close_cy);
    assert(lint(&f) == 0);
    teardown(&f);
}

static void separators_hide_next_to_hot_tabs(void)
{
    const uint32_t sep = 0xFF123456u;
    wui_tk_css_sheet sheet;
    parse_sheet(&sheet, ".tab-bar { height: 24px; padding: 4px; gap: 4px; }"
        ".tab-separator { color: #123456; }");
    struct fixture f;
    setup_with(&f, &sheet, (wui_tk_vec2i){ .x = 600, .y = 100 },
               (wui_tk_vec2i){0});
    show(&f, 3, -1);
    assert(count_separators(build(&f), sep) == 2);

    motion(&f, center(tab_rect(&f, 1)), 1000);
    assert(count_separators(build(&f), sep) == 0);
    motion(&f, (wui_tk_vec2i){ .x = 300, .y = 80 }, 1100);
    assert(count_separators(build(&f), sep) == 2);

    show(&f, 3, 1);
    assert(count_separators(build(&f), sep) == 0);
    show(&f, 3, 0);
    assert(count_separators(build(&f), sep) == 1);
    teardown(&f);
    wui_tk_css_sheet_destroy(&sheet);
}

static void neighbor_slide_eases_on_drag(void)
{
    struct fixture f;
    setup(&f, 3, 400);
    tick(&f, 1000);
    wui_tk_rect2i r0 = tab_rect(&f, 0), r1 = tab_rect(&f, 1);
    wui_tk_rect2i r2 = tab_rect(&f, 2);

    press(&f, at(r0, 10, 5), 0, 1000);
    motion(&f, at(r2, 10, 5), 1001);
    assert(last(&f, WUI_TK_TAB_ACTION_DRAG)->id == WUI_TK_TAB_DRAG_REORDER);

    assert(tick(&f, 1050));
    wui_tk_rect2i mid = tab_rect(&f, 1);
    assert(mid.x < r1.x && mid.x > r0.x);

    motion(&f, at(r0, 10, 5), 1100);
    tick(&f, 1200);
    tick(&f, 1400);
    assert(tab_rect(&f, 1).x == r1.x);

    motion(&f, at(r2, 10, 5), 1450);
    for (int step = 0; step < 20; step++)
        tick(&f, 1500 + (uint64_t)step * 30);
    assert(near(tab_rect(&f, 1).x, r0.x));

    release(&f, at(r2, 10, 5), 2200);
    const wui_tk_action *move = last(&f, WUI_TK_TAB_ACTION_MOVE);
    assert(move && move->index == 0 && move->arg == 2);
    teardown(&f);
}

static void fifty_tabs_frame_time_sub_half_ms(void)
{
    enum { N_INITIAL_TABS = 50, N_TOTAL_TABS = N_INITIAL_TABS + 1 };
    struct fixture f;
    setup_with(&f, NULL, (wui_tk_vec2i){ .x = 1920, .y = 600 },
               (wui_tk_vec2i){0});
    show(&f, N_INITIAL_TABS, -1);
    tick(&f, 500);

    open_tab(&f, N_TOTAL_TABS - 1, N_TOTAL_TABS, 1000);
    f.labels[N_TOTAL_TABS - 1].active = true;
    set_tabs(&f, f.labels, N_TOTAL_TABS);
    for (int it = 0; it < 10; it++) {
        tick(&f, 1000 + (uint64_t)it * 16);
        build(&f);
    }
    assert(wui_tk_tabbar_remove_tab(f.tb, N_TOTAL_TABS - 1));
    set_tabs(&f, f.labels, N_INITIAL_TABS);
    tick(&f, 1500);

    enum { ITERATIONS = WUI_TK_TABBAR_RESIZE_ANIM_MS };
    const uint64_t start_ms = 2000;
    assert(wui_tk_tabbar_insert_tab(f.tb, N_TOTAL_TABS - 1));
    set_tabs(&f, f.labels, N_TOTAL_TABS);
    assert(wui_tk_tabbar_begin_open(f.tb, N_TOTAL_TABS - 1, start_ms));

    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (int it = 0; it < ITERATIONS; it++) {
        assert(wui_tk_surface_tick(&f.surface, start_ms + (uint64_t)it));
        assert(wui_tk_surface_build_scene(&f.surface, &f.scene) == WUI_TK_OK);
        assert(f.scene.op_count > 0);
    }
    clock_gettime(CLOCK_MONOTONIC, &end);
    assert(!tick(&f, start_ms + WUI_TK_TABBAR_RESIZE_ANIM_MS));

    double elapsed_ns = (double)(end.tv_sec - start.tv_sec) * 1e9 +
                        (double)(end.tv_nsec - start.tv_nsec);
    double per_frame_ms = elapsed_ns / ITERATIONS / 1e6;
    fprintf(stderr, "50 tabs open animation frame: %.4f ms/frame "
            "(%d iterations)\n", per_frame_ms, ITERATIONS);
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_MEMORY__) || \
    defined(__SANITIZE_THREAD__)
    assert(per_frame_ms < 5.0);
#else
    assert(per_frame_ms < 0.5);
#endif
    teardown(&f);
}

static void bar_reveal_animates_on_boundary(void)
{
    struct fixture f;
    setup(&f, 2, 400);
    int full = wui_tk_tabbar_height(f.tb);
    assert(full > 0);
    teardown(&f);

    setup(&f, 1, 400);
    assert(wui_tk_tabbar_height(f.tb) == 0);
    assert(wui_tk_tabbar_steady_height(f.tb) == 0);

    open_tab(&f, 1, 2, 1000);
    int h0 = wui_tk_tabbar_height(f.tb);
    assert(h0 < full);
    assert(wui_tk_tabbar_steady_height(f.tb) == full);

    assert(tick(&f, 1100));
    int hmid = wui_tk_tabbar_height(f.tb);
    assert(hmid > h0 && hmid < full);
    assert(bar(&f)->bounds.height == hmid);

    assert(!tick(&f, 1300));
    assert(wui_tk_surface_next_deadline(&f.surface) == 0);
    assert(wui_tk_tabbar_height(f.tb) == full);
    assert(bar(&f)->bounds.height == full);

    assert(wui_tk_tabbar_begin_close(f.tb, 1, 2000));
    assert(tick(&f, 2100));
    int hclose = wui_tk_tabbar_height(f.tb);
    assert(hclose > 0 && hclose < full);
    /* The steady widget height excludes the closing entry. */
    assert(wui_tk_tabbar_steady_height(f.tb) == 0);

    /* The bar stays collapsed after the animation ends and before the
     * tab is removed. */
    tick(&f, 2300);
    assert(wui_tk_tabbar_closing_done(f.tb));
    assert(wui_tk_tabbar_height(f.tb) == 0);
    assert(bar(&f)->bounds.height == 0);
    assert(wui_tk_tabbar_remove_tab(f.tb, 1));
    show(&f, 1, 0);
    assert(wui_tk_tabbar_height(f.tb) == 0);
    assert(bar(&f)->bounds.height == 0);

    show(&f, 3, 0);
    assert(wui_tk_tabbar_height(f.tb) == full);
    teardown(&f);
}

static void multiple_closes_collapse_the_bar(void)
{
    struct fixture f;
    setup(&f, 3, 400);
    assert(wui_tk_tabbar_height(f.tb) > 0);
    assert(wui_tk_tabbar_begin_close(f.tb, 1, 1000));
    assert(wui_tk_tabbar_begin_close(f.tb, 2, 1001));
    tick(&f, 1300);
    assert(wui_tk_tabbar_height(f.tb) == 0);
    assert(bar(&f)->bounds.height == 0);
    teardown(&f);
}

static void opening_chip_is_opaque_and_clipped(void)
{
    struct fixture f;
    setup(&f, 3, 400);
    show(&f, 3, 0);
    assert(wui_tk_tabbar_begin_open(f.tb, 2, 1000));
    tick(&f, 1100);
    wui_tk_rect2i chip = tab_rect(&f, 2);
    assert(chip.width > 0);

    const wui_tk_scene *scene = build(&f);
    bool saw_clip = false, saw_opaque_chip = false;
    for (uint32_t i = 0; i < scene->op_count; i++) {
        const wui_tk_scene_op *op = &scene->ops[i];
        if (op->kind == WUI_TK_OP_PUSH_CLIP)
            saw_clip = true;
        if (is_fill(op) && op->bounds_px.x == chip.x &&
            op->bounds_px.height == chip.height &&
            (wui_tk_color_to_argb32(op->color0) >> 24) == 0xFF)
            saw_opaque_chip = true;
    }
    assert(saw_clip && saw_opaque_chip);
    teardown(&f);
}

static void removal_cancels_active_drag_test(void)
{
    struct fixture f;
    setup(&f, 3, 400);
    press(&f, at(tab_rect(&f, 1), 5, 5), 0, 1000);
    assert(wui_tk_surface_captured(&f.surface) == bar(&f));
    assert(wui_tk_tabbar_remove_tab(f.tb, 0));
    show(&f, 2, -1);
    assert(!wui_tk_tabbar_is_dragging(f.tb));
    assert(wui_tk_surface_captured(&f.surface) == NULL);
    release(&f, at(tab_rect(&f, 0), 5, 5), 1016);
    assert(count(&f, WUI_TK_TAB_ACTION_MOVE) == 0);
    teardown(&f);
}

static void release_without_movement_cancels_and_releases_test(void)
{
    struct fixture f;
    setup(&f, 3, 400);
    wui_tk_vec2i p = at(tab_rect(&f, 0), 5, 5);
    press(&f, p, 0, 1000);
    assert(wui_tk_surface_captured(&f.surface) == bar(&f));
    release(&f, p, 1016);
    assert(count(&f, WUI_TK_TAB_ACTION_MOVE) == 0 && count(&f, WUI_TK_TAB_ACTION_DRAG) == 0);
    assert(wui_tk_surface_captured(&f.surface) == NULL);
    teardown(&f);
}

static void taken_tear_off_ends_the_gesture_test(void)
{
    struct fixture f;
    setup(&f, 3, 400);
    f.take_tear_off = true;
    wui_tk_rect2i r0 = tab_rect(&f, 0);
    press(&f, at(tab_rect(&f, 1), 5, 5), 0, 1000);
    clear_log(&f);

    wui_tk_vec2i far = { .x = 200, .y = 250 };
    motion(&f, far, 1010);
    assert(count(&f, WUI_TK_TAB_ACTION_TEAR_OFF) == 1);
    assert(count(&f, WUI_TK_TAB_ACTION_DRAG) == 0);
    assert(!wui_tk_tabbar_is_dragging(f.tb));
    assert(wui_tk_surface_captured(&f.surface) == NULL);

    motion(&f, (wui_tk_vec2i){ .x = 210, .y = 260 }, 1020);
    release(&f, far, 1030);
    assert(count(&f, WUI_TK_TAB_ACTION_MOVE) == 0);
    assert(count(&f, WUI_TK_TAB_ACTION_DRAG) == 0);
    assert(count(&f, WUI_TK_TAB_ACTION_TEAR_OFF) == 1);

    clear_log(&f);
    press(&f, at(r0, 5, 5), 0, 1100);
    expect_action(&f, WUI_TK_ACTION_ACTIVATE, 0);
    assert(wui_tk_surface_captured(&f.surface) == bar(&f));
    release(&f, at(r0, 5, 5), 1116);
    assert(count(&f, WUI_TK_TAB_ACTION_MOVE) == 0);
    teardown(&f);
}

static void capture_lost_cancels_the_drag_once_test(void)
{
    struct fixture f;
    setup(&f, 3, 400);
    press(&f, at(tab_rect(&f, 0), 5, 5), 0, 1000);
    motion(&f, at(tab_rect(&f, 1), 5, 5), 1010);
    assert(wui_tk_tabbar_is_dragging(f.tb));
    clear_log(&f);

    wui_tk_surface_cancel_capture(&f.surface);
    assert(f.n_log == 1 && (int)f.log[0].kind == (int)WUI_TK_TAB_ACTION_DRAG &&
           f.log[0].id == WUI_TK_TAB_DRAG_NONE && f.log[0].index == 0);
    assert(!wui_tk_tabbar_is_dragging(f.tb));
    wui_tk_surface_cancel_capture(&f.surface);
    assert(f.n_log == 1);

    press(&f, at(tab_rect(&f, 2), 5, 5), 0, 1100);
    clear_log(&f);
    wui_tk_surface_cancel_capture(&f.surface);
    assert(f.n_log == 0);
    teardown(&f);
}

static void reopen_after_a_close_animates_again(void)
{
    struct fixture f;
    setup(&f, 1, 400);
    open_tab(&f, 1, 2, 1000);
    uint64_t t = tick_to_idle(&f, 1000);
    assert(wui_tk_tabbar_height(f.tb) == wui_tk_tabbar_steady_height(f.tb));

    assert(wui_tk_tabbar_remove_tab(f.tb, 1));
    show(&f, 1, -1);
    t = tick_to_idle(&f, t);

    assert(wui_tk_tabbar_insert_tab(f.tb, 1));
    show(&f, 2, -1);
    assert(wui_tk_tabbar_begin_open(f.tb, 1, t));
    assert(wui_tk_tabbar_height(f.tb) < wui_tk_tabbar_steady_height(f.tb));
    tick_to_idle(&f, t);
    assert(wui_tk_tabbar_height(f.tb) == wui_tk_tabbar_steady_height(f.tb));
    teardown(&f);
}

static void still_external_drag_requests_nothing(void)
{
    struct fixture f;
    setup(&f, 2, 400);
    wui_tk_rect2i tab;
    assert(wui_tk_tabbar_tab_rect(f.tb, 0, &tab));
    wui_tk_vec2i at_slot = center(tab);

    wui_tk_tabbar_set_external_drag(f.tb, true, at_slot);
    wui_tk_surface_prepare(&f.surface);
    assert(wui_tk_surface_build_scene(&f.surface, &f.scene) == WUI_TK_OK);
    wui_tk_surface_take_frame_request(&f.surface);

    wui_tk_tabbar_set_external_drag(f.tb, true, at_slot);
    assert(!wui_tk_surface_take_frame_request(&f.surface));

    wui_tk_tabbar_set_external_drag(f.tb, false, at_slot);
    assert(wui_tk_surface_take_frame_request(&f.surface));
    teardown(&f);
}

static void settled_bar_goes_idle_test(void)
{
    struct fixture f;
    setup(&f, 2, 400);
    open_tab(&f, 2, 3, 1000);
    motion(&f, center(close_rect(&f, 0)), 1000);
    uint64_t t = tick_to_idle(&f, 1000);
    assert(t < 2000);
    assert(wui_tk_surface_next_deadline(&f.surface) == 0);
    build(&f);
    wui_tk_surface_take_frame_request(&f.surface);

    wui_tk_tab_label same[3];
    char names[3][16];
    for (int i = 0; i < 3; i++) {
        snprintf(names[i], sizeof(names[i]), "tab%d", i);
        same[i] = (wui_tk_tab_label){ .text = names[i] };
    }
    set_tabs(&f, same, 3);
    build(&f);
    assert(!wui_tk_surface_take_frame_request(&f.surface));
    assert(!tick(&f, t + 16));
    assert(wui_tk_surface_next_deadline(&f.surface) == 0);
    teardown(&f);
}

static void cursor_marks_buttons_test(void)
{
    struct fixture f;
    setup(&f, 3, 400);
    motion(&f, center(close_rect(&f, 1)), 1000);
    assert(wui_tk_surface_cursor(&f.surface) == WUI_TK_CURSOR_ARROW);
    motion(&f, at(tab_rect(&f, 1), 3, 3), 1010);
    assert(wui_tk_surface_cursor(&f.surface) == WUI_TK_CURSOR_ARROW);
    motion(&f, center(new_tab_rect(&f)), 1020);
    assert(wui_tk_surface_cursor(&f.surface) == WUI_TK_CURSOR_ARROW);
    teardown(&f);
}

static void press_ripple_ticks_until_done_and_uses_css(void)
{
    wui_tk_css_sheet sheet;
    parse_sheet(&sheet, ".tab-bar { height: 24px; padding: 4px; gap: 4px; }"
        ".tab { ripple-color: #11223344; ripple-duration: 200ms;"
        "        transition-duration: 900ms; }");
    struct fixture f;
    setup_with(&f, &sheet, (wui_tk_vec2i){ .x = 400, .y = 100 },
               (wui_tk_vec2i){0});
    show(&f, 2, 0);
    tick(&f, 900);

    click(&f, at(tab_rect(&f, 0), 5, 5), 1000);
    assert(tick(&f, 1100));
    const wui_tk_scene *scene = build(&f);
    bool found = false;
    for (uint32_t i = 0; i < scene->op_count; i++)
        if (scene->ops[i].kind == WUI_TK_OP_CIRCLE &&
            wui_tk_color_to_argb32(scene->ops[i].color0) == 0x44112233u)
            found = true;
    assert(found);

    assert(!tick(&f, 1200));
    assert(count_ops(build(&f), WUI_TK_OP_CIRCLE) == 0);
    teardown(&f);
    wui_tk_css_sheet_destroy(&sheet);
}

static void transparent_ripple_color_disables_ripple(void)
{
    wui_tk_css_sheet sheet;
    parse_sheet(&sheet, ".tab-bar { height: 24px; padding: 4px; gap: 4px; }"
        ".tab { ripple-color: #00000000; }");
    struct fixture f;
    setup_with(&f, &sheet, (wui_tk_vec2i){ .x = 400, .y = 100 },
               (wui_tk_vec2i){0});
    show(&f, 2, 0);
    click(&f, at(tab_rect(&f, 0), 5, 5), 1000);
    assert(!tick(&f, 1100));
    assert(count_ops(build(&f), WUI_TK_OP_CIRCLE) == 0);
    teardown(&f);
    wui_tk_css_sheet_destroy(&sheet);
}

static bool damage_touches(const wui_tk_damage *d, wui_tk_rect2i r)
{
    if (wui_tk_damage_is_all(d))
        return true;
    for (int i = 0; i < d->count; i++)
        if (!wui_tk_rect2i_is_empty(wui_tk_rect2i_intersect(d->rects[i], r)))
            return true;
    return false;
}

static void title_change_damages_only_its_tab(void)
{
    struct fixture f;
    setup_with(&f, NULL, (wui_tk_vec2i){ .x = 1000, .y = 600 },
               (wui_tk_vec2i){0});
    wui_tk_tab_label labels[] = {
        { .text = "bash", .active = false },
        { .text = "vim src/ui/scene.c", .active = true },
        { .text = "htop", .active = false },
    };
    wui_tk_damage_tracker t = {0};
    wui_tk_damage d;
    set_tabs(&f, labels, 3);
    wui_tk_damage_track(&t, build(&f), &d);

    labels[1].text = "bash";
    set_tabs(&f, labels, 3);
    wui_tk_damage_track(&t, build(&f), &d);

    assert(!wui_tk_damage_is_all(&d) && d.count > 0);
    assert(damage_touches(&d, tab_rect(&f, 1)));
    assert(!damage_touches(&d, tab_rect(&f, 0)));
    assert(!damage_touches(&d, tab_rect(&f, 2)));
    wui_tk_damage_tracker_destroy(&t);
    teardown(&f);
}

static void long_title_ends_with_a_marker(void)
{
    struct fixture f;
    setup(&f, 2, 400);
    wui_tk_tab_label labels[] = {
        { .text = "/home/berke/src/terminal_proj/wsap_term - fish",
          .active = true },
        { .text = "/home/berke/src/terminal_proj/wsap_term - vim",
          .active = false },
    };
    set_tabs(&f, labels, 2);
    const wui_tk_scene *scene = build(&f);
    assert(lint(&f) == 0);

    /* The title stops inside its tab and ends with an ellipsis. */
    wui_tk_rect2i tab;
    assert(find_part(&f, "tab", 0, &tab));
    const wui_tk_scene_op *marker = find_text(scene, "\xE2\x80\xA6");
    assert(marker);
    wui_tk_rect2i box = wui_tk_debug_text_box(scene, marker);
    assert(box.x >= tab.x && wui_tk_rect2i_end(box).x <= wui_tk_rect2i_end(tab).x);
    assert(!find_text(scene, labels[0].text));

    /* When no cell fits before the close button, the title emits nothing. */
    show(&f, 12, 0);
    scene = build(&f);
    assert(lint(&f) == 0);
    assert(!find_text(scene, "\xE2\x80\xA6"));
    teardown(&f);
}

static void labels_grow_and_shrink(void)
{
    struct fixture f;
    setup(&f, 8, 1600);
    char scratch[16];
    wui_tk_tab_label borrowed[] = { { .text = scratch, .active = true } };
    snprintf(scratch, sizeof(scratch), "borrowed");
    show(&f, 9, 0);
    build(&f);
    show(&f, 3, 0);
    build(&f);
    show(&f, 12, 0);
    assert(find_text(build(&f), "tab11"));

    set_tabs(&f, borrowed, 1);
    show(&f, 2, 1);
    f.labels[0] = borrowed[0];
    set_tabs(&f, f.labels, 2);
    memset(scratch, 'x', sizeof(scratch) - 1);
    assert(find_text(build(&f), "borrowed"));

    set_tabs(&f, NULL, 2);
    assert(find_text(build(&f), "shell"));

    set_tabs(&f, NULL, 0);
    assert(wui_tk_tabbar_height(f.tb) == 0);
    assert(count_ops(build(&f), WUI_TK_OP_GRID_TEXT) == 0);
    teardown(&f);
}

static void hovered_tab_clears_on_tab_mutations_test(void)
{
    struct fixture f;
    setup(&f, 3, 600);
    build(&f);

    motion(&f, center(tab_rect(&f, 1)), 100);
    assert(wui_tk_tabbar_hovered_tab(f.tb) == 1);
    clear_log(&f);
    assert(wui_tk_tabbar_insert_tab(f.tb, 0));
    show(&f, 4, 0);
    assert(wui_tk_tabbar_hovered_tab(f.tb) == -1);
    assert(count(&f, WUI_TK_ACTION_HIGHLIGHT) == 0);
    build(&f);

    motion(&f, center(tab_rect(&f, 2)), 200);
    assert(wui_tk_tabbar_hovered_tab(f.tb) == 2);
    clear_log(&f);
    assert(wui_tk_tabbar_begin_close(f.tb, 2, 250));
    assert(wui_tk_tabbar_hovered_tab(f.tb) == -1);
    assert(count(&f, WUI_TK_ACTION_HIGHLIGHT) == 0);
    assert(wui_tk_tabbar_remove_tab(f.tb, 2));
    show(&f, 3, 0);
    build(&f);

    motion(&f, center(tab_rect(&f, 1)), 300);
    assert(wui_tk_tabbar_hovered_tab(f.tb) == 1);
    clear_log(&f);
    wui_tk_tabbar_move_tab(f.tb, 1, 2);
    assert(wui_tk_tabbar_hovered_tab(f.tb) == -1);
    assert(count(&f, WUI_TK_ACTION_HIGHLIGHT) == 0);

    motion(&f, center(tab_rect(&f, 2)), 400);
    assert(wui_tk_tabbar_hovered_tab(f.tb) == 2);
    clear_log(&f);
    show(&f, 2, 0);
    assert(wui_tk_tabbar_hovered_tab(f.tb) == -1);
    assert(count(&f, WUI_TK_ACTION_HIGHLIGHT) == 0);
    teardown(&f);
}

/* The tab bar shows the empty title that the caller sets. With no empty title,
 * an empty label paints no title. */
static void empty_title_is_caller_supplied(void)
{
    struct fixture f;
    setup(&f, 2, 400);
    set_tabs(&f, NULL, 2);
    assert(find_text(build(&f), "shell"));

    wui_tk_tabbar_set_empty_title(f.tb, NULL);
    assert(!find_text(build(&f), "shell"));

    wui_tk_tabbar_set_empty_title(f.tb, "untitled");
    assert(find_text(build(&f), "untitled"));
    teardown(&f);
}

static bool drag_event(struct fixture *f, wui_tk_event_kind kind,
                      wui_tk_vec2i pos)
{
    const char *mimes[1] = { "text/uri-list" };
    wui_tk_drag_event drag = {
        .mimes = mimes,
        .mime_count = 1,
        .pos = pos,
    };
    wui_tk_ui_event event = wui_tk_ui_event_drag(kind, &drag, 100);
    bool handled = wui_tk_widget_event(wui_tk_tabbar_widget(f->tb), &event);
    wui_tk_surface_prepare(&f->surface);
    return handled;
}

/* A drag from outside the app marks the insert position between two tabs.
 * The mark moves with the pointer, and a leave removes it. */
static void drag_mark_follows_the_pointer_test(void)
{
    struct fixture f;
    setup(&f, 3, 900);
    wui_tk_rect2i t0 = tab_rect(&f, 0);
    wui_tk_rect2i t1 = tab_rect(&f, 1);
    wui_tk_vec2i p0 = at(t0, t0.width / 4, t0.height / 2);
    assert(drag_event(&f, WUI_TK_EVENT_DRAG_ENTER, p0));
    const wui_tk_drop_indicator *mark = wui_tk_tabbar_drop_indicator(f.tb);
    assert(mark);
    assert(mark->mark == WUI_TK_DROP_MARK_TAB);
    assert(mark->rect.height == t0.height);
    assert(mark->rect.width > 0);
    assert(wui_tk_tabbar_drop_slot(f.tb) == 0);
    assert(mark->rect.x == t0.x);
    /* The app sheet gives the mark its width. */
    assert(mark->rect.width == 3);
    int first_x = mark->rect.x;

    /* The left quarter of the second tab inserts before that tab. */
    wui_tk_vec2i p1 = at(t1, t1.width / 4, t1.height / 2);
    assert(drag_event(&f, WUI_TK_EVENT_DRAG_OVER, p1));
    mark = wui_tk_tabbar_drop_indicator(f.tb);
    assert(mark && mark->mark == WUI_TK_DROP_MARK_TAB);
    assert(wui_tk_tabbar_drop_slot(f.tb) == 1);
    assert(mark->rect.x != first_x);
    assert(mark->rect.x <= t1.x && mark->rect.x + mark->rect.width >= t1.x);

    /* The mark is in the scene in the accent color of the sheet. */
    assert(wui_tk_surface_build_scene(&f.surface, &f.scene) == WUI_TK_OK);
    bool painted = false;
    for (uint32_t i = 0; i < f.scene.op_count; i++) {
        const wui_tk_scene_op *op = &f.scene.ops[i];
        if (op->kind == WUI_TK_OP_RECT &&
            wui_tk_rect2i_eq(op->bounds_px, mark->rect) &&
            wui_tk_color_to_argb32(op->color0) == 0xFF89B4FAu)
            painted = true;
    }
    assert(painted);
    wui_tk_rect2i part;
    assert(find_part(&f, "drop-mark", -1, &part));
    assert(wui_tk_rect2i_eq(part, mark->rect));
    assert(lint(&f) == 0);

    assert(drag_event(&f, WUI_TK_EVENT_DRAG_LEAVE, p1));
    assert(wui_tk_tabbar_drop_indicator(f.tb) == NULL);
    assert(wui_tk_tabbar_drop_slot(f.tb) == -1);
    teardown(&f);
}

/* A drop on the bar removes the mark and goes on to the parent. The bar has
 * no drop payload handler, so it does not take the drop. */
static void drop_clears_the_mark_and_passes_to_the_parent_test(void)
{
    struct fixture f;
    setup(&f, 3, 900);
    wui_tk_rect2i t1 = tab_rect(&f, 1);
    wui_tk_vec2i p = at(t1, t1.width / 4, t1.height / 2);
    assert(drag_event(&f, WUI_TK_EVENT_DRAG_OVER, p));
    assert(wui_tk_tabbar_drop_indicator(f.tb));
    clear_log(&f);
    assert(!drag_event(&f, WUI_TK_EVENT_DROP, p));
    assert(wui_tk_tabbar_drop_indicator(f.tb) == NULL);
    assert(wui_tk_tabbar_drop_slot(f.tb) == -1);
    teardown(&f);
}

/* A drop at the center of the first tab on a bar that reserves the incoming
 * slot inserts before that tab. The dragged tab has left the bar, so one tab
 * remains. */
static void drop_at_a_tab_center_inserts_before_it_test(void)
{
    struct fixture f;
    setup(&f, 2, 700);
    show(&f, 2, 0);
    wui_tk_rect2i t0 = tab_rect(&f, 0);
    wui_tk_vec2i p = at(t0, t0.width / 2, t0.height / 2);
    show(&f, 1, 0);
    wui_tk_tabbar_set_external_drag(f.tb, true, p);
    assert(wui_tk_tabbar_external_slot(f.tb) == 0);
    teardown(&f);
}

static void drag_slot_is_symmetric_and_scales_slop_test(void)
{
    struct fixture f;
    setup(&f, 3, 600);
    show(&f, 3, 0);
    wui_tk_rect2i r0 = tab_rect(&f, 0), r1 = tab_rect(&f, 1);
    int stride = r1.x - r0.x;
    assert(stride > 40);

    /* Sub-threshold DRAG_PENDING jitter must not request a frame. */
    wui_tk_vec2i start0 = at(r0, 20, r0.height / 2);
    press(&f, start0, 0, 1000);
    (void)wui_tk_surface_take_frame_request(&f.surface);
    motion(&f, (wui_tk_vec2i){ .x = start0.x + 2, .y = start0.y + 1 }, 1010);
    assert(!wui_tk_tabbar_is_dragging(f.tb));
    assert(!wui_tk_surface_take_frame_request(&f.surface));

    /* Moving 6 px right starts dragging but must NOT swap into slot 1. */
    motion(&f, (wui_tk_vec2i){ .x = start0.x + 6, .y = start0.y }, 1020);
    assert(wui_tk_tabbar_is_dragging(f.tb));
    release(&f, (wui_tk_vec2i){ .x = start0.x + 6, .y = start0.y }, 1030);
    const wui_tk_action *mv = last(&f, WUI_TK_TAB_ACTION_MOVE);
    assert(mv && mv->index == 0 && mv->arg == 0);

    /* Moving right just past half a stride selects slot 1. */
    clear_log(&f);
    press(&f, start0, 0, 1100);
    motion(&f, (wui_tk_vec2i){ .x = start0.x + stride / 2 + 8, .y = start0.y }, 1110);
    release(&f, (wui_tk_vec2i){ .x = start0.x + stride / 2 + 8, .y = start0.y }, 1120);
    mv = last(&f, WUI_TK_TAB_ACTION_MOVE);
    assert(mv && mv->index == 0 && mv->arg == 1);

    /* Moving left from tab 1 is symmetric: 6 px stays in slot 1, > stride/2 moves to 0. */
    wui_tk_vec2i start1 = at(r1, 20, r1.height / 2);
    clear_log(&f);
    press(&f, start1, 0, 1200);
    motion(&f, (wui_tk_vec2i){ .x = start1.x - 6, .y = start1.y }, 1210);
    release(&f, (wui_tk_vec2i){ .x = start1.x - 6, .y = start1.y }, 1220);
    mv = last(&f, WUI_TK_TAB_ACTION_MOVE);
    assert(mv && mv->index == 1 && mv->arg == 1);

    clear_log(&f);
    press(&f, start1, 0, 1300);
    motion(&f, (wui_tk_vec2i){ .x = start1.x - stride / 2 - 8, .y = start1.y }, 1310);
    release(&f, (wui_tk_vec2i){ .x = start1.x - stride / 2 - 8, .y = start1.y }, 1320);
    mv = last(&f, WUI_TK_TAB_ACTION_MOVE);
    assert(mv && mv->index == 1 && mv->arg == 0);

    /* Drag slop scales with DPI: at 2x scale, 6 px stays pending while 11 px drags. */
    wui_tk_surface_set_scale(&f.surface, (wui_tk_css_scale_ctx){
        .dpi_scale = 2, .cell_w = 16, .cell_h = 32,
    });
    wui_tk_surface_prepare(&f.surface);
    wui_tk_rect2i r0_hi = tab_rect(&f, 0);
    wui_tk_vec2i p_hi = at(r0_hi, 20, r0_hi.height / 2);
    press(&f, p_hi, 0, 1400);
    motion(&f, (wui_tk_vec2i){ .x = p_hi.x + 6, .y = p_hi.y }, 1410);
    assert(!wui_tk_tabbar_is_dragging(f.tb));
    motion(&f, (wui_tk_vec2i){ .x = p_hi.x + 11, .y = p_hi.y }, 1420);
    assert(wui_tk_tabbar_is_dragging(f.tb));
    release(&f, (wui_tk_vec2i){ .x = p_hi.x + 11, .y = p_hi.y }, 1430);
    teardown(&f);
}

static bool has_tab_fill_at(const wui_tk_scene *scene, wui_tk_rect2i r, uint32_t argb)
{
    for (uint32_t i = 0; i < scene->op_count; i++) {
        const wui_tk_scene_op *op = &scene->ops[i];
        if (op->kind == WUI_TK_OP_RECT && wui_tk_rect2i_eq(op->bounds_px, r) &&
            wui_tk_color_to_argb32(op->color0) == argb)
            return true;
    }
    return false;
}

static void pressed_state_and_closing_tab_hit_test(void)
{
    wui_tk_css_sheet sheet;
    parse_sheet(&sheet,
        ".tab-bar { height: 28px; padding: 4px; gap: 4px; }"
        ".tab { background: #102030; }"
        ".tab:active { background: #aa5500; }");
    struct fixture f;
    setup_with(&f, &sheet, (wui_tk_vec2i){ .x = 400, .y = 300 }, (wui_tk_vec2i){0});
    show(&f, 3, 0);
    wui_tk_rect2i r1 = tab_rect(&f, 1);
    wui_tk_vec2i p1 = at(r1, 10, r1.height / 2);

    /* Non-primary release does not clear pressed state; secondary press during drag is ignored. */
    press(&f, p1, 0, 1000);
    assert(has_tab_fill_at(build(&f), r1, 0xFFAA5500u));
    press(&f, p1, 2, 1005);
    wui_tk_ui_event r_up = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_RELEASE, .pos = p1, .button = 2,
    }, 1010);
    (void)wui_tk_surface_dispatch(&f.surface, &r_up);
    assert(has_tab_fill_at(build(&f), r1, 0xFFAA5500u));
    release(&f, p1, 1020);
    assert(!has_tab_fill_at(build(&f), r1, 0xFFAA5500u));

    /* Taken tear-off clears pressed_tab so the tab does not stay painted pressed. */
    f.take_tear_off = true;
    press(&f, p1, 0, 1100);
    assert(has_tab_fill_at(build(&f), r1, 0xFFAA5500u));
    motion(&f, (wui_tk_vec2i){ .x = p1.x, .y = 120 }, 1110);
    assert(!has_tab_fill_at(build(&f), r1, 0xFFAA5500u));
    f.take_tear_off = false;

    /* Releasing a drag off the tab bar clears hover_tab. */
    motion(&f, p1, 1200);
    assert(wui_tk_tabbar_hovered_tab(f.tb) == 1);
    press(&f, p1, 0, 1210);
    motion(&f, (wui_tk_vec2i){ .x = p1.x, .y = 120 }, 1220);
    release(&f, (wui_tk_vec2i){ .x = p1.x, .y = 120 }, 1230);
    assert(wui_tk_tabbar_hovered_tab(f.tb) == -1);

    /* Closing a pressed tab clears pressed_tab, cancels drag, and skips hit testing. */
    press(&f, p1, 0, 1300);
    assert(has_tab_fill_at(build(&f), r1, 0xFFAA5500u));
    assert(wui_tk_tabbar_begin_close(f.tb, 1, 1310));
    assert(!wui_tk_tabbar_is_dragging(f.tb));
    assert(wui_tk_surface_captured(&f.surface) == NULL);
    assert(!has_tab_fill_at(build(&f), r1, 0xFFAA5500u));
    clear_log(&f);
    motion(&f, p1, 1320);
    assert(wui_tk_tabbar_hovered_tab(f.tb) == -1);
    press(&f, p1, 0, 1330);
    assert(count(&f, WUI_TK_ACTION_ACTIVATE) == 0);

    teardown(&f);
    wui_tk_css_sheet_destroy(&sheet);
}

int main(void)
{
    title_change_damages_only_its_tab();
    labels_grow_and_shrink();
    empty_title_is_caller_supplied();
    long_title_ends_with_a_marker();
    css_theme_drives_layout_and_scene();
    tabbar_edge_cases();
    tab_click_and_close_activation();
    tabbar_keyboard_navigation_test();
    tabbar_key_requests_frame_test();
    close_hover_crossfade_is_visible();
    tab_hover_fades_over_the_transition();
    hover_and_active_styling_in_scene();
    height_scales_with_dpi();
    restyled_bar_repaints_test();
    bg_color_requests_frame_test();
    sheet_swap_relayouts_bar_test();
    host_restyle_during_motion_test();
    last_tab_claims_trailing_space();
    text_runs_stay_on_codepoint_boundaries();
    tabbar_drag_sort_detach_attach_test();
    tab_actions_stay_out_of_the_core_kinds();
    sideways_exit_detaches_test();
    external_drag_reveals_single_tab_target_test();
    drag_mark_follows_the_pointer_test();
    drop_clears_the_mark_and_passes_to_the_parent_test();
    drop_at_a_tab_center_inserts_before_it_test();
    incoming_tab_has_translucent_drop_preview();
    bar_away_from_the_origin_uses_surface_space();
    tabbar_build_drag_preview_test();
    drag_image_card_follows_the_sheet_test();
    detaching_tab_still_has_drag_image_test();
    detach_drag_chip_bounds_test();
    title_and_close_do_not_overlap();
    new_tab_hover_animates();
    new_tabbar_is_idle();
    dropping_to_one_tab_clears_the_focusable_bar();
    closing_tab_tracks_through_remove();
    open_tab_grows_in();
    open_tab_reflows_siblings();
    open_tab_keeps_new_chip_hittable();
    close_tab_keeps_new_chip_hittable();
    close_tab_reflows_siblings();
    open_close_widths_are_continuous();
    vertical_padding_is_clamped();
    tab_marks_are_vertically_centered();
    separators_hide_next_to_hot_tabs();
    neighbor_slide_eases_on_drag();
    bar_reveal_animates_on_boundary();
    multiple_closes_collapse_the_bar();
    opening_chip_is_opaque_and_clipped();
    fifty_tabs_frame_time_sub_half_ms();
    removal_cancels_active_drag_test();
    release_without_movement_cancels_and_releases_test();
    taken_tear_off_ends_the_gesture_test();
    capture_lost_cancels_the_drag_once_test();
    settled_bar_goes_idle_test();
    reopen_after_a_close_animates_again();
    still_external_drag_requests_nothing();
    cursor_marks_buttons_test();
    press_ripple_ticks_until_done_and_uses_css();
    transparent_ripple_color_disables_ripple();
    hovered_tab_clears_on_tab_mutations_test();
    drag_slot_is_symmetric_and_scales_slop_test();
    pressed_state_and_closing_tab_hit_test();
    puts("PASS: tabbar tests");
    return 0;
}
