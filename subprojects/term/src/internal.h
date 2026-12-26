#ifndef WSAP_VTCORE_INTERNAL_H
#define WSAP_VTCORE_INTERNAL_H

#include "wsap_vtcore.h"
#include "cell.h"
#include "csi/csi.h"
#include "gstore.h"
#include "hist/hist.h"
#include "hist/view.h"
#include "palette.h"
#include "pen.h"
#include "style.h"
#include "text/charset.h"
#include "text/run.h"
#include "compat.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define HASH64_BASIS UINT64_C(0x9E3779B97F4A7C15)
#define KNUTH_HASH_MULT UINT32_C(2654435761)

static inline uint64_t hash64_step(uint64_t hash, uint32_t value)
{
    hash ^= value;
    hash *= HASH64_BASIS;
    return hash ^ (hash >> 29);
}

static inline uint64_t hash64_finish(uint64_t hash)
{
    hash ^= hash >> 32;
    hash *= UINT64_C(0xD6E8FEB86659FD93);
    hash ^= hash >> 32;
    return hash;
}

#define KEYBOARD_STACK_SIZE 32
#define TITLE_STACK_SIZE 10
/* XTSAVE keeps one value for each mode. The core recognizes fewer modes than
 * this bound. */
#define SAVED_MODES_MAX 64

struct keyboard_mode {
    unsigned flags, saved[KEYBOARD_STACK_SIZE], depth;
};

struct saved_mode {
    uint16_t mode;
    bool set;
};

/* A character at the margin still accepts combining marks when DECAWM is off. */
enum { EDGE_NONE, EDGE_WRAP, EDGE_OVERWRITE };

struct wsap_vtcore_saved_cursor {
    int x, y;
    uint32_t fg, bg, ul;
    /* G0 to G3, GL, and GR (charset_pack). The struct stays 28 bytes. */
    unsigned charsets : 24;
    uint8_t underline;
    /* Blink, conceal, and protection (CELL_EXT_FLAGS). */
    uint16_t ext;
    bool bold : 1;
    bool faint : 1;
    bool italic : 1;
    bool strike : 1;
    bool overline : 1;
    bool inverse : 1;
    bool origin : 1;
    unsigned char edge : 2;
};

enum { ROW_CELLS, ROW_TEXT, ROW_ASCII };
enum {
    RF_WRAPPED = 1,
    RF_PROMPT = 2,  /* OSC 133;A */
    RF_WIDE = 4,
    RF_CLUSTER = 8,
    RF_TAIL_PADDED = 16,
    /* The line size of a row (DECDWL, DECDHL) in bits 5 and 6. Zero is a
     * single-width row. The bits shifted down by RF_LINE_SHIFT give the public
     * enum wsap_vtcore_line_size. A double-size row is always ROW_CELLS. */
    RF_LINE_SHIFT = 5,
    RF_LINE_DOUBLE_WIDTH = 1 << RF_LINE_SHIFT,
    RF_LINE_DOUBLE_TOP = 2 << RF_LINE_SHIFT,
    RF_LINE_DOUBLE_BOTTOM = 3 << RF_LINE_SHIFT,
    RF_LINE_SIZE = 3 << RF_LINE_SHIFT,
    RF_OUTPUT = 0x80, /* OSC 133;C */
    RF_MARKS = RF_PROMPT | RF_OUTPUT,
};

/* One byte for each view row holds the RF_LINE_SIZE bits and this flag.
 * The snapshot keeps the byte, so a reader sees the soft wrap. */
enum { ROW_FLAG_WRAPPED = 1 };

struct srow {
    struct cell *cells;
    uint8_t *ascii;
    uint64_t uid;
    uint32_t version;
    uint16_t len;
    uint8_t kind, flags;
    struct text_row text;
};

_Static_assert(offsetof(struct srow, text) == 32,
               "hot srow metadata must occupy exactly 32 bytes");
_Static_assert(sizeof(struct srow) == 128,
               "struct srow must stay 128 bytes");

#define GRAPHICS_ROW_BIT (UINT64_C(1) << 63)

static inline uint64_t row_uid(const struct srow *row)
{
    return row->uid & ~GRAPHICS_ROW_BIT;
}

struct screen {
    struct srow *slot;
    uint64_t top_id;
    int rows, cols, top;
    uint32_t top_seg;
    int stride;
    int slot_cap;
    struct cell *cells_slab;
    uint8_t *text_slab;
    size_t cells_cap, text_cap;
};

struct wsap_vtcore_sel_point {
    uint64_t line_id;
    uint32_t cell_off;
};

struct grow_buf {
    void *data;
    size_t cap;
};

struct resize_scratch {
    struct grow_buf row, rows, cells, line;
};

/* Control string buffers larger than this capacity are freed when the string
 * ends, cancels, or resets. */
#define STR_HEAP_KEEP (64u * 1024u)

struct wsap_vtcore {
    /* CL 0 (64 B): locking and screen dimensions. */
    wsap_vtcore_mutex write_lock;
    _Atomic uint64_t writer_tid;
    uint32_t write_depth;
    int cols;
    int rows;
    int sb_capacity;

    /* CL 1 (64 B): hot cursor, pen, parser state, and mode flags. */
    int cursor_x;
    int cursor_y;
    int scroll_top, scroll_bottom;
    uint32_t cur_fg;
    uint32_t cur_bg;
    uint32_t last_char;
    uint32_t utf8_state;
    uint32_t utf8_codep;
    enum { ST_GROUND, ST_ESC, ST_CSI, ST_OSC, ST_DCS, ST_STR_ESC, ST_ESC_INTER,
           ST_DCS_ESC, ST_IGNORE, ST_IGNORE_ESC,
           ST_APC_START, ST_APC, ST_APC_ESC } state;
    int prompt_y;
    int left_margin, right_margin;
    /* The pad field of new cells: the style ID for the link and cur_ul, and
     * the CELL_EXT_FLAGS of the pen. */
    uint16_t cur_pad;
    /* cur_pad after SGR 0: the style ID for the link alone and the
     * protection. A reset then needs no table lookup. */
    uint16_t base_pad;
    uint8_t underline;

    bool bold : 1;
    bool faint : 1;
    bool italic : 1;
    bool strike : 1;
    bool overline : 1;
    bool inverse : 1;
    /* cur_pad differs from base_pad: the pen has blink, conceal, or an
     * underline color. SGR 0 tests this bit and clears it with the others. */
    bool pen_ext : 1;
    unsigned char edge : 2;
    bool after_prepend : 1;
    bool autowrap : 1;
    bool insert_mode : 1;
    bool origin_mode : 1;
    bool reverse_video : 1;
    bool synchronized_output : 1;
    bool alternate : 1;
    bool application_cursor : 1;
    bool application_keypad : 1;
    bool lr_margin_mode : 1;
    /* True when DECLRMM is active and left/right margins do not span the full
     * width. Print and scroll fast paths check only this bit. */
    bool lr_partial : 1;
    /* Text maps through a character set: GL holds a set other than ASCII,
     * or a single shift waits. The print fast paths test only this bit. */
    bool translate : 1;
    bool backarrow_sends_bs : 1;
    bool focus_events : 1;
    bool cursor_visible : 1;
    bool cursor_blink : 1;
    bool default_cursor_blink : 1;
    /* DECSET 12 (att610 blink). Cursor blinking is active when cursor_blink or
     * cursor_blink_mode is set, so DECRST 12 in cnorm does not stop a cursor
     * configured to blink. */
    bool cursor_blink_mode : 1;
    bool selection : 1;
    bool bracketed_paste : 1;
    bool lnm : 1;
    bool transport_newline : 1;
    bool str_truncated : 1;
    /* Lines in ascii_tail end with CRLF, not LF. */
    bool ascii_tail_crlf : 1;
    bool reverse_wrap : 1;     /* mode 45 */
    bool reverse_wrap_ext : 1; /* mode 1045 */
    bool alternate_scroll : 1; /* mode 1007 */
    bool nrcs : 1;             /* DECNRCM, mode 42 */
    bool shell_marks : 1;      /* OSC 133;B, C, or D followed the previous A */
    bool prompt_ends : 1;      /* Shell marks prompt end, so rows from prompt_y stay held on resize */

    /* CL 2..3 (128 B): active screen ring and ASCII stream buffers. */
    uint64_t next_row_uid;
    uint64_t full_gen;
    uint64_t change_gen;
    struct screen scr;
    struct grow_buf ascii_ends;
    struct grow_buf ascii_tail;
    uint32_t cur_ul;
    int mouse_mode;

    /* Keep CSI state next to the width cache. Short commands use the
     * beginning of the parameter array. */
    struct width_cache text_width;
    int osc_len;
    uint64_t serial;
    struct csi_parser csi_parser;

    /* Cold 8-byte aligned sub-structs and pointers. */
    struct screen alt_scr;
    struct screen spare;
    struct resize_scratch resize;
    struct hist hist;
    /* The history generation and the stamp that it was computed from. */
    uint64_t history_generation;
    uint64_t history_stamp;
    /* The history epoch and the values that it was computed from: the
     * index epoch of the history, the width, and the screen. */
    uint64_t history_epoch;
    uint64_t history_epoch_index;
    int history_epoch_cols;
    bool history_epoch_alternate;
    struct hist_view view;
    struct wsap_vtcore_sel_point sel_start, sel_end;
    struct wsap_vtcore_sel_point sel_anchor_first, sel_anchor_last;

    uint64_t *tabs;
    struct cell *view_row_scratch;
    char *osc_heap;
    size_t osc_heap_cap;
    char *dcs_buf;
    size_t dcs_cap;
    struct grow_buf utf8_scratch;
    /* Accumulated cost of expensive commands (graphics and repeats) since
     * wsap_vtcore_feed() acquired the write lock. */
    size_t feed_cost;
    wsap_vtcore_graphics_fn graphics_receive;
    void *graphics_ud;
    struct wsap_vtcore_kitty_upload *kitty_upload;
    struct wsap_vtcore_graphics_history *graphics_history;
    struct wsap_vtcore_styles *styles;
    /* Snapshot of the view captured at the start of an open mode 2026 frame,
     * and the monotonic frame counter. */
    struct wsap_vtcore_snapshot *held;
    uint64_t sync_frame;
    char *cwd;
    char *pointer_shape;
    /* Shell integration marks (marks.c). NULL until the first mark. */
    struct wsap_vtcore_marks *marks;
    /* The current title and the saved titles (CSI 22 t, CSI 23 t). */
    char *title;
    char *title_stack[TITLE_STACK_SIZE];
    struct wsap_vtcore_callbacks cb;
    struct palette palette;
    struct gstore *gstore;

    /* Cold 4-byte aligned sub-structs and scalars. */
    struct wsap_vtcore_saved_cursor normal_saved_cursor;
    /* DECSC slot of the inactive screen. */
    struct wsap_vtcore_saved_cursor other_saved;
    struct wsap_vtcore_saved_cursor saved;
    struct keyboard_mode keyboard[2];
    uint8_t modify_other_keys; /* XTMODKEYS resource 4 */
    bool format_other_keys;    /* XTFMTKEYS resource 4 */
    struct wsap_vtcore_vector2i cell_pixels;
    enum wsap_vtcore_select_unit select_unit;
    int mouse_encoding;
    enum wsap_vtcore_cursor_style cursor_style;
    enum wsap_vtcore_cursor_style default_cursor_style;
    int dcs_len;
    int tabs_cap;
    int view_scratch_cap;

    /* Cold 2-byte aligned array: mode values that XTSAVE (CSI ? Pm s) saved. */
    struct saved_mode saved_modes[SAVED_MODES_MAX];

    /* Cold 1-byte fields and string buffers. */
    bool dcs_graphics_disabled;
    bool sixel_fixed, sixel_scroll_right;
    bool alt_allocated;
    uint8_t normal_cursor_style;
    bool normal_cursor_blink;
    bool normal_cursor_blink_mode;
    bool custom_tabs;
    uint8_t decsace;
    /* Intermediate bytes of the ESC sequence read in ST_ESC_INTER; the second
     * byte is 0x7f when three or more intermediate bytes arrive. */
    char esc_inter[2];
    uint8_t title_depth;
    /* Host data for reports. Zero means unknown. */
    uint8_t color_scheme;
    bool color_scheme_reports; /* mode 2031 */
    bool resize_reports;       /* mode 2048 */
    uint8_t saved_modes_len;
    char osc_buf[256];
    char name[64];
    char tcap_name[64];
    /* Only the slow print path reads the character sets. */
    struct charset_state charsets;
};

/* Update the translate bit after a change to the character set state. */
static inline void wsap_vtcore_charset_sync(struct wsap_vtcore *t)
{
    t->translate = t->charsets.g[t->charsets.gl] != CHARSET_ASCII || t->charsets.ss;
}

static inline void reset_sgr(struct wsap_vtcore *t)
{
    bool ext = t->pen_ext;
    t->cur_fg = WSAP_VTCORE_COLOR_FG;
    t->cur_bg = WSAP_VTCORE_COLOR_BG;
    t->bold = false;
    t->faint = false;
    t->italic = false;
    t->underline = 0;
    t->strike = false;
    t->overline = false;
    t->inverse = false;
    t->pen_ext = false;
    t->cur_ul = 0;
    /* Keep SGR 0 cheap: copy base_pad to cur_pad only when they differ, which
     * the pen_ext bit records. */
    if (WSAP_VTCORE_EXPECT(ext, 0))
        t->cur_pad = t->base_pad;
}

static inline void pen_sync_ext(struct wsap_vtcore *t)
{
    t->pen_ext = t->cur_pad != t->base_pad;
}

static inline void pen_set_protected(struct wsap_vtcore *t, bool on)
{
    if (on) {
        t->cur_pad |= CELL_EXT_PROTECTED;
        t->base_pad |= CELL_EXT_PROTECTED;
    } else {
        t->cur_pad &= (uint16_t)~CELL_EXT_PROTECTED;
        t->base_pad &= (uint16_t)~CELL_EXT_PROTECTED;
    }
}

static inline void sc_reach_margin(struct wsap_vtcore *t)
{
    t->edge = t->autowrap ? EDGE_WRAP : EDGE_OVERWRITE;
}

static inline struct wsap_vtcore_saved_cursor wsap_vtcore_saved_cursor_initial(void)
{
    return (struct wsap_vtcore_saved_cursor){
        .fg = WSAP_VTCORE_COLOR_FG, .bg = WSAP_VTCORE_COLOR_BG,
        .charsets = CHARSET_PACKED_INITIAL,
    };
}

static inline struct wsap_vtcore_saved_cursor wsap_vtcore_cursor_save(const struct wsap_vtcore *t)
{
    return (struct wsap_vtcore_saved_cursor){
        .x = t->cursor_x, .y = t->cursor_y,
        .fg = t->cur_fg, .bg = t->cur_bg, .ul = t->cur_ul,
        .charsets = charset_pack(&t->charsets) & 0xffffffu,
        .underline = t->underline,
        .ext = (uint16_t)(t->cur_pad & CELL_EXT_FLAGS),
        .bold = t->bold, .faint = t->faint, .italic = t->italic,
        .strike = t->strike, .overline = t->overline, .inverse = t->inverse,
        .origin = t->origin_mode, .edge = t->edge,
    };
}

static inline void wsap_vtcore_cursor_apply(struct wsap_vtcore *t, const struct wsap_vtcore_saved_cursor *s)
{
    t->cur_fg = s->fg;
    t->cur_bg = s->bg;
    t->cur_pad = (uint16_t)((t->cur_pad & CELL_EXT_ID) | (s->ext & CELL_EXT_FLAGS));
    t->cur_ul = s->ul;
    wsap_vtcore_style_update(t);
    t->underline = s->underline;
    t->bold = s->bold;
    t->faint = s->faint;
    t->italic = s->italic;
    t->strike = s->strike;
    t->overline = s->overline;
    t->inverse = s->inverse;
    t->origin_mode = s->origin;
    /* As in xterm, DECRC keeps a single shift that waits. */
    charset_unpack(&t->charsets, s->charsets);
    wsap_vtcore_charset_sync(t);
}

/* Returns the terminator of the OSC query being dispatched. The parser leaves
 * ST_OSC at ESC, so ST_OSC indicates a BEL-terminated query. */
static inline const char *osc_terminator(const struct wsap_vtcore *t)
{
    return t->state == ST_OSC ? "\a" : "\x1b\\";
}

static inline void send_response(struct wsap_vtcore *t, const char *str)
{
    if (t && t->cb.reply)
        t->cb.reply(t->cb.ud, str, strlen(str));
}

/* Starts a synchronized output frame (mode 2026) and captures the current view
 * for frame snapshots. A repeated set leaves the open frame unchanged. Mode
 * 2026 remains reset on allocation failure. */
void wsap_vtcore_sync_begin(struct wsap_vtcore *t);
/* Populates view row keys and flags; returns true if any row has nonzero flags. */
bool wsap_vtcore_screen_view_row_keys_ex(const struct wsap_vtcore *t, uint64_t *keys, uint8_t *sizes);
/* Send CSI 48 ; rows ; cols ; height ; width t (mode 2048). */
void wsap_vtcore_report_size(struct wsap_vtcore *t);
/* Send CSI ? 997 ; scheme n (CSI ? 996 n and mode 2031). */
void wsap_vtcore_report_color_scheme(struct wsap_vtcore *t);

static const signed char hex_val[256] WSAP_VTCORE_MAYBE_UNUSED = {
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
     0,  1,  2,  3,  4,  5,  6,  7,  8,  9, -1, -1, -1, -1, -1, -1,
    -1, 10, 11, 12, 13, 14, 15, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, 10, 11, 12, 13, 14, 15, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
};

static inline int wsap_vtcore_hex_nib(char c)
{
    return hex_val[(unsigned char)c];
}

static inline bool wsap_vtcore_lnm(const struct wsap_vtcore *t)
{
    return t->lnm || t->transport_newline;
}

static inline bool mode_is_mouse(int m)
{
    return m == 9 || m == 1000 || m == 1002 || m == 1003;
}

static inline bool mode_is_mouse_enc(int m)
{
    return m == 1005 || m == 1006 || m == 1015 || m == 1016;
}

static const uint16_t wsap_vtcore_ul_flags[] = {
    0, CELL_UNDERLINE, CELL_DOUBLE_UNDERLINE,
    CELL_CURLY_UNDERLINE, CELL_DOTTED_UNDERLINE,
    CELL_DASHED_UNDERLINE,
};

static inline uint16_t wsap_vtcore_current_flags(const struct wsap_vtcore *t)
{
    uint16_t f = 0;
    if (t->bold) f |= CELL_BOLD;
    if (t->faint) f |= CELL_FAINT;
    if (t->italic) f |= CELL_ITALIC;
    if (t->underline < sizeof(wsap_vtcore_ul_flags) / sizeof(wsap_vtcore_ul_flags[0]))
        f |= wsap_vtcore_ul_flags[t->underline];
    if (t->strike) f |= CELL_STRIKE;
    if (t->overline) f |= CELL_OVERLINE;
    /* base_pad holds a style id exactly when the pen has a link. */
    if (t->base_pad & CELL_EXT_ID) f |= CELL_LINK;
    return f;
}

static inline uint32_t wsap_vtcore_flags_pad(const struct wsap_vtcore *t)
{
    return wsap_vtcore_current_flags(t) | ((uint32_t)t->cur_pad << 16);
}

static inline struct text_pen wsap_vtcore_text_pen(const struct wsap_vtcore *t)
{
    return (struct text_pen){
        .fg = WSAP_VTCORE_EXPECT(t->inverse, 0) ? t->cur_bg : t->cur_fg,
        .bg = WSAP_VTCORE_EXPECT(t->inverse, 0) ? t->cur_fg : t->cur_bg,
        .sl = wsap_vtcore_flags_pad(t),
    };
}

static inline void wsap_vtcore_tabs_clear(struct wsap_vtcore *t)
{
    int num_words = (t->tabs_cap + 63) / 64;
    memset(t->tabs, 0, (size_t)num_words * sizeof(uint64_t));
    t->custom_tabs = true;
}

static inline void wsap_vtcore_tabs_default(struct wsap_vtcore *t)
{
    int num_words = (t->tabs_cap + 63) / 64;
    if (num_words > 0)
        t->tabs[0] = 0x0101010101010100ULL;
    for (int i = 1; i < num_words; i++)
        t->tabs[i] = 0x0101010101010101ULL;
    t->custom_tabs = false;
}

static inline void wsap_vtcore_tab_set(struct wsap_vtcore *t, int col)
{
    if (col >= 0 && col < t->tabs_cap) {
        t->tabs[col >> 6] |= (1ULL << (col & 63));
        t->custom_tabs = true;
    }
}

static inline void wsap_vtcore_tab_clear(struct wsap_vtcore *t, int col)
{
    if (col >= 0 && col < t->tabs_cap) {
        t->tabs[col >> 6] &= ~(1ULL << (col & 63));
        t->custom_tabs = true;
    }
}

static inline bool wsap_vtcore_str_was_truncated(struct wsap_vtcore *t)
{
    bool truncated = t->str_truncated;
    t->str_truncated = false;
    return truncated;
}

static inline void wsap_vtcore_osc_end(struct wsap_vtcore *t)
{
    t->osc_len = 0;
    if (t->osc_heap && t->osc_heap_cap > STR_HEAP_KEEP) {
        free(t->osc_heap);
        t->osc_heap = NULL;
        t->osc_heap_cap = 0;
    }
}

static inline void wsap_vtcore_dcs_end(struct wsap_vtcore *t)
{
    t->dcs_len = 0;
    if (t->dcs_buf && t->dcs_cap > STR_HEAP_KEEP) {
        free(t->dcs_buf);
        t->dcs_buf = NULL;
        t->dcs_cap = 0;
    }
}

extern _Thread_local char wsap_vtcore_thread_anchor;

static inline void wsap_vtcore_lock_acquire(struct wsap_vtcore *t)
{
    if (!t) return;
    uint64_t self = (uint64_t)(uintptr_t)&wsap_vtcore_thread_anchor;
    if (atomic_load_explicit(&t->writer_tid, memory_order_relaxed) == self) {
        t->write_depth++;
        return;
    }
    wsap_vtcore_mutex_lock(&t->write_lock);
    atomic_store_explicit(&t->writer_tid, self, memory_order_relaxed);
    t->write_depth = 1;
}

static inline void wsap_vtcore_lock_release(struct wsap_vtcore *t)
{
    if (!t) return;
    if (--t->write_depth == 0) {
        atomic_store_explicit(&t->writer_tid, 0, memory_order_relaxed);
        wsap_vtcore_mutex_unlock(&t->write_lock);
    }
}

static inline void wsap_vtcore_write_begin(struct wsap_vtcore *t)
{
    wsap_vtcore_lock_acquire(t);
    if (t)
        t->change_gen++;
}

static inline void wsap_vtcore_write_end(struct wsap_vtcore *t)
{
    wsap_vtcore_lock_release(t);
}

#endif
