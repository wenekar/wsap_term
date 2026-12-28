#ifndef TERMINAL_INTERNAL_H
#define TERMINAL_INTERNAL_H

#include <stdalign.h>

#include <wui_tk/accessibility.h>
#include <wui_tk/font.h>
#include <wui_tk/host_yasl.h>
#include <wui_tk/input.h>
#include <wui_tk/view.h>
#include <wui_tk/widgets.h>
#include "session/session.h"
#include "terminal/key_set.h"
#include "terminal/selection.h"
#include "terminal/terminal.h"
#include <wsap_vtcore/wsap_vtcore.h>
#include <yasl/yasl.h>

static inline struct wsap_vtcore_vector2i term_vec_from_geom(wui_tk_vec2i v)
{
    return (struct wsap_vtcore_vector2i){ .x = v.x, .y = v.y };
}

struct terminal_preedit {
    char text[256];
    int cursor_begin, cursor_end;
    wui_tk_rect2i caret;
    uint32_t fg;
    uint32_t bg;
};

/* The byte lengths and the offsets of the accessibility document. A node
 * reports the whole document, and a read starts at its own range. */
struct accessibility_document {
    size_t history_length;
    size_t length;
    size_t caret_offset;
    size_t selection_start;
    size_t selection_end;
    uint64_t version;
    bool has_selection;
};

struct terminal_view {
    wui_tk_widget widget;
    /* The snapshot view version of the scan that set blink_cells, plus per-row
     * blink cache rotated by v->scrolled for incremental scans. */
    uint64_t blink_version;
    uint64_t *blink_row_keys;
    uint8_t *blink_row_flags;
    int blink_row_count;
    int blink_row_cap;
    uint64_t visual_bell_until_ms;
    /* The timer that scrolls the text while a selection drag holds the
     * pointer above or below the view, and the lines of its next step. */
    uint64_t autoscroll_timer;
    int autoscroll_lines;
    /* A partial history row must not become a mouse report or a cursor key. */
    enum terminal_scroll_target {
        SCROLL_HISTORY, SCROLL_MOUSE, SCROLL_ALTERNATE,
    } scroll_target;
    wui_tk_vec2f scroll_remainder; /* Device pixels toward the next cell. */
    /* Last cell reported to the program, or (-1, -1) after reset. */
    wui_tk_vec2i pointer_cell;
    /* Last hovered cell and snapshot version for link-hover caching. */
    wui_tk_vec2i hover_cell;
    uint64_t hover_snapshot_version;
    /* Cursor policy cached in capture_frame() while the core lock is held. */
    wui_tk_cursor cached_pointer_cursor;
    bool cached_mouse_off;
    bool cached_cursor_valid;
    bool mouse_captured;
    bool hover_link;
    bool drop_hover;
    bool opening_link;
    bool blink_cells;
    /* The held keys whose press this view decided. The record follows the
     * terminal when its tab moves to another window. */
    struct terminal_held_keys held_keys;

    /* The byte offset of each logical history line in the accessibility
     * document, its byte length, and the history rows that it covers. The
     * provider reads a range from the document and keeps no text. The index
     * lines are [line_first, line_count) of the store. When old lines leave
     * the history, line_first and the origins move, and the other entries
     * stay. An entry offset or row minus its origin gives the value in the
     * current document. */
    struct terminal_text_line {
        size_t offset;
        size_t bytes;
        size_t row;
        size_t rows;
    } *accessibility_lines;
    size_t accessibility_line_first;
    size_t accessibility_line_count;
    size_t accessibility_line_capacity;
    size_t accessibility_offset_origin;
    size_t accessibility_row_origin;
    /* The byte length of the history part, the history rows and the first
     * line that it covers, its generation, epoch, and width, and whether its
     * last line continues into the screen. That open line keeps its trailing
     * blanks in the index. open_blanks counts them: they drop when the rows
     * below hold no text. */
    size_t accessibility_history_length;
    size_t accessibility_open_blanks;
    size_t accessibility_rows;
    uint64_t accessibility_generation;
    uint64_t accessibility_epoch;
    uint64_t accessibility_first_line;
    int accessibility_cols;
    bool accessibility_open_line;
    bool accessibility_valid;
    wui_tk_accessibility_text_provider accessibility_provider;
    /* The document cache of one provider publish. The first lock call updates
     * the persistent live snapshot and takes one measure, and every length and
     * read call reuses them. The unlock at depth zero invalidates the publish
     * cache while retaining accessibility_snapshot for in-place reuse. The term
     * lock is held for the whole cache life, so other threads cannot change the
     * term. The lock depth and the cache change and are read only under the
     * term lock. The holder thread can still change the term, because the term
     * lock nests. A length or read call then compares the history generation
     * and the history rows with the values of the fill, and fills the cache
     * again when one changed. A change of the screen rows alone shows at the
     * next provider lock. */
    struct wsap_vtcore_snapshot *accessibility_snapshot;
    struct accessibility_document accessibility_document;
    uint64_t accessibility_document_generation;
    int accessibility_document_rows;
    int accessibility_lock_depth;
    bool accessibility_document_valid;
    /* Cached result of the last live-screen document measure for
     * accessibility_snapshot, avoiding redundant scans when unchanged. */
    struct accessibility_document accessibility_measure_doc;
    uint64_t accessibility_measure_snap_version;
    uint64_t accessibility_measure_history_gen;
    int accessibility_measure_history_rows;
    int accessibility_measure_scroll_offset;
    bool accessibility_measure_has_selection;
    bool accessibility_measure_valid;
    /* The time of the last text build, the timer that sends the text of a
     * burst, and the node values of that build. A build runs at most once
     * each ACCESSIBILITY_TEXT_INTERVAL_MS. */
    uint64_t accessibility_built_ms;
    uint64_t accessibility_built_render_version;
    uint64_t accessibility_timer;
    uint64_t accessibility_text_version;
    size_t accessibility_caret_offset;
    size_t accessibility_selection_start;
    size_t accessibility_selection_end;
    struct wsap_vtcore *accessibility_text_term;
    bool accessibility_text_valid;

    struct terminal_preedit preedit;
    bool blink_suppressed;
};

enum ctx_action {
    CTX_ACTION_COPY = 1,
    CTX_ACTION_PASTE,
    CTX_ACTION_SELECT_ALL,
    CTX_ACTION_OPEN_LINK,
    CTX_ACTION_RESET_VIEW,
    CTX_ACTION_THEMES,
    CTX_ACTION_SETTINGS,
    CTX_ACTION_THEME_BASE = 100,
};

/* One terminal content: one session and its widgets. It has no tab state. */
struct terminal {
    wui_tk_yasl_window *window;
    /* The loop and font session of the window at creation. The content keeps
     * them, because a detached content still owns timers and queries metrics. */
    struct yasl_loop *loop;
    wui_tk_font_session *fonts;
    const struct terminal_config *config;
    struct terminal_host host;
    /* The committed cell-font descriptor, the metrics that it resolved to,
     * and the wui_tk font epoch of that resolution. A fit commits all three
     * only after a successful metrics query. */
    wui_tk_grid_font font;
    wui_tk_grid_cell_metrics metrics;
    uint64_t font_epoch;

    /* The state of the tab content adapter of the app. A terminal that no
     * tab owns leaves it NULL. */
    void *content_state;

    struct wsap_vtcore_theme theme;
    struct terminal_theme_picker theme_picker;
    char *applied_font_family;
    wui_tk_list_item *menu_theme_items;
    wui_tk_vec2i ctx_click;
    enum wsap_vtcore_color_scheme host_scheme;
    int applied_font_size;
    enum wsap_vtcore_cursor_style applied_cursor_style;
    int font_size;

    struct session session;
    struct text_selection selection;
    /* The last grid that the content widget gave the session. */
    wui_tk_vec2i grid;
    struct wsap_vtcore_snapshot *snapshot;
    struct terminal_graphics *graphics;
    struct terminal_graphics_layers frame_graphics;
    /* Earliest visible animation deadline recorded by terminal_graphics_capture()
     * on the UI thread, or zero when no visible animation is playing. */
    uint64_t graphics_next_ms;
    /* terminal_prepare() updates the snapshot once for each frame. It hands
     * that update to terminal_frame_source() in the same frame. These fields
     * hold the frame serial and the terminal of the waiting update.
     * snapshot_frame is zero when no update waits. */
    uint64_t frame_serial;
    uint64_t snapshot_frame;
    const struct wsap_vtcore *snapshot_term;
    wui_tk_rect2i ime_caret;
    float ime_scale;

    wui_tk_scrollview *scrollview;
    struct terminal_view view;

    bool applied_cursor_blink;
    bool exited;
    bool focused;
};

static inline struct terminal *terminal_of_view(const struct wui_tk_widget *widget)
{
    return WUI_TK_CONTAINER_OF((struct wui_tk_widget *)widget, struct terminal,
                               view.widget);
}

/* The metrics of the committed font. A terminal that never fitted a font
 * gives all-zero metrics, and every caller treats that as "no cells". */
static inline const wui_tk_grid_cell_metrics *terminal_font_metrics(
    const struct terminal *terminal)
{
    static const wui_tk_grid_cell_metrics empty;
    return terminal ? &terminal->metrics : &empty;
}

/* Returns the cell width of row `row`, doubled on a wide line. */
int terminal_row_cell_width(const struct terminal *terminal, int row);
/* Returns the column count of row `row`, halved on a wide line. */
int terminal_row_cols(const struct terminal *terminal, int row);

bool terminal_view_init(struct terminal *terminal);
void terminal_view_attach(struct terminal *terminal);
/* Stops the scroll steps of a selection drag. Call it before the terminal
 * leaves its window or its loop. */
void terminal_view_stop_autoscroll(struct terminal *t);
wui_tk_rect2i terminal_view_rect(const struct terminal *terminal);
wui_tk_vec2i terminal_cell_at(const struct terminal *terminal,
                              wui_tk_vec2i pos);
bool terminal_pointer_selects_text(const struct wsap_vtcore *t);
void terminal_view_set_preedit(struct terminal *terminal, const char *text,
                               int cursor_begin, int cursor_end,
                               wui_tk_rect2i caret, uint32_t fg, uint32_t bg);

/* Return whether the captured cursor is visible at this blink phase. */
bool terminal_cursor_visible(const struct terminal *terminal, uint64_t now_ms);
/* Position the IME caret and preedit text from the captured frame. */
void terminal_update_ime(struct terminal *terminal);
void terminal_scan_blink(struct terminal_view *view,
                         const struct wsap_vtcore_snapshot *snap);

struct wsap_vtcore_modes terminal_input_modes(const struct terminal *terminal);
bool terminal_key(struct terminal *terminal,
                  const wui_tk_input_key_event *key);
void terminal_text(struct terminal *terminal, const char *text, size_t len);
void terminal_copy(struct terminal *terminal);
void terminal_select_all(struct terminal *terminal);

/* Read the history and viewport sizes together under the core lock. */
wui_tk_scroll_metrics terminal_scroll_metrics(struct wsap_vtcore *term);

void terminal_open_ctx_menu(struct terminal *terminal, wui_tk_vec2i at);
void terminal_ctx_menu_perform(struct terminal *terminal, int action);

uint64_t terminal_next_blink_ms(struct terminal *terminal, uint64_t now_ms);
bool terminal_text_blink_on(const struct terminal *terminal, uint64_t now_ms);
uint64_t terminal_next_text_blink_ms(struct terminal *terminal,
                                     uint64_t now_ms);

#endif
