#include "compat.h"
#include "core.h"
#include "kernels.h"
#include "run.h"
#include "screen.h"
#include "escape.h"
#include "palette.h"
#include "unicode/grapheme.h"
#include "unicode/unicode.h"
#include "text.h"
#include "unicode/utf8.h"
#include <stdio.h>
#include <string.h>

static inline void emit_codepoint(struct wsap_vtcore *t, uint32_t cp, int klass, uint16_t flags)
{
    /* UTF-8 text cannot carry C1 controls. */
    if (cp >= 0x80 && cp <= 0x9f)
        return;
    if (WSAP_VTCORE_EXPECT(t->translate, 0)) {
        uint32_t mapped = wsap_vtcore_charset_map(t, cp);
        if (mapped != cp) {
            cp = mapped;
            klass = -1;
        }
    }
    sc_print_cell(t, cp, klass, flags);
}

static inline void emit_decoded(struct wsap_vtcore *t, uint32_t cp, uint16_t flags)
{
    int klass = wsap_vtcore_text_class(cp);
    bool joined = wsap_vtcore_sc_extend_cluster(t, cp, klass);
    t->after_prepend = cp >= 0x600 && wsap_vtcore_text_prepend(cp);
    if (!joined && (klass != 0 || t->after_prepend))
        emit_codepoint(t, cp, klass, flags);
}

void wsap_vtcore_text_utf8_interrupt(struct wsap_vtcore *t)
{
    if (WSAP_VTCORE_EXPECT(t->utf8_state != WSAP_VTCORE_UTF8_ACCEPT, 0)) {
        t->utf8_state = WSAP_VTCORE_UTF8_ACCEPT;
        emit_decoded(t, 0xFFFD, wsap_vtcore_current_flags(t));
    }
    t->after_prepend = false;
}

void wsap_vtcore_text_ground(struct wsap_vtcore *t, unsigned char ch)
{
    if (ch >= 0x20 && ch < 0x7f && t->utf8_state == WSAP_VTCORE_UTF8_ACCEPT) {
        if (t->after_prepend)
            emit_decoded(t, ch, wsap_vtcore_current_flags(t));
        else
            emit_codepoint(t, ch, 1, wsap_vtcore_current_flags(t));
        return;
    }

    if (ch < 0x20 || ch == 0x7f)
        wsap_vtcore_text_utf8_interrupt(t);

    if (WSAP_VTCORE_EXPECT(ch == 0x1b, 0)) {
        wsap_vtcore_escape_begin(t);
    } else if (ch == '\n' || ch == 0x0b || ch == 0x0c) {
        sc_linefeed(t, 1);
        if (wsap_vtcore_lnm(t)) sc_cr(t);
    } else if (ch == '\r') {
        sc_cr(t);
    } else if (ch == '\b') {
        if (WSAP_VTCORE_EXPECT(sc_reverse_wrap(t), 0)) {
            wsap_vtcore_sc_cursor_back(t, 1);
            return;
        }
        t->edge = EDGE_NONE;
        if (t->cursor_x > lr_left_limit(t))
            t->cursor_x--;
        raw_row(t, t->cursor_y)->version++;
    } else if (ch == '\t') {
        wsap_vtcore_sc_tab(t, 1);
    } else if (ch == 0x07) {
        if (t->cb.bell)
            t->cb.bell(t->cb.ud);
    } else if (ch == 0x0e || ch == 0x0f) {
        wsap_vtcore_charset_shift(t, ch);
    } else if (ch >= 0x20 && ch != 0x7f) {
        uint32_t before = t->utf8_state;
        uint32_t st = wsap_vtcore_utf8_decode(&t->utf8_state, &t->utf8_codep, ch);
        if (st == WSAP_VTCORE_UTF8_ACCEPT) {
            emit_decoded(t, t->utf8_codep, wsap_vtcore_current_flags(t));
        } else if (st == WSAP_VTCORE_UTF8_REJECT) {
            t->utf8_state = WSAP_VTCORE_UTF8_ACCEPT;
            emit_decoded(t, 0xFFFD, wsap_vtcore_current_flags(t));
            if (before != WSAP_VTCORE_UTF8_ACCEPT)
                wsap_vtcore_text_ground(t, ch);
        }
    }
}

/* The bulk line paths also run with autowrap off, and they take only lines
 * that fit the width. The wrapped-run stream in
 * wsap_vtcore_sc_bulk_ascii_lines still requires autowrap. */
static inline bool can_stream_bottom(const struct wsap_vtcore *t)
{
    return t->state == ST_GROUND && !t->translate && !t->insert_mode &&
           !t->lr_partial &&
           t->utf8_state == WSAP_VTCORE_UTF8_ACCEPT && !t->inverse &&
           t->scroll_top == 0 && t->scroll_bottom == t->rows - 1 &&
           t->cursor_y == t->rows - 1 &&
           !t->alternate && t->sb_capacity > 0 && using_default_colors(t) &&
           (!t->graphics_receive || !(wsap_vtcore_row(t, t->cursor_y)->uid & GRAPHICS_ROW_BIT));
}

static inline bool try_text_run(struct wsap_vtcore *t, const char *buf, size_t len,
                                size_t *idx)
{
    size_t i = *idx;
    if (t->edge == EDGE_WRAP || i + 4 > len ||
        ((unsigned char)buf[i] >= 0x80 &&
         ((unsigned char)buf[i] < 0xc2 || (unsigned char)buf[i] > 0xf4)) ||
        (t->cursor_x != 0 && needs_cluster_context(t->last_char)))
        return false;
    if (t->cursor_x != 0 &&
        t->cursor_x != wsap_vtcore_row(t, t->cursor_y)->len)
        return false;
    if ((unsigned char)buf[i] >= 0x80) {
        uint32_t cp;
        int bytes = wsap_vtcore_utf8_decode_one(buf + i, len - i, &cp);
        if (!bytes || wsap_vtcore_text_class(cp) <= 0)
            return false;
    }
    if (WSAP_VTCORE_EXPECT(can_stream_bottom(t), 1) && !wsap_vtcore_flags_pad(t) &&
        t->cursor_x == 0 && len - i >= 256) {
        struct srow *raw = raw_row(t, t->cursor_y);
        if (raw->len == 0 && !(raw->flags & (RF_LINE_SIZE | RF_MARKS))) {
            size_t done = wsap_vtcore_sc_bulk_utf8_lines(t, buf + i, len - i);
            if (done > 0) {
                *idx = i + done - 1;
                return true;
            }
        }
    }
    struct text_pen pen = wsap_vtcore_text_pen(t);
    bool wrote = false;
    uint32_t pending_cps[WSAP_VTCORE_GRAPHEME_MAX_LEN];
    int pending_clen = 0;
    uint32_t cur_last = t->cursor_x == 0 ? 0 : t->last_char;
    do {
        struct srow *text = t->insert_mode || t->lr_partial ? NULL : text_append_row(t);
        if (text) {
            int x = t->cursor_x, avail = t->cols - x;
            int out_cap = (int)TEXT_ROW_BYTES(t->scr.stride) - text->text.text_len;
            int clen = 0;
            struct text_run_bytes r = wsap_vtcore_text_run_bytes(
                text->text.text + text->text.text_len, out_cap,
                buf + i, (int)(len - i), avail, cur_last, &t->text_width,
                pending_cps, &clen);
            if (!r.bytes)
                break;
            wrote = true;
            sc_graphics_overwrite(t, text, x, t->cursor_y, r.cols);
            text_commit(text, r.out, r.chars, r.cols,
                        (uint8_t)((r.narrow ? HLINE_NARROW : 0) |
                                  (r.wide ? HLINE_HAS_WIDE : 0) |
                                  (r.has_cluster ? HLINE_HAS_CLUSTER : 0)),
                        pen);
            pending_clen = clen;
            if (!clen)
                t->last_char = r.last;
            cur_last = clen ? 0 : r.last;
            sc_text_advance(t, x, r.cols, avail);
            i += (size_t)r.bytes;
        } else {
            struct span span = sc_span_begin(t, t->cols);
            if (span.avail < 2)
                break;
            struct text_run_result r = wsap_vtcore_text_run(span.cells, buf + i, (int)(len - i),
                                                     span.avail, pen.fg, pen.bg, pen.sl, cur_last,
                                                     &t->text_width);
            if (!r.bytes)
                break;
            wrote = true;
            pending_clen = 0;
            cur_last = r.last;
            sc_graphics_overwrite(t, span.row, span.x, t->cursor_y, r.cols);
            sc_span_end(t, &span, r.cols, r.wide ? RF_WIDE : 0, r.last);
            i += (size_t)r.bytes;
        }
        bool newline = false;
        if (i < len && buf[i] == '\r') {
            sc_cr(t);
            i++;
            if (i < len && buf[i] == '\n') {
                sc_linefeed(t, 1);
                i++;
                newline = true;
            }
        } else if (i < len && buf[i] == '\n') {
            sc_linefeed(t, 1);
            if (wsap_vtcore_lnm(t)) sc_cr(t);
            i++;
            newline = true;
        }
        bool fresh_line = newline && t->cursor_x == 0;
        if (fresh_line && WSAP_VTCORE_EXPECT(can_stream_bottom(t), 1) &&
            !wsap_vtcore_flags_pad(t) && len - i >= 256) {
            struct srow *raw = raw_row(t, t->cursor_y);
            if (raw->len == 0 && !(raw->flags & (RF_LINE_SIZE | RF_MARKS))) {
                if (pending_clen > 1) {
                    t->last_char = wsap_vtcore_gstore_intern(t->gstore, pending_cps, pending_clen);
                    pending_clen = 0;
                }
                size_t done = wsap_vtcore_sc_bulk_utf8_lines(t, buf + i, len - i);
                if (done > 0) {
                    i += done;
                    break;
                }
            }
        }
        if (!newline || i + 4 > len || t->edge == EDGE_WRAP ||
            (!fresh_line && (pending_clen > 1 || needs_cluster_context(t->last_char))) ||
            (t->cursor_x != 0 &&
             t->cursor_x != wsap_vtcore_row(t, t->cursor_y)->len))
            break;
        if (fresh_line)
            cur_last = 0;
    } while (true);
    if (pending_clen > 1)
        t->last_char = wsap_vtcore_gstore_intern(t->gstore, pending_cps, pending_clen);
    if (wrote) *idx = i - 1;
    return wrote;
}

/* Per-byte dispatch metadata for try_random_ground:
 *   bits 0..15: code point (c for printable ASCII, 0xFFFD for invalid/UTF lead, 0 for skip)
 *   bit  16:    adv (1 = writes 1 narrow cell, 0 = ignored byte)
 *   bits 17..18: rare_mask (0 = always fast, 1 = rare iff next byte is 0x80..0xBF,
 *                           3 = always rare active C0) */
#define RL_SKIP  0u
#define RL_CTRL  (3u << 17)
#define RL_FFFD  (0xFFFDu | (1u << 16))
#define RL_UTF   (0xFFFDu | (1u << 16) | (1u << 17))
#define RL_A(x)  ((uint32_t)(x) | (1u << 16))

static const uint32_t rand_ground_lut[256] = {
    /* 0x00..0x0F: 0x07..0x0F are active C0 controls. */
    RL_SKIP, RL_SKIP, RL_SKIP, RL_SKIP, RL_SKIP, RL_SKIP, RL_SKIP, RL_CTRL,
    RL_CTRL, RL_CTRL, RL_CTRL, RL_CTRL, RL_CTRL, RL_CTRL, RL_CTRL, RL_CTRL,
    /* 0x10..0x1F: 0x1B is ESC. */
    RL_SKIP, RL_SKIP, RL_SKIP, RL_SKIP, RL_SKIP, RL_SKIP, RL_SKIP, RL_SKIP,
    RL_SKIP, RL_SKIP, RL_SKIP, RL_CTRL, RL_SKIP, RL_SKIP, RL_SKIP, RL_SKIP,
    /* 0x20..0x7E: printable ASCII; 0x7F is DEL (ignored). */
    RL_A(0x20), RL_A(0x21), RL_A(0x22), RL_A(0x23), RL_A(0x24), RL_A(0x25), RL_A(0x26), RL_A(0x27),
    RL_A(0x28), RL_A(0x29), RL_A(0x2a), RL_A(0x2b), RL_A(0x2c), RL_A(0x2d), RL_A(0x2e), RL_A(0x2f),
    RL_A(0x30), RL_A(0x31), RL_A(0x32), RL_A(0x33), RL_A(0x34), RL_A(0x35), RL_A(0x36), RL_A(0x37),
    RL_A(0x38), RL_A(0x39), RL_A(0x3a), RL_A(0x3b), RL_A(0x3c), RL_A(0x3d), RL_A(0x3e), RL_A(0x3f),
    RL_A(0x40), RL_A(0x41), RL_A(0x42), RL_A(0x43), RL_A(0x44), RL_A(0x45), RL_A(0x46), RL_A(0x47),
    RL_A(0x48), RL_A(0x49), RL_A(0x4a), RL_A(0x4b), RL_A(0x4c), RL_A(0x4d), RL_A(0x4e), RL_A(0x4f),
    RL_A(0x50), RL_A(0x51), RL_A(0x52), RL_A(0x53), RL_A(0x54), RL_A(0x55), RL_A(0x56), RL_A(0x57),
    RL_A(0x58), RL_A(0x59), RL_A(0x5a), RL_A(0x5b), RL_A(0x5c), RL_A(0x5d), RL_A(0x5e), RL_A(0x5f),
    RL_A(0x60), RL_A(0x61), RL_A(0x62), RL_A(0x63), RL_A(0x64), RL_A(0x65), RL_A(0x66), RL_A(0x67),
    RL_A(0x68), RL_A(0x69), RL_A(0x6a), RL_A(0x6b), RL_A(0x6c), RL_A(0x6d), RL_A(0x6e), RL_A(0x6f),
    RL_A(0x70), RL_A(0x71), RL_A(0x72), RL_A(0x73), RL_A(0x74), RL_A(0x75), RL_A(0x76), RL_A(0x77),
    RL_A(0x78), RL_A(0x79), RL_A(0x7a), RL_A(0x7b), RL_A(0x7c), RL_A(0x7d), RL_A(0x7e), RL_SKIP,
    /* 0x80..0xC1: invalid UTF-8 lead bytes -> 0xFFFD. */
    RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD,
    RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD,
    RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD,
    RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD,
    RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD,
    RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD,
    RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD,
    RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD,
    RL_FFFD, RL_FFFD,
    /* 0xC2..0xF4: valid UTF-8 lead bytes (fast 0xFFFD unless next byte is 0x80..0xBF). */
    RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,
    RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,
    RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,
    RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,
    RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,
    RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,
    RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,  RL_UTF,
    /* 0xF5..0xFF: invalid UTF-8 lead bytes -> 0xFFFD. */
    RL_FFFD, RL_FFFD, RL_FFFD,
    RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD, RL_FFFD,
};
#undef RL_SKIP
#undef RL_CTRL
#undef RL_FFFD
#undef RL_UTF
#undef RL_A

/* True for single-byte ESC finals (and CAN/SUB) that are complete no-ops when
 * tracing is disabled. Must match dispatch_esc() in escape.c. */
static const uint8_t rand_esc_noop[128] = {
    [0x18] = 1, [0x1a] = 1,
    ['0'] = 1, ['1'] = 1, ['2'] = 1, ['3'] = 1, ['4'] = 1, ['5'] = 1,
    [':'] = 1, [';'] = 1, ['<'] = 1, ['?'] = 1, ['@'] = 1,
    ['A'] = 1, ['B'] = 1, ['C'] = 1, ['F'] = 1, ['G'] = 1, ['I'] = 1,
    ['J'] = 1, ['K'] = 1, ['L'] = 1, ['Q'] = 1, ['R'] = 1, ['S'] = 1,
    ['T'] = 1, ['U'] = 1, ['V'] = 1, ['W'] = 1, ['Y'] = 1, ['Z'] = 1,
    ['\\'] = 1, ['`'] = 1, ['a'] = 1, ['b'] = 1, ['d'] = 1, ['e'] = 1,
    ['f'] = 1, ['g'] = 1, ['h'] = 1, ['i'] = 1, ['j'] = 1, ['k'] = 1,
    ['l'] = 1, ['m'] = 1, ['p'] = 1, ['q'] = 1, ['r'] = 1, ['s'] = 1,
    ['t'] = 1, ['u'] = 1, ['v'] = 1, ['w'] = 1, ['x'] = 1, ['y'] = 1,
    ['z'] = 1, ['{'] = 1,
};

/* Tight hoisted-register ground loop for mixed binary / invalid UTF-8 streams.
 * Processes ASCII, 0xFFFD replacements, ignored C0/DEL, inline line feeds,
 * autowrap, common C0 controls, no-op ESC sequences, and width-1 2B/3B UTF-8
 * in one pass with branchless cell stores on the sequential-append path. */
WSAP_VTCORE_NOINLINE
static bool try_random_ground(struct wsap_vtcore *t, const char *buf, size_t len,
                              size_t *idx, uint16_t cur_flags)
{
    if (WSAP_VTCORE_EXPECT(t->state != ST_GROUND || t->translate || t->insert_mode ||
                           t->lr_partial || t->after_prepend ||
                           t->utf8_state != WSAP_VTCORE_UTF8_ACCEPT ||
                           t->edge == EDGE_WRAP ||
                           needs_cluster_context(t->last_char), 0))
        return false;
    struct srow *srow = raw_row(t, t->cursor_y);
    int cx = t->cursor_x;
    int cols = t->cols;
    if (WSAP_VTCORE_EXPECT((srow->flags & RF_LINE_SIZE) ||
                           (srow->uid & GRAPHICS_ROW_BIT) || cx >= cols, 0))
        return false;
    if (WSAP_VTCORE_EXPECT(srow->kind != ROW_CELLS, 0))
        srow_settle(srow, cols, t->gstore);
    bool row_wide = (srow->flags & RF_WIDE) != 0;
    int wide_limit = row_wide ? srow->len : 0;

    struct cell *cells = srow->cells;
    int row_len = srow->len;
    uint32_t fg = t->inverse ? t->cur_bg : t->cur_fg;
    uint32_t bg = t->inverse ? t->cur_fg : t->cur_bg;
    uint32_t fp = (uint32_t)cur_flags | ((uint32_t)t->cur_pad << 16);
#if defined(__aarch64__)
    const uint32x4_t base_cell = { 0, fg, bg, fp };
#elif defined(__x86_64__) || defined(_M_X64)
    const __m128i base_cell = _mm_setr_epi32(0, (int)fg, (int)bg, (int)fp);
#endif
    uint32_t last_char = t->last_char;
    size_t start_i = *idx;
    size_t i = start_i;
    size_t end_i = len > 0 ? len - 1 : 0;
    bool wrote_cell = false;
    bool moved = false;
    bool allow_cr = !t->lr_margin_mode;
    bool allow_bs = allow_cr && !t->reverse_wrap && !t->reverse_wrap_ext;
    bool allow_tab = allow_cr && !t->custom_tabs;
    bool lnm = wsap_vtcore_lnm(t);
    bool no_bell = !t->cb.bell;
    bool no_trace = !t->cb.trace;
    bool ascii_g01 = t->charsets.g[0] == CHARSET_ASCII &&
                     t->charsets.g[1] == CHARSET_ASCII &&
                     t->charsets.ss == 0;

    while (i < len) {
        if (WSAP_VTCORE_LIKELY(cx == row_len && !row_wide && cx < cols && i < end_i)) {
            /* Clear RF_TAIL_PADDED once so speculative adv==0 writes at
             * cells[row_len] cannot break the blank-tail invariant. */
            srow->flags &= (uint8_t)~RF_TAIL_PADDED;
            int cx0 = cx;
            for (;;) {
                size_t lim = i + (size_t)(cols - cx);
                if (lim > end_i) lim = end_i;
                while (i < lim) {
                    unsigned char c = (unsigned char)buf[i];
                    unsigned char b1 = (unsigned char)buf[i + 1];
                    uint32_t info = rand_ground_lut[c];
                    uint32_t mask = ((b1 & 0xC0u) == 0x80u) ? (1u << 17) : (2u << 17);
                    if (WSAP_VTCORE_EXPECT((info & mask) != 0, 0)) {
                        if (WSAP_VTCORE_LIKELY(c >= 0xC2)) {
                            if (c <= 0xDF) {
                                uint32_t cp2 = ((uint32_t)(c & 0x1F) << 6) | (uint32_t)(b1 & 0x3F);
                                if (cp2 <= 0x9F) {
                                    i += 2;
                                    continue;
                                }
                                if (WSAP_VTCORE_LIKELY(wsap_vtcore_unicode_fast_class[cp2] == 1)) {
#if defined(__aarch64__)
                                    vst1q_u32((uint32_t *)(void *)(cells + cx),
                                              vsetq_lane_u32(cp2, base_cell, 0));
#elif defined(__x86_64__) || defined(_M_X64)
                                    _mm_storeu_si128((__m128i *)(void *)(cells + cx),
                                                     _mm_or_si128(base_cell, _mm_cvtsi32_si128((int)cp2)));
#else
                                    cells[cx] = (struct cell){ cp2, fg, bg, cur_flags, t->cur_pad };
#endif
                                    cx++;
                                    i += 2;
                                    continue;
                                }
                                goto fast_exit;
                            }
                            if (c <= 0xEF) {
                                bool b1_ok = c == 0xE0 ? (unsigned)(b1 - 0xA0) < 0x20u
                                           : c == 0xED ? (unsigned)(b1 - 0x80) < 0x20u
                                           : (b1 & 0xC0) == 0x80;
                                uint32_t cp3 = 0xFFFD;
                                size_t adv_i = 1;
                                if (b1_ok) {
                                    if (WSAP_VTCORE_EXPECT(i + 2 >= len, 0))
                                        goto fast_exit;
                                    unsigned char b2 = (unsigned char)buf[i + 2];
                                    if (WSAP_VTCORE_LIKELY((b2 & 0xC0) != 0x80)) {
                                        adv_i = 2;
                                    } else {
                                        cp3 = ((uint32_t)(c & 0x0F) << 12) |
                                              ((uint32_t)(b1 & 0x3F) << 6) |
                                              (uint32_t)(b2 & 0x3F);
                                        if (wsap_vtcore_unicode_fast_class[cp3] != 1)
                                            goto fast_exit;
                                        adv_i = 3;
                                    }
                                }
#if defined(__aarch64__)
                                vst1q_u32((uint32_t *)(void *)(cells + cx),
                                          vsetq_lane_u32(cp3, base_cell, 0));
#elif defined(__x86_64__) || defined(_M_X64)
                                _mm_storeu_si128((__m128i *)(void *)(cells + cx),
                                                 _mm_or_si128(base_cell, _mm_cvtsi32_si128((int)cp3)));
#else
                                cells[cx] = (struct cell){ cp3, fg, bg, cur_flags, t->cur_pad };
#endif
                                cx++;
                                i += adv_i;
                                continue;
                            }
                            bool b1_ok = c == 0xF0 ? (unsigned)(b1 - 0x90) < 0x30u
                                       : c == 0xF4 ? (unsigned)(b1 - 0x80) < 0x10u
                                       : (b1 & 0xC0) == 0x80;
                            if (WSAP_VTCORE_LIKELY(!b1_ok)) {
#if defined(__aarch64__)
                                vst1q_u32((uint32_t *)(void *)(cells + cx),
                                          vsetq_lane_u32(0xFFFDu, base_cell, 0));
#elif defined(__x86_64__) || defined(_M_X64)
                                _mm_storeu_si128((__m128i *)(void *)(cells + cx),
                                                 _mm_or_si128(base_cell, _mm_cvtsi32_si128(0xFFFD)));
#else
                                cells[cx] = (struct cell){ 0xFFFDu, fg, bg, cur_flags, t->cur_pad };
#endif
                                cx++;
                                i++;
                                continue;
                            }
                            goto fast_exit;
                        }
                        if (c == 0x07 && no_bell) {
                            i++;
                            continue;
                        }
                        if ((c == 0x0e || c == 0x0f) && ascii_g01) {
                            t->charsets.gl = (c == 0x0e) ? 1 : 0;
                            i++;
                            continue;
                        }
                        if (c == 0x1b && no_trace) {
                            if (b1 >= 0x80 || b1 == 0x1b) {
                                i++;
                                continue;
                            }
                            if (rand_esc_noop[b1]) {
                                i += 2;
                                continue;
                            }
                        }
                        goto fast_exit;
                    }
                    uint32_t cp = info & 0xFFFFu;
                    uint32_t adv = (info >> 16) & 1u;
#if defined(__aarch64__)
                    vst1q_u32((uint32_t *)(void *)(cells + cx), vsetq_lane_u32(cp, base_cell, 0));
#elif defined(__x86_64__) || defined(_M_X64)
                    _mm_storeu_si128((__m128i *)(void *)(cells + cx),
                                     _mm_or_si128(base_cell, _mm_cvtsi32_si128((int)cp)));
#else
                    cells[cx] = (struct cell){ cp, fg, bg, cur_flags, t->cur_pad };
#endif
                    cx += (int)adv;
                    i++;
                }
                if (cx < cols && i < end_i)
                    continue;
                break;
            }
        fast_exit:
            row_len = cx;
            if (cx > cx0) {
                last_char = cells[cx - 1].c;
                wrote_cell = true;
            }
            if (i >= len)
                break;
        }

        unsigned char c = (unsigned char)buf[i];
        uint32_t info = rand_ground_lut[c];
        if (info == 0) {
            i++;
            continue;
        }

        /* At right margin (EDGE_WRAP): handle wrap on next printable or control. */
        if (WSAP_VTCORE_EXPECT(cx == cols, 0)) {
            if (info < (3u << 17) && i < end_i) {
                unsigned char b1 = (unsigned char)buf[i + 1];
                uint32_t mask = ((b1 & 0xC0u) == 0x80u) ? (1u << 17) : (2u << 17);
                if ((info & mask) == 0 && t->autowrap && allow_cr) {
                    srow->len = (uint16_t)row_len;
                    srow->version++;
                    row_set_wrapped(srow, true);
                    if (wrote_cell)
                        t->last_char = last_char;
                    t->cursor_x = cols - 1;
                    t->edge = EDGE_NONE;
                    sc_linefeed(t, 1);
                    t->cursor_x = 0;
                    t->edge = EDGE_NONE;
                    srow = raw_row(t, t->cursor_y);
                    if (WSAP_VTCORE_EXPECT((srow->flags & RF_LINE_SIZE) ||
                                           (srow->uid & GRAPHICS_ROW_BIT), 0)) {
                        *idx = i - 1;
                        return true;
                    }
                    if (WSAP_VTCORE_EXPECT(srow->kind != ROW_CELLS, 0))
                        srow_settle(srow, cols, t->gstore);
                    cells = srow->cells;
                    row_len = srow->len;
                    cx = 0;
                    row_wide = (srow->flags & RF_WIDE) != 0;
                    wide_limit = row_wide ? row_len : 0;
                    wrote_cell = false;
                    moved = false;
                    continue;
                }
            }
            if (c == '\r' && allow_cr) {
                cx = 0;
                moved = true;
                i++;
                continue;
            }
            if (c == '\b' && allow_bs) {
                cx = cols > 1 ? cols - 2 : 0;
                moved = true;
                i++;
                continue;
            }
            if (c == 0x07 && no_bell) {
                i++;
                continue;
            }
            if ((c == 0x0e || c == 0x0f) && ascii_g01) {
                t->charsets.gl = (c == 0x0e) ? 1 : 0;
                i++;
                continue;
            }
            if (c == '\n' || c == 0x0b || c == 0x0c) {
                srow->len = (uint16_t)row_len;
                srow->version++;
                if (wrote_cell)
                    t->last_char = last_char;
                t->cursor_x = cols - 1;
                t->edge = EDGE_NONE;
                sc_linefeed(t, 1);
                if (lnm) sc_cr(t);
                srow = raw_row(t, t->cursor_y);
                cx = t->cursor_x;
                if (WSAP_VTCORE_EXPECT((srow->flags & RF_LINE_SIZE) ||
                                       (srow->uid & GRAPHICS_ROW_BIT) || cx >= cols, 0)) {
                    *idx = i;
                    return true;
                }
                if (WSAP_VTCORE_EXPECT(srow->kind != ROW_CELLS, 0))
                    srow_settle(srow, cols, t->gstore);
                cells = srow->cells;
                row_len = srow->len;
                row_wide = (srow->flags & RF_WIDE) != 0;
                wide_limit = row_wide ? row_len : 0;
                wrote_cell = false;
                moved = false;
                i++;
                continue;
            }
            if (c == 0x1b && no_trace && i < end_i) {
                unsigned char b1 = (unsigned char)buf[i + 1];
                if (b1 >= 0x80 || b1 == 0x1b) {
                    i++;
                    continue;
                }
                if (rand_esc_noop[b1]) {
                    i += 2;
                    continue;
                }
            }
            goto finish;
        }

        uint32_t cp;
        if (info < (1u << 17)) {
            cp = info & 0xFFFFu;
            i++;
        } else if (info < (3u << 17)) {
            if (WSAP_VTCORE_EXPECT(i + 1 >= len, 0))
                goto finish;
            unsigned char b1 = (unsigned char)buf[i + 1];
            if (c <= 0xDF) {
                if (WSAP_VTCORE_LIKELY((b1 & 0xC0) != 0x80)) {
                    cp = 0xFFFD;
                    i++;
                } else {
                    cp = ((uint32_t)(c & 0x1F) << 6) | (uint32_t)(b1 & 0x3F);
                    if (cp <= 0x9F) {
                        i += 2;
                        continue;
                    }
                    if (wsap_vtcore_unicode_fast_class[cp] != 1)
                        goto finish;
                    i += 2;
                }
            } else if (c <= 0xEF) {
                bool b1_ok = c == 0xE0 ? (unsigned)(b1 - 0xA0) < 0x20u
                           : c == 0xED ? (unsigned)(b1 - 0x80) < 0x20u
                           : (b1 & 0xC0) == 0x80;
                if (WSAP_VTCORE_LIKELY(!b1_ok)) {
                    cp = 0xFFFD;
                    i++;
                } else {
                    if (WSAP_VTCORE_EXPECT(i + 2 >= len, 0))
                        goto finish;
                    unsigned char b2 = (unsigned char)buf[i + 2];
                    if (WSAP_VTCORE_LIKELY((b2 & 0xC0) != 0x80)) {
                        cp = 0xFFFD;
                        i += 2;
                    } else {
                        cp = ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)(b1 & 0x3F) << 6) |
                             (uint32_t)(b2 & 0x3F);
                        if (wsap_vtcore_unicode_fast_class[cp] != 1)
                            goto finish;
                        i += 3;
                    }
                }
            } else {
                bool b1_ok = c == 0xF0 ? (unsigned)(b1 - 0x90) < 0x30u
                           : c == 0xF4 ? (unsigned)(b1 - 0x80) < 0x10u
                           : (b1 & 0xC0) == 0x80;
                if (WSAP_VTCORE_LIKELY(!b1_ok)) {
                    cp = 0xFFFD;
                    i++;
                } else {
                    goto finish;
                }
            }
        } else {
            /* Active C0 controls: 0x07..0x0F, 0x1B. */
            if (c == '\r' && allow_cr) {
                if (cx > 0) moved = true;
                cx = 0;
                i++;
                continue;
            }
            if (c == '\b' && allow_bs) {
                if (cx > 0) cx--;
                moved = true;
                i++;
                continue;
            }
            if (c == '\n' || c == 0x0b || c == 0x0c) {
                if (wrote_cell || moved) {
                    srow->len = (uint16_t)row_len;
                    srow->version++;
                    if (wrote_cell)
                        t->last_char = last_char;
                    t->cursor_x = cx;
                    t->edge = EDGE_NONE;
                }
                sc_linefeed(t, 1);
                if (lnm) sc_cr(t);
                srow = raw_row(t, t->cursor_y);
                cx = t->cursor_x;
                if (WSAP_VTCORE_EXPECT((srow->flags & RF_LINE_SIZE) ||
                                       (srow->uid & GRAPHICS_ROW_BIT) || cx >= cols, 0)) {
                    *idx = i;
                    return true;
                }
                if (WSAP_VTCORE_EXPECT(srow->kind != ROW_CELLS, 0))
                    srow_settle(srow, cols, t->gstore);
                cells = srow->cells;
                row_len = srow->len;
                row_wide = (srow->flags & RF_WIDE) != 0;
                wide_limit = row_wide ? row_len : 0;
                wrote_cell = false;
                moved = false;
                i++;
                continue;
            }
            if (c == '\t' && allow_tab) {
                int next = (cx & ~7) + 8;
                if (next >= cols) next = cols - 1;
                cx = next;
                moved = true;
                i++;
                continue;
            }
            if (c == 0x07 && no_bell) {
                i++;
                continue;
            }
            if ((c == 0x0e || c == 0x0f) && ascii_g01) {
                t->charsets.gl = (c == 0x0e) ? 1 : 0;
                i++;
                continue;
            }
            if (c == 0x1b && no_trace && i < end_i) {
                unsigned char b1 = (unsigned char)buf[i + 1];
                if (b1 >= 0x80 || b1 == 0x1b) {
                    i++;
                    continue;
                }
                if (rand_esc_noop[b1]) {
                    i += 2;
                    continue;
                }
            }
            goto finish;
        }

        if (WSAP_VTCORE_EXPECT(cx > row_len, 0)) {
            srow->len = (uint16_t)row_len;
            wsap_vtcore_row_fill_gap(srow, cx);
            row_len = cx;
        }
        if (WSAP_VTCORE_EXPECT(cx < wide_limit, 0))
            clear_wide_edges(cells, cx, cx + 1, row_len);
#if defined(__aarch64__)
        vst1q_u32((uint32_t *)(void *)(cells + cx), vsetq_lane_u32(cp, base_cell, 0));
#elif defined(__x86_64__) || defined(_M_X64)
        _mm_storeu_si128((__m128i *)(void *)(cells + cx),
                         _mm_or_si128(base_cell, _mm_cvtsi32_si128((int)cp)));
#else
        cells[cx] = (struct cell){ cp, fg, bg, cur_flags, t->cur_pad };
#endif
        last_char = cp;
        cx++;
        if (cx > row_len)
            row_len = cx;
        wrote_cell = true;
    }

finish:
    if (i == start_i)
        return false;
    if (wrote_cell || moved) {
        srow->len = (uint16_t)row_len;
        srow->version++;
        if (wrote_cell)
            t->last_char = last_char;
        if (cx < cols) {
            t->cursor_x = cx;
            t->edge = EDGE_NONE;
        } else {
            t->cursor_x = cols - 1;
            sc_reach_margin(t);
        }
    }
    *idx = i - 1;
    return true;
}

#define WSAP_VTCORE_FEED_KNOWN WSAP_VTCORE_FEED_ONLCR

/* Cost threshold at which wsap_vtcore_feed() yields the write lock between
 * commands so small inputs containing large images or repeats do not starve
 * rendering threads. */
#define FEED_COST_MAX (64u * 1024u)

/* Consumes bytes from buf and returns the byte count processed. Returns early
 * between commands when feed_cost exceeds FEED_COST_MAX. */
static size_t wsap_vtcore_feed_inner(struct wsap_vtcore *t, const char *buf, size_t len, unsigned flags)
{
    t->transport_newline = (flags & WSAP_VTCORE_FEED_ONLCR) != 0;
    uint16_t cur_flags = wsap_vtcore_current_flags(t);

    for (size_t i = 0; i < len; i++) {
        while (t->state != ST_GROUND) {
            if (t->state == ST_CSI)
                i += wsap_vtcore_escape_csi(t, buf + i, len - i);
            else if (t->state == ST_OSC || t->state == ST_DCS || t->state == ST_IGNORE ||
                     t->state == ST_APC)
                i += wsap_vtcore_escape_str(t, buf + i, len - i);
            else
                wsap_vtcore_escape_byte(t, (unsigned char)buf[i++]);
            cur_flags = wsap_vtcore_current_flags(t);
            if (i == len || t->feed_cost > FEED_COST_MAX) return i;
        }

        unsigned char ch = (unsigned char)buf[i];
        if (WSAP_VTCORE_EXPECT(ch >= 0x20 && ch < 0x7f && !t->after_prepend && !t->insert_mode && !t->lr_partial &&
                             t->state == ST_GROUND && !t->translate &&
                             t->utf8_state == WSAP_VTCORE_UTF8_ACCEPT, 1)) {
            int avail = t->edge == EDGE_WRAP ? t->cols : t->cols - t->cursor_x;
            if (WSAP_VTCORE_EXPECT(avail == 1 && !t->autowrap && t->edge != EDGE_WRAP, 0)) {
                /* Without autowrap, each printable byte replaces the last cell.
                 * Only the last byte of the run stays. Print only that byte. */
                i += scan_printable_span(buf + i + 1, len - i - 1, 0x7f);
                ch = (unsigned char)buf[i];
            }
            int rem = (int)(len - i);
            if (rem > avail) rem = avail;
            int run = 1;
            if (rem > 1 && (unsigned char)buf[i + 1] >= 0x20 &&
                (unsigned char)buf[i + 1] < 0x7f)
                run += scan_ascii_run(buf + i + 1, rem - 1);
            if (WSAP_VTCORE_EXPECT(can_stream_bottom(t), 1) &&
                (run == avail ||
                 (i + (size_t)run < len &&
                  (buf[i + run] == '\r' || buf[i + run] == '\n')))) {
                struct srow *raw_row = &t->scr.slot[phys_row(t, t->cursor_y)];
                /* The line streams write whole rows, so they start only at a
                 * row boundary. */
                if (!(raw_row->flags & RF_LINE_SIZE) &&
                    (t->edge == EDGE_WRAP ||
                     (t->cursor_x == 0 && raw_row->len == 0) ||
                     (raw_row->kind == ROW_ASCII && raw_row->len == t->cursor_x))) {
                    size_t done = wsap_vtcore_sc_bulk_ascii_lines(t, buf + i, len - i, run == avail);
                    if (done > 0) {
                        i += done - 1;
                        continue;
                    }
                }
            }
            if (run == 1) {
                if (i + 1 < len && (unsigned char)buf[i + 1] >= 0xc2 &&
                    (unsigned char)buf[i + 1] <= 0xf4 &&
                    (i + 2 == len || ((unsigned char)buf[i + 2] & 0xc0) == 0x80)) {
                    uint32_t next_cp;
                    if (wsap_vtcore_utf8_decode_one(buf + i + 1, len - i - 1, &next_cp) &&
                        wsap_vtcore_text_class(next_cp) >= 0 &&
                        try_text_run(t, buf, len, &i))
                        continue;
                }
                if (!sc_put1_fast(t, (char)ch, wsap_vtcore_text_pen(t))) {
                    if (t->edge == EDGE_WRAP)
                        sc_print_ascii(t, buf + i, 1);
                    else
                        sc_print_cell(t, ch, 1, cur_flags);
                }
                continue;
            }
            if (i + (size_t)run < len && (unsigned char)buf[i + run] >= 0x80) {
                uint32_t next_cp;
                if (wsap_vtcore_utf8_decode_one(buf + i + run, len - i - (size_t)run, &next_cp) &&
                    wsap_vtcore_text_class(next_cp) >= 0 &&
                    try_text_run(t, buf, len, &i))
                    continue;
            }
            sc_print_ascii(t, buf + i, run);
            i += (size_t)run;
            if (i < len && buf[i] == '\r') {
                sc_cr(t);
                i++;
                if (i < len && buf[i] == '\n') {
                    sc_linefeed(t, 1);
                    i++;
                }
            } else if (i < len && buf[i] == '\n') {
                sc_linefeed(t, 1);
                if (wsap_vtcore_lnm(t)) sc_cr(t);
                i++;
            }
            if (WSAP_VTCORE_EXPECT(can_stream_bottom(t), 1) && i < len) {
                struct srow *raw_row = &t->scr.slot[phys_row(t, t->cursor_y)];
                if (!(raw_row->flags & RF_LINE_SIZE) &&
                    (t->edge == EDGE_WRAP ||
                     (t->cursor_x == 0 && raw_row->len == 0) ||
                     (raw_row->kind == ROW_ASCII && raw_row->len == t->cursor_x))) {
                    size_t done = wsap_vtcore_sc_bulk_ascii_lines(t, buf + i, len - i, true);
                    if (done > 0)
                        i += done;
                }
            }
            i--;
            continue;
        }

        if (WSAP_VTCORE_EXPECT(ch >= 0x80, 1)) {
            if (WSAP_VTCORE_EXPECT(t->state == ST_GROUND &&
                            t->utf8_state == WSAP_VTCORE_UTF8_ACCEPT && !t->translate, 1)) {
                if (ch >= 0xc2 && ch <= 0xf4 &&
                    (i + 1 == len || ((unsigned char)buf[i + 1] & 0xc0) == 0x80)) {
                    if (!t->insert_mode && !t->lr_partial &&
                        try_text_run(t, buf, len, &i))
                        continue;
                } else {
                    if (try_random_ground(t, buf, len, &i, cur_flags))
                        continue;
                    if (t->after_prepend)
                        emit_decoded(t, 0xFFFD, cur_flags);
                    else
                        sc_print_cell(t, 0xFFFD, 1, cur_flags);
                    continue;
                }
                uint32_t cp;
                int cp_len = wsap_vtcore_utf8_decode_ground(&t->utf8_state, &t->utf8_codep, buf + i, len - i, &cp);
                if (cp)
                    emit_decoded(t, cp, cur_flags);
                i += (size_t)(cp_len - 1);
                continue;
            }
            if (WSAP_VTCORE_EXPECT(t->state == ST_GROUND, 1))
                wsap_vtcore_text_ground(t, ch);
            else
                wsap_vtcore_escape_byte(t, ch);
            continue;
        }

        if (WSAP_VTCORE_EXPECT(ch < 0x20 || ch == 0x7f, 0)) {
            if (t->state == ST_GROUND) {
                wsap_vtcore_text_utf8_interrupt(t);
                if (ch == 0x7f || ((1u << ch) & 0x0800FF80u) == 0)
                    continue;

                switch (ch) {
                case '\n':
                case 0x0b:
                case 0x0c: {
                    size_t n = 1;
                    if (i + 1 < len && buf[i + 1] == '\n')
                        n += scan_byte_run(buf + i + 1, len - i - 1, '\n');
                    if (wsap_vtcore_lnm(t)) {
                        sc_linefeed(t, 1);
                        sc_cr(t);
                        if (n > 1)
                            sc_linefeed(t, n - 1);
                    } else {
                        sc_linefeed(t, n);
                    }
                    i += n - 1;
                    continue;
                }
                case '\r':
                    if (i + 1 < len && buf[i + 1] == '\n') {
                        size_t end = i + 2;
                        if (end + 1 < len && buf[end] == '\r' && buf[end + 1] == '\n')
                            end += scan_crlf_pairs(buf + end, len - end);
                        sc_cr(t);
                        sc_linefeed(t, (end - i) / 2);
                        i = end - 1;
                    } else {
                        sc_cr(t);
                    }
                    continue;
                case 0x1b:
                    /* The fast CSI path has no reverse wraparound for CUB. */
                    if (t->utf8_state == WSAP_VTCORE_UTF8_ACCEPT && i + 1 < len &&
                        buf[i + 1] == '[' && !t->insert_mode &&
                        !t->lr_partial && !t->reverse_wrap &&
                        !t->reverse_wrap_ext && !t->translate) {
                        int fast = wsap_vtcore_try_fast_csi(t, buf + i + 2, len - i - 2);
                        if (fast > 0) {
                            cur_flags = wsap_vtcore_current_flags(t);
                            i += 1 + (size_t)fast;
                            continue;
                        }
                        t->state = ST_CSI;
                        csi_parser_reset(&t->csi_parser);
                        i += 1 + wsap_vtcore_escape_csi(t, buf + i + 2, len - i - 2);
                        cur_flags = wsap_vtcore_current_flags(t);
                        if (WSAP_VTCORE_EXPECT(t->feed_cost > FEED_COST_MAX, 0))
                            return i + 1;
                        continue;
                    }
                    wsap_vtcore_text_ground(t, ch);
                    cur_flags = wsap_vtcore_current_flags(t);
                    continue;
                default:
                    wsap_vtcore_text_ground(t, ch);
                    cur_flags = wsap_vtcore_current_flags(t);
                    continue;
                }
            } else {
                wsap_vtcore_escape_byte(t, ch);
                cur_flags = wsap_vtcore_current_flags(t);
                continue;
            }
        }

        if (WSAP_VTCORE_EXPECT(t->state == ST_GROUND, 1))
            wsap_vtcore_text_ground(t, ch);
        else
            wsap_vtcore_escape_byte(t, ch);
        cur_flags = wsap_vtcore_current_flags(t);
    }
    return len;
}

bool wsap_vtcore_feed(struct wsap_vtcore *t, const char *buf, size_t len, unsigned flags)
{
    if (!t || (!buf && len > 0) || (flags & ~WSAP_VTCORE_FEED_KNOWN))
        return false;
    if (len == 0)
        return true;
    wsap_vtcore_write_begin(t);
    t->feed_cost = 0;
    for (size_t n; (n = wsap_vtcore_feed_inner(t, buf, len, flags)) < len; t->feed_cost = 0) {
        /* Release and reacquire the lock so waiting snapshot threads proceed. */
        wsap_vtcore_write_end(t);
        wsap_vtcore_thread_yield();
        wsap_vtcore_write_begin(t);
        buf += n;
        len -= n;
    }
    wsap_vtcore_write_end(t);
    return true;
}

void wsap_vtcore_text_repeat(struct wsap_vtcore *t, int count)
{
    int screen = t->cols * t->rows;
    if (count > screen) count = screen;
    if (count <= 0 || !t->last_char)
        return;
    t->feed_cost += (size_t)count;
    if (count == 1) {
        wsap_vtcore_sc_print_glyph(t, t->last_char, -1, wsap_vtcore_current_flags(t));
        return;
    }
    for (int j = 0; j < count && t->last_char; j++)
        wsap_vtcore_sc_print_glyph(t, t->last_char, -1, wsap_vtcore_current_flags(t));
}
