#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app/tabs/internal.h"
#include <wui_tk/color.h>
#include <wui_tk/geom.h>
#include <wui_tk/platform.h>
#include <wui_tk/view.h>
#include <wui_tk/widgets.h>

const int app_tabs_kind;

static struct app_tabs *root_tabs(wui_tk_widget *widget)
{
    return WUI_TK_CONTAINER_OF(widget, struct app_tabs, root);
}

static wui_tk_vec2i root_measure(const wui_tk_widget *widget,
                                 wui_tk_constraints constraints)
{
    /* Layout places floating children by their measured size. */
    for (wui_tk_widget *c = widget->first_child; c; c = c->next_sibling) {
        if (!wui_tk_widget_is_hidden(c))
            wui_tk_widget_measure(c, constraints);
    }
    return wui_tk_constraints_clamp(constraints, constraints.max);
}

static void sync_preview_anchor(struct app_tabs *tabs, wui_tk_vec2i max_size)
{
    int hovered = wui_tk_tabbar_hovered_tab(tabs->tabbar);
    wui_tk_rect2i anchor = {0};
    bool has_anchor = hovered >= 0 && hovered != tabs->active &&
                      app_tab_is_live(app_tabs_entry(tabs, hovered)) &&
                      wui_tk_tabbar_tab_rect(tabs->tabbar, hovered, &anchor);
    if (wui_tk_tab_preview_sync_anchor(tabs->preview,
                                       has_anchor ? hovered : -1, anchor))
        wui_tk_widget_measure(wui_tk_tab_preview_widget(tabs->preview),
                              (wui_tk_constraints){ .max = max_size });
}

/* Places the tab bar in the title bar strip of a window whose content covers
 * the system title bar. root_layout calls it when the window has a strip. The
 * tab bar starts right of the window buttons, with the margin that the
 * buttons have on their left, and centers in the strip. */
static void layout_strip(struct app_tabs *tabs, wui_tk_rect2i bounds, int strip_h)
{
    wui_tk_yasl_titlebar tb = wui_tk_yasl_window_titlebar(tabs->window);
    int inset = tb.controls.width > 0 ? tb.controls.x * 2 + tb.controls.width : 0;
    inset = wui_tk_min_i32(inset, bounds.width);
    tabs->strip = (wui_tk_rect2i){
        .x = bounds.x, .y = bounds.y, .width = bounds.width, .height = strip_h,
    };
    int css_h = wui_tk_min_i32(wui_tk_tabbar_bar_height(tabs->tabbar), strip_h);
    wui_tk_widget_place(wui_tk_tabbar_widget(tabs->tabbar), (wui_tk_rect2i){
        .x = bounds.x + inset, .y = bounds.y + (strip_h - css_h) / 2,
        .width = bounds.width - inset,
        .height = wui_tk_min_i32(wui_tk_tabbar_height(tabs->tabbar), css_h),
    });
}

/* The animated bar height sets the content origin; the reserved height sets
 * the content size and stays fixed until the app releases a closing entry. A
 * title bar strip reserves its full height at once. */
static void root_layout(wui_tk_widget *widget, wui_tk_rect2i bounds)
{
    struct app_tabs *tabs = root_tabs(widget);
    wui_tk_widget *tabbar = wui_tk_tabbar_widget(tabs->tabbar);
    int strip_h = wui_tk_min_i32(app_tabs_strip_height(tabs), bounds.height);
    int reserve = wui_tk_min_i32(app_tabs_bar_height(tabs->window), bounds.height);
    int offset = reserve;
    tabs->strip = (wui_tk_rect2i){0};
    if (strip_h) {
        layout_strip(tabs, bounds, strip_h);
    } else {
        int bar_h = wui_tk_min_i32(wui_tk_tabbar_bar_height(tabs->tabbar), bounds.height);
        offset = wui_tk_min_i32(wui_tk_tabbar_height(tabs->tabbar), reserve);
        wui_tk_widget_place(tabbar, (wui_tk_rect2i){
            .x = bounds.x, .y = bounds.y, .width = bounds.width, .height = bar_h,
        });
    }
    if (tabs->mounted)
        wui_tk_widget_place(tabs->mounted, (wui_tk_rect2i){
            .x = bounds.x, .y = bounds.y + offset,
            .width = bounds.width, .height = bounds.height - reserve,
        });
    /* Sync the preview anchor after tab bar placement. */
    sync_preview_anchor(tabs, wui_tk_rect2i_size(bounds));
    for (wui_tk_widget *c = widget->first_child; c; c = c->next_sibling) {
        if (c != tabbar && c != tabs->mounted)
            wui_tk_widget_place_child(c, bounds);
    }
}

/* Appends `r` to `areas` when it is not empty. */
static void add_area(wui_tk_rect2i *areas, int *n, wui_tk_rect2i r)
{
    if (r.width > 0 && r.height > 0)
        areas[(*n)++] = r;
}

/* Orders rectangles by their left edge, for qsort. */
static int compare_x(const void *a, const void *b)
{
    const wui_tk_rect2i *ra = a, *rb = b;
    return (ra->x > rb->x) - (ra->x < rb->x);
}

/*
 * Sets the title bar areas of the window. root_prepare calls it each frame,
 * because the tabs move while they animate. The areas cover the strip except
 * the tabs and the new tab button, which keep their presses. The tabs stand
 * in one row, so the areas are the gaps between them across the full strip
 * height, and the margins above and below each of them. A window without a
 * strip, or with the palette open over it, has no areas.
 */
static void sync_titlebar_areas(struct app_tabs *tabs)
{
    wui_tk_rect2i strip = tabs->strip;
    if (wui_tk_rect2i_is_empty(strip) || wui_tk_cmd_palette_is_open(tabs->palette)) {
        wui_tk_yasl_window_set_titlebar_areas(tabs->window, NULL, 0);
        return;
    }
    /* The buffer holds the parts after room for their areas: each part
     * yields at most three areas, and the strip end one more. */
    int parts_cap = tabs->count + 1;
    int areas_max = 3 * parts_cap + 1;
    if (areas_max + parts_cap > tabs->areas_cap) {
        int cap = areas_max + parts_cap;
        wui_tk_rect2i *grown = realloc(tabs->areas, (size_t)cap * sizeof(*grown));
        if (!grown)
            return;
        tabs->areas = grown;
        tabs->areas_cap = cap;
    }
    wui_tk_rect2i *areas = tabs->areas, *parts = tabs->areas + areas_max;
    int count = 0;
    wui_tk_rect2i r;
    if (wui_tk_tabbar_height(tabs->tabbar) > 0) {
        for (int i = 0; i < tabs->count; i++)
            if (wui_tk_tabbar_tab_rect(tabs->tabbar, i, &r) &&
                !wui_tk_rect2i_is_empty(r = wui_tk_rect2i_intersect(r, strip)))
                parts[count++] = r;
        if (wui_tk_tabbar_new_tab_rect(tabs->tabbar, &r) &&
            !wui_tk_rect2i_is_empty(r = wui_tk_rect2i_intersect(r, strip)))
            parts[count++] = r;
    }
    qsort(parts, (size_t)count, sizeof(*parts), compare_x);
    int n = 0, x = strip.x, bottom = strip.y + strip.height;
    for (int i = 0; i < count; i++) {
        wui_tk_rect2i p = parts[i];
        add_area(areas, &n, (wui_tk_rect2i){ .x = x, .y = strip.y,
                                             .width = p.x - x, .height = strip.height });
        add_area(areas, &n, (wui_tk_rect2i){ .x = p.x, .y = strip.y,
                                             .width = p.width, .height = p.y - strip.y });
        add_area(areas, &n, (wui_tk_rect2i){ .x = p.x, .y = p.y + p.height,
                                             .width = p.width,
                                             .height = bottom - (p.y + p.height) });
        x = wui_tk_max_i32(x, p.x + p.width);
    }
    add_area(areas, &n, (wui_tk_rect2i){ .x = x, .y = strip.y,
                                         .width = strip.x + strip.width - x,
                                         .height = strip.height });
    wui_tk_yasl_window_set_titlebar_areas(tabs->window, areas, n);
}

static void root_prepare(wui_tk_widget *widget)
{
    struct app_tabs *tabs = root_tabs(widget);
    const struct app_tab *entry = app_tabs_entry(tabs, tabs->active);
    uint32_t bg = entry && entry->content && entry->ops->background
        ? entry->ops->background(entry->content)
        : tabs->spec.theme ? tabs->spec.theme->bg : 0;
    wui_tk_tabbar_set_bg_color(tabs->tabbar, wui_tk_color_from_argb32(bg));
    if (tabs->window)
        wui_tk_yasl_window_set_background(tabs->window, bg);
    /* The strip shows through the system title bar, so the title bar takes
     * the terminal background. While the tab bar is hidden, the system draws
     * the window title; the tab bar takes its place while it shows. In
     * fullscreen, the window has no strip and the system title bar that slides
     * in stays opaque. */
    if (tabs->window) {
        wui_tk_yasl_titlebar_style style = WUI_TK_YASL_TITLEBAR_SYSTEM;
        if (app_tabs_strip_height(tabs))
            style = tabs->count >= 2 ? WUI_TK_YASL_TITLEBAR_BUTTONS
                                     : WUI_TK_YASL_TITLEBAR_TRANSPARENT;
        wui_tk_yasl_window_set_titlebar_style(tabs->window, style);
    }
    sync_titlebar_areas(tabs);
}

static bool root_event(wui_tk_widget *widget, const wui_tk_ui_event *event)
{
    struct app_tabs *tabs = root_tabs(widget);
    switch (event->kind) {
    case WUI_TK_EVENT_PASTE: {
        const struct app_tab *entry = app_tabs_entry(tabs, tabs->active);
        if (!entry || !entry->content)
            return true;
        void (*paste)(void *, const char *, size_t) =
            event->flags & WUI_TK_PASTE_FILE_PATHS ? entry->ops->paste_files
                                                   : entry->ops->paste;
        if (paste)
            paste(entry->content, event->data.text.data, event->data.text.len);
        return true;
    }
    case WUI_TK_EVENT_DROP_FILES: {
        const struct app_tab *entry = app_tabs_entry(tabs, tabs->active);
        if (entry && entry->content && entry->ops->drop_files)
            entry->ops->drop_files(entry->content, event->data.text.data,
                                   event->data.text.len);
        return true;
    }
    case WUI_TK_EVENT_SHORTCUT:
        app_tabs_shortcut(tabs->window,
                          (wui_tk_command_id)event->data.shortcut.action);
        return true;
    case WUI_TK_EVENT_WINDOW_FOCUS: {
        bool focused = event->data.window_focused;
        const struct app_tab *entry = app_tabs_entry(tabs, tabs->active);
        if (entry && entry->content && entry->ops->focus)
            entry->ops->focus(entry->content, focused);
        if (!focused)
            wui_tk_cmd_palette_close(tabs->palette);
        return true;
    }
    default:
        return false;
    }
}

static uint64_t root_tick(wui_tk_widget *widget, uint64_t now_ms)
{
    (void)now_ms;
    struct app_tabs *tabs = root_tabs(widget);
    uint64_t deadline = 0;
    for (int i = 0; i < tabs->count; i++) {
        const struct app_tab *entry = app_tabs_entry(tabs, i);
        uint64_t retire = entry ? entry->retire_at_ms : 0;
        if (retire && (!deadline || retire < deadline))
            deadline = retire;
    }
    return deadline;
}

static const wui_tk_widget_ops TABS_ROOT_OPS = {
    .name = "app-tabs-root",
    .prepare = root_prepare,
    .measure_px = root_measure,
    .layout_px = root_layout,
    .tick = root_tick,
    .event_px = root_event,
};

static bool widgets_init(struct app_tabs *tabs)
{
    /* The tab strip and terminal share the native title bar's device pixels. */
    wui_tk_widget_init(&tabs->root, &TABS_ROOT_OPS, NULL);
    tabs->tabbar = wui_tk_tabbar_new(&tabs->root);
    tabs->preview = wui_tk_tab_preview_new(NULL);
    tabs->palette = wui_tk_cmd_palette_new(NULL);
    if (!tabs->tabbar || !tabs->preview || !tabs->palette)
        return false;
    wui_tk_tabbar_set_empty_title(tabs->tabbar, "shell");
    /* The shortcut badge names the platform key that selects a tab. */
#ifdef __APPLE__
    wui_tk_tabbar_set_shortcut_prefix(tabs->tabbar, "\xe2\x8c\x98");
#else
    wui_tk_tabbar_set_shortcut_prefix(tabs->tabbar, "^");
#endif
    wui_tk_tab_preview_set_managed_anchor(tabs->preview, true);
    app_tabs_actions_init(tabs);
    return true;
}

/* The tab preview and the palette float in the window. The surface places and
 * paints them above the root. A widget that the surface refuses stays out of
 * the window; the window keeps working without it. */
static void overlay_init(struct app_tabs *tabs)
{
    wui_tk_surface *surface = wui_tk_yasl_ui_surface(tabs->window);
    if (!surface) {
        fprintf(stderr, "tabs: the window has no surface for its overlays\n");
        return;
    }
    if (!wui_tk_surface_add_overlay(surface,
                                    wui_tk_tab_preview_widget(tabs->preview)))
        fprintf(stderr, "tabs: cannot add the tab preview overlay\n");
    if (!wui_tk_surface_add_overlay(surface, wui_tk_cmd_palette_widget(tabs->palette)))
        fprintf(stderr, "tabs: cannot add the palette overlay\n");
}

static void op_restyle(wui_tk_yasl_window *w)
{
    struct app_tabs *tabs = app_tabs_of(w);
    if (!tabs)
        return;
    app_tabs_restyle_contents(tabs);
    app_tabs_commit_geometry(tabs);
}

static void op_resize(wui_tk_yasl_window *w, wui_tk_vec2i size)
{
    (void)size;
    struct app_tabs *tabs = app_tabs_of(w);
    if (!tabs)
        return;
    app_tabs_commit_geometry(tabs);
}

static void op_suspended(wui_tk_yasl_window *w, bool suspended)
{
    (void)suspended;
    wui_tk_yasl_window_redraw(w);
}

static void op_debug_state(wui_tk_yasl_window *w, wui_tk_json_writer *j)
{
    struct app_tabs *tabs = app_tabs_of(w);
    if (!tabs)
        return;
    wui_tk_json_key(j, "tabs"); wui_tk_json_int(j, app_tabs_live_count(tabs));
    wui_tk_json_key(j, "active_tab"); wui_tk_json_int(j, tabs->active);
    wui_tk_json_key(j, "tabbar_height"); wui_tk_json_int(j, app_tabs_bar_height(w));
    wui_tk_json_key(j, "titlebar_strip"); wui_tk_json_int(j, app_tabs_strip_height(tabs));
    wui_tk_json_key(j, "tab_titles");
    wui_tk_json_arr_begin(j);
    for (int i = 0; i < tabs->count; i++)
        wui_tk_json_str(j, app_tab_title(app_tabs_entry(tabs, i)));
    wui_tk_json_arr_end(j);
    wui_tk_json_key(j, "palette_open"); wui_tk_json_bool(j, wui_tk_cmd_palette_is_open(tabs->palette));
    if (wui_tk_cmd_palette_is_open(tabs->palette)) {
        wui_tk_json_key(j, "palette_query");
        wui_tk_json_str(j, wui_tk_cmd_palette_query(tabs->palette));
    }
}

/* The window goes. Its tabs go back to the model, which destroys them,
 * except the tab of a running drag. */
static void op_destroy(wui_tk_yasl_window *w)
{
    struct app_tabs *tabs = app_tabs_of(w);
    if (!tabs)
        return;
    app_tabs_drag_forget(tabs->spec.model, w);
    app_tabs_release(tabs);
    free(tabs->ids);
    free(tabs->labels);
    if (tabs->spec.preview_release && tabs->preview_state)
        tabs->spec.preview_release(tabs->preview_state);
    wui_tk_widget_destroy(wui_tk_tab_preview_widget(tabs->preview));
    wui_tk_widget_destroy(wui_tk_cmd_palette_widget(tabs->palette));
    wui_tk_widget_destroy(&tabs->root);
    free(tabs->areas);
    free(tabs);
}

bool app_tabs_mount(wui_tk_yasl_window *w, const struct app_tabs_spec *spec)
{
    if (!w || !spec || !spec->create_content || !spec->content_ops ||
        !spec->model || wui_tk_yasl_ui_of(w))
        return false;
    struct app_tabs *tabs = calloc(1, sizeof(*tabs));
    if (!tabs)
        return false;
    tabs->window = w;
    tabs->spec = *spec;
    /* The initial directory and the initial tab apply only to this mount, so
     * clear them in the stored spec. */
    tabs->spec.cwd = NULL;
    tabs->spec.tab = 0;
    tabs->active = -1;
    wui_tk_yasl_ui_spec ui = {
        .name = "tabs",
        .kind = &app_tabs_kind,
        .root = &tabs->root,
        .restyle = op_restyle,
        .resize = op_resize,
        .suspended = op_suspended,
        .debug_state = op_debug_state,
        .destroy = op_destroy,
        .content = tabs,
    };
    if (!widgets_init(tabs) || !wui_tk_yasl_ui_mount(w, &ui)) {
        wui_tk_widget_destroy(wui_tk_tab_preview_widget(tabs->preview));
        wui_tk_widget_destroy(wui_tk_cmd_palette_widget(tabs->palette));
        wui_tk_widget_destroy(&tabs->root);
        free(tabs);
        return false;
    }
    overlay_init(tabs);
    /* Drag events reach every window. The model owns the drag, so it is the
     * user data. */
    wui_tk_yasl_window_set_drag_target(w, &APP_TABS_DRAG_TARGET, spec->model);
    if (spec->tab)
        return app_tabs_bind(w, spec->tab, -1);
    if (spec->empty)
        return true;
    return app_tabs_new_in(w, spec->cwd);
}
