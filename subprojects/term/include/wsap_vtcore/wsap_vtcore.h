#ifndef WSAP_VTCORE_H
#define WSAP_VTCORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "wsap_vtcore_input.h"
#include "wsap_vtcore_types.h"

#ifdef __cplusplus
extern "C" {
#endif

struct wsap_vtcore;
struct wsap_vtcore_snapshot;

#define WSAP_VTCORE_MAX_COLS 65535
#define WSAP_VTCORE_SCROLLBACK_DEFAULT 10000
#define WSAP_VTCORE_SCROLLBACK_MAX 1000000

#define WSAP_VTCORE_VERSION(major, minor, patch) (((major) << 16) | ((minor) << 8) | (patch))
#define WSAP_VTCORE_VERSION_MAJOR 0
#define WSAP_VTCORE_VERSION_MINOR 1
#define WSAP_VTCORE_VERSION_PATCH 0
#define WSAP_VTCORE_VERSION_CODE WSAP_VTCORE_VERSION(WSAP_VTCORE_VERSION_MAJOR, WSAP_VTCORE_VERSION_MINOR, WSAP_VTCORE_VERSION_PATCH)

typedef uint32_t wsap_vtcore_color;

#define WSAP_VTCORE_COLOR_SLOT 0x01000000u
#define WSAP_VTCORE_COLOR_SLOT_INDEX 0x1FFu
#define WSAP_VTCORE_COLOR_FG (WSAP_VTCORE_COLOR_SLOT | 0x100u)
#define WSAP_VTCORE_COLOR_BG (WSAP_VTCORE_COLOR_SLOT | 0x101u)
/* No color is set. The core never sets a color to this value. */
#define WSAP_VTCORE_COLOR_NONE 0u

static inline wsap_vtcore_color wsap_vtcore_color_index(int n)
{
    return WSAP_VTCORE_COLOR_SLOT | ((uint32_t)n & 0xFFu);
}

static inline wsap_vtcore_color wsap_vtcore_color_rgb(uint8_t r, uint8_t g, uint8_t b)
{
    return 0xFF000000u | (uint32_t)r << 16 | (uint32_t)g << 8 | b;
}

static inline bool wsap_vtcore_color_is_slot(wsap_vtcore_color c)
{
    return (c >> 24) == (WSAP_VTCORE_COLOR_SLOT >> 24);
}

WSAP_VTCORE_API bool wsap_vtcore_color_parse(const char *spec, uint32_t *argb);

struct wsap_vtcore_theme {
    uint32_t fg, bg, cursor;
    uint32_t ansi[16];
    bool interpolate_lab;
};

#ifdef __cplusplus
static_assert(sizeof(struct wsap_vtcore_theme) == 80, "theme struct must stay 80 bytes");
#else
_Static_assert(sizeof(struct wsap_vtcore_theme) == 80, "theme struct must stay 80 bytes");
#endif

WSAP_VTCORE_API void wsap_vtcore_theme_default(struct wsap_vtcore_theme *theme);
WSAP_VTCORE_API void wsap_vtcore_theme_high_contrast(struct wsap_vtcore_theme *theme);
WSAP_VTCORE_API bool wsap_vtcore_theme_set_key(struct wsap_vtcore_theme *p, const char *key, const char *val);

enum wsap_vtcore_cursor_style {
    WSAP_VTCORE_CURSOR_BLOCK,
    WSAP_VTCORE_CURSOR_UNDERLINE,
    WSAP_VTCORE_CURSOR_BAR,
};

enum wsap_vtcore_mouse {
    WSAP_VTCORE_MOUSE_OFF = 0,
    WSAP_VTCORE_MOUSE_X10 = 9,
    WSAP_VTCORE_MOUSE_NORMAL = 1000,
    WSAP_VTCORE_MOUSE_BUTTON = 1002,
    WSAP_VTCORE_MOUSE_ANY = 1003,
};

enum wsap_vtcore_mouse_encoding {
    WSAP_VTCORE_MOUSE_ENC_X10 = 0,
    WSAP_VTCORE_MOUSE_ENC_UTF8 = 1005,
    WSAP_VTCORE_MOUSE_ENC_SGR = 1006,
    WSAP_VTCORE_MOUSE_ENC_URXVT = 1015,
    WSAP_VTCORE_MOUSE_ENC_SGR_PIXELS = 1016,
};

/* The states of a progress report (OSC 9;4). The values match the state
 * numbers in the sequence. */
enum wsap_vtcore_progress {
    WSAP_VTCORE_PROGRESS_REMOVE = 0,
    WSAP_VTCORE_PROGRESS_NORMAL = 1,
    WSAP_VTCORE_PROGRESS_ERROR = 2,
    WSAP_VTCORE_PROGRESS_INDETERMINATE = 3,
    WSAP_VTCORE_PROGRESS_PAUSED = 4,
};

/* Callbacks run on the calling thread while the terminal is locked.
 * Payload pointers are valid only until the callback returns.
 * Do not feed, resize, free, or otherwise change the terminal in a callback.
 * Queue that work until the enclosing call returns. Do not wait for another
 * thread that needs this terminal. Nesting the lock on one thread does not
 * make parser re-entry safe.
 */
struct wsap_vtcore_callbacks {
    void *ud;
    void (*reply)(void *ud, const char *bytes, size_t len);
    void (*title)(void *ud, const char *title);
    void (*clipboard)(void *ud, const char *selection, const char *data, size_t len);
    void (*notify)(void *ud, const char *title, const char *body);
    void (*bell)(void *ud);
    void (*trace)(void *ud, const char *line);
    /* OSC 9;4. percent is 0 to 100, or -1 when the state has no value. */
    void (*progress)(void *ud, enum wsap_vtcore_progress state, int percent);
    /* OSC 1337;SetUserVar. value holds len decoded bytes and a NUL after them. */
    void (*user_var)(void *ud, const char *name, const char *value, size_t len);
};

/* Zero-initialize options. A zero size component selects 80 columns or 24
 * rows. Zero scrollback disables history. A zero-initialized theme selects
 * the built-in colors. A null or empty name selects "wsap_vtcore"; other
 * names must hold at most 63 printable ASCII bytes. A zero cursor style
 * selects WSAP_VTCORE_CURSOR_BLOCK, and a false cursor_steady selects a
 * blinking cursor. The reserved words must be zero.
 */
struct wsap_vtcore_options {
    struct wsap_vtcore_vector2i size;
    int scrollback;
    struct wsap_vtcore_theme theme;
    enum wsap_vtcore_cursor_style cursor_style;
    bool cursor_steady;
    const char *name;
    struct wsap_vtcore_callbacks callbacks;
    /* The progress and user_var callbacks overlay the first words that earlier
     * versions reserved, so the struct keeps its size and the earlier fields
     * keep their offsets for every pointer size. */
    uint32_t reserved[8 - 2 * sizeof(void *) / sizeof(uint32_t)];
};

#ifdef __cplusplus
static_assert(sizeof(struct wsap_vtcore_options) == 200, "options struct must stay 200 bytes");
#else
_Static_assert(sizeof(struct wsap_vtcore_options) == 200, "options struct must stay 200 bytes");
#endif

WSAP_VTCORE_API const char *wsap_vtcore_unicode_version(void);
/* Return whether cp has the Unicode Emoji_Presentation property. */
WSAP_VTCORE_API bool wsap_vtcore_unicode_is_emoji_presentation(uint32_t cp);
WSAP_VTCORE_API unsigned wsap_vtcore_version(void);

/* Return the length of the leading run of bytes from 0x20 up to, but not
 * including, hi. Use 0x7f for printable ASCII. The result is the same at
 * every SIMD level.
 */
WSAP_VTCORE_API size_t wsap_vtcore_scan_printable_span(const char *buf, size_t len, unsigned char hi);

WSAP_VTCORE_API const char *wsap_vtcore_isa(void);

/* Creates a new terminal instance from options.
 * Returns NULL for invalid options or allocation failure.
 * Copies the theme, the callbacks, and the name; the callback user data
 * pointer stays caller-owned.
 */
WSAP_VTCORE_API struct wsap_vtcore *wsap_vtcore_new(const struct wsap_vtcore_options *opt);
/* NULL is allowed. Stop all users before freeing the terminal. */
WSAP_VTCORE_API void wsap_vtcore_free(struct wsap_vtcore *t);

/* Terminal calls serialize on one terminal. Group calls with these locks.
 * Nesting is allowed on one thread. Balance locks on that same thread.
 * Do not call unlock without a matching lock. NULL is allowed for both calls.
 */
WSAP_VTCORE_API void wsap_vtcore_lock(struct wsap_vtcore *t);
WSAP_VTCORE_API void wsap_vtcore_unlock(struct wsap_vtcore *t);

/* Dimensions must be positive. Width must not exceed WSAP_VTCORE_MAX_COLS.
 * Return false for invalid input or allocation failure. Keep the old state.
 */
WSAP_VTCORE_API bool wsap_vtcore_resize(struct wsap_vtcore *t, struct wsap_vtcore_vector2i size);

WSAP_VTCORE_API void wsap_vtcore_set_theme(struct wsap_vtcore *t, const struct wsap_vtcore_theme *theme);

WSAP_VTCORE_API void wsap_vtcore_set_cursor_default(struct wsap_vtcore *t, enum wsap_vtcore_cursor_style style, bool steady);

/* Set the size of one cell in pixels: x is the width, y is the height.
 * Size reports use it. If either component is zero or negative, both are
 * unknown, and reports give zero pixels. With mode 2048 set, a change sends a
 * size report. NULL is allowed.
 */
WSAP_VTCORE_API void wsap_vtcore_set_cell_pixels(struct wsap_vtcore *t, struct wsap_vtcore_vector2i size);

enum wsap_vtcore_color_scheme {
    WSAP_VTCORE_COLOR_SCHEME_UNKNOWN = 0,
    WSAP_VTCORE_COLOR_SCHEME_DARK = 1,
    WSAP_VTCORE_COLOR_SCHEME_LIGHT = 2,
};

/* Set the color scheme that the host prefers. With an unknown scheme, the
 * core compares the theme background and foreground. With mode 2031 set, a
 * change sends a color scheme report. The core ignores invalid values.
 * NULL is allowed.
 */
WSAP_VTCORE_API void wsap_vtcore_set_color_scheme(struct wsap_vtcore *t, enum wsap_vtcore_color_scheme scheme);

enum wsap_vtcore_feed_flags {
    WSAP_VTCORE_FEED_ONLCR = 1u << 0,
};

/* False means invalid arguments or unsupported flags, before consuming bytes.
 * True means the full supplied byte span was accepted; parser and internal
 * allocation failures are not reported by this return value.
 */
WSAP_VTCORE_API bool wsap_vtcore_feed(struct wsap_vtcore *t, const char *bytes, size_t len, unsigned flags);

enum wsap_vtcore_graphics_action {
    WSAP_VTCORE_GRAPHICS_SIXEL,
    WSAP_VTCORE_GRAPHICS_QUERY,
    WSAP_VTCORE_GRAPHICS_TRANSMIT,
    WSAP_VTCORE_GRAPHICS_TRANSMIT_AND_PLACE,
    WSAP_VTCORE_GRAPHICS_PLACE,
    WSAP_VTCORE_GRAPHICS_DELETE,
    WSAP_VTCORE_GRAPHICS_RESET,
    /* A frame of an animation, and its playback control. */
    WSAP_VTCORE_GRAPHICS_FRAME,
    WSAP_VTCORE_GRAPHICS_ANIMATE,
    WSAP_VTCORE_GRAPHICS_ERASE,
    WSAP_VTCORE_GRAPHICS_DISCARD_SCREEN,
    /* Start of a synchronized output frame (mode 2026). The receiver retains
     * the current placements for display while wsap_vtcore_sync_frame()
     * returns a nonzero value; subsequent commands update the pending frame. */
    WSAP_VTCORE_GRAPHICS_HOLD,
};

enum wsap_vtcore_graphics_format {
    WSAP_VTCORE_GRAPHICS_NO_DATA,
    WSAP_VTCORE_GRAPHICS_RGB = 24,
    WSAP_VTCORE_GRAPHICS_RGBA = 32,
    WSAP_VTCORE_GRAPHICS_PNG = 100,
};

/* An image command for the active screen. Raw RGB and straight-alpha RGBA
 * pixels are packed from the top left, one row at a time. PNG data is a
 * complete encoded payload that the receiver must validate and decode.
 * If zlib is set, data holds a zlib stream and uncompressed_size is the
 * exact byte count after decompression. Compressed PNG has zero size until
 * the receiver reads its header.
 * The cursor is a zero-based live cell position. Source geometry and offsets
 * are in pixels; placement size is in cells. A zero size component requests
 * the protocol default. In SIXEL commands, pixel_aspect is the horizontal
 * and vertical size ratio of a source pixel. In delete commands, delete_mode
 * is the Kitty selector and source_pos holds the unmodified x and y keys.
 * In erase commands, source_pos and source_size define the zero-based live
 * cell rectangle being erased, and sixel_only limits the erasure to SIXEL
 * placements. cell_pixels is zero when unknown.
 * A nonzero image_number names images that the client does not address by
 * ID; such commands leave image_id zero.
 */
struct wsap_vtcore_graphics {
    enum wsap_vtcore_graphics_action action;
    enum wsap_vtcore_graphics_format format;
    const uint8_t *data;
    size_t len, uncompressed_size;
    struct wsap_vtcore_vector2i size, cursor, pixel_aspect, cell_pixels, grid;
    struct wsap_vtcore_vector2i source_pos, source_size, offset, placement_size;
    uint32_t image_id, image_number, placement_id;
    /* The 1-based frame that a frame or control command addresses. */
    uint32_t frame, frame_target;
    /* The gap of a frame in milliseconds; a negative gap is gapless. */
    int32_t frame_gap;
    /* Playback control: 0 none, 1 stop, 2 run in loading mode, 3 run. */
    uint32_t animation;
    /* Loops plus one; 1 runs forever, and 0 runs once. */
    uint32_t loops;
    int32_t z_index;
    char delete_mode;
    bool alternate;
    bool keep_cursor;
    bool zlib;
    bool sixel_only;
    /* A feature query: the core reports the supported keys of this command. */
    bool feature_query;
};

enum wsap_vtcore_graphics_result {
    WSAP_VTCORE_GRAPHICS_OK,
    WSAP_VTCORE_GRAPHICS_INVALID,
    WSAP_VTCORE_GRAPHICS_NOT_FOUND,
    WSAP_VTCORE_GRAPHICS_NO_SPACE,
    WSAP_VTCORE_GRAPHICS_UNSUPPORTED,
};

/* Receives a parsed command under the same lock and with the same reentry
 * restrictions as wsap_vtcore_callbacks. The command and its data are borrowed
 * until the callback returns. For commands without image data, data is NULL
 * and len is zero. The receiver owns image storage and placement lifetimes.
 * A query validates without storing or placing an image. Return OK to
 * acknowledge success; other results reject the command. For a successful
 * Kitty placement, set extent to the actual nonnegative size in cells to
 * advance the cursor. The core initializes extent to {0, 0}; C=1 ignores it.
 * For SIXEL, a positive extent.y requests that many line advances. With a
 * known cell height, the core can scroll before delivery and clamps the
 * advance so a full-height image stays visible. RESET drops all graphics;
 * DISCARD_SCREEN drops graphics on the named screen. The core ignores
 * results from erase, discard, and reset.
 *
 * A command that names an image by number asks the receiver to allocate the
 * ID. For a successful or rejected transmission that stored no image, the
 * receiver sets image_id to the ID that the new image now uses, or zero.
 */
struct wsap_vtcore_graphics_reply {
    /* The placed size in cells, for cursor advancement. */
    struct wsap_vtcore_vector2i extent;
    /* The ID of a newly stored image, for a command with image_number. */
    uint32_t image_id;
};

typedef enum wsap_vtcore_graphics_result (*wsap_vtcore_graphics_fn)(
    void *ud, const struct wsap_vtcore_graphics *command,
    struct wsap_vtcore_graphics_reply *reply);

/* Installs or removes the graphics receiver and discards any in-progress
 * graphics command or upload. A NULL receiver disables graphics; an installed
 * receiver enables Kitty replies and advertises SIXEL. A NULL terminal is
 * ignored. The core borrows ud until the next call or terminal destruction.
 */
WSAP_VTCORE_API void wsap_vtcore_set_graphics(struct wsap_vtcore *t,
                                            wsap_vtcore_graphics_fn receive, void *ud);

/* Copies count row IDs starting at first into out. With live set, row zero
 * is the top of the active screen; otherwise it is the top of the view.
 * An invalid row, an untracked history row, or a NULL terminal yields zero.
 * IDs track live rows across scrolling. Tracked rows can keep their IDs in
 * history. Reflow can discard an ID if it changes the row boundary. This call is
 * allowed inside a graphics callback. A NULL out or a nonpositive count does
 * nothing. */
WSAP_VTCORE_API void wsap_vtcore_graphics_rows(const struct wsap_vtcore *t, bool live,
                                             int first, int count, uint64_t *out);

/* Tracks the given range of active screen rows for graphics in scrollback.
 * Rows outside the screen are ignored. This call is allowed from a graphics
 * callback. A NULL terminal or a nonpositive count does nothing. */
WSAP_VTCORE_API void wsap_vtcore_graphics_track_rows(struct wsap_vtcore *t, int first, int count);

/* Returns whether scrollback retains any tracked graphics rows. Returns
 * false for the alternate screen or a NULL terminal. */
WSAP_VTCORE_API bool wsap_vtcore_graphics_has_history(const struct wsap_vtcore *t);

WSAP_VTCORE_API void wsap_vtcore_focus(struct wsap_vtcore *t, bool focused);
/* Zero disables history. Valid limits are 0 to WSAP_VTCORE_SCROLLBACK_MAX.
 * Return false for any other limit or an allocation failure; keep the old
 * state on failure. */
WSAP_VTCORE_API bool wsap_vtcore_set_scrollback_limit(struct wsap_vtcore *t, int lines);

/* Snapshot of the terminal modes used for input encoding and display.
 * Zero-initialize a caller-supplied snapshot before setting individual fields. */
struct wsap_vtcore_modes {
    unsigned keyboard;
    /* xterm modifyOtherKeys level (CSI > 4 ; Pv m): 0, 1, or 2. Nonzero
     * Kitty keyboard flags take precedence over this mode. */
    uint8_t modify_other_keys;
    /* xterm formatOtherKeys selector (CSI > 4 ; Pv f): true selects
     * CSI code ; mods u, and false selects CSI 27 ; mods ; code ~. */
    bool format_other_keys;
    enum wsap_vtcore_mouse mouse;
    enum wsap_vtcore_mouse_encoding mouse_encoding;
    struct wsap_vtcore_vector2i grid;
    bool app_cursor;
    bool app_keypad;
    bool backarrow_bs;
    bool bracketed_paste;
    bool focus_events;
    bool alternate;
    bool reverse_video;
    bool synchronized;
    /* Mode 1007. On the alternate screen without mouse reports, the mouse
     * encoder sends wheel events as cursor up and down keys. */
    bool alternate_scroll;
    /* ANSI mode 20. Legacy Return and numeric keypad Enter send CR LF.
     * The transport's ONLCR flag does not affect keyboard input. */
    bool newline;
};

struct wsap_vtcore_cursor {
    struct wsap_vtcore_vector2i pos;
    enum wsap_vtcore_cursor_style style;
    bool visible;
    bool blink;
};

WSAP_VTCORE_API struct wsap_vtcore_vector2i wsap_vtcore_size(const struct wsap_vtcore *t);
WSAP_VTCORE_API struct wsap_vtcore_modes wsap_vtcore_modes(const struct wsap_vtcore *t);

/* Returns the nonzero frame counter for an active synchronized output frame
 * (mode 2026), or 0 when no frame is active or t is NULL. Each new frame
 * increments the counter; setting mode 2026 again while a frame is active
 * preserves the current counter. */
WSAP_VTCORE_API uint64_t wsap_vtcore_sync_frame(const struct wsap_vtcore *t);
/* Ends an active synchronized output frame and resets mode 2026. The host
 * calls this function when a frame times out or when the child process exits;
 * a size-changing resize also ends the frame. Does nothing when t is NULL. */
WSAP_VTCORE_API void wsap_vtcore_sync_end(struct wsap_vtcore *t);

WSAP_VTCORE_API struct wsap_vtcore_input_result wsap_vtcore_input_encode_key(
    const struct wsap_vtcore_keyboard_state *keyboard,
    const struct wsap_vtcore_key_event *ev,
    const struct wsap_vtcore_modes *modes,
    char *buf, size_t capacity
);

WSAP_VTCORE_API struct wsap_vtcore_input_result wsap_vtcore_input_encode_mouse(
    const struct wsap_vtcore_mouse_event *ev,
    const struct wsap_vtcore_modes *modes,
    char *buf, size_t capacity
);

#define WSAP_VTCORE_PASTE_EXTRA 12

WSAP_VTCORE_API struct wsap_vtcore_input_result wsap_vtcore_input_encode_paste(
    const struct wsap_vtcore_modes *modes,
    const char *text, size_t len,
    char *buf, size_t capacity
);
WSAP_VTCORE_API struct wsap_vtcore_cursor wsap_vtcore_cursor(const struct wsap_vtcore *t);
/* Returns the current working directory string.
 * Release with wsap_vtcore_text_free().
 * Returns NULL when unset or on allocation failure.
 */
WSAP_VTCORE_API char *wsap_vtcore_cwd(const struct wsap_vtcore *t);
/* Returns the current pointer shape string.
 * Release with wsap_vtcore_text_free().
 * Returns NULL when unset or on allocation failure.
 */
WSAP_VTCORE_API char *wsap_vtcore_pointer_shape(const struct wsap_vtcore *t);
/* Releases a string that this API allocates. NULL is allowed. */
WSAP_VTCORE_API void wsap_vtcore_text_free(char *text);

struct wsap_vtcore_scrollback {
    int offset;
    int total;
};

WSAP_VTCORE_API struct wsap_vtcore_scrollback wsap_vtcore_scrollback(const struct wsap_vtcore *t);
WSAP_VTCORE_API void wsap_vtcore_scroll(struct wsap_vtcore *t, int lines);
WSAP_VTCORE_API void wsap_vtcore_scroll_to(struct wsap_vtcore *t, int offset);

enum wsap_vtcore_select_unit {
    WSAP_VTCORE_SELECT_CELL,
    WSAP_VTCORE_SELECT_WORD,
    WSAP_VTCORE_SELECT_LINE,
};

WSAP_VTCORE_API bool wsap_vtcore_select_start(struct wsap_vtcore *t, struct wsap_vtcore_vector2i cell, bool right_half,
                       enum wsap_vtcore_select_unit unit);
WSAP_VTCORE_API bool wsap_vtcore_select_extend(struct wsap_vtcore *t, struct wsap_vtcore_vector2i cell, bool right_half);
WSAP_VTCORE_API void wsap_vtcore_select_clear(struct wsap_vtcore *t);
WSAP_VTCORE_API bool wsap_vtcore_has_selection(const struct wsap_vtcore *t);
WSAP_VTCORE_API char *wsap_vtcore_selection_text(const struct wsap_vtcore *t);
WSAP_VTCORE_API char *wsap_vtcore_link_at(const struct wsap_vtcore *t, struct wsap_vtcore_vector2i cell);

/* Shell integration (OSC 133). Rows are view rows, as in the selection
 * calls: row 0 is the top row of the view. A negative row is above the view.
 * A row at or after the view height is below the view.
 * wsap_vtcore_scroll(t, -row) moves that row to the top unless the view
 * reaches the newest row first. A row number refers to the current view and
 * goes stale when the terminal or the view changes. On the alternate screen,
 * these calls return false.
 */

/* Find the first row of the nearest prompt above row (dir < 0) or below row
 * (dir > 0). Return false when there is none, when dir is zero, or for a NULL
 * pointer. */
WSAP_VTCORE_API bool wsap_vtcore_find_prompt(const struct wsap_vtcore *t, int row, int dir, int *found);

/* A command starts at a prompt row and ends before the next prompt row. */
struct wsap_vtcore_command {
    int prompt;          /* The first row of the prompt. */
    int output_first;    /* The first row of the output, when has_output. */
    int output_last;     /* The last row of the output, when has_output. */
    int exit_status;     /* The exit status, when has_exit_status. */
    bool has_output;     /* OSC 133;C marked a row before the next prompt. */
    bool finished;       /* OSC 133;D came, or a later prompt exists. */
    bool has_exit_status;
};

/* Describe the command that contains row. Return false when no prompt
 * starts at or above row, or for invalid arguments. On false, all fields are
 * zero. */
WSAP_VTCORE_API bool wsap_vtcore_command_at(const struct wsap_vtcore *t, int row, struct wsap_vtcore_command *cmd);

enum wsap_vtcore_attr {
    WSAP_VTCORE_ATTR_BOLD = 1u << 0,
    WSAP_VTCORE_ATTR_ITALIC = 1u << 1,
    WSAP_VTCORE_ATTR_UNDERLINE = 1u << 2,
    WSAP_VTCORE_ATTR_STRIKE = 1u << 3,
    WSAP_VTCORE_ATTR_OVERLINE = 1u << 4,
    WSAP_VTCORE_ATTR_EMOJI = 1u << 5,
    WSAP_VTCORE_ATTR_TEXT = 1u << 6,
    WSAP_VTCORE_ATTR_BLINK = 1u << 7,
    WSAP_VTCORE_ATTR_CONCEAL = 1u << 8,
    /* A padding cell at the end of a row that a wide character pushed to the
     * next row. It adds no text and no column. */
    WSAP_VTCORE_ATTR_WRAP_PAD = 1u << 9,
    WSAP_VTCORE_ATTR_FAINT = 1u << 10,
    WSAP_VTCORE_ATTR_DOUBLE_UNDERLINE = 1u << 11,
    WSAP_VTCORE_ATTR_CURLY_UNDERLINE = 1u << 12,
    WSAP_VTCORE_ATTR_DOTTED_UNDERLINE = 1u << 13,
    WSAP_VTCORE_ATTR_DASHED_UNDERLINE = 1u << 14,
    WSAP_VTCORE_ATTR_LINK = 1u << 15,
};

#define WSAP_VTCORE_ATTR_UNDERLINE_MASK \
    (WSAP_VTCORE_ATTR_UNDERLINE | WSAP_VTCORE_ATTR_DOUBLE_UNDERLINE | WSAP_VTCORE_ATTR_CURLY_UNDERLINE | \
     WSAP_VTCORE_ATTR_DOTTED_UNDERLINE | WSAP_VTCORE_ATTR_DASHED_UNDERLINE)

enum wsap_vtcore_underline {
    WSAP_VTCORE_UNDERLINE_NONE,
    WSAP_VTCORE_UNDERLINE_SINGLE,
    WSAP_VTCORE_UNDERLINE_DOUBLE,
    WSAP_VTCORE_UNDERLINE_CURLY,
    WSAP_VTCORE_UNDERLINE_DOTTED,
    WSAP_VTCORE_UNDERLINE_DASHED,
};

static inline enum wsap_vtcore_underline wsap_vtcore_attr_underline(uint16_t attrs)
{
    /* The extra underline styles occupy bits 11 to 14, so the count of
     * trailing zeros minus 9 is the enum value. */
    uint32_t adv = attrs & (WSAP_VTCORE_ATTR_DOUBLE_UNDERLINE | WSAP_VTCORE_ATTR_CURLY_UNDERLINE |
                            WSAP_VTCORE_ATTR_DOTTED_UNDERLINE | WSAP_VTCORE_ATTR_DASHED_UNDERLINE);
#if defined(__GNUC__) || defined(__clang__)
    if (adv)
        return (enum wsap_vtcore_underline)(__builtin_ctz(adv) - 9);
#else
    if (adv) {
        if (attrs & WSAP_VTCORE_ATTR_DOUBLE_UNDERLINE) return WSAP_VTCORE_UNDERLINE_DOUBLE;
        if (attrs & WSAP_VTCORE_ATTR_CURLY_UNDERLINE) return WSAP_VTCORE_UNDERLINE_CURLY;
        if (attrs & WSAP_VTCORE_ATTR_DOTTED_UNDERLINE) return WSAP_VTCORE_UNDERLINE_DOTTED;
        return WSAP_VTCORE_UNDERLINE_DASHED;
    }
#endif
    return attrs & WSAP_VTCORE_ATTR_UNDERLINE ? WSAP_VTCORE_UNDERLINE_SINGLE : WSAP_VTCORE_UNDERLINE_NONE;
}

#define WSAP_VTCORE_TEXT_CLUSTER 0x80000000u

struct wsap_vtcore_cell {
    uint32_t text;
    wsap_vtcore_color fg, bg;
    uint16_t attrs;
    uint8_t width;
    uint8_t reserved;
};

#ifdef __cplusplus
static_assert(sizeof(struct wsap_vtcore_cell) == 16, "four cells fill one 64-byte line");
#else
_Static_assert(sizeof(struct wsap_vtcore_cell) == 16, "four cells fill one 64-byte line");
#endif

/* A snapshot owns its copied rows, palette, and grapheme data.
 * The data stays valid even after the source terminal is freed.
 * Getter pointers are valid until the next update attempt or snapshot_free.
 * Readers can share a snapshot if no thread updates or frees it.
 */
WSAP_VTCORE_API struct wsap_vtcore_snapshot *wsap_vtcore_snapshot_new(void);
WSAP_VTCORE_API void wsap_vtcore_snapshot_free(struct wsap_vtcore_snapshot *s);

/* Copy the terminal view. A snapshot can capture different terminals.
 * On failure, keep the prior values. Re-fetch getter pointers after any attempt.
 * Do not update a snapshot while another thread reads or updates it.
 */
WSAP_VTCORE_API bool wsap_vtcore_snapshot_update(struct wsap_vtcore_snapshot *s, struct wsap_vtcore *t);
/* Copies the display view of terminal t into snapshot s. While synchronized
 * output (mode 2026) is active, copies the view captured when the frame
 * started, deferring intervening scrolls and selection changes until the
 * frame ends. Otherwise behaves identically to wsap_vtcore_snapshot_update().
 * Returns false for NULL arguments or allocation failure, preserving prior
 * snapshot contents. */
WSAP_VTCORE_API bool wsap_vtcore_snapshot_update_frame(struct wsap_vtcore_snapshot *s,
                                                       struct wsap_vtcore *t);
/* Copy the live screen: the rows that the view shows at scroll offset zero.
 * The view keeps its offset. The cursor and the selection spans are those of
 * the live screen. In all else, this is wsap_vtcore_snapshot_update(). Use a
 * separate snapshot: a view snapshot and a live snapshot hold different
 * rows. */
WSAP_VTCORE_API bool wsap_vtcore_snapshot_update_live(struct wsap_vtcore_snapshot *s,
                                                      struct wsap_vtcore *t);

enum {
    WSAP_VTCORE_PALETTE_FG = 256,
    WSAP_VTCORE_PALETTE_BG = 257,
    WSAP_VTCORE_PALETTE_CURSOR = 258,
    WSAP_VTCORE_PALETTE_SIZE = 259,
};

struct wsap_vtcore_view {
    struct wsap_vtcore_vector2i size;
    struct wsap_vtcore_cursor cursor;
    int scroll_offset;
    int scrolled;
    bool reverse_video;
    uint64_t version;
    uint64_t palette_version;
    const uint32_t *palette;
};

WSAP_VTCORE_API const struct wsap_vtcore_view *wsap_vtcore_snapshot_view(const struct wsap_vtcore_snapshot *s);
WSAP_VTCORE_API const struct wsap_vtcore_cell *wsap_vtcore_snapshot_row(const struct wsap_vtcore_snapshot *s, int y);
WSAP_VTCORE_API uint64_t wsap_vtcore_snapshot_row_key(const struct wsap_vtcore_snapshot *s, int y);
/* Return the underline colors (SGR 58) of logical row y: one color for each
 * column. WSAP_VTCORE_COLOR_NONE means that the cell has no underline color.
 * Draw its underline in the foreground color of the cell. NULL means that no
 * cell of the row has an underline color. An invalid row and a NULL snapshot
 * return NULL. The pointer stays valid until the next update or free. */
WSAP_VTCORE_API const wsap_vtcore_color *wsap_vtcore_snapshot_row_underline_colors(
    const struct wsap_vtcore_snapshot *s, int y);

/* The line size of a row: DECSWL, DECDWL, and the two halves of DECDHL. */
enum wsap_vtcore_line_size {
    WSAP_VTCORE_LINE_SINGLE,
    WSAP_VTCORE_LINE_DOUBLE_WIDTH,
    WSAP_VTCORE_LINE_DOUBLE_TOP,
    WSAP_VTCORE_LINE_DOUBLE_BOTTOM,
};

/* Return the line size of logical row y. On a row that is not single, draw
 * only the first size.x / 2 cells (at least one), each two columns wide. The
 * other cells are blank. A double-height row shows the top or the bottom half
 * of each glyph at twice the height. A history row, an invalid row, and a NULL
 * snapshot return WSAP_VTCORE_LINE_SINGLE. A change of the line size changes
 * the row key. */
WSAP_VTCORE_API enum wsap_vtcore_line_size wsap_vtcore_snapshot_row_size(
    const struct wsap_vtcore_snapshot *s, int y);

/* Return true when logical row y joins the next row with no line break.
 * A history row in a scrolled view returns its wrap flag too. A row that does
 * not wrap, an invalid row, and a NULL snapshot return false. */
WSAP_VTCORE_API bool wsap_vtcore_snapshot_row_wrapped(
    const struct wsap_vtcore_snapshot *s, int y);

WSAP_VTCORE_API int wsap_vtcore_history_rows(const struct wsap_vtcore *t);
/* Return the text of the last max_rows history rows above the viewport.
 * Zero or negative max_rows returns an empty string.
 * NULL means a NULL terminal or an allocation failure. Free with
 * wsap_vtcore_text_free.
 */
WSAP_VTCORE_API char *wsap_vtcore_history_text(struct wsap_vtcore *t, int max_rows);
/* Return a counter that changes with the history row index: on a new line, a
 * row added to the open line, an eviction, a clear, a rewrap, a cut line, a
 * line taken back to the screen, and a switch to or from the alternate
 * screen. A change to cells in existing rows keeps it. The counter increases.
 * A NULL terminal returns zero. */
WSAP_VTCORE_API uint64_t wsap_vtcore_history_generation(struct wsap_vtcore *t);
/* Return a counter that changes when the history changes in a way that new
 * lines cannot explain: a clear, a line taken back to the screen, a cut
 * line, a rewrap, or a switch to or from the alternate screen. A new line,
 * the growth of the last line, and the eviction of whole lines keep it.
 * While the epoch stays the same, only the oldest lines leave, and the other
 * lines keep their ids and their text. A reader can then drop the lines that
 * left from an index and add the new ones. The counter increases. A NULL
 * terminal returns zero. */
WSAP_VTCORE_API uint64_t wsap_vtcore_history_epoch(struct wsap_vtcore *t);
/* Return the id of the oldest history line, or zero when the history is empty.
 * The id changes when a line leaves the history. The ids of the lines are
 * consecutive, so the id grows by the count of the lines that left. */
WSAP_VTCORE_API uint64_t wsap_vtcore_history_first_line(const struct wsap_vtcore *t);
/* Return the text of history rows [first_row, first_row + row_count). Row zero
 * is the oldest history row. The view offset does not change the row count.
 * The rows of a soft-wrapped line join with no newline. Each hard line end
 * gets one '\n'. A line drops its trailing blanks. When the last row of the
 * range joins the next row, the line goes on after the range, and that row
 * keeps its trailing blanks. wrapped[i] is true when row i joins the next
 * row. Pass NULL to skip it. row_count is clamped to the history. NULL means
 * a NULL terminal or an allocation failure. Free with wsap_vtcore_text_free. */
WSAP_VTCORE_API char *wsap_vtcore_history_text_range(struct wsap_vtcore *t,
                                                     int first_row,
                                                     int row_count,
                                                     bool *wrapped);
WSAP_VTCORE_API struct wsap_vtcore_span wsap_vtcore_snapshot_row_selection(const struct wsap_vtcore_snapshot *s, int y);

/* Direct access to the snapshot row store. The store is a ring.
 * Logical row y is physical row (top + y) % size.y. cells holds size.y rows of size.x cells.
 * keys holds size.y row keys. The pointers stay valid until the next update or free.
 * A NULL snapshot returns an all-zero value. */
struct wsap_vtcore_snapshot_rows {
    const struct wsap_vtcore_cell *cells;
    const uint64_t *keys;
    int top;
};
WSAP_VTCORE_API struct wsap_vtcore_snapshot_rows wsap_vtcore_snapshot_rows(const struct wsap_vtcore_snapshot *s);
/* Return size.y selection spans in logical row order. A NULL snapshot returns
 * NULL. */
WSAP_VTCORE_API const struct wsap_vtcore_span *wsap_vtcore_snapshot_selections(const struct wsap_vtcore_snapshot *s);

/* Return the full code point count. Copy at most cap code points to cps.
 * Use NULL and zero capacity to query the count. Invalid handles return zero.
 * wsap_vtcore_snapshot_cluster_direct() returns the code points in place and
 * sets out_len. It returns NULL and sets out_len to zero for a handle that is
 * not a cluster. The pointer stays valid until the next update or free.
 * Cluster handles belong to one snapshot capture. Do not retain them across
 * updates.
 */
WSAP_VTCORE_API int wsap_vtcore_snapshot_cluster(const struct wsap_vtcore_snapshot *s, uint32_t text, uint32_t *cps, int cap);
WSAP_VTCORE_API const uint32_t *wsap_vtcore_snapshot_cluster_direct(const struct wsap_vtcore_snapshot *s, uint32_t text, int *out_len);

/* Literal colors pass through unchanged. A slot index outside the palette and
 * a missing palette resolve to zero. */
static inline uint32_t wsap_vtcore_view_color(const struct wsap_vtcore_view *v, wsap_vtcore_color c)
{
    if (!wsap_vtcore_color_is_slot(c))
        return c;
    uint32_t index = c & WSAP_VTCORE_COLOR_SLOT_INDEX;
    if (!v || !v->palette || index >= WSAP_VTCORE_PALETTE_SIZE)
        return 0;
    return v->palette[index];
}

#ifdef __cplusplus
}
#endif

#endif
