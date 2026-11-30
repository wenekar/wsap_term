#include <stdlib.h>
#include <string.h>

#include "app/tabs/internal.h"
#include <wui_tk/color.h>
#include <wui_tk/geom.h>
#include <wui_tk/view.h>
#include <wui_tk/widgets.h>

struct app_tabs *app_tabs_of(const wui_tk_yasl_window *w)
{
    return w && wui_tk_yasl_ui_kind(w) == &app_tabs_kind
        ? wui_tk_yasl_ui_content(w) : NULL;
}

struct app_tab *app_tabs_entry(const struct app_tabs *tabs, int index)
{
    if (!tabs || index < 0 || index >= tabs->count)
        return NULL;
    return app_tab_model_get(tabs->spec.model, tabs->ids[index]);
}

void *app_tabs_content(const struct app_tabs *tabs, int index)
{
    struct app_tab *entry = app_tabs_entry(tabs, index);
    return entry ? entry->content : NULL;
}

void *app_tabs_active_entry(const struct app_tabs *tabs)
{
    return tabs ? app_tabs_content(tabs, tabs->active) : NULL;
}

int app_tabs_live_count(const struct app_tabs *tabs)
{
    int n = 0;
    for (int i = 0; tabs && i < tabs->count; i++)
        if (app_tab_is_live(app_tabs_entry(tabs, i)))
            n++;
    return n;
}

int app_tabs_index_of(const struct app_tabs *tabs, app_tab_id id)
{
    for (int i = 0; tabs && id && i < tabs->count; i++)
        if (tabs->ids[i] == id)
            return i;
    return -1;
}

void *app_tabs_active(const wui_tk_yasl_window *w)
{
    return app_tabs_active_entry(app_tabs_of(w));
}

int app_tabs_count(const wui_tk_yasl_window *w)
{
    return app_tabs_live_count(app_tabs_of(w));
}

int app_tabs_active_index(const wui_tk_yasl_window *w)
{
    const struct app_tabs *tabs = app_tabs_of(w);
    return tabs ? tabs->active : -1;
}

static int bar_css_height(const struct app_tabs *tabs)
{
    return tabs ? wui_tk_tabbar_bar_height(&tabs->tabbar) : 0;
}

/* Returns the height of the title bar strip of `tabs` with or without the
 * tab bar, or 0 without a strip. */
static int strip_height(const struct app_tabs *tabs, bool tabbar)
{
    int titlebar = tabs ? wui_tk_yasl_window_titlebar(tabs->window).height : 0;
    if (titlebar <= 0)
        return 0;
    return tabbar ? wui_tk_max_i32(titlebar, bar_css_height(tabs)) : titlebar;
}

int app_tabs_strip_height(const struct app_tabs *tabs)
{
    return strip_height(tabs, tabs && tabs->count >= 2);
}

int app_tabs_bar_height(const wui_tk_yasl_window *w)
{
    const struct app_tabs *tabs = app_tabs_of(w);
    int strip = app_tabs_strip_height(tabs);
    if (strip)
        return strip;
    if (!tabs || tabs->count < 2)
        return 0;
    return bar_css_height(tabs);
}

bool app_tabs_is(const wui_tk_yasl_window *w)
{
    return app_tabs_of(w) != NULL;
}

void app_tabs_update_title(struct app_tabs *tabs)
{
    if (!tabs || !tabs->window)
        return;
    struct app_tab *entry = app_tabs_entry(tabs, tabs->active);
    wui_tk_yasl_window_set_title(tabs->window, app_tab_title(entry));
}

void app_tabs_publish(struct app_tabs *tabs)
{
    if (!tabs)
        return;
    int n = tabs->count;
    if (n > tabs->labels_cap) {
        size_t want = (size_t)n < 8 ? 8 : (size_t)n;
        wui_tk_tab_label *labels =
            realloc(tabs->labels, want * sizeof(*labels));
        if (!labels)
            return;
        tabs->labels = labels;
        tabs->labels_cap = (int)want;
    }
    for (int i = 0; i < n; i++) {
        const struct app_tab *entry = app_tabs_entry(tabs, i);
        const char *text = !entry ? NULL
            : entry->content ? app_tab_title(entry) : entry->label;
        tabs->labels[i] = (wui_tk_tab_label){
            .text = text && text[0] ? text : "",
            .active = i == tabs->active && app_tab_is_live(entry),
        };
    }
    wui_tk_tabbar_set_tabs(&tabs->tabbar, tabs->labels, n);
}

void app_tabs_mount_content(struct app_tabs *tabs)
{
    if (!tabs)
        return;
    struct app_tab *entry = app_tabs_entry(tabs, tabs->active);
    void *content = entry ? entry->content : NULL;
    const struct app_tab_content_ops *ops = entry ? entry->ops : NULL;
    wui_tk_surface *surface = tabs->window ? wui_tk_yasl_ui_surface(tabs->window) : NULL;
    /* The keyboard falls back to the input widget of the active content. */
    if (surface)
        wui_tk_surface_set_default_focus(surface,
            ops && ops->input ? ops->input(content) : NULL);
    wui_tk_widget *want = ops && ops->widget ? ops->widget(content) : NULL;
    if (want == tabs->mounted)
        return;
    if (tabs->mounted) {
        /* The content that leaves the UI gets an unmount report. */
        struct app_tab *gone =
            app_tab_model_find(tabs->spec.model, tabs->mounted_content);
        if (gone && gone->content != content && gone->ops->unmount)
            gone->ops->unmount(gone->content);
        wui_tk_widget_remove_child(&tabs->root, tabs->mounted);
    }
    tabs->mounted = NULL;
    tabs->mounted_content = NULL;
    if (want) {
        wui_tk_widget_insert_child(&tabs->root, want,
                                   wui_tk_tabbar_widget(&tabs->tabbar));
        tabs->mounted = want;
        tabs->mounted_content = content;
    }
    wui_tk_widget_invalidate_flags(&tabs->root, WUI_TK_WIDGET_INVALIDATE_MEASURE);
}

/* Runs an optional content call. A content leaves a call NULL when it has no
 * meaning for it. */
static void content_call(const struct app_tab *entry,
                         void (*fn)(void *content))
{
    if (entry && entry->content && fn)
        fn(entry->content);
}

void app_tabs_restyle_contents(struct app_tabs *tabs)
{
    for (int i = 0; tabs && i < tabs->count; i++) {
        const struct app_tab *entry = app_tabs_entry(tabs, i);
        content_call(entry, entry ? entry->ops->restyle : NULL);
    }
}

void app_tabs_commit_geometry(struct app_tabs *tabs)
{
    const struct app_tab *entry = app_tabs_entry(tabs, tabs ? tabs->active : -1);
    content_call(entry, entry ? entry->ops->resize : NULL);
}

/* Puts a tab ID in the bar at `slot`, and records the window in the tab.
 * Returns the index, or -1. */
static int insert_entry(struct app_tabs *tabs, app_tab_id id, int slot)
{
    struct app_tab *entry = app_tab_model_get(tabs->spec.model, id);
    if (!entry || entry->window)
        return -1;
    if (tabs->count == tabs->cap) {
        int cap = tabs->cap ? tabs->cap * 2 : 4;
        app_tab_id *ids = realloc(tabs->ids, (size_t)cap * sizeof(*ids));
        if (!ids)
            return -1;
        tabs->ids = ids;
        tabs->cap = cap;
    }
    if (slot < 0 || slot > tabs->count)
        slot = tabs->count;
    if (!wui_tk_tabbar_insert_tab(&tabs->tabbar, slot))
        return -1;
    memmove(&tabs->ids[slot + 1], &tabs->ids[slot],
            (size_t)(tabs->count - slot) * sizeof(*tabs->ids));
    tabs->ids[slot] = id;
    tabs->count++;
    entry->window = tabs->window;
    if (tabs->active >= slot)
        tabs->active++;
    return slot;
}

/* Removes one ID and its bar state. The tab stays in the model, and no
 * window holds it. Returns the ID, or 0. */
static app_tab_id detach_entry(struct app_tabs *tabs, int index)
{
    if (index < 0 || index >= tabs->count)
        return 0;
    app_tab_id id = tabs->ids[index];
    struct app_tab *entry = app_tab_model_get(tabs->spec.model, id);
    if (entry && entry->window == tabs->window)
        entry->window = NULL;
    memmove(&tabs->ids[index], &tabs->ids[index + 1],
            (size_t)(tabs->count - index - 1) * sizeof(*tabs->ids));
    tabs->count--;
    tabs->ids[tabs->count] = 0;
    wui_tk_tabbar_remove_tab(&tabs->tabbar, index);
    if (tabs->active > index)
        tabs->active--;
    else if (tabs->active == index)
        tabs->active = -1;
    return id;
}

/* The closest live entry from `index`, first forward, then backward. */
static int next_live_entry(const struct app_tabs *tabs, int index)
{
    for (int i = index; i < tabs->count; i++)
        if (app_tab_is_live(app_tabs_entry(tabs, i)))
            return i;
    for (int i = index - 1; i >= 0; i--)
        if (app_tab_is_live(app_tabs_entry(tabs, i)))
            return i;
    return -1;
}

void app_tabs_relayout(wui_tk_yasl_window *w)
{
    struct app_tabs *tabs = app_tabs_of(w);
    if (!tabs)
        return;
    app_tabs_mount_content(tabs);
    wui_tk_yasl_ui_relayout(w);
    app_tabs_commit_geometry(tabs);
}

static wui_tk_vec2i new_content_size(const struct app_tabs *tabs)
{
    wui_tk_vec2i size = wui_tk_yasl_window_size(tabs->window);
    bool tabbar = tabs->count + 1 >= 2;
    int reserve = strip_height(tabs, tabbar);
    if (!reserve && tabbar)
        reserve = bar_css_height(tabs);
    size.y -= reserve;
    if (size.y < 1)
        size.y = 1;
    return size;
}

/* Finds the tab of `content` in `model` and returns the view of the window
 * that holds it. A tab that no window holds has no view. */
static struct app_tabs *holder_of(struct app_tab_model *model, void *content,
                                  struct app_tab **out)
{
    struct app_tab *entry = app_tab_model_find(model, content);
    *out = entry;
    return entry ? app_tabs_of(entry->window) : NULL;
}

void app_tabs_content_report(struct app_tab_model *model, void *content,
                             enum app_tab_content_report report)
{
    struct app_tab *entry;
    struct app_tabs *tabs = holder_of(model, content, &entry);
    if (!tabs || !tabs->window)
        return;
    switch (report) {
    case APP_TAB_CONTENT_OUTPUT:
        if (app_tabs_active_entry(tabs) != content)
            return;
        if (wui_tk_yasl_window_surface(tabs->window))
            wui_tk_yasl_window_redraw(tabs->window);
        return;
    case APP_TAB_CONTENT_TITLE:
        if (app_tabs_active_entry(tabs) == content)
            app_tabs_update_title(tabs);
        app_tabs_publish(tabs);
        if (wui_tk_yasl_window_surface(tabs->window))
            wui_tk_yasl_window_redraw(tabs->window);
        return;
    case APP_TAB_CONTENT_EXIT:
        if (!app_tab_is_live(entry))
            return;
        app_tabs_close(tabs->window, app_tabs_index_of(tabs, entry->id));
        return;
    }
}

/* The font size that a new tab takes from the active tab, or 0. */
static int active_font_size(const struct app_tabs *tabs)
{
    const struct app_tab *entry = app_tabs_entry(tabs, tabs->active);
    return entry && entry->content && entry->ops->font_size
        ? entry->ops->font_size(entry->content) : 0;
}

bool app_tabs_new_in(wui_tk_yasl_window *window, const char *cwd)
{
    struct app_tabs *tabs = app_tabs_of(window);
    if (!tabs || !tabs->spec.create_content || !tabs->spec.content_ops)
        return false;
    struct app_tab_model *model = tabs->spec.model;
    void *content = tabs->spec.create_content(tabs->spec.create_ud, window, cwd,
                                              new_content_size(tabs),
                                              active_font_size(tabs));
    if (!content)
        return false;
    app_tab_id id = app_tab_model_add(model, content, tabs->spec.content_ops);
    if (!id)
        return false;
    int slot = insert_entry(tabs, id, -1);
    if (slot < 0) {
        app_tab_model_destroy(model, id);
        return false;
    }
    tabs->active = slot;
    app_tabs_publish(tabs);
    if (app_tabs_live_count(tabs) > 1)
        wui_tk_tabbar_begin_open(&tabs->tabbar, slot, wui_tk_yasl_window_frame_time_ms(window));
    app_tabs_update_title(tabs);
    app_tabs_relayout(window);
    if (wui_tk_yasl_window_surface(window))
        wui_tk_yasl_window_redraw(window);
    return true;
}

/* The working directory of the active content, or NULL. */
static const char *app_tabs_active_cwd(const struct app_tabs *tabs, char *out,
                                       size_t size)
{
    const struct app_tab *entry = app_tabs_entry(tabs, tabs ? tabs->active : -1);
    if (!entry || !entry->content || !entry->ops->cwd)
        return NULL;
    return entry->ops->cwd(entry->content, out, size) ? out : NULL;
}

bool app_tabs_new(wui_tk_yasl_window *window)
{
    struct app_tabs *tabs = app_tabs_of(window);
    char cwd[4096];
    return app_tabs_new_in(window, app_tabs_active_cwd(tabs, cwd, sizeof(cwd)));
}

bool app_tabs_new_window(wui_tk_yasl_window *window)
{
    struct app_tabs *tabs = app_tabs_of(window);
    if (!tabs || !tabs->spec.open_window)
        return false;
    char cwd_buf[4096];
    const char *cwd = app_tabs_active_cwd(tabs, cwd_buf, sizeof(cwd_buf));
    return tabs->spec.open_window(tabs->spec.ud, 0, cwd,
                                  wui_tk_yasl_window_size(window)) != NULL;
}

static void close_window_post(wui_tk_surface *surface, void *userdata)
{
    (void)surface;
    wui_tk_yasl_window_close(userdata);
}

/* Closes `window`. A close that runs inside a UI dispatch posts the call,
 * because the window surface frees its storage. */
static void close_window_later(wui_tk_yasl_window *window)
{
    wui_tk_surface *surface = wui_tk_yasl_ui_surface(window);
    if (!surface || !wui_tk_surface_busy(surface)) {
        wui_tk_yasl_window_close(window);
        return;
    }
    /* The close must not run inside the dispatch. Without memory for the
     * queue the window stays open. */
    (void)wui_tk_surface_post(surface, close_window_post, window);
}

void app_tabs_close(wui_tk_yasl_window *window, int index)
{
    struct app_tabs *tabs = app_tabs_of(window);
    struct app_tab *entry = app_tabs_entry(tabs, index);
    if (!app_tab_is_live(entry))
        return;
    uint64_t now = wui_tk_yasl_window_frame_time_ms(window);
    bool active = index == tabs->active;
    /* The entry becomes a closing display entry. It keeps the content until
     * the app retires it, so no callback frees the content. */
    const char *title = app_tab_title(entry);
    entry->label = title ? strdup(title) : NULL;
    entry->retire_at_ms = now + APP_TABS_CLOSE_MS;
    if (active)
        tabs->active = next_live_entry(tabs, index);
    bool more = app_tabs_live_count(tabs) > 0;
    if (more)
        wui_tk_tabbar_begin_close(&tabs->tabbar, index, now);
    app_tabs_publish(tabs);
    if (!more) {
        app_tabs_mount_content(tabs);
        close_window_later(window);
        return;
    }
    /* Keep the bar reservation until the app retires the closing entry. */
    app_tabs_update_title(tabs);
    app_tabs_relayout(window);
    if (wui_tk_yasl_window_surface(window)) {
        wui_tk_yasl_window_repaint_all(window);
        wui_tk_yasl_window_redraw(window);
    }
}

void app_tabs_select(wui_tk_yasl_window *window, int index)
{
    struct app_tabs *tabs = app_tabs_of(window);
    if (!app_tab_is_live(app_tabs_entry(tabs, index)) || index == tabs->active)
        return;
    tabs->active = index;
    app_tabs_publish(tabs);
    app_tabs_update_title(tabs);
    app_tabs_relayout(window);
    if (wui_tk_yasl_window_surface(window)) {
        wui_tk_yasl_window_repaint_all(window);
        wui_tk_yasl_window_redraw(window);
    }
}

void app_tabs_reorder(wui_tk_yasl_window *window, int from, int to)
{
    struct app_tabs *tabs = app_tabs_of(window);
    if (!tabs || from == to || from < 0 || to < 0 ||
        from >= tabs->count || to >= tabs->count)
        return;
    if (!app_tab_is_live(app_tabs_entry(tabs, from)) ||
        !app_tab_is_live(app_tabs_entry(tabs, to)))
        return;
    app_tab_id id = tabs->ids[from];
    if (from < to)
        memmove(&tabs->ids[from], &tabs->ids[from + 1],
                (size_t)(to - from) * sizeof(*tabs->ids));
    else
        memmove(&tabs->ids[to + 1], &tabs->ids[to],
                (size_t)(from - to) * sizeof(*tabs->ids));
    tabs->ids[to] = id;
    wui_tk_tabbar_move_tab(&tabs->tabbar, from, to);
    wui_tk_widget_invalidate_flags(&tabs->root, WUI_TK_WIDGET_INVALIDATE_LAYOUT);
    if (tabs->active == from)
        tabs->active = to;
    else if (from < to && tabs->active > from && tabs->active <= to)
        tabs->active--;
    else if (from > to && tabs->active >= to && tabs->active < from)
        tabs->active++;
    app_tabs_publish(tabs);
    app_tabs_update_title(tabs);
    if (wui_tk_yasl_window_surface(window))
        wui_tk_yasl_window_redraw(window);
}

app_tab_id app_tabs_unbind(wui_tk_yasl_window *window, int index)
{
    struct app_tabs *tabs = app_tabs_of(window);
    struct app_tab *entry = app_tabs_entry(tabs, index);
    if (!app_tab_is_live(entry))
        return 0;
    void *content = entry->content;
    /* Unmount the widget first. The window can then close without a child
     * of the destroyed UI. */
    if (tabs->mounted && tabs->mounted ==
            (entry->ops->widget ? entry->ops->widget(content) : NULL)) {
        wui_tk_widget_remove_child(&tabs->root, tabs->mounted);
        tabs->mounted = NULL;
        tabs->mounted_content = NULL;
        wui_tk_widget_invalidate_flags(&tabs->root, WUI_TK_WIDGET_INVALIDATE_MEASURE);
    }
    /* The content now holds no window. Its reports find no window, so they
     * reach no view. */
    if (entry->ops->set_window)
        entry->ops->set_window(content, NULL);
    app_tab_id id = detach_entry(tabs, index);
    if (!id)
        return 0;
    if (tabs->active < 0)
        tabs->active = next_live_entry(tabs, index);
    app_tabs_publish(tabs);
    if (tabs->active < 0) {
        close_window_later(window);
        return id;
    }
    app_tabs_update_title(tabs);
    app_tabs_relayout(window);
    if (wui_tk_yasl_window_surface(window)) {
        wui_tk_yasl_window_repaint_all(window);
        wui_tk_yasl_window_redraw(window);
    }
    return id;
}

bool app_tabs_bind(wui_tk_yasl_window *window, app_tab_id id, int slot)
{
    struct app_tabs *tabs = app_tabs_of(window);
    struct app_tab *entry = tabs ? app_tab_model_get(tabs->spec.model, id) : NULL;
    if (!entry || entry->window)
        return false;
    if (!app_tab_is_live(entry) || app_tab_exited(entry))
        return false;
    void *content = entry->content;
    int at = insert_entry(tabs, id, slot);
    if (at < 0)
        return false;
    /* Binds the content to its new window before input resumes. The host
     * stays the model, so the reports follow the tab. */
    if (entry->ops->set_window)
        entry->ops->set_window(content, window);
    tabs->active = at;
    app_tabs_publish(tabs);
    if (app_tabs_live_count(tabs) > 1)
        wui_tk_tabbar_begin_open(&tabs->tabbar, at, wui_tk_yasl_window_frame_time_ms(window));
    app_tabs_update_title(tabs);
    app_tabs_relayout(window);
    if (wui_tk_yasl_window_surface(window))
        wui_tk_yasl_window_redraw(window);
    return true;
}

bool app_tabs_move(wui_tk_yasl_window *from, int index, wui_tk_yasl_window *to, int slot)
{
    struct app_tabs *source = app_tabs_of(from);
    struct app_tabs *target = app_tabs_of(to);
    if (!source || !target || source == target || wui_tk_yasl_window_closed(to) ||
        source->spec.model != target->spec.model)
        return false;
    struct app_tab *entry = app_tabs_entry(source, index);
    if (!app_tab_is_live(entry) || app_tab_exited(entry))
        return false;
    struct app_tab_model *model = source->spec.model;
    app_tab_id id = app_tabs_unbind(from, index);
    if (!id)
        return false;
    if (app_tabs_bind(to, id, slot))
        return true;
    /* No window took the tab, so it returns to the source. The model destroys
     * the tab when the source is closed or refuses it. */
    if (wui_tk_yasl_window_closed(from) || !app_tabs_bind(from, id, index))
        app_tab_model_destroy(model, id);
    return false;
}

wui_tk_yasl_window *app_tabs_detach(wui_tk_yasl_window *window, int index)
{
    struct app_tabs *tabs = app_tabs_of(window);
    if (!tabs || app_tabs_live_count(tabs) <= 1)
        return NULL;
    app_tab_id id = app_tabs_unbind(window, index);
    if (!id)
        return NULL;
    wui_tk_yasl_window *next = tabs->spec.open_window
        ? tabs->spec.open_window(tabs->spec.ud, id, NULL, wui_tk_yasl_window_size(window))
        : NULL;
    if (!next && !app_tabs_bind(window, id, index)) {
        /* No window took the tab and the source did not take it back, so the
         * model destroys it. */
        app_tab_model_destroy(tabs->spec.model, id);
        return NULL;
    }
    return next;
}

void app_tabs_release(struct app_tabs *tabs)
{
    if (!tabs)
        return;
    struct app_tab_model *model = tabs->spec.model;
    /* The root goes after this call and takes its children with it. A tab
     * in flight keeps its widget, so unmount the content first. */
    if (tabs->mounted) {
        wui_tk_widget_remove_child(&tabs->root, tabs->mounted);
        tabs->mounted = NULL;
        tabs->mounted_content = NULL;
    }
    for (int i = 0; i < tabs->count; i++) {
        app_tab_id id = tabs->ids[i];
        struct app_tab *entry = app_tab_model_get(model, id);
        if (!entry)
            continue;
        entry->window = NULL;
        if (id == model->flight.tab) {
            /* The drag still moves this tab. It outlives the window. */
            if (entry->ops->set_window)
                entry->ops->set_window(entry->content, NULL);
            continue;
        }
        app_tab_model_destroy(model, id);
    }
    tabs->count = 0;
    tabs->active = -1;
}

void app_tabs_set_theme(wui_tk_yasl_window *window,
                        const struct wsap_vtcore_theme *theme)
{
    struct app_tabs *tabs = app_tabs_of(window);
    if (!tabs || !theme)
        return;
    tabs->spec.theme = theme;
    wui_tk_tabbar_set_bg_color(&tabs->tabbar, wui_tk_color_from_argb32(theme->bg));
    for (int i = 0; i < tabs->count; i++) {
        const struct app_tab *entry = app_tabs_entry(tabs, i);
        if (entry && entry->content && entry->ops->set_theme)
            entry->ops->set_theme(entry->content, theme);
    }
    wui_tk_yasl_window_set_background(window, theme->bg);
    wui_tk_yasl_window_redraw(window);
}

/* Takes the due closing entries out of one window. Their tabs stay in the
 * model, and no window holds them. */
static void retire_entries(struct app_tabs *tabs, uint64_t now_ms)
{
    bool changed = false;
    for (int i = tabs ? tabs->count - 1 : -1; i >= 0; i--) {
        struct app_tab *entry = app_tabs_entry(tabs, i);
        if (!entry || app_tab_is_live(entry) || now_ms < entry->retire_at_ms)
            continue;
        (void)detach_entry(tabs, i);
        changed = true;
    }
    if (!changed)
        return;
    /* The bar gives back the space of the closing entries. The content takes
     * it at the next layout. No frame follows by itself, so ask for one. */
    app_tabs_publish(tabs);
    wui_tk_widget_invalidate_flags(&tabs->root, WUI_TK_WIDGET_INVALIDATE_MEASURE);
    if (wui_tk_yasl_window_surface(tabs->window))
        wui_tk_yasl_window_redraw(tabs->window);
}

void app_tabs_service(struct app_tab_model *model, uint64_t now_ms)
{
    if (!model)
        return;
    /* First each window drops its due entries. This changes no model entry
     * count, so the table stays in place. */
    for (int i = 0; i < model->count; i++) {
        const struct app_tab *entry = &model->tabs[i];
        if (!app_tab_is_live(entry) && entry->retire_at_ms <= now_ms &&
            entry->window && !wui_tk_yasl_window_closed(entry->window))
            retire_entries(app_tabs_of(entry->window), now_ms);
    }
    /* Then the model destroys each closing tab that no window holds. The tab
     * of a running drag stays, because the end of the drag settles it. */
    for (int i = model->count - 1; i >= 0; i--) {
        if (i >= model->count)
            continue;
        const struct app_tab *entry = &model->tabs[i];
        if (!app_tab_is_live(entry) && !entry->window &&
            entry->id != model->flight.tab)
            app_tab_model_destroy(model, entry->id);
    }
}
