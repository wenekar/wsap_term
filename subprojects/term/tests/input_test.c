#include "wsap_vtcore/wsap_vtcore.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct wsap_vtcore_keyboard_state st;
static struct wsap_vtcore_modes m;
static char out[128];
static size_t out_len;

static void mode(unsigned kitty_flags)
{
    st = (struct wsap_vtcore_keyboard_state){0};
    m = (struct wsap_vtcore_modes){ .keyboard = kitty_flags, .grid = { .x = 80, .y = 24 } };
}

static void enc(struct wsap_vtcore_key_event ev)
{
    if (!ev.action) ev.action = WSAP_VTCORE_KEY_PRESS;
    wsap_vtcore_keyboard_update(&st, &ev);
    struct wsap_vtcore_input_result r =
        wsap_vtcore_input_encode_key(&st, &ev, &m, out, sizeof(out));
    out_len = r.len;
}
#define K(...) enc((struct wsap_vtcore_key_event){ __VA_ARGS__ })

static void typed(uint32_t cp, unsigned mods)
{
    K(.codepoint = cp, .base = cp, .text = cp, .mods = mods);
}

static bool consumed;
static void enc_mouse(struct wsap_vtcore_mouse_event ev)
{
    if (ev.pixel.x == 0 && ev.pixel.y == 0)
        ev.pixel = ev.pos;
    struct wsap_vtcore_input_result r =
        wsap_vtcore_input_encode_mouse(&ev, &m, out, sizeof(out));
    out_len = r.len;
    consumed = r.status != WSAP_VTCORE_INPUT_UNHANDLED;
}
#define MOUSE(x_, y_, ...) enc_mouse((struct wsap_vtcore_mouse_event){ .pos = { .x = (x_), .y = (y_) }, __VA_ARGS__ })

static void expect_at(const char *s, int line)
{
    if (out_len != strlen(s) || memcmp(out, s, out_len)) {
        fprintf(stderr, "line %d: expected %s, got %.*s (%zu bytes)\n", line, s,
                (int)out_len, out, out_len);
        abort();
    }
}
#define expect(s) expect_at(s, __LINE__)

static void fprint_hex(FILE *f, const char *s, size_t len)
{
    for (size_t i = 0; i < len; i++)
        fprintf(f, "%s%02x", i ? " " : "", (unsigned char)s[i]);
}

static void expect_bytes_at(const char *s, size_t len, int line)
{
    if (out_len != len || memcmp(out, s, len)) {
        fprintf(stderr, "line %d: expected [%zu: ", line, len);
        fprint_hex(stderr, s, len);
        fprintf(stderr, "], got [%zu: ", out_len);
        fprint_hex(stderr, out, out_len);
        fprintf(stderr, "]\n");
        abort();
    }
}
#define expect_bytes(s, len) expect_bytes_at(s, len, __LINE__)

static void test_newline_mode(void)
{
    struct wsap_vtcore *t = wsap_vtcore_new(NULL);
    assert(t);
    assert(wsap_vtcore_feed(t, "\033[20h", 5, 0));
    m = wsap_vtcore_modes(t);
    K(.key = WSAP_VTCORE_KEY_RETURN); expect("\r\n");
    K(.key = WSAP_VTCORE_KEY_KP_ENTER, .keypad = WSAP_VTCORE_KEY_KP_ENTER); expect("\r\n");
    assert(wsap_vtcore_feed(t, "\033=", 2, 0));
    m = wsap_vtcore_modes(t);
    K(.key = WSAP_VTCORE_KEY_KP_ENTER, .keypad = WSAP_VTCORE_KEY_KP_ENTER); expect("\033OM");
    K(.key = WSAP_VTCORE_KEY_RETURN); expect("\r\n");
    assert(wsap_vtcore_feed(t, "\033>\033[20l\n", 8, WSAP_VTCORE_FEED_ONLCR));
    m = wsap_vtcore_modes(t);
    K(.key = WSAP_VTCORE_KEY_RETURN); expect("\r");
    K(.key = WSAP_VTCORE_KEY_KP_ENTER, .keypad = WSAP_VTCORE_KEY_KP_ENTER); expect("\r");
    wsap_vtcore_free(t);
}

static void test_keypad_numlock_and_decckm(void)
{
    mode(0);
    K(.key = WSAP_VTCORE_KEY_KP_BEGIN); expect("\033[E");
    m.app_cursor = true;
    K(.key = WSAP_VTCORE_KEY_KP_BEGIN); expect("\033OE");

    struct wsap_vtcore *t = wsap_vtcore_new(NULL);
    assert(t);
    assert(wsap_vtcore_feed(t, "\033=", 2, 0));
    m = wsap_vtcore_modes(t);
    K(.key = WSAP_VTCORE_KEY_KP_1, .keypad = WSAP_VTCORE_KEY_KP_1,
      .codepoint = '1', .base = '1', .text = '1', .mods = WSAP_VTCORE_MOD_NUM);
    expect("1");
    K(.key = WSAP_VTCORE_KEY_KP_1, .keypad = WSAP_VTCORE_KEY_KP_1,
      .codepoint = '1', .base = '1', .text = '1');
    expect("\033Oq");
    K(.key = WSAP_VTCORE_KEY_KP_ENTER, .keypad = WSAP_VTCORE_KEY_KP_ENTER,
      .mods = WSAP_VTCORE_MOD_NUM);
    expect("\r");

    assert(wsap_vtcore_feed(t, "\033[>1u", 5, 0));
    m = wsap_vtcore_modes(t);
    K(.key = WSAP_VTCORE_KEY_KP_ADD, .keypad = WSAP_VTCORE_KEY_KP_ADD,
      .codepoint = '+', .base = '+', .text = '+');
    expect("+");
    wsap_vtcore_free(t);
}

static void test_ctrl_symbols_and_altgr(void)
{
    static const struct { uint32_t cp; char want; } table[] = {
        { '`', 0x00 }, { '~', 0x1e },
        { '1', '1'  }, { '!', '!'  },
        { '2', 0x00 }, { '@', 0x00 },
        { '3', 0x1b }, { '#', '#'  },
        { '4', 0x1c }, { '$', '$'  },
        { '5', 0x1d }, { '%', '%'  },
        { '6', 0x1e }, { '^', 0x1e },
        { '7', 0x1f }, { '&', '&'  },
        { '8', 0x7f }, { '*', '*'  },
        { '9', '9'  }, { '(', '('  },
        { '0', '0'  }, { ')', ')'  },
        { '-', 0x1f }, { '_', 0x1f },
        { '=', '='  }, { '+', '+'  },
        { '[', 0x1b }, { '{', 0x1b },
        { ']', 0x1d }, { '}', 0x1d },
        { '\\', 0x1c }, { '|', 0x1c },
        { ';', ';'  }, { ':', ':'  },
        { '\'', '\'' }, { '"', '"' },
        { ',', ','  }, { '<', '<'  },
        { '.', '.'  }, { '>', '>'  },
        { '/', 0x1f }, { '?', 0x7f },
    };
    mode(0);
    for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
        char want[2] = { '\033', table[i].want };
        typed(table[i].cp, WSAP_VTCORE_MOD_CTRL);
        expect_bytes(&table[i].want, 1);
        typed(table[i].cp, WSAP_VTCORE_MOD_CTRL | WSAP_VTCORE_MOD_ALT);
        expect_bytes(want, 2);
    }

    static const struct { uint32_t cp, base; char want; } altgr[] = {
        { '[',  '8', 0x1b },
        { ']',  '9', 0x1d },
        { '\\', '-', 0x1c },
        { '{',  '7', 0x1b },
        { '}',  '0', 0x1d },
        { '@',  'q', 0x00 },
    };
    for (size_t i = 0; i < sizeof(altgr) / sizeof(altgr[0]); i++) {
        K(.codepoint = altgr[i].cp, .base = altgr[i].base, .mods = WSAP_VTCORE_MOD_CTRL);
        expect_bytes(&altgr[i].want, 1);
    }
}

struct mok_bytes {
    const char *data;
    size_t len;
};

#define B(s) { (s), sizeof(s) - 1 }

struct mok_row {
    enum wsap_vtcore_key key;
    uint32_t cp;
    uint32_t shifted;
    struct mok_bytes want[7];
};

static const unsigned mok_mods[7] = {
    0,
    WSAP_VTCORE_MOD_SHIFT,
    WSAP_VTCORE_MOD_ALT,
    WSAP_VTCORE_MOD_ALT | WSAP_VTCORE_MOD_SHIFT,
    WSAP_VTCORE_MOD_CTRL,
    WSAP_VTCORE_MOD_CTRL | WSAP_VTCORE_MOD_SHIFT,
    WSAP_VTCORE_MOD_CTRL | WSAP_VTCORE_MOD_ALT,
};

static void check_mok_table(const char *label, const char *setup,
                            const struct mok_row *rows, size_t count)
{
    struct wsap_vtcore *t = wsap_vtcore_new(NULL);
    assert(t);
    if (setup && *setup)
        assert(wsap_vtcore_feed(t, setup, strlen(setup), 0));
    st = (struct wsap_vtcore_keyboard_state){0};
    m = wsap_vtcore_modes(t);
    for (size_t r = 0; r < count; r++) {
        for (size_t c = 0; c < 7; c++) {
            if (!rows[r].want[c].data)
                continue;
            unsigned mods = mok_mods[c];
            uint32_t text = rows[r].cp;
            if ((mods & WSAP_VTCORE_MOD_SHIFT) && rows[r].shifted)
                text = rows[r].shifted;
            K(.key = rows[r].key, .codepoint = rows[r].cp, .shifted = rows[r].shifted,
              .base = rows[r].cp, .text = text, .mods = mods);
            if (out_len != rows[r].want[c].len ||
                memcmp(out, rows[r].want[c].data, out_len)) {
                fprintf(stderr, "%s row %zu mod %zu (0x%x): expected [%zu: ",
                        label, r, c, mods, rows[r].want[c].len);
                fprint_hex(stderr, rows[r].want[c].data, rows[r].want[c].len);
                fprintf(stderr, "], got [%zu: ", out_len);
                fprint_hex(stderr, out, out_len);
                fprintf(stderr, "]\n");
                abort();
            }
        }
    }
    wsap_vtcore_free(t);
}

static void test_modify_other_keys(void)
{
    static const struct mok_row level0[] = {
        { WSAP_VTCORE_KEY_ESCAPE, 0, 0,
          { B("\033"), B("\033"), B("\033\033"), B("\033\033"), B("\033"), B("\033"), B("\033\033") } },
        { WSAP_VTCORE_KEY_TAB, 0, 0,
          { B("\t"), B("\033[Z"), B("\033\t"), B("\033[Z"), B("\t"), B("\033[Z"), B("\033\t") } },
        { WSAP_VTCORE_KEY_RETURN, 0, 0,
          { B("\r"), B("\r"), B("\033\r"), B("\033\r"), B("\r"), B("\r"), B("\033\r") } },
        { WSAP_VTCORE_KEY_BACKSPACE, 0, 0,
          { B("\177"), B("\177"), B("\033\177"), B("\033\177"), B("\010"), B("\010"), B("\033\010") } },
        { WSAP_VTCORE_KEY_NONE, ' ', ' ',
          { B(" "), B(" "), B("\033 "), B("\033 "), B("\0"), B("\0"), B("\033\0") } },
        { WSAP_VTCORE_KEY_NONE, 'a', 'A',
          { {0}, B("A"), B("\033a"), B("\033A"), B("\001"), B("\001"), B("\033\001") } },
        { WSAP_VTCORE_KEY_NONE, 'i', 'I',
          { {0}, B("I"), B("\033i"), B("\033I"), B("\t"), B("\t"), B("\033\t") } },
        { WSAP_VTCORE_KEY_NONE, 'm', 'M',
          { {0}, B("M"), B("\033m"), B("\033M"), B("\r"), B("\r"), B("\033\r") } },
        { WSAP_VTCORE_KEY_NONE, '[', '{',
          { {0}, B("{"), B("\033["), B("\033{"), B("\033"), B("\033"), B("\033\033") } },
        { WSAP_VTCORE_KEY_NONE, '/', '?',
          { {0}, B("?"), B("\033/"), B("\033?"), B("\037"), B("\177"), B("\033\037") } },
        { WSAP_VTCORE_KEY_NONE, ';', ':',
          { {0}, B(":"), B("\033;"), B("\033:"), B(";"), B(":"), B("\033;") } },
        { WSAP_VTCORE_KEY_NONE, '1', '!',
          { {0}, B("!"), B("\0331"), B("\033!"), B("1"), B("!"), B("\0331") } },
        { WSAP_VTCORE_KEY_NONE, '2', '@',
          { {0}, B("@"), B("\0332"), B("\033@"), B("\0"), B("\0"), B("\033\0") } },
        { WSAP_VTCORE_KEY_NONE, '6', '^',
          { {0}, B("^"), B("\0336"), B("\033^"), B("\036"), B("\036"), B("\033\036") } },
        { WSAP_VTCORE_KEY_NONE, '9', '(',
          { {0}, B("("), B("\0339"), B("\033("), B("9"), B("("), B("\0339") } },
    };
    static const struct mok_row level0_decbkm[] = {
        { WSAP_VTCORE_KEY_BACKSPACE, 0, 0,
          { B("\010"), B("\010"), B("\033\010"), B("\033\010"), B("\177"), B("\177"), B("\033\177") } },
    };
    static const struct mok_row level1[] = {
        { WSAP_VTCORE_KEY_ESCAPE, 0, 0,
          { B("\033"), B("\033"), B("\033\033"), B("\033\033"), B("\033"), B("\033"), B("\033\033") } },
        { WSAP_VTCORE_KEY_TAB, 0, 0,
          { B("\t"), B("\033[Z"), B("\033\t"), B("\033[Z"),
            B("\033[27;5;9~"), B("\033[27;6;9~"), B("\033[27;7;9~") } },
        { WSAP_VTCORE_KEY_RETURN, 0, 0,
          { B("\r"), B("\033[27;2;13~"), B("\033\r"), B("\033[27;4;13~"),
            B("\033[27;5;13~"), B("\033[27;6;13~"), B("\033[27;7;13~") } },
        { WSAP_VTCORE_KEY_BACKSPACE, 0, 0,
          { B("\177"), B("\177"), B("\033\177"), B("\033\177"), B("\010"), B("\010"), B("\033\010") } },
        { WSAP_VTCORE_KEY_NONE, ' ', ' ',
          { B(" "), B(" "), B("\033 "), B("\033 "), B("\0"), B("\0"), B("\033\0") } },
        { WSAP_VTCORE_KEY_NONE, 'a', 'A',
          { {0}, B("A"), B("\033a"), B("\033A"), B("\001"), B("\001"), B("\033\001") } },
        { WSAP_VTCORE_KEY_NONE, 'i', 'I',
          { {0}, B("I"), B("\033i"), B("\033I"), B("\t"), B("\t"), B("\033\t") } },
        { WSAP_VTCORE_KEY_NONE, 'm', 'M',
          { {0}, B("M"), B("\033m"), B("\033M"), B("\r"), B("\r"), B("\033\r") } },
        { WSAP_VTCORE_KEY_NONE, '[', '{',
          { {0}, B("{"), B("\033["), B("\033{"), B("\033"), B("\033"), B("\033\033") } },
        { WSAP_VTCORE_KEY_NONE, '/', '?',
          { {0}, B("?"), B("\033/"), B("\033?"), B("\037"), B("\177"), B("\033\037") } },
        { WSAP_VTCORE_KEY_NONE, ';', ':',
          { {0}, B(":"), B("\033;"), B("\033:"),
            B("\033[27;5;59~"), B("\033[27;6;58~"), B("\033[27;7;59~") } },
        { WSAP_VTCORE_KEY_NONE, '1', '!',
          { {0}, B("!"), B("\0331"), B("\033!"),
            B("\033[27;5;49~"), B("\033[27;6;33~"), B("\033[27;7;49~") } },
        { WSAP_VTCORE_KEY_NONE, '2', '@',
          { {0}, B("@"), B("\0332"), B("\033@"), B("\0"), B("\0"), B("\033\0") } },
        { WSAP_VTCORE_KEY_NONE, '6', '^',
          { {0}, B("^"), B("\0336"), B("\033^"), B("\036"), B("\036"), B("\033\036") } },
        { WSAP_VTCORE_KEY_NONE, '9', '(',
          { {0}, B("("), B("\0339"), B("\033("),
            B("\033[27;5;57~"), B("\033[27;6;40~"), B("\033[27;7;57~") } },
    };
    static const struct mok_row level2[] = {
        { WSAP_VTCORE_KEY_ESCAPE, 0, 0,
          { B("\033"), B("\033[27;2;27~"), B("\033[27;3;27~"), B("\033[27;4;27~"),
            B("\033[27;5;27~"), B("\033[27;6;27~"), B("\033[27;7;27~") } },
        { WSAP_VTCORE_KEY_TAB, 0, 0,
          { B("\t"), B("\033[Z"), B("\033[27;3;9~"), B("\033[27;4;9~"),
            B("\033[27;5;9~"), B("\033[27;6;9~"), B("\033[27;7;9~") } },
        { WSAP_VTCORE_KEY_RETURN, 0, 0,
          { B("\r"), B("\033[27;2;13~"), B("\033[27;3;13~"), B("\033[27;4;13~"),
            B("\033[27;5;13~"), B("\033[27;6;13~"), B("\033[27;7;13~") } },
        { WSAP_VTCORE_KEY_BACKSPACE, 0, 0,
          { B("\177"), B("\033[27;2;127~"), B("\033[27;3;127~"), B("\033[27;4;127~"),
            B("\010"), B("\033[27;6;8~"), B("\033[27;7;8~") } },
        { WSAP_VTCORE_KEY_NONE, ' ', ' ',
          { B(" "), B("\033[27;2;32~"), B("\033[27;3;32~"), B("\033[27;4;32~"),
            B("\033[27;5;32~"), B("\033[27;6;32~"), B("\033[27;7;32~") } },
        { WSAP_VTCORE_KEY_NONE, 'a', 'A',
          { {0}, B("\033[27;2;65~"), B("\033[27;3;97~"), B("\033[27;4;65~"),
            B("\033[27;5;97~"), B("\033[27;6;65~"), B("\033[27;7;97~") } },
        { WSAP_VTCORE_KEY_NONE, 'i', 'I',
          { {0}, B("\033[27;2;73~"), B("\033[27;3;105~"), B("\033[27;4;73~"),
            B("\033[27;5;105~"), B("\033[27;6;73~"), B("\033[27;7;105~") } },
        { WSAP_VTCORE_KEY_NONE, 'm', 'M',
          { {0}, B("\033[27;2;77~"), B("\033[27;3;109~"), B("\033[27;4;77~"),
            B("\033[27;5;109~"), B("\033[27;6;77~"), B("\033[27;7;109~") } },
        { WSAP_VTCORE_KEY_NONE, '[', '{',
          { {0}, B("\033[27;2;123~"), B("\033[27;3;91~"), B("\033[27;4;123~"),
            B("\033[27;5;91~"), B("\033[27;6;123~"), B("\033[27;7;91~") } },
        { WSAP_VTCORE_KEY_NONE, '/', '?',
          { {0}, B("?"), B("\033[27;3;47~"), B("\033[27;4;63~"),
            B("\033[27;5;47~"), B("\033[27;6;63~"), B("\033[27;7;47~") } },
        { WSAP_VTCORE_KEY_NONE, ';', ':',
          { {0}, B(":"), B("\033[27;3;59~"), B("\033[27;4;58~"),
            B("\033[27;5;59~"), B("\033[27;6;58~"), B("\033[27;7;59~") } },
        { WSAP_VTCORE_KEY_NONE, '1', '!',
          { {0}, B("!"), B("\033[27;3;49~"), B("\033[27;4;33~"),
            B("\033[27;5;49~"), B("\033[27;6;33~"), B("\033[27;7;49~") } },
        { WSAP_VTCORE_KEY_NONE, '2', '@',
          { {0}, B("\033[27;2;64~"), B("\033[27;3;50~"), B("\033[27;4;64~"),
            B("\033[27;5;50~"), B("\033[27;6;64~"), B("\033[27;7;50~") } },
        { WSAP_VTCORE_KEY_NONE, '6', '^',
          { {0}, B("\033[27;2;94~"), B("\033[27;3;54~"), B("\033[27;4;94~"),
            B("\033[27;5;54~"), B("\033[27;6;94~"), B("\033[27;7;54~") } },
        { WSAP_VTCORE_KEY_NONE, '9', '(',
          { {0}, B("("), B("\033[27;3;57~"), B("\033[27;4;40~"),
            B("\033[27;5;57~"), B("\033[27;6;40~"), B("\033[27;7;57~") } },
    };
    static const struct mok_row format1[] = {
        { WSAP_VTCORE_KEY_ESCAPE, 0, 0,
          { B("\033"), B("\033[27;2u"), B("\033[27;3u"), B("\033[27;4u"),
            B("\033[27;5u"), B("\033[27;6u"), B("\033[27;7u") } },
        { WSAP_VTCORE_KEY_TAB, 0, 0,
          { B("\t"), B("\033[Z"), B("\033[9;3u"), B("\033[9;4u"),
            B("\033[9;5u"), B("\033[9;6u"), B("\033[9;7u") } },
        { WSAP_VTCORE_KEY_RETURN, 0, 0,
          { B("\r"), B("\033[13;2u"), B("\033[13;3u"), B("\033[13;4u"),
            B("\033[13;5u"), B("\033[13;6u"), B("\033[13;7u") } },
        { WSAP_VTCORE_KEY_BACKSPACE, 0, 0,
          { B("\177"), B("\033[127;2u"), B("\033[127;3u"), B("\033[127;4u"),
            B("\010"), B("\033[8;6u"), B("\033[8;7u") } },
        { WSAP_VTCORE_KEY_NONE, ' ', ' ',
          { B(" "), B("\033[32;2u"), B("\033[32;3u"), B("\033[32;4u"),
            B("\033[32;5u"), B("\033[32;6u"), B("\033[32;7u") } },
        { WSAP_VTCORE_KEY_NONE, 'a', 'A',
          { B("a"), B("\033[65;2u"), B("\033[97;3u"), B("\033[65;4u"),
            B("\033[97;5u"), B("\033[65;6u"), B("\033[97;7u") } },
        { WSAP_VTCORE_KEY_NONE, '1', '!',
          { B("1"), B("!"), B("\033[49;3u"), B("\033[33;4u"),
            B("\033[49;5u"), B("\033[33;6u"), B("\033[49;7u") } },
    };
    static const struct mok_row functional[] = {
        { WSAP_VTCORE_KEY_UP, 0, 0,
          { B("\033[A"), B("\033[1;2A"), B("\033[1;3A"), B("\033[1;4A"),
            B("\033[1;5A"), B("\033[1;6A"), B("\033[1;7A") } },
        { WSAP_VTCORE_KEY_F1, 0, 0,
          { B("\033OP"), B("\033[1;2P"), B("\033[1;3P"), B("\033[1;4P"),
            B("\033[1;5P"), B("\033[1;6P"), B("\033[1;7P") } },
        { WSAP_VTCORE_KEY_F5, 0, 0,
          { B("\033[15~"), B("\033[15;2~"), B("\033[15;3~"), B("\033[15;4~"),
            B("\033[15;5~"), B("\033[15;6~"), B("\033[15;7~") } },
        { WSAP_VTCORE_KEY_DELETE, 0, 0,
          { B("\033[3~"), B("\033[3;2~"), B("\033[3;3~"), B("\033[3;4~"),
            B("\033[3;5~"), B("\033[3;6~"), B("\033[3;7~") } },
    };

    check_mok_table("level0", "\033[>4;0m", level0, sizeof(level0) / sizeof(level0[0]));
    check_mok_table("level0-decbkm", "\033[?67h", level0_decbkm,
                    sizeof(level0_decbkm) / sizeof(level0_decbkm[0]));
    check_mok_table("level1", "\033[>4;1m", level1, sizeof(level1) / sizeof(level1[0]));
    check_mok_table("level2", "\033[>4;2m", level2, sizeof(level2) / sizeof(level2[0]));
    check_mok_table("format1", "\033[>4;2m\033[>4;1f", format1,
                    sizeof(format1) / sizeof(format1[0]));
    check_mok_table("func-level0", "\033[>4;0m", functional,
                    sizeof(functional) / sizeof(functional[0]));
    check_mok_table("func-level1", "\033[>4;1m", functional,
                    sizeof(functional) / sizeof(functional[0]));
    check_mok_table("func-level2", "\033[>4;2m", functional,
                    sizeof(functional) / sizeof(functional[0]));
}

static void test_menu_and_f13_to_f24(void)
{
    static const struct { enum wsap_vtcore_key key; const char *want; } keys[] = {
        { WSAP_VTCORE_KEY_MENU, "\033[29~" },
        { WSAP_VTCORE_KEY_F13, "\033[1;2P" },
        { WSAP_VTCORE_KEY_F14, "\033[1;2Q" },
        { WSAP_VTCORE_KEY_F15, "\033[1;2R" },
        { WSAP_VTCORE_KEY_F16, "\033[1;2S" },
        { WSAP_VTCORE_KEY_F17, "\033[15;2~" },
        { WSAP_VTCORE_KEY_F18, "\033[17;2~" },
        { WSAP_VTCORE_KEY_F19, "\033[18;2~" },
        { WSAP_VTCORE_KEY_F20, "\033[19;2~" },
        { WSAP_VTCORE_KEY_F21, "\033[20;2~" },
        { WSAP_VTCORE_KEY_F22, "\033[21;2~" },
        { WSAP_VTCORE_KEY_F23, "\033[23;2~" },
        { WSAP_VTCORE_KEY_F24, "\033[24;2~" },
    };
    mode(0);
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        K(.key = keys[i].key);
        expect_bytes(keys[i].want, strlen(keys[i].want));
    }
}

static void test_paste_direction_marks(void)
{
    static const char kept[] = "a\u200eb\u200fc\u061cd\ufeffe";
    static const char stripped[] = "a\u202a\u202b\u202c\u202d\u202eb\u2066\u2067\u2068\u2069c";
    char buf[sizeof(stripped) + WSAP_VTCORE_PASTE_EXTRA];
    struct wsap_vtcore_modes plain = {0};

    struct wsap_vtcore_input_result r =
        wsap_vtcore_input_encode_paste(&plain, kept, sizeof(kept) - 1, buf, sizeof(buf));
    assert(r.status == WSAP_VTCORE_INPUT_BYTES && r.len == sizeof(kept) - 1);
    assert(!memcmp(buf, kept, r.len));

    r = wsap_vtcore_input_encode_paste(&plain, stripped, sizeof(stripped) - 1, buf, sizeof(buf));
    assert(r.status == WSAP_VTCORE_INPUT_BYTES && r.len == 3);
    assert(!memcmp(buf, "abc", 3));
}

int main(void)
{
    test_newline_mode();
    test_keypad_numlock_and_decckm();
    test_ctrl_symbols_and_altgr();
    test_modify_other_keys();
    test_menu_and_f13_to_f24();
    test_paste_direction_marks();
    mode(0);
    K(.key = WSAP_VTCORE_KEY_UP); expect("\033[A");
    K(.key = WSAP_VTCORE_KEY_HOME); expect("\033[H");
    K(.key = WSAP_VTCORE_KEY_DELETE); expect("\033[3~");
    K(.key = WSAP_VTCORE_KEY_PAGE_UP); expect("\033[5~");
    K(.key = WSAP_VTCORE_KEY_F1); expect("\033OP");
    K(.key = WSAP_VTCORE_KEY_F5); expect("\033[15~");
    K(.key = WSAP_VTCORE_KEY_F12); expect("\033[24~");
    K(.key = WSAP_VTCORE_KEY_RETURN); expect("\r");
    K(.key = WSAP_VTCORE_KEY_ESCAPE); expect("\033");
    K(.key = WSAP_VTCORE_KEY_TAB); expect("\t");
    K(.key = WSAP_VTCORE_KEY_TAB, .mods = WSAP_VTCORE_MOD_SHIFT); expect("\033[Z");
    K(.key = WSAP_VTCORE_KEY_BACKSPACE); expect("\177");
    K(.key = WSAP_VTCORE_KEY_RIGHT, .mods = WSAP_VTCORE_MOD_CTRL); expect("\033[1;5C");
    K(.key = WSAP_VTCORE_KEY_F5, .mods = WSAP_VTCORE_MOD_SHIFT); expect("\033[15;2~");
    K(.key = WSAP_VTCORE_KEY_DELETE, .mods = WSAP_VTCORE_MOD_CTRL); expect("\033[3;5~");

    m.backarrow_bs = true;
    K(.key = WSAP_VTCORE_KEY_BACKSPACE); expect("\010");
    m.backarrow_bs = false;

    m.app_cursor = true;
    K(.key = WSAP_VTCORE_KEY_UP); expect("\033OA");
    K(.key = WSAP_VTCORE_KEY_END); expect("\033OF");

    K(.key = WSAP_VTCORE_KEY_UP, .mods = WSAP_VTCORE_MOD_CTRL); expect("\033[1;5A");
    m.app_cursor = false;

    typed('a', 0); expect("a");
    typed(0x00E9, 0); expect("\xc3\xa9");
    K(.codepoint = 'a', .shifted = 'A', .base = 'a', .text = 'A',
      .mods = WSAP_VTCORE_MOD_SHIFT); expect("A");
    K(.action = WSAP_VTCORE_KEY_RELEASE, .codepoint = 'a', .text = 'a'); expect("");

    typed('c', WSAP_VTCORE_MOD_CTRL); expect("\003");
    typed('a', WSAP_VTCORE_MOD_CTRL); expect("\001");
    typed('\\', WSAP_VTCORE_MOD_CTRL); expect("\034");
    typed(' ', WSAP_VTCORE_MOD_CTRL); assert(out_len == 1 && out[0] == 0);

    K(.codepoint = '2', .shifted = '@', .base = '2', .text = '@',
      .mods = WSAP_VTCORE_MOD_CTRL | WSAP_VTCORE_MOD_SHIFT);
    assert(out_len == 1 && out[0] == 0);

    typed('b', WSAP_VTCORE_MOD_ALT); expect("\033b");
    typed('b', WSAP_VTCORE_MOD_ALT | WSAP_VTCORE_MOD_CTRL); expect("\033\002");
    K(.key = WSAP_VTCORE_KEY_BACKSPACE, .mods = WSAP_VTCORE_MOD_ALT); expect("\033\177");
    K(.key = WSAP_VTCORE_KEY_RETURN, .mods = WSAP_VTCORE_MOD_ALT); expect("\033\r");
    K(.key = WSAP_VTCORE_KEY_TAB, .mods = WSAP_VTCORE_MOD_ALT); expect("\033\t");
    K(.key = WSAP_VTCORE_KEY_TAB, .mods = WSAP_VTCORE_MOD_ALT | WSAP_VTCORE_MOD_SHIFT); expect("\033[Z");
    K(.key = WSAP_VTCORE_KEY_ESCAPE, .mods = WSAP_VTCORE_MOD_ALT); expect("\033\033");

    K(.key = WSAP_VTCORE_KEY_LEFT, .mods = WSAP_VTCORE_MOD_ALT); expect("\033[1;3D");

    {
        char b_null[16];
        struct wsap_vtcore_input_result r = wsap_vtcore_input_encode_key(
            NULL,
            &(struct wsap_vtcore_key_event){ .key = WSAP_VTCORE_KEY_UP, .action = WSAP_VTCORE_KEY_PRESS },
            &(struct wsap_vtcore_modes){0},
            b_null, sizeof(b_null));
        assert(r.status == WSAP_VTCORE_INPUT_BYTES && r.len == 3 && !memcmp(b_null, "\033[A", 3));
    }

    K(.codepoint = 'b', .base = 'b', .text = 0x222B, .text_deferred = true);
    expect("");

    K(.key = WSAP_VTCORE_KEY_KP_DELETE, .keypad = WSAP_VTCORE_KEY_KP_DECIMAL); expect("\033[3~");
    K(.key = WSAP_VTCORE_KEY_KP_ENTER, .keypad = WSAP_VTCORE_KEY_KP_ENTER); expect("\r");
    K(.key = WSAP_VTCORE_KEY_KP_LEFT, .keypad = WSAP_VTCORE_KEY_KP_4); expect("\033[D");

    m.app_keypad = true;
    K(.key = WSAP_VTCORE_KEY_KP_END, .keypad = WSAP_VTCORE_KEY_KP_1); expect("\033Oq");
    K(.key = WSAP_VTCORE_KEY_KP_ENTER, .keypad = WSAP_VTCORE_KEY_KP_ENTER); expect("\033OM");
    K(.key = WSAP_VTCORE_KEY_KP_ADD, .keypad = WSAP_VTCORE_KEY_KP_ADD); expect("\033Ok");
    m.app_keypad = false;

    mode(1);
    K(.key = WSAP_VTCORE_KEY_ESCAPE); expect("\033[27u");
    K(.key = WSAP_VTCORE_KEY_DELETE); expect("\033[3~");
    K(.key = WSAP_VTCORE_KEY_F3); expect("\033[13~");
    K(.key = WSAP_VTCORE_KEY_KP_ENTER, .keypad = WSAP_VTCORE_KEY_KP_ENTER); expect("\033[57414u");
    typed('i', WSAP_VTCORE_MOD_CTRL); expect("\033[105;5u");
    K(.key = WSAP_VTCORE_KEY_RETURN, .mods = WSAP_VTCORE_MOD_CTRL); expect("\033[13;5u");

    typed('a', 0); expect("a");
    K(.key = WSAP_VTCORE_KEY_RETURN); expect("\r");

    K(.key = WSAP_VTCORE_KEY_UP, .action = WSAP_VTCORE_KEY_RELEASE); expect("");
    K(.key = WSAP_VTCORE_KEY_LSHIFT); expect("");

    mode(1 | 4);
    K(.codepoint = 'a', .shifted = 'A', .base = 'a', .text = 'A',
      .mods = WSAP_VTCORE_MOD_CTRL | WSAP_VTCORE_MOD_SHIFT); expect("\033[97:65;6u");

    mode(1 | 2 | 8);
    K(.key = WSAP_VTCORE_KEY_ESCAPE); expect("\033[27;1u");
    K(.key = WSAP_VTCORE_KEY_ESCAPE, .action = WSAP_VTCORE_KEY_REPEAT); expect("\033[27;1:2u");
    K(.key = WSAP_VTCORE_KEY_ESCAPE, .action = WSAP_VTCORE_KEY_RELEASE); expect("\033[27;1:3u");
    K(.key = WSAP_VTCORE_KEY_UP, .action = WSAP_VTCORE_KEY_REPEAT); expect("\033[1;1:2A");

    mode(31);
    K(.codepoint = 1092, .base = 'a', .text = 1092);
    expect("\033[1092::97;1;1092u");
    K(.codepoint = 'a', .shifted = 'A', .base = 'a', .text = 'A',
      .mods = WSAP_VTCORE_MOD_SHIFT); expect("\033[97:65;2;65u");

    K(.action = WSAP_VTCORE_KEY_RELEASE, .codepoint = 'a', .base = 'a', .text = 'a');
    expect("\033[97;1:3u");

    mode(1 | 2 | 8);
    K(.key = WSAP_VTCORE_KEY_LSHIFT, .mods = WSAP_VTCORE_MOD_SHIFT); expect("\033[57441;2u");
    K(.key = WSAP_VTCORE_KEY_RSHIFT, .mods = WSAP_VTCORE_MOD_SHIFT); expect("\033[57447;2u");
    K(.key = WSAP_VTCORE_KEY_LSHIFT, .action = WSAP_VTCORE_KEY_RELEASE, .mods = WSAP_VTCORE_MOD_SHIFT);
    expect("\033[57441;2:3u");
    K(.key = WSAP_VTCORE_KEY_RSHIFT, .action = WSAP_VTCORE_KEY_RELEASE, .mods = WSAP_VTCORE_MOD_SHIFT);
    expect("\033[57447;1:3u");

    K(.key = WSAP_VTCORE_KEY_ISO_LEVEL3_SHIFT); expect("\033[57453;1u");
    K(.key = WSAP_VTCORE_KEY_ISO_LEVEL5_SHIFT); expect("\033[57454;1u");
    K(.key = WSAP_VTCORE_KEY_CAPS_LOCK); expect("\033[57358;65u");

    mode(15);
    K(.key = WSAP_VTCORE_KEY_ISO_LEVEL3_SHIFT); expect("\033[57453;1u");

    mode(1 | 2 | 4);
    K(.key = WSAP_VTCORE_KEY_CAPS_LOCK); expect("");
    K(.key = WSAP_VTCORE_KEY_CAPS_LOCK, .action = WSAP_VTCORE_KEY_RELEASE); expect("");

    mode(1 | 2 | 4 | 8);
    K(.key = WSAP_VTCORE_KEY_CAPS_LOCK); expect("\033[57358;65u");
    K(.key = WSAP_VTCORE_KEY_CAPS_LOCK, .action = WSAP_VTCORE_KEY_RELEASE,
      .mods = WSAP_VTCORE_MOD_CAPS); expect("\033[57358;65:3u");

    mode(1);
    K(.key = WSAP_VTCORE_KEY_LEFT, .mods = WSAP_VTCORE_MOD_NUM); expect("\033[1;129D");
    K(.key = WSAP_VTCORE_KEY_LEFT); expect("\033[D");
    K(.key = WSAP_VTCORE_KEY_F1, .mods = WSAP_VTCORE_MOD_CAPS); expect("\033[1;65P");
    K(.codepoint = 'a', .base = 'a', .mods = WSAP_VTCORE_MOD_CTRL | WSAP_VTCORE_MOD_CAPS);
    expect("\033[97;69u");
    K(.codepoint = 'a', .base = 'a', .mods = WSAP_VTCORE_MOD_CTRL);
    expect("\033[97;5u");
    K(.codepoint = 'a', .base = 'a', .text = 'A', .mods = WSAP_VTCORE_MOD_CAPS);
    expect("A");
    K(.key = WSAP_VTCORE_KEY_RETURN, .mods = WSAP_VTCORE_MOD_CAPS); expect("\r");

    mode(1 | 8);
    K(.codepoint = 'a', .base = 'a', .text = 'A', .mods = WSAP_VTCORE_MOD_CAPS);
    expect("\033[97;65u");
    K(.key = WSAP_VTCORE_KEY_RETURN, .mods = WSAP_VTCORE_MOD_CAPS); expect("\033[13;65u");

    mode(0);
    K(.key = WSAP_VTCORE_KEY_LEFT, .mods = WSAP_VTCORE_MOD_NUM); expect("\033[D");
    K(.key = WSAP_VTCORE_KEY_F1, .mods = WSAP_VTCORE_MOD_CAPS); expect("\033OP");
    K(.codepoint = 'a', .base = 'a', .mods = WSAP_VTCORE_MOD_CTRL | WSAP_VTCORE_MOD_CAPS);
    expect("\001");

    // Ctrl on a non-Latin layout uses the US-layout key of the same physical key.
    K(.codepoint = 0x0441, .base = 'c', .text = 0x0441, .mods = WSAP_VTCORE_MOD_CTRL);
    expect("\003");
    K(.codepoint = 0x0441, .shifted = 0x0421, .base = 'c',
      .mods = WSAP_VTCORE_MOD_CTRL | WSAP_VTCORE_MOD_SHIFT);
    expect("\003");
    K(.codepoint = 0x03C8, .base = 'c', .mods = WSAP_VTCORE_MOD_CTRL); expect("\003");
    K(.codepoint = 0x05D1, .base = 'c', .mods = WSAP_VTCORE_MOD_CTRL); expect("\003");
    K(.codepoint = 0x0445, .base = '[', .mods = WSAP_VTCORE_MOD_CTRL); expect("\033");
    K(.codepoint = 0x0445, .base = '[', .mods = WSAP_VTCORE_MOD_CTRL | WSAP_VTCORE_MOD_ALT);
    expect("\033\033");
    K(.codepoint = 0x0441, .base = 'c', .mods = WSAP_VTCORE_MOD_CTRL | WSAP_VTCORE_MOD_ALT);
    expect("\033\003");
    typed(0x0441, 0); expect("\xd1\x81");
    K(.codepoint = 0x0441, .text = 0x0441, .mods = WSAP_VTCORE_MOD_CTRL); expect("\xd1\x81");

    mode(0);
    K(.codepoint = '8', .text_utf8 = "[", .text_len = 1, .text_deferred = true);
    expect("");
    mode(WSAP_VTCORE_KEYBOARD_DISAMBIGUATE);
    K(.codepoint = '8', .text_utf8 = "[", .text_len = 1, .text_deferred = true);
    expect("");
    mode(WSAP_VTCORE_KEYBOARD_ALL_KEYS | WSAP_VTCORE_KEYBOARD_ASSOCIATED_TEXT);
    K(.codepoint = '8', .text_utf8 = "[", .text_len = 1, .text_deferred = true);
    expect("\033[56;1;91u");
    K(.codepoint = 'a', .text_utf8 = "ä😀", .text_len = strlen("ä😀"), .text_deferred = true);
    expect("\033[97;1;97:776:128512u");
    K(.text_utf8 = "漢字", .text_len = strlen("漢字"));
    expect("\033[0;1;28450:23383u");
    mode(0);
    K(.text_utf8 = "漢字", .text_len = strlen("漢字"));
    expect("漢字");

    mode(0);
    MOUSE(2, 1, .kind = WSAP_VTCORE_MOUSE_PRESS);
    assert(out_len == 0 && !consumed);

    m.mouse = WSAP_VTCORE_MOUSE_NORMAL;
    MOUSE(2, 1, .kind = WSAP_VTCORE_MOUSE_PRESS); expect("\033[M\040\043\042");
    MOUSE(2, 1, .kind = WSAP_VTCORE_MOUSE_PRESS, .mods = WSAP_VTCORE_MOD_CTRL); expect("\033[M\060\043\042");
    MOUSE(2, 1, .kind = WSAP_VTCORE_MOUSE_RELEASE); expect("\033[M\043\043\042");
    MOUSE(2, 1, .kind = WSAP_VTCORE_MOUSE_MOTION); expect("");

    MOUSE(2, 1, .mods = WSAP_VTCORE_MOD_SHIFT);
    assert(out_len == 0 && !consumed);

    MOUSE(200, 99, .kind = WSAP_VTCORE_MOUSE_PRESS);
    assert(out_len == 0 && consumed);

    m.mouse_encoding = WSAP_VTCORE_MOUSE_ENC_SGR;
    MOUSE(2, 1, .kind = WSAP_VTCORE_MOUSE_PRESS); expect("\033[<0;3;2M");
    MOUSE(2, 1, .kind = WSAP_VTCORE_MOUSE_RELEASE); expect("\033[<0;3;2m");
    MOUSE(2, 1, .mods = WSAP_VTCORE_MOD_CTRL); expect("\033[<16;3;2M");
    MOUSE(2, 1, .button = WSAP_VTCORE_MOUSE_WHEEL_UP); expect("\033[<64;3;2M");
    m.mouse_encoding = WSAP_VTCORE_MOUSE_ENC_SGR_PIXELS;
    MOUSE(2, 1, .pixel = { .x = 25, .y = 17 }); expect("\033[<0;26;18M");
    m.mouse_encoding = WSAP_VTCORE_MOUSE_ENC_URXVT;
    MOUSE(2, 1, .kind = WSAP_VTCORE_MOUSE_PRESS); expect("\033[32;3;2M");
    m.mouse_encoding = WSAP_VTCORE_MOUSE_ENC_X10;

    m.mouse = WSAP_VTCORE_MOUSE_BUTTON;
    MOUSE(2, 1, .kind = WSAP_VTCORE_MOUSE_MOTION, .button = WSAP_VTCORE_MOUSE_BUTTON_NONE); expect("");
    MOUSE(2, 1, .kind = WSAP_VTCORE_MOUSE_MOTION, .button = WSAP_VTCORE_MOUSE_BUTTON_PRIMARY);
    expect("\033[M\100\043\042");
    m.mouse_encoding = WSAP_VTCORE_MOUSE_ENC_SGR;
    MOUSE(2, 1, .kind = WSAP_VTCORE_MOUSE_MOTION, .button = WSAP_VTCORE_MOUSE_BUTTON_NONE); expect("");
    MOUSE(2, 1, .kind = WSAP_VTCORE_MOUSE_MOTION, .button = WSAP_VTCORE_MOUSE_BUTTON_PRIMARY, .mods = WSAP_VTCORE_MOD_CTRL);
    expect("\033[<48;3;2M");
    m.mouse = WSAP_VTCORE_MOUSE_ANY;
    MOUSE(2, 1, .kind = WSAP_VTCORE_MOUSE_MOTION, .button = WSAP_VTCORE_MOUSE_BUTTON_NONE); expect("\033[<35;3;2M");
    m.mouse_encoding = WSAP_VTCORE_MOUSE_ENC_X10;
    MOUSE(2, 1, .button = WSAP_VTCORE_MOUSE_WHEEL_UP); expect("\033[M\140\043\042");

    m.mouse = WSAP_VTCORE_MOUSE_X10;
    MOUSE(2, 1, .kind = WSAP_VTCORE_MOUSE_PRESS); expect("\033[M\040\043\042");
    MOUSE(2, 1, .kind = WSAP_VTCORE_MOUSE_PRESS, .mods = WSAP_VTCORE_MOD_CTRL | WSAP_VTCORE_MOD_ALT);
    expect("\033[M\040\043\042");
    MOUSE(2, 1, .kind = WSAP_VTCORE_MOUSE_RELEASE); expect("");
    MOUSE(2, 1, .kind = WSAP_VTCORE_MOUSE_SCROLL, .button = WSAP_VTCORE_MOUSE_WHEEL_UP); expect("");

    /* Alternate scroll (mode 1007): on the alternate screen without mouse
     * reports, the wheel sends one cursor key for each line. */
    mode(0);
    m.alternate = m.alternate_scroll = true;
    MOUSE(2, 1, .kind = WSAP_VTCORE_MOUSE_SCROLL, .button = WSAP_VTCORE_MOUSE_WHEEL_UP, .scroll_lines = 3);
    expect("\033[A\033[A\033[A");
    MOUSE(2, 1, .kind = WSAP_VTCORE_MOUSE_SCROLL, .button = WSAP_VTCORE_MOUSE_WHEEL_DOWN, .scroll_lines = -2);
    expect("\033[B\033[B");
    m.app_cursor = true;
    MOUSE(200, 99, .button = WSAP_VTCORE_MOUSE_WHEEL_DOWN, .mods = WSAP_VTCORE_MOD_SHIFT);
    expect("\033OB");
    MOUSE(2, 1, .kind = WSAP_VTCORE_MOUSE_RELEASE, .button = WSAP_VTCORE_MOUSE_WHEEL_UP);
    assert(out_len == 0 && !consumed);
    MOUSE(2, 1, .kind = WSAP_VTCORE_MOUSE_SCROLL, .button = WSAP_VTCORE_MOUSE_WHEEL_LEFT);
    assert(out_len == 0 && !consumed);
    {
        struct wsap_vtcore_mouse_event wheel = {
            .kind = WSAP_VTCORE_MOUSE_SCROLL, .button = WSAP_VTCORE_MOUSE_WHEEL_UP, .scroll_lines = 100,
        };
        struct wsap_vtcore_input_result r = wsap_vtcore_input_encode_mouse(&wheel, &m, out, sizeof(out));
        assert(r.status == WSAP_VTCORE_INPUT_BUFFER_FULL && r.len == 0);
    }
    /* The main screen, mode 1007 reset, and mouse reports keep the wheel. */
    m.alternate = false;
    MOUSE(2, 1, .button = WSAP_VTCORE_MOUSE_WHEEL_UP);
    assert(out_len == 0 && !consumed);
    m.alternate = true;
    m.alternate_scroll = false;
    MOUSE(2, 1, .button = WSAP_VTCORE_MOUSE_WHEEL_UP);
    assert(out_len == 0 && !consumed);
    m.alternate_scroll = true;
    m.mouse = WSAP_VTCORE_MOUSE_NORMAL;
    MOUSE(2, 1, .button = WSAP_VTCORE_MOUSE_WHEEL_UP); expect("\033[M\140\043\042");
    {
        struct wsap_vtcore *t = wsap_vtcore_new(NULL);
        assert(t && !wsap_vtcore_modes(t).alternate_scroll);
        wsap_vtcore_feed(t, "\033[?1049h\033[?1007h", 16, 0);
        struct wsap_vtcore_modes modes = wsap_vtcore_modes(t);
        assert(modes.alternate && modes.alternate_scroll);
        wsap_vtcore_free(t);
    }

    {
        struct wsap_vtcore_keyboard_state s2 = {0};
        struct wsap_vtcore_modes m2 = { .keyboard = 1 | 2 | 8, .grid = { .x = 80, .y = 24 } };
        char b2[64];

        struct wsap_vtcore_key_event sh = {
            .key = WSAP_VTCORE_KEY_LSHIFT, .action = WSAP_VTCORE_KEY_PRESS,
            .mods = WSAP_VTCORE_MOD_SHIFT,
        };
        wsap_vtcore_keyboard_update(&s2, &sh);
        struct wsap_vtcore_key_event rsh = {
            .key = WSAP_VTCORE_KEY_RSHIFT, .action = WSAP_VTCORE_KEY_PRESS,
            .mods = WSAP_VTCORE_MOD_SHIFT,
        };
        wsap_vtcore_keyboard_update(&s2, &rsh);

        struct wsap_vtcore_key_event rel = {
            .key = WSAP_VTCORE_KEY_LSHIFT, .action = WSAP_VTCORE_KEY_RELEASE,
            .mods = WSAP_VTCORE_MOD_SHIFT,
        };
        wsap_vtcore_keyboard_update(&s2, &rel);
        struct wsap_vtcore_input_result r =
            wsap_vtcore_input_encode_key(&s2, &rel, &m2, b2, sizeof(b2));
        assert(r.status == WSAP_VTCORE_INPUT_BYTES);
        assert(!memcmp(b2, "\033[57441;2:3u", r.len));

        struct wsap_vtcore_key_event rrel = {
            .key = WSAP_VTCORE_KEY_RSHIFT, .action = WSAP_VTCORE_KEY_RELEASE,
            .mods = WSAP_VTCORE_MOD_SHIFT,
        };
        wsap_vtcore_keyboard_update(&s2, &rrel);
        r = wsap_vtcore_input_encode_key(&s2, &rrel, &m2, b2, sizeof(b2));
        assert(!memcmp(b2, "\033[57447;1:3u", r.len));
    }

    {
        char tiny[4];
        struct wsap_vtcore_input_result r = wsap_vtcore_input_encode_key(
            &st,
            &(struct wsap_vtcore_key_event){
                .key = WSAP_VTCORE_KEY_DELETE, .action = WSAP_VTCORE_KEY_PRESS,
                .mods = WSAP_VTCORE_MOD_CTRL | WSAP_VTCORE_MOD_ALT | WSAP_VTCORE_MOD_SHIFT,
            },
            &(struct wsap_vtcore_modes){ .grid = { .x = 80, .y = 24 } },
            tiny, sizeof(tiny));
        assert(r.status == WSAP_VTCORE_INPUT_BUFFER_FULL && r.len == 0);
    }

    {
        struct wsap_vtcore_keyboard_state s5 = {0};
        struct wsap_vtcore_key_event bad = {
            .key = UINT16_MAX, .action = WSAP_VTCORE_KEY_PRESS,
        };
        wsap_vtcore_keyboard_update(&s5, &bad);
        assert(!wsap_vtcore_keyboard_key_down(&s5, WSAP_VTCORE_KEY_LSHIFT));
        struct wsap_vtcore_input_result r =
            wsap_vtcore_input_encode_key(&s5, &bad, &m, out, sizeof(out));
        assert(r.status == WSAP_VTCORE_INPUT_UNHANDLED && r.len == 0);

        struct wsap_vtcore_key_event bad_kp = {
            .key = WSAP_VTCORE_KEY_KP_1, .keypad = UINT16_MAX,
            .action = WSAP_VTCORE_KEY_PRESS,
        };
        m.app_keypad = true;
        r = wsap_vtcore_input_encode_key(&s5, &bad_kp, &m, out, sizeof(out));
        assert(r.len == 0);
        m.app_keypad = false;
    }

    {
        struct wsap_vtcore_key_event deferred = {
            .action = WSAP_VTCORE_KEY_PRESS, .codepoint = 'a', .text = 'a',
            .text_deferred = true,
        };
        struct wsap_vtcore_input_result r = wsap_vtcore_input_encode_key(
            &st, &deferred, &(struct wsap_vtcore_modes){0}, out, sizeof(out));
        assert(r.status == WSAP_VTCORE_INPUT_UNHANDLED && r.len == 0);
        struct wsap_vtcore_modes kitty = { .keyboard = WSAP_VTCORE_KEYBOARD_ALL_KEYS };
        r = wsap_vtcore_input_encode_key(&st, &deferred, &kitty, out, sizeof(out));
        assert(r.status == WSAP_VTCORE_INPUT_BYTES && r.len == strlen("\033[97u"));
        assert(!memcmp(out, "\033[97u", r.len));
        deferred.action = WSAP_VTCORE_KEY_RELEASE;
        r = wsap_vtcore_input_encode_key(&st, &deferred, &kitty, out, sizeof(out));
        assert(r.status == WSAP_VTCORE_INPUT_CONSUMED && r.len == 0);
    }
    m.mouse = WSAP_VTCORE_MOUSE_ANY;
    m.mouse_encoding = WSAP_VTCORE_MOUSE_ENC_SGR;
    MOUSE(2, 1, .button = WSAP_VTCORE_MOUSE_BUTTON_EXTRA_1); expect("\033[<128;3;2M");
    MOUSE(2, 1, .button = WSAP_VTCORE_MOUSE_BUTTON_EXTRA_2); expect("\033[<129;3;2M");
    MOUSE(2, 1, .button = WSAP_VTCORE_MOUSE_BUTTON_EXTRA_3); expect("\033[<130;3;2M");
    MOUSE(2, 1, .button = WSAP_VTCORE_MOUSE_BUTTON_EXTRA_4); expect("\033[<131;3;2M");
    MOUSE(2, 1, .button = WSAP_VTCORE_MOUSE_WHEEL_LEFT); expect("\033[<66;3;2M");
    MOUSE(2, 1, .button = WSAP_VTCORE_MOUSE_WHEEL_RIGHT); expect("\033[<67;3;2M");

    MOUSE(2, 1, .button = WSAP_VTCORE_MOUSE_BUTTON_PRIMARY, .mods = WSAP_VTCORE_MOD_ALT); expect("\033[<8;3;2M");
    MOUSE(2, 1, .button = WSAP_VTCORE_MOUSE_BUTTON_EXTRA_1, .mods = WSAP_VTCORE_MOD_ALT); expect("\033[<136;3;2M");
    MOUSE(2, 1, .button = WSAP_VTCORE_MOUSE_BUTTON_MIDDLE, .mods = WSAP_VTCORE_MOD_ALT); expect("\033[<9;3;2M");
    MOUSE(2, 1, .button = WSAP_VTCORE_MOUSE_BUTTON_EXTRA_2, .mods = WSAP_VTCORE_MOD_ALT); expect("\033[<137;3;2M");
    MOUSE(2, 1, .kind = WSAP_VTCORE_MOUSE_RELEASE, .button = WSAP_VTCORE_MOUSE_BUTTON_EXTRA_1); expect("\033[<128;3;2m");

    {
        static const char text[] = "ls\r\n\033[31m\u202erm\x7f\t\xe4\xb8\xad";
        static const char want[] = "\033[200~ls\r[31mrm\t\xe4\xb8\xad\033[201~";
        char buf[sizeof(text) - 1 + WSAP_VTCORE_PASTE_EXTRA];
        struct wsap_vtcore_modes bracketed = { .bracketed_paste = true };
        struct wsap_vtcore_input_result r =
            wsap_vtcore_input_encode_paste(&bracketed, text, sizeof(text) - 1, buf, sizeof(buf));
        assert(r.status == WSAP_VTCORE_INPUT_BYTES && r.len == sizeof(want) - 1);
        assert(!memcmp(buf, want, r.len));

        r = wsap_vtcore_input_encode_paste(&bracketed, text, sizeof(text) - 1, buf, r.len - 1);
        assert(r.status == WSAP_VTCORE_INPUT_BUFFER_FULL && r.len == 0);

        r = wsap_vtcore_input_encode_paste(&bracketed, "\033\a\u2066", 5, buf, sizeof(buf));
        assert(r.status == WSAP_VTCORE_INPUT_CONSUMED && r.len == 0);

        struct wsap_vtcore_modes plain = {0};
        r = wsap_vtcore_input_encode_paste(&plain, "a\nb", 3, buf, 3);
        assert(r.status == WSAP_VTCORE_INPUT_BYTES && r.len == 3 && !memcmp(buf, "a\rb", 3));
    }
    {
        mode(WSAP_VTCORE_KEYBOARD_ALL_KEYS | WSAP_VTCORE_KEYBOARD_EVENT_TYPES);
        K(.key = WSAP_VTCORE_KEY_NUM_LOCK); expect("\033[57360;129u");
        K(.key = WSAP_VTCORE_KEY_NUM_LOCK, .action = WSAP_VTCORE_KEY_REPEAT,
          .mods = WSAP_VTCORE_MOD_NUM); expect("\033[57360;129:2u");
        K(.key = WSAP_VTCORE_KEY_NUM_LOCK, .action = WSAP_VTCORE_KEY_RELEASE,
          .mods = WSAP_VTCORE_MOD_NUM); expect("\033[57360;129:3u");
        K(.key = WSAP_VTCORE_KEY_NUM_LOCK, .mods = WSAP_VTCORE_MOD_NUM); expect("\033[57360;1u");
        K(.key = WSAP_VTCORE_KEY_SCROLL_LOCK); expect("\033[57359;1u");
    }

    {
        struct wsap_vtcore_key_event key = { .action = WSAP_VTCORE_KEY_PRESS, .text = 0x4e2d };
        struct wsap_vtcore_mouse_event mouse = {
            .kind = WSAP_VTCORE_MOUSE_PRESS, .button = WSAP_VTCORE_MOUSE_BUTTON_PRIMARY,
            .pos = { .x = 190, .y = 95 },
        };
        struct wsap_vtcore_modes modes = {
            .mouse = WSAP_VTCORE_MOUSE_ANY, .mouse_encoding = WSAP_VTCORE_MOUSE_ENC_UTF8,
            .grid = { .x = 256, .y = 128 },
        };
        static const char *const want[] = { "\xe4\xb8\xad", "\033[M \xc3\x9f\xc2\x80" };
        char buf[16];
        for (size_t which = 0; which < 2; which++) {
            size_t len = strlen(want[which]);
            for (size_t cap = 0; cap <= len + 1; cap++) {
                memset(buf, '!', sizeof(buf));
                struct wsap_vtcore_input_result r = which == 0
                    ? wsap_vtcore_input_encode_key(NULL, &key, &modes, buf, cap)
                    : wsap_vtcore_input_encode_mouse(&mouse, &modes, buf, cap);
                assert(buf[cap] == '!');
                if (cap < len) {
                    assert(r.status == WSAP_VTCORE_INPUT_BUFFER_FULL && r.len == 0);
                } else {
                    assert(r.status == WSAP_VTCORE_INPUT_BYTES && r.len == len);
                    assert(!memcmp(buf, want[which], len));
                }
            }
        }
    }
    puts("PASS: terminal key, mouse, and paste encoding");
    return 0;
}
