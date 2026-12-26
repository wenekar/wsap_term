/* Differential fuzzer for the public terminal core API.
 *
 * Each run executes one script of feeds, resizes, scrolls, selections, and
 * option changes across variants that differ in feed chunking, SIMD level,
 * and intermediate reads. At every check operation, observable state must
 * match across all variants, and incremental snapshots must match fresh ones.
 *
 * Usage:
 *   diff-fuzz-test [NORMAL_SEEDS [LONGLINE_SEEDS]]
 *   diff-fuzz-test one SEED
 *   diff-fuzz-test min SEED [seconds]
 *   diff-fuzz-test show SEED
 *   diff-fuzz-test run SEED COUNT [seconds]
 */
#define _GNU_SOURCE
#include "fuzz_gen.h"
#include "simd.h"
#include "wsap_vtcore/wsap_vtcore.h"

#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#if defined(__SANITIZE_ADDRESS__)
#define DIFF_FUZZ_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define DIFF_FUZZ_ASAN 1
#endif
#endif

static int isa_max = -1;

struct byte_buf {
    char *p;
    size_t n, cap;
};

static void bb_reserve(struct byte_buf *b, size_t extra)
{
    if (b->n + extra > b->cap) {
        b->cap = (b->n + extra) * 2 + 256;
        b->p = realloc(b->p, b->cap);
        if (!b->p)
            abort();
    }
}

static void bb_add(struct byte_buf *b, const void *d, size_t n)
{
    bb_reserve(b, n);
    if (n)
        memcpy(b->p + b->n, d, n);
    b->n += n;
}

static void bb_u32(struct byte_buf *b, uint32_t v)
{
    bb_add(b, &v, sizeof(v));
}

static void bb_tag(struct byte_buf *b, char c)
{
    bb_add(b, &c, 1);
}

static void bb_str(struct byte_buf *b, const char *s)
{
    if (!s) {
        bb_u32(b, UINT32_MAX);
        return;
    }
    uint32_t n = (uint32_t)strlen(s);
    bb_u32(b, n);
    bb_add(b, s, n);
}

enum op_type {
    OP_FEED, OP_RESIZE, OP_SCROLL, OP_SCROLL_TO, OP_FOCUS, OP_SEL_START, OP_SEL_EXT,
    OP_SEL_CLEAR, OP_LIMIT, OP_THEME, OP_CELLPX, OP_SCHEME, OP_GRAPHICS, OP_TRACK,
    OP_CURDEF, OP_PEEK, OP_CHECK,
};

static const char *const op_names[] = {
    "feed", "resize", "scroll", "scroll_to", "focus", "sel_start", "sel_ext",
    "sel_clear", "limit", "theme", "cellpx", "scheme", "graphics", "track",
    "curdef", "peek", "check",
};

struct op {
    uint8_t type;
    int a, b, c, d;
    char *data;
    size_t len;
};

struct script {
    struct op *ops;
    int n, cap;
    int cols, rows, sb;
    bool onlcr, graphics;
    uint64_t seed;
};

static struct op *add_op(struct script *s, int type, int a, int b, int c, int d)
{
    if (s->n == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 64;
        s->ops = realloc(s->ops, (size_t)s->cap * sizeof(*s->ops));
        if (!s->ops)
            abort();
    }
    s->ops[s->n] = (struct op){ .type = (uint8_t)type, .a = a, .b = b, .c = c, .d = d };
    return &s->ops[s->n++];
}

static const char b64c[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void put_b64(int bytes)
{
    while (bytes >= 3) {
        for (int i = 0; i < 4; i++)
            putb(b64c[rn(64)]);
        bytes -= 3;
    }
    if (bytes == 1) {
        putb(b64c[rn(64)]);
        putb(b64c[rn(4) * 16]);
        put("==");
    } else if (bytes == 2) {
        putb(b64c[rn(64)]);
        putb(b64c[rn(64)]);
        putb(b64c[rn(16) * 4]);
        put("=");
    }
}

static const char *const uwords[] = {
    "ışık", "ğüşiöç", "İstanbul", "日本語", "한국어", "中文", "😀", "👨‍👩‍👧", "é",
    "e\xcc\x81", "🇹🇷", "☎️", "ｱｲｳ", "Привет", "αβγ", "नमस्ते", "ก็", "\u200b",
    "\u00ad", "──┬──", "█▓▒░",
};

static void put_word(void)
{
    int n = 1 + rn(9);
    for (int k = 0; k < n; k++)
        putb((char)(rn(12) ? 'a' + rn(26) : 0x21 + rn(94)));
}

static void put_eol(int kind)
{
    put(kind == 0 ? "\r\n" : kind == 1 ? "\n" : kind == 2 ? "\r\n" : "\n\r");
}

static void gen_extra(int cols, int rows)
{
    int eol = rn(5) < 4 ? 0 : rn(4);
    switch (rn(30)) {
    case 0:
    case 1: {
        int lines = 10 + rn(200), noise = rn(4) ? 0 : 1 + rn(20), maxw = 1 + rn(cols * 2 + 2);
        for (int i = 0; i < lines && blen < sizeof(buf) - 4096; i++) {
            int n = rn(6) ? rn(maxw + 1) : (rn(3) ? cols : cols - 1 + rn(3));
            for (int k = 0; k < n; k++)
                putb((char)(rn(8) ? 0x21 + rn(94) : ' '));
            if (noise && !rn(noise)) {
                switch (rn(9)) {
                case 0: put("\t"); break;
                case 1: put(PICK(uwords)); break;
                case 2: gen_sgr(); break;
                case 3: put("\x7f"); break;
                case 4: put("\b"); break;
                case 5: put("\x07"); break;
                case 6: put("\033[K"); break;
                case 7: putb((char)(0x80 + rn(128))); break;
                default: put("\r"); break;
                }
            }
            put_eol(eol);
        }
        break;
    }
    case 2: {
        int n = 200 + rn(6000);
        for (int k = 0; k < n; k++)
            putb((char)(rn(9) ? 0x21 + rn(94) : ' '));
        if (rn(2))
            put_eol(eol);
        break;
    }
    case 3:
    case 4: {
        int lines = 5 + rn(80);
        for (int i = 0; i < lines && blen < sizeof(buf) - 4096; i++) {
            int words = rn(12);
            for (int k = 0; k < words; k++) {
                if (rn(3))
                    gen_sgr();
                else if (rn(2))
                    putf("\033[%dm", 30 + rn(8));
                put_word();
                if (rn(3))
                    put(rn(2) ? "\033[0m" : "\033[m");
                put(" ");
            }
            if (!rn(4))
                put("\033[K");
            put_eol(eol);
        }
        break;
    }
    case 5:
    case 6: {
        int lines = 3 + rn(60);
        for (int i = 0; i < lines && blen < sizeof(buf) - 4096; i++) {
            int words = rn(14);
            for (int k = 0; k < words; k++) {
                if (rn(3))
                    put(PICK(uwords));
                else
                    put_word();
                if (rn(2))
                    put(" ");
            }
            put_eol(eol);
        }
        break;
    }
    case 7: {
        int n = cols * (1 + rn(3));
        for (int k = 0; k < n; k++)
            putf("\033[48;2;%d;%d;%dm ", (k * 7) & 255, (k * 3) & 255, rn(256));
        put("\033[0m");
        put_eol(eol);
        break;
    }
    case 8:
    case 9: {
        int n = 1 + rn(80), pool = rn(4) ? 5 : 100000;
        for (int k = 0; k < n; k++) {
            int id = rn(pool);
            if (rn(3)) {
                putf("\033]8;%s;http://h%d/%d%s", rn(3) ? "" : "id=q", id, id * 7,
                     rn(2) ? "\033\\" : "\007");
                put_word();
                if (rn(5))
                    put("\033]8;;\033\\");
            } else {
                putf("\033[4:%d;58:2::%d:%d:%dm", 1 + rn(5), id & 255, (id >> 8) & 255, rn(3));
                put_word();
                if (rn(3))
                    put(rn(2) ? "\033[59m" : "\033[m");
            }
            if (!rn(4))
                put_eol(eol);
        }
        break;
    }
    case 10:
    case 11: {
        int n = 1 + rn(12);
        for (int k = 0; k < n; k++) {
            put("\033]133;A\007$ ");
            if (rn(6))
                put("\033]133;B\007");
            put_word();
            put_eol(eol);
            if (rn(6))
                put("\033]133;C\007");
            int out = rn(3) ? rn(8) : rn(80);
            for (int i = 0; i < out; i++) {
                put_word();
                put_eol(eol);
            }
            if (rn(6)) {
                if (rn(3))
                    putf("\033]133;D;%d\007", rn(3));
                else
                    put("\033]133;D\007");
            }
        }
        break;
    }
    case 12: {
        int w = 1 + rn(3), h = 1 + rn(3), id = 1 + rn(5), bytes = w * h * 3;
        switch (rn(7)) {
        case 0:
        case 1:
            putf("\033_Ga=%c,f=24,s=%d,v=%d,i=%d;", "tTq"[rn(3)], w, h, id);
            put_b64(bytes);
            put("\033\\");
            break;
        case 2:
            putf("\033_Ga=T,f=24,s=%d,v=%d,i=%d,m=1;", w * 4, h, id);
            put_b64(w * h * 3);
            put("\033\\");
            for (int k = 0; k < 3; k++) {
                putf("\033_Gm=%d;", k < 2);
                put_b64(w * h * 3);
                put("\033\\");
            }
            break;
        case 3:
            putf("\033_Ga=p,i=%d,c=%d,r=%d%s\033\\", id, 1 + rn(cols), 1 + rn(rows),
                 rn(2) ? ",C=1" : "");
            break;
        case 4:
            putf("\033_Ga=d,d=%c,i=%d\033\\", "aAiIcCpPzZ"[rn(10)], id);
            break;
        case 5:
            putf("\033_Ga=T,f=24,s=%d,v=%d,I=%d,q=%d;", w, h, id, rn(3));
            put_b64(bytes);
            put("\033\\");
            break;
        default:
            putf("\033_Ga=f,i=%d,f=24,s=%d,v=%d;", id, w, h);
            put_b64(bytes);
            put("\033\\");
            break;
        }
        break;
    }
    case 13: {
        put(rn(3) ? "\033P0;1q" : "\033Pq");
        if (rn(2))
            putf("\"1;1;%d;%d", 1 + rn(30), 1 + rn(40));
        int n = 1 + rn(40);
        for (int k = 0; k < n; k++) {
            switch (rn(6)) {
            case 0: putf("#%d;2;%d;%d;%d", rn(16), rn(101), rn(101), rn(101)); break;
            case 1: putf("#%d", rn(16)); break;
            case 2: putf("!%d%c", rn(60), 0x3f + rn(64)); break;
            case 3: put("$"); break;
            case 4: put("-"); break;
            default: putb((char)(0x3f + rn(64))); break;
            }
        }
        put("\033\\");
        break;
    }
    case 14:
    case 15: {
        bool alt = rn(4) != 0;
        if (alt)
            put(rn(3) ? "\033[?1049h" : "\033[?47h");
        int frames = 1 + rn(3);
        for (int f = 0; f < frames; f++) {
            if (rn(2))
                put("\033[?2026h");
            put(rn(2) ? "\033[H" : "\033[H\033[2J");
            for (int y = 1; y <= rows && blen < sizeof(buf) - 4096; y++) {
                if (rn(2))
                    putf("\033[%d;1H", y);
                else if (y > 1)
                    put("\r\n");
                int words = rn(cols / 4 + 2);
                for (int k = 0; k < words; k++) {
                    if (!rn(3))
                        gen_sgr();
                    if (rn(8))
                        put_word();
                    else
                        put(PICK(uwords));
                }
                if (rn(2))
                    put("\033[K");
            }
            if (rn(2))
                put("\033[?2026l");
        }
        if (alt && rn(3))
            put(rn(3) ? "\033[?1049l" : "\033[?47l");
        break;
    }
    case 16:
    case 17: {
        int top = 1 + rn(rows), bot = top + rn(rows - top + 1), n = 1 + rn(60);
        putf("\033[%d;%dr", top, bot);
        for (int k = 0; k < n; k++) {
            switch (rn(9)) {
            case 0: putf("\033[%dL", 1 + rn(3)); break;
            case 1: putf("\033[%dM", 1 + rn(3)); break;
            case 2: putf("\033[%dS", 1 + rn(3)); break;
            case 3: putf("\033[%dT", 1 + rn(3)); break;
            case 4: putf("\033[%d;1H\n", bot); break;
            case 5: putf("\033[%d;1H\033M", top); break;
            case 6: putf("\033[%d;%dH", 1 + rn(rows), 1 + rn(cols)); break;
            default:
                if (!rn(4))
                    gen_sgr();
                put_word();
                break;
            }
        }
        if (rn(3))
            put("\033[r");
        break;
    }
    case 18:
        putf("%c\033[%db", "x~ "[rn(3)], rn(4) ? rn(cols * 2) : rn(100000));
        break;
    case 19:
        put(PICK(uwords));
        putf("\033[%db", rn(cols * 2));
        break;
    case 20: {
        int n = rn(3) ? rn(5000) : rn(30000);
        static const char *const heads[] = {
            "\033]2;", "\033]8;;http://x/", "\033]52;c;", "\033P+q", "\033_G", "\033_x",
            "\033]777;notify;t;", "\033^", "\033X", "\033]7;file:///",
            "\033]1337;SetUserVar=a=", "\033]22;", "\033]4;1;",
        };
        put(PICK(heads));
        for (int k = 0; k < n; k++)
            putb(b64c[rn(64)]);
        put(rn(6) ? (rn(2) ? "\033\\" : "\007") : (rn(2) ? "\x18" : "\033[m"));
        break;
    }
    case 21:
        put(rn(2) ? "\033[!p" : "\033c");
        break;
    case 22:
        put(rn(2) ? "\033[3J" : "\033[2J");
        if (rn(2))
            put("\033[H");
        break;
    case 23: {
        int n = rn(40);
        for (int k = 0; k < n; k++) {
            putf("\r[%d%%] ", k);
            put_word();
            if (!rn(3))
                put("\033[K");
        }
        break;
    }
    case 24: {
        static const char *const q[] = {
            "\033[6n", "\033[?6n", "\033[c", "\033[>c", "\033[=c", "\033[>q", "\033[?u",
            "\033[>1u", "\033[<u", "\033[=5;1u", "\033[5n", "\033[?996n", "\033[18t",
            "\033[14t", "\033[16t", "\033[21t", "\033[?2026$p", "\033P$qm\033\\",
            "\033P$qr\033\\", "\033P$q q\033\\", "\033]10;?\007", "\033]11;?\033\\",
            "\033]4;5;?\007", "\033[?1$p", "\033[1$w", "\033[2$w", "\033[#{", "\033[#}",
            "\033[1;1;1;1;5;5*y",
        };
        for (int k = 1 + rn(6); k > 0; k--)
            put(PICK(q));
        break;
    }
    case 25: {
        static const int m[] = {
            1, 9, 66, 67, 1000, 1002, 1003, 1004, 1005, 1006, 1007, 1015, 1016,
            2004, 2026, 2027, 2031, 2048, 12, 25, 3, 40, 1048,
        };
        for (int k = 1 + rn(6); k > 0; k--)
            putf("\033[?%d%c", PICK(m), "hl"[rn(2)]);
        break;
    }
    case 26: {
        static const char *const p[] = {
            "\033]4;1;#112233\007", "\033]4;1;rgb:ff/00/ff;2;red\007", "\033]104\007",
            "\033]104;1\007", "\033]10;#abcdef\007", "\033]11;rgb:0000/1111/2222\033\\",
            "\033]12;blue\007", "\033]110\007", "\033]111\007", "\033]112\007",
        };
        put(PICK(p));
        break;
    }
    default:
        gen(1 + rn(30), cols, rows);
        break;
    }
}

/* When nonzero, one in longline_rate seeds generates a growing long-line script. */
static int longline_rate;

static void gen_long_part(int style)
{
    int target = 1 + rn(4) * rn(4) * 900 + rn(400);
    size_t end = blen + (size_t)target;
    while (blen < end && blen < sizeof(buf) - 4096) {
        if ((style & 1) && !rn(3)) {
            char b[64];
            if (rn(3))
                snprintf(b, sizeof(b), "\033[3%dm", rn(8));
            else
                snprintf(b, sizeof(b), "\033[38;2;%d;%d;%dm", rn(256), rn(256), rn(256));
            put(b);
        }
        if ((style & 2) && !rn(6))
            put(PICK(uwords));
        else
            put_word();
        put(rn(4) ? " " : ",");
    }
}

static void build_script(struct script *s, uint64_t seed)
{
    static const int widths[] = {
        1, 2, 3, 5, 8, 10, 13, 20, 33, 40, 64, 80, 80, 100, 132, 256, 300,
    };
    static const int heights[] = { 1, 2, 3, 5, 8, 10, 24, 24, 50, 60 };
    static const int limits[] = { 0, 1, 2, 5, 16, 17, 50, 100, 300, 1000, 10000, 10000 };
    memset(s, 0, sizeof(*s));
    s->seed = seed;
    rng = seed * UINT64_C(0x9E3779B97F4A7C15) + 0x1234567;
    if (!rng)
        rng = 1;
    for (int i = 0; i < 8; i++)
        rnd();
    gen_unmodeled = true;
    int cols = s->cols = rn(3) ? PICK(widths) : 1 + rn(40);
    int rows = s->rows = rn(3) ? PICK(heights) : 1 + rn(12);
    s->sb = PICK(limits);
    s->onlcr = rn(2);
    s->graphics = rn(3) == 0;
    int steps = 1 + rn(14);
    if (longline_rate && rn(longline_rate) == 0) {
        int style = rn(4);
        for (int i = 0; i < steps; i++) {
            if (rn(2))
                add_op(s, OP_SCROLL, rn(2) ? rn(rows * 3) : -rn(rows * 2), 0, 0, 0);
            if (!rn(8))
                add_op(s, OP_RESIZE, 1 + rn(100), 1 + rn(30), 0, 0);
            blen = 0;
            gen_long_part(style);
            if (!rn(3))
                put_eol(0);
            if (!rn(3)) {
                for (int k = rn(60); k > 0; k--) {
                    put_word();
                    put_eol(0);
                }
            }
            struct op *o = add_op(s, OP_FEED, 0, 0, 0, 0);
            o->data = malloc(blen + 1);
            if (!o->data)
                abort();
            memcpy(o->data, buf, blen);
            o->len = blen;
            if (rn(3) == 0)
                add_op(s, OP_CHECK, 0, 0, 0, 0);
        }
        add_op(s, OP_CHECK, 0, 0, 0, 0);
        return;
    }
    for (int i = 0; i < steps; i++) {
        int others = rn(3) ? rn(2) : rn(6);
        for (int k = 0; k < others; k++) {
            switch (rn(20)) {
            case 0:
            case 1:
            case 2:
            case 3:
                if (rn(3))
                    cols = rn(3) ? 1 + rn(60) : PICK(widths);
                if (rn(3))
                    rows = rn(3) ? 1 + rn(20) : PICK(heights);
                add_op(s, OP_RESIZE, cols, rows, 0, 0);
                break;
            case 4:
            case 5:
            case 6:
                add_op(s, OP_SCROLL, rn(2) ? rn(rows * 3) : -rn(rows * 2), 0, 0, 0);
                break;
            case 7:
                add_op(s, OP_SCROLL_TO, rn(2) ? rn(50) : rn(20000), 0, 0, 0);
                break;
            case 8:
                add_op(s, OP_FOCUS, rn(2), 0, 0, 0);
                break;
            case 9:
            case 10:
            case 11:
                add_op(s, OP_SEL_START, rn(cols), rn(rows), rn(2), rn(3));
                break;
            case 12:
            case 13:
                add_op(s, OP_SEL_EXT, rn(cols), rn(rows), rn(2), 0);
                break;
            case 14:
                add_op(s, OP_SEL_CLEAR, 0, 0, 0, 0);
                break;
            case 15:
                add_op(s, OP_LIMIT, PICK(limits), 0, 0, 0);
                break;
            case 16:
                add_op(s, OP_THEME, rn(3), 0, 0, 0);
                break;
            case 17:
                add_op(s, OP_CELLPX, rn(3) * 5, 1 + rn(3) * 7, 0, 0);
                break;
            case 18:
                if (rn(2))
                    add_op(s, OP_SCHEME, rn(3), 0, 0, 0);
                else
                    add_op(s, OP_GRAPHICS, rn(2), 0, 0, 0);
                break;
            default:
                if (rn(2))
                    add_op(s, OP_TRACK, rn(rows), 1 + rn(rows), 0, 0);
                else
                    add_op(s, OP_CURDEF, rn(3), rn(2), 0, 0);
                break;
            }
        }
        blen = 0;
        int parts = 1 + rn(4);
        if (rn(5) == 0) {
            static const char *const full[] = {
                "\033[?69h", "\033[?69h\033[s", "\033[s", "\033[?69h\033[1s",
                "\033[?69l\033[s\033[2;2H\033[u",
            };
            put(PICK(full));
        }
        for (int k = 0; k < parts && blen < sizeof(buf) / 2; k++) {
            if (rn(3))
                gen_extra(cols, rows);
            else
                gen(1 + rn(40), cols, rows);
        }
        if (!rn(8) && blen)
            blen = (size_t)rn((int)blen) + 1;
        struct op *o = add_op(s, OP_FEED, 0, 0, 0, 0);
        o->data = malloc(blen + 1);
        if (!o->data)
            abort();
        memcpy(o->data, buf, blen);
        o->len = blen;
        if (rn(3) == 0)
            add_op(s, OP_CHECK, 0, 0, 0, 0);
    }
    add_op(s, OP_CHECK, 0, 0, 0, 0);
}

static void free_script(struct script *s)
{
    for (int i = 0; i < s->n; i++)
        free(s->ops[i].data);
    free(s->ops);
}

enum { CH_WHOLE = 0, CH_BYTE = 1, CH_SMALL = -1, CH_MIXED = -2 };

struct keymap {
    uint64_t *keys, *vals;
    size_t cap, n;
};

struct variant {
    const char *name;
    int isa, chunk;
    bool peek;
    int index;
    struct wsap_vtcore *t;
    struct wsap_vtcore_snapshot *inc, *live;
    struct byte_buf log, dump;
    struct keymap map;
    uint64_t r;
    uint32_t img;
    uint64_t gen, epoch, first;
    char *hist;
};

static const struct variant variant_defs[] = {
    { .name = "whole/avx512", .isa = 2, .chunk = CH_WHOLE },
    { .name = "bytes/base", .isa = 0, .chunk = CH_BYTE },
    { .name = "small/avx2+peek", .isa = 1, .chunk = CH_SMALL, .peek = true },
    { .name = "whole/base", .isa = 0, .chunk = CH_WHOLE },
    { .name = "whole/avx2", .isa = 1, .chunk = CH_WHOLE },
    { .name = "mixed/avx512+peek", .isa = 2, .chunk = CH_MIXED, .peek = true },
    { .name = "bytes/avx512", .isa = 2, .chunk = CH_BYTE },
};

enum { NV = sizeof(variant_defs) / sizeof(variant_defs[0]) };

static struct variant active_defs[NV];
static int nv = NV;
static int solo_isa = 2;
static bool variants_ready;

static int effective_isa(int requested)
{
#ifdef WSAP_VTCORE_ISA_RUNTIME
    int eff = requested < isa_max ? requested : isa_max;
    return eff < WSAP_VTCORE_ISA_FLOOR ? WSAP_VTCORE_ISA_FLOOR : eff;
#else
    (void)requested;
    return WSAP_VTCORE_ISA_FLOOR;
#endif
}

/* Deduplicate variants that resolve to the same runtime ISA level, chunking
 * strategy, and peek mode (for example under -march=native or on AArch64). */
static void init_active_variants(void)
{
    if (variants_ready)
        return;
    wsap_vtcore_isa_init();
    isa_max = wsap_vtcore_isa_level;
    variants_ready = true;
    if (nv == 1)
        return;
    int kept = 0;
    for (int i = 0; i < (int)NV; i++) {
        int eisa = effective_isa(variant_defs[i].isa);
        bool dup = false;
        for (int j = 0; j < kept; j++) {
            if (effective_isa(active_defs[j].isa) == eisa &&
                active_defs[j].chunk == variant_defs[i].chunk &&
                active_defs[j].peek == variant_defs[i].peek) {
                dup = true;
                break;
            }
        }
        if (!dup)
            active_defs[kept++] = variant_defs[i];
    }
    nv = kept;
}

static uint32_t vr(struct variant *v)
{
    v->r ^= v->r << 13;
    v->r ^= v->r >> 7;
    v->r ^= v->r << 17;
    return (uint32_t)v->r;
}

/* Replies merge because chunk boundaries can split or coalesce callbacks. */
static void cb_reply(void *ud, const char *b, size_t n)
{
    struct variant *v = ud;
    bb_add(&v->log, b, n);
}

static void cb_title(void *ud, const char *s)
{
    struct variant *v = ud;
    bb_tag(&v->log, 'T');
    bb_str(&v->log, s);
}

static void cb_clip(void *ud, const char *s, const char *d, size_t n)
{
    struct variant *v = ud;
    bb_tag(&v->log, 'C');
    bb_str(&v->log, s);
    bb_u32(&v->log, (uint32_t)n);
    bb_add(&v->log, d, n);
}

static void cb_notify(void *ud, const char *a, const char *b)
{
    struct variant *v = ud;
    bb_tag(&v->log, 'N');
    bb_str(&v->log, a);
    bb_str(&v->log, b);
}

static void cb_bell(void *ud)
{
    struct variant *v = ud;
    bb_tag(&v->log, 'B');
}

static void cb_progress(void *ud, enum wsap_vtcore_progress s, int p)
{
    struct variant *v = ud;
    bb_tag(&v->log, 'P');
    bb_u32(&v->log, (uint32_t)s);
    bb_u32(&v->log, (uint32_t)p);
}

static void cb_var(void *ud, const char *n, const char *val, size_t len)
{
    struct variant *v = ud;
    bb_tag(&v->log, 'V');
    bb_str(&v->log, n);
    bb_u32(&v->log, (uint32_t)len);
    bb_add(&v->log, val, len);
}

static uint64_t hash_bytes(const void *d, size_t n, uint64_t h)
{
    const unsigned char *p = d;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        memcpy(&w, p + i, 8);
        h = (h ^ w) * UINT64_C(0x9e3779b97f4a7c15);
        h ^= h >> 32;
    }
    for (; i < n; i++)
        h = (h ^ p[i]) * UINT64_C(0x100000001b3);
    return h;
}

static enum wsap_vtcore_graphics_result cb_graphics(
    void *ud, const struct wsap_vtcore_graphics *g, struct wsap_vtcore_graphics_reply *r)
{
    struct variant *v = ud;
    /* Adjacent erases can merge or split across chunk boundaries. */
    if (g->action == WSAP_VTCORE_GRAPHICS_ERASE)
        return WSAP_VTCORE_GRAPHICS_OK;
    bb_tag(&v->log, 'G');
    int f[] = {
        g->action, g->format, (int)g->len, g->size.x, g->size.y, g->cursor.x, g->cursor.y,
        g->grid.x, g->grid.y, g->source_pos.x, g->source_pos.y, g->source_size.x,
        g->source_size.y, g->placement_size.x, g->placement_size.y, (int)g->image_id,
        (int)g->image_number, g->delete_mode, g->alternate, g->keep_cursor, g->sixel_only,
    };
    bb_add(&v->log, f, sizeof(f));
    if (g->data) {
        uint64_t h = hash_bytes(g->data, g->len, UINT64_C(1469598103934665603));
        bb_add(&v->log, &h, sizeof(h));
    }
    if (g->action == WSAP_VTCORE_GRAPHICS_TRANSMIT_AND_PLACE ||
        g->action == WSAP_VTCORE_GRAPHICS_PLACE ||
        g->action == WSAP_VTCORE_GRAPHICS_SIXEL) {
        r->extent = (struct wsap_vtcore_vector2i){
            g->placement_size.x ? g->placement_size.x : 1 + g->size.x / 10,
            g->placement_size.y ? g->placement_size.y : 1 + g->size.y / 20,
        };
    }
    if (g->image_number)
        r->image_id = 100 + ++v->img;
    return g->image_id == 5 ? WSAP_VTCORE_GRAPHICS_NOT_FOUND : WSAP_VTCORE_GRAPHICS_OK;
}

static void use_isa(const struct variant *v)
{
    wsap_vtcore_isa_level = v->isa < isa_max ? v->isa : isa_max;
}

static uint64_t cell_hash(const struct wsap_vtcore_snapshot *s, int y, struct byte_buf *out)
{
    const struct wsap_vtcore_view *vw = wsap_vtcore_snapshot_view(s);
    const struct wsap_vtcore_cell *c = wsap_vtcore_snapshot_row(s, y);
    const wsap_vtcore_color *ul = wsap_vtcore_snapshot_row_underline_colors(s, y);
    int cols = vw->size.x;
    size_t start = out->n;
    bb_reserve(out, (size_t)cols * 6 * sizeof(uint32_t) + sizeof(uint32_t));
    for (int x = 0; x < cols; x++) {
        uint32_t text = c[x].text;
        uint32_t ulc = ul ? ul[x] : 0;
        if (!(text & WSAP_VTCORE_TEXT_CLUSTER)) {
            uint32_t w[6] = {
                1u, text, c[x].fg, c[x].bg, ((uint32_t)c[x].attrs << 8) | c[x].width, ulc,
            };
            memcpy(out->p + out->n, w, sizeof(w));
            out->n += sizeof(w);
        } else {
            uint32_t cps[64];
            int n = wsap_vtcore_snapshot_cluster(s, text, cps, 64);
            size_t copy = (size_t)(n < 64 ? n : 64);
            bb_reserve(out, (copy + 5) * sizeof(uint32_t) +
                            (size_t)(cols - x) * 6 * sizeof(uint32_t));
            uint32_t un = (uint32_t)n;
            memcpy(out->p + out->n, &un, sizeof(un));
            out->n += sizeof(un);
            if (copy) {
                memcpy(out->p + out->n, cps, copy * sizeof(cps[0]));
                out->n += copy * sizeof(cps[0]);
            }
            uint32_t w[4] = {
                c[x].fg, c[x].bg, ((uint32_t)c[x].attrs << 8) | c[x].width, ulc,
            };
            memcpy(out->p + out->n, w, sizeof(w));
            out->n += sizeof(w);
        }
    }
    uint32_t rsz = (uint32_t)wsap_vtcore_snapshot_row_size(s, y);
    memcpy(out->p + out->n, &rsz, sizeof(rsz));
    out->n += sizeof(rsz);
    return hash_bytes(out->p + start, out->n - start, UINT64_C(1469598103934665603));
}

static void map_check(struct variant *v, uint64_t key, uint64_t val);

static void dump_snap(const struct wsap_vtcore_snapshot *s, struct byte_buf *out,
                      struct variant *map_v)
{
    const struct wsap_vtcore_view *vw = wsap_vtcore_snapshot_view(s);
    int h[] = {
        vw->size.x, vw->size.y, vw->cursor.pos.x, vw->cursor.pos.y, vw->cursor.style,
        vw->cursor.visible, vw->cursor.blink, vw->scroll_offset, vw->reverse_video,
    };
    bb_add(out, h, sizeof(h));
    bb_add(out, vw->palette, WSAP_VTCORE_PALETTE_SIZE * sizeof(vw->palette[0]));
    for (int y = 0; y < vw->size.y; y++) {
        uint64_t ch = cell_hash(s, y, out);
        if (map_v) {
            uint64_t k = wsap_vtcore_snapshot_row_key(s, y);
            if (k)
                map_check(map_v, k * 31 + (uint64_t)vw->size.x, ch);
        }
        struct wsap_vtcore_span sp = wsap_vtcore_snapshot_row_selection(s, y);
        int w[] = { wsap_vtcore_snapshot_row_wrapped(s, y), sp.begin, sp.end };
        bb_add(out, w, sizeof(w));
    }
}

enum {
    S_LOG, S_MODES, S_STRINGS, S_SCROLL, S_HIST, S_HRANGE, S_VIEW, S_LIVE, S_SEL,
    S_LINKS, S_MARKS, S_N,
    S_INC = 20, S_INC_LIVE, S_KEY, S_KEYEQ, S_EPOCH, S_FEED, S_CURSOR,
};

static const char *const sec_names[] = {
    "events", "modes", "strings", "scrollback", "history_text", "history_range",
    "view", "live", "selection", "links", "marks",
};

static size_t sec_off[NV][S_N + 1];
static int fail_kind;

static void __attribute__((format(printf, 2, 3))) failf(int kind, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "FAIL kind %d: ", kind);
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    fflush(stderr);
    va_end(ap);
    fail_kind = kind;
}

static void map_check(struct variant *v, uint64_t key, uint64_t val)
{
    struct keymap *m = &v->map;
    if (m->n * 2 >= m->cap) {
        struct keymap g = { .cap = m->cap ? m->cap * 2 : 1024 };
        g.keys = calloc(g.cap, sizeof(*g.keys));
        g.vals = calloc(g.cap, sizeof(*g.vals));
        if (!g.keys || !g.vals)
            abort();
        for (size_t i = 0; i < m->cap; i++) {
            if (!m->keys[i])
                continue;
            size_t at = (m->keys[i] * UINT64_C(0x9E3779B97F4A7C15)) & (g.cap - 1);
            while (g.keys[at])
                at = (at + 1) & (g.cap - 1);
            g.keys[at] = m->keys[i];
            g.vals[at] = m->vals[i];
        }
        g.n = m->n;
        free(m->keys);
        free(m->vals);
        *m = g;
    }
    size_t at = (key * UINT64_C(0x9E3779B97F4A7C15)) & (m->cap - 1);
    while (m->keys[at] && m->keys[at] != key)
        at = (at + 1) & (m->cap - 1);
    if (!m->keys[at]) {
        m->keys[at] = key;
        m->vals[at] = val;
        m->n++;
        return;
    }
    if (m->vals[at] != val)
        failf(S_KEY, "%s: row key %" PRIx64 " maps to two different row contents", v->name, key);
}

static bool snaps_equal_fast(const struct wsap_vtcore_snapshot *a,
                             const struct wsap_vtcore_snapshot *b)
{
    const struct wsap_vtcore_view *va = wsap_vtcore_snapshot_view(a);
    const struct wsap_vtcore_view *vb = wsap_vtcore_snapshot_view(b);
    if (va->size.x != vb->size.x || va->size.y != vb->size.y ||
        va->cursor.pos.x != vb->cursor.pos.x || va->cursor.pos.y != vb->cursor.pos.y ||
        va->cursor.style != vb->cursor.style || va->cursor.visible != vb->cursor.visible ||
        va->cursor.blink != vb->cursor.blink || va->scroll_offset != vb->scroll_offset ||
        va->reverse_video != vb->reverse_video)
        return false;
    if (memcmp(va->palette, vb->palette, WSAP_VTCORE_PALETTE_SIZE * sizeof(va->palette[0])))
        return false;
    int cols = va->size.x, rows = va->size.y;
    for (int y = 0; y < rows; y++) {
        if (wsap_vtcore_snapshot_row_size(a, y) != wsap_vtcore_snapshot_row_size(b, y) ||
            wsap_vtcore_snapshot_row_wrapped(a, y) != wsap_vtcore_snapshot_row_wrapped(b, y))
            return false;
        struct wsap_vtcore_span sa = wsap_vtcore_snapshot_row_selection(a, y);
        struct wsap_vtcore_span sb = wsap_vtcore_snapshot_row_selection(b, y);
        if (sa.begin != sb.begin || sa.end != sb.end)
            return false;
        const wsap_vtcore_color *ua = wsap_vtcore_snapshot_row_underline_colors(a, y);
        const wsap_vtcore_color *ub = wsap_vtcore_snapshot_row_underline_colors(b, y);
        if (ua != ub) {
            if (ua && ub) {
                if (memcmp(ua, ub, (size_t)cols * sizeof(*ua)))
                    return false;
            } else {
                const wsap_vtcore_color *u = ua ? ua : ub;
                for (int x = 0; x < cols; x++) {
                    if (u[x] != 0)
                        return false;
                }
            }
        }
        const struct wsap_vtcore_cell *ra = wsap_vtcore_snapshot_row(a, y);
        const struct wsap_vtcore_cell *rb = wsap_vtcore_snapshot_row(b, y);
        if (!memcmp(ra, rb, (size_t)cols * sizeof(*ra))) {
            uint32_t any = 0;
            for (int x = 0; x < cols; x++)
                any |= ra[x].text;
            if (!(any & WSAP_VTCORE_TEXT_CLUSTER))
                continue;
        }
        for (int x = 0; x < cols; x++) {
            if (ra[x].fg != rb[x].fg || ra[x].bg != rb[x].bg ||
                ra[x].attrs != rb[x].attrs || ra[x].width != rb[x].width)
                return false;
            if (!((ra[x].text | rb[x].text) & WSAP_VTCORE_TEXT_CLUSTER)) {
                if (ra[x].text != rb[x].text)
                    return false;
            } else {
                uint32_t ca[64], cb[64];
                int na = wsap_vtcore_snapshot_cluster(a, ra[x].text, ca, 64);
                int nb = wsap_vtcore_snapshot_cluster(b, rb[x].text, cb, 64);
                size_t copy = (size_t)(na < 64 ? na : 64);
                if (na != nb || (copy && memcmp(ca, cb, copy * sizeof(ca[0]))))
                    return false;
            }
        }
    }
    return true;
}

static void check_inc(struct variant *v, struct wsap_vtcore_snapshot *inc,
                      const struct wsap_vtcore_snapshot *fresh, bool live)
{
    static struct byte_buf a, b;
    bool ok = live ? wsap_vtcore_snapshot_update_live(inc, v->t)
                   : wsap_vtcore_snapshot_update(inc, v->t);
    if (!ok) {
        failf(live ? S_INC_LIVE : S_INC, "%s: update failed", v->name);
        return;
    }
    if (!snaps_equal_fast(inc, fresh)) {
        a.n = b.n = 0;
        dump_snap(inc, &a, NULL);
        dump_snap(fresh, &b, NULL);
        size_t i = 0;
        while (i < a.n && i < b.n && a.p[i] == b.p[i])
            i++;
        failf(live ? S_INC_LIVE : S_INC,
              "%s: incremental %s snapshot differs from a fresh snapshot at byte %zu",
              v->name, live ? "live" : "view", i);
        return;
    }
    const struct wsap_vtcore_view *iv = wsap_vtcore_snapshot_view(inc);
    for (int y = 0; y < iv->size.y; y++) {
        if (wsap_vtcore_snapshot_row_key(inc, y) != wsap_vtcore_snapshot_row_key(fresh, y)) {
            failf(S_KEYEQ, "%s: row %d key differs from a fresh snapshot", v->name, y);
            return;
        }
    }
}

static void dump_state(struct variant *v, int vi)
{
    struct byte_buf *o = &v->dump;
    struct wsap_vtcore *t = v->t;
    use_isa(v);
    o->n = 0;
    sec_off[vi][S_LOG] = 0;
    bb_add(o, v->log.p, v->log.n);
    v->log.n = 0;

    sec_off[vi][S_MODES] = o->n;
    struct wsap_vtcore_modes m = wsap_vtcore_modes(t);
    int mi[] = {
        (int)m.keyboard, m.mouse, m.mouse_encoding, m.grid.x, m.grid.y, m.app_cursor,
        m.app_keypad, m.backarrow_bs, m.bracketed_paste, m.focus_events, m.alternate,
        m.reverse_video, m.synchronized, m.alternate_scroll, m.newline,
    };
    bb_add(o, mi, sizeof(mi));

    struct wsap_vtcore_cursor c = wsap_vtcore_cursor(t);
    int ci[] = { c.pos.x, c.pos.y, c.style, c.visible, c.blink };
    bb_add(o, ci, sizeof(ci));
    if (c.pos.x < 0 || c.pos.x >= m.grid.x || c.pos.y < 0 || c.pos.y >= m.grid.y)
        failf(S_CURSOR, "%s: cursor %d,%d outside %dx%d",
              v->name, c.pos.x, c.pos.y, m.grid.x, m.grid.y);

    sec_off[vi][S_STRINGS] = o->n;
    char *s = wsap_vtcore_cwd(t);
    bb_str(o, s);
    wsap_vtcore_text_free(s);
    s = wsap_vtcore_pointer_shape(t);
    bb_str(o, s);
    wsap_vtcore_text_free(s);

    sec_off[vi][S_SCROLL] = o->n;
    struct wsap_vtcore_scrollback sb = wsap_vtcore_scrollback(t);
    int hrows = wsap_vtcore_history_rows(t);
    int si[] = { sb.offset, sb.total, hrows, wsap_vtcore_graphics_has_history(t) };
    bb_add(o, si, sizeof(si));

    sec_off[vi][S_HIST] = o->n;
    s = wsap_vtcore_history_text(t, 1 << 30);
    bb_str(o, s);
    wsap_vtcore_text_free(s);

    sec_off[vi][S_HRANGE] = o->n;
    bool *wr = calloc((size_t)hrows + 1, 1);
    if (!wr)
        abort();
    s = wsap_vtcore_history_text_range(t, 0, hrows, wr);
    bb_str(o, s);
    bb_add(o, wr, (size_t)hrows);
    free(wr);

    uint64_t first = wsap_vtcore_history_first_line(t);
    uint64_t epoch = wsap_vtcore_history_epoch(t);
    uint64_t gen_ = wsap_vtcore_history_generation(t);
    /* Within a single epoch, retained history lines preserve their IDs and text,
     * while the final open line can grow. */
    if (v->hist && s && epoch == v->epoch && first && v->first) {
        if (first < v->first) {
            failf(S_EPOCH, "%s: first line ID decreased from %" PRIu64 " to %" PRIu64 " in one epoch",
                  v->name, v->first, first);
        }
        const char *a = v->hist, *b = s;
        for (uint64_t id = v->first; id < first && a; id++) {
            a = strchr(a, '\n');
            if (a)
                a++;
        }
        while (a && *a && b) {
            const char *ae = strchr(a, '\n'), *be = strchr(b, '\n');
            if (!ae || !ae[1])
                break;
            if (!be || ae - a != be - b || memcmp(a, b, (size_t)(ae - a))) {
                failf(S_EPOCH, "%s: a retained history line changed within one epoch", v->name);
                break;
            }
            a = ae + 1;
            b = be + 1;
        }
    }
    if (v->hist && gen_ == v->gen && s && strcmp(s, v->hist) && epoch != v->epoch)
        failf(S_EPOCH, "%s: history epoch changed without a generation bump", v->name);
    v->gen = gen_;
    v->epoch = epoch;
    v->first = first;
    free(v->hist);
    v->hist = s ? strdup(s) : NULL;
    wsap_vtcore_text_free(s);

    struct wsap_vtcore_snapshot *fv = wsap_vtcore_snapshot_new();
    struct wsap_vtcore_snapshot *fl2 = wsap_vtcore_snapshot_new();
    if (!fv || !fl2)
        abort();
    if (!wsap_vtcore_snapshot_update(fv, t) || !wsap_vtcore_snapshot_update_live(fl2, t))
        failf(S_INC, "%s: fresh snapshot update failed", v->name);
    sec_off[vi][S_VIEW] = o->n;
    dump_snap(fv, o, v);
    sec_off[vi][S_LIVE] = o->n;
    int rows = m.grid.y, cols = m.grid.x;
    /* When view and live snapshots are identical (the common scroll_offset==0 case),
     * reuse the serialized S_VIEW bytes instead of re-encoding and re-hashing every cell. */
    if (snaps_equal_fast(fv, fl2)) {
        bool same_keys = true;
        for (int y = 0; y < rows; y++) {
            if (wsap_vtcore_snapshot_row_key(fv, y) != wsap_vtcore_snapshot_row_key(fl2, y)) {
                same_keys = false;
                break;
            }
        }
        if (same_keys) {
            size_t view_len = sec_off[vi][S_LIVE] - sec_off[vi][S_VIEW];
            bb_reserve(o, view_len);
            memcpy(o->p + o->n, o->p + sec_off[vi][S_VIEW], view_len);
            o->n += view_len;
        } else {
            dump_snap(fl2, o, v);
        }
    } else {
        dump_snap(fl2, o, v);
    }

    check_inc(v, v->inc, fv, false);
    check_inc(v, v->live, fl2, true);

    sec_off[vi][S_SEL] = o->n;
    bb_u32(o, wsap_vtcore_has_selection(t));
    s = wsap_vtcore_selection_text(t);
    bb_str(o, s);
    wsap_vtcore_text_free(s);

    sec_off[vi][S_LINKS] = o->n;
    for (int y = 0; y < rows; y++) {
        const struct wsap_vtcore_cell *row = wsap_vtcore_snapshot_row(fv, y);
        for (int x = 0; x < cols; x++) {
            bool l = (row[x].attrs & WSAP_VTCORE_ATTR_LINK) != 0;
            if (!l && (x || y % 5))
                continue;
            if (l && x && x % 7 && (row[x - 1].attrs & WSAP_VTCORE_ATTR_LINK))
                continue;
            s = wsap_vtcore_link_at(t, (struct wsap_vtcore_vector2i){ x, y });
            bb_str(o, s);
            wsap_vtcore_text_free(s);
        }
    }
    wsap_vtcore_snapshot_free(fv);
    wsap_vtcore_snapshot_free(fl2);

    sec_off[vi][S_MARKS] = o->n;
    int found, lo = -(sb.total - sb.offset) - 1, r = rows + sb.offset + 1, guard = 0;
    while (guard++ < 200 && wsap_vtcore_find_prompt(t, r, -1, &found)) {
        bb_u32(o, (uint32_t)found);
        if (found >= r) {
            failf(S_MARKS, "%s: wsap_vtcore_find_prompt did not advance", v->name);
            break;
        }
        struct wsap_vtcore_command cmd;
        bool ok = wsap_vtcore_command_at(t, found, &cmd);
        int w[] = {
            ok, cmd.prompt, cmd.output_first, cmd.output_last, cmd.exit_status,
            cmd.has_output, cmd.finished, cmd.has_exit_status,
        };
        bb_add(o, w, sizeof(w));
        r = found;
    }
    for (int k = 0; k < 6; k++) {
        int row = lo + (int)((long)(rows + sb.total + 2) * k / 5);
        struct wsap_vtcore_command cmd;
        bool ok = wsap_vtcore_command_at(t, row, &cmd);
        int w[] = {
            ok, cmd.prompt, cmd.output_first, cmd.output_last, cmd.exit_status,
            cmd.has_output, cmd.finished, cmd.has_exit_status,
        };
        bb_add(o, w, sizeof(w));
        ok = wsap_vtcore_find_prompt(t, row, 1, &found);
        bb_u32(o, ok ? (uint32_t)found : 0x7fffffffu);
    }
    sec_off[vi][S_N] = o->n;
}

static void esc_print(const char *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)p[i];
        if (c == '\\')
            printf("\\\\");
        else if (c >= 0x20 && c < 0x7f)
            putchar(c);
        else
            printf("\\x%02x", c);
    }
}

static bool verbose;

static void compare_all(struct variant *v)
{
    for (int i = 0; i < nv; i++)
        dump_state(&v[i], i);
    if (fail_kind || getenv("NOCROSS"))
        return;
    for (int i = 1; i < nv; i++) {
        if (v[i].dump.n == v[0].dump.n && !memcmp(v[i].dump.p, v[0].dump.p, v[0].dump.n))
            continue;
        for (int k = 0; k < S_N; k++) {
            size_t an = sec_off[0][k + 1] - sec_off[0][k];
            size_t bn = sec_off[i][k + 1] - sec_off[i][k];
            const char *a = v[0].dump.p + sec_off[0][k];
            const char *b = v[i].dump.p + sec_off[i][k];
            if (an == bn && !memcmp(a, b, an))
                continue;
            size_t at = 0;
            while (at < an && at < bn && a[at] == b[at])
                at++;
            failf(k, "%s differs from %s in %s at byte %zu (%zu vs %zu bytes)",
                  v[i].name, v[0].name, sec_names[k], at, an, bn);
            if (verbose && (k == S_LOG || k == S_HIST || k == S_HRANGE || k == S_SEL)) {
                size_t from = at > 40 ? at - 40 : 0;
                printf("  A: ");
                esc_print(a + from, an - from < 160 ? an - from : 160);
                printf("\n  B: ");
                esc_print(b + from, bn - from < 160 ? bn - from : 160);
                printf("\n");
            }
            return;
        }
    }
}

static void peek_state(struct variant *v, uint32_t kind)
{
    struct wsap_vtcore *t = v->t;
    int found;
    char *s = NULL;
    switch (kind % 9) {
    case 0:
    case 1:
        wsap_vtcore_snapshot_update(v->inc, t);
        break;
    case 2:
        wsap_vtcore_snapshot_update_live(v->live, t);
        break;
    case 3:
        s = wsap_vtcore_history_text(t, 20);
        break;
    case 4:
        s = wsap_vtcore_selection_text(t);
        break;
    case 5:
        wsap_vtcore_find_prompt(t, 5, -1, &found);
        break;
    case 6:
        s = wsap_vtcore_link_at(t, (struct wsap_vtcore_vector2i){ 0, 0 });
        break;
    case 7:
        wsap_vtcore_history_rows(t);
        break;
    default: {
        uint64_t ids[8];
        wsap_vtcore_graphics_rows(t, (kind & 1) != 0, 0, 8, ids);
        break;
    }
    }
    wsap_vtcore_text_free(s);
}

static void feed_variant(struct variant *v, const char *d, size_t n, unsigned flags)
{
    use_isa(v);
    size_t i = 0;
    while (i < n) {
        size_t k = n - i;
        if (v->chunk == CH_BYTE) {
            k = 1;
        } else if (v->chunk == CH_SMALL) {
            size_t c = 1 + vr(v) % 24;
            if (c < k)
                k = c;
        } else if (v->chunk == CH_MIXED) {
            size_t c = vr(v) % 3 ? 1 + vr(v) % 3000 : 1 + vr(v) % 7;
            if (c < k)
                k = c;
        }
#ifdef DIFF_FUZZ_ASAN
        /* Copy each chunk to an exact-size allocation so ASan detects over-reads. */
        char *copy = malloc(k ? k : 1);
        if (!copy)
            abort();
        memcpy(copy, d + i, k);
        if (!wsap_vtcore_feed(v->t, copy, k, flags))
            failf(S_FEED, "%s: wsap_vtcore_feed returned false", v->name);
        free(copy);
#else
        if (!wsap_vtcore_feed(v->t, d + i, k, flags))
            failf(S_FEED, "%s: wsap_vtcore_feed returned false", v->name);
#endif
        i += k;
        if (v->peek && vr(v) % (v->chunk == CH_SMALL ? 40 : 3) == 0)
            peek_state(v, vr(v) & 0xffffu);
    }
}

static int run_script(const struct script *s)
{
    init_active_variants();
    struct variant v[NV];
    fail_kind = 0;
    if (nv == 1) {
        v[0] = variant_defs[0];
        v[0].isa = solo_isa;
        v[0].chunk = CH_WHOLE;
        v[0].peek = false;
        v[0].name = "solo";
    } else {
        memcpy(v, active_defs, (size_t)nv * sizeof(v[0]));
    }
    for (int i = 0; i < nv; i++) {
        v[i].index = i;
        struct wsap_vtcore_options o = {
            .size = { s->cols, s->rows },
            .scrollback = s->sb,
            .name = "vt",
            .callbacks = {
                .ud = &v[i],
                .reply = cb_reply,
                .title = cb_title,
                .clipboard = cb_clip,
                .notify = cb_notify,
                .bell = cb_bell,
                .progress = cb_progress,
                .user_var = cb_var,
            },
        };
        wsap_vtcore_theme_default(&o.theme);
        v[i].t = wsap_vtcore_new(&o);
        if (!v[i].t) {
            fprintf(stderr, "wsap_vtcore_new failed for %dx%d sb=%d\n", s->cols, s->rows, s->sb);
            exit(9);
        }
        if (!s->sb)
            wsap_vtcore_set_scrollback_limit(v[i].t, 0);
        v[i].inc = wsap_vtcore_snapshot_new();
        v[i].live = wsap_vtcore_snapshot_new();
        if (!v[i].inc || !v[i].live)
            abort();
        v[i].r = UINT64_C(0xdeadbeefcafef00d) + (uint64_t)i * 77;
        if (s->graphics)
            wsap_vtcore_set_graphics(v[i].t, cb_graphics, &v[i]);
    }
    unsigned flags = s->onlcr ? WSAP_VTCORE_FEED_ONLCR : 0;
    bool graphics_on = s->graphics;
    for (int k = 0; k < s->n && !fail_kind; k++) {
        const struct op *o = &s->ops[k];
        if (o->type == OP_GRAPHICS)
            graphics_on = o->a != 0;
        if (o->type == OP_TRACK && !graphics_on)
            continue;
        if (o->type == OP_CHECK) {
            compare_all(v);
            if (fail_kind)
                fprintf(stderr, "  at operation %d of %d (seed %" PRIu64 ", longline=%d)\n",
                        k, s->n, s->seed, longline_rate);
            continue;
        }
        for (int i = 0; i < nv; i++) {
            struct wsap_vtcore *t = v[i].t;
            use_isa(&v[i]);
            struct wsap_vtcore_vector2i cell = { o->a, o->b };
            switch (o->type) {
            case OP_FEED:
                feed_variant(&v[i], o->data, o->len, flags);
                break;
            case OP_PEEK:
                peek_state(&v[i], (uint32_t)o->a);
                break;
            case OP_RESIZE:
                if (!wsap_vtcore_resize(t, cell))
                    failf(S_FEED, "wsap_vtcore_resize returned false");
                break;
            case OP_SCROLL:
                wsap_vtcore_scroll(t, o->a);
                break;
            case OP_SCROLL_TO:
                wsap_vtcore_scroll_to(t, o->a);
                break;
            case OP_FOCUS:
                wsap_vtcore_focus(t, o->a != 0);
                break;
            case OP_SEL_START:
                wsap_vtcore_select_start(t, cell, o->c != 0, (enum wsap_vtcore_select_unit)o->d);
                break;
            case OP_SEL_EXT:
                if (wsap_vtcore_has_selection(t))
                    wsap_vtcore_select_extend(t, cell, o->c != 0);
                break;
            case OP_SEL_CLEAR:
                wsap_vtcore_select_clear(t);
                break;
            case OP_LIMIT:
                if (!wsap_vtcore_set_scrollback_limit(t, o->a))
                    failf(S_FEED, "wsap_vtcore_set_scrollback_limit returned false");
                break;
            case OP_THEME: {
                struct wsap_vtcore_theme th;
                if (o->a == 1)
                    wsap_vtcore_theme_high_contrast(&th);
                else
                    wsap_vtcore_theme_default(&th);
                if (o->a == 2) {
                    th.fg = 0xff000000u;
                    th.bg = 0xffffffffu;
                }
                wsap_vtcore_set_theme(t, &th);
                break;
            }
            case OP_CELLPX:
                wsap_vtcore_set_cell_pixels(t, cell);
                break;
            case OP_SCHEME:
                wsap_vtcore_set_color_scheme(t, (enum wsap_vtcore_color_scheme)o->a);
                break;
            case OP_GRAPHICS:
                wsap_vtcore_set_graphics(t, o->a ? cb_graphics : NULL, &v[i]);
                break;
            case OP_TRACK:
                wsap_vtcore_graphics_track_rows(t, o->a, o->b);
                break;
            case OP_CURDEF:
                wsap_vtcore_set_cursor_default(t, (enum wsap_vtcore_cursor_style)o->a, o->b != 0);
                break;
            default:
                break;
            }
        }
    }
    for (int i = 0; i < nv; i++) {
        wsap_vtcore_free(v[i].t);
        wsap_vtcore_snapshot_free(v[i].inc);
        wsap_vtcore_snapshot_free(v[i].live);
        free(v[i].log.p);
        free(v[i].dump.p);
        free(v[i].map.keys);
        free(v[i].map.vals);
        free(v[i].hist);
    }
    return fail_kind;
}

static int classify_script(const struct script *s, bool loud)
{
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    if (pid == 0) {
        if (!loud) {
            if (!freopen("/dev/null", "w", stdout) || !freopen("/dev/null", "w", stderr))
                _exit(99);
        }
        alarm(60);
        int k = run_script(s);
        fflush(stdout);
        fflush(stderr);
        _exit(k || fail_kind ? 1 + k : 0);
    }
    int st;
    if (waitpid(pid, &st, 0) < 0)
        return 0;
    if (WIFSIGNALED(st))
        return WTERMSIG(st) == SIGALRM ? 101 : 100;
    int e = WEXITSTATUS(st);
    return e > 60 || e == 23 ? 100 : e;
}

static void print_script(const struct script *s)
{
    printf("size %dx%d scrollback %d onlcr %d graphics %d\n",
           s->cols, s->rows, s->sb, (int)s->onlcr, (int)s->graphics);
    for (int i = 0; i < s->n; i++) {
        const struct op *o = &s->ops[i];
        printf("  %s", op_names[o->type]);
        if (o->type == OP_FEED) {
            printf(" %zu \"", o->len);
            esc_print(o->data, o->len);
            printf("\"");
        } else if (o->type != OP_CHECK) {
            printf(" %d %d %d %d", o->a, o->b, o->c, o->d);
        }
        printf("\n");
    }
}

static bool budget_left(const struct timespec *t0, double budget)
{
    struct timespec t1;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    return (double)(t1.tv_sec - t0->tv_sec) < budget;
}

static void minimize_script(struct script *s, double budget)
{
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int want = classify_script(s, false);
    printf("class %d with %d operations\n", want, s->n);
    if (!want)
        return;
    bool changed = true;
    while (changed && budget_left(&t0, budget)) {
        changed = false;
        for (int size = s->n / 2; size >= 1 && budget_left(&t0, budget); size /= 2) {
            for (int at = 0; at + size <= s->n && budget_left(&t0, budget);) {
                struct script c = *s;
                c.ops = malloc((size_t)s->n * sizeof(*c.ops));
                if (!c.ops)
                    abort();
                memcpy(c.ops, s->ops, (size_t)at * sizeof(*c.ops));
                memcpy(c.ops + at, s->ops + at + size,
                       (size_t)(s->n - at - size) * sizeof(*c.ops));
                c.n = s->n - size;
                if (c.n && c.ops[c.n - 1].type != OP_CHECK) {
                    free(c.ops);
                    at += size;
                    continue;
                }
                if (c.n && classify_script(&c, false) == want) {
                    free(s->ops);
                    s->ops = c.ops;
                    s->cap = s->n;
                    s->n = c.n;
                    changed = true;
                } else {
                    free(c.ops);
                    at += size;
                }
            }
        }
        for (int i = 0; i < s->n && budget_left(&t0, budget); i++) {
            struct op *o = &s->ops[i];
            if (o->type != OP_FEED)
                continue;
            for (size_t size = o->len > 1 ? o->len / 2 : 1;
                 size >= 1 && budget_left(&t0, budget); size /= 2) {
                for (size_t at = 0; at + size <= o->len && budget_left(&t0, budget);) {
                    char *old = o->data;
                    size_t oldn = o->len;
                    char *d = malloc(oldn + 1);
                    if (!d)
                        abort();
                    memcpy(d, old, at);
                    memcpy(d + at, old + at + size, oldn - at - size);
                    o->data = d;
                    o->len = oldn - size;
                    if (classify_script(s, false) == want) {
                        free(old);
                        changed = true;
                    } else {
                        free(d);
                        o->data = old;
                        o->len = oldn;
                        at += size;
                    }
                }
            }
        }
        for (int k = 0; k < 6 && budget_left(&t0, budget); k++) {
            struct script c = *s;
            if (k == 0)
                c.sb = c.sb > 100 ? 100 : c.sb;
            if (k == 1)
                c.onlcr = false;
            if (k == 2)
                c.graphics = false;
            if (k == 3)
                c.cols = c.cols > 1 ? c.cols / 2 : 1;
            if (k == 4)
                c.rows = c.rows > 1 ? c.rows / 2 : 1;
            if (k == 5)
                c.rows = c.rows > 1 ? c.rows - 1 : 1;
            if (c.sb == s->sb && c.onlcr == s->onlcr && c.graphics == s->graphics &&
                c.cols == s->cols && c.rows == s->rows)
                continue;
            if (classify_script(&c, false) == want) {
                s->sb = c.sb;
                s->onlcr = c.onlcr;
                s->graphics = c.graphics;
                s->cols = c.cols;
                s->rows = c.rows;
                changed = true;
            }
        }
    }
    print_script(s);
    verbose = true;
    classify_script(s, true);
}

static int fuzz_workers(void)
{
    const char *env = getenv("WSAP_VTCORE_TEST_THREADS");
    long n = env ? atol(env) : sysconf(_SC_NPROCESSORS_ONLN);
    if (n < 1)
        n = 1;
    if (!env) {
        long cap = getenv("WSAP_VTCORE_TEST_BATCH") ? 4 : 8;
        if (n > cap)
            n = cap;
    }
    return n > 64 ? 64 : (int)n;
}

struct fuzz_pool {
    _Atomic uint64_t next;
    _Atomic int failed;
};

static int run_pool_worker(struct fuzz_pool *pool, uint64_t end)
{
    for (;;) {
        if (atomic_load_explicit(&pool->failed, memory_order_relaxed))
            return 0;
        uint64_t seed = atomic_fetch_add_explicit(&pool->next, 1, memory_order_relaxed);
        if (seed >= end)
            return 0;
        struct script s;
        build_script(&s, seed);
        int r = run_script(&s);
        free_script(&s);
        if (r) {
            atomic_store_explicit(&pool->failed, 1, memory_order_relaxed);
            return 1;
        }
    }
}

static int run_range_in_process(uint64_t start, uint64_t count, int rate)
{
    longline_rate = rate;
    if (count == 0)
        return 0;
    init_active_variants();
    int workers = fuzz_workers();
    if (workers <= 1 || count < 4) {
        for (uint64_t seed = start; seed < start + count; seed++) {
            struct script s;
            build_script(&s, seed);
            int r = run_script(&s);
            free_script(&s);
            if (r)
                return 1;
        }
        return 0;
    }
    if ((uint64_t)workers > count)
        workers = (int)count;
    struct fuzz_pool *pool = mmap(NULL, sizeof(*pool), PROT_READ | PROT_WRITE,
                                  MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (pool == MAP_FAILED)
        abort();
    atomic_init(&pool->next, start);
    atomic_init(&pool->failed, 0);
    uint64_t end = start + count;
    pid_t pids[64];
    int spawned = 0;
    fflush(stdout);
    fflush(stderr);
    /* Fork worker processes because wsap_vtcore_isa_level is process-global. */
    for (int i = 0; i < workers - 1; i++) {
        pid_t pid = fork();
        if (pid < 0)
            break;
        if (pid == 0) {
            int rc = run_pool_worker(pool, end);
            fflush(NULL);
            _exit(rc);
        }
        pids[spawned++] = pid;
    }
    int failed = run_pool_worker(pool, end);
    for (int i = 0; i < spawned; i++) {
        int st = 0;
        if (waitpid(pids[i], &st, 0) < 0 || !WIFEXITED(st) || WEXITSTATUS(st) != 0)
            failed = 1;
    }
    if (atomic_load_explicit(&pool->failed, memory_order_relaxed))
        failed = 1;
    munmap(pool, sizeof(*pool));
    return failed;
}

int main(int argc, char **argv)
{
    if (getenv("SOLO")) {
        nv = 1;
        solo_isa = atoi(getenv("SOLO"));
    }
    verbose = getenv("V") != NULL;

    if (argc == 1 || (argv[1][0] >= '0' && argv[1][0] <= '9')) {
        uint64_t normal_seeds = argc >= 2 ? strtoull(argv[1], NULL, 0) : 500;
        uint64_t longline_seeds = argc >= 3 ? strtoull(argv[2], NULL, 0) : 500;
        if (run_range_in_process(1, normal_seeds, 0) != 0)
            return 1;
        if (run_range_in_process(1, longline_seeds, 1) != 0)
            return 1;
        return 0;
    }

    longline_rate = getenv("LONGLINE") ? atoi(getenv("LONGLINE")) : 0;
    if (argc < 3)
        return 2;
    uint64_t seed = strtoull(argv[2], NULL, 0);
    struct script s;

    if (!strcmp(argv[1], "one")) {
        build_script(&s, seed);
        int k = run_script(&s);
        printf("seed %" PRIu64 ": %d\n", seed, k);
        free_script(&s);
        return k != 0;
    }
    if (!strcmp(argv[1], "show")) {
        build_script(&s, seed);
        print_script(&s);
        free_script(&s);
        return 0;
    }
    if (!strcmp(argv[1], "min")) {
        build_script(&s, seed);
        minimize_script(&s, argc > 3 ? atof(argv[3]) : 60.0);
        free_script(&s);
        return 0;
    }
    if (strcmp(argv[1], "run") != 0)
        return 2;

    uint64_t count = argc > 3 ? strtoull(argv[3], NULL, 0) : 1000;
    double limit = argc > 4 ? atof(argv[4]) : 1e9;
    volatile uint64_t *cur = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                                  MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (cur == MAP_FAILED)
        return 2;
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    uint64_t at = seed, fails = 0, done = 0;
    while (at < seed + count && budget_left(&t0, limit)) {
        fflush(stdout);
        fflush(stderr);
        pid_t pid = fork();
        if (pid == 0) {
            int bad = 0;
            for (uint64_t k = at; k < at + 50 && k < seed + count; k++) {
                cur[0] = k;
                alarm(120);
                build_script(&s, k);
                int r = run_script(&s);
                if (r || fail_kind) {
                    fprintf(stderr, "SEED %" PRIu64 " kind %d\n", k, r);
                    bad++;
                }
                free_script(&s);
            }
            _exit(bad ? 1 : 0);
        }
        int st;
        waitpid(pid, &st, 0);
        if (WIFSIGNALED(st) || WEXITSTATUS(st) > 1) {
            fprintf(stderr, "SEED %" PRIu64 " CRASH status %x\n", cur[0], (unsigned)st);
            fails++;
            done += cur[0] + 1 - at;
            at = cur[0] + 1;
        } else {
            fails += (uint64_t)WEXITSTATUS(st);
            done += 50;
            at += 50;
        }
    }
    munmap((void *)(uintptr_t)cur, 4096);
    printf("DONE %" PRIu64 " seeds, %" PRIu64 " failing batches or crashes\n", done, fails);
    return fails != 0;
}
