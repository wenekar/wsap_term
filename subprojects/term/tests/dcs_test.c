#include "term_api.h"
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static char response[16384];
static size_t response_len;
static void respond(void *ud, const char *data, size_t len)
{
    (void)ud;
    if (len >= sizeof(response)) len = sizeof(response) - 1;
    memcpy(response, data, len);
    response[len] = 0;
    response_len = len;
}
static const char *row_text(struct wsap_vtcore *t, int r, char *buf)
{
    int n = 0;
    for (int c = 0; c < tt_cols(t); c++)
        buf[n++] = (char)tt_view_cell(t, c, r)->text;
    while (n > 0 && buf[n - 1] == ' ') n--;
    buf[n] = 0;
    return buf;
}
static bool row_is(struct wsap_vtcore *t, int r, const char *want)
{
    char got[WSAP_VTCORE_MAX_COLS + 1];
    if (strcmp(row_text(t, r, got), want)) {
        fprintf(stderr, "row %d: got \"%s\" want \"%s\"\n", r, got, want);
        return false;
    }
    return true;
}
static struct wsap_vtcore *new_term(int cols, int rows)
{
    struct wsap_vtcore *t = tt_new_opts(cols, rows, &(struct wsap_vtcore_callbacks){ .reply = respond });
    assert(t);
    response_len = 0;
    response[0] = 0;
    return t;
}
static void expect_response(const char *want)
{
    if (response_len != strlen(want) || memcmp(response, want, response_len)) {
        fprintf(stderr, "response: got len %zu \"%s\" want \"%s\"\n",
                response_len, response, want);
        assert(!"response mismatch");
    }
}
static void expect_no_response(void)
{
    assert(response_len == 0);
}

static void hex_encode(char *out, const char *s)
{
    for (; *s; s++) {
        snprintf(out, 3, "%02x", (unsigned char)*s);
        out += 2;
    }
    *out = 0;
}

static void assert_rqss(struct wsap_vtcore *t, const char *spec, const char *payload)
{
    char req[128], want[256];
    snprintf(req, sizeof(req), "\033P$q%s\033\\", spec);
    snprintf(want, sizeof(want), "\033P1$r%s\033\\", payload);
    response_len = 0;
    tt_write_bytes(t, req);
    expect_response(want);
}
static void assert_rqss_invalid(struct wsap_vtcore *t, const char *spec)
{
    char req[128];
    snprintf(req, sizeof(req), "\033P$q%s\033\\", spec);
    response_len = 0;
    tt_write_bytes(t, req);
    expect_response("\033P0$r\033\\");
}

static void test_decrqss_sgr(void)
{
    struct wsap_vtcore *t = new_term(80, 24);
    assert_rqss(t, "m", "m");
    tt_write_bytes(t, "\033[1;31m");
    assert_rqss(t, "m", "0;1;31m");
    wsap_vtcore_free(t);

    t = new_term(80, 24);
    tt_write_bytes(t, "\033[4:3m");
    assert_rqss(t, "m", "0;4:3m");
    wsap_vtcore_free(t);

    t = new_term(80, 24);
    tt_write_bytes(t, "\033[38;2;10;20;30m");
    assert_rqss(t, "m", "0;38:2:10:20:30m");
    wsap_vtcore_free(t);

    t = new_term(80, 24);
    tt_write_bytes(t, "\033[6;7;8;58;5;3m");
    assert_rqss(t, "m", "0;5;7;8;58:5:3m");
    tt_write_bytes(t, "\033[25;27;28;59m");
    assert_rqss(t, "m", "m");
    wsap_vtcore_free(t);

    t = new_term(80, 24);
    tt_write_bytes(t, "\033[1;2;3;4:3;5;7;8;9;53m\033[38;2;1;2;3m\033[48;2;4;5;6m\033[58;2;7;8;9mA");
    const char *full = "0;1;2;3;4:3;5;7;8;9;53;38:2:1:2:3;48:2:4:5:6;58:2:7:8:9m";
    assert_rqss(t, "m", full);
    /* The DECRPSS payload omits the CSI introducer. */
    tt_write_bytes(t, "\033[m\033[");
    tt_write(t, response + 5, response_len - 7);
    tt_write_bytes(t, "B");
    assert_rqss(t, "m", full);
    struct wsap_vtcore_snapshot *snap = tt_snapshot_for(t);
    const struct wsap_vtcore_cell *row = wsap_vtcore_snapshot_row(snap, 0);
    const wsap_vtcore_color *ul = wsap_vtcore_snapshot_row_underline_colors(snap, 0);
    assert(row[0].attrs == row[1].attrs && row[0].fg == row[1].fg && row[0].bg == row[1].bg);
    assert(ul && ul[0] == ul[1] && ul[1] == wsap_vtcore_color_rgb(7, 8, 9));
    tt_write_bytes(t, "\033[0;38:2::1:2:3;48:2::4:5:6;58:2::7:8:9;4:3m");
    assert_rqss(t, "m", "0;4:3;38:2:1:2:3;48:2:4:5:6;58:2:7:8:9m");
    wsap_vtcore_free(t);
}

static void test_decrqss_margins_and_page(void)
{
    struct wsap_vtcore *t = new_term(80, 24);
    assert_rqss(t, "r", "1;24r");
    assert_rqss(t, "t", "24t");
    assert_rqss(t, "$|", "80$|");
    assert_rqss(t, "*|", "24*|");
    tt_write_bytes(t, "\033[3;10r");
    assert_rqss(t, "r", "3;10r");
    wsap_vtcore_free(t);

    t = new_term(80, 24);
    assert_rqss(t, "s", "1;80s");
    tt_write_bytes(t, "\033[?69h\033[5;20s");
    assert_rqss(t, "s", "5;20s");
    wsap_vtcore_free(t);
}

static void test_decrqss_cursor_style(void)
{
    struct wsap_vtcore *t = new_term(80, 24);
    assert_rqss(t, " q", "1 q");
    tt_write_bytes(t, "\033[5 q");
    assert_rqss(t, " q", "5 q");
    tt_write_bytes(t, "\033[4 q");
    assert_rqss(t, " q", "4 q");
    wsap_vtcore_free(t);
}

static void test_decrqss_misc(void)
{
    struct wsap_vtcore *t = new_term(80, 24);
    assert_rqss(t, "\"p", "64;1\"p");
    assert_rqss(t, "\"q", "0\"q");
    tt_write_bytes(t, "\033[1\"q\033[m");
    assert_rqss(t, "\"q", "1\"q");
    tt_write_bytes(t, "\033[2\"q");
    assert_rqss(t, "\"q", "0\"q");
    tt_write_bytes(t, "\033[1\"q\033[!p");
    assert_rqss(t, "\"q", "0\"q");
    assert_rqss(t, "$}", "0$}");
    assert_rqss(t, "$~", "0$~");
    assert_rqss(t, "*x", "0*x");
    tt_write_bytes(t, "\033[2*x");
    assert_rqss(t, "*x", "2*x");
    wsap_vtcore_free(t);
}

static void test_decrqss_invalid(void)
{
    struct wsap_vtcore *t = new_term(80, 24);
    static const char *bad[] = {
        "){", ",|", ",}", ">0f", ">0m", ">0t", "z", "ABC",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        assert_rqss_invalid(t, bad[i]);

    response_len = 0;
    tt_write_bytes(t, "\033P$x\033\\");
    expect_no_response();
    wsap_vtcore_free(t);
}

static void assert_tcap(struct wsap_vtcore *t, const char *name, const char *value)
{
    char hn[128], hv[512], req[256], want[1024];
    hex_encode(hn, name);
    snprintf(req, sizeof(req), "\033P+q%s\033\\", hn);
    if (*value) {
        hex_encode(hv, value);
        snprintf(want, sizeof(want), "\033P1+r%s=%s\033\\", hn, hv);
    } else {
        /* Boolean capabilities reply with no '=' value. */
        snprintf(want, sizeof(want), "\033P1+r%s\033\\", hn);
    }
    response_len = 0;
    tt_write_bytes(t, req);
    expect_response(want);
}

static void test_xtgettcap(void)
{
    static const struct {
        const char *name, *value;
    } caps[] = {
        { "kind", "\033[1;2B" }, { "TN", "wsap_vtcore" }, { "name", "wsap_vtcore" },
        { "Co", "256" }, { "colors", "256" }, { "RGB", "8/8/8" },
        { "Hls", "\033]8;%?%p1%l%tid=%p1%s%;;%p2%s\033\\" },
        { "Ms", "\033]52;%p1%s;%p2%s\007" },
        { "Se", "\033[ q" },
        { "Setulc", "\033[58:2::%p1%{65536}%/%d:%p1%{256}%/%{255}%&%d:%p1%{255}%&%dm" },
        { "Smulx", "\033[4:%p1%dm" },
        { "Ss", "\033[%p1%d q" },
        { "Su", "" },
        { "Sync", "\033[?2026%?%p1%{1}%-%tl%eh%;" },
        { "Tc", "" },
        { "indn", "\033[%p1%dS" },
        { "setrgbf", "\033[38;2;%p1%d;%p2%d;%p3%dm" },
        { "setrgbb", "\033[48;2;%p1%d;%p2%d;%p3%dm" },
        { "kbs", "\177" }, { "kcbt", "\033[Z" },
        { "kcuu1", "\033OA" }, { "kcud1", "\033OB" }, { "kcuf1", "\033OC" }, { "kcub1", "\033OD" },
        { "khome", "\033OH" }, { "kend", "\033OF" }, { "kent", "\033OM" },
        { "kich1", "\033[2~" }, { "kdch1", "\033[3~" }, { "kpp", "\033[5~" }, { "knp", "\033[6~" },
        { "kf1", "\033OP" }, { "kf2", "\033OQ" }, { "kf3", "\033OR" }, { "kf4", "\033OS" },
        { "kf5", "\033[15~" }, { "kf6", "\033[17~" }, { "kf7", "\033[18~" }, { "kf8", "\033[19~" },
        { "kf9", "\033[20~" }, { "kf10", "\033[21~" }, { "kf11", "\033[23~" }, { "kf12", "\033[24~" },
        { "kf13", "\033[1;2P" }, { "kf24", "\033[24;2~" },
        { "kf49", "\033[1;3P" }, { "kf50", "\033[1;3Q" }, { "kf51", "\033[1;3R" },
        { "kf52", "\033[1;3S" }, { "kf53", "\033[15;3~" }, { "kf54", "\033[17;3~" },
        { "kf55", "\033[18;3~" }, { "kf56", "\033[19;3~" }, { "kf57", "\033[20;3~" },
        { "kf58", "\033[21;3~" }, { "kf59", "\033[23;3~" }, { "kf60", "\033[24;3~" },
        { "kf61", "\033[1;4P" }, { "kf62", "\033[1;4Q" }, { "kf63", "\033[1;4R" },
        { "kUP", "\033[1;2A" }, { "kDN", "\033[1;2B" }, { "kLFT", "\033[1;2D" }, { "kRIT", "\033[1;2C" },
        { "kmous", "\033[<" }, { "kri", "\033[1;2A" }, { "kxIN", "\033[I" }, { "kxOUT", "\033[O" },
    };
    struct wsap_vtcore *t = new_term(80, 24);
    for (size_t i = 0; i < sizeof(caps) / sizeof(caps[0]); i++)
        assert_tcap(t, caps[i].name, caps[i].value);
    wsap_vtcore_free(t);
}

static void test_xtgettcap_multi(void)
{
    struct wsap_vtcore *t = new_term(80, 24);
    char hk[16], htn[16], hb[16], hv[32], req[256], want[1024];
    hex_encode(hk, "kind");
    hex_encode(htn, "TN");
    hex_encode(hb, "BOGUS");
    hex_encode(hv, "\033[1;2B");

    snprintf(req, sizeof(req), "\033P+q%s;%s\033\\", hk, htn);
    snprintf(want, sizeof(want), "\033P1+r%s=%s;%s=%s\033\\",
             hk, hv, htn, "777361705f7674636f7265");
    response_len = 0;
    tt_write_bytes(t, req);
    expect_response(want);

    snprintf(req, sizeof(req), "\033P+q%s;%s;%s\033\\", hk, hb, htn);
    snprintf(want, sizeof(want), "\033P1+r%s=%s;%s\033\\", hk, hv, hb);
    response_len = 0;
    tt_write_bytes(t, req);
    expect_response(want);
    assert(!strstr(response, htn));

    snprintf(req, sizeof(req), "\033P+q%s\033\\", hb);
    snprintf(want, sizeof(want), "\033P0+r%s\033\\", hb);
    response_len = 0;
    tt_write_bytes(t, req);
    expect_response(want);
    wsap_vtcore_free(t);
}

static void test_xtgettcap_malformed(void)
{
    struct wsap_vtcore *t = new_term(80, 24);
    static const char *bad[] = {"6b696", "zz", "6g", "6b69 6e"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        char req[128];
        snprintf(req, sizeof(req), "\033P+q%s\033\\", bad[i]);
        response_len = 0;
        tt_write_bytes(t, req);
        assert(response_len > 4);
        assert(!memcmp(response, "\033P0+r", 5));
        assert(response[response_len - 2] == '\033');
        assert(response[response_len - 1] == '\\');
    }
    wsap_vtcore_free(t);
}

static void test_xtsettcap(void)
{
    struct wsap_vtcore *t = new_term(80, 24);
    char hn[64];
    hex_encode(hn, "myterm");
    char req[128];
    snprintf(req, sizeof(req), "\033P+p%s\033\\", hn);
    response_len = 0;
    tt_write_bytes(t, req);
    expect_no_response();
    assert_tcap(t, "TN", "myterm");
    hex_encode(hn, "wsap_term-direct");
    snprintf(req, sizeof(req), "\033P+p%s\033\\", hn);
    tt_write_bytes(t, req);
    assert_tcap(t, "Co", "16777216");
    assert_tcap(t, "colors", "16777216");
    assert_tcap(t, "RGB", "8/8/8");
    wsap_vtcore_free(t);
}

static void test_xtgetxres(void)
{
    struct wsap_vtcore *t = new_term(80, 24);
    char hn[64], req[128], want[256];
    hex_encode(hn, "allowTcapOps");
    snprintf(req, sizeof(req), "\033P+Q%s\033\\", hn);
    snprintf(want, sizeof(want), "\033P0+R%s\033\\", hn);
    response_len = 0;
    tt_write_bytes(t, req);
    expect_response(want);

    response_len = 0;
    tt_write_bytes(t, "\033P+Q6\033\\");
    expect_no_response();
    tt_write_bytes(t, "\033P+Q6g\033\\");
    expect_no_response();
    tt_write_bytes(t, "\033P+Q\033\\");
    expect_no_response();

    wsap_vtcore_free(t);
}

static void test_decrsps_cir(void)
{
    struct wsap_vtcore *t = new_term(80, 24);
    tt_write_bytes(t, "\033P1$t3;5;1;I;@;H;00;@;BBBB\033\\");
    assert(tt_cursor_y(t) == 2 && tt_cursor_x(t) == 4);

    tt_write_bytes(t, "Z");
    const struct wsap_vtcore_cell *cell = tt_cell(t, 4, 2);
    assert(cell->text == 'Z');
    assert(cell->attrs & WSAP_VTCORE_ATTR_BOLD);
    assert(cell->fg == WSAP_VTCORE_COLOR_BG);
    wsap_vtcore_free(t);

    t = new_term(80, 24);
    tt_write_bytes(t, "\033P1$t3;5;1;@;@;H;00;@;BBBB\033\\");
    tt_write_bytes(t, "\033[1;80Hab");
    assert(tt_cell(t, 79, 0)->text == 'a');
    assert(tt_cell(t, 0, 1)->text == 'b');
    wsap_vtcore_free(t);

    /* Rendition D sets blink. Attribute A sets DECSCA protection. */
    t = new_term(80, 24);
    tt_write_bytes(t, "\033P1$t1;1;1;D;A;@;00;@;BBBB\033\\");
    assert_rqss(t, "\"q", "1\"q");
    tt_write_bytes(t, "Z");
    assert(tt_cell(t, 0, 0)->attrs & WSAP_VTCORE_ATTR_BLINK);
    tt_write_bytes(t, "\033P1$t1;1;1;@;@;@;00;@;BBBB\033\\");
    assert_rqss(t, "\"q", "0\"q");
    assert_rqss(t, "m", "m");
    wsap_vtcore_free(t);

    /* DECCIR restores GL, GR, a single shift, and the designations. Bit 1
     * of Scss (B) makes the G1 designator a 96-character set. */
    t = new_term(80, 24);
    tt_write_bytes(t, "\033P1$t1;1;1;@;@;@;12;B;BABB\033\\A");
    assert(tt_cell(t, 0, 0)->text == 0xc1);
    tt_write_bytes(t, "\033P1$t1;3;1;@;@;B;00;@;BB0B\033\\qq");
    assert(tt_cell(t, 2, 0)->text == 0x2500 && tt_cell(t, 3, 0)->text == 'q');
    /* A national set needs NRCS mode. */
    tt_write_bytes(t, "\033P1$t1;5;1;@;@;@;00;@;KBBB\033\\{");
    assert(tt_cell(t, 4, 0)->text == '{');
    tt_write_bytes(t, "\033[?42h\033P1$t1;6;1;@;@;@;00;@;KB%5B\033\\{\033N(");
    assert(tt_cell(t, 5, 0)->text == 0xe4 && tt_cell(t, 6, 0)->text == 0xa4);
    wsap_vtcore_free(t);

    t = new_term(80, 24);
    tt_write_bytes(t, "\033[5;15r");
    tt_write_bytes(t, "\033P1$t3;5;1;@;@;I;00;@;BBBB\033\\");
    tt_write_bytes(t, "\033[1;1H");
    assert(tt_cursor_y(t) == 4 && tt_cursor_x(t) == 0);
    wsap_vtcore_free(t);
}

static void test_decrsps_tabsr(void)
{
    struct wsap_vtcore *t = new_term(80, 24);
    tt_write_bytes(t, "\033P2$t4/10\033\\");
    tt_write_bytes(t, "\033[1;1H");
    tt_write_bytes(t, "\t");
    assert(tt_cursor_x(t) == 3);
    tt_write_bytes(t, "\t");
    assert(tt_cursor_x(t) == 9);
    tt_write_bytes(t, "\t");
    assert(tt_cursor_x(t) == 79);
    wsap_vtcore_free(t);
}

static void test_synchronized_output(void)
{
    struct wsap_vtcore *t = new_term(80, 24);
    tt_write_bytes(t, "\033P=1s\033\\");
    assert(wsap_vtcore_modes(t).synchronized);
    tt_write_bytes(t, "\033P=2s\033\\");
    assert(!wsap_vtcore_modes(t).synchronized);

    tt_write_bytes(t, "\033P=10s\033\\");
    assert(!wsap_vtcore_modes(t).synchronized);
    tt_write_bytes(t, "\033P=1;s\033\\");
    assert(wsap_vtcore_modes(t).synchronized);
    tt_write_bytes(t, "\033P=xs\033\\");
    assert(wsap_vtcore_modes(t).synchronized);
    tt_write_bytes(t, "\033P=2;s\033\\");
    assert(!wsap_vtcore_modes(t).synchronized);
    wsap_vtcore_free(t);
}

static void test_ignored_dcs(void)
{
    static const char *seqs[] = {
        "\033P0;1|17/0d\033\\",
        "\033P0!u%5\033\\",
        "\033P1!uA\033\\",
        "\033P1;0;1;10;0;2;0;1{~\033\\",
        "\033P1;0;0q#0~~\033\\",
        "\033P1pS(E)\033\\",
        "\033P?~junk\033\\",
    };
    for (size_t i = 0; i < sizeof(seqs) / sizeof(seqs[0]); i++) {
        struct wsap_vtcore *t = new_term(80, 24);
        tt_write_bytes(t, "A");
        tt_write_bytes(t, seqs[i]);
        tt_write_bytes(t, "B");
        assert(row_is(t, 0, "AB"));
        assert(tt_cursor_x(t) == 2 && tt_cursor_y(t) == 0);
        expect_no_response();
        wsap_vtcore_free(t);
    }
}

static void test_xtversion(void)
{
    struct wsap_vtcore *t = new_term(80, 24);
    response_len = 0;
    tt_write_bytes(t, "\033[>0q");
    expect_response("\033P>|wsap_vtcore\033\\");
    wsap_vtcore_free(t);
}

static void test_host_name(void)
{
    struct wsap_vtcore_options opt = {
        .size = { .x = 80, .y = 24 },
        .scrollback = TEST_SCROLLBACK,
        .name = "myterm",
        .callbacks = { .reply = respond },
    };
    struct wsap_vtcore *t = wsap_vtcore_new(&opt);
    assert(t);
    response_len = 0;
    tt_write_bytes(t, "\033[>0q");
    expect_response("\033P>|myterm\033\\");
    assert_tcap(t, "TN", "myterm");
    assert_tcap(t, "name", "myterm");

    response_len = 0;
    tt_write_bytes(t, "\033P+p6f74686572\033\\");
    expect_no_response();
    assert_tcap(t, "TN", "other");
    response_len = 0;
    tt_write_bytes(t, "\033[>0q");
    expect_response("\033P>|myterm\033\\");
    wsap_vtcore_free(t);

    opt.name = "";
    t = wsap_vtcore_new(&opt);
    assert(t);
    response_len = 0;
    tt_write_bytes(t, "\033[>0q");
    expect_response("\033P>|wsap_vtcore\033\\");
    wsap_vtcore_free(t);
    opt.name = NULL;
    t = wsap_vtcore_new(&opt);
    assert(t);
    response_len = 0;
    tt_write_bytes(t, "\033[>0q");
    expect_response("\033P>|wsap_vtcore\033\\");
    wsap_vtcore_free(t);
}

static void test_bel_terminator(void)
{
    struct wsap_vtcore *t = new_term(80, 24);
    response_len = 0;
    tt_write_bytes(t, "\033P+q6b696e64\007");
    expect_response("\033P1+r6b696e64=1b5b313b3242\033\\");

    response_len = 0;
    tt_write_bytes(t, "\033P$qm\007");
    expect_response("\033P1$rm\033\\");
    wsap_vtcore_free(t);
}

static void test_dcs_long_query(void)
{
    enum { NAMES = 60 };
    char hk[16], hv[32];
    hex_encode(hk, "kind");
    hex_encode(hv, "\033[1;2B");
    static char req[4096], want[8192];
    int rn = snprintf(req, sizeof(req), "\033P+q");
    int wn = snprintf(want, sizeof(want), "\033P1+r");
    for (int i = 0; i < NAMES; i++) {
        rn += snprintf(req + rn, sizeof(req) - (size_t)rn, "%s%s", i ? ";" : "", hk);
        wn += snprintf(want + wn, sizeof(want) - (size_t)wn, "%s%s=%s",
                       i ? ";" : "", hk, hv);
    }
    snprintf(req + rn, sizeof(req) - (size_t)rn, "\033\\");
    snprintf(want + wn, sizeof(want) - (size_t)wn, "\033\\");
    assert(strlen(req) > 256);

    struct wsap_vtcore *t = new_term(80, 24);
    tt_write_bytes(t, req);
    expect_response(want);
    response_len = 0;
    tt_write(t, req, strlen(req));
    expect_response(want);
    tt_write_bytes(t, "X");
    assert(row_is(t, 0, "X"));
    wsap_vtcore_free(t);
}

static void test_dcs_abort_c0(void)
{
    static const char *const data_cases[] = {
        "a\033Phid\r\nden\033\\b",
        "a\033Phid\tden\033\\b",
        "a\033P\r\n\tpayload\033\\b",
    };
    for (size_t i = 0; i < sizeof(data_cases) / sizeof(data_cases[0]); i++) {
        for (int bytewise = 0; bytewise < 2; bytewise++) {
            struct wsap_vtcore *t = new_term(80, 24);
            response_len = 0;
            if (bytewise)
                tt_write_bytes(t, data_cases[i]);
            else
                tt_puts(t, data_cases[i]);
            expect_no_response();
            assert(row_is(t, 0, "ab"));
            assert(row_is(t, 1, ""));
            assert(tt_cursor_x(t) == 2 && tt_cursor_y(t) == 0);
            wsap_vtcore_free(t);
        }
    }

    static const char *const cancel_cases[] = {
        "a\033P+q6b69\x18X",
        "a\033P+q6b69\x1aX",
    };
    for (size_t i = 0; i < sizeof(cancel_cases) / sizeof(cancel_cases[0]); i++) {
        for (int bytewise = 0; bytewise < 2; bytewise++) {
            struct wsap_vtcore *t = new_term(80, 24);
            response_len = 0;
            if (bytewise)
                tt_write_bytes(t, cancel_cases[i]);
            else
                tt_puts(t, cancel_cases[i]);
            expect_no_response();
            assert(row_is(t, 0, "aX"));
            assert(row_is(t, 1, ""));
            wsap_vtcore_free(t);
        }
    }
}

static void test_dcs_abort_esc(void)
{
    struct wsap_vtcore *t = new_term(80, 24);
    response_len = 0;
    tt_write_bytes(t, "\033P$qm\033[5n");
    expect_response("\033[0n");
    wsap_vtcore_free(t);
}

struct large_reply_capture {
    char head[16];
    char tail[16];
    size_t len;
    int calls;
};

static void capture_large_reply(void *ud, const char *data, size_t len)
{
    struct large_reply_capture *cap = ud;
    cap->len = len;
    cap->calls++;
    size_t h = len < sizeof(cap->head) ? len : sizeof(cap->head);
    if (h)
        memcpy(cap->head, data, h);
    if (len >= 2)
        memcpy(cap->tail, data + len - 2, 2);
}

static void test_xtgettcap_reply_limit(void)
{
    enum { NAMES = 100000 };
    const char name[] = "544e";
    const size_t entry_max = strlen(";544e=777361705f7674636f7265");
    size_t req_cap = 4 + (size_t)NAMES * 5 + 4;
    char *req = malloc(req_cap);
    assert(req);
    size_t pos = 0;
    memcpy(req, "\033P+q", 4);
    pos = 4;
    for (int i = 0; i < NAMES; i++) {
        if (i)
            req[pos++] = ';';
        memcpy(req + pos, name, 4);
        pos += 4;
    }
    memcpy(req + pos, "\033\\", 2);
    pos += 2;

    struct large_reply_capture cap = {0};
    struct wsap_vtcore *t = tt_new_opts(80, 24, &(struct wsap_vtcore_callbacks){
        .ud = &cap,
        .reply = capture_large_reply,
    });
    assert(t);
    assert(wsap_vtcore_feed(t, req, pos, 0));
    free(req);

    assert(cap.calls == 1);
    assert(cap.len > 7 && cap.len <= 4096 + entry_max + 2);
    assert(!memcmp(cap.head, "\033P1+r", 5));
    assert(!memcmp(cap.tail, "\033\\", 2));
    wsap_vtcore_free(t);
}

int main(void)
{
    test_decrqss_sgr();
    test_decrqss_margins_and_page();
    test_decrqss_cursor_style();
    test_decrqss_misc();
    test_decrqss_invalid();
    test_xtgettcap();
    test_xtgettcap_multi();
    test_xtgettcap_malformed();
    test_xtgettcap_reply_limit();
    test_xtsettcap();
    test_xtgetxres();
    test_decrsps_cir();
    test_decrsps_tabsr();
    test_synchronized_output();
    test_ignored_dcs();
    test_xtversion();
    test_host_name();
    test_bel_terminator();
    test_dcs_long_query();
    test_dcs_abort_c0();
    test_dcs_abort_esc();
    return 0;
}
