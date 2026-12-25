#include "wsap_vtcore/wsap_vtcore.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SPEC_ROWS 8

struct spec {
    const char *name, *input;
    size_t input_len;
    int cols, rows;
    const char *line[MAX_SPEC_ROWS];
    int x, y;
    int attr_x, attr_y;
    uint16_t attrs;
    wsap_vtcore_color fg, bg;
    int history;
    const char *reply;
    const char *title;
    bool no_title;
};

#define ROWS3(a, b, c) .line = { a, b, c }
#define AT(x_, y_) .x = x_, .y = y_
#define NO_EXTRA .attr_x = -1, .history = -1
#define CASE(name_, input_, a, b, c, x_, y_) \
    { .name = name_, .input = input_, .cols = 8, .rows = 3, ROWS3(a, b, c), AT(x_, y_), NO_EXTRA }
#define RED (WSAP_VTCORE_COLOR_SLOT | 1)
#define BLUE (WSAP_VTCORE_COLOR_SLOT | 4)

static const struct spec cases[] = {
    CASE("print", "abc", "abc", "", "", 3, 0),
    CASE("delayed wrap", "abcdefghZ", "abcdefgh", "Z", "", 1, 1),
    CASE("carriage return", "abc\rZ", "Zbc", "", "", 1, 0),
    CASE("line feed keeps column", "ab\nZ", "ab", "  Z", "", 3, 1),
    CASE("vertical tab is a line feed", "ab\x0bZ", "ab", "  Z", "", 3, 1),
    CASE("form feed is a line feed", "ab\x0cZ", "ab", "  Z", "", 3, 1),
    CASE("backspace", "abc\bZ", "abZ", "", "", 3, 0),
    CASE("backspace at column 0", "\bZ", "Z", "", "", 1, 0),
    CASE("backspace clears pending wrap", "abcdefgh\bZ", "abcdefZh", "", "", 7, 0),
    CASE("tab", "a\tZ", "a      Z", "", "", 7, 0),
    CASE("tab stops at the last column", "\t\tZ", "       Z", "", "", 7, 0),
    CASE("tab preserves pending wrap", "abcdefgh\tZ", "abcdefgh", "Z", "", 1, 1),
    CASE("CHT preserves pending wrap", "abcdefgh\033[IZ", "abcdefgh", "Z", "", 1, 1),
    { .name = "tab does not erase", .input = "abcdefghijk\r\tZ", .cols = 12, .rows = 2,
      .line = { "abcdefghZjk" }, AT(9, 0), NO_EXTRA },
    CASE("tab clear all", "\033[3g\tZ", "       Z", "", "", 7, 0),
    { .name = "tab clear at cursor", .input = "\033[9G\033[0g\r\tZ", .cols = 12, .rows = 2,
      .line = { "           Z" }, AT(11, 0), NO_EXTRA },
    { .name = "tab set", .input = "\033[4G\033H\r\tZ", .cols = 12, .rows = 2,
      .line = { "   Z" }, AT(4, 0), NO_EXTRA },
    CASE("bell", "a\aZ", "aZ", "", "", 2, 0),
    CASE("delete is ignored", "ab\x7f" "c", "abc", "", "", 3, 0),
    CASE("NUL, CAN, SUB are ignored", "a\x18" "b\x1a" "c", "abc", "", "", 3, 0),
    CASE("scroll", "a\r\nb\r\nc\r\nd", "b", "c", "d", 1, 2),
    CASE("shift out to DEC graphics", "\033)0a\x0eq\x0fq", "a?q", "", "", 3, 0),
    CASE("DEC graphics in G0", "\033(0x\033(Bx", "?x", "", "", 2, 0),

    CASE("UTF-8 truncated before ASCII", "a\xe3\x80z", "a#z", "", "", 3, 0),
    CASE("UTF-8 lone continuation", "a\x80z", "a#z", "", "", 3, 0),
    CASE("UTF-8 surrogate", "\xed\xa0\x80z", "###z", "", "", 4, 0),
    CASE("UTF-8 overlong", "\xc0\xafz", "##z", "", "", 3, 0),
    CASE("UTF-8 bad second byte", "\xf0\x80z", "##z", "", "", 3, 0),
    CASE("UTF-8 ended by a control", "\xc3\rZ", "Z", "", "", 1, 0),
    CASE("UTF-8 ended by ESC", "\xc3\033[CZ", "# Z", "", "", 3, 0),
    CASE("UTF-8 ended by DEL", "\xc3\x7fZ", "#Z", "", "", 2, 0),
    CASE("UTF-8 C1 IND is ignored", "a\xc2\x84" "b", "ab", "", "", 2, 0),
    CASE("UTF-8 C1 NEL is ignored", "ab\xc2\x85Z", "abZ", "", "", 3, 0),
    CASE("UTF-8 C1 HTS is ignored", "ab\xc2\x88\r\tZ", "ab     Z", "", "", 7, 0),
    CASE("UTF-8 C1 RI is ignored", "\033[2;1Ha\xc2\x8d" "b", "", "ab", "", 2, 1),
    CASE("UTF-8 C1 SS2 is ignored", "\033*0\xc2\x8eq", "q", "", "", 1, 0),
    CASE("UTF-8 C1 SS3 is ignored", "\033+0\xc2\x8fq", "q", "", "", 1, 0),
    CASE("UTF-8 C1 DCS is ignored", "a\xc2\x90x\033\\b", "axb", "", "", 3, 0),
    CASE("UTF-8 C1 CSI is ignored", "\xc2\x9b" "3CZ", "3CZ", "", "", 3, 0),
    CASE("UTF-8 C1 ST is ignored", "a\xc2\x9c" "b", "ab", "", "", 2, 0),
    CASE("UTF-8 C1 OSC is ignored", "a\xc2\x9d" "0;t\007b", "a0;tb", "", "", 5, 0),
    CASE("wide glyph", "a中b", "a?_b", "", "", 4, 0),
    CASE("wide glyph wraps with a pad", "abcdefg中", "abcdefg", "?_", "", 2, 1),
    CASE("combining mark at column 0 has no base", "abcdefgh\r\n\xcc\x81Z",
         "abcdefgh", "Z", "", 1, 1),
    CASE("combining mark at right margin", "\033[?69h\033[2;4s\033[1;2Habc\xcc\x81Z",
         " ab?", " Z", "", 2, 1),
    CASE("combining mark at left margin has no base", "\033[?69h\033[3;6s\033[1;1Habcd\033[1;3H\xcc\x81Z",
         "abZd", "", "", 3, 0),
    { .name = "wide glyph on one column", .input = "中", .cols = 1, .rows = 1,
      .line = { "?" }, AT(0, 0), .attr_x = -1, .history = 0 },

    CASE("CUP", "abc\033[2;3HZ", "abc", "  Z", "", 3, 1),
    CASE("CUP clamps", "\033[9;9HZ", "", "", "       Z", 7, 2),
    CASE("CUU", "\033[3;4H\033[2AZ", "   Z", "", "", 4, 0),
    CASE("CUD", "\033[1;4H\033[2BZ", "", "", "   Z", 4, 2),
    CASE("CUF", "\033[3CZ", "   Z", "", "", 4, 0),
    CASE("CUB", "abc\033[2DZ", "aZc", "", "", 2, 0),
    CASE("CNL", "\033[2EZ", "", "", "Z", 1, 2),
    CASE("CPL", "\033[3;4H\033[2FZ", "Z", "", "", 1, 0),
    CASE("CHA", "abc\033[2GZ", "aZc", "", "", 2, 0),
    CASE("HPA", "abc\033[2`Z", "aZc", "", "", 2, 0),
    CASE("HPR", "a\033[2aZ", "a  Z", "", "", 4, 0),
    CASE("VPA", "a\033[3dZ", "a", "", " Z", 2, 2),
    CASE("VPR", "a\033[2eZ", "a", "", " Z", 2, 2),
    CASE("CUU stops at the top margin", "\033[2;3r\033[3;1H\033[5AZ", "", "Z", "", 1, 1),
    CASE("CUD stops at the bottom margin", "\033[1;2r\033[5BZ", "", "Z", "", 1, 1),
    { .name = "CUU from below the region", .input = "\033[2;3r\033[4;1H\033[9AZ",
      .cols = 8, .rows = 4, .line = { "", "Z", "", "" }, AT(1, 1), NO_EXTRA },
    { .name = "CUD from above the region", .input = "\033[2;3r\033[1;1H\033[9BZ",
      .cols = 8, .rows = 4, .line = { "", "", "Z", "" }, AT(1, 2), NO_EXTRA },

    CASE("EL 0", "abcdef\033[1;3H\033[K", "ab", "", "", 2, 0),
    CASE("EL 1", "abcdef\033[1;3H\033[1K", "   def", "", "", 2, 0),
    CASE("EL 2", "abcdef\033[2K", "", "", "", 6, 0),
    CASE("ED 0", "abcd\r\nefgh\033[1;3H\033[J", "ab", "", "", 2, 0),
    CASE("ED 1", "abcd\r\nefgh\033[2;3H\033[1J", "", "   h", "", 2, 1),
    CASE("ECH", "abcdef\033[1;3H\033[2X", "ab  ef", "", "", 2, 0),
    CASE("ECH erases a whole wide glyph", "a中b\033[1;3H\033[X", "a  b", "", "", 2, 0),
    CASE("DCH", "abcdef\033[1;3H\033[2P", "abef", "", "", 2, 0),
    CASE("ICH", "abcdef\033[1;3H\033[2@", "ab  cdef", "", "", 2, 0),
    CASE("REP", "a\033[3b", "aaaa", "", "", 4, 0),
    CASE("insert mode", "abcd\r\033[4hZ", "Zabcd", "", "", 1, 0),
    CASE("insert mode at the row end", "abc\033[4hZ", "abcZ", "", "", 4, 0),
    CASE("IL", "a\r\nb\r\nc\033[2;3H\033[L", "a", "", "b", 0, 1),
    CASE("DL", "a\r\nb\r\nc\033[2;3H\033[M", "a", "c", "", 0, 1),
    CASE("SU", "a\r\nb\r\nc\033[S", "b", "c", "", 1, 2),
    CASE("SD", "a\r\nb\r\nc\033[T", "", "a", "b", 1, 2),
    CASE("CHT", "\033[1IZ", "       Z", "", "", 7, 0),
    CASE("CBT", "\033[2;3H\033[1ZZ", "", "Z", "", 1, 1),
    { .name = "ED 2 keeps text in history", .input = "x\r\nabc\r\033[3P\033[2J",
      .cols = 8, .rows = 3, ROWS3("", "", ""), AT(0, 1), .attr_x = -1, .history = 1 },
    { .name = "ED 2 after ECH reads cells", .input = "x\r\nabc\r\033[3X\033[2J",
      .cols = 8, .rows = 3, ROWS3("", "", ""), AT(0, 1), .attr_x = -1, .history = 1 },
    { .name = "ED 3", .input = "a\r\nb\r\nc\r\nd\033[3J", .cols = 8, .rows = 3,
      ROWS3("b", "c", "d"), AT(1, 2), .attr_x = -1, .history = 0 },

    CASE("IND", "a\033D Z", "a", "  Z", "", 3, 1),
    CASE("NEL", "abc\033EZ", "abc", "Z", "", 1, 1),
    CASE("RI", "\033[2;1HZ\033M", "", "Z", "", 1, 0),
    CASE("RI scrolls at the top", "a\033MZ", " Z", "a", "", 2, 0),
    CASE("save restore", "a\0337bc\0338Z", "aZc", "", "", 2, 0),
    CASE("restore without save goes home", "abc\0338Z", "Zbc", "", "", 1, 0),
    CASE("restore keeps the pending wrap", "abcdefgh\0337\r\0338Z", "abcdefgh", "Z", "", 1, 1),
    CASE("restore restores origin mode", "\033[2;3r\033[?6h\0337\033[?6l\0338\033[HZ",
         "", "Z", "", 1, 1),
    CASE("restore restores the character set", "\033(0\0337\033(B\0338x", "?", "", "", 1, 0),
    CASE("soft reset clears the saved cursor", "\033[2;3H\033(0\0337\033[!p\0338x", "x", "", "", 1, 0),
    CASE("reset", "abc\033cZ", "Z", "", "", 1, 0),
    { .name = "RIS clears scrollback", .input = "a\r\nb\r\nc\r\nd\033c", .cols = 8, .rows = 3,
      ROWS3("", "", ""), AT(0, 0), .attr_x = -1, .history = 0 },
    CASE("screen alignment", "\033#8", "EEEEEEEE", "EEEEEEEE", "EEEEEEEE", 0, 0),
    { .name = "alignment resets both margins",
      .input = "\033[?69h\033[3;6s\033[2;3r\033[?6h\033#8\033[6n\033P$qr\033\\\033P$qs\033\\",
      .cols = 8, .rows = 3, ROWS3("EEEEEEEE", "EEEEEEEE", "EEEEEEEE"), AT(0, 0), NO_EXTRA,
      .reply = "\033[1;1R\033P1$r1;3r\033\\\033P1$r1;8s\033\\" },

    CASE("autowrap off", "\033[?7labcdefghi", "abcdefgi", "", "", 7, 0),
    CASE("alternate", "abc\033[?1049hZ", "   Z", "", "", 4, 0),
    CASE("alternate restores", "abc\033[?1049hZ\033[?1049lQ", "abcQ", "", "", 4, 0),
    CASE("47 retains alternate text", "\033[?47hALT\033[?47l\033[?47h", "ALT", "", "", 3, 0),
    CASE("1047 keeps text on entry", "\033[?47hALT\033[?47l\033[?1047h", "ALT", "", "", 3, 0),
    CASE("1047 clears on exit", "\033[?1047hALT\033[?1047l\033[?47h", "", "", "", 3, 0),
    CASE("1049 clears on entry", "\033[?47hALT\033[?47l\033[?1049h", "", "", "", 3, 0),
    CASE("reset clears the inactive screen", "\033[?47hALT\033[?47l\033c\033[?47h", "", "", "", 0, 0),
    CASE("47 entry keeps cursor position", "abc\r\nabc\033[?47h", "", "", "", 3, 1),
    CASE("1047 exit keeps cursor position", "\033[?1047hop\033[?1047l", "", "", "", 2, 0),
    { .name = "1049 preserves scroll margins",
      .input = "\033[2;3r\033[?1049h\033[?1049l\033P$qr\033\\", .cols = 8, .rows = 3,
      ROWS3("", "", ""), AT(0, 0), NO_EXTRA, .reply = "\033P1$r2;3r\033\\" },
    CASE("normal and alternate screens keep separate DECSC slots",
         "\033[2;3H\0337\033[?47h\033[3;5H\0337\033[?47l\0338", "", "", "", 2, 1),
    CASE("origin", "\033[2;3r\033[?6h\033[HZ", "", "Z", "", 1, 1),
    CASE("margin", "\033[2;3r\033[3;1Ha\033D", "", "a", "", 1, 2),
    CASE("line feed mode", "ab\033[20h\nZ", "ab", "Z", "", 1, 1),

    CASE("C0 inside CSI", "\033[2\n;3HZ", "", "  Z", "", 3, 1),
    CASE("CAN cancels CSI", "\033[31\x18Z", "Z", "", "", 1, 0),
    CASE("high byte cancels CSI", "\033[3\xffZ", "#Z", "", "", 2, 0),
    CASE("DEL inside CSI is ignored", "\033[\1772CZ", "  Z", "", "", 3, 0),
    CASE("OSC is swallowed", "a\033]0;title\007b", "ab", "", "", 2, 0),
    { .name = "OSC ignores embedded C0 tab", .input = "a\033]2;one\ttwo\007b",
      .cols = 8, .rows = 3, ROWS3("ab", "", ""), AT(2, 0), NO_EXTRA, .title = "onetwo" },
    { .name = "OSC CAN cancels string", .input = "a\033]2;one\x18two\007b",
      .cols = 8, .rows = 3, ROWS3("atwob", "", ""), AT(5, 0), NO_EXTRA, .no_title = true },
    { .name = "OSC SUB cancels string", .input = "a\033]2;one\x1a" "two\007b",
      .cols = 8, .rows = 3, ROWS3("atwob", "", ""), AT(5, 0), NO_EXTRA, .no_title = true },
    CASE("Linux console OSC R", "a\033]Rb", "ab", "", "", 2, 0),
    CASE("Linux console OSC P", "a\033]P1ff0000b", "ab", "", "", 2, 0),
    CASE("Linux console OSC P short BEL", "a\033]P1ff\007b", "ab", "", "", 2, 0),
    CASE("RIS followed by Linux console OSC R", "\033c\033]R\r\ntext", "", "text", "", 4, 1),
    CASE("ESC SP F ignored", "a\033 Fb", "ab", "", "", 2, 0),
    CASE("ESC $ B ignored", "a\033$Bb", "ab", "", "", 2, 0),
    CASE("ESC % x ignored", "a\033%xb", "ab", "", "", 2, 0),
    { .name = "ESC NUL before CSI", .input = "abc\033\000[2Dx", .input_len = 9,
      .cols = 8, .rows = 3, ROWS3("axc", "", ""), AT(2, 0), NO_EXTRA },
    CASE("ESC ( BS 0 designates line drawing", "abc\033(\0100q", "ab?", "", "", 3, 0),
    CASE("DCS is swallowed", "a\033Pxyz\033\\b", "ab", "", "", 2, 0),
    CASE("APC is swallowed", "a\033_x\033\\b", "ab", "", "", 2, 0),

    {
        .name = "SGR", .input = "\033[1;3;4;9;53;38;5;123;48;2;1;2;3mX",
        .cols = 8, .rows = 3, ROWS3("X", "", ""), AT(1, 0),
        .attr_x = 0, .attr_y = 0,
        .attrs = WSAP_VTCORE_ATTR_BOLD | WSAP_VTCORE_ATTR_ITALIC | WSAP_VTCORE_ATTR_STRIKE |
                 WSAP_VTCORE_ATTR_OVERLINE | WSAP_VTCORE_ATTR_UNDERLINE,
        .fg = WSAP_VTCORE_COLOR_SLOT | 123, .bg = 0xff010203u, .history = -1,
    },
    {
        .name = "SGR colon RGB with a color space", .input = "\033[38:2::1:2:3mX",
        .cols = 8, .rows = 3, ROWS3("X", "", ""), AT(1, 0),
        .attr_x = 0, .attr_y = 0, .fg = 0xff010203u, .bg = WSAP_VTCORE_COLOR_BG, .history = -1,
    },
    {
        .name = "SGR colon form is not two semicolon colors",
        .input = "\033[48:2::::38;2;;;mX",
        .cols = 8, .rows = 3, ROWS3("X", "", ""), AT(1, 0),
        .attr_x = 0, .attr_y = 0, .fg = WSAP_VTCORE_COLOR_FG, .bg = WSAP_VTCORE_COLOR_BG, .history = -1,
    },
    {
        .name = "restore restores the pen", .input = "\033[31m\0337\033[m\0338X",
        .cols = 8, .rows = 3, ROWS3("X", "", ""), AT(1, 0),
        .attr_x = 0, .attr_y = 0, .fg = RED, .bg = WSAP_VTCORE_COLOR_BG, .history = -1,
    },
    {
        .name = "SCORC restores the pen", .input = "\033[1m\033[s\033[m\033[uX",
        .cols = 8, .rows = 3, ROWS3("X", "", ""), AT(1, 0),
        .attr_x = 0, .attr_y = 0, .attrs = WSAP_VTCORE_ATTR_BOLD,
        .fg = WSAP_VTCORE_COLOR_FG, .bg = WSAP_VTCORE_COLOR_BG, .history = -1,
    },
    {
        .name = "restore without save resets the pen", .input = "\033[31m\0338X",
        .cols = 8, .rows = 3, ROWS3("X", "", ""), AT(1, 0),
        .attr_x = 0, .attr_y = 0, .fg = WSAP_VTCORE_COLOR_FG, .bg = WSAP_VTCORE_COLOR_BG, .history = -1,
    },
    {
        .name = "DECCARA on half a wide glyph", .input = "a中b\033[1;3;1;3;1$r",
        .cols = 8, .rows = 3, ROWS3("a?_b", "", ""), AT(4, 0),
        .attr_x = 1, .attr_y = 0, .attrs = WSAP_VTCORE_ATTR_BOLD,
        .fg = WSAP_VTCORE_COLOR_FG, .bg = WSAP_VTCORE_COLOR_BG, .history = -1,
    },
    {
        .name = "DECCARA rows start at the top margin in origin mode",
        .input = "\033[2;3r\033[?6hab\033[1;1;1;2;1$r",
        .cols = 8, .rows = 3, ROWS3("", "ab", ""), AT(2, 1),
        .attr_x = 0, .attr_y = 1, .attrs = WSAP_VTCORE_ATTR_BOLD,
        .fg = WSAP_VTCORE_COLOR_FG, .bg = WSAP_VTCORE_COLOR_BG, .history = -1,
    },

    CASE("DECFRA", "\033[88;1;2;2;4$x", " XXX", " XXX", "", 0, 0),
    CASE("DECFRA clips to the screen", "\033[90;2;7;9;99$x", "", "      ZZ", "      ZZ", 0, 0),
    CASE("DECFRA default area", "ab\033[46$x", "........", "........", "........", 2, 0),
    CASE("DECFRA ignores a control character", "ab\033[10;1;1;3;8$x", "ab", "", "", 2, 0),
    CASE("DECFRA ignores an empty area", "\033[65;2;1;1;1$x\033[65;1;3;1;2$x", "", "", "", 0, 0),
    CASE("DECFRA in origin mode", "\033[2;3r\033[?6h\033[65;1;2;1;3$x", "", " AA", "", 0, 1),
    CASE("DECFRA clips to the margins in origin mode", "\033[1;2r\033[?6h\033[65;1;1;9;2$x",
         "AA", "AA", "", 0, 0),
    CASE("DECFRA splits the lead of a wide glyph", "a中b\033[66;1;2;1;2$x", "aB b", "", "", 4, 0),
    CASE("DECFRA splits the trail of a wide glyph", "a中b\033[66;1;3;1;3$x", "a Bb", "", "", 4, 0),
    {
        .name = "DECFRA uses the pen", .input = "\033[1;31m\033[88;1;1;1;1$x",
        .cols = 8, .rows = 3, ROWS3("X", "", ""), AT(0, 0),
        .attr_x = 0, .attr_y = 0, .attrs = WSAP_VTCORE_ATTR_BOLD,
        .fg = RED, .bg = WSAP_VTCORE_COLOR_BG, .history = -1,
    },
    {
        .name = "DECFRA uses reverse video of the pen", .input = "\033[7;31m\033[88;1;1;1;1$x",
        .cols = 8, .rows = 3, ROWS3("X", "", ""), AT(0, 0),
        .attr_x = 0, .attr_y = 0, .fg = WSAP_VTCORE_COLOR_BG, .bg = RED, .history = -1,
    },

    CASE("DECERA", "abcde\r\nfghij\033[1;2;2;3$z", "a  de", "f  ij", "", 5, 1),
    CASE("DECERA default area", "abc\r\ndef\033[$z", "", "", "", 3, 1),
    CASE("DECERA erases both halves of a cut wide glyph", "a中b\033[1;2;1;2$z", "a  b", "", "", 4, 0),
    CASE("DECERA in origin mode", "a\r\nb\r\nc\033[2;3r\033[?6h\033[1;1;1;1$z", "a", "", "c", 0, 1),
    {
        .name = "DECERA uses the pen background", .input = "abc\033[41m\033[1;2;1;2$z",
        .cols = 8, .rows = 3, ROWS3("a c", "", ""), AT(3, 0),
        .attr_x = 1, .attr_y = 0, .fg = WSAP_VTCORE_COLOR_FG, .bg = RED, .history = -1,
    },

    CASE("DECCRA", "AB\r\nCD\033[1;1;2;2;1;1;5;1$v", "AB  AB", "CD  CD", "", 2, 1),
    CASE("DECCRA to the right over its source", "abcdef\033[1;1;1;4;1;1;3;1$v", "ababcd", "", "", 6, 0),
    CASE("DECCRA to the left over its source", "abcdef\033[1;3;1;6;1;1;1;1$v", "cdefef", "", "", 6, 0),
    CASE("DECCRA down over its source", "a\r\nb\r\nc\033[1;1;2;1;1;2;1;1$v", "a", "a", "b", 1, 2),
    CASE("DECCRA up over its source", "a\r\nb\r\nc\033[2;1;3;1;1;1;1;1$v", "b", "c", "c", 1, 2),
    CASE("DECCRA clips at the screen edge", "abcd\033[1;1;1;4;1;1;7;1$v", "abcd  ab", "", "", 4, 0),
    CASE("DECCRA copies blank cells", "abcdef\033[2;1;2;3;1;1;2;1$v", "a   ef", "", "", 6, 0),
    CASE("DECCRA drops half of a cut wide glyph", "中b\033[1;2;1;3;1;2;1;1$v",
         "?_b", " b", "", 3, 0),
    CASE("DECCRA in origin mode", "\033[2;3r\033[?6hab\033[1;1;1;2;1;2;1;1$v", "", "ab", "ab", 2, 1),

    CASE("DECIC", "abcdef\033[1;3H\033[2'}", "ab  cdef", "", "", 2, 0),
    CASE("DECDC", "abcdef\033[1;3H\033[2'~", "abef", "", "", 2, 0),
    CASE("DECIC moves the scroll region only", "ab\r\ncd\r\nef\033[2;3r\033[2;2H\033['}",
         "ab", "c d", "e f", 1, 1),
    CASE("DECIC outside the scroll region", "ab\r\ncd\r\nef\033[2;3r\033[1;2H\033['}",
         "ab", "cd", "ef", 1, 0),
    CASE("DECDC inside the left and right margins", "abcdefgh\033[?69h\033[2;5s\033[1;3H\033['~",
         "abde fgh", "", "", 2, 0),
    CASE("DECIC outside the left and right margins", "abcdefgh\033[?69h\033[2;5s\033[1;7H\033['}",
         "abcdefgh", "", "", 6, 0),

    CASE("SL", "abcdef\033[2 @", "cdef", "", "", 6, 0),
    CASE("SR", "abcdef\033[2 A", "  abcdef", "", "", 6, 0),
    CASE("SL inside the left and right margins", "abcdefgh\033[?69h\033[2;5s\033[ @",
         "acde fgh", "", "", 0, 0),
    CASE("SR moves the scroll region only", "ab\r\ncd\r\nef\033[1;2r\033[ A", " ab", " cd", "ef", 0, 0),
    {
        .name = "SL blanks with the pen background", .input = "abc\033[41m\033[ @",
        .cols = 8, .rows = 3, ROWS3("bc", "", ""), AT(3, 0),
        .attr_x = 7, .attr_y = 0, .fg = WSAP_VTCORE_COLOR_FG, .bg = RED, .history = -1,
    },

    CASE("DECBI moves left", "abc\0336Z", "abZ", "", "", 3, 0),
    CASE("DECBI at the left margin scrolls right", "abc\r\nd\033[H\0336", " abc", " d", "", 0, 0),
    CASE("DECBI at the left margin with margins", "abcdefgh\033[?69h\033[3;6s\033[1;3H\0336",
         "ab cdegh", "", "", 2, 0),
    CASE("DECBI left of the left margin", "abcdefgh\033[?69h\033[3;6s\033[1;2H\0336Z",
         "Zbcdefgh", "", "", 1, 0),
    CASE("DECFI moves right", "ab\r\0339Z", "aZ", "", "", 2, 0),
    CASE("DECFI at the right margin scrolls left", "abcdefgh\0339Z", "bcdefgh", "Z", "", 1, 1),
    CASE("SU preserves pending wrap", "\r\nabcdefgh\033[SZ", "abcdefgh", "", "Z", 1, 2),
    CASE("SD preserves pending wrap", "abcdefgh\033[TZ", "", "Zbcdefgh", "", 1, 1),
    CASE("SL preserves pending wrap", "abcdefgh\033[ @Z", "bcdefgh", "Z", "", 1, 1),
    CASE("SR preserves pending wrap", "abcdefgh\033[ AZ", " abcdefg", "Z", "", 1, 1),
    CASE("DECIC preserves pending wrap", "abcdefgh\033['}Z", "abcdefg", "Z", "", 1, 1),
    CASE("DECDC preserves pending wrap", "abcdefgh\033['~Z", "abcdefg", "Z", "", 1, 1),
    CASE("ED 3 preserves pending wrap", "abcdefgh\033[3JZ", "abcdefgh", "Z", "", 1, 1),
    CASE("DECRC clears pending wrap when DECAWM is off",
         "abcdefgh\0337\033[?7l\0338xy", "abcdefgy", "", "", 7, 0),
    CASE("DECRC enables pending wrap when DECAWM is on",
         "\033[?7labcdefgh\0337\033[?7h\0338xy", "abcdefgh", "xy", "", 2, 1),
    CASE("DECFI at the right margin with margins", "abcdefgh\033[?69h\033[3;6s\033[1;6H\0339",
         "abdef gh", "", "", 5, 0),
    CASE("DECFI at the last column right of the margins",
         "abcdefgh\033[?69h\033[3;6s\033[1;8H\0339", "abcdefgh", "", "", 7, 0),

    {
        .name = "erase uses the pen background", .input = "ab\033[41m\033[1;1H\033[X",
        .cols = 8, .rows = 3, ROWS3(" b", "", ""), AT(0, 0),
        .attr_x = 0, .attr_y = 0, .fg = WSAP_VTCORE_COLOR_FG, .bg = WSAP_VTCORE_COLOR_SLOT | 1, .history = -1,
    },
    {
        .name = "full-screen scroll BCE", .input = "abc\033[44m\r\n\r\n\r\n",
        .cols = 8, .rows = 3, ROWS3("", "", ""), AT(0, 2),
        .attr_x = 0, .attr_y = 2,
        .fg = WSAP_VTCORE_COLOR_FG, .bg = BLUE, .history = -1,
    },

    { .name = "DSR 5", .input = "\033[5n", .cols = 8, .rows = 3, ROWS3("", "", ""),
      AT(0, 0), NO_EXTRA, .reply = "\033[0n" },
    { .name = "DSR 6", .input = "ab\033[6n", .cols = 8, .rows = 3, ROWS3("ab", "", ""),
      AT(2, 0), NO_EXTRA, .reply = "\033[1;3R" },
    { .name = "DSR 6 with a pending wrap", .input = "abcdefgh\033[6n", .cols = 8, .rows = 3,
      ROWS3("abcdefgh", "", ""), AT(7, 0), NO_EXTRA, .reply = "\033[1;8R" },
    { .name = "DSR 6 in origin mode", .input = "\033[2;3r\033[?6h\033[6n", .cols = 8, .rows = 3,
      ROWS3("", "", ""), AT(0, 1), NO_EXTRA, .reply = "\033[1;1R" },
    { .name = "origin homes at the left and top margins",
      .input = "\033[?69h\033[3;6s\033[2;3r\033[?6h\033[6n\033[?6nX",
      .cols = 8, .rows = 3, ROWS3("", "  X", ""), AT(3, 1), NO_EXTRA, .reply = "\033[1;1R\033[?1;1;1R" },
    { .name = "presentation restore applies origin bounds to absolute coordinates",
      .input = "\033[?69h\033[3;6s\033[2;3r\033P1$t1;5;1;@;@;I;0;2;@;BBBB\033\\\033[6nX"
               "\033P1$t1;1;1;@;@;H;0;2;@;BBBB\033\\\033[6nY",
      .cols = 8, .rows = 3, ROWS3("Y", "    X", ""), AT(1, 0), NO_EXTRA, .reply = "\033[1;3R\033[1;1R" },
    { .name = "restore respects new top and left margins",
      .input = "\033[?69h\033[?6h\0337\033[3;6s\033[2;3r\0338\033[6nX",
      .cols = 8, .rows = 3, ROWS3("", "  X", ""), AT(3, 1), NO_EXTRA, .reply = "\033[1;1R" },
    { .name = "restore respects new bottom and right margins",
      .input = "\033[?69h\033[?6h\033[3;8H\0337\033[3;6s\033[1;2r\0338\033[6nX",
      .cols = 8, .rows = 3, ROWS3("", "     X", ""), AT(5, 1), NO_EXTRA, .reply = "\033[2;4R" },
    { .name = "DA1", .input = "\033[c\033[0c", .cols = 8, .rows = 3, ROWS3("", "", ""),
      AT(0, 0), NO_EXTRA,
      .reply = "\033[?64;6;9;15;21;22;28;52c\033[?64;6;9;15;21;22;28;52c" },
    { .name = "DA1 with a nonzero parameter", .input = "\033[1c", .cols = 8, .rows = 3,
      ROWS3("", "", ""), AT(0, 0), NO_EXTRA, .reply = "" },
    { .name = "DA2", .input = "\033[>c", .cols = 8, .rows = 3, ROWS3("", "", ""),
      AT(0, 0), NO_EXTRA, .reply = "\033[>0;10000;0c" },
    { .name = "DECRQSS SGR", .input = "\033[1;31m\033P$qm\033\\", .cols = 8, .rows = 3,
      ROWS3("", "", ""), AT(0, 0), NO_EXTRA, .reply = "\033P1$r0;1;31m\033\\" },
    { .name = "DECRQSS underline color", .input = "\033[58;5;3m\033P$qm\033\\",
      .cols = 8, .rows = 3, ROWS3("", "", ""), AT(0, 0), NO_EXTRA,
      .reply = "\033P1$r0;58:5:3m\033\\" },
    { .name = "DECRQSS margins", .input = "\033[2;3r\033P$qr\033\\", .cols = 8, .rows = 3,
      ROWS3("", "", ""), AT(0, 0), NO_EXTRA, .reply = "\033P1$r2;3r\033\\" },
    { .name = "DECRQM", .input = "\033[4h\033[4$p\033[?7$p", .cols = 8, .rows = 3,
      ROWS3("", "", ""), AT(0, 0), NO_EXTRA, .reply = "\033[4;1$y\033[?7;1$y" },
};

/* Reference expectations verified against xterm 415. Accepted core differences
 * are annotated inline: CR/NEL/CNL move to the left margin outside origin mode,
 * SGR colon groups apply their first code as in kitty and foot, and default
 * DECRQSS m omits the leading 0. */
static const struct spec xterm_ref_cases[] = {
    { .name = "xterm: cursor visibility across 1049",
      .input = "\033[?25l\033[?1049h\033[?25h\033[?1049l\033[?25$p",
      .cols = 20, .rows = 5, AT(0, 0), NO_EXTRA, .reply = "\033[?25;1$y" },
    { .name = "xterm: DECSTR preserves cursor position",
      .input = "\033[3;5H\033[!p\033[6n",
      .cols = 20, .rows = 5, AT(4, 2), NO_EXTRA, .reply = "\033[3;5R" },
    { .name = "xterm: DECSTBM clamps oversize bottom",
      .input = "\033[2;3r\033[1;100r\033P$qr\033\\",
      .cols = 20, .rows = 5, AT(0, 0), NO_EXTRA, .reply = "\033P1$r1;5r\033\\" },
    { .name = "xterm: DECSLRM clamps oversize right",
      .input = "\033[?69h\033[3;100s\033P$qs\033\\",
      .cols = 20, .rows = 5, AT(0, 0), NO_EXTRA, .reply = "\033P1$r3;20s\033\\" },
    { .name = "xterm: HT preserves pending wrap",
      .input = "abcdefghij\tX",
      .cols = 10, .rows = 6, .line = { "abcdefghij", "X" }, AT(1, 1), NO_EXTRA },
    { .name = "xterm: CHT preserves pending wrap",
      .input = "abcdefghij\033[IX",
      .cols = 10, .rows = 6, .line = { "abcdefghij", "X" }, AT(1, 1), NO_EXTRA },
    { .name = "xterm: mode 47 entry keeps cursor",
      .input = "abc\r\nabc\033[?47h",
      .cols = 10, .rows = 6, AT(3, 1), NO_EXTRA },
    { .name = "xterm: mode 1047 exit keeps cursor",
      .input = "\033[?1047hop\033[?1047l",
      .cols = 10, .rows = 6, AT(2, 0), NO_EXTRA },
    { .name = "xterm: mode 1049 preserves margins",
      .input = "\033[2;4r\033[?1049h\033[?1049l\033P$qr\033\\",
      .cols = 10, .rows = 6, AT(0, 0), NO_EXTRA, .reply = "\033P1$r2;4r\033\\" },
    { .name = "xterm: separate DECSC slots on normal exit",
      .input = "\033[2;3H\0337\033[?47h\033[4;5H\0337\033[?47l\0338",
      .cols = 10, .rows = 6, AT(2, 1), NO_EXTRA },
    { .name = "xterm: alternate DECSC slot after visiting normal screen",
      .input = "\033[?47h\033[5;7H\0337\033[?47l\033[2;3H\0337\033[?47h\0338",
      .cols = 10, .rows = 6, AT(6, 4), NO_EXTRA },
    { .name = "xterm: DECRC on fresh alternate screen goes home",
      .input = "\033[2;3H\0337\033[?1049h\033[4;4H\0338",
      .cols = 10, .rows = 6, AT(0, 0), NO_EXTRA },
    { .name = "xterm: mode 1048 uses per-screen DECSC slots",
      .input = "\033[?47h\033[5;7H\033[?1048h\033[?47l\033[2;3H\033[?1048h\033[?47h\033[?1048l",
      .cols = 10, .rows = 6, AT(6, 4), NO_EXTRA },
    { .name = "xterm: UTF-8 C1 CSI ignored",
      .input = "abc\xc2\x9b" "2Dx",
      .cols = 10, .rows = 3, .line = { "abc2Dx" }, AT(6, 0), NO_EXTRA },
    { .name = "xterm: UTF-8 C1 NEL ignored",
      .input = "abc\xc2\x85x",
      .cols = 10, .rows = 3, .line = { "abcx" }, AT(4, 0), NO_EXTRA },
    { .name = "xterm: UTF-8 C1 OSC ignored",
      .input = "a\xc2\x9d" "0;title\007b",
      .cols = 10, .rows = 3, .line = { "a0;titleb" }, AT(9, 0), NO_EXTRA },
    { .name = "xterm: ESC SP F",
      .input = "a\033 Fb",
      .cols = 10, .rows = 3, .line = { "ab" }, AT(2, 0), NO_EXTRA },
    { .name = "xterm: ESC $ B",
      .input = "a\033$Bb",
      .cols = 10, .rows = 3, .line = { "ab" }, AT(2, 0), NO_EXTRA },
    { .name = "xterm: ESC % x",
      .input = "a\033%xb",
      .cols = 10, .rows = 3, .line = { "ab" }, AT(2, 0), NO_EXTRA },
    { .name = "xterm: ESC NUL [2D",
      .input = "abc\033\000[2Dx", .input_len = 9,
      .cols = 10, .rows = 3, .line = { "axc" }, AT(2, 0), NO_EXTRA },
    { .name = "xterm: ESC LF [2D",
      .input = "abc\033\n[2Dx",
      .cols = 10, .rows = 3, .line = { "abc", " x" }, AT(2, 1), NO_EXTRA },
    { .name = "xterm: ESC ( BS 0",
      .input = "abc\033(\0100q",
      .cols = 10, .rows = 3, .line = { "ab?" }, AT(3, 0), NO_EXTRA },
    { .name = "xterm: Linux OSC R",
      .input = "a\033]Rbcd\r\nnext",
      .cols = 10, .rows = 3, .line = { "abcd", "next" }, AT(4, 1), NO_EXTRA },
    { .name = "xterm: Linux OSC P",
      .input = "a\033]P1ff0000bcd\r\nnext",
      .cols = 10, .rows = 3, .line = { "abcd", "next" }, AT(4, 1), NO_EXTRA },
    { .name = "xterm: DCS with CR LF",
      .input = "a\033Phid\r\nden\033\\b",
      .cols = 10, .rows = 3, .line = { "ab" }, AT(2, 0), NO_EXTRA },
    { .name = "xterm: DCS with HT",
      .input = "a\033Phid\tden\033\\b",
      .cols = 10, .rows = 3, .line = { "ab" }, AT(2, 0), NO_EXTRA },
    { .name = "xterm: 42 CSI parameters",
      .input = "\033[5;7;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0Hx",
      .cols = 10, .rows = 6, .line = { "", "", "", "", "      x" }, AT(7, 4), NO_EXTRA },
    /* Accepted difference: first code of a colon group applies (kitty/foot). */
    { .name = "xterm: SGR 1:2 does not leak faint",
      .input = "\033[1:2m\033P$qm\033\\",
      .cols = 10, .rows = 3, AT(0, 0), NO_EXTRA, .reply = "\033P1$r0;1m\033\\" },
    { .name = "xterm: SGR 4:3:1 does not leak bold",
      .input = "\033[4:3:1m\033P$qm\033\\",
      .cols = 10, .rows = 3, AT(0, 0), NO_EXTRA, .reply = "\033P1$r0;4:3m\033\\" },
    /* Accepted difference: first code of a colon group applies (kitty/foot). */
    { .name = "xterm: SGR 53:1 does not leak bold",
      .input = "\033[53:1m\033P$qm\033\\",
      .cols = 10, .rows = 3, AT(0, 0), NO_EXTRA, .reply = "\033P1$r0;53m\033\\" },
    { .name = "xterm: SGR 38;5 incomplete",
      .input = "\033[38;5m\033P$qm\033\\",
      .cols = 10, .rows = 3, AT(0, 0), NO_EXTRA, .reply = "\033P1$rm\033\\" },
    { .name = "xterm: SGR 38:5 incomplete",
      .input = "\033[38:5m\033P$qm\033\\",
      .cols = 10, .rows = 3, AT(0, 0), NO_EXTRA, .reply = "\033P1$rm\033\\" },
    { .name = "xterm: SGR 38;2;1;2 incomplete",
      .input = "\033[38;2;1;2m\033P$qm\033\\",
      .cols = 10, .rows = 3, AT(0, 0), NO_EXTRA, .reply = "\033P1$rm\033\\" },
    { .name = "xterm: SGR 38:2::1:2:3:0:0 tolerance fields",
      .input = "\033[38:2::1:2:3:0:0m\033P$qm\033\\",
      .cols = 10, .rows = 3, AT(0, 0), NO_EXTRA, .reply = "\033P1$r0;38:2:1:2:3m\033\\" },
    { .name = "xterm: SGR 38:3:0:1:2:3 CMY ignored",
      .input = "\033[38:3:0:1:2:3m\033P$qm\033\\",
      .cols = 10, .rows = 3, AT(0, 0), NO_EXTRA, .reply = "\033P1$rm\033\\" },
    { .name = "xterm: SGR 38:5;1 keeps following bold",
      .input = "\033[38:5;1m\033P$qm\033\\",
      .cols = 10, .rows = 3, AT(0, 0), NO_EXTRA, .reply = "\033P1$r0;1m\033\\" },
    { .name = "xterm: SGR 38:2:1:2;1 keeps following bold",
      .input = "\033[38:2:1:2;1m\033P$qm\033\\",
      .cols = 10, .rows = 3, AT(0, 0), NO_EXTRA, .reply = "\033P1$r0;1m\033\\" },
    { .name = "xterm: SGR 38;1 ignored",
      .input = "\033[38;1m\033P$qm\033\\",
      .cols = 10, .rows = 3, AT(0, 0), NO_EXTRA, .reply = "\033P1$rm\033\\" },
    { .name = "xterm: SGR 38:1 ignored",
      .input = "\033[38:1m\033P$qm\033\\",
      .cols = 10, .rows = 3, AT(0, 0), NO_EXTRA, .reply = "\033P1$rm\033\\" },
    { .name = "xterm: SGR 48:5:300;1 keeps following bold",
      .input = "\033[48:5:300;1m\033P$qm\033\\",
      .cols = 10, .rows = 3, AT(0, 0), NO_EXTRA, .reply = "\033P1$r0;1m\033\\" },
    { .name = "xterm: SGR 58:2::7:8:9;1 underline color and bold",
      .input = "\033[58:2::7:8:9;1m\033P$qm\033\\",
      .cols = 10, .rows = 3, AT(0, 0), NO_EXTRA, .reply = "\033P1$r0;1;58:2:7:8:9m\033\\" },
    /* Accepted difference: first code of a colon group applies (kitty/foot). */
    { .name = "xterm: SGR 1;0:1 resets without leaking bold",
      .input = "\033[1;0:1m\033P$qm\033\\",
      .cols = 10, .rows = 3, AT(0, 0), NO_EXTRA, .reply = "\033P1$rm\033\\" },
    { .name = "xterm: SGR 38;2;1;2;3;4 RGB and underline",
      .input = "\033[38;2;1;2;3;4m\033P$qm\033\\",
      .cols = 10, .rows = 3, AT(0, 0), NO_EXTRA, .reply = "\033P1$r0;4;38:2:1:2:3m\033\\" },
    { .name = "xterm: SGR 38:2::1:2:3;4 colon RGB and underline",
      .input = "\033[38:2::1:2:3;4m\033P$qm\033\\",
      .cols = 10, .rows = 3, AT(0, 0), NO_EXTRA, .reply = "\033P1$r0;4;38:2:1:2:3m\033\\" },
    { .name = "xterm: mode 69l keeps cursor position",
      .input = "\033[3;4H\033[?69l",
      .cols = 10, .rows = 6, AT(3, 2), NO_EXTRA },
    { .name = "xterm: repeated mode 69h preserves margins",
      .input = "\033[?69h\033[5;7s\033[?69h\033[3;3s\033P$qs\033\\",
      .cols = 10, .rows = 6, AT(0, 0), NO_EXTRA, .reply = "\033P1$r5;7s\033\\" },
    /* Accepted difference: CR/NEL move to the left margin (col 1 instead of xterm col 0). */
    { .name = "xterm: NEL right of margin does not scroll region",
      .input = "\033[2;5r\033[?69h\033[2;5s\033[5;3Hx\033[5;6H\033E",
      .cols = 10, .rows = 8, .line = { "", "", "", "", "  x" }, AT(1, 4), NO_EXTRA },
    { .name = "xterm: wrap bottom row right of margin",
      .input = "\033[?69h\033[4;5s\033[6;4Hx\033[6;7Habcde",
      .cols = 10, .rows = 6, .line = { "", "", "", "", "", "   e  abcd" }, AT(4, 5), NO_EXTRA },
    { .name = "xterm: wrap middle row right of margin",
      .input = "\033[?69h\033[4;5s\033[3;4Hx\033[3;7Habcde",
      .cols = 10, .rows = 6, .line = { "", "", "   x  abcd", "   e" }, AT(4, 3), NO_EXTRA },
    { .name = "xterm: wrap region bottom right of margin",
      .input = "\033[2;4r\033[?69h\033[4;5s\033[4;4Hx\033[4;7Habcde",
      .cols = 10, .rows = 6, .line = { "", "", "", "   e  abcd" }, AT(4, 3), NO_EXTRA },
    { .name = "xterm: wrap below region right of margin",
      .input = "\033[2;4r\033[?69h\033[4;5s\033[6;4Hx\033[6;7Habcde",
      .cols = 10, .rows = 6, .line = { "", "", "", "", "", "   e  abcd" }, AT(4, 5), NO_EXTRA },
    { .name = "xterm: wrap inside left and right margins",
      .input = "\033[?69h\033[4;5s\033[6;4Habcde",
      .cols = 10, .rows = 6, .line = { "", "", "", "   ab", "   cd", "   e" }, AT(4, 5), NO_EXTRA },
    /* Accepted difference: NEL moves to left margin (col 3), overwriting x instead of xterm col 0. */
    { .name = "xterm: NEL right of margin on bottom row",
      .input = "\033[?69h\033[4;5s\033[6;4Hx\033[6;7H\033Ey",
      .cols = 10, .rows = 6, .line = { "", "", "", "", "", "   y" }, AT(4, 5), NO_EXTRA },
    { .name = "xterm: wrap below scroll region without lr margins",
      .input = "\033[2;4r\033[6;8Habcde",
      .cols = 10, .rows = 6, .line = { "", "", "", "", "", "de     abc" }, AT(2, 5), NO_EXTRA },
    { .name = "xterm: CBT ignores left margin outside origin mode",
      .input = "\033[?69h\033[5;30s\033[4;7H\033[2Z",
      .cols = 40, .rows = 6, AT(0, 3), NO_EXTRA },
    { .name = "xterm: VPR ignores bottom margin outside origin mode",
      .input = "\033[1;3r\033[5ex",
      .cols = 10, .rows = 6, .line = { "", "", "", "", "", "x" }, AT(1, 5), NO_EXTRA },
    { .name = "xterm: HPR ignores right margin outside origin mode",
      .input = "\033[?69h\033[3;6s\033[1;4H\033[9ax",
      .cols = 10, .rows = 6, .line = { "         x" }, AT(9, 0), NO_EXTRA },
    { .name = "xterm: SU preserves pending wrap",
      .input = "\r\nabcdefghij\033[Sx",
      .cols = 10, .rows = 6, .line = { "abcdefghij", "", "x" }, AT(1, 2), NO_EXTRA },
    { .name = "xterm: SL preserves pending wrap",
      .input = "abcdefghij\033[ @x",
      .cols = 10, .rows = 6, .line = { "bcdefghij", "x" }, AT(1, 1), NO_EXTRA },
    { .name = "xterm: DECIC preserves pending wrap",
      .input = "abcdefghij\033['}x",
      .cols = 10, .rows = 6, .line = { "abcdefghi", "x" }, AT(1, 1), NO_EXTRA },
    { .name = "xterm: ED 3 preserves pending wrap",
      .input = "abcdefghij\033[3Jx",
      .cols = 10, .rows = 6, .line = { "abcdefghij", "x" }, AT(1, 1), NO_EXTRA },
    { .name = "xterm: DECRC follows current DECAWM",
      .input = "abcdefghij\0337\033[?7l\0338xy",
      .cols = 10, .rows = 6, .line = { "abcdefghiy" }, AT(9, 0), NO_EXTRA },
    { .name = "xterm: DECFRA clamps top past page",
      .input = "\033#8\033[37;9;3;9;6$x",
      .cols = 10, .rows = 6,
      .line = { "EEEEEEEEEE", "EEEEEEEEEE", "EEEEEEEEEE", "EEEEEEEEEE", "EEEEEEEEEE", "EE%%%%EEEE" },
      AT(0, 0), NO_EXTRA },
    { .name = "xterm: DECERA clamps top past page",
      .input = "\033#8\033[9;3;9;6$z",
      .cols = 10, .rows = 6,
      .line = { "EEEEEEEEEE", "EEEEEEEEEE", "EEEEEEEEEE", "EEEEEEEEEE", "EEEEEEEEEE", "EE    EEEE" },
      AT(0, 0), NO_EXTRA },
    { .name = "xterm: DECSERA clamps top past page",
      .input = "\033#8\033[9;3;9;6${",
      .cols = 10, .rows = 6,
      .line = { "EEEEEEEEEE", "EEEEEEEEEE", "EEEEEEEEEE", "EEEEEEEEEE", "EEEEEEEEEE", "EE    EEEE" },
      AT(0, 0), NO_EXTRA },
};

struct replies {
    char s[512];
    size_t len;
    char title[128];
    int title_calls;
};

static void on_reply(void *ud, const char *bytes, size_t len)
{
    struct replies *r = ud;
    if (r->len + len < sizeof(r->s)) {
        memcpy(r->s + r->len, bytes, len);
        r->len += len;
    }
}

static void on_title(void *ud, const char *title)
{
    struct replies *r = ud;
    snprintf(r->title, sizeof(r->title), "%s", title ? title : "");
    r->title_calls++;
}

static char cell_char(const struct wsap_vtcore_snapshot *s, const struct wsap_vtcore_cell *c)
{
    if (c->width == 0) return '_';
    uint32_t cps[4] = {0};
    int n = wsap_vtcore_snapshot_cluster(s, c->text, cps, 4);
    if (n != 1) return '?';
    if (cps[0] == 0xFFFD) return '#';
    return cps[0] >= 0x20 && cps[0] < 0x7f ? (char)cps[0] : '?';
}

static int run(const struct spec *c, struct wsap_vtcore_snapshot *s, bool bytes)
{
    struct replies got = {0};
    struct wsap_vtcore_options opt = {
        .size = { .x = c->cols, .y = c->rows }, .scrollback = 100,
        .callbacks = { .ud = &got, .reply = on_reply, .title = on_title },
    };
    struct wsap_vtcore *t = wsap_vtcore_new(&opt);
    if (!t) return 1;
    size_t len = c->input_len ? c->input_len : strlen(c->input);
    if (bytes)
        for (size_t i = 0; i < len; i++) wsap_vtcore_feed(t, c->input + i, 1, 0);
    else
        wsap_vtcore_feed(t, c->input, len, 0);
    const char *mode = bytes ? "byte by byte" : "whole";
    int bad = 0;
    struct wsap_vtcore_cursor cursor = wsap_vtcore_cursor(t);
    if (cursor.pos.x != c->x || cursor.pos.y != c->y) {
        fprintf(stderr, "%s (%s): cursor %d,%d; expected %d,%d\n", c->name, mode,
                cursor.pos.x, cursor.pos.y, c->x, c->y);
        bad = 1;
    }
    if (!wsap_vtcore_snapshot_update(s, t)) return 1;
    for (int y = 0; y < c->rows && y < MAX_SPEC_ROWS; y++) {
        const struct wsap_vtcore_cell *row = wsap_vtcore_snapshot_row(s, y);
        char text[64];
        int n = 0;
        for (int x = 0; x < c->cols && n < 63; x++) text[n++] = cell_char(s, &row[x]);
        while (n > 0 && text[n - 1] == ' ') n--;
        text[n] = 0;
        const char *want = c->line[y] ? c->line[y] : "";
        if (strcmp(text, want)) {
            fprintf(stderr, "%s (%s): row %d \"%s\"; expected \"%s\"\n", c->name, mode,
                    y, text, want);
            bad = 1;
        }
    }
    if (c->attr_x >= 0) {
        const struct wsap_vtcore_cell *cell = &wsap_vtcore_snapshot_row(s, c->attr_y)[c->attr_x];
        if (cell->attrs != c->attrs || cell->fg != c->fg || cell->bg != c->bg) {
            fprintf(stderr, "%s (%s): attributes %x fg %x bg %x; expected %x %x %x\n",
                    c->name, mode, cell->attrs, cell->fg, cell->bg, c->attrs, c->fg, c->bg);
            bad = 1;
        }
    }
    if (c->history >= 0 && wsap_vtcore_scrollback(t).total != c->history) {
        fprintf(stderr, "%s (%s): history %d; expected %d\n", c->name, mode,
                wsap_vtcore_scrollback(t).total, c->history);
        bad = 1;
    }
    if (c->reply && (got.len != strlen(c->reply) || memcmp(got.s, c->reply, got.len))) {
        fprintf(stderr, "%s (%s): reply differs\n", c->name, mode);
        bad = 1;
    }
    if (c->title && (!got.title_calls || strcmp(got.title, c->title))) {
        fprintf(stderr, "%s (%s): title \"%s\" (%d calls); expected \"%s\"\n", c->name, mode,
                got.title, got.title_calls, c->title);
        bad = 1;
    }
    if (c->no_title && got.title_calls) {
        fprintf(stderr, "%s (%s): unexpected title \"%s\"\n", c->name, mode, got.title);
        bad = 1;
    }
    wsap_vtcore_free(t);
    return bad;
}

int main(void)
{
    struct wsap_vtcore_snapshot *s = wsap_vtcore_snapshot_new();
    if (!s) return 1;
    int failed = 0;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        failed += run(&cases[i], s, false) | run(&cases[i], s, true);
    for (size_t i = 0; i < sizeof(xterm_ref_cases) / sizeof(xterm_ref_cases[0]); i++)
        failed += run(&xterm_ref_cases[i], s, false) | run(&xterm_ref_cases[i], s, true);

    struct wsap_vtcore_options opt = { .size = { .x = 8, .y = 2 } };
    struct wsap_vtcore *t = wsap_vtcore_new(&opt);
    if (!t) return 1;
    wsap_vtcore_feed(t, "ab\nZ", 4, WSAP_VTCORE_FEED_ONLCR);
    if (wsap_vtcore_cursor(t).pos.x != 1 || wsap_vtcore_cursor(t).pos.y != 1) {
        fprintf(stderr, "ONLCR: line feed did not return to column zero\n");
        failed++;
    }
    wsap_vtcore_free(t);

    opt.size = (struct wsap_vtcore_vector2i){ .x = 8, .y = 3 };
    opt.scrollback = 5;
    t = wsap_vtcore_new(&opt);
    if (!t) return 1;
    char *stream = malloc(13000u * 9u + 8u);
    if (!stream) return 1;
    for (int i = 0; i < 13000; i++) memcpy(stream + (size_t)i * 9, "1234567\r\n", 9);
    memcpy(stream + 13000u * 9u, "broken\rY", 8);
    wsap_vtcore_feed(t, stream, 13000u * 9u + 8u, 0);
    free(stream);
    if (wsap_vtcore_scrollback(t).total != 5) {
        fprintf(stderr, "long stream: history count differs\n");
        failed++;
    }
    for (int offset = 5;; offset = offset > 3 ? offset - 3 : 0) {
        wsap_vtcore_scroll_to(t, offset);
        if (!wsap_vtcore_snapshot_update(s, t)) return 1;
        for (int y = 0; y < 3; y++) {
            const char *want = offset == 0 && y == 2 ? "Yroken" : "1234567";
            const struct wsap_vtcore_cell *row = wsap_vtcore_snapshot_row(s, y);
            for (int x = 0; x < 8; x++) {
                uint32_t cp = x < (int)strlen(want) ? (unsigned char)want[x] : ' ';
                if (row[x].text != cp) {
                    fprintf(stderr, "long stream: offset %d cell %d,%d = %x, expected %x\n",
                            offset, x, y, row[x].text, cp);
                    failed++;
                    break;
                }
            }
        }
        if (!offset) break;
    }
    wsap_vtcore_free(t);
    wsap_vtcore_snapshot_free(s);
    if (failed) fprintf(stderr, "%d spec failures\n", failed);
    return failed != 0;
}
