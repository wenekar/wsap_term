#include "escape.h"
#include "compat.h"
#include "core.h"
#include "graphics/graphics.h"
#include "kernels.h"
#include "pen.h"
#include "rect.h"
#include "screen.h"
#include "text/text.h"
#include "osc/osc.h"
#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static int sgr_color_param(const struct wsap_vtcore *t, char *buf, size_t sz, int base, uint32_t c)
{
    if (wsap_vtcore_color_is_slot(c) && (c & 0x1FFu) < 256) {
        int i = (int)(c & 0xFFu);
        if (i < 16 && base != 50)
            return snprintf(buf, sz, ";%d", i < 8 ? base + i : base + 60 + i - 8);
        return snprintf(buf, sz, ";%d:5:%d", base + 8, i);
    }
    if (wsap_vtcore_color_is_slot(c))
        c = t->palette.colors[c & WSAP_VTCORE_COLOR_SLOT_INDEX];
    return snprintf(buf, sz, ";%d:2:%d:%d:%d", base + 8,
                    (int)((c >> 16) & 0xff), (int)((c >> 8) & 0xff), (int)(c & 0xff));
}

static int sgr_serialize(const struct wsap_vtcore *t, char *buf, size_t sz)
{
    int n = 0;
    bool blink = (t->cur_pad & CELL_EXT_BLINK) != 0;
    bool conceal = (t->cur_pad & CELL_EXT_CONCEAL) != 0;
    if (!(t->bold || t->faint || t->italic || t->underline || t->strike ||
          t->overline || t->inverse || blink || conceal || t->cur_fg != WSAP_VTCORE_COLOR_FG ||
          t->cur_bg != WSAP_VTCORE_COLOR_BG || t->cur_ul))
        return 0;
#define SGR_ADD(expr) \
    do { \
        n += (expr); \
        if ((size_t)n >= sz) return sz ? (int)sz - 1 : 0; \
    } while (0)
    SGR_ADD(snprintf(buf + n, sz - (size_t)n, "0"));
    if (t->bold) SGR_ADD(snprintf(buf + n, sz - (size_t)n, ";1"));
    if (t->faint) SGR_ADD(snprintf(buf + n, sz - (size_t)n, ";2"));
    if (t->italic) SGR_ADD(snprintf(buf + n, sz - (size_t)n, ";3"));
    if (t->underline == 1) SGR_ADD(snprintf(buf + n, sz - (size_t)n, ";4"));
    else if (t->underline) SGR_ADD(snprintf(buf + n, sz - (size_t)n, ";4:%d", t->underline));
    if (blink) SGR_ADD(snprintf(buf + n, sz - (size_t)n, ";5"));
    if (t->inverse) SGR_ADD(snprintf(buf + n, sz - (size_t)n, ";7"));
    if (conceal) SGR_ADD(snprintf(buf + n, sz - (size_t)n, ";8"));
    if (t->strike) SGR_ADD(snprintf(buf + n, sz - (size_t)n, ";9"));
    if (t->overline) SGR_ADD(snprintf(buf + n, sz - (size_t)n, ";53"));
    if (t->cur_fg != WSAP_VTCORE_COLOR_FG) SGR_ADD(sgr_color_param(t, buf + n, sz - (size_t)n, 30, t->cur_fg));
    if (t->cur_bg != WSAP_VTCORE_COLOR_BG) SGR_ADD(sgr_color_param(t, buf + n, sz - (size_t)n, 40, t->cur_bg));
    if (t->cur_ul) SGR_ADD(sgr_color_param(t, buf + n, sz - (size_t)n, 50, t->cur_ul));
#undef SGR_ADD
    return n;
}

static int dcs_decode_hex(const char *s, int len, char *out, int cap)
{
    if (len & 1) return -1;
    int n = 0;
    int i = 0;
    for (; i + 4 <= len; i += 4) {
        int h0 = hex_val[(unsigned char)s[i]], l0 = hex_val[(unsigned char)s[i + 1]];
        int h1 = hex_val[(unsigned char)s[i + 2]], l1 = hex_val[(unsigned char)s[i + 3]];
        if ((h0 | l0 | h1 | l1) < 0 || n + 2 > cap) return -1;
        out[n] = (char)(h0 << 4 | l0);
        out[n + 1] = (char)(h1 << 4 | l1);
        n += 2;
    }
    if (i < len) {
        int hi = hex_val[(unsigned char)s[i]], lo = hex_val[(unsigned char)s[i + 1]];
        if ((hi | lo) < 0 || n >= cap) return -1;
        out[n++] = (char)(hi << 4 | lo);
    }
    return n;
}

static bool dcs_is_hex(const char *s, int len)
{
    if (len <= 0 || (len & 1))
        return false;
    for (int i = 0; i < len; i++) {
        if (hex_val[(unsigned char)s[i]] < 0)
            return false;
    }
    return true;
}

struct tcap_entry {
    const char *name, *value;
};

static int tcap_cmp(const void *k, const void *e)
{
    const char *key = k;
    const struct tcap_entry *elem = e;
    return strcmp(key, elem->name);
}

static const char *wsap_vtcore_tcap(const struct wsap_vtcore *t, const char *name)
{
    static const struct tcap_entry caps[] = {
        { "Hls",   "\x1b]8;%?%p1%l%tid=%p1%s%;;%p2%s\x1b\\" },
        { "Ms",    "\x1b]52;%p1%s;%p2%s\x07" },
        { "RGB",   "8/8/8" },
        { "Se",    "\x1b[ q" },
        { "Setulc", "\x1b[58:2::%p1%{65536}%/%d:%p1%{256}%/%{255}%&%d:%p1%{255}%&%dm" },
        { "Smulx", "\x1b[4:%p1%dm" },
        { "Ss",    "\x1b[%p1%d q" },
        { "Su",    "" },
        { "Sync",  "\x1b[?2026%?%p1%{1}%-%tl%eh%;" },
        { "Tc",    "" },
        { "indn",  "\x1b[%p1%dS" },
        { "kDC",   "\x1b[3;2~" },
        { "kDC3",  "\x1b[3;3~" }, { "kDC4",  "\x1b[3;4~" },
        { "kDC5",  "\x1b[3;5~" }, { "kDC6",  "\x1b[3;6~" },
        { "kDC7",  "\x1b[3;7~" }, { "kDN",   "\x1b[1;2B" },
        { "kDN3",  "\x1b[1;3B" }, { "kDN4",  "\x1b[1;4B" },
        { "kDN5",  "\x1b[1;5B" }, { "kDN6",  "\x1b[1;6B" },
        { "kDN7",  "\x1b[1;7B" }, { "kEND",  "\x1b[1;2F" },
        { "kEND3", "\x1b[1;3F" }, { "kEND4", "\x1b[1;4F" },
        { "kEND5", "\x1b[1;5F" }, { "kEND6", "\x1b[1;6F" },
        { "kEND7", "\x1b[1;7F" }, { "kHOM",  "\x1b[1;2H" },
        { "kHOM3", "\x1b[1;3H" }, { "kHOM4", "\x1b[1;4H" },
        { "kHOM5", "\x1b[1;5H" }, { "kHOM6", "\x1b[1;6H" },
        { "kHOM7", "\x1b[1;7H" }, { "kIC",   "\x1b[2;2~" },
        { "kIC3",  "\x1b[2;3~" }, { "kIC4",  "\x1b[2;4~" },
        { "kIC5",  "\x1b[2;5~" }, { "kIC6",  "\x1b[2;6~" },
        { "kIC7",  "\x1b[2;7~" }, { "kLFT",  "\x1b[1;2D" },
        { "kLFT3", "\x1b[1;3D" }, { "kLFT4", "\x1b[1;4D" },
        { "kLFT5", "\x1b[1;5D" }, { "kLFT6", "\x1b[1;6D" },
        { "kLFT7", "\x1b[1;7D" }, { "kNXT",  "\x1b[6;2~" },
        { "kNXT3", "\x1b[6;3~" }, { "kNXT4", "\x1b[6;4~" },
        { "kNXT5", "\x1b[6;5~" }, { "kNXT6", "\x1b[6;6~" },
        { "kNXT7", "\x1b[6;7~" }, { "kPRV",  "\x1b[5;2~" },
        { "kPRV3", "\x1b[5;3~" }, { "kPRV4", "\x1b[5;4~" },
        { "kPRV5", "\x1b[5;5~" }, { "kPRV6", "\x1b[5;6~" },
        { "kPRV7", "\x1b[5;7~" }, { "kRIT",  "\x1b[1;2C" },
        { "kRIT3", "\x1b[1;3C" }, { "kRIT4", "\x1b[1;4C" },
        { "kRIT5", "\x1b[1;5C" }, { "kRIT6", "\x1b[1;6C" },
        { "kRIT7", "\x1b[1;7C" }, { "kUP",   "\x1b[1;2A" },
        { "kUP3",  "\x1b[1;3A" }, { "kUP4",  "\x1b[1;4A" },
        { "kUP5",  "\x1b[1;5A" }, { "kUP6",  "\x1b[1;6A" },
        { "kUP7",  "\x1b[1;7A" }, { "kbs",   "\x7f" },
        { "kcbt",  "\x1b[Z" },    { "kcub1", "\x1bOD" },
        { "kcud1", "\x1bOB" },    { "kcuf1", "\x1bOC" },
        { "kcuu1", "\x1bOA" },    { "kdch1", "\x1b[3~" },
        { "kend",  "\x1bOF" },    { "kent",  "\x1bOM" },
        { "kf1",   "\x1bOP" },    { "kf10",  "\x1b[21~" },
        { "kf11",  "\x1b[23~" },  { "kf12",  "\x1b[24~" },
        { "kf13",  "\x1b[1;2P" }, { "kf14",  "\x1b[1;2Q" },
        { "kf15",  "\x1b[1;2R" }, { "kf16",  "\x1b[1;2S" },
        { "kf17",  "\x1b[15;2~" }, { "kf18",  "\x1b[17;2~" },
        { "kf19",  "\x1b[18;2~" }, { "kf2",   "\x1bOQ" },
        { "kf20",  "\x1b[19;2~" }, { "kf21",  "\x1b[20;2~" },
        { "kf22",  "\x1b[21;2~" }, { "kf23",  "\x1b[23;2~" },
        { "kf24",  "\x1b[24;2~" }, { "kf25",  "\x1b[1;5P" },
        { "kf26",  "\x1b[1;5Q" }, { "kf27",  "\x1b[1;5R" },
        { "kf28",  "\x1b[1;5S" }, { "kf29",  "\x1b[15;5~" },
        { "kf3",   "\x1bOR" },    { "kf30",  "\x1b[17;5~" },
        { "kf31",  "\x1b[18;5~" }, { "kf32",  "\x1b[19;5~" },
        { "kf33",  "\x1b[20;5~" }, { "kf34",  "\x1b[21;5~" },
        { "kf35",  "\x1b[23;5~" }, { "kf36",  "\x1b[24;5~" },
        { "kf37",  "\x1b[1;6P" }, { "kf38",  "\x1b[1;6Q" },
        { "kf39",  "\x1b[1;6R" }, { "kf4",   "\x1bOS" },
        { "kf40",  "\x1b[1;6S" }, { "kf41",  "\x1b[15;6~" },
        { "kf42",  "\x1b[17;6~" }, { "kf43",  "\x1b[18;6~" },
        { "kf44",  "\x1b[19;6~" }, { "kf45",  "\x1b[20;6~" },
        { "kf46",  "\x1b[21;6~" }, { "kf47",  "\x1b[23;6~" },
        { "kf48",  "\x1b[24;6~" }, { "kf49",  "\x1b[1;3P" },
        { "kf5",   "\x1b[15~" },  { "kf50",  "\x1b[1;3Q" },
        { "kf51",  "\x1b[1;3R" }, { "kf52",  "\x1b[1;3S" },
        { "kf53",  "\x1b[15;3~" }, { "kf54",  "\x1b[17;3~" },
        { "kf55",  "\x1b[18;3~" }, { "kf56",  "\x1b[19;3~" },
        { "kf57",  "\x1b[20;3~" }, { "kf58",  "\x1b[21;3~" },
        { "kf59",  "\x1b[23;3~" }, { "kf6",   "\x1b[17~" },
        { "kf60",  "\x1b[24;3~" }, { "kf61",  "\x1b[1;4P" },
        { "kf62",  "\x1b[1;4Q" }, { "kf63",  "\x1b[1;4R" },
        { "kf7",   "\x1b[18~" },
        { "kf8",   "\x1b[19~" },  { "kf9",   "\x1b[20~" },
        { "khome", "\x1bOH" },    { "kich1", "\x1b[2~" },
        { "kind",  "\x1b[1;2B" }, { "kmous", "\x1b[<" },
        { "knp",   "\x1b[6~" },   { "kpp",   "\x1b[5~" },
        { "kri",   "\x1b[1;2A" }, { "kxIN",  "\x1b[I" },
        { "kxOUT", "\x1b[O" },
        { "setrgbb", "\x1b[48;2;%p1%d;%p2%d;%p3%dm" },
        { "setrgbf", "\x1b[38;2;%p1%d;%p2%d;%p3%dm" },
    };
    if (!strcmp(name, "TN") || !strcmp(name, "name"))
        return t->tcap_name;
    if (!strcmp(name, "Co") || !strcmp(name, "colors")) {
        static const char direct[] = "-direct";
        const size_t suffix = sizeof(direct) - 1;
        size_t len = strlen(t->tcap_name);
        return len >= suffix && !strcmp(t->tcap_name + len - suffix, direct) ? "16777216" : "256";
    }
    const struct tcap_entry *found = bsearch(name, caps,
                                             sizeof(caps) / sizeof(caps[0]),
                                             sizeof(caps[0]), tcap_cmp);
    return found ? found->value : NULL;
}

struct resp_buf {
    char *s;
    size_t len, cap;
    bool failed;
};

static void resp_put(struct resp_buf *r, const char *s, size_t n)
{
    if (r->failed)
        return;
    if (r->len + n + 1 > r->cap) {
        size_t cap = wsap_vtcore_grow_cap(r->cap ? r->cap : 256, r->len + n + 1);
        char *p = realloc(r->s, cap);
        if (!p) {
            r->failed = true;
            return;
        }
        r->s = p;
        r->cap = cap;
    }
    memcpy(r->s + r->len, s, n);
    r->len += n;
    r->s[r->len] = '\0';
}

#define XTGETTCAP_REPLY_MAX 4096

static void dcs_xtgettcap(struct wsap_vtcore *t, const char *buf, int len)
{
    static const char hex[] = "0123456789abcdef";
    struct resp_buf r = {0};
    resp_put(&r, "\033P0+r", 5);
    int i = 0;
    bool first = true;
    while (i < len) {
        int span = 0;
        while (i + span < len && buf[i + span] != ';') span++;
        char name[64];
        const char *cap = NULL;
        if (span <= (int)(sizeof(name) - 1) * 2) {
            int n = dcs_decode_hex(buf + i, span, name, (int)sizeof(name) - 1);
            if (n < 0)
                break;
            name[n] = 0;
            cap = wsap_vtcore_tcap(t, name);
        } else if (!dcs_is_hex(buf + i, span) || (size_t)span > XTGETTCAP_REPLY_MAX) {
            break;
        }
        if (!first)
            resp_put(&r, ";", 1);
        else if (r.s)
            r.s[2] = cap ? '1' : '0';
        first = false;
        resp_put(&r, buf + i, (size_t)span);
        if (!cap) break;
        /* Boolean capabilities reply without '=' or a value. */
        if (*cap)
            resp_put(&r, "=", 1);
        for (const char *c = cap; *c; c++) {
            unsigned char b = (unsigned char)*c;
            char pair[2] = { hex[b >> 4], hex[b & 15] };
            resp_put(&r, pair, 2);
        }
        i += span;
        if (i < len) i++;
        if (r.len >= XTGETTCAP_REPLY_MAX)
            break;
    }
    resp_put(&r, "\033\\", 2);
    if (!r.failed)
        send_response(t, r.s);
    free(r.s);
}

static int dcs_param_int(const char **p, const char *end)
{
    int v = 0, any = 0;
    while (*p < end && **p >= '0' && **p <= '9') {
        int digit = **p - '0';
        v = v < 214748364 || (v == 214748364 && digit <= 7) ? v * 10 + (int)digit : INT_MAX;
        (*p)++;
        any = 1;
    }
    if (*p < end && **p == ';') (*p)++;
    return any ? v : -1;
}

static int dcs_param_chr(const char **p, const char *end)
{
    if (*p >= end) return -1;
    int v = (unsigned char)*(*p)++;
    if (*p < end && **p == ';') (*p)++;
    return v;
}

static void restore_deccir(struct wsap_vtcore *t, const char *p, const char *end)
{
    int row = dcs_param_int(&p, end);
    if (row <= 0 || row > t->rows) return;
    int col = dcs_param_int(&p, end);
    if (col <= 0 || col > t->cols) return;
    if (dcs_param_int(&p, end) != 1) return;
    sc_restore_position(t, col - 1, row - 1);
    int rend = dcs_param_chr(&p, end);
    if ((rend & 0xf0) != 0x40) return;
    t->bold = rend & 1;
    t->underline = (rend & 2) ? 1 : 0;
    t->cur_pad = (uint16_t)((rend & 4) ? t->cur_pad | CELL_EXT_BLINK : t->cur_pad & ~CELL_EXT_BLINK);
    pen_sync_ext(t);
    t->inverse = (rend & 8) != 0;
    int attr = dcs_param_chr(&p, end);
    if ((attr & 0xf0) != 0x40) return;
    pen_set_protected(t, attr & 1);
    int flag = dcs_param_chr(&p, end);
    if ((flag & 0xf0) != 0x40) return;
    t->autowrap = (flag & 8) != 0;
    bool origin = (flag & 1) != 0;
    if (t->origin_mode != origin) {
        t->origin_mode = origin;
        sc_restore_position(t, col - 1, row - 1);
    }
    /* Like xterm, apply each field before the next one is read, so a malformed
     * tail keeps the fields before it. */
    struct charset_state *cs = &t->charsets;
    cs->ss = (flag & 4) ? 3 : (flag & 2) ? 2 : 0;
    wsap_vtcore_charset_sync(t);
    int gl = dcs_param_chr(&p, end) - '0';
    if (gl < 0 || gl > 3) return;
    cs->gl = (uint8_t)gl;
    wsap_vtcore_charset_sync(t);
    int gr = dcs_param_chr(&p, end) - '0';
    if (gr < 0 || gr > 3) return;
    cs->gr = (uint8_t)gr;
    /* Bit n of Scss is set when Gn holds a 96-character set. */
    int sizes = dcs_param_chr(&p, end);
    if ((sizes & 0xf0) != 0x40) return;
    for (int i = 0; i < 4 && p < end; i++) {
        char inter = 0, final = *p++;
        if ((final == '%' || final == '&' || final == '"') && p < end) {
            inter = final;
            final = *p++;
        }
        wsap_vtcore_charset_designate(t, i, inter, final, (sizes >> i) & 1);
    }
}

static void restore_dectabsr(struct wsap_vtcore *t, const char *p, const char *end)
{
    wsap_vtcore_tabs_clear(t);
    t->custom_tabs = true;
    int stop = 0, any = 0;
    for (; p < end; p++) {
        if (*p >= '0' && *p <= '9') {
            int digit = *p - '0';
            stop = stop < 214748364 || (stop == 214748364 && digit <= 7) ? stop * 10 + (int)digit : INT_MAX;
            any = 1;
        } else if (*p == '/') {
            if (any && --stop >= 0) wsap_vtcore_tab_set(t, stop);
            stop = any = 0;
        } else {
            return;
        }
    }
    if (any && --stop >= 0) wsap_vtcore_tab_set(t, stop);
}

static bool dcs_reserve(struct wsap_vtcore *t, size_t extra)
{
    size_t need = (size_t)t->dcs_len + extra;
    if (need <= t->dcs_cap)
        return true;
    if (t->dcs_cap >= WSAP_VTCORE_OSC_MAX)
        return false;
    size_t cap = wsap_vtcore_grow_cap(t->dcs_cap ? t->dcs_cap : 256, need);
    if (cap > WSAP_VTCORE_OSC_MAX)
        cap = WSAP_VTCORE_OSC_MAX;
    char *p = realloc(t->dcs_buf, cap);
    if (!p)
        return false;
    t->dcs_buf = p;
    t->dcs_cap = cap;
    return need <= cap;
}

static void dcs_dispatch(struct wsap_vtcore *t, bool st)
{
    if (wsap_vtcore_str_was_truncated(t))
        return;
    const char *buf = t->dcs_buf;
    int len = t->dcs_len;
    if (st && t->graphics_receive && !t->dcs_graphics_disabled &&
        wsap_vtcore_sixel_dispatch(t, buf, (size_t)len))
        return;
    char resp[512];
    if (len < 2) return;
    if (buf[0] == '+' && buf[1] == 'q') {
        dcs_xtgettcap(t, buf + 2, len - 2);
    } else if (buf[0] == '+' && buf[1] == 'p') {
        int n = dcs_decode_hex(buf + 2, len - 2, t->tcap_name, sizeof(t->tcap_name) - 1);
        if (n >= 0) t->tcap_name[n] = 0;
    } else if (buf[0] == '+' && buf[1] == 'Q') {
        int span = 0;
        while (span < len - 2 && buf[2 + span] != ';') span++;
        if (dcs_is_hex(buf + 2, span)) {
            struct resp_buf r = {0};
            resp_put(&r, "\033P0+R", 5);
            resp_put(&r, buf + 2, (size_t)span);
            resp_put(&r, "\033\\", 2);
            if (!r.failed)
                send_response(t, r.s);
            free(r.s);
        }
    } else if (buf[0] == '$' && buf[1] == 'q') {
        const char *spec = buf + 2;
        int slen = len - 2, p;
        if (slen == 2 && spec[0] == ' ' && spec[1] == 'q') {
            int shape = t->cursor_style == WSAP_VTCORE_CURSOR_BLOCK ? (t->cursor_blink ? 1 : 2)
                  : t->cursor_style == WSAP_VTCORE_CURSOR_UNDERLINE ? (t->cursor_blink ? 3 : 4)
                  : (t->cursor_blink ? 5 : 6);
            p = snprintf(resp, sizeof(resp), "\033P1$r%d q\033\\", shape);
        } else if (slen == 1 && spec[0] == 'm') {
            char sgr[256] = "";
            sgr_serialize(t, sgr, sizeof(sgr));
            p = snprintf(resp, sizeof(resp), "\033P1$r%sm\033\\", sgr);
        } else if (slen == 1 && spec[0] == 'r') {
            p = snprintf(resp, sizeof(resp), "\033P1$r%d;%dr\033\\",
                         t->scroll_top + 1, t->scroll_bottom + 1);
        } else if (slen == 1 && spec[0] == 's') {
            p = snprintf(resp, sizeof(resp), "\033P1$r%d;%ds\033\\",
                         t->left_margin + 1, t->right_margin + 1);
        } else if (slen == 1 && spec[0] == 't') {
            p = snprintf(resp, sizeof(resp), "\033P1$r%dt\033\\", t->rows);
        } else if (slen == 2 && spec[0] == '"' && spec[1] == 'p') {
            p = snprintf(resp, sizeof(resp), "\033P1$r64;1\"p\033\\");
        } else if (slen == 2 && spec[0] == '"' && spec[1] == 'q') {
            p = snprintf(resp, sizeof(resp), "\033P1$r%d\"q\033\\",
                         (t->cur_pad & CELL_EXT_PROTECTED) ? 1 : 0);
        } else if (slen == 2 && spec[0] == '$' && spec[1] == '|') {
            p = snprintf(resp, sizeof(resp), "\033P1$r%d$|\033\\", t->cols);
        } else if (slen == 2 && spec[0] == '$' && spec[1] == '}') {
            p = snprintf(resp, sizeof(resp), "\033P1$r0$}\033\\");
        } else if (slen == 2 && spec[0] == '$' && spec[1] == '~') {
            p = snprintf(resp, sizeof(resp), "\033P1$r0$~\033\\");
        } else if (slen == 2 && spec[0] == '*' && spec[1] == 'x') {
            p = snprintf(resp, sizeof(resp), "\033P1$r%d*x\033\\", t->decsace);
        } else if (slen == 2 && spec[0] == '*' && spec[1] == '|') {
            p = snprintf(resp, sizeof(resp), "\033P1$r%d*|\033\\", t->rows);
        } else {
            p = snprintf(resp, sizeof(resp), "\033P0$r\033\\");
        }
        (void)p;
        send_response(t, resp);
    } else if (buf[0] == '=' && len >= 3 && buf[len - 1] == 's') {
        const char *p = buf + 1, *end = buf + len;
        int mode = dcs_param_int(&p, end);
        if (mode == 1) wsap_vtcore_sync_begin(t);
        else if (mode == 2) t->synchronized_output = false;
    } else if (buf[0] >= '0' && buf[0] <= '9') {
        const char *p = buf, *end = buf + len;
        int ps = dcs_param_int(&p, end);
        while (p < end && *p == ';') { p++; dcs_param_int(&p, end); }
        if (end - p >= 2 && p[0] == '$' && p[1] == 't') {
            if (ps == 1) restore_deccir(t, p + 2, end);
            else if (ps == 2) restore_dectabsr(t, p + 2, end);
        }
    }
}

static void soft_reset(struct wsap_vtcore *t)
{
    t->application_cursor = t->application_keypad = t->backarrow_sends_bs = false;
    t->insert_mode = t->origin_mode = t->reverse_video = t->lnm = false;
    t->focus_events = t->synchronized_output = t->lr_margin_mode = false;
    t->reverse_wrap = t->reverse_wrap_ext = false;
    t->sixel_fixed = t->sixel_scroll_right = false;
    t->mouse_mode = t->mouse_encoding = 0;
    t->bracketed_paste = false;
    t->color_scheme_reports = t->resize_reports = false;
    t->autowrap = t->cursor_visible = true;
    t->cursor_blink = t->default_cursor_blink;
    t->cursor_blink_mode = false;
    t->cursor_style = t->default_cursor_style;
    reset_margins(t);
    t->saved = t->other_saved = wsap_vtcore_saved_cursor_initial();
    t->decsace = 0;
    memset(t->keyboard, 0, sizeof(t->keyboard));
    t->modify_other_keys = 0;
    t->format_other_keys = false;
    reset_sgr(t);
    t->base_pad = t->cur_pad = 0;
    t->charsets = charset_state_initial();
    wsap_vtcore_charset_sync(t);
    wsap_vtcore_osc_end(t);
    wsap_vtcore_dcs_end(t);
}

static inline void sgr_set_slot(struct wsap_vtcore *t, int code, uint32_t c)
{
    if (code == 38) t->cur_fg = c;
    else if (code == 48) t->cur_bg = c;
    else t->cur_ul = c;
}

static inline void handle_sgr(struct wsap_vtcore *t, const struct csi *csi)
{
    if (csi->nparams == 0) {
        reset_sgr(t);
        return;
    }

    if (csi->nparams == 1 && !csi->subparams) {
        int p = csi->params[0];
        if (p == 0) { reset_sgr(t); return; }
        if ((unsigned)(p - 30) < 8) { t->cur_fg = wsap_vtcore_color_index(p - 30); return; }
        if ((unsigned)(p - 40) < 8) { t->cur_bg = wsap_vtcore_color_index(p - 40); return; }
        if ((unsigned)(p - 90) < 8) { t->cur_fg = wsap_vtcore_color_index(p - 90 + 8); return; }
        if ((unsigned)(p - 100) < 8) { t->cur_bg = wsap_vtcore_color_index(p - 100 + 8); return; }
        if (p == 1) { t->bold = true; return; }
        if (p == 39) { t->cur_fg = WSAP_VTCORE_COLOR_FG; return; }
        if (p == 49) { t->cur_bg = WSAP_VTCORE_COLOR_BG; return; }
    }

    if (!csi->subparams) {
        if (csi->nparams == 5 && csi->params[1] == 2 &&
            (csi->params[0] == 38 || csi->params[0] == 48)) {
            sgr_set_slot(t, csi->params[0],
                         wsap_vtcore_rgb(csi->params[2], csi->params[3], csi->params[4]));
            return;
        }

        if (csi->nparams == 10 && csi->params[1] == 2 && csi->params[6] == 2 &&
            (csi->params[0] == 38 || csi->params[0] == 48) &&
            csi->params[5] == (csi->params[0] == 38 ? 48 : 38)) {
            sgr_set_slot(t, csi->params[0],
                         wsap_vtcore_rgb(csi->params[2], csi->params[3], csi->params[4]));
            sgr_set_slot(t, csi->params[5],
                         wsap_vtcore_rgb(csi->params[7], csi->params[8], csi->params[9]));
            return;
        }

        if (csi->nparams == 3 && csi->params[1] == 5 &&
            (csi->params[0] == 38 || csi->params[0] == 48) &&
            (unsigned)csi->params[2] < 256) {
            sgr_set_slot(t, csi->params[0], wsap_vtcore_color_index(csi->params[2]));
            return;
        }

        if (csi->nparams == 6 && csi->params[1] == 5 && csi->params[4] == 5 &&
            (csi->params[0] == 38 || csi->params[0] == 48) &&
            csi->params[3] == (csi->params[0] == 38 ? 48 : 38) &&
            (unsigned)csi->params[2] < 256 && (unsigned)csi->params[5] < 256) {
            sgr_set_slot(t, csi->params[0], wsap_vtcore_color_index(csi->params[2]));
            sgr_set_slot(t, csi->params[3], wsap_vtcore_color_index(csi->params[5]));
            return;
        }
    }

    uint8_t attrs = (t->bold ? PEN_ATTR_BOLD : 0) |
                    (t->faint ? PEN_ATTR_FAINT : 0) |
                    (t->italic ? PEN_ATTR_ITALIC : 0) |
                    (t->strike ? PEN_ATTR_STRIKE : 0) |
                    (t->overline ? PEN_ATTR_OVERLINE : 0) |
                    (t->inverse ? PEN_ATTR_INVERSE : 0) |
                    ((t->cur_pad & CELL_EXT_BLINK) ? PEN_ATTR_BLINK : 0) |
                    ((t->cur_pad & CELL_EXT_CONCEAL) ? PEN_ATTR_CONCEAL : 0);
    struct wsap_vtcore_pen pen = {
        .fg = t->cur_fg, .bg = t->cur_bg, .ul = t->cur_ul,
        .underline = t->underline,
        .attrs = attrs,
    };
    uint32_t old_ul = t->cur_ul;
    sgr_apply(&pen, csi->params, csi->nparams, csi->subparams);
    t->cur_fg = pen.fg;
    t->cur_bg = pen.bg;
    t->cur_ul = pen.ul;
    t->underline = pen.underline;
    t->bold = (pen.attrs & PEN_ATTR_BOLD) != 0;
    t->faint = (pen.attrs & PEN_ATTR_FAINT) != 0;
    t->italic = (pen.attrs & PEN_ATTR_ITALIC) != 0;
    t->strike = (pen.attrs & PEN_ATTR_STRIKE) != 0;
    t->overline = (pen.attrs & PEN_ATTR_OVERLINE) != 0;
    t->inverse = (pen.attrs & PEN_ATTR_INVERSE) != 0;
    t->cur_pad = (uint16_t)((t->cur_pad & ~(CELL_EXT_BLINK | CELL_EXT_CONCEAL)) |
                            ((pen.attrs & PEN_ATTR_BLINK) ? CELL_EXT_BLINK : 0) |
                            ((pen.attrs & PEN_ATTR_CONCEAL) ? CELL_EXT_CONCEAL : 0));
    if (t->cur_ul != old_ul)
        wsap_vtcore_style_update(t);
    pen_sync_ext(t);
}

#define WSAP_VTCORE_PRIV_MODE_FIELDS(X) \
    X(1,    application_cursor) \
    X(12,   cursor_blink_mode) \
    X(25,   cursor_visible) \
    X(42,   nrcs) \
    X(45,   reverse_wrap) \
    X(66,   application_keypad) \
    X(67,   backarrow_sends_bs) \
    X(1004, focus_events) \
    X(1007, alternate_scroll) \
    X(1045, reverse_wrap_ext) \
    X(2004, bracketed_paste)

/* The DECRQM value of a mode that the core always applies: DECANM (no VT52
 * mode), alternate screen switches (1046), and grapheme clusters (2027).
 * ANSI mode 12 (SRM) reports this value too, because the core never echoes
 * input. */
#define MODE_PERMANENT 3

#define WSAP_VTCORE_ANSI_MODE_FIELDS(X) \
    X(4,  insert_mode) \
    X(20, lnm)

static int mode_get(const struct wsap_vtcore *t, int mode, bool priv)
{
    if (priv) {
        switch (mode) {
#define MODE_FIELD_GET(n, f) case n: return t->f;
        WSAP_VTCORE_PRIV_MODE_FIELDS(MODE_FIELD_GET)
#undef MODE_FIELD_GET
        case 5: return t->reverse_video;
        case 6: return t->origin_mode;
        case 7: return t->autowrap;
        case 47: case 1047: case 1049: return t->alternate;
        case 69: return t->lr_margin_mode;
        case 80: return t->graphics_receive ? (int)t->sixel_fixed : -1;
        case 8452: return t->graphics_receive ? (int)t->sixel_scroll_right : -1;
        case 1048: return 0;
        case 2026: return t->synchronized_output;
        case 2: case 1046: case 2027: return MODE_PERMANENT;
        case 2031: return t->color_scheme_reports;
        case 2048: return t->resize_reports;
        default: break;
        }
        if (mode_is_mouse(mode)) return t->mouse_mode == mode;
        if (mode_is_mouse_enc(mode)) return t->mouse_encoding == mode;
        return -1;
    }
    switch (mode) {
#define MODE_FIELD_GET(n, f) case n: return t->f;
    WSAP_VTCORE_ANSI_MODE_FIELDS(MODE_FIELD_GET)
#undef MODE_FIELD_GET
    case 12: return MODE_PERMANENT;
    }
    return -1;
}

static void mode_set(struct wsap_vtcore *t, int mode, bool enabled, bool priv)
{
    if (!priv) {
        switch (mode) {
#define MODE_FIELD_SET(n, f) case n: t->f = enabled; break;
        WSAP_VTCORE_ANSI_MODE_FIELDS(MODE_FIELD_SET)
#undef MODE_FIELD_SET
        }
        return;
    }
    switch (mode) {
#define MODE_FIELD_SET(n, f) case n: t->f = enabled; return;
    WSAP_VTCORE_PRIV_MODE_FIELDS(MODE_FIELD_SET)
#undef MODE_FIELD_SET
    default: break;
    }
    if (mode == 5) {
        if (t->reverse_video != enabled) {
            t->reverse_video = enabled;
            t->full_gen++;
        }
    } else if (mode == 6) {
        t->origin_mode = enabled;
        sc_home(t);
    } else if (mode == 7) {
        t->autowrap = enabled;
        t->edge = EDGE_NONE;
    } else if (mode == 1048) {
        if (enabled) t->saved = wsap_vtcore_cursor_save(t);
        else sc_restore_cursor(t, &t->saved);
    } else if (mode == 47 || mode == 1047 || mode == 1049) {
        bool clear = enabled ? mode == 1049 : mode == 1047;
        wsap_vtcore_screen_set_alternate(t, enabled, clear, mode == 1049);
    } else if (mode_is_mouse(mode)) {
        t->mouse_mode = enabled ? mode : 0;
    } else if (mode == 69) {
        /* Setting DECLRMM makes all rows single width (xterm). */
        if (enabled)
            wsap_vtcore_screen_reset_line_sizes(t);
        else {
            t->left_margin = 0;
            t->right_margin = t->cols - 1;
        }
        t->lr_margin_mode = enabled;
        sync_lr_partial(t);
    } else if (mode_is_mouse_enc(mode)) {
        /* Reset only the named encoding, matching xterm. */
        if (enabled || t->mouse_encoding == mode)
            t->mouse_encoding = enabled ? mode : 0;
    } else if (mode == 80 && t->graphics_receive) {
        t->sixel_fixed = enabled;
    } else if (mode == 8452 && t->graphics_receive) {
        t->sixel_scroll_right = enabled;
    } else if (mode == 2026) {
        if (enabled) wsap_vtcore_sync_begin(t);
        else t->synchronized_output = false;
    } else if (mode == 2031) {
        t->color_scheme_reports = enabled;
    } else if (mode == 2048) {
        t->resize_reports = enabled;
        if (enabled)
            wsap_vtcore_report_size(t);
    }
}

static struct saved_mode *saved_mode_find(struct wsap_vtcore *t, int mode)
{
    for (int i = 0; i < t->saved_modes_len; i++)
        if (t->saved_modes[i].mode == mode)
            return &t->saved_modes[i];
    return NULL;
}

/* XTSAVE (CSI ? Pm s) and XTRESTORE (CSI ? Pm r) keep one value for each
 * DEC private mode. They skip unknown and permanent modes, so the table
 * cannot fill. XTRESTORE changes a mode only when its value differs. Mode
 * 1048 saves and restores the cursor, as xterm does. */
static WSAP_VTCORE_NOINLINE void save_restore_modes(struct wsap_vtcore *t, const struct csi *csi,
                                                    bool save)
{
    for (int p = 0; p < csi->nparams; p++) {
        int mode = csi->params[p], value = mode_get(t, mode, true);
        struct saved_mode *s = saved_mode_find(t, mode);
        if (!save) {
            if (s && (mode == 1048 || value != s->set))
                mode_set(t, mode, s->set, true);
            continue;
        }
        if (value != 0 && value != 1)
            continue;
        if (mode == 1048)
            mode_set(t, mode, true, true);
        if (!s && t->saved_modes_len < SAVED_MODES_MAX)
            s = &t->saved_modes[t->saved_modes_len++];
        if (s)
            *s = (struct saved_mode){ .mode = (uint16_t)mode, .set = value };
    }
}

/* CPR (CSI 6 n) and DECXCPR (CSI ? 6 n). DECXCPR adds page 1. */
static WSAP_VTCORE_NOINLINE void report_cursor(struct wsap_vtcore *t, bool dec)
{
    char reply[48];
    snprintf(reply, sizeof(reply), "\033[%s%d;%d%sR", dec ? "?" : "",
             t->cursor_y - cursor_top(t) + 1, t->cursor_x - cursor_left(t) + 1,
             dec ? ";1" : "");
    send_response(t, reply);
}

/* Only resource 4 is implemented. An omitted Pp selects all resources for
 * mutating requests (XTMODKEYS, XTFMTKEYS, CSI > n); queries (XTQMODKEYS,
 * XTQFMTKEYS) require resource 4 explicitly. */
static WSAP_VTCORE_NOINLINE void modify_keys(struct wsap_vtcore *t, const struct csi *csi)
{
    bool query = csi->prefix == '?' && csi->final == 'm';
    int resource = csi->params[0], value = csi->nparams > 1 ? csi->params[1] : 0;
    char reply[32];
    if (csi->intermediate || csi->subparams || (csi->prefix != '>' && !query) ||
        (resource != 4 && (resource || query || csi->final == 'g')))
        return;
    if (query || csi->final == 'g') {
        snprintf(reply, sizeof(reply), "\033[>4;%u%c",
                 query ? t->modify_other_keys : t->format_other_keys, query ? 'm' : 'f');
        send_response(t, reply);
    } else if (csi->final == 'f') {
        t->format_other_keys = value == 1;
    } else {
        t->modify_other_keys = csi->final == 'n' || value <= 0 ? 0 : value > 1 ? 2 : 1;
    }
}

/* Window operations (CSI Ps ; Ps t). With an unknown cell size, pixel reports
 * give zero. */
static WSAP_VTCORE_NOINLINE void window_op(struct wsap_vtcore *t, const struct csi *csi)
{
    char reply[64];
    int op = csi->params[0];
    switch (op) {
    case 14: /* text area in pixels */
    case 16: /* cell in pixels */ {
        long long h = t->cell_pixels.y, w = t->cell_pixels.x;
        if (op == 14) {
            h *= t->rows;
            w *= t->cols;
        }
        snprintf(reply, sizeof(reply), "\033[%d;%lld;%lldt", op - 10, h, w);
        send_response(t, reply);
        break;
    }
    case 18: /* text area in characters */
    case 19: /* screen in characters */
        snprintf(reply, sizeof(reply), "\033[%d;%d;%dt", op - 10, t->rows, t->cols);
        send_response(t, reply);
        break;
    case 22: /* push title */
    case 23: /* pop title */
        /* Ps 0, 1, and 2 select the same title. An xterm stack index is not supported. */
        if ((csi->nparams > 1 && (unsigned)csi->params[1] > 2) ||
            (csi->nparams > 2 && csi->params[2]))
            break;
        if (op == 22)
            wsap_vtcore_title_push(t);
        else
            wsap_vtcore_title_pop(t);
        break;
    default:
        break;
    }
}

static inline void move_v(struct wsap_vtcore *t, int n, bool col0)
{
    int top = t->cursor_y >= t->scroll_top ? t->scroll_top : 0;
    int bottom = t->cursor_y <= t->scroll_bottom ? t->scroll_bottom : t->rows - 1;
    int y = n < 0 ? (t->cursor_y - top >= -n ? t->cursor_y + n : top)
                 : (n < bottom - t->cursor_y ? t->cursor_y + n : bottom);
    sc_move(t, col0 ? lr_cr_column(t) : t->cursor_x, y);
}
/* Relative motion stops at a margin when the cursor starts inside it. */
static inline void move_h(struct wsap_vtcore *t, int n)
{
    int left = lr_left_limit(t), right = lr_right_limit(t);
    int x = n < 0 ? (t->cursor_x - left >= -n ? t->cursor_x + n : left)
                 : (n < right - t->cursor_x ? t->cursor_x + n : right);
    sc_move(t, x, t->cursor_y);
}

/* Rectangle and column edits. Each has an intermediate byte, so they are
 * rare. Keep them out of the inline dispatcher. Return true when csi is one
 * of them.
 */
static WSAP_VTCORE_NOINLINE bool dispatch_csi_edit(struct wsap_vtcore *t, const struct csi *csi)
{
    char inter = csi->intermediate, final = csi->final;
    bool edit = (inter == ' ' && (final == '@' || final == 'A')) ||
                (inter == '\'' && (final == '}' || final == '~')) ||
                (inter == '$' && (final == 'x' || final == 'z' || final == 'v' || final == 't'));
    if (!edit)
        return false;
    if (csi->prefix || csi->subparams)
        return true;
    int left = t->lr_margin_mode ? t->left_margin : 0;
    switch (final) {
    case '@': /* SL */
        wsap_vtcore_screen_shift_cols(t, left, csi_count(csi), false);
        break;
    case 'A': /* SR */
        wsap_vtcore_screen_shift_cols(t, left, csi_count(csi), true);
        break;
    case '}': /* DECIC */
    case '~': /* DECDC */
        /* They act only when the cursor is inside the margins. */
        if (t->cursor_y >= t->scroll_top && t->cursor_y <= t->scroll_bottom &&
            lr_col_in_margins(t, t->cursor_x))
            wsap_vtcore_screen_shift_cols(t, t->cursor_x, csi_count(csi), final == '}');
        break;
    case 'x':
        wsap_vtcore_sc_decfra(t, csi);
        break;
    case 'z':
        wsap_vtcore_sc_decera(t, csi);
        break;
    case 'v':
        wsap_vtcore_sc_deccra(t, csi);
        break;
    case 't':
        wsap_vtcore_sc_decrara(t, csi);
        break;
    default:
        break;
    }
    return true;
}

static inline WSAP_VTCORE_ALWAYS_INLINE void dispatch_csi(struct wsap_vtcore *t, const struct csi *csi)
{
    if (WSAP_VTCORE_EXPECT(csi->final == 'm', 1)) {
        if (WSAP_VTCORE_EXPECT(!csi->prefix && !csi->intermediate, 1))
            handle_sgr(t, csi);
        else
            modify_keys(t, csi);
        return;
    }
    if (WSAP_VTCORE_EXPECT(csi->final == 'H' || csi->final == 'f', 0)) {
        if (WSAP_VTCORE_EXPECT(!csi->prefix && !csi->intermediate && !csi->subparams, 1)) {
            int64_t r = (int64_t)(csi->params[0] > 0 ? csi->params[0] - 1 : 0) + cursor_top(t);
            if (r > cursor_bottom(t)) r = cursor_bottom(t);
            int64_t c = (int64_t)(csi->nparams > 1 && csi->params[1] > 0 ? csi->params[1] - 1 : 0) + cursor_left(t);
            if (c > cursor_right(t)) c = cursor_right(t);
            sc_move(t, (int)c, (int)r);
        } else if (csi->final == 'f') {
            modify_keys(t, csi);
        }
        return;
    }

    if (csi->intermediate) {
        if (dispatch_csi_edit(t, csi))
            return;
        bool plain = (csi->final == 'q' && csi->intermediate == ' ') ||
                     (csi->final == 'q' && csi->intermediate == '"') ||
                     (csi->final == 'p' && csi->intermediate == '!') ||
                     (csi->final == 'x' && csi->intermediate == '*') ||
                     (csi->final == '{' && csi->intermediate == '$');
        if (plain) {
            if (csi->prefix || csi->subparams) return;
        } else if (csi->final == 'p' && csi->intermediate == '$') {
            if (csi->subparams) return;
        } else if (csi->final == 'r' && csi->intermediate == '$') {
            if (csi->prefix) return;
        } else {
            return;
        }
    }
    if (csi->prefix == '>' && (csi->final == 'g' || csi->final == 'n')) {
        modify_keys(t, csi);
        return;
    }
    if (csi->prefix) {
        if (csi->final != 'u' &&
            !(csi->final == 'c' && (csi->prefix == '>' || csi->prefix == '=')) &&
            !(csi->final == 'q' && csi->prefix == '>' && !csi->intermediate) &&
            !(csi->final == 'p' && csi->intermediate == '$' && csi->prefix == '?') &&
            !(csi->final == 'W' && csi->prefix == '?') &&
            !((csi->final == 'J' || csi->final == 'K') && csi->prefix == '?') &&
            !(csi->final == 'n' && csi->prefix == '?') &&
            !((csi->final == 's' || csi->final == 'r') && csi->prefix == '?') &&
            !((csi->final == 'h' || csi->final == 'l') && csi->prefix == '?')) return;
    }
    if (csi->subparams && !(csi->intermediate == '$' && csi->final == 'r')) return;
    switch (csi->final) {
    case 'r': {
        if (csi->intermediate == '$') {
            wsap_vtcore_sc_deccara(t, csi);
            break;
        }
        if (csi->prefix == '?') {
            save_restore_modes(t, csi, false);
            break;
        }
        if (csi->prefix || csi->intermediate) break;
        int top = csi_count(csi) - 1;
        int bottom = csi->nparams > 1 && csi->params[1] ? csi->params[1] - 1 : t->rows - 1;
        if (bottom >= t->rows) bottom = t->rows - 1;
        if (top < bottom) {
            t->scroll_top = top;
            t->scroll_bottom = bottom;
            sc_home(t);
        }
        break;
    }
    case 'L':
    case 'M':
        /* Outside the margins, IL and DL do nothing. */
        if (csi->prefix || t->cursor_y < t->scroll_top || t->cursor_y > t->scroll_bottom ||
            !lr_col_in_margins(t, t->cursor_x))
            break;
        if (t->lr_partial)
            wsap_vtcore_screen_scroll_rect(t, t->cursor_y, t->scroll_bottom, t->left_margin,
                                           t->right_margin, csi_count(csi), csi->final == 'L');
        else
            wsap_vtcore_screen_scroll_region(t, t->cursor_y, t->scroll_bottom,
                                      csi_count(csi), csi->final == 'L', false);
        sc_move(t, t->lr_margin_mode ? t->left_margin : 0, t->cursor_y);
        break;
    case 'S':
    case 'T':
        if (csi->prefix || csi->nparams > 1) break;
        {
            uint8_t edge = t->edge;
            if (t->lr_partial)
                wsap_vtcore_screen_scroll_rect(t, t->scroll_top, t->scroll_bottom, t->left_margin,
                                               t->right_margin, csi_count(csi), csi->final == 'T');
            else
                wsap_vtcore_screen_scroll_region(t, t->scroll_top, t->scroll_bottom,
                                          csi_count(csi), csi->final == 'T', true);
            t->edge = edge;
        }
        break;
    case 'd': {
        int64_t r = (int64_t)csi_count(csi) - 1 + cursor_top(t);
        if (r > cursor_bottom(t)) r = cursor_bottom(t);
        sc_move(t, t->cursor_x, (int)r);
        break;
    }
    case 'b':
        wsap_vtcore_text_repeat(t, csi_count(csi));
        break;
    case 'A': move_v(t, -csi_count(csi), false); break;
    case 'B': move_v(t,  csi_count(csi), false); break;
    case 'E': move_v(t,  csi_count(csi), true);  break;
    case 'F': move_v(t, -csi_count(csi), true);  break;
    /* VPR and HPR clamp to scroll margins only in origin mode. */
    case 'e': sc_restore_position(t, t->cursor_x, t->cursor_y + csi_count_max(csi, t->rows)); break;
    case 'a': sc_restore_position(t, t->cursor_x + csi_count_max(csi, t->cols), t->cursor_y); break;
    case 'C': move_h(t,  csi_count(csi)); break;
    case 'D':
        if (WSAP_VTCORE_EXPECT(sc_reverse_wrap(t), 0))
            wsap_vtcore_sc_cursor_back(t, csi_count(csi));
        else
            move_h(t, -csi_count(csi));
        break;
    case 'G':
    case '`': {
        int64_t x = (int64_t)csi_count(csi) - 1 + cursor_left(t);
        sc_move(t, (int)(x > cursor_right(t) ? cursor_right(t) : x), t->cursor_y);
        break;
    }
    case 's':
        /* With DECLRMM set, CSI s is DECSLRM, also with no parameters. */
        if (!csi->prefix && t->lr_margin_mode) {
            int left = csi_count(csi) - 1;
            int right = csi->nparams > 1 && csi->params[1] > 0 ? csi->params[1] - 1 : t->cols - 1;
            if (right >= t->cols) right = t->cols - 1;
            if (left < right) {
                t->left_margin = left; t->right_margin = right;
                sync_lr_partial(t);
                sc_home(t);
            }
        } else if (!csi->prefix) {
            t->saved = wsap_vtcore_cursor_save(t);
        } else if (csi->prefix == '?') {
            save_restore_modes(t, csi, true);
        }
        break;
    case 'I':
    case 'Z':
        wsap_vtcore_sc_tab(t, csi->final == 'I' ? csi_count(csi) : -csi_count(csi));
        break;
    case 'g':
        if (csi->params[0] == 0) {
            wsap_vtcore_tab_clear(t, t->cursor_x);
        } else if (csi->params[0] == 3) {
            wsap_vtcore_tabs_clear(t);
        }
        break;
    case 'W':
        if (csi->prefix == '?' && csi->params[0] == 5) {
            wsap_vtcore_tabs_clear(t);
            wsap_vtcore_tabs_default(t);
        }
        break;
    case 'n':
        if (csi->params[0] == 6) report_cursor(t, csi->prefix == '?');
        else if (!csi->prefix && csi->params[0] == 5) send_response(t, "\033[0n");
        else if (csi->prefix == '?' && csi->params[0] == 996) wsap_vtcore_report_color_scheme(t);
        break;
    case 'J':
        /* DECSED erases only the cells that DECSCA did not protect. */
        if (csi->prefix)
            wsap_vtcore_screen_selective_erase(t, csi->params[0]);
        else
            wsap_vtcore_screen_erase(t, csi->params[0]);
        break;
    case 'X': {
        int n = csi_count(csi);
        sc_erase_span(t, t->cursor_y, t->cursor_x,
                      n > t->cols - t->cursor_x ? t->cols : t->cursor_x + n);
        break;
    }
    case 'x':
        if (csi->intermediate == '*')
            t->decsace = (uint8_t)csi->params[0];
        break;
    case 'K':
        /* DECSEL erases only the cells that DECSCA did not protect. */
        if (csi->prefix)
            wsap_vtcore_screen_selective_erase_line(t, csi->params[0]);
        else
            wsap_vtcore_screen_erase_line(t, csi->params[0]);
        break;
    case '{':
        if (csi->intermediate == '$')
            wsap_vtcore_screen_selective_erase_rect(t, csi);
        break;
    case 'P':
        wsap_vtcore_screen_delete_chars(t, csi_count(csi));
        break;
    case '@':
        wsap_vtcore_screen_insert_chars(t, csi_count(csi));
        break;
    case 'c': {
        if (csi->prefix == '>')
            /* Version 10000 satisfies Emacs xterm.el (>= 242 for OSC 11/52,
             * with Pp == 0 to avoid gnome-terminal heuristics) and Vim
             * handle_version_response (2500..20000). */
            send_response(t, "\x1b[>0;10000;0c");
        else if (!csi->prefix && csi->params[0] == 0)
            send_response(t, t->graphics_receive ? "\x1b[?64;4;6;9;15;21;22;28;52c" : "\x1b[?64;6;9;15;21;22;28;52c");
        else if (csi->prefix == '=' && csi->params[0] == 0)
            send_response(t, "\x1bP!|00000000\x1b\\");
        break;
    }
    case 't':
        if (!csi->prefix)
            window_op(t, csi);
        break;
    case 'u': {
        if (!csi->prefix) { sc_restore_cursor(t, &t->saved); break; }
        if (csi->nparams > (csi->prefix == '=' ? 2 : 1)) break;
        struct keyboard_mode *k = &t->keyboard[t->alternate];
        unsigned flags = (unsigned)csi->params[0] & 31;
        if (csi->prefix == '?') {
            char reply[32];
            snprintf(reply, sizeof(reply), "\033[?%uu", k->flags);
            send_response(t, reply);
        } else if (csi->prefix == '>') {
            if (k->depth == KEYBOARD_STACK_SIZE) {
                memmove(k->saved, k->saved + 1, sizeof(k->saved) - sizeof(k->saved[0]));
                k->depth--;
            }
            k->saved[k->depth++] = k->flags;
            k->flags = flags;
        } else if (csi->prefix == '<') {
            unsigned count = (unsigned)csi_count(csi);
            if (count > k->depth) { k->depth = 0; k->flags = 0; }
            else { k->depth -= count; k->flags = k->saved[k->depth]; }
        } else if (csi->prefix == '=') {
            int mode = csi->nparams > 1 && csi->params[1] ? csi->params[1] : 1;
            if (mode == 1) k->flags = flags;
            else if (mode == 2) k->flags |= flags;
            else if (mode == 3) k->flags &= ~flags;
        }
        break;
    }
    case 'h':
    case 'l': {
        bool enabled = csi->final == 'h';
        bool priv = csi->prefix == '?';
        for (int p = 0; p < csi->nparams; p++)
            mode_set(t, csi->params[p], enabled, priv);
        break;
    }
    case 'q': {
        if (csi->prefix == '>' && !csi->intermediate &&
            (!csi->nparams || !csi->params[0])) {
            char resp[96];
            snprintf(resp, sizeof(resp), "\033P>|%s\033\\", t->name);
            send_response(t, resp);
        } else if (!csi->prefix && csi->intermediate == ' ') {
            wsap_vtcore_sc_set_cursor_style(t, csi->nparams > 0 ? csi->params[0] : 0);
        } else if (!csi->prefix && csi->intermediate == '"') {
            /* DECSCA: 1 protects new cells from selective erase. 0 and 2 do not. */
            int ps = csi->params[0];
            if (ps == 1 || ps == 0 || ps == 2)
                pen_set_protected(t, ps == 1);
        }
        break;
    }
    case 'p':
        if (csi->intermediate == '!') {
            soft_reset(t);
        } else if (csi->intermediate == '$' && csi->nparams >= 1) {
            char reply[32];
            int set = mode_get(t, csi->params[0], csi->prefix == '?');
            snprintf(reply, sizeof(reply), "\033[%s%d;%d$y",
                     csi->prefix == '?' ? "?" : "", csi->params[0],
                     set < 0 ? 0 : set ? set : 2);
            send_response(t, reply);
        }
        break;
    default:
        break;
    }
}

static void esc_tracef(const struct wsap_vtcore *t, const char *fmt, ...)
{
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    t->cb.trace(t->cb.ud, line);
}

#define ESC_TRACE(t, ...) \
    do { if ((t)->cb.trace) esc_tracef((t), __VA_ARGS__); } while (0)

static void dispatch_esc(struct wsap_vtcore *t, unsigned char ch)
{
    t->state = ST_GROUND;
    switch (ch) {
    case '=':
        t->application_keypad = true;
        break;
    case '>':
        t->application_keypad = false;
        break;
    case 'H':
        wsap_vtcore_tab_set(t, t->cursor_x);
        break;
    case 'c':
        wsap_vtcore_graphics_reset(t);
        if (t->alternate) wsap_vtcore_screen_set_alternate(t, false, false, true);
        wsap_vtcore_screen_clear_alternate(t);
        soft_reset(t);
        t->saved_modes_len = 0;
        wsap_vtcore_sc_reset(t);
        wsap_vtcore_title_stack_clear(t);
        wsap_vtcore_palette_reset_all(&t->palette);
        free(t->pointer_shape);
        t->pointer_shape = NULL;
        break;
    case '[':
        ESC_TRACE(t, "ESC[ → ST_CSI");
        t->state = ST_CSI;
        csi_parser_reset(&t->csi_parser);
        break;
    case ']':
        ESC_TRACE(t, "ESC] → ST_OSC");
        t->state = ST_OSC;
        wsap_vtcore_osc_end(t);
        t->str_truncated = false;
        break;
    case 'P':
        ESC_TRACE(t, "ESCP → ST_DCS");
        t->state = ST_DCS;
        wsap_vtcore_dcs_end(t);
        t->str_truncated = false;
        t->dcs_graphics_disabled = false;
        break;
    case '_':
        t->state = t->graphics_receive ? ST_APC_START : ST_IGNORE;
        wsap_vtcore_dcs_end(t);
        t->str_truncated = false;
        break;
    case '^':
    case 'X':
        t->state = ST_IGNORE;
        break;
    case 'n': /* LS2 */
    case 'o': /* LS3 */
    case '~': /* LS1R */
    case '}': /* LS2R */
    case '|': /* LS3R */
    case 'N': /* SS2 */
    case 'O': /* SS3 */
        wsap_vtcore_charset_shift(t, ch);
        break;
    case 'D':
    case 'E':
        sc_linefeed(t, 1);
        if (ch == 'E') sc_cr(t);
        break;
    case 'M':
        /* Outside the left and right margins, RI stops at the top margin. */
        if (t->cursor_y == t->scroll_top && !lr_col_in_margins(t, t->cursor_x))
            t->edge = EDGE_NONE;
        else if (t->cursor_y == t->scroll_top && t->lr_partial)
            wsap_vtcore_screen_scroll_rect(t, t->scroll_top, t->scroll_bottom,
                                           t->left_margin, t->right_margin, 1, true);
        else if (t->cursor_y == t->scroll_top)
            wsap_vtcore_screen_scroll_region(t, t->scroll_top, t->scroll_bottom, 1, true, false);
        else
            sc_move(t, t->cursor_x, t->cursor_y > 0 ? t->cursor_y - 1 : 0);
        break;
    case '6':
        /* DECBI: at the left margin, scroll the margin area right. */
        if (t->cursor_x == (t->lr_margin_mode ? t->left_margin : 0))
            wsap_vtcore_screen_shift_cols(t, t->cursor_x, 1, true);
        else
            move_h(t, -1);
        break;
    case '9':
        /* DECFI: at the right margin, scroll the margin area left. */
        if (t->cursor_x == (t->lr_margin_mode ? t->right_margin : t->cols - 1))
            wsap_vtcore_screen_shift_cols(t, t->lr_margin_mode ? t->left_margin : 0, 1, false);
        else
            move_h(t, 1);
        break;
    case '7':
        t->saved = wsap_vtcore_cursor_save(t);
        break;
    case '8':
        sc_restore_cursor(t, &t->saved);
        break;
    default:
        break;
    }
}

/* Dispatches ESC sequences with intermediate bytes (line sizes, DECALN, and
 * character set designators). Unrecognized sequences are ignored. */
static void dispatch_esc_inter(struct wsap_vtcore *t, unsigned char ch)
{
    static const char designators[] = "()*+-./";
    const char *d = strchr(designators, t->esc_inter[0]);
    t->state = ST_GROUND;
    if (d) {
        int i = (int)(d - designators);
        wsap_vtcore_charset_designate(t, i < 4 ? i : i - 3, t->esc_inter[1], (char)ch, i >= 4);
    } else if (t->esc_inter[0] == '#' && !t->esc_inter[1]) {
        switch (ch) {
        case '3': wsap_vtcore_sc_line_size(t, RF_LINE_DOUBLE_TOP); break;    /* DECDHL top half */
        case '4': wsap_vtcore_sc_line_size(t, RF_LINE_DOUBLE_BOTTOM); break; /* DECDHL bottom half */
        case '5': wsap_vtcore_sc_line_size(t, 0); break;                     /* DECSWL */
        case '6': wsap_vtcore_sc_line_size(t, RF_LINE_DOUBLE_WIDTH); break;  /* DECDWL */
        case '8': wsap_vtcore_sc_decaln(t); break;
        default: break;
        }
    }
}

static void apc_finish(struct wsap_vtcore *t, bool st)
{
    if (st && t->dcs_len && !wsap_vtcore_str_was_truncated(t))
        wsap_vtcore_kitty_dispatch(t, t->dcs_buf, (size_t)t->dcs_len);
    else
        wsap_vtcore_kitty_abort(t);
    wsap_vtcore_dcs_end(t);
    t->state = ST_GROUND;
}

void wsap_vtcore_escape_byte(struct wsap_vtcore *t, unsigned char ch)
{
    if (ch >= 0x80 && t->state != ST_OSC && t->state != ST_DCS && t->state != ST_IGNORE &&
        t->state != ST_APC_START && t->state != ST_APC && t->state != ST_APC_ESC) {
        ESC_TRACE(t, "  0x%02x in state %d → abort → ST_GROUND", ch, t->state);
        wsap_vtcore_osc_end(t);
        wsap_vtcore_dcs_end(t);
        t->state = ST_GROUND;
        wsap_vtcore_text_ground(t, ch);
        return;
    }
    switch (t->state) {
    case ST_ESC:
    case ST_ESC_INTER:
        ESC_TRACE(t, "  ESC+0x%02x('%c')", ch, ch >= 0x20 && ch < 0x7f ? ch : '.');
        if (ch == 0x18 || ch == 0x1a) {
            t->state = ST_GROUND;
        } else if (ch < 0x20) {
            /* C0 controls execute immediately without terminating the ESC sequence. */
            wsap_vtcore_text_ground(t, ch);
        } else if (ch < 0x30) {
            /* Supported sequences carry at most two intermediate bytes. */
            t->esc_inter[1] = t->esc_inter[1] ? 0x7f : t->esc_inter[0] ? (char)ch : 0;
            if (!t->esc_inter[0])
                t->esc_inter[0] = (char)ch;
            t->state = ST_ESC_INTER;
        } else if (ch != 0x7f) {
            if (t->state == ST_ESC)
                dispatch_esc(t, ch);
            else
                dispatch_esc_inter(t, ch);
        }
        break;
    case ST_CSI:
        if (ch == 0x1b) {
            ESC_TRACE(t, "  CSI interrupted by ESC");
            wsap_vtcore_escape_begin(t);
        } else if (ch == 0x18 || ch == 0x1a) {
            ESC_TRACE(t, "  CSI cancelled by 0x%02x", ch);
            t->state = ST_GROUND;
        } else if (ch < 0x20) {
            wsap_vtcore_text_ground(t, ch);
        }
        break;
    case ST_IGNORE:
        if (ch == 0x07 || ch == 0x18 || ch == 0x1a)
            t->state = ST_GROUND;
        else if (ch == 0x1b)
            t->state = ST_IGNORE_ESC;
        break;
    case ST_IGNORE_ESC:
        if (ch == '\\' || ch == 0x07 || ch == 0x18 || ch == 0x1a)
            t->state = ST_GROUND;
        else {
            wsap_vtcore_escape_begin(t);
            wsap_vtcore_escape_byte(t, ch);
        }
        break;
    case ST_APC_START:
        t->state = ch == 'G' ? ST_APC : ST_IGNORE;
        if (ch != 'G') wsap_vtcore_escape_byte(t, ch);
        break;
    case ST_APC:
        if (ch == 0x1b)
            t->state = ST_APC_ESC;
        else if (ch == 0x9c)
            apc_finish(t, true);
        else if (ch == 0x07 || ch == 0x18 || ch == 0x1a)
            apc_finish(t, false);
        else
            t->str_truncated = true;
        break;
    case ST_APC_ESC:
        apc_finish(t, ch == '\\');
        if (ch != '\\' && ch != 0x07 && ch != 0x18 && ch != 0x1a && ch != 0x9c) {
            wsap_vtcore_escape_begin(t);
            wsap_vtcore_escape_byte(t, ch);
        }
        break;
    case ST_OSC:
        if (ch == 0x07) {
            wsap_vtcore_osc_finish(t);
            t->state = ST_GROUND;
        } else if (ch == 0x1b) {
            t->state = ST_STR_ESC;
        } else if (ch == 0x18 || ch == 0x1a) {
            wsap_vtcore_osc_end(t);
            t->state = ST_GROUND;
        } else if (ch < 0x20) {
            /* Ignore other C0 controls inside an OSC string, matching xterm. */
        } else if (wsap_vtcore_osc_room(t) || wsap_vtcore_osc_grow(t)) {
            *wsap_vtcore_osc_tail(t) = (char)ch;
            t->osc_len++;
        } else {
            t->str_truncated = true;
        }
        break;
    case ST_DCS: {
        if (ch == 0x07 || (ch == 0x9c && wsap_vtcore_sixel_header(t->dcs_buf, (size_t)t->dcs_len))) {
            dcs_dispatch(t, ch != 0x07);
            wsap_vtcore_dcs_end(t);
            t->state = ST_GROUND;
        } else if (ch == 0x1b) {
            t->state = ST_DCS_ESC;
        } else if (ch == 0x18 || ch == 0x1a) {
            wsap_vtcore_dcs_end(t);
            t->state = ST_GROUND;
        } else if (dcs_reserve(t, 1)) {
            t->dcs_buf[t->dcs_len++] = (char)ch;
        } else {
            t->str_truncated = true;
        }
        break;
    }
    case ST_DCS_ESC:
        if (ch == '\\') {
            dcs_dispatch(t, true);
            wsap_vtcore_dcs_end(t);
            t->state = ST_GROUND;
        } else {
            wsap_vtcore_dcs_end(t);
            wsap_vtcore_escape_begin(t);
            wsap_vtcore_escape_byte(t, ch);
        }
        break;
    case ST_STR_ESC:
        if (ch == '\\') {
            wsap_vtcore_osc_finish(t);
            t->state = ST_GROUND;
        } else {
            wsap_vtcore_osc_end(t);
            wsap_vtcore_dcs_end(t);
            wsap_vtcore_escape_begin(t);
            wsap_vtcore_escape_byte(t, ch);
        }
        break;
    default:
        break;
    }
}

/* Linux console palette sequences ("ESC ] R" and "ESC ] P" followed by seven
 * hexadecimal digits) carry no string terminator. Matching xterm, consume them
 * silently and return to ground state after the final byte. */
static bool osc_linux_palette(struct wsap_vtcore *t, char ch)
{
    if (t->osc_len > 7)
        return false;
    const char *buf = t->osc_heap ? t->osc_heap : t->osc_buf;
    char first = t->osc_len ? buf[0] : ch;
    if (first == 'R') {
        if (t->osc_len != 0)
            return false;
        wsap_vtcore_osc_end(t);
        t->state = ST_GROUND;
        return true;
    }
    if (first != 'P')
        return false;
    if (t->osc_len > 0) {
        if (!isxdigit((unsigned char)ch))
            return false;
        for (int i = 1; i < t->osc_len; i++) {
            if (!isxdigit((unsigned char)buf[i]))
                return false;
        }
    }
    *wsap_vtcore_osc_tail(t) = ch;
    if (++t->osc_len == 8) {
        wsap_vtcore_osc_end(t);
        t->state = ST_GROUND;
    }
    return true;
}

static inline size_t esc_scan_ge20(const char *buf, size_t len)
{
    size_t i = 0;
#if defined(__aarch64__)
    const uint8x16_t k_20 = vdupq_n_u8(0x20);
    for (; i + 64 <= len; i += 64) {
        uint8x16_t m0 = vcltq_u8(vld1q_u8((const uint8_t *)buf + i), k_20);
        uint8x16_t m1 = vcltq_u8(vld1q_u8((const uint8_t *)buf + i + 16), k_20);
        uint8x16_t m2 = vcltq_u8(vld1q_u8((const uint8_t *)buf + i + 32), k_20);
        uint8x16_t m3 = vcltq_u8(vld1q_u8((const uint8_t *)buf + i + 48), k_20);
        uint64_t mask = neon_mask64(m0, m1, m2, m3);
        if (mask)
            return i + (size_t)wsap_vtcore_ctz64(mask);
    }
    for (; i + 16 <= len; i += 16) {
        uint8x16_t m = vcltq_u8(vld1q_u8((const uint8_t *)buf + i), k_20);
        uint64x2_t m64 = vreinterpretq_u64_u8(m);
        uint64_t lo = vgetq_lane_u64(m64, 0), hi = vgetq_lane_u64(m64, 1);
        if (lo) return i + (size_t)(wsap_vtcore_ctz64(lo) >> 3);
        if (hi) return i + 8 + (size_t)(wsap_vtcore_ctz64(hi) >> 3);
    }
#elif defined(__x86_64__) || defined(_M_X64)
    const __m128i k_1f = _mm_set1_epi8(0x1f);
    const __m128i k_m1 = _mm_set1_epi8(-1);
    for (; i + 16 <= len; i += 16) {
        __m128i v = _mm_loadu_si128((const __m128i *)(const void *)(buf + i));
        __m128i lt20 = _mm_andnot_si128(_mm_cmpgt_epi8(v, k_1f), _mm_cmpgt_epi8(v, k_m1));
        int mask = _mm_movemask_epi8(lt20);
        if (mask)
            return i + (size_t)wsap_vtcore_ctz32((unsigned)mask);
    }
#endif
    for (; i < len; i++) {
        if ((unsigned char)buf[i] < 0x20)
            return i;
    }
    return len;
}

static inline size_t esc_scan_stop4(const char *buf, size_t len)
{
    size_t i = 0;
#if defined(__aarch64__)
    const uint8x16_t k_07 = vdupq_n_u8(0x07);
    const uint8x16_t k_18 = vdupq_n_u8(0x18);
    const uint8x16_t k_1a = vdupq_n_u8(0x1a);
    const uint8x16_t k_01 = vdupq_n_u8(0x01);
    for (; i + 64 <= len; i += 64) {
        uint8x16_t v0 = vld1q_u8((const uint8_t *)buf + i);
        uint8x16_t v1 = vld1q_u8((const uint8_t *)buf + i + 16);
        uint8x16_t v2 = vld1q_u8((const uint8_t *)buf + i + 32);
        uint8x16_t v3 = vld1q_u8((const uint8_t *)buf + i + 48);
        uint8x16_t m0 = vorrq_u8(vorrq_u8(vceqq_u8(v0, k_07), vceqq_u8(v0, k_18)),
                                 vceqq_u8(vbicq_u8(v0, k_01), k_1a));
        uint8x16_t m1 = vorrq_u8(vorrq_u8(vceqq_u8(v1, k_07), vceqq_u8(v1, k_18)),
                                 vceqq_u8(vbicq_u8(v1, k_01), k_1a));
        uint8x16_t m2 = vorrq_u8(vorrq_u8(vceqq_u8(v2, k_07), vceqq_u8(v2, k_18)),
                                 vceqq_u8(vbicq_u8(v2, k_01), k_1a));
        uint8x16_t m3 = vorrq_u8(vorrq_u8(vceqq_u8(v3, k_07), vceqq_u8(v3, k_18)),
                                 vceqq_u8(vbicq_u8(v3, k_01), k_1a));
        uint64_t mask = neon_mask64(m0, m1, m2, m3);
        if (mask)
            return i + (size_t)wsap_vtcore_ctz64(mask);
    }
    for (; i + 16 <= len; i += 16) {
        uint8x16_t v = vld1q_u8((const uint8_t *)buf + i);
        uint8x16_t m = vorrq_u8(vorrq_u8(vceqq_u8(v, k_07), vceqq_u8(v, k_18)),
                                vceqq_u8(vbicq_u8(v, k_01), k_1a));
        uint64x2_t m64 = vreinterpretq_u64_u8(m);
        uint64_t lo = vgetq_lane_u64(m64, 0), hi = vgetq_lane_u64(m64, 1);
        if (lo) return i + (size_t)(wsap_vtcore_ctz64(lo) >> 3);
        if (hi) return i + 8 + (size_t)(wsap_vtcore_ctz64(hi) >> 3);
    }
#elif defined(__x86_64__) || defined(_M_X64)
    const __m128i k_07 = _mm_set1_epi8(0x07);
    const __m128i k_18 = _mm_set1_epi8(0x18);
    const __m128i k_1a = _mm_set1_epi8(0x1a);
    const __m128i k_fe = _mm_set1_epi8((char)0xfe);
    for (; i + 16 <= len; i += 16) {
        __m128i v = _mm_loadu_si128((const __m128i *)(const void *)(buf + i));
        __m128i m = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(v, k_07), _mm_cmpeq_epi8(v, k_18)),
                                 _mm_cmpeq_epi8(_mm_and_si128(v, k_fe), k_1a));
        int mask = _mm_movemask_epi8(m);
        if (mask)
            return i + (size_t)wsap_vtcore_ctz32((unsigned)mask);
    }
#endif
    for (; i < len; i++) {
        unsigned char c = (unsigned char)buf[i];
        if (c == 0x07 || c == 0x18 || (c & 0xfe) == 0x1a)
            return i;
    }
    return len;
}

static inline size_t esc_scan_stop5(const char *buf, size_t len)
{
    size_t i = 0;
#if defined(__aarch64__)
    const uint8x16_t k_07 = vdupq_n_u8(0x07);
    const uint8x16_t k_18 = vdupq_n_u8(0x18);
    const uint8x16_t k_1a = vdupq_n_u8(0x1a);
    const uint8x16_t k_9c = vdupq_n_u8(0x9c);
    const uint8x16_t k_01 = vdupq_n_u8(0x01);
    for (; i + 64 <= len; i += 64) {
        uint8x16_t v0 = vld1q_u8((const uint8_t *)buf + i);
        uint8x16_t v1 = vld1q_u8((const uint8_t *)buf + i + 16);
        uint8x16_t v2 = vld1q_u8((const uint8_t *)buf + i + 32);
        uint8x16_t v3 = vld1q_u8((const uint8_t *)buf + i + 48);
        uint8x16_t m0 = vorrq_u8(vorrq_u8(vceqq_u8(v0, k_07), vceqq_u8(v0, k_18)),
                                 vorrq_u8(vceqq_u8(vbicq_u8(v0, k_01), k_1a), vceqq_u8(v0, k_9c)));
        uint8x16_t m1 = vorrq_u8(vorrq_u8(vceqq_u8(v1, k_07), vceqq_u8(v1, k_18)),
                                 vorrq_u8(vceqq_u8(vbicq_u8(v1, k_01), k_1a), vceqq_u8(v1, k_9c)));
        uint8x16_t m2 = vorrq_u8(vorrq_u8(vceqq_u8(v2, k_07), vceqq_u8(v2, k_18)),
                                 vorrq_u8(vceqq_u8(vbicq_u8(v2, k_01), k_1a), vceqq_u8(v2, k_9c)));
        uint8x16_t m3 = vorrq_u8(vorrq_u8(vceqq_u8(v3, k_07), vceqq_u8(v3, k_18)),
                                 vorrq_u8(vceqq_u8(vbicq_u8(v3, k_01), k_1a), vceqq_u8(v3, k_9c)));
        uint64_t mask = neon_mask64(m0, m1, m2, m3);
        if (mask)
            return i + (size_t)wsap_vtcore_ctz64(mask);
    }
    for (; i + 16 <= len; i += 16) {
        uint8x16_t v = vld1q_u8((const uint8_t *)buf + i);
        uint8x16_t m = vorrq_u8(vorrq_u8(vceqq_u8(v, k_07), vceqq_u8(v, k_18)),
                                vorrq_u8(vceqq_u8(vbicq_u8(v, k_01), k_1a), vceqq_u8(v, k_9c)));
        uint64x2_t m64 = vreinterpretq_u64_u8(m);
        uint64_t lo = vgetq_lane_u64(m64, 0), hi = vgetq_lane_u64(m64, 1);
        if (lo) return i + (size_t)(wsap_vtcore_ctz64(lo) >> 3);
        if (hi) return i + 8 + (size_t)(wsap_vtcore_ctz64(hi) >> 3);
    }
#elif defined(__x86_64__) || defined(_M_X64)
    const __m128i k_07 = _mm_set1_epi8(0x07);
    const __m128i k_18 = _mm_set1_epi8(0x18);
    const __m128i k_1a = _mm_set1_epi8(0x1a);
    const __m128i k_9c = _mm_set1_epi8((char)0x9c);
    const __m128i k_fe = _mm_set1_epi8((char)0xfe);
    for (; i + 16 <= len; i += 16) {
        __m128i v = _mm_loadu_si128((const __m128i *)(const void *)(buf + i));
        __m128i m = _mm_or_si128(
            _mm_or_si128(_mm_cmpeq_epi8(v, k_07), _mm_cmpeq_epi8(v, k_18)),
            _mm_or_si128(_mm_cmpeq_epi8(_mm_and_si128(v, k_fe), k_1a), _mm_cmpeq_epi8(v, k_9c)));
        int mask = _mm_movemask_epi8(m);
        if (mask)
            return i + (size_t)wsap_vtcore_ctz32((unsigned)mask);
    }
#endif
    for (; i < len; i++) {
        unsigned char c = (unsigned char)buf[i];
        if (c == 0x07 || c == 0x18 || (c & 0xfe) == 0x1a || c == 0x9c)
            return i;
    }
    return len;
}

size_t wsap_vtcore_escape_str(struct wsap_vtcore *t, const char *buf, size_t len)
{
    if (t->state == ST_IGNORE) {
        size_t take = esc_scan_stop4(buf, len);
        if (take < len)
            wsap_vtcore_escape_byte(t, (unsigned char)buf[take++]);
        return take;
    }
    int is_osc = t->state == ST_OSC;
    if (is_osc && len && osc_linux_palette(t, buf[0]))
        return 1;
    size_t take;
    if (t->state == ST_APC) {
        if (t->str_truncated) {
            take = esc_scan_stop5(buf, len);
        } else {
            take = scan_printable_span(buf, len, 0x80);
            if (take) {
                if (take <= WSAP_VTCORE_APC_MAX - (size_t)t->dcs_len && dcs_reserve(t, take)) {
                    memcpy(t->dcs_buf + t->dcs_len, buf, take);
                    t->dcs_len += (int)take;
                } else {
                    t->str_truncated = true;
                }
            }
        }
    } else if (is_osc) {
        if (t->str_truncated) {
            take = esc_scan_stop4(buf, len);
        } else {
            take = esc_scan_ge20(buf, len);
            size_t room = wsap_vtcore_osc_room(t);
            if (take > room && wsap_vtcore_osc_grow(t))
                room = wsap_vtcore_osc_room(t);
            if (room) {
                if (take > room)
                    take = room;
                memcpy(wsap_vtcore_osc_tail(t), buf, take);
                t->osc_len += (int)take;
            } else if (take) {
                /* A full buffer drops the data bytes, but the terminator still
                 * ends the sequence. */
                t->str_truncated = true;
            }
        }
    } else {
        take = esc_scan_stop5(buf, len);
        if (!t->str_truncated) {
            dcs_reserve(t, take);
            size_t room = t->dcs_cap - (size_t)t->dcs_len;
            if (room) {
                if (take > room)
                    take = room;
                memcpy(t->dcs_buf + t->dcs_len, buf, take);
                t->dcs_len += (int)take;
            } else if (take) {
                t->str_truncated = true;
            }
        }
    }
    if (take < len)
        wsap_vtcore_escape_byte(t, (unsigned char)buf[take++]);
    return take;
}

size_t wsap_vtcore_escape_csi(struct wsap_vtcore *t, const char *buf, size_t len)
{
    size_t consumed;
    enum csi_result result = csi_read(&t->csi_parser, buf, len, &consumed);
    if (result == CSI_CONTROL) {
        wsap_vtcore_escape_byte(t, (unsigned char)buf[consumed++]);
    } else if (result == CSI_DISPATCH || result == CSI_DISCARD) {
        if (t->cb.trace) {
            const struct csi *c = &t->csi_parser.csi;
            char params[MAX_PARAMS * 11] = "-1";
            if (c->nparams) {
                size_t n = 0;
                for (int j = 0; j < c->nparams && n < sizeof params; j++)
                    n += (size_t)snprintf(params + n, sizeof params - n,
                                          j ? ";%d" : "%d", c->params[j]);
            }
            esc_tracef(t, "  CSI complete: %s%c p=[%s] prefix='%c' inter='%c'",
                       result == CSI_DISCARD ? "INVALID " : "", c->final, params,
                       c->prefix ? c->prefix : ' ', c->intermediate ? c->intermediate : ' ');
        }
        if (result == CSI_DISPATCH)
            dispatch_csi(t, &t->csi_parser.csi);
        t->state = ST_GROUND;
    }
    return consumed;
}

void wsap_vtcore_escape_begin(struct wsap_vtcore *t)
{
    ESC_TRACE(t, "0x1b → ST_ESC");
    t->esc_inter[0] = t->esc_inter[1] = 0;
    t->state = ST_ESC;
}
