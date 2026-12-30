#include "model.h"
#include "wsap_vtcore/unicode/unicode.h"

#include <ctype.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KNOWN_HISTORY_COUNTS_ROWS 0

#define MAX_TABS 4096
#define STR_KEEP 1024
/* XTSAVE keeps a value for each mode below this number. */
#define XTSAVE_MODES 2100
#define TAB_WORDS ((MAX_TABS + 63) / 64)
#define XTSAVE_WORDS ((XTSAVE_MODES + 63) / 64)
#define ROW_POOL_MAX 64

struct cell {
    /* Single codepoint when n <= 1, or offset into model->clusters when n > 1. */
    uint32_t cp;
    uint8_t n, width;
    uint16_t attrs;
    wsap_vtcore_color fg, bg, ul;
    bool pad;
    /* DECSCA protects the cell from selective erase. */
    bool prot;
};

struct row {
    int len;
    bool wrapped;
    /* The line size: enum wsap_vtcore_line_size. */
    uint8_t size;
    /* A short wrapped row that must not get blank padding in the history.
     * A row that a double-size line shortened sets it. */
    bool no_pad;
    /* A prompt or output mark is on this row (OSC 133). */
    bool mark;
    /* True if any wide cell, continuation cell, or wrap pad was placed on this row. */
    bool has_wide_or_pad;
    struct cell c[];
};

struct pen {
    wsap_vtcore_color fg, bg, ul;
    uint16_t attrs;
    bool inverse;
    bool prot;
};

/* A flag for a 96-character set. A designated set holds the final byte, the
 * intermediate byte shifted left by 8, and this flag. 'B' is ASCII. */
#define SCS_96 0x10000

struct saved {
    int x, y;
    bool pending, overwrite, origin;
    struct pen pen;
    int g[4];
    int gl, gr;
};

struct keyboard {
    unsigned flags, saved[32], depth;
};

enum { GROUND, ESC, ESC_INTER, CSI, STR, STR_ESC };
enum { OSC, DCS, IGNORE };

struct model {
    char name[64];
    int cols, rows, limit;
    struct row **scr;
    struct row **hist;
    int hist_len, hist_cap, hist_lines;

    bool alternate;
    struct row **inactive;
    int inactive_cols, inactive_rows;
    struct saved normal_cursor, other_saved;
    bool normal_blink, normal_blink_mode;
    int normal_style;

    int x, y;
    bool pending, overwrite, after_prepend;
    struct pen pen;
    int g[4];
    int gl, gr, ss;
    bool nrcs;
    struct saved saved;
    bool autowrap, origin, insert, lnm, reverse, app_cursor, app_keypad;
    bool backarrow, bracketed, focus, sync, visible, blink, blink_mode;
    bool revwrap, revwrap2, alt_scroll;
    bool shell_marks, prompt_ends;
    uint64_t xtsaved[XTSAVE_WORDS], xtsave[XTSAVE_WORDS];
    int style, mouse, mouse_enc, decsace;
    int top, bottom;
    uint64_t tabs[TAB_WORDS];
    struct keyboard keyboard[2];
    uint32_t last[WSAP_VTCORE_GRAPHEME_MAX_LEN];
    int last_n;
    int prompt;
    unsigned flags;

    int state, str_kind;
    char esc_inter[2];
    int param[32], nparam, csi_phase;
    uint32_t sub;
    char prefix, inter;
    char str[STR_KEEP];
    size_t str_len;

    int need;
    uint32_t acc;
    uint8_t lo, hi;

    uint32_t *clusters;
    uint32_t clusters_len, clusters_cap;
    struct row *row_pool[ROW_POOL_MAX];
    int row_pool_len, row_pool_cols;

    char *reply;
    size_t reply_len, reply_cap;
    struct model_cell *out_buf;
    int out_cap, out_cols;
};

static inline bool bit_get(const uint64_t *bits, int i)
{
    return ((bits[i >> 6] >> (i & 63)) & 1u) != 0;
}

static inline void bit_set(uint64_t *bits, int i, bool on)
{
    uint64_t mask = UINT64_C(1) << (i & 63);
    if (on) bits[i >> 6] |= mask;
    else bits[i >> 6] &= ~mask;
}

static inline const uint32_t *cell_cps(const struct model *m, const struct cell *c)
{
    return c->n > 1 ? m->clusters + c->cp : &c->cp;
}

static uint32_t clusters_append(struct model *m, const uint32_t *cps, int n)
{
    if (m->clusters_len + (uint32_t)n > m->clusters_cap) {
        uint32_t cap = m->clusters_cap ? m->clusters_cap * 2 : 256;
        while (cap < m->clusters_len + (uint32_t)n)
            cap *= 2;
        m->clusters = realloc(m->clusters, (size_t)cap * sizeof(*m->clusters));
        if (!m->clusters) abort();
        m->clusters_cap = cap;
    }
    uint32_t off = m->clusters_len;
    memcpy(m->clusters + off, cps, (size_t)n * sizeof(*cps));
    m->clusters_len += (uint32_t)n;
    return off;
}

static struct cell blank(wsap_vtcore_color fg, wsap_vtcore_color bg)
{
    return (struct cell){ .cp = ' ', .n = 1, .width = 1, .fg = fg, .bg = bg };
}

static struct cell default_blank(void)
{
    return blank(WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG);
}

static struct cell continuation(struct cell lead)
{
    lead.n = lead.width = 0;
    lead.cp = 0;
    return lead;
}

static void row_fill_blank(struct row *r, int cols, wsap_vtcore_color fg, wsap_vtcore_color bg, int len)
{
    r->len = len;
    r->wrapped = false;
    r->size = WSAP_VTCORE_LINE_SINGLE;
    r->no_pad = false;
    r->mark = false;
    r->has_wide_or_pad = false;
    struct cell b = blank(fg, bg);
    for (int x = 0; x < cols; x++)
        r->c[x] = b;
}

static void row_reset(struct row *r, int cols)
{
    row_fill_blank(r, cols, WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG, 0);
}

static struct row *row_new(int cols)
{
    struct row *r = malloc(sizeof(*r) + (size_t)cols * sizeof(struct cell));
    if (!r) abort();
    row_reset(r, cols);
    return r;
}

static void row_pool_clear(struct model *m)
{
    for (int i = 0; i < m->row_pool_len; i++)
        free(m->row_pool[i]);
    m->row_pool_len = 0;
    m->row_pool_cols = 0;
}

static void row_recycle(struct model *m, struct row *r, int cols)
{
    if (cols != m->row_pool_cols) {
        if (m->row_pool_len == 0)
            m->row_pool_cols = cols;
        else {
            free(r);
            return;
        }
    }
    if (m->row_pool_len < ROW_POOL_MAX)
        m->row_pool[m->row_pool_len++] = r;
    else
        free(r);
}

static struct row *row_alloc(struct model *m, int cols)
{
    struct row *r;
    if (m && m->row_pool_cols == cols && m->row_pool_len > 0) {
        r = m->row_pool[--m->row_pool_len];
        row_reset(r, cols);
        return r;
    }
    return row_new(cols);
}

static struct row *row_alloc_for_pen(struct model *m)
{
    struct row *r;
    if (m->row_pool_cols == m->cols && m->row_pool_len > 0) {
        r = m->row_pool[--m->row_pool_len];
    } else {
        r = malloc(sizeof(*r) + (size_t)m->cols * sizeof(struct cell));
        if (!r) abort();
    }
    if (m->pen.bg == WSAP_VTCORE_COLOR_BG)
        row_fill_blank(r, m->cols, WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG, 0);
    else
        row_fill_blank(r, m->cols, m->pen.fg, m->pen.bg, m->cols);
    return r;
}

static void row_reset_for_pen(const struct model *m, struct row *r)
{
    if (m->pen.bg == WSAP_VTCORE_COLOR_BG)
        row_fill_blank(r, m->cols, WSAP_VTCORE_COLOR_FG, WSAP_VTCORE_COLOR_BG, 0);
    else
        row_fill_blank(r, m->cols, m->pen.fg, m->pen.bg, m->cols);
}

/* A double-size row shows half of the columns, but at least one. The other
 * cells stay in the row, hidden. */
static int line_cols(int cols)
{
    return cols > 1 ? cols / 2 : 1;
}

/* The last column that text and the cursor can reach on row r. */
static int row_last(const struct model *m, const struct row *r)
{
    return r->size ? line_cols(m->cols) - 1 : m->cols - 1;
}

/* The cells that a double-size row shows, of its len cells. A wide
 * character that the edge cuts is not shown. */
static int visible_len(const struct row *r, int cols)
{
    int n = line_cols(cols);
    if (!r->size || r->len <= n) return r->len;
    return r->c[n - 1].width == 2 ? n - 1 : n;
}

/* Blank the hidden cells. A row that goes into the history becomes single
 * width with only the cells that it showed. */
static void drop_hidden(struct row *r, int cols)
{
    if (!r->size) return;
    int n = visible_len(r, cols);
    for (int x = n; x < r->len && x < cols; x++) r->c[x] = default_blank();
    r->len = n;
    r->size = WSAP_VTCORE_LINE_SINGLE;
    r->no_pad = true;
}

static void row_cut(struct row *r, int n, int cols)
{
    if (n >= r->len) return;
    for (int x = n; x < r->len && x < cols; x++) r->c[x] = default_blank();
    r->len = n;
}

static bool pristine(const struct model *m)
{
    return m->pen.bg == WSAP_VTCORE_COLOR_BG;
}

static bool is_ri(uint32_t cp)
{
    return cp - 0x1F1E6u <= 0x19u && wsap_vtcore_grapheme_regional_indicator(cp);
}

#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
static void reply(struct model *m, const char *fmt, ...)
{
    char tmp[256];
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, args);
    va_end(args);
    if (n < 0) return;
    if (m->reply_len + (size_t)n + 1 > m->reply_cap) {
        m->reply_cap = (m->reply_len + (size_t)n + 1) * 2;
        m->reply = realloc(m->reply, m->reply_cap);
        if (!m->reply) abort();
    }
    memcpy(m->reply + m->reply_len, tmp, (size_t)n);
    m->reply_len += (size_t)n;
}

static int history_limit(int requested)
{
    return requested < 0 ? 0 : requested;
}

static void hist_reflow_tail(struct model *m);

static void hist_push(struct model *m, struct row *r)
{
    drop_hidden(r, m->cols);
    if (!m->limit) {
        row_recycle(m, r, m->cols);
        return;
    }
    if (KNOWN_HISTORY_COUNTS_ROWS) {
        if (m->hist_len == m->limit) {
            row_recycle(m, m->hist[0], m->cols);
            memmove(m->hist, m->hist + 1, (size_t)(m->hist_len - 1) * sizeof(*m->hist));
            m->hist_len--;
        }
    } else {
        bool new_line = (m->hist_len == 0 || !m->hist[m->hist_len - 1]->wrapped);
        if (new_line) {
            if (m->hist_lines == m->limit) {
                int evict_rows = 1;
                while (evict_rows < m->hist_len && m->hist[evict_rows - 1]->wrapped)
                    evict_rows++;
                for (int i = 0; i < evict_rows; i++)
                    row_recycle(m, m->hist[i], m->cols);
                memmove(m->hist, m->hist + evict_rows,
                        (size_t)(m->hist_len - evict_rows) * sizeof(*m->hist));
                m->hist_len -= evict_rows;
                m->hist_lines--;
            }
            m->hist_lines++;
        }
    }
    if (m->hist_len == m->hist_cap) {
        m->hist_cap = m->hist_cap ? m->hist_cap * 2 : 64;
        m->hist = realloc(m->hist, (size_t)m->hist_cap * sizeof(*m->hist));
        if (!m->hist) abort();
    }
    m->hist[m->hist_len++] = r;
    if (!KNOWN_HISTORY_COUNTS_ROWS)
        hist_reflow_tail(m);
}

static void wsap_vtcore_hist_clear(struct model *m)
{
    for (int i = 0; i < m->hist_len; i++) row_recycle(m, m->hist[i], m->cols);
    m->hist_len = 0;
    m->hist_lines = 0;
}

static void erase_row(struct model *m, int y);

static void clamp_cursor(struct model *m)
{
    int last = row_last(m, m->scr[m->y]);
    if (m->x > last) m->x = last;
}

static void scroll_up_full(struct model *m)
{
    struct row *top = m->scr[0];
    memmove(m->scr, m->scr + 1, (size_t)(m->rows - 1) * sizeof(*m->scr));
    if (m->alternate) {
        row_reset_for_pen(m, top);
        m->scr[m->rows - 1] = top;
        return;
    }
    if (!m->limit) {
        row_reset_for_pen(m, top);
        m->scr[m->rows - 1] = top;
        if (m->prompt >= 0) m->prompt--;
        return;
    }
    m->scr[m->rows - 1] = row_alloc_for_pen(m);
    if (m->prompt >= 0) m->prompt--;
    hist_push(m, top);
}

static void scroll_rows(struct model *m, int top, int bottom, int n, bool down, bool history);

/* A row that moves under the cursor can be a double-size row. */
static void scroll_region(struct model *m, int top, int bottom, int n, bool down, bool history)
{
    scroll_rows(m, top, bottom, n, down, history);
    clamp_cursor(m);
}

static void scroll_rows(struct model *m, int top, int bottom, int n, bool down, bool history)
{
    int height = bottom - top + 1;
    if (n > height) n = height;
    if (!down && history && top == 0 && bottom == m->rows - 1) {
        for (int i = 0; i < n; i++) scroll_up_full(m);
        return;
    }
    if (!down && history && top == 0 && !m->alternate) {
        for (int i = 0; i < n; i++) {
            scroll_up_full(m);
            scroll_region(m, bottom, m->rows - 1, 1, true, false);
        }
        return;
    }
    for (int i = 0; i < n; i++) {
        struct row *evicted = down ? m->scr[bottom] : m->scr[top];
        if (down)
            memmove(m->scr + top + 1, m->scr + top, (size_t)(height - 1) * sizeof(*m->scr));
        else
            memmove(m->scr + top, m->scr + top + 1, (size_t)(height - 1) * sizeof(*m->scr));
        int dst = down ? top : bottom;
        row_reset_for_pen(m, evicted);
        m->scr[dst] = evicted;
    }
    if (!m->alternate && m->prompt >= top && m->prompt <= bottom) {
        m->prompt += down ? n : -n;
        if (m->prompt < top || m->prompt > bottom) m->prompt = -1;
    }
}

static void line_feed(struct model *m)
{
    if (m->y == m->bottom) {
        scroll_region(m, m->top, m->bottom, 1, false, true);
    } else if (m->y < m->rows - 1) {
        m->y++;
        clamp_cursor(m);
    }
}

static void reverse_index(struct model *m)
{
    if (m->y == m->top)
        scroll_region(m, m->top, m->bottom, 1, true, false);
    else if (m->y > 0)
        m->y--;
    clamp_cursor(m);
}

static void erase_cells(struct model *m, int y, int from, int to)
{
    struct row *r = m->scr[y];
    int width = to;
    if (to > m->cols) to = m->cols;
    if (from == 0 && width >= r->len)
        r->mark = false;
    bool plain = pristine(m);
    if (plain && to > r->len) to = r->len;
    if (from >= to) return;
    if (from > 0 && r->c[from].width == 0) from--;
    if (to < r->len && r->c[to].width == 0) to++;
    if (to >= m->cols) r->wrapped = false;
    if (!plain) {
        for (int x = from; x < to; x++) r->c[x] = blank(m->pen.fg, m->pen.bg);
        if (to > r->len) r->len = to;
        return;
    }
    if (to < r->len) {
        for (int x = from; x < to; x++) r->c[x] = default_blank();
        return;
    }
    row_cut(r, from, m->cols);
    if (from == 0) r->wrapped = false;
}

static void erase_row(struct model *m, int y)
{
    erase_cells(m, y, 0, m->cols);
    m->scr[y]->size = WSAP_VTCORE_LINE_SINGLE;
    m->scr[y]->no_pad = false;
}

static int last_text_row(const struct model *m)
{
    for (int y = m->rows - 1; y >= 0; y--)
        for (int x = 0; x < m->cols; x++) {
            const struct cell *c = &m->scr[y]->c[x];
            if (c->n > 1 || (c->n == 1 && c->cp > ' ')) return y;
        }
    return -1;
}

static void erase_display(struct model *m, int mode)
{
    if (mode == 3) {
        wsap_vtcore_hist_clear(m);
        return;
    }
    if (mode == 2) {
        int last = m->alternate ? -1 : last_text_row(m);
        for (int i = 0; i <= last; i++) scroll_up_full(m);
        for (int y = 0; y < m->rows; y++) erase_row(m, y);
    } else if (mode == 0) {
        erase_cells(m, m->y, m->x, m->cols);
        for (int y = m->y + 1; y < m->rows; y++) erase_row(m, y);
    } else if (mode == 1) {
        for (int y = 0; y < m->y; y++) erase_row(m, y);
        erase_cells(m, m->y, 0, m->x + 1);
    }
}

static void erase_line(struct model *m, int mode)
{
    if (mode == 0) erase_cells(m, m->y, m->x, m->cols);
    else if (mode == 1) erase_cells(m, m->y, 0, m->x + 1);
    else if (mode == 2) erase_cells(m, m->y, 0, m->cols);
}

/* Erase the cells that DECSCA did not protect. Each run of erasable cells
 * takes the path of EL. Cells past the row length count as unprotected. */
static void erase_cells_selective(struct model *m, int y, int from, int to)
{
    struct row *r = m->scr[y];
    if (to > m->cols) to = m->cols;
    if (from >= to) return;
    if (r->len == 0) {
        erase_cells(m, y, from, to);
        return;
    }
    int end = r->len < to ? r->len : to;
    int x = from;
    while (x < to) {
        while (x < end && r->c[x].prot) x++;
        if (x >= to) break;
        int run = x;
        while (x < end && !r->c[x].prot) x++;
        if (x >= end) x = to;
        erase_cells(m, y, run, x);
    }
}

static void erase_display_selective(struct model *m, int mode)
{
    if (mode == 3) {
        erase_display(m, 3);
        return;
    }
    if (mode < 0 || mode > 2) return;
    if (mode == 0) erase_cells_selective(m, m->y, m->x, m->cols);
    int first = mode == 0 ? m->y + 1 : 0, last = mode == 1 ? m->y - 1 : m->rows - 1;
    for (int y = first; y <= last; y++) erase_cells_selective(m, y, 0, m->cols);
    if (mode == 1) erase_cells_selective(m, m->y, 0, m->x + 1);
}

static void erase_line_selective(struct model *m, int mode)
{
    if (mode == 0) erase_cells_selective(m, m->y, m->x, m->cols);
    else if (mode == 1) erase_cells_selective(m, m->y, 0, m->x + 1);
    else if (mode == 2) erase_cells_selective(m, m->y, 0, m->cols);
}

static void split_edges(struct model *m, struct row *r, int from, int to)
{
    if (from >= to) return;
    if (from > 0 && from < r->len && r->c[from].width == 0)
        r->c[from - 1] = blank(r->c[from - 1].fg, r->c[from - 1].bg);
    if (to < r->len && r->c[to].width == 0)
        r->c[to] = blank(r->c[to].fg, r->c[to].bg);
    (void)m;
}

static void repair_row(struct model *m, struct row *r, int from, int to)
{
    if (from < 0) from = 0;
    if (to > m->cols) to = m->cols;
    for (int x = from; x < to; x++) {
        struct cell *c = &r->c[x];
        if (c->width == 0 && (x == 0 || r->c[x - 1].width != 2))
            *c = blank(c->fg, c->bg);
        if (c->width == 2 && m->cols > 1 && (x + 1 == m->cols || r->c[x + 1].width != 0))
            *c = blank(c->fg, c->bg);
    }
}

static void fill_gap(struct row *r, int x)
{
    if (x > r->len) r->len = x;
}

static bool is_format_control(uint32_t cp)
{
    return cp == 0xAD || cp == 0x61C || cp == 0x180E || cp == 0x200B ||
           cp == 0x200E || cp == 0x200F || (cp >= 0x202A && cp <= 0x202E) ||
           (cp >= 0x2060 && cp <= 0x206F) || cp == 0xFEFF ||
           (cp >= 0xFFF9 && cp <= 0xFFFB) || (cp >= 0x13430 && cp <= 0x1343F) ||
           (cp >= 0x1BCA0 && cp <= 0x1BCA3) || (cp >= 0x1D173 && cp <= 0x1D17A) ||
           cp == 0xE0001;
}

static bool is_prepend(uint32_t cp)
{
    return (cp >= 0x600 && cp <= 0x605) || cp == 0x6DD || cp == 0x70F ||
           cp == 0x890 || cp == 0x891 || cp == 0x8E2 || cp == 0xD4E ||
           cp == 0x110BD || cp == 0x110CD || cp == 0x111C2 || cp == 0x111C3 ||
           cp == 0x113D1 || cp == 0x1193F || cp == 0x11941 ||
           (cp >= 0x11A84 && cp <= 0x11A89) || cp == 0x11D46 || cp == 0x11F02;
}

static uint16_t presentation(const uint32_t *cps, int n)
{
    bool pictographic = wsap_vtcore_unicode_extended_pictographic(cps[0]);
    bool emoji = false;
    for (int i = 1; i < n; i++) {
        if (cps[i] == 0xFE0F) return WSAP_VTCORE_ATTR_EMOJI;
        if (cps[i] == 0xFE0E) return WSAP_VTCORE_ATTR_TEXT;
        if (cps[i] == 0x20E3 || wsap_vtcore_grapheme_regional_indicator(cps[i]) ||
            (pictographic && (cps[i] == 0x200D || wsap_vtcore_grapheme_emoji_modifier(cps[i]) ||
                              (cps[i] >= 0xE0020 && cps[i] <= 0xE007F))))
            emoji = true;
    }
    return emoji ? WSAP_VTCORE_ATTR_EMOJI : 0;
}

static void wrap_to_next_row(struct model *m)
{
    m->scr[m->y]->wrapped = true;
    m->x = 0;
    line_feed(m);
    m->pending = m->overwrite = false;
}

static void put_glyph(struct model *m, const uint32_t *cps, int n, uint16_t attrs)
{
    int width;
    if (n == 1 && cps[0] < 0x7f && !attrs) {
        width = 1;
    } else {
        int base = 0;
        while (base + 1 < n && is_prepend(cps[base])) base++;
        if (n > 1)
            attrs = (uint16_t)((attrs & ~(WSAP_VTCORE_ATTR_EMOJI | WSAP_VTCORE_ATTR_TEXT)) |
                               presentation(cps + base, n - base));
        width = wsap_vtcore_unicode_width(cps[base]) == 2 ? 2 : 1;
        if (attrs & WSAP_VTCORE_ATTR_EMOJI) width = 2;
        if (attrs & WSAP_VTCORE_ATTR_TEXT) width = 1;
    }
    if (m->pending) wrap_to_next_row(m);
    struct row *r = m->scr[m->y];
    int right = row_last(m, r);
    if (width == 2 && m->cols > 1 && m->x == right && m->autowrap) {
        fill_gap(r, m->x);
        split_edges(m, r, m->x, right + 1);
        r->c[m->x] = default_blank();
        r->c[m->x].pad = true;
        r->has_wide_or_pad = true;
        if (r->len < m->x + 1) r->len = m->x + 1;
        wrap_to_next_row(m);
        r = m->scr[m->y];
        right = row_last(m, r);
    }
    int x = m->x;
    int span = width > right + 1 - x ? 1 : width;
    fill_gap(r, x);
    if (m->insert) {
        int move = right + 1 - x - span;
        if (move > 0) memmove(r->c + x + span, r->c + x, (size_t)move * sizeof(struct cell));
        if (r->len <= right) r->len = r->len + span > right + 1 ? right + 1 : r->len + span;
        repair_row(m, r, right, right + 1);
    }
    split_edges(m, r, x, x + span);
    struct cell *dst = &r->c[x];
    dst->n = (uint8_t)n;
    dst->width = (uint8_t)span;
    dst->attrs = attrs;
    dst->fg = m->pen.inverse ? m->pen.bg : m->pen.fg;
    dst->bg = m->pen.inverse ? m->pen.fg : m->pen.bg;
    dst->ul = m->pen.ul;
    dst->pad = false;
    dst->prot = m->pen.prot;
    if (n <= 1)
        dst->cp = n ? cps[0] : 0;
    else
        dst->cp = clusters_append(m, cps, n);
    if (span == 2) {
        r->c[x + 1] = continuation(*dst);
        r->has_wide_or_pad = true;
    }
    if (x + span > r->len) r->len = x + span;
    if (x + span <= right) {
        m->x = x + span;
        m->overwrite = false;
    } else {
        m->x = right;
        m->pending = m->autowrap;
        m->overwrite = !m->autowrap;
    }
}

enum syllable { OTHER_SOUND, LEADING, VOWEL, TRAILING, OPEN_SYLLABLE, CLOSED_SYLLABLE };

static enum syllable syllable_type(uint32_t cp)
{
    if ((cp >= 0x1100 && cp <= 0x115F) || (cp >= 0xA960 && cp <= 0xA97C))
        return LEADING;
    if ((cp >= 0x1160 && cp <= 0x11A7) || (cp >= 0xD7B0 && cp <= 0xD7C6) ||
        cp == 0x16D63 || (cp >= 0x16D67 && cp <= 0x16D6A))
        return VOWEL;
    if ((cp >= 0x11A8 && cp <= 0x11FF) || (cp >= 0xD7CB && cp <= 0xD7FB))
        return TRAILING;
    if (cp >= 0xAC00 && cp <= 0xD7A3)
        return (cp - 0xAC00) % 28 ? CLOSED_SYLLABLE : OPEN_SYLLABLE;
    return OTHER_SOUND;
}

static bool joins(uint32_t cp, int width)
{
    if (cp < 0x300) return false;
    if (width == 0 || wsap_vtcore_grapheme_emoji_modifier(cp) ||
        cp == 0xE33 || cp == 0xEB3 || cp == 0xFF9E || cp == 0xFF9F)
        return true;
    /* Some spacing vowels have a grapheme boundary despite their Mc category. */
    if ((cp >= 0x102B && cp <= 0x102C) || cp == 0x1038 || (cp >= 0x1062 && cp <= 0x1064) ||
        (cp >= 0x1067 && cp <= 0x106D) || cp == 0x1083 || (cp >= 0x1087 && cp <= 0x108C) ||
        cp == 0x108F || (cp >= 0x109A && cp <= 0x109C) || cp == 0x1A61 || cp == 0x1A63 ||
        cp == 0x1A64 || cp == 0xAA7B || cp == 0xAA7D || cp == 0x11720 || cp == 0x11721)
        return false;
    return wsap_vtcore_unicode_spacing_mark(cp);
}

static bool cluster_joins(const uint32_t *cps, int n, uint32_t cp, int width)
{
    enum syllable prev = syllable_type(cps[n - 1]), next = syllable_type(cp);
    if (next != OTHER_SOUND) {
        if (next == TRAILING)
            return prev == VOWEL || prev == OPEN_SYLLABLE || prev == CLOSED_SYLLABLE || prev == TRAILING;
        if (next == VOWEL)
            return prev == LEADING || prev == OPEN_SYLLABLE || prev == VOWEL;
        return prev == LEADING;
    }
    if (joins(cp, width)) return true;
    if (cps[n - 1] == 0x200D)
        return wsap_vtcore_unicode_extended_pictographic(cps[0]) &&
               wsap_vtcore_unicode_extended_pictographic(cp);
    return is_ri(cp) && is_ri(cps[n - 1]) && (n < 2 || !is_ri(cps[n - 2]));
}

static bool extend_cluster(struct model *m, uint32_t cp, int width)
{
    if (cp < 0x300 && !m->after_prepend)
        return false;
    struct row *r = m->scr[m->y];
    int x = m->x - !(m->pending || m->overwrite);
    struct cell *prev = NULL;
    if (x >= 0 && x < visible_len(r, m->cols)) {
        if (x > 0 && r->c[x].width == 0) x--;
        prev = &r->c[x];
    }
    if (!prev || prev->pad || !prev->n)
        return false;
    const uint32_t *prev_cps = cell_cps(m, prev);
    if (prev_cps[0] < ' ' || is_format_control(prev_cps[prev->n - 1]))
        return false;
    if (!m->after_prepend && (is_prepend(prev_cps[prev->n - 1]) ||
                              !cluster_joins(prev_cps, prev->n, cp, width)))
        return false;
    if (prev->n >= WSAP_VTCORE_GRAPHEME_MAX_LEN)
        return true;
    struct cell old = *prev;
    uint32_t cps[WSAP_VTCORE_GRAPHEME_MAX_LEN];
    memcpy(cps, prev_cps, (size_t)old.n * sizeof(*cps));
    cps[old.n] = cp;
    int n = old.n + 1;
    int span = old.width == 2 && x + 1 < m->cols ? 2 : 1;
    for (int i = 0; i < span; i++) r->c[x + i] = blank(old.fg, old.bg);
    if (r->len == x + span) row_cut(r, x, m->cols);
    m->x = x;
    m->pending = m->overwrite = false;
    memcpy(m->last, cps, (size_t)n * sizeof(*cps));
    m->last_n = n;
    bool insert = m->insert;
    m->insert = false;
    put_glyph(m, cps, n, (uint16_t)(old.attrs & ~(WSAP_VTCORE_ATTR_EMOJI | WSAP_VTCORE_ATTR_TEXT)));
    m->insert = insert;
    r = m->scr[m->y];
    x = m->x - !(m->pending || m->overwrite);
    if (x > 0 && r->c[x].width == 0) x--;
    r->c[x].fg = old.fg;
    r->c[x].bg = old.bg;
    r->c[x].ul = old.ul;
    r->c[x].prot = old.prot;
    if (r->c[x].width == 2 && x + 1 < m->cols) {
        r->c[x + 1].fg = old.fg;
        r->c[x + 1].bg = old.bg;
        r->c[x + 1].ul = old.ul;
        r->c[x + 1].prot = old.prot;
    }
    return true;
}

static void esc_dispatch(struct model *m, unsigned char ch);

/* Decode one UTF-8 character of a table string. */
static uint32_t utf8_next(const char **s)
{
    const unsigned char *p = (const unsigned char *)*s;
    uint32_t cp;
    int n;
    if (p[0] < 0x80) { cp = p[0]; n = 1; }
    else if (p[0] < 0xe0) { cp = p[0] & 0x1fu; n = 2; }
    else if (p[0] < 0xf0) { cp = p[0] & 0x0fu; n = 3; }
    else { cp = p[0] & 0x07u; n = 4; }
    for (int i = 1; i < n; i++) cp = cp << 6 | (p[i] & 0x3fu);
    *s += n;
    return cp;
}

/* Pairs of an ASCII character and its national replacement. */
static const char *nrcs_pairs(int set)
{
    switch (set) {
    case 'A': return "#£";
    case '4': return "#£@¾[ĳ\\½]|{¨|ƒ}¼~´";
    case 'C': case '5': return "[Ä\\Ö]Å^Ü`é{ä|ö}å~ü";
    case 'R': case 'f': return "#£@à[°\\ç]§{é|ù}è~¨";
    case 'Q': case '9': return "@à[â\\ç]ê^î`ô{é|ù}è~û";
    case 'K': return "@§[Ä\\Ö]Ü{ä|ö}ü~ß";
    case 'Y': return "#£@§[°\\ç]é`ù{à|ò}è~ì";
    case 'E': case '6': case '`': return "@Ä[Æ\\Ø]Å^Ü`ä{æ|ø}å~ü";
    case '%' << 8 | '6': return "[Ã\\Ç]Õ{ã|ç}õ";
    case 'Z': return "#£@§[¡\\Ñ]¿{°|ñ}ç";
    case 'H': case '7': return "@É[Ä\\Ö]Å^Ü`é{ä|ö}å~ü";
    case '=': return "#ù@à[é\\ç]ê^î_è`ô{ä|ö}ü~û";
    default: return NULL;
    }
}

/* Return the set that a designator selects, or 0 for an unknown one. */
static int scs_set(const struct model *m, bool c96, char inter, char final)
{
    if (c96)
        return !inter && final == 'A' ? SCS_96 | 'A' : 0;
    int set = inter << 8 | (unsigned char)final;
    if (set == 'B' || set == '0' || set == '<' || set == '>' || set == ('%' << 8 | '5'))
        return set;
    if (!nrcs_pairs(set))
        return 0;
    /* A national set other than UK needs NRCS mode. */
    return set == 'A' || m->nrcs ? set : 'B';
}

static uint32_t scs_map(const struct model *m, int set, uint32_t cp)
{
    static const uint32_t dec_graphics[] = {
        0x00a0,
        0x25c6, 0x2592, 0x2409, 0x240c, 0x240d, 0x240a, 0x00b0, 0x00b1,
        0x2424, 0x240b, 0x2518, 0x2510, 0x250c, 0x2514, 0x253c, 0x23ba,
        0x23bb, 0x2500, 0x23bc, 0x23bd, 0x251c, 0x2524, 0x2534, 0x252c,
        0x2502, 0x2264, 0x2265, 0x03c0, 0x2260, 0x00a3, 0x00b7,
    };
    static const char technical[] =
        "⎷┌─⌠⌡│⎡⎣⎤⎦⎧⎩⎫⎭⎨"
        "⎬⎲⎳╲╱⌝⌟⟩␦␦␦␦≤≠≥∫"
        "∴∝∞÷Δ∇ΦΓ∼≃Θ×Λ⇔⇒≡"
        "ΠΨ␦Σ␦␦√ΩΞΥ⊂⊃∩∪∧∨"
        "¬αβχδεφγηιθκλ␦ν∂"
        "πψρστ␦ƒωξυζ←↑→↓";
    if (cp < 0x21 || cp > 0x7e)
        return cp;
    if (set == '0')
        return cp >= '_' ? dec_graphics[cp - '_'] : cp;
    if (set == (SCS_96 | 'A'))
        return cp + 0x80;
    if (set == '>') {
        const char *p = technical;
        for (uint32_t c = 0x21; c < cp; c++) utf8_next(&p);
        return utf8_next(&p);
    }
    if (set == '<' || set == ('%' << 8 | '5')) {
        static const uint32_t changed[][2] = {
            { 0xa8, 0xa4 }, { 0xd7, 0x152 }, { 0xdd, 0x178 }, { 0xf7, 0x153 }, { 0xfd, 0xff },
        };
        uint32_t c = cp + 0x80;
        for (size_t i = 0; i < sizeof(changed) / sizeof(changed[0]); i++)
            if (changed[i][0] == c) return changed[i][1];
        if (strchr("\xa4\xa6\xac\xad\xae\xaf\xb4\xb8\xbe\xd0\xde\xf0\xfe", (int)c)) return 0x2426;
        return c;
    }
    if (set == 'A' && !m->nrcs)
        return cp;
    const char *p = nrcs_pairs(set);
    while (p && *p) {
        char key = *p++;
        uint32_t to = utf8_next(&p);
        if ((uint32_t)(unsigned char)key == cp) return to;
    }
    return cp;
}

static void emit(struct model *m, uint32_t cp)
{
    if (cp >= 0x80 && cp <= 0x9f)
        return;
    /* A single shift selects the set of the next character that starts a cell. */
    int set = m->g[m->ss ? m->ss : m->gl];
    m->ss = 0;
    cp = scs_map(m, set, cp);
    m->last[0] = cp;
    m->last_n = 1;
    put_glyph(m, &cp, 1, m->pen.attrs);
}

static void print_cp(struct model *m, uint32_t cp)
{
    int width = wsap_vtcore_unicode_width(cp);
    bool prepend = is_prepend(cp);
    if (!is_format_control(cp) && (m->after_prepend || !prepend) && width >= 0 &&
        extend_cluster(m, cp, width)) {
        m->after_prepend = prepend;
        return;
    }
    m->after_prepend = prepend;
    if (width != 0 || prepend)
        emit(m, cp);
}

static int top_limit(const struct model *m) { return m->origin ? m->top : 0; }
static int bottom_limit(const struct model *m) { return m->origin ? m->bottom : m->rows - 1; }

static void move_to(struct model *m, int x, int y)
{
    m->pending = m->overwrite = false;
    m->x = x < 0 ? 0 : x >= m->cols ? m->cols - 1 : x;
    m->y = y < 0 ? 0 : y >= m->rows ? m->rows - 1 : y;
    clamp_cursor(m);
}

static void move_v(struct model *m, int n, bool col0)
{
    int lo = 0, hi = m->rows - 1;
    if (m->origin || (m->y >= m->top && m->y <= m->bottom)) {
        lo = m->top;
        hi = m->bottom;
    } else if (m->y < m->top) {
        hi = m->bottom;
    } else {
        lo = m->top;
    }
    long y = (long)m->y + n;
    if (n < 0 && m->y >= lo && y < lo) y = lo;
    if (n > 0 && m->y <= hi && y > hi) y = hi;
    move_to(m, col0 ? 0 : m->x, (int)(y < 0 ? 0 : y > m->rows - 1 ? m->rows - 1 : y));
}

static void move_h(struct model *m, int n)
{
    long x = (long)m->x + n;
    move_to(m, (int)(x < 0 ? 0 : x > m->cols - 1 ? m->cols - 1 : x), m->y);
}

/* BS and CUB. With reverse wraparound (mode 45 or 1045, and DECAWM), a step
 * left from column 0 goes to the last column of the row above. A pending
 * wrap takes the first step. Mode 45 enters only a row that wrapped. Mode
 * 1045 enters any row and goes from the top margin to the bottom margin.
 */
static void cursor_back(struct model *m, int n)
{
    if (!m->autowrap || !(m->revwrap || m->revwrap2)) {
        move_h(m, -n);
        return;
    }
    long steps = (long)n - m->pending;
    int x = m->x, y = m->y;
    for (; steps > 0; steps--) {
        if (x > 0) {
            x--;
        } else if (m->revwrap2 && y == m->top) {
            /* A full turn of the margins comes back to the same cell. */
            steps = (steps - 1) % ((long)(m->bottom - m->top + 1) * m->cols) + 1;
            x = m->cols - 1;
            y = m->bottom;
        } else if (y > 0 && (m->revwrap2 || m->scr[y - 1]->wrapped)) {
            x = m->cols - 1;
            y--;
        } else {
            break;
        }
    }
    move_to(m, x, y);
}

static struct saved save_cursor(const struct model *m)
{
    return (struct saved){
        .x = m->x, .y = m->y, .pending = m->pending, .overwrite = m->overwrite, .origin = m->origin,
        .pen = m->pen, .g = { m->g[0], m->g[1], m->g[2], m->g[3] },
        .gl = m->gl, .gr = m->gr,
    };
}

static void restore_cursor(struct model *m, const struct saved *s)
{
    m->pen = s->pen;
    m->origin = s->origin;
    memcpy(m->g, s->g, sizeof(m->g));
    m->gl = s->gl;
    m->gr = s->gr;
    int y = s->y;
    if (y < top_limit(m)) y = top_limit(m);
    if (y > bottom_limit(m)) y = bottom_limit(m);
    move_to(m, s->x, y);
    bool at_edge = (s->pending || s->overwrite) && m->x == s->x && m->y == s->y &&
                   m->x == row_last(m, m->scr[m->y]);
    m->pending = at_edge && m->autowrap;
    m->overwrite = at_edge && !m->autowrap;
}

static struct saved initial_saved(void)
{
    return (struct saved){
        .pen = { .fg = WSAP_VTCORE_COLOR_FG, .bg = WSAP_VTCORE_COLOR_BG },
        .g = { 'B', 'B', 'B', 'B' }, .gr = 2,
    };
}

static void tabs_default(struct model *m)
{
    memset(m->tabs, 0, sizeof(m->tabs));
    for (int c = 8; c < MAX_TABS; c += 8) bit_set(m->tabs, c, true);
}

static void delete_chars(struct model *m, int n)
{
    struct row *r = m->scr[m->y];
    int x = m->x, cols = m->cols;
    int right = row_last(m, r) + 1;
    /* The cursor can be past the visible cells of a double-size row.
     * Deleting there changes nothing. */
    if (x >= right) return;
    if (n > right - x) n = right - x;
    int len = r->len;
    split_edges(m, r, x, x + n);
    int bound = len < right ? len : right;
    if (bound > x + n) {
        memmove(r->c + x, r->c + x + n, (size_t)(bound - x - n) * sizeof(struct cell));
        for (int i = bound - n; i < bound; i++) r->c[i] = default_blank();
        if (len <= right) r->len = len - n;
    } else if (bound > x) {
        if (len <= right) row_cut(r, x, cols);
        else for (int i = x; i < bound; i++) r->c[i] = default_blank();
    }
    if (!pristine(m)) {
        int from = right - n < x ? x : right - n;
        fill_gap(r, from);
        for (int i = from; i < right; i++) r->c[i] = blank(m->pen.fg, m->pen.bg);
        if (r->len < right) r->len = right;
    }
    r->wrapped = false;
    repair_row(m, r, x - 1, len);
}

static void insert_chars(struct model *m, int n)
{
    struct row *r = m->scr[m->y];
    int x = m->x, cols = m->cols;
    int right = row_last(m, r) + 1;
    if (x >= right) return;
    if (n > right - x) n = right - x;
    fill_gap(r, x);
    int len = r->len;
    if (x > 0 && r->c[x].width == 0) {
        r->c[x - 1] = blank(m->pen.fg, m->pen.bg);
        r->c[x] = blank(m->pen.fg, m->pen.bg);
    }
    if (len > x) {
        int move = len - x;
        if (move > right - x - n) move = right - x - n;
        if (move > 0) memmove(r->c + x + n, r->c + x, (size_t)move * sizeof(struct cell));
    }
    for (int i = x; i < x + n; i++) r->c[i] = blank(m->pen.fg, m->pen.bg);
    if (len <= right) {
        int new_len = len + n > right ? right : len + n;
        if (pristine(m) && len <= x) new_len = len;
        else if (new_len < x + n) new_len = x + n;
        for (int i = new_len; i < cols; i++) r->c[i] = default_blank();
        r->len = new_len;
    }
    r->wrapped = false;
    int end = x + n + 1 > len + 1 ? x + n + 1 : len + 1;
    repair_row(m, r, x - 1, end);
}

/* DECIC, DECDC, SL, SR, DECBI, DECFI: ICH or DCH at column x in each row
 * of the scroll region. The cursor does not move. */
static void shift_cols(struct model *m, int x, int n, bool insert)
{
    int sx = m->x, sy = m->y;
    bool pending = m->pending, overwrite = m->overwrite;
    for (int y = m->top; y <= m->bottom; y++) {
        m->x = x;
        m->y = y;
        if (insert) insert_chars(m, n);
        else delete_chars(m, n);
    }
    m->x = sx;
    m->y = sy;
    m->pending = pending;
    m->overwrite = overwrite;
}

static void pen_reset(struct pen *p)
{
    *p = (struct pen){ .fg = WSAP_VTCORE_COLOR_FG, .bg = WSAP_VTCORE_COLOR_BG, .prot = p->prot };
}

static void set_underline(uint16_t *attrs, int style)
{
    static const uint16_t flags[] = {
        0, WSAP_VTCORE_ATTR_UNDERLINE, WSAP_VTCORE_ATTR_DOUBLE_UNDERLINE,
        WSAP_VTCORE_ATTR_CURLY_UNDERLINE, WSAP_VTCORE_ATTR_DOTTED_UNDERLINE, WSAP_VTCORE_ATTR_DASHED_UNDERLINE,
    };
    if ((unsigned)style > 5) style = 1;
    *attrs = (uint16_t)((*attrs & ~WSAP_VTCORE_ATTR_UNDERLINE_MASK) | flags[style]);
}

static int sgr_group_end(const struct model *m, int i)
{
    do i++; while (i < m->nparam && ((m->sub >> i) & 1u));
    return i;
}

static int extended_color(const struct model *m, int i, wsap_vtcore_color *color, bool *ok)
{
    int end = sgr_group_end(m, i);
    bool colon = end > i + 1;
    if (!colon && end < m->nparam) {
        end = sgr_group_end(m, end);
        colon = end > i + 2;
    }
    int type = i + 1 < end ? m->param[i + 1] : 0;
    int need = type == 5 ? 1 : type == 2 ? 3 : 0;
    int first = i + 2;
    if (!colon)
        end = first + need < m->nparam ? first + need : m->nparam;
    else if (type == 2 && end - first > 3)
        first++;
    *ok = false;
    if (need && first + need <= end) {
        if (type == 2) {
            *color = wsap_vtcore_color_rgb((uint8_t)m->param[first], (uint8_t)m->param[first + 1],
                                           (uint8_t)m->param[first + 2]);
            *ok = true;
        } else if (m->param[first] >= 0 && m->param[first] <= 255) {
            *color = wsap_vtcore_color_index(m->param[first]);
            *ok = true;
        }
    }
    return end;
}

static void sgr(struct model *m)
{
    struct pen *p = &m->pen;
    if (m->nparam == 0) {
        pen_reset(p);
        return;
    }
    for (int i = 0, next; i < m->nparam; i = next) {
        int v = m->param[i];
        wsap_vtcore_color color;
        bool ok;
        next = sgr_group_end(m, i);
        switch (v) {
        case 0: pen_reset(p); break;
        case 1: p->attrs |= WSAP_VTCORE_ATTR_BOLD; break;
        case 2: p->attrs |= WSAP_VTCORE_ATTR_FAINT; break;
        case 3: p->attrs |= WSAP_VTCORE_ATTR_ITALIC; break;
        case 4: {
            int style = next > i + 1 ? m->param[i + 1] : 1;
            set_underline(&p->attrs, style);
            break;
        }
        case 5: case 6: p->attrs |= WSAP_VTCORE_ATTR_BLINK; break;
        case 7: p->inverse = true; break;
        case 8: p->attrs |= WSAP_VTCORE_ATTR_CONCEAL; break;
        case 9: p->attrs |= WSAP_VTCORE_ATTR_STRIKE; break;
        case 21: set_underline(&p->attrs, 2); break;
        case 22: p->attrs &= (uint16_t)~(WSAP_VTCORE_ATTR_BOLD | WSAP_VTCORE_ATTR_FAINT); break;
        case 23: p->attrs &= (uint16_t)~WSAP_VTCORE_ATTR_ITALIC; break;
        case 24: set_underline(&p->attrs, 0); break;
        case 25: p->attrs &= (uint16_t)~WSAP_VTCORE_ATTR_BLINK; break;
        case 27: p->inverse = false; break;
        case 28: p->attrs &= (uint16_t)~WSAP_VTCORE_ATTR_CONCEAL; break;
        case 29: p->attrs &= (uint16_t)~WSAP_VTCORE_ATTR_STRIKE; break;
        case 38: next = extended_color(m, i, &color, &ok); if (ok) p->fg = color; break;
        case 39: p->fg = WSAP_VTCORE_COLOR_FG; break;
        case 48: next = extended_color(m, i, &color, &ok); if (ok) p->bg = color; break;
        case 49: p->bg = WSAP_VTCORE_COLOR_BG; break;
        case 53: p->attrs |= WSAP_VTCORE_ATTR_OVERLINE; break;
        case 55: p->attrs &= (uint16_t)~WSAP_VTCORE_ATTR_OVERLINE; break;
        case 58: next = extended_color(m, i, &color, &ok); if (ok) p->ul = color; break;
        case 59: p->ul = 0; break;
        default:
            if (v >= 30 && v <= 37) p->fg = wsap_vtcore_color_index(v - 30);
            else if (v >= 40 && v <= 47) p->bg = wsap_vtcore_color_index(v - 40);
            else if (v >= 90 && v <= 97) p->fg = wsap_vtcore_color_index(v - 90 + 8);
            else if (v >= 100 && v <= 107) p->bg = wsap_vtcore_color_index(v - 100 + 8);
            break;
        }
    }
}

static void sgr_report(const struct model *m, char *out, size_t cap)
{
    const struct pen *p = &m->pen;
    size_t n = 0;
    out[0] = 0;
#define ADD(...) do { int k = snprintf(out + n, cap - n, __VA_ARGS__); if (k > 0) n += (size_t)k; } while (0)
    int ul = wsap_vtcore_attr_underline(p->attrs);
    if (!(p->attrs & (WSAP_VTCORE_ATTR_BOLD | WSAP_VTCORE_ATTR_FAINT | WSAP_VTCORE_ATTR_ITALIC | WSAP_VTCORE_ATTR_STRIKE |
                      WSAP_VTCORE_ATTR_OVERLINE | WSAP_VTCORE_ATTR_UNDERLINE_MASK |
                      WSAP_VTCORE_ATTR_BLINK | WSAP_VTCORE_ATTR_CONCEAL)) &&
        !p->inverse && p->fg == WSAP_VTCORE_COLOR_FG && p->bg == WSAP_VTCORE_COLOR_BG && !p->ul)
        return;
    ADD("0");
    if (p->attrs & WSAP_VTCORE_ATTR_BOLD) ADD(";1");
    if (p->attrs & WSAP_VTCORE_ATTR_FAINT) ADD(";2");
    if (p->attrs & WSAP_VTCORE_ATTR_ITALIC) ADD(";3");
    if (ul == 1) ADD(";4");
    else if (ul) ADD(";4:%d", ul);
    if (p->attrs & WSAP_VTCORE_ATTR_BLINK) ADD(";5");
    if (p->inverse) ADD(";7");
    if (p->attrs & WSAP_VTCORE_ATTR_CONCEAL) ADD(";8");
    if (p->attrs & WSAP_VTCORE_ATTR_STRIKE) ADD(";9");
    if (p->attrs & WSAP_VTCORE_ATTR_OVERLINE) ADD(";53");
    const wsap_vtcore_color colors[3] = { p->fg, p->bg, p->ul };
    const bool set[3] = { p->fg != WSAP_VTCORE_COLOR_FG, p->bg != WSAP_VTCORE_COLOR_BG, p->ul != 0 };
    for (int k = 0; k < 3; k++) {
        if (!set[k]) continue;
        int base = 30 + 10 * k;
        wsap_vtcore_color c = colors[k];
        if (wsap_vtcore_color_is_slot(c) && (c & 0x1FFu) < 256) {
            int i = (int)(c & 0xFFu);
            if (i < 16 && k < 2) ADD(";%d", i < 8 ? base + i : base + 60 + i - 8);
            else ADD(";%d:5:%d", base + 8, i);
        } else {
            ADD(";%d:2:%d:%d:%d", base + 8, (int)((c >> 16) & 0xff),
                (int)((c >> 8) & 0xff), (int)(c & 0xff));
        }
    }
#undef ADD
}

static void cara_cell(struct model *m, struct cell *c)
{
    bool reverse = false;
    if (m->nparam <= 4) {
        c->fg = WSAP_VTCORE_COLOR_FG;
        c->bg = WSAP_VTCORE_COLOR_BG;
        c->attrs &= WSAP_VTCORE_ATTR_EMOJI | WSAP_VTCORE_ATTR_TEXT | WSAP_VTCORE_ATTR_LINK;
        return;
    }
    for (int i = 4, next; i < m->nparam; i = next) {
        int v = m->param[i];
        wsap_vtcore_color color;
        bool ok;
        next = sgr_group_end(m, i);
        switch (v) {
        case 0:
            c->fg = WSAP_VTCORE_COLOR_FG;
            c->bg = WSAP_VTCORE_COLOR_BG;
            c->attrs &= WSAP_VTCORE_ATTR_EMOJI | WSAP_VTCORE_ATTR_TEXT | WSAP_VTCORE_ATTR_LINK;
            reverse = false;
            break;
        case 1: c->attrs |= WSAP_VTCORE_ATTR_BOLD; break;
        case 2: c->attrs |= WSAP_VTCORE_ATTR_FAINT; break;
        case 3: c->attrs |= WSAP_VTCORE_ATTR_ITALIC; break;
        case 4: {
            int style = next > i + 1 ? m->param[i + 1] : 1;
            set_underline(&c->attrs, style);
            break;
        }
        case 5: case 6: c->attrs |= WSAP_VTCORE_ATTR_BLINK; break;
        case 7: reverse = true; break;
        case 8: c->attrs |= WSAP_VTCORE_ATTR_CONCEAL; break;
        case 9: c->attrs |= WSAP_VTCORE_ATTR_STRIKE; break;
        case 25: c->attrs &= (uint16_t)~WSAP_VTCORE_ATTR_BLINK; break;
        case 28: c->attrs &= (uint16_t)~WSAP_VTCORE_ATTR_CONCEAL; break;
        case 21: set_underline(&c->attrs, 2); break;
        case 22: c->attrs &= (uint16_t)~(WSAP_VTCORE_ATTR_BOLD | WSAP_VTCORE_ATTR_FAINT); break;
        case 23: c->attrs &= (uint16_t)~WSAP_VTCORE_ATTR_ITALIC; break;
        case 24: set_underline(&c->attrs, 0); break;
        case 29: c->attrs &= (uint16_t)~WSAP_VTCORE_ATTR_STRIKE; break;
        case 38: next = extended_color(m, i, &color, &ok); if (ok) c->fg = color; break;
        case 39: c->fg = WSAP_VTCORE_COLOR_FG; break;
        case 48: next = extended_color(m, i, &color, &ok); if (ok) c->bg = color; break;
        case 49: c->bg = WSAP_VTCORE_COLOR_BG; break;
        case 53: c->attrs |= WSAP_VTCORE_ATTR_OVERLINE; break;
        case 55: c->attrs &= (uint16_t)~WSAP_VTCORE_ATTR_OVERLINE; break;
        case 58: next = extended_color(m, i, &color, &ok); break;
        default:
            if (v >= 30 && v <= 37) c->fg = wsap_vtcore_color_index(v - 30);
            else if (v >= 40 && v <= 47) c->bg = wsap_vtcore_color_index(v - 40);
            else if (v >= 90 && v <= 97) c->fg = wsap_vtcore_color_index(v - 90 + 8);
            else if (v >= 100 && v <= 107) c->bg = wsap_vtcore_color_index(v - 100 + 8);
            break;
        }
    }
    if (reverse) {
        wsap_vtcore_color t = c->fg;
        c->fg = c->bg;
        c->bg = t;
    }
}

static void cara_row(struct model *m, int y, int x0, int x1)
{
    struct row *r = m->scr[y];
    if (x0 > 0 && r->c[x0].width == 0) x0--;
    if (x1 + 1 < m->cols && r->c[x1].width == 2) x1++;
    fill_gap(r, x1 + 1);
    for (int x = x0; x <= x1; x++) cara_cell(m, &r->c[x]);
}

static int arg(const struct model *m, int i)
{
    return i < m->nparam ? m->param[i] : 0;
}

static int area_coord(const struct model *m, int i, int def, int first, int last)
{
    int v = arg(m, i);
    v = (v > 0 ? v : def) - 1;
    return v < last - first ? first + v : last;
}

/* The rectangle in parameters first to first + 3, in screen rows and
 * columns. Origin mode moves row 1 to the top margin and limits the rows to
 * the margins. */
static bool area(const struct model *m, int first, int *top, int *left, int *bottom, int *right)
{
    int row0 = top_limit(m), row1 = bottom_limit(m);
    *top = area_coord(m, first, 1, row0, row1);
    *left = area_coord(m, first + 1, 1, 0, m->cols - 1);
    *bottom = area_coord(m, first + 2, INT_MAX, row0, row1);
    *right = area_coord(m, first + 3, INT_MAX, 0, m->cols - 1);
    return *top <= *bottom && *left <= *right;
}

/* The columns of row y in an attribute change: the rectangle (DECSACE 2) or
 * the stream from the first cell to the last cell. */
static void area_span(const struct model *m, int y, int top, int left, int bottom, int right,
                      int *x0, int *x1)
{
    bool exact = m->decsace == 2;
    *x0 = exact || y == top ? left : 0;
    *x1 = exact || y == bottom ? right : m->cols - 1;
}

/* DECSERA: the erasable cells become spaces and keep their attributes. In
 * origin mode, rows count from the top margin. */
static void decsera(struct model *m)
{
    int top, left, bottom, right;
    if (!area(m, 0, &top, &left, &bottom, &right)) return;
    for (int y = top; y <= bottom; y++) {
        struct row *r = m->scr[y];
        int x0 = left, x1 = right;
        if (x0 >= r->len) continue;
        if (x1 >= r->len) x1 = r->len - 1;
        if (x0 > 0 && r->c[x0].width == 0) x0--;
        if (x1 + 1 < m->cols && x1 + 1 < r->len && r->c[x1].width == 2) x1++;
        for (int x = x0; x <= x1; x++) {
            struct cell *c = &r->c[x];
            if (c->prot) continue;
            c->cp = ' ';
            c->n = 1;
            c->width = 1;
            c->attrs &= (uint16_t)~(WSAP_VTCORE_ATTR_EMOJI | WSAP_VTCORE_ATTR_TEXT);
        }
    }
}

static void deccara(struct model *m)
{
    int top, left, bottom, right;
    if (!area(m, 0, &top, &left, &bottom, &right)) return;
    for (int y = top; y <= bottom; y++) {
        int x0, x1;
        area_span(m, y, top, left, bottom, right, &x0, &x1);
        cara_row(m, y, x0, x1);
    }
}

static void decrara(struct model *m)
{
    bool bold = false, ul = false, reverse = false;
    uint16_t toggle = 0;
    int end = m->nparam > 4 ? m->nparam : 5;
    for (int i = 4; i < end; i++) {
        int v = arg(m, i);
        if (v == 0 || v == 1) bold = !bold;
        if (v == 0 || v == 4) ul = !ul;
        if (v == 0 || v == 7) reverse = !reverse;
        if (v == 0 || v == 5) toggle ^= WSAP_VTCORE_ATTR_BLINK;
        if (v == 8) toggle ^= WSAP_VTCORE_ATTR_CONCEAL;
    }
    int top, left, bottom, right;
    if (!(bold || ul || reverse || toggle) || !area(m, 0, &top, &left, &bottom, &right)) return;
    for (int y = top; y <= bottom; y++) {
        int x0, x1;
        area_span(m, y, top, left, bottom, right, &x0, &x1);
        struct row *r = m->scr[y];
        if (x0 > 0 && r->c[x0].width == 0) x0--;
        if (x1 + 1 < m->cols && r->c[x1].width == 2) x1++;
        fill_gap(r, x1 + 1);
        for (int x = x0; x <= x1; x++) {
            struct cell *c = &r->c[x];
            if (bold) c->attrs ^= WSAP_VTCORE_ATTR_BOLD;
            c->attrs ^= toggle;
            if (ul) set_underline(&c->attrs, (c->attrs & WSAP_VTCORE_ATTR_UNDERLINE_MASK) ? 0 : 1);
            if (reverse) {
                wsap_vtcore_color t = c->fg;
                c->fg = c->bg;
                c->bg = t;
            }
        }
    }
}

static void decfra(struct model *m)
{
    int ch = arg(m, 0);
    if (!((ch >= 32 && ch <= 126) || (ch >= 160 && ch <= 255))) return;
    int top, left, bottom, right;
    if (!area(m, 1, &top, &left, &bottom, &right)) return;
    struct cell c = {
        .cp = (uint32_t)ch, .n = 1, .width = 1, .attrs = m->pen.attrs,
        .fg = m->pen.inverse ? m->pen.bg : m->pen.fg,
        .bg = m->pen.inverse ? m->pen.fg : m->pen.bg,
    };
    for (int y = top; y <= bottom; y++) {
        struct row *r = m->scr[y];
        split_edges(m, r, left, right + 1);
        for (int x = left; x <= right; x++) r->c[x] = c;
        if (r->len < right + 1) r->len = right + 1;
    }
}

static void decera(struct model *m)
{
    int top, left, bottom, right;
    if (!area(m, 0, &top, &left, &bottom, &right)) return;
    for (int y = top; y <= bottom; y++) erase_cells(m, y, left, right + 1);
}

/* Copy the whole source first, then write the destination. A source cell
 * after the end of its row is blank, and it does not make the destination
 * row longer. */
static void deccra(struct model *m)
{
    int top, left, bottom, right;
    if (!area(m, 0, &top, &left, &bottom, &right)) return;
    int row1 = bottom_limit(m), col1 = m->cols - 1;
    int dt = area_coord(m, 5, 1, top_limit(m), row1);
    int dl = area_coord(m, 6, 1, 0, col1);
    int h = bottom - top + 1, w = right - left + 1;
    if (h > row1 - dt + 1) h = row1 - dt + 1;
    if (w > col1 - dl + 1) w = col1 - dl + 1;
    struct cell *copy = malloc((size_t)h * (size_t)w * sizeof(*copy));
    int *ext = malloc((size_t)h * sizeof(*ext));
    if (!copy || !ext) abort();
    for (int i = 0; i < h; i++) {
        const struct row *r = m->scr[top + i];
        int e = r->len - left;
        ext[i] = e < 0 ? 0 : e > w ? w : e;
        memcpy(copy + (size_t)i * (size_t)w, r->c + left, (size_t)ext[i] * sizeof(*copy));
    }
    int x0 = (int)dl;
    for (int i = 0; i < h; i++) {
        struct row *r = m->scr[dt + i];
        int old_len = r->len, e = ext[i];
        split_edges(m, r, x0, x0 + w);
        memcpy(r->c + x0, copy + (size_t)i * (size_t)w, (size_t)e * sizeof(*copy));
        for (int x = x0 + e; x < x0 + w; x++) r->c[x] = default_blank();
        r->has_wide_or_pad = true;
        if (old_len <= x0 + w) r->len = e > 0 ? x0 + e : old_len < x0 ? old_len : x0;
        if (r->len < old_len) r->wrapped = false;
        repair_row(m, r, x0 - 1, x0 + w + 1);
    }
    free(copy);
    free(ext);
}

static void free_rows(struct row **rows, int n)
{
    if (!rows) return;
    for (int i = 0; i < n; i++) free(rows[i]);
    free(rows);
}

static struct row **rows_new(int n, int cols)
{
    struct row **rows = calloc((size_t)n, sizeof(*rows));
    if (!rows) abort();
    for (int i = 0; i < n; i++) rows[i] = row_new(cols);
    return rows;
}

static void copy_resized_row(struct row *n, const struct row *r, int old_cols, int cols)
{
    int keep = old_cols < cols ? old_cols : cols;
    memcpy(n->c, r->c, (size_t)keep * sizeof(struct cell));
    n->len = r->len < cols ? r->len : cols;
    if (cols > 1 && cols < old_cols && n->c[cols - 1].width == 2)
        n->c[cols - 1] = blank(n->c[cols - 1].fg, n->c[cols - 1].bg);
    if (old_cols == 1 && cols > 1 && n->c[0].width == 2) {
        n->c[1] = continuation(n->c[0]);
        n->len = 2;
    }
    n->wrapped = r->wrapped;
    n->size = r->size;
    n->no_pad = r->no_pad;
    n->mark = r->mark;
    n->has_wide_or_pad = r->has_wide_or_pad || (old_cols == 1 && cols > 1 && n->c[0].width == 2);
}

struct reflow {
    struct model *m;
    int cols, rows;
    struct row **out;
    int count, cap;
    struct row *cur;
    int x;
    bool cursor_set, saved_set, prompt_set;
    int cursor_x, cursor_y, saved_x, saved_y, prompt;
    bool pending;
    /* The line size for the row that the next reflow_end_row call finishes. */
    uint8_t size;
    /* The row that the next reflow_end_row call finishes must not get blank
     * padding in the history. */
    bool no_pad;
    /* The mark of the row that the next end finishes. mark_next holds a mark
     * until the next append places it on the row that it starts. */
    bool mark, mark_next;
};

static void reflow_end_row(struct reflow *r, bool wrapped)
{
    if (!r->cur) r->cur = row_alloc(r->m, r->cols);
    r->cur->len = r->x > r->cols ? r->cols : r->x;
    r->cur->wrapped = wrapped;
    r->cur->size = r->size;
    r->cur->no_pad = r->no_pad;
    r->size = 0;
    r->no_pad = false;
    r->cur->mark = r->mark;
    r->mark = false;
    if (r->count == r->cap) {
        r->cap = r->cap ? r->cap * 2 : 64;
        r->out = realloc(r->out, (size_t)r->cap * sizeof(*r->out));
        if (!r->out) abort();
    }
    r->out[r->count++] = r->cur;
    r->cur = NULL;
    r->x = 0;
}

static void reflow_place_mark(struct reflow *r)
{
    if (r->mark_next) {
        r->mark = true;
        r->mark_next = false;
    }
}

static struct cell *reflow_dst(struct reflow *r)
{
    if (!r->cur) r->cur = row_alloc(r->m, r->cols);
    return r->cur->c;
}

static void reflow_append(struct reflow *r, const struct cell *cells, int len,
                          int cursor, int saved)
{
    for (int i = 0; i < len;) {
        const struct cell *c = &cells[i];
        if (c->pad || c->width == 0) {
            int at = c->pad ? r->x : r->x - 1;
            if (cursor == i) {
                r->cursor_x = at < 0 ? 0 : at;
                r->cursor_y = r->count;
                r->cursor_set = true;
                r->pending = false;
            }
            if (saved == i) {
                r->saved_x = at < 0 ? 0 : at;
                r->saved_y = r->count;
                r->saved_set = true;
            }
            i++;
            continue;
        }
        int n = c->width == 2 && r->cols > 1 ? 2 : 1;
        if (r->x + n > r->cols) {
            if (r->x < r->cols) {
                reflow_dst(r)[r->x] = default_blank();
                reflow_dst(r)[r->x].pad = true;
                r->cur->has_wide_or_pad = true;
                r->x++;
            }
            reflow_end_row(r, true);
        }
        if (cursor == i) {
            r->cursor_x = r->x;
            r->cursor_y = r->count;
            r->cursor_set = true;
            r->pending = false;
        }
        if (saved == i) {
            r->saved_x = r->x;
            r->saved_y = r->count;
            r->saved_set = true;
        }
        struct cell *dst = reflow_dst(r);
        dst[r->x] = *c;
        if (n == 2) {
            dst[r->x + 1] = continuation(*c);
            r->cur->has_wide_or_pad = true;
        } else if (c->width != 1) {
            r->cur->has_wide_or_pad = true;
        }
        r->x += n;
        i++;
    }
    if (cursor == len) {
        r->cursor_y = r->count;
        r->cursor_x = r->x == r->cols ? r->cols - 1 : r->x;
        r->pending = r->x == r->cols;
        r->cursor_set = true;
    }
    if (saved == len) {
        r->saved_y = r->count;
        r->saved_x = r->x == r->cols ? r->cols - 1 : r->x;
        r->saved_set = true;
    }
}

static void hist_reflow_tail(struct model *m)
{
    if (m->hist_len <= 0)
        return;
    int start = m->hist_len - 1;
    while (start > 0 && m->hist[start - 1]->wrapped)
        start--;

    bool line_open = m->hist[m->hist_len - 1]->wrapped;
    /* A newly pushed row that already fits m->cols needs no reflow when it
     * starts a line or follows a full wrapped row without a trailing wrap pad. */
    struct row *src = m->hist[m->hist_len - 1];
    bool prev_full = start == m->hist_len - 1;
    if (!prev_full && src->len > 0) {
        const struct row *prev = m->hist[m->hist_len - 2];
        prev_full = prev->len == m->cols && !prev->no_pad && !prev->c[m->cols - 1].pad;
    }
    if (prev_full && src->len <= m->cols &&
        (!line_open || src->len == m->cols || src->no_pad)) {
        bool simple = true;
        if (src->has_wide_or_pad) {
            for (int x = 0; x < src->len; x++) {
                uint8_t w = src->c[x].width;
                if (src->c[x].pad ||
                    (w == 0 && (x == 0 || src->c[x - 1].width != 2)) ||
                    (w == 2 && m->cols > 1 && (x + 1 >= m->cols || src->c[x + 1].width != 0))) {
                    simple = false;
                    break;
                }
            }
        }
        if (simple) {
            if (!line_open)
                src->no_pad = false;
            return;
        }
    }
    struct reflow rf = { .m = m, .cols = m->cols, .rows = m->rows };
    bool no_pad = false;
    for (int i = start; i < m->hist_len; i++) {
        const struct row *src = m->hist[i];
        /* A normal short wrapped row gets blank padding. A row that borders a
         * double-size row keeps its length: the cells after it are not text. */
        int len = src->wrapped && src->len < m->cols && !src->no_pad ? m->cols : src->len;
        no_pad |= src->no_pad;
        if (src->mark)
            rf.mark_next = true;
        reflow_place_mark(&rf);
        reflow_append(&rf, src->c, len, -1, -1);
    }
    if (rf.x || rf.count == 0)
        reflow_end_row(&rf, false);
    free(rf.cur);

    if (line_open) {
        struct row *last = rf.out[rf.count - 1];
        last->wrapped = true;
        if (no_pad) {
            last->no_pad = true;
        } else if (last->len < m->cols) {
            for (int x = last->len; x < m->cols; x++) {
                last->c[x] = default_blank();
                last->c[x].pad = true;
            }
            last->has_wide_or_pad = true;
            last->len = m->cols;
        }
    }

    for (int i = start; i < m->hist_len; i++)
        row_recycle(m, m->hist[i], m->cols);
    m->hist_len = start;
    while (m->hist_len + rf.count > m->hist_cap) {
        m->hist_cap = m->hist_cap ? m->hist_cap * 2 : 64;
        m->hist = realloc(m->hist, (size_t)m->hist_cap * sizeof(*m->hist));
        if (!m->hist) abort();
    }
    for (int i = 0; i < rf.count; i++)
        m->hist[m->hist_len++] = rf.out[i];
    free(rf.out);
}

static void reflow(struct model *m, int cols, int rows)
{
    int old_cols = m->cols, old_rows = m->rows;
    int active = old_rows;
    while (active > m->y + 1 && active > m->saved.y + 1 &&
           !m->scr[active - 1]->len && !m->scr[active - 1]->wrapped &&
           !m->scr[active - 1]->size && !m->scr[active - 1]->mark)
        active--;
    struct reflow r = { .cols = cols, .rows = rows };
    if (!m->prompt_ends) m->prompt = -1;
    int total_in = m->hist_len + active;
    struct cell *line = malloc(((size_t)old_cols + (size_t)m->saved.x + 2) * sizeof(*line));
    if (!line) abort();
    for (int i = 0; i < total_in; i++) {
        int y = i - m->hist_len;
        const struct row *src = i < m->hist_len ? m->hist[i] : m->scr[y];
        int len = src->len;
        bool wrapped = src->wrapped;
        if (src->mark)
            r.mark_next = true;
        bool keep_row = m->prompt >= 0 && y >= m->prompt;
        if (keep_row || src->size) {
            if (r.x) reflow_end_row(&r, !keep_row);
            reflow_place_mark(&r);
            if (y == m->prompt) {
                r.prompt = r.count;
                r.prompt_set = true;
            }
            if (y == m->y) {
                r.cursor_y = r.count;
                r.cursor_x = m->x < cols ? m->x : cols - 1;
                r.pending = false;
                r.cursor_set = true;
            }
            if (y == m->saved.y) {
                r.saved_y = r.count;
                r.saved_x = m->saved.x < cols ? m->saved.x : cols - 1;
                r.saved_set = true;
            }
            int keep = len > cols ? cols : len;
            memcpy(reflow_dst(&r), src->c, (size_t)keep * sizeof(struct cell));
            r.cur->has_wide_or_pad = src->has_wide_or_pad;
            r.x = keep;
            r.size = src->size;
            r.no_pad = src->size != 0;
            reflow_end_row(&r, wrapped);
            continue;
        }
        /* A normal row that was full at the old width gets blank padding. A
         * row that a double-size line shortened keeps its length: the cells
         * after it are not text. */
        if (wrapped && len < old_cols && !src->no_pad) len = old_cols;
        if (y == m->y && len < m->x + m->pending) len = m->x + m->pending;
        if (y == m->saved.y && len <= m->saved.x) len = m->saved.x + 1;
        for (int x = 0; x < len; x++)
            line[x] = x < old_cols ? src->c[x] : default_blank();
        reflow_append(&r, line, len, y == m->y ? m->x + m->pending : -1,
                      y == m->saved.y ? m->saved.x : -1);
        if (!wrapped || i + 1 == total_in) {
            r.no_pad = src->no_pad;
            reflow_end_row(&r, false);
        }
    }
    free(line);
    if (r.x) reflow_end_row(&r, false);
    free(r.cur);

    int visible = rows - (cols > old_cols ? old_rows - active : 0);
    if (visible < 1) visible = 1;
    int start = r.count > visible ? r.count - visible : 0;
    if (start > r.cursor_y) start = r.cursor_y;
    int history = start;
    if (KNOWN_HISTORY_COUNTS_ROWS) {
        if (history > m->limit) history = m->limit;
    } else {
        int lines = 0;
        int first = start;
        for (int i = start - 1; i >= 0; i--) {
            if (i == start - 1 || !r.out[i]->wrapped) {
                if (lines == m->limit) {
                    first = i + 1;
                    break;
                }
                lines++;
            }
            if (i == 0) first = 0;
        }
        history = start - first;
    }

    wsap_vtcore_hist_clear(m);
    row_pool_clear(m);
    m->cols = cols;
    for (int i = start - history; i < start; i++) {
        hist_push(m, r.out[i]);
        r.out[i] = NULL;
    }
    free_rows(m->scr, old_rows);
    m->scr = calloc((size_t)rows, sizeof(*m->scr));
    if (!m->scr) abort();
    for (int y = 0; y < rows; y++) {
        if (start + y < r.count) {
            m->scr[y] = r.out[start + y];
            r.out[start + y] = NULL;
        } else {
            m->scr[y] = row_new(cols);
        }
    }
    for (int i = 0; i < r.count; i++) free(r.out[i]);
    free(r.out);

    m->rows = rows;
    m->x = r.cursor_x < cols ? r.cursor_x : cols - 1;
    m->y = r.cursor_y - start;
    m->pending = r.pending && m->autowrap;
    m->overwrite = false;
    clamp_cursor(m);
    if (m->prompt >= 0) {
        if (!r.prompt_set || r.prompt - start >= rows) m->prompt = -1;
        else m->prompt = r.prompt > start ? r.prompt - start : 0;
    }
    if (r.saved_set && r.saved_y - start < rows) {
        m->saved.x = r.saved_x < cols ? r.saved_x : cols - 1;
        m->saved.y = r.saved_y < start ? 0 : r.saved_y - start;
    } else {
        m->saved.y = rows - 1;
    }
    if (m->saved.x >= cols) m->saved.x = cols - 1;
    if (m->saved.y >= rows) m->saved.y = rows - 1;
    if (m->saved.x < row_last(m, m->scr[m->saved.y])) {
        if (m->saved.pending) m->saved.x++;
        m->saved.pending = m->saved.overwrite = false;
    }
}

static void resize_plain(struct model *m, int cols, int rows)
{
    int old_cols = m->cols, old_rows = m->rows;
    if (cols != old_cols) {
        row_pool_clear(m);
        for (int y = 0; y < old_rows; y++) {
            struct row *n = row_new(cols);
            copy_resized_row(n, m->scr[y], old_cols, cols);
            free(m->scr[y]);
            m->scr[y] = n;
        }
        m->cols = cols;
    }
    if (rows < old_rows && m->y >= rows) {
        int shift = m->y - rows + 1;
        for (int i = 0; i < shift; i++) scroll_up_full(m);
        m->y -= shift;
        m->saved.y = m->saved.y >= shift ? m->saved.y - shift : 0;
    }
    if (rows != old_rows) {
        int pull = 0;
        if (rows > old_rows && !m->alternate)
            pull = m->hist_len < rows - old_rows ? m->hist_len : rows - old_rows;
        struct row **scr = calloc((size_t)rows, sizeof(*scr));
        if (!scr) abort();
        int y = 0;
        for (int i = 0; i < pull; i++) scr[y++] = m->hist[m->hist_len - pull + i];
        for (int i = 0; i < old_rows; i++) {
            if (y < rows) scr[y++] = m->scr[i];
            else free(m->scr[i]);
        }
        int first_new = y;
        while (y < rows) scr[y++] = row_new(cols);
        free(m->scr);
        m->scr = scr;
        m->rows = rows;
        for (y = first_new; y < rows; y++) erase_row(m, y);
        m->hist_len -= pull;
        m->hist_lines = 0;
        for (int i = 0; i < m->hist_len; i++)
            if (i == 0 || !m->hist[i - 1]->wrapped)
                m->hist_lines++;
        m->y += pull;
        m->saved.y += pull;
        if (m->prompt >= 0) m->prompt += pull;
    }
    if (!m->alternate && m->prompt >= rows) m->prompt = -1;
    if (cols != old_cols) m->pending = m->overwrite = false;
    if (m->x >= cols) m->x = cols - 1;
    if (m->y >= rows) m->y = rows - 1;
    if (m->saved.x >= cols) m->saved.x = cols - 1;
    if (m->saved.y >= rows) m->saved.y = rows - 1;
    clamp_cursor(m);
}

static bool resize(struct model *m, int cols, int rows)
{
    if (cols > WSAP_VTCORE_MAX_COLS) return false;
    if (cols == m->cols && rows == m->rows) return true;
    if (cols > MAX_TABS) return false;
    m->top = 0;
    m->bottom = rows - 1;
    if (cols != m->cols && !m->alternate)
        reflow(m, cols, rows);
    else
        resize_plain(m, cols, rows);
    return true;
}

static void set_alternate(struct model *m, bool on, int mode)
{
    if (m->alternate == on) return;
    struct row **other = m->inactive;
    int cols = m->inactive_cols, rows = m->inactive_rows;
    m->inactive = m->scr;
    m->inactive_cols = m->cols;
    m->inactive_rows = m->rows;
    struct saved saved = m->saved;
    m->saved = m->other_saved;
    m->other_saved = saved;
    if (on) {
        m->normal_cursor = save_cursor(m);
        m->normal_style = m->style;
        m->normal_blink = m->blink;
        m->normal_blink_mode = m->blink_mode;
        if (other && mode != 1049 && cols == m->cols && rows == m->rows) {
            m->scr = other;
        } else {
            m->scr = rows_new(m->rows, m->cols);
            if (other && mode != 1049) {
                for (int y = 0; y < rows && y < m->rows; y++)
                    copy_resized_row(m->scr[y], other[y], cols, m->cols);
            }
            free_rows(other, rows);
        }
        m->alternate = true;
    } else {
        struct saved now = save_cursor(m);
        m->scr = other;
        m->cols = cols;
        m->rows = rows;
        m->alternate = false;
        m->style = m->normal_style;
        m->blink = m->normal_blink;
        m->blink_mode = m->normal_blink_mode;
        m->x = m->normal_cursor.x;
        m->y = m->normal_cursor.y;
        m->pending = m->normal_cursor.pending;
        m->overwrite = m->normal_cursor.overwrite;
        if (m->inactive_cols != m->cols || m->inactive_rows != m->rows)
            resize(m, m->inactive_cols, m->inactive_rows);
        if (mode == 1049) {
            m->pen = m->normal_cursor.pen;
            m->origin = m->normal_cursor.origin;
            memcpy(m->g, m->normal_cursor.g, sizeof(m->g));
            m->gl = m->normal_cursor.gl;
            m->gr = m->normal_cursor.gr;
        } else {
            m->x = now.x < m->cols ? now.x : m->cols - 1;
            m->y = now.y < m->rows ? now.y : m->rows - 1;
            m->pending = now.pending;
            m->overwrite = now.overwrite;
        }
        clamp_cursor(m);
        if (mode == 1047) {
            free_rows(m->inactive, m->inactive_rows);
            m->inactive = NULL;
        }
    }
}

static void soft_reset(struct model *m)
{
    m->saved = m->other_saved = initial_saved();
    m->app_cursor = m->app_keypad = m->backarrow = false;
    m->insert = m->origin = m->reverse = m->lnm = false;
    m->focus = m->sync = false;
    m->revwrap = m->revwrap2 = false;
    m->mouse = m->mouse_enc = 0;
    m->bracketed = false;
    m->autowrap = m->visible = true;
    m->blink = true;
    m->blink_mode = false;
    m->style = WSAP_VTCORE_CURSOR_BLOCK;
    m->top = 0;
    m->bottom = m->rows - 1;
    m->decsace = 0;
    memset(m->keyboard, 0, sizeof(m->keyboard));
    pen_reset(&m->pen);
    m->pen.prot = false;
    m->g[0] = m->g[1] = m->g[2] = m->g[3] = 'B';
    m->gl = m->ss = 0;
    m->gr = 2;
}

static void full_reset(struct model *m)
{
    set_alternate(m, false, 1049);
    free_rows(m->inactive, m->inactive_rows);
    m->inactive = NULL;
    wsap_vtcore_hist_clear(m);
    m->clusters_len = 0;
    soft_reset(m);
    m->x = m->y = 0;
    m->pending = m->overwrite = false;
    m->last_n = 0;
    m->nrcs = false;
    m->prompt = -1;
    m->shell_marks = m->prompt_ends = false;
    memset(m->xtsaved, 0, sizeof(m->xtsaved));
    tabs_default(m);
    for (int y = 0; y < m->rows; y++) erase_row(m, y);
}

static int mode_get(const struct model *m, int mode, bool priv)
{
    if (!priv) {
        if (mode == 4) return m->insert;
        if (mode == 20) return m->lnm;
        if (mode == 12) return 3;
        return -1;
    }
    switch (mode) {
    case 2: case 1046: case 2027: return 3;
    case 45: return m->revwrap;
    case 66: return m->app_keypad;
    case 1007: return m->alt_scroll;
    case 1045: return m->revwrap2;
    case 1048: return 0;
    case 1: return m->app_cursor;
    case 12: return m->blink_mode;
    case 25: return m->visible;
    case 42: return m->nrcs;
    case 67: return m->backarrow;
    case 1004: return m->focus;
    case 2004: return m->bracketed;
    case 2026: return m->sync;
    case 5: return m->reverse;
    case 6: return m->origin;
    case 7: return m->autowrap;
    case 47: case 1047: case 1049: return m->alternate;
    case 69: return 0;
    case 9: case 1000: case 1002: case 1003: return m->mouse == mode;
    case 1005: case 1006: case 1015: case 1016: return m->mouse_enc == mode;
    default: return -1;
    }
}

static void mode_set(struct model *m, int mode, bool on, bool priv)
{
    if (!priv) {
        if (mode == 4) m->insert = on;
        else if (mode == 20) m->lnm = on;
        return;
    }
    switch (mode) {
    case 45: m->revwrap = on; break;
    case 66: m->app_keypad = on; break;
    case 1007: m->alt_scroll = on; break;
    case 1045: m->revwrap2 = on; break;
    case 1: m->app_cursor = on; break;
    case 12: m->blink_mode = on; break;
    case 25: m->visible = on; break;
    case 42: m->nrcs = on; break;
    case 67: m->backarrow = on; break;
    case 1004: m->focus = on; break;
    case 2004: m->bracketed = on; break;
    case 2026: m->sync = on; break;
    case 5: m->reverse = on; break;
    case 6:
        m->origin = on;
        move_to(m, 0, on ? m->top : 0);
        break;
    case 7:
        m->autowrap = on;
        m->pending = m->overwrite = false;
        break;
    case 1048:
        if (on) m->saved = save_cursor(m);
        else restore_cursor(m, &m->saved);
        break;
    case 47: case 1047: case 1049:
        set_alternate(m, on, mode);
        break;
    case 9: case 1000: case 1002: case 1003:
        m->mouse = on ? mode : 0;
        break;
    case 1005: case 1006: case 1015: case 1016:
        m->mouse_enc = on ? mode : 0;
        break;
    default:
        break;
    }
}

/* XTSAVE and XTRESTORE. Mode 1048 saves and restores the cursor. */
static void save_modes(struct model *m, bool save)
{
    for (int i = 0; i < m->nparam; i++) {
        int mode = m->param[i], value = mode_get(m, mode, true);
        if (mode < 0 || mode >= XTSAVE_MODES)
            continue;
        if (save && (value == 0 || value == 1)) {
            if (mode == 1048) m->saved = save_cursor(m);
            bit_set(m->xtsaved, mode, true);
            bit_set(m->xtsave, mode, value != 0);
        } else if (!save && bit_get(m->xtsaved, mode) &&
                   (mode == 1048 || value != (int)bit_get(m->xtsave, mode))) {
            mode_set(m, mode, bit_get(m->xtsave, mode), true);
        }
    }
}

static int count(const struct model *m)
{
    return m->param[0] > 0 ? m->param[0] : 1;
}

static bool csi_allowed(const struct model *m, unsigned char final)
{
    char prefix = m->prefix, inter = m->inter;
    if (final == 'm') return !prefix && !inter;
    if (final == 'H' || final == 'f') return !prefix && !inter && !m->sub;
    if (inter) {
        bool plain = (final == 'q' && inter == ' ') || (final == 'q' && inter == '"') ||
                     (final == 'p' && inter == '!') || (final == 'x' && inter == '*') ||
                     ((final == '@' || final == 'A') && inter == ' ') ||
                     ((final == '}' || final == '~') && inter == '\'') ||
                     ((final == 'x' || final == 'z' || final == 'v' || final == 't' || final == '{') &&
                      inter == '$');
        if (plain) {
            if (prefix || m->sub) return false;
        } else if (final == 'p' && inter == '$') {
            if (m->sub) return false;
        } else if (final == 'r' && inter == '$') {
            if (prefix) return false;
        } else {
            return false;
        }
    }
    if (prefix &&
        final != 'u' &&
        !(final == 'c' && (prefix == '>' || prefix == '=')) &&
        !(final == 'q' && prefix == '>' && !inter) &&
        !(final == 'p' && inter == '$' && prefix == '?') &&
        !(final == 'W' && prefix == '?') &&
        !(final == 'n' && prefix == '?') &&
        !((final == 's' || final == 'r') && prefix == '?') &&
        !((final == 'J' || final == 'K') && prefix == '?') &&
        !((final == 'h' || final == 'l') && prefix == '?'))
        return false;
    if (m->sub && !(inter == '$' && final == 'r')) return false;
    return true;
}

static void keyboard_csi(struct model *m)
{
    if (m->nparam > (m->prefix == '=' ? 2 : 1)) return;
    struct keyboard *k = &m->keyboard[m->alternate];
    unsigned flags = (unsigned)m->param[0] & 31;
    if (m->prefix == '?') {
        reply(m, "\033[?%uu", k->flags);
    } else if (m->prefix == '>') {
        if (k->depth == 32) {
            memmove(k->saved, k->saved + 1, sizeof(k->saved) - sizeof(k->saved[0]));
            k->depth--;
        }
        k->saved[k->depth++] = k->flags;
        k->flags = flags;
    } else if (m->prefix == '<') {
        unsigned n = (unsigned)count(m);
        if (n > k->depth) {
            k->depth = 0;
            k->flags = 0;
        } else {
            k->depth -= n;
            k->flags = k->saved[k->depth];
        }
    } else if (m->prefix == '=') {
        int mode = m->nparam > 1 && m->param[1] ? m->param[1] : 1;
        if (mode == 1) k->flags = flags;
        else if (mode == 2) k->flags |= flags;
        else if (mode == 3) k->flags &= ~flags;
    }
}

static void csi_dispatch(struct model *m, unsigned char final)
{
    if (!csi_allowed(m, final)) return;
    int n = count(m);
    switch (final) {
    case 'm': sgr(m); break;
    case 'H': case 'f': {
        long y = (long)(m->param[0] > 0 ? m->param[0] - 1 : 0) + top_limit(m);
        if (y > bottom_limit(m)) y = bottom_limit(m);
        long x = m->nparam > 1 && m->param[1] > 0 ? m->param[1] - 1 : 0;
        move_to(m, (int)(x > m->cols - 1 ? m->cols - 1 : x), (int)y);
        break;
    }
    case 'r': {
        if (m->inter == '$') {
            deccara(m);
            break;
        }
        if (m->prefix == '?') {
            save_modes(m, false);
            break;
        }
        int top = n - 1;
        int bottom = m->nparam > 1 && m->param[1] ? m->param[1] - 1 : m->rows - 1;
        if (bottom >= m->rows) bottom = m->rows - 1;
        if (top < bottom) {
            m->top = top;
            m->bottom = bottom;
            move_to(m, 0, m->origin ? top : 0);
        }
        break;
    }
    case 'L': case 'M':
        if (m->y < m->top || m->y > m->bottom) break;
        scroll_region(m, m->y, m->bottom, n, final == 'L', false);
        move_to(m, 0, m->y);
        break;
    case 'S': case 'T':
        if (m->nparam > 1) break;
        scroll_region(m, m->top, m->bottom, n, final == 'T', true);
        break;
    case 'd': {
        long y = (long)n - 1 + top_limit(m);
        move_to(m, m->x, (int)(y > bottom_limit(m) ? bottom_limit(m) : y));
        break;
    }
    case 'b': {
        int times = n > m->cols * m->rows ? m->cols * m->rows : n;
        for (int i = 0; i < times && m->last_n; i++)
            put_glyph(m, m->last, m->last_n, m->pen.attrs);
        break;
    }
    case 'A':
        if (m->inter == ' ') shift_cols(m, 0, n, true);
        else move_v(m, -n, false);
        break;
    case 'B': move_v(m, n, false); break;
    case 'e': {
        int step = n < m->rows ? n : m->rows;
        int y = m->y + step;
        if (m->origin) {
            if (y < m->top) y = m->top;
            if (y > m->bottom) y = m->bottom;
        }
        move_to(m, m->x, y);
        break;
    }
    case 'E': move_v(m, n, true); break;
    case 'F': move_v(m, -n, true); break;
    case 'a': case 'C': move_h(m, n); break;
    case 'D': cursor_back(m, n); break;
    case 'G': case '`': {
        long x = (long)n - 1;
        move_to(m, (int)(x > m->cols - 1 ? m->cols - 1 : x), m->y);
        break;
    }
    case 's':
        if (!m->prefix) m->saved = save_cursor(m);
        else if (m->prefix == '?') save_modes(m, true);
        break;
    case 'u':
        if (!m->prefix) restore_cursor(m, &m->saved);
        else keyboard_csi(m);
        break;
    case 'I': case 'Z': {
        int before = m->x;
        int times = n > m->cols ? m->cols : n, dir = final == 'I' ? 1 : -1;
        while (times-- > 0) {
            int x = m->x + dir;
            while (x > 0 && x < m->cols - 1 && !bit_get(m->tabs, x)) x += dir;
            m->x = x < 0 ? 0 : x >= m->cols ? m->cols - 1 : x;
        }
        clamp_cursor(m);
        if (m->x != before) m->pending = m->overwrite = false;
        break;
    }
    case 'g':
        if (m->param[0] == 0) bit_set(m->tabs, m->x, false);
        else if (m->param[0] == 3) memset(m->tabs, 0, sizeof(m->tabs));
        break;
    case 'W':
        if (m->prefix == '?' && m->param[0] == 5) tabs_default(m);
        break;
    case 'n':
        if (m->prefix == '?' && m->param[0] == 6)
            reply(m, "\033[?%d;%d;1R", m->y - top_limit(m) + 1, m->x + 1);
        if (m->prefix) break;
        if (m->param[0] == 5) reply(m, "\033[0n");
        else if (m->param[0] == 6) reply(m, "\033[%d;%dR", m->y - top_limit(m) + 1, m->x + 1);
        break;
    case 'J':
        if (m->param[0] != 3) m->pending = m->overwrite = false;
        if (m->prefix) erase_display_selective(m, m->param[0]);
        else erase_display(m, m->param[0]);
        break;
    case 'K':
        m->pending = m->overwrite = false;
        if (m->prefix) erase_line_selective(m, m->param[0]);
        else erase_line(m, m->param[0]);
        break;
    case '{':
        if (m->inter == '$') decsera(m);
        break;
    case 'X': {
        m->pending = m->overwrite = false;
        int k = n > m->cols - m->x ? m->cols - m->x : n;
        erase_cells(m, m->y, m->x, m->x + k);
        break;
    }
    case 'x':
        if (m->inter == '*') m->decsace = m->param[0];
        else if (m->inter == '$') decfra(m);
        break;
    case 'z':
        if (m->inter == '$') decera(m);
        break;
    case 'v':
        if (m->inter == '$') deccra(m);
        break;
    case '}': case '~':
        if (m->inter == '\'' && m->y >= m->top && m->y <= m->bottom)
            shift_cols(m, m->x, n, final == '}');
        break;
    case 'P': m->pending = m->overwrite = false; delete_chars(m, n); break;
    case '@':
        if (m->inter == ' ') {
            shift_cols(m, 0, n, false);
            break;
        }
        m->pending = m->overwrite = false;
        insert_chars(m, n);
        break;
    case 'c':
        if (m->prefix == '>') reply(m, "\033[>0;10000;0c");
        else if (!m->prefix && m->param[0] == 0) reply(m, "\033[?64;6;9;15;21;22;28;52c");
        else if (m->prefix == '=' && m->param[0] == 0) reply(m, "\033P!|00000000\033\\");
        break;
    case 't':
        if (m->inter == '$') {
            decrara(m);
            break;
        }
        /* The model has no cell size, so pixel reports give zero. */
        if (m->prefix) break;
        if (m->param[0] == 14 || m->param[0] == 16) reply(m, "\033[%d;0;0t", m->param[0] - 10);
        else if (m->param[0] == 18 || m->param[0] == 19)
            reply(m, "\033[%d;%d;%dt", m->param[0] - 10, m->rows, m->cols);
        break;
    case 'h': case 'l':
        for (int i = 0; i < m->nparam; i++)
            mode_set(m, m->param[i], final == 'h', m->prefix == '?');
        break;
    case 'q':
        if (m->prefix == '>' && !m->inter && (!m->nparam || !m->param[0])) {
            reply(m, "\033P>|%s\033\\", m->name);
        } else if (!m->prefix && m->inter == ' ') {
            int ps = m->nparam ? m->param[0] : 0;
            if (ps == 0) {
                m->style = WSAP_VTCORE_CURSOR_BLOCK;
                m->blink = true;
            } else if (ps <= 6) {
                m->style = ps < 3 ? WSAP_VTCORE_CURSOR_BLOCK : ps < 5 ? WSAP_VTCORE_CURSOR_UNDERLINE
                                                               : WSAP_VTCORE_CURSOR_BAR;
                m->blink = ps & 1;
            }
        } else if (!m->prefix && m->inter == '"') {
            if (m->param[0] == 1) m->pen.prot = true;
            else if (m->param[0] == 0 || m->param[0] == 2) m->pen.prot = false;
        }
        break;
    case 'p':
        if (m->inter == '!') {
            soft_reset(m);
        } else if (m->inter == '$' && m->nparam >= 1) {
            int set = mode_get(m, m->param[0], m->prefix == '?');
            reply(m, "\033[%s%d;%d$y", m->prefix == '?' ? "?" : "", m->param[0],
                  set < 0 ? 0 : set ? set : 2);
        }
        break;
    default:
        break;
    }
}

/* OSC 133;A with a k option other than k=i is a secondary prompt. The
 * options start after "133;A;". */
static const char *osc_shell_option(const char *s, size_t len, const char *key, size_t *out_len)
{
    if (len > STR_KEEP)
        len = STR_KEEP;
    size_t k = strlen(key);
    for (size_t i = 6; i < len;) {
        size_t end = i;
        while (end < len && s[end] != ';')
            end++;
        size_t n = end - i;
        if (n > k && !memcmp(s + i, key, k) && s[i + k] == '=') {
            *out_len = n - k - 1;
            return s + i + k + 1;
        }
        i = end + 1;
    }
    return NULL;
}

static void osc_finish(struct model *m)
{
    const char *s = m->str;
    size_t len = m->str_len;
    if (!m->alternate && len >= 5 && !strncmp(s, "133;", 4) &&
        (len == 5 || s[5] == ';')) {
        if (s[4] == 'A') {
            size_t vlen = 0;
            const char *v = osc_shell_option(s, len, "k", &vlen);
            if (v && !(vlen == 1 && *v == 'i')) {
                if (m->prompt >= 0)
                    m->prompt = m->y;
                return;
            }
            v = osc_shell_option(s, len, "redraw", &vlen);
            m->prompt = v && !(vlen == 1 && *v == '1') ? -1 : m->y;
            m->prompt_ends = m->shell_marks;
            m->shell_marks = false;
            m->scr[m->y]->mark = true;
        } else if (s[4] == 'B') {
            m->shell_marks = m->prompt_ends = true;
        } else if (s[4] == 'C') {
            m->prompt = -1;
            m->shell_marks = true;
            m->scr[m->y]->mark = true;
        } else if (s[4] == 'D') {
            m->prompt = -1;
            m->shell_marks = true;
        }
    }
}

static void dcs_finish(struct model *m)
{
    const char *s = m->str;
    size_t len = m->str_len;
    if (len < 2 || s[0] != '$' || s[1] != 'q') return;
    const char *spec = s + 2;
    size_t n = len - 2;
    char body[256];
    if (n == 2 && !memcmp(spec, " q", 2)) {
        int shape = m->style == WSAP_VTCORE_CURSOR_BLOCK ? (m->blink ? 1 : 2)
                  : m->style == WSAP_VTCORE_CURSOR_UNDERLINE ? (m->blink ? 3 : 4)
                  : (m->blink ? 5 : 6);
        reply(m, "\033P1$r%d q\033\\", shape);
    } else if (n == 1 && spec[0] == 'm') {
        sgr_report(m, body, sizeof(body));
        reply(m, "\033P1$r%sm\033\\", body);
    } else if (n == 1 && spec[0] == 'r') {
        reply(m, "\033P1$r%d;%dr\033\\", m->top + 1, m->bottom + 1);
    } else if (n == 1 && spec[0] == 's') {
        reply(m, "\033P1$r%d;%ds\033\\", 1, m->cols);
    } else if (n == 1 && spec[0] == 't') {
        reply(m, "\033P1$r%dt\033\\", m->rows);
    } else if (n == 2 && !memcmp(spec, "\"p", 2)) {
        reply(m, "\033P1$r64;1\"p\033\\");
    } else if (n == 2 && !memcmp(spec, "\"q", 2)) {
        reply(m, "\033P1$r%d\"q\033\\", m->pen.prot ? 1 : 0);
    } else if (n == 2 && !memcmp(spec, "$|", 2)) {
        reply(m, "\033P1$r%d$|\033\\", m->cols);
    } else if (n == 2 && !memcmp(spec, "$}", 2)) {
        reply(m, "\033P1$r0$}\033\\");
    } else if (n == 2 && !memcmp(spec, "$~", 2)) {
        reply(m, "\033P1$r0$~\033\\");
    } else if (n == 2 && !memcmp(spec, "*x", 2)) {
        reply(m, "\033P1$r%d*x\033\\", m->decsace);
    } else if (n == 2 && !memcmp(spec, "*|", 2)) {
        reply(m, "\033P1$r%d*|\033\\", m->rows);
    } else {
        reply(m, "\033P0$r\033\\");
    }
}

static void str_add(struct model *m, unsigned char c)
{
    if (m->str_len < STR_KEEP) m->str[m->str_len] = (char)c;
    m->str_len++;
}

static void str_finish(struct model *m)
{
    if (m->str_kind == OSC) osc_finish(m);
    else if (m->str_kind == DCS) dcs_finish(m);
    m->str_len = 0;
}

static void esc_begin(struct model *m)
{
    m->esc_inter[0] = m->esc_inter[1] = 0;
    m->state = ESC;
}

static void esc_dispatch(struct model *m, unsigned char ch)
{
    m->state = GROUND;
    switch (ch) {
    case '=': m->app_keypad = true; break;
    case '>': m->app_keypad = false; break;
    case 'H': bit_set(m->tabs, m->x, true); break;
    case 'c': full_reset(m); break;
    case '[':
        m->state = CSI;
        m->nparam = 0;
        m->param[0] = 0;
        m->sub = 0;
        m->prefix = m->inter = 0;
        m->csi_phase = 0;
        break;
    case ']': m->state = STR; m->str_kind = OSC; m->str_len = 0; break;
    case 'P': m->state = STR; m->str_kind = DCS; m->str_len = 0; break;
    case '_': case '^': case 'X': m->state = STR; m->str_kind = IGNORE; m->str_len = 0; break;
    case 'n': m->gl = 2; break;
    case 'o': m->gl = 3; break;
    case '~': m->gr = 1; break;
    case '}': m->gr = 2; break;
    case '|': m->gr = 3; break;
    case 'N': m->ss = 2; break;
    case 'O': m->ss = 3; break;
    case 'D': case 'E':
        m->pending = m->overwrite = false;
        line_feed(m);
        if (ch == 'E') m->x = 0;
        break;
    case 'M':
        m->pending = m->overwrite = false;
        reverse_index(m);
        break;
    case '6':
        if (m->x == 0) shift_cols(m, 0, 1, true);
        else move_h(m, -1);
        break;
    case '9':
        if (m->x == m->cols - 1) shift_cols(m, 0, 1, false);
        else move_h(m, 1);
        break;
    case '7': m->saved = save_cursor(m); break;
    case '8': restore_cursor(m, &m->saved); break;
    default: break;
    }
}

static void esc_inter_dispatch(struct model *m, unsigned char ch)
{
    static const char slots[] = "()*+-./";
    const char *d = strchr(slots, m->esc_inter[0]);
    m->state = GROUND;
    if (d) {
        int i = (int)(d - slots);
        int set = scs_set(m, i >= 4, m->esc_inter[1], (char)ch);
        if (set) m->g[i >= 4 ? i - 3 : i] = set;
    } else if (m->esc_inter[0] == '#' && !m->esc_inter[1]) {
        if (ch >= '3' && ch <= '6') {
            static const uint8_t sizes[] = {
                WSAP_VTCORE_LINE_DOUBLE_TOP, WSAP_VTCORE_LINE_DOUBLE_BOTTOM,
                WSAP_VTCORE_LINE_SINGLE, WSAP_VTCORE_LINE_DOUBLE_WIDTH,
            };
            struct row *row = m->scr[m->y];
            row->size = sizes[ch - '3'];
            row->no_pad = false;
            clamp_cursor(m);
        } else if (ch == '8') {
            m->top = 0;
            m->bottom = m->rows - 1;
            for (int y = 0; y < m->rows; y++) {
                struct row *r = m->scr[y];
                for (int x = 0; x < m->cols; x++) {
                    r->c[x] = default_blank();
                    r->c[x].cp = 'E';
                }
                r->len = m->cols;
                r->wrapped = false;
                r->size = WSAP_VTCORE_LINE_SINGLE;
                r->no_pad = false;
            }
            move_to(m, 0, 0);
        }
    }
}

static void utf8_interrupt(struct model *m)
{
    if (m->need) {
        m->need = 0;
        print_cp(m, 0xFFFD);
    }
}

static void control(struct model *m, unsigned char c)
{
    switch (c) {
    case 0x1b: esc_begin(m); break;
    case '\n': case 0x0b: case 0x0c:
        m->pending = m->overwrite = false;
        line_feed(m);
        if (m->lnm || (m->flags & WSAP_VTCORE_FEED_ONLCR)) m->x = 0;
        break;
    case '\r': m->pending = m->overwrite = false; m->x = 0; break;
    case '\b':
        cursor_back(m, 1);
        break;
    case '\t': {
        int before = m->x;
        int x = m->x + 1;
        while (x < m->cols - 1 && !bit_get(m->tabs, x)) x++;
        m->x = x < m->cols ? x : m->cols - 1;
        clamp_cursor(m);
        if (m->x != before) m->pending = m->overwrite = false;
        break;
    }
    case 0x0e: m->gl = 1; break;
    case 0x0f: m->gl = 0; break;
    default: break;
    }
}

static void ground(struct model *m, unsigned char c)
{
    if (c < 0x20 || c == 0x7f) {
        utf8_interrupt(m);
        m->after_prepend = false;
        if (c < 0x20) control(m, c);
        return;
    }
    if (m->need) {
        if (c >= m->lo && c <= m->hi) {
            m->acc = m->acc << 6 | (c & 0x3fu);
            m->lo = 0x80;
            m->hi = 0xbf;
            if (--m->need == 0) print_cp(m, m->acc);
            return;
        }
        utf8_interrupt(m);
    }
    if (c < 0x80) {
        print_cp(m, c);
        return;
    }
    m->lo = 0x80;
    m->hi = 0xbf;
    if (c >= 0xc2 && c <= 0xdf) { m->need = 1; m->acc = c & 0x1fu; }
    else if (c == 0xe0) { m->need = 2; m->acc = c & 0x0fu; m->lo = 0xa0; }
    else if (c == 0xed) { m->need = 2; m->acc = c & 0x0fu; m->hi = 0x9f; }
    else if (c >= 0xe1 && c <= 0xef) { m->need = 2; m->acc = c & 0x0fu; }
    else if (c == 0xf0) { m->need = 3; m->acc = c & 0x07u; m->lo = 0x90; }
    else if (c == 0xf4) { m->need = 3; m->acc = c & 0x07u; m->hi = 0x8f; }
    else if (c >= 0xf1 && c <= 0xf3) { m->need = 3; m->acc = c & 0x07u; }
    else print_cp(m, 0xFFFD);
}

static void csi_byte(struct model *m, unsigned char c)
{
    if (c == 0x7f) return;
    if (c >= 0x40) {
        if (m->csi_phase != 3) csi_dispatch(m, c);
        m->state = GROUND;
        return;
    }
    if (m->csi_phase == 3) return;
    if (c >= '0' && c <= ';') {
        if (m->csi_phase == 4) return;
        if (m->csi_phase == 2) {
            m->csi_phase = 3;
            return;
        }
        m->csi_phase = 1;
        if (!m->nparam) m->nparam = 1;
        int *p = &m->param[m->nparam - 1];
        if (c <= '9') {
            int digit = c - '0';
            *p = *p < 214748364 || (*p == 214748364 && digit <= 7) ? *p * 10 + digit : 0x7fffffff;
        } else {
            if (m->nparam == (int)(sizeof(m->param) / sizeof(m->param[0]))) {
                m->csi_phase = 4;
                return;
            }
            if (c == ':') m->sub |= 1u << m->nparam;
            m->param[m->nparam++] = 0;
        }
    } else if (c >= '<') {
        if (m->csi_phase != 0 || m->prefix) m->csi_phase = 3;
        else m->prefix = (char)c;
    } else {
        if (m->csi_phase == 2) {
            m->csi_phase = 3;
        } else {
            m->csi_phase = 2;
            m->inter = (char)c;
        }
    }
}

static bool osc_linux_palette(struct model *m, unsigned char c)
{
    if (m->str_len > 7)
        return false;
    char first = m->str_len ? m->str[0] : (char)c;
    if (first == 'R') {
        if (m->str_len != 0)
            return false;
        m->str_len = 0;
        m->state = GROUND;
        return true;
    }
    if (first != 'P')
        return false;
    if (m->str_len > 0) {
        if (!isxdigit(c))
            return false;
        for (size_t i = 1; i < m->str_len; i++) {
            if (!isxdigit((unsigned char)m->str[i]))
                return false;
        }
    }
    str_add(m, c);
    if (m->str_len == 8) {
        m->str_len = 0;
        m->state = GROUND;
    }
    return true;
}

static void feed_byte(struct model *m, unsigned char c)
{
    if (c >= 0x80 && m->state != GROUND && m->state != STR) {
        m->state = GROUND;
        ground(m, c);
        return;
    }
    switch (m->state) {
    case GROUND:
        ground(m, c);
        break;
    case ESC:
    case ESC_INTER:
        if (c == 0x18 || c == 0x1a) {
            m->state = GROUND;
        } else if (c < 0x20) {
            ground(m, c);
        } else if (c < 0x30) {
            m->esc_inter[1] = m->esc_inter[1] ? 0x7f : m->esc_inter[0] ? (char)c : 0;
            if (!m->esc_inter[0])
                m->esc_inter[0] = (char)c;
            m->state = ESC_INTER;
        } else if (c != 0x7f) {
            if (m->state == ESC)
                esc_dispatch(m, c);
            else
                esc_inter_dispatch(m, c);
        }
        break;
    case CSI:
        if (c == 0x1b) esc_begin(m);
        else if (c == 0x18 || c == 0x1a) m->state = GROUND;
        else if (c < 0x20) control(m, c);
        else csi_byte(m, c);
        break;
    case STR:
        if (m->str_kind == IGNORE) {
            if (c == 0x07 || c == 0x18 || c == 0x1a) m->state = GROUND;
            else if (c == 0x1b) m->state = STR_ESC;
            break;
        }
        if (m->str_kind == OSC && osc_linux_palette(m, c))
            break;
        if (c == 0x07) {
            str_finish(m);
            m->state = GROUND;
        } else if (c == 0x1b) {
            m->state = STR_ESC;
        } else if (c == 0x18 || c == 0x1a) {
            m->str_len = 0;
            m->state = GROUND;
        } else if (c < 0x20) {
            if (m->str_kind == DCS)
                str_add(m, c);
        } else {
            str_add(m, c);
        }
        break;
    case STR_ESC:
        if (m->str_kind == IGNORE) {
            if (c == '\\' || c == 0x07 || c == 0x18 || c == 0x1a) {
                m->state = GROUND;
            } else {
                esc_begin(m);
                feed_byte(m, c);
            }
            break;
        }
        if (c == '\\') {
            str_finish(m);
            m->state = GROUND;
        } else {
            m->str_len = 0;
            esc_begin(m);
            feed_byte(m, c);
        }
        break;
    }
}

struct model *model_new(struct wsap_vtcore_vector2i size, int history, const char *name)
{
    struct model *m = calloc(1, sizeof(*m));
    if (!m) abort();
    snprintf(m->name, sizeof(m->name), "%s", name && *name ? name : "wsap_vtcore");
    m->cols = size.x < 1 ? 80 : size.x;
    m->rows = size.y < 1 ? 24 : size.y;
    m->limit = history_limit(history);
    m->scr = rows_new(m->rows, m->cols);
    m->autowrap = m->visible = m->blink = true;
    m->style = WSAP_VTCORE_CURSOR_BLOCK;
    m->bottom = m->rows - 1;
    m->g[0] = m->g[1] = m->g[2] = m->g[3] = 'B';
    m->gr = 2;
    m->saved = m->other_saved = initial_saved();
    m->prompt = -1;
    pen_reset(&m->pen);
    tabs_default(m);
    (void)KNOWN_HISTORY_COUNTS_ROWS;
    return m;
}

void model_free(struct model *m)
{
    if (!m) return;
    free_rows(m->scr, m->rows);
    free_rows(m->inactive, m->inactive_rows);
    wsap_vtcore_hist_clear(m);
    row_pool_clear(m);
    free(m->hist);
    free(m->clusters);
    free(m->reply);
    free(m->out_buf);
    free(m);
}

void model_feed(struct model *m, const char *s, size_t len, unsigned flags)
{
    m->flags = flags;
    for (size_t i = 0; i < len;) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 0x20 && c < 0x7f && m->state == GROUND && !m->need &&
            !m->after_prepend && !m->insert && !m->ss && m->g[m->gl] == 'B' &&
            !m->pending) {
            struct row *r = m->scr[m->y];
            int limit = m->cols - 1;
            int x = m->x;
            if (!r->size && x < limit) {
                struct cell tpl = {
                    .cp = 0, .n = 1, .width = 1, .attrs = m->pen.attrs,
                    .fg = m->pen.inverse ? m->pen.bg : m->pen.fg,
                    .bg = m->pen.inverse ? m->pen.fg : m->pen.bg,
                    .ul = m->pen.ul, .pad = false, .prot = m->pen.prot,
                };
                uint32_t last_cp = 0;
                if (x >= r->len || !r->has_wide_or_pad) {
                    while (i < len && x < limit) {
                        unsigned char ch = (unsigned char)s[i];
                        if (ch < 0x20 || ch >= 0x7f)
                            break;
                        tpl.cp = ch;
                        r->c[x++] = tpl;
                        last_cp = ch;
                        i++;
                    }
                } else {
                    while (i < len && x < limit) {
                        unsigned char ch = (unsigned char)s[i];
                        if (ch < 0x20 || ch >= 0x7f)
                            break;
                        if (x < r->len && (r->c[x].width != 1 ||
                                           (x + 1 < r->len && r->c[x + 1].width == 0)))
                            break;
                        tpl.cp = ch;
                        r->c[x++] = tpl;
                        last_cp = ch;
                        i++;
                    }
                }
                if (last_cp) {
                    m->x = x;
                    m->overwrite = false;
                    if (x > r->len) r->len = x;
                    m->last[0] = last_cp;
                    m->last_n = 1;
                    continue;
                }
            }
        }
        feed_byte(m, c);
        i++;
    }
}

bool model_resize(struct model *m, struct wsap_vtcore_vector2i size)
{
    if (size.x < 1 || size.y < 1) return false;
    bool changed = size.x != m->cols || size.y != m->rows;
    if (!resize(m, size.x, size.y)) return false;
    if (changed) m->sync = false;
    return true;
}

struct wsap_vtcore_vector2i model_size(const struct model *m)
{
    return (struct wsap_vtcore_vector2i){ .x = m->cols, .y = m->rows };
}

int model_history(const struct model *m)
{
    return m->alternate ? 0 : m->hist_len;
}

const struct model_cell *model_row(const struct model *m, int row)
{
    int hist = model_history(m);
    int total = hist + m->rows;
    if (row < 0 || row >= total) return NULL;

    struct model *mm = (struct model *)m;
    const struct row *r = row < hist ? m->hist[row] : m->scr[row - hist];
    if (mm->out_cols != m->cols || total > mm->out_cap) {
        int cap = mm->out_cols == m->cols && mm->out_cap ? mm->out_cap : 16;
        while (cap < total) {
            if (cap > INT_MAX / 2) abort();
            cap *= 2;
        }
        struct model_cell *buf = realloc(mm->out_buf, (size_t)cap * (size_t)m->cols * sizeof(*buf));
        if (!buf) abort();
        mm->out_buf = buf;
        mm->out_cap = cap;
        mm->out_cols = m->cols;
    }
    struct model_cell *out = mm->out_buf + (size_t)row * (size_t)m->cols;
    int shown = r->size ? visible_len(r, m->cols) : m->cols;
    for (int x = 0; x < shown; x++) {
        const struct cell *c = &r->c[x];
        struct model_cell *o = &out[x];
        if (c->n > 1)
            memcpy(o->cp, m->clusters + c->cp, (size_t)c->n * sizeof(o->cp[0]));
        else
            o->cp[0] = c->n ? c->cp : 0;
        o->n = c->n;
        o->width = c->width;
        o->attrs = c->attrs;
        o->fg = c->fg;
        o->bg = c->bg;
        o->ul = c->ul;
        o->pad = c->pad;
    }
    for (int x = shown; x < m->cols; x++) {
        struct model_cell *o = &out[x];
        o->cp[0] = ' ';
        o->n = 1;
        o->width = 1;
        o->attrs = 0;
        o->fg = WSAP_VTCORE_COLOR_FG;
        o->bg = WSAP_VTCORE_COLOR_BG;
        o->ul = 0;
        o->pad = false;
    }
    return out;
}

enum wsap_vtcore_line_size model_row_size(const struct model *m, int row)
{
    int hist = model_history(m);
    if (row < hist || row - hist >= m->rows) return WSAP_VTCORE_LINE_SINGLE;
    return (enum wsap_vtcore_line_size)m->scr[row - hist]->size;
}

struct wsap_vtcore_cursor model_cursor(const struct model *m)
{
    return (struct wsap_vtcore_cursor){
        .pos = { .x = m->x, .y = m->y },
        .style = (enum wsap_vtcore_cursor_style)m->style,
        .visible = m->visible,
        .blink = m->blink || m->blink_mode,
    };
}

struct wsap_vtcore_modes model_modes(const struct model *m)
{
    return (struct wsap_vtcore_modes){
        .keyboard = m->keyboard[m->alternate].flags,
        .mouse = (enum wsap_vtcore_mouse)m->mouse,
        .mouse_encoding = (enum wsap_vtcore_mouse_encoding)m->mouse_enc,
        .app_cursor = m->app_cursor,
        .app_keypad = m->app_keypad,
        .backarrow_bs = m->backarrow,
        .bracketed_paste = m->bracketed,
        .focus_events = m->focus,
        .alternate = m->alternate,
        .reverse_video = m->reverse,
        .synchronized = m->sync,
        .alternate_scroll = m->alt_scroll,
        .newline = m->lnm,
    };
}

const char *model_replies(const struct model *m, size_t *len)
{
    *len = m->reply_len;
    return m->reply ? m->reply : "";
}

void model_take_replies(struct model *m)
{
    m->reply_len = 0;
}
