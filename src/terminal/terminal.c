#define _GNU_SOURCE

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "terminal/graphics.h"
#include "terminal/internal.h"
#include <wui_tk/platform.h>

static const char *content_title(const struct terminal *t)
{
    return t ? session_title(&t->session) : NULL;
}

static void report_output(struct terminal *t)
{
    if (t->host.output)
        t->host.output(t->host.ud, t);
    else if (t->window)
        wui_tk_yasl_window_redraw(t->window);
}

static void report_title(struct terminal *t)
{
    if (t->host.title_changed)
        t->host.title_changed(t->host.ud, t);
}

/* Every path that drops this redraw request, such as a hidden window or an
 * inactive tab, requests a redraw when the terminal shows again. That frame
 * reads the terminal, so the output needs no further reports until then. */
static void session_output(void *ud)
{
    struct terminal *t = ud;
    session_hold_output(&t->session);
    report_output(t);
}

static void session_title_changed(void *ud)
{
    report_title(ud);
}

static void session_clipboard(void *ud, const char *text, bool primary)
{
    struct terminal *t = ud;
    if (t->window && wui_tk_yasl_window_surface(t->window))
        wui_tk_yasl_window_copy(t->window,
                                primary ? WUI_TK_YASL_PRIMARY : WUI_TK_YASL_CLIPBOARD,
                                text);
}

static void session_exited(void *ud)
{
    struct terminal *t = ud;
    t->exited = true;
    if (t->host.exited)
        t->host.exited(t->host.ud, t);
}

static void session_bell(void *ud)
{
    struct terminal *t = ud;
    if (!t->config->visual_bell)
        return;
    t->view.visual_bell_until_ms = yasl_time_ns() / 1000000 + 100;
    if (t->window)
        wui_tk_yasl_window_redraw(t->window);
}

static const struct session_host SESSION_HOST = {
    .output = session_output,
    .title = session_title_changed,
    .clipboard = session_clipboard,
    .exited = session_exited,
    .bell = session_bell,
};

/* The cell grid of a content box. The content widget is the one owner of
 * these dimensions. */
static wui_tk_vec2i content_grid(const wui_tk_grid_cell_metrics *metrics,
                                 wui_tk_vec2i px)
{
    wui_tk_vec2i grid = {
        .x = px.x > 0 && metrics->cell_w > 0 ? px.x / metrics->cell_w : 0,
        .y = px.y > 0 && metrics->cell_h > 0 ? px.y / metrics->cell_h : 0,
    };
    if (grid.x > WSAP_VTCORE_MAX_COLS)
        grid.x = WSAP_VTCORE_MAX_COLS;
    return wui_tk_vec2i_max(grid, wui_tk_vec2i_splat(1));
}

/* The core needs the cell size for CSI 14 t and CSI 16 t. The font metrics
 * give it. An unchanged size sends no report. */
static void sync_cell_pixels(struct terminal *t)
{
    if (!t->session.term)
        return;
    const wui_tk_grid_cell_metrics *m = terminal_font_metrics(t);
    session_set_cell_pixels(&t->session, wui_tk_vec2i_make(m->cell_w, m->cell_h));
}

/* The unit of a font descriptor scale. 120 is the 1x scale. */
#define TERMINAL_SCALE_1X 120

static uint32_t content_scale(const struct terminal *t)
{
    if (t->window)
        return wui_tk_yasl_window_scale_120(t->window);
    return t->font.scale_120 ? t->font.scale_120 : TERMINAL_SCALE_1X;
}

/* The current font epoch of wui_tk. 0 means unknown, and a fit then runs. */
static uint64_t font_epoch(const struct terminal *t)
{
    uint64_t epoch = 0;
    if (t && t->fonts)
        (void)wui_tk_font_get_epoch(t->fonts, &epoch);
    return epoch;
}

/*
 * Resolves the cell metrics of the requested font and commits the
 * descriptor, the metrics, and the epoch only after a successful query.
 * A committed fit with the same descriptor and epoch is a no-op, so the
 * per-frame calls cheaply pick up a settings change of wui_tk.
 */
static bool fit_font(struct terminal *t, int size_pt)
{
    uint32_t scale = content_scale(t);
    if (size_pt < 1)
        return false;
    if (size_pt < WUI_TK_FONT_MIN_SIZE_PT)
        size_pt = WUI_TK_FONT_MIN_SIZE_PT;
    if (size_pt > WUI_TK_FONT_MAX_SIZE_PT)
        size_pt = WUI_TK_FONT_MAX_SIZE_PT;
    wui_tk_grid_font want = { .size_pt = size_pt, .scale_120 = scale };
    uint64_t epoch = font_epoch(t);
    if (epoch && epoch == t->font_epoch &&
        want.size_pt == t->font.size_pt && want.scale_120 == t->font.scale_120) {
        sync_cell_pixels(t);
        return true;
    }
    wui_tk_grid_cell_metrics m;
    if (wui_tk_grid_get_cell_metrics(t->fonts, want, &m) != WUI_TK_OK)
        return false;
    t->font = want;
    t->font_size = size_pt;
    t->font_epoch = epoch;
    if (m.cell_w != t->metrics.cell_w || m.cell_h != t->metrics.cell_h)
        t->view.scroll_remainder = (wui_tk_vec2f){0};
    t->metrics = m;
    sync_cell_pixels(t);
    return true;
}

/* The host preference. Zero means no preference, and the core then
 * compares the theme colors. */
static enum wsap_vtcore_color_scheme host_color_scheme(void)
{
    unsigned appearance = yasl_get_appearance();
    if (appearance & YASL_APPEARANCE_DARK)
        return WSAP_VTCORE_COLOR_SCHEME_DARK;
    if (appearance & YASL_APPEARANCE_LIGHT)
        return WSAP_VTCORE_COLOR_SCHEME_LIGHT;
    return WSAP_VTCORE_COLOR_SCHEME_UNKNOWN;
}

static wui_tk_vec2i default_content_size(const wui_tk_yasl_window *w)
{
    wui_tk_yasl_host *host = wui_tk_yasl_window_host(w);
    return wui_tk_yasl_default_size(host ? host->config : NULL,
                                    wui_tk_yasl_host_fonts(host));
}

_Static_assert(alignof(struct terminal) <= 64,
               "the content allocation must hold the session alignment");

struct terminal *terminal_create(wui_tk_yasl_window *window,
                                 const struct terminal_spec *spec)
{
    if (!spec || !spec->config || !window)
        return NULL;
    struct terminal *t = aligned_alloc(64, (sizeof(*t) + 63) & ~(size_t)63);
    if (!t)
        return NULL;
    memset(t, 0, sizeof(*t));
    wui_tk_yasl_host *whost = wui_tk_yasl_window_host(window);
    const wui_tk_yasl_config *wcfg = whost ? whost->config : NULL;
    t->window = window;
    t->loop = whost->loop;
    t->fonts = wui_tk_yasl_host_fonts(whost);
    t->config = spec->config;
    t->host = spec->host;
    t->theme_picker = spec->theme_picker;
    if (spec->theme)
        t->theme = *spec->theme;
    /* The app has no appearance-change event. Read the host preference
     * once. Each theme change applies this value. */
    t->host_scheme = host_color_scheme();
    t->snapshot = wsap_vtcore_snapshot_new();
    if (!t->snapshot)
        goto fail;
    t->applied_font_size = wcfg ? wcfg->font_size : 0;
    t->applied_cursor_style = spec->config->cursor_style;
    t->applied_cursor_blink = spec->config->cursor_blink;
    t->focused = true;
    if (wcfg && wcfg->font_family && !(t->applied_font_family = strdup(wcfg->font_family)))
        goto fail;
    if (t->applied_font_size < 1)
        t->applied_font_size = spec->font_size > 0 ? spec->font_size : 12;
    if (!fit_font(t, spec->font_size > 0 ? spec->font_size : t->applied_font_size))
        goto fail;

    char default_loc[128];
    const char *locale = spec->config->locale;
    if (!locale || !locale[0] || strcmp(locale, "auto") == 0) {
        wui_tk_platform_locale_default(default_loc, sizeof(default_loc));
        locale = default_loc;
    }
    wui_tk_vec2i px = spec->content_size;
    if (px.x <= 0 || px.y <= 0)
        px = default_content_size(window);
    const wui_tk_grid_cell_metrics *metrics = terminal_font_metrics(t);
    wui_tk_vec2i grid = content_grid(metrics, px);
    const wui_tk_app_identity *identity = wui_tk_app_identity_current();
    const struct session_spec session_spec = {
        .app_id = identity ? identity->id : "",
        .command = spec->config->command,
        .cwd = spec->cwd,
        .locale = locale,
        .grid = grid,
        .cell_pixels = wui_tk_vec2i_make(metrics->cell_w, metrics->cell_h),
        .graphics = terminal_graphics_receive,
        .graphics_ud = t,
        .scrollback = spec->config->scrollback,
        .theme = t->theme,
        .color_scheme = t->host_scheme,
        .cursor_style = spec->config->cursor_style,
        .cursor_blink = spec->config->cursor_blink,
    };
    if (!session_init(&t->session, wui_tk_yasl_window_host(window)->loop, &session_spec))
        goto fail;
    t->grid = grid;
    session_set_host(&t->session, &SESSION_HOST, t);
    if (!terminal_view_init(t))
        goto fail;
    terminal_view_attach(t);
    return t;

fail:
    if (t->session.term)
        session_fini(&t->session);
    terminal_graphics_destroy(t->graphics);
    wsap_vtcore_snapshot_free(t->snapshot);
    free(t->applied_font_family);
    free(t);
    return NULL;
}

void terminal_destroy(struct terminal *t)
{
    if (!t)
        return;
    wui_tk_widget_destroy(wui_tk_scrollview_widget(t->scrollview));
    session_fini(&t->session);
    terminal_graphics_destroy(t->graphics);
    free(t->menu_theme_items);
    terminal_view_stop_autoscroll(t);
    if (t->view.accessibility_timer && t->loop)
        yasl_loop_del_timer(t->loop, t->view.accessibility_timer);
    wsap_vtcore_snapshot_free(t->view.accessibility_snapshot);
    free(t->view.accessibility_lines);
    free(t->view.blink_row_keys);
    free(t->view.blink_row_flags);
    wsap_vtcore_snapshot_free(t->snapshot);
    free(t->applied_font_family);
    free(t);
}

void *terminal_content_state(const struct terminal *t)
{
    return t ? t->content_state : NULL;
}

void terminal_set_content_state(struct terminal *t, void *state)
{
    if (t)
        t->content_state = state;
}

void terminal_set_window(struct terminal *t, wui_tk_yasl_window *window)
{
    if (!t)
        return;
    wui_tk_yasl_window *old = t->window;
    terminal_view_stop_autoscroll(t);
    t->window = window;
    if (window) {
        wui_tk_font_session *fonts = wui_tk_yasl_host_fonts(wui_tk_yasl_window_host(window));
        if (fonts)
            t->fonts = fonts;
    }
    /* The new window needs the caret even if its scale and grid match. */
    t->ime_scale = 0.0f;
    /* A detached content leaves no text input target behind. */
    if (!window && old && wui_tk_yasl_window_surface(old))
        yasl_surface_set_text_input(wui_tk_yasl_window_surface(old),
                                    &(struct yasl_text_input){0});
    /* The document rows belong to the old window. */
    t->view.accessibility_line_first = 0;
    t->view.accessibility_line_count = 0;
    t->view.accessibility_history_length = 0;
    t->view.accessibility_rows = 0;
    t->view.accessibility_open_line = false;
    t->view.accessibility_valid = false;
    t->view.accessibility_measure_valid = false;
    /* The frame clock belongs to the old window. */
    t->view.accessibility_text_valid = false;
    t->view.accessibility_built_render_version = 0;
    if (!window)
        return;
    t->loop = wui_tk_yasl_window_host(window)->loop;
    /* Apply the font settings and the font scale of the destination. */
    terminal_restyle(t);
    fit_font(t, t->font_size);
    sync_cell_pixels(t);
    if (wui_tk_yasl_window_surface(window))
        wui_tk_yasl_window_redraw(window);
}

struct wui_tk_widget *terminal_widget(struct terminal *t)
{
    return t ? wui_tk_scrollview_widget(t->scrollview) : NULL;
}

struct wui_tk_widget *terminal_input_widget(struct terminal *t)
{
    return t ? &t->view.widget : NULL;
}

struct session *terminal_session(struct terminal *t)
{
    return t ? &t->session : NULL;
}

wui_tk_grid_font terminal_font(const struct terminal *t)
{
    return t ? t->font : (wui_tk_grid_font){0};
}

const char *terminal_title(const struct terminal *t)
{
    return content_title(t);
}

uint32_t terminal_background(const struct terminal *t)
{
    if (!t)
        return 0;
    const struct wsap_vtcore_view *view = wsap_vtcore_snapshot_view(t->snapshot);
    return view->size.x ? view->palette[WSAP_VTCORE_PALETTE_BG] : t->theme.bg;
}

int terminal_font_size(const struct terminal *t)
{
    return t ? t->font_size : 0;
}

bool terminal_exited(const struct terminal *t)
{
    return t && t->exited;
}

void terminal_commit_geometry(struct terminal *t)
{
    if (!t || !t->view.widget.parent || !t->session.term)
        return;
    wui_tk_vec2i box = wui_tk_rect2i_size(t->view.widget.bounds);
    if (box.x <= 0 || box.y <= 0)
        return;
    wui_tk_vec2i grid = content_grid(terminal_font_metrics(t), box);
    if (wui_tk_vec2i_eq(grid, t->grid))
        return;
    t->grid = grid;
    session_resize(&t->session, grid);
}

void terminal_set_theme(struct terminal *t,
                        const struct wsap_vtcore_theme *theme)
{
    if (!t || !theme)
        return;
    t->theme = *theme;
    if (!t->session.term)
        return;
    /* Set the host preference first. The theme change can then report the
     * final scheme once. */
    wsap_vtcore_set_color_scheme(t->session.term, t->host_scheme);
    wsap_vtcore_set_theme(t->session.term, &t->theme);
    if (t->window)
        wui_tk_yasl_window_redraw(t->window);
}

static bool same_text(const char *a, const char *b)
{
    if (!a || !b)
        return a == b;
    return strcmp(a, b) == 0;
}

void terminal_restyle(struct terminal *t)
{
    if (!t || !t->window)
        return;
    const wui_tk_yasl_config *wcfg = wui_tk_yasl_window_host(t->window)->config;
    const struct terminal_config *cfg = t->config;
    bool family_changed = !same_text(t->applied_font_family, wcfg->font_family);
    bool size_changed = t->applied_font_size != wcfg->font_size;
    bool font_changed = family_changed || size_changed;
    bool cursor_changed = t->applied_cursor_style != cfg->cursor_style ||
        t->applied_cursor_blink != cfg->cursor_blink;

    int size = t->font_size +
        (size_changed ? wcfg->font_size - t->applied_font_size : 0);
    /* The family belongs to the process-wide font settings, which the app
     * applies. A fit picks the change up through the font epoch. */
    fit_font(t, size);
    if (cursor_changed)
        wsap_vtcore_set_cursor_default(t->session.term, cfg->cursor_style,
                                       !cfg->cursor_blink);
    if (family_changed) {
        char *family = wcfg->font_family ? strdup(wcfg->font_family) : NULL;
        if (family || !wcfg->font_family) {
            free(t->applied_font_family);
            t->applied_font_family = family;
        }
    }
    t->applied_font_size = wcfg->font_size;
    t->applied_cursor_style = cfg->cursor_style;
    t->applied_cursor_blink = cfg->cursor_blink;
    if (font_changed)
        wui_tk_yasl_window_repaint_all(t->window);
    wui_tk_yasl_window_redraw(t->window);
}

void terminal_adjust_font_size(struct terminal *t, int delta_pt)
{
    if (!t || !fit_font(t, t->font_size + delta_pt))
        return;
    if (t->window)
        wui_tk_yasl_window_repaint_all(t->window);
    if (t->window)
        wui_tk_yasl_window_redraw(t->window);
}

static bool capture_frame(struct terminal *t, struct wsap_vtcore *term, uint64_t now_ms)
{
    session_begin_read(&t->session);
    wsap_vtcore_lock(term);
    bool ok = wsap_vtcore_snapshot_update_frame(t->snapshot, term);
    if (ok) {
        const struct wsap_vtcore_view *view = wsap_vtcore_snapshot_view(t->snapshot);
        t->frame_graphics = terminal_graphics_capture(t, terminal_view_rect(t), view->size.y,
                                                       view->scroll_offset == 0, now_ms);
        t->view.cached_mouse_off = wsap_vtcore_modes(term).mouse == WSAP_VTCORE_MOUSE_OFF;
        char *shape = wsap_vtcore_pointer_shape(term);
        wui_tk_cursor cursor = WUI_TK_CURSOR_TEXT_INPUT;
        if (shape) {
            if (!strcmp(shape, "pointer"))
                cursor = WUI_TK_CURSOR_HAND;
            else if (!strcmp(shape, "default"))
                cursor = WUI_TK_CURSOR_ARROW;
            wsap_vtcore_text_free(shape);
        }
        t->view.cached_pointer_cursor = cursor;
        t->view.cached_cursor_valid = true;
    }
    wsap_vtcore_unlock(term);
    return ok;
}

void terminal_prepare(struct terminal *t, uint64_t now_ms)
{
    if (!t)
        return;
    t->frame_serial++;
    struct wsap_vtcore *term = t->session.term;
    if (!term || !t->window || wui_tk_yasl_window_closed(t->window))
        return;
    /* A settings change of wui_tk reaches the content here: the fit is a
     * no-op until the font epoch or the descriptor changes. */
    if (fit_font(t, t->font_size))
        terminal_commit_geometry(t);
    if (!capture_frame(t, term, now_ms))
        return;
    t->snapshot_frame = t->frame_serial;
    t->snapshot_term = term;
    bool blink_before = t->view.blink_cells;
    terminal_scan_blink(&t->view, t->snapshot);
    /* The UI tick runs before this capture. A new blink cell asks for one
     * more frame, and the next tick schedules the blink flip. */
    if (!blink_before && t->view.blink_cells)
        wui_tk_yasl_window_redraw(t->window);
    terminal_update_ime(t);
}

bool terminal_frame_source(struct terminal *t, uint64_t now_ms,
                           struct terminal_frame_source *out)
{
    if (!t || !out || !t->session.term)
        return false;
    struct wsap_vtcore *term = t->session.term;
    struct wsap_vtcore_snapshot *snap = t->snapshot;
    /* terminal_prepare() already updated this snapshot in the current
     * frame. Use that update. Do not take the write lock and diff the row
     * keys a second time. A frame without terminal_prepare() updates here. */
    if (t->snapshot_frame == t->frame_serial && t->snapshot_term == term) {
        t->snapshot_frame = 0;
    } else if (!capture_frame(t, term, now_ms)) {
        return false;
    }
    *out = (struct terminal_frame_source){
        .snapshot = snap,
        .graphics = t->frame_graphics,
        .font = t->font,
        .rect = terminal_view_rect(t),
        .cursor_visible = terminal_cursor_visible(t, now_ms),
        .text_blink_on = terminal_text_blink_on(t, now_ms),
    };
    return true;
}

void terminal_focus(struct terminal *t, bool focused)
{
    if (!t)
        return;
    t->focused = focused;
    if (t->session.term)
        wsap_vtcore_focus(t->session.term, focused);
    if (t->window)
        wui_tk_yasl_window_redraw(t->window);
}

void terminal_hide_scrollbar(struct terminal *t)
{
    if (t)
        wui_tk_scrollview_hide(t->scrollview);
}

bool terminal_scrollbar_visible(const struct terminal *t)
{
    return t && wui_tk_scrollview_is_shown(t->scrollview);
}

void terminal_paste(struct terminal *t, const char *text, size_t len)
{
    if (!t)
        return;
    errno = 0;
    if (!session_paste(&t->session, text, len)) {
        if (errno == EMSGSIZE) {
            char body[64];
            snprintf(body, sizeof(body), "Paste exceeds the %u MiB input limit.",
                     (unsigned)(WUI_TK_TEXT_LIMIT_INPUT / (1024u * 1024u)));
            wui_tk_platform_notify("Paste too large", body);
        }
        return;
    }
    wsap_vtcore_select_clear(t->session.term);
    wsap_vtcore_scroll_to(t->session.term, 0);
    if (t->window)
        wui_tk_yasl_window_redraw(t->window);
}
