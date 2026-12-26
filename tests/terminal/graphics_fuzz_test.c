#define _GNU_SOURCE

#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#include "app/tabs/tabs.h"
#include "helpers/app_fixture.h"
#include "helpers/terminal_window.h"
#include "session/session.h"
#include "terminal/graphics.h"
#include "terminal/render/term_frame.h"
#include "terminal/render/term_render.h"
#include "terminal/terminal.h"
#include <wui_tk/host_yasl.h>
#include <wui_tk/view.h>

enum {
    FUZZ_SEED_START = 1,
    FUZZ_SEED_COUNT = 200,
    FUZZ_STEPS_PER_SEED = 24,
};

static uint64_t rng_state;
static char seq_buf[1 << 20];
static size_t seq_len;
static unsigned char *px_scratch;
static size_t px_scratch_cap;
static unsigned char *z_scratch;
static size_t z_scratch_cap;

static unsigned char *ensure_scratch(unsigned char **buf, size_t *cap, size_t need)
{
    if (need > *cap) {
        unsigned char *next = realloc(*buf, need);
        assert(next != NULL);
        *buf = next;
        *cap = need;
    }
    return *buf;
}

static uint32_t rnd(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return (uint32_t)(rng_state >> 16);
}

static int rn(int n)
{
    return (int)(rnd() % (uint32_t)n);
}

static void put_bytes(const char *s, size_t n)
{
    if (n < sizeof(seq_buf) - seq_len) {
        memcpy(seq_buf + seq_len, s, n);
        seq_len += n;
    }
}

static void put_str(const char *s)
{
    put_bytes(s, strlen(s));
}

static void append_fmt(char *dst, size_t cap, int *pos, const char *fmt, ...)
{
    if (*pos < 0 || (size_t)*pos >= cap)
        return;
    va_list ap;
    va_start(ap, fmt);
    int written = vsnprintf(dst + *pos, cap - (size_t)*pos, fmt, ap);
    va_end(ap);
    if (written < 0)
        return;
    if ((size_t)written >= cap - (size_t)*pos)
        *pos = (int)(cap - 1);
    else
        *pos += written;
}

static uint32_t edge_u32(void)
{
    static const uint32_t values[] = {
        0u, 1u, 2u, 3u, 4u, 5u, 63u, 64u, 65u, 255u, 256u, 4095u, 4096u, 4097u,
        65535u, 65536u, 65537u, 2147483647u, 2147483648u, 2147483649u,
        4294967294u, 4294967295u,
    };
    if (rn(3))
        return (uint32_t)rn(6);
    if (rn(8))
        return values[rn((int)(sizeof(values) / sizeof(values[0])))];
    return rnd();
}

static void put_b64(const unsigned char *d, size_t n)
{
    static const char lut[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (size_t i = 0; i < n; i += 3) {
        unsigned v = ((unsigned)d[i] << 16) |
                     (i + 1 < n ? (unsigned)d[i + 1] << 8 : 0u) |
                     (i + 2 < n ? (unsigned)d[i + 2] : 0u);
        char out[4] = {
            lut[(v >> 18) & 63u],
            lut[(v >> 12) & 63u],
            i + 1 < n ? lut[(v >> 6) & 63u] : '=',
            i + 2 < n ? lut[v & 63u] : '=',
        };
        put_bytes(out, 4);
    }
}

static void gen_kitty(void)
{
    static const char actions[] = "tTTTpppffaadddq";
    static const char dmodes[] = "aAiIcCpPqQrRxXyYzZnNfF";
    static const char keys[] = "crxywhXYzpCsv";

    char a = actions[rn((int)(sizeof(actions) - 1))];
    char k[256];
    int n = 0;
    append_fmt(k, sizeof(k), &n, "\033_Ga=%c", a);
    if (rn(10))
        append_fmt(k, sizeof(k), &n, rn(6) ? ",i=%u" : ",I=%u", (unsigned)(1 + rn(6)));
    if (rn(8))
        append_fmt(k, sizeof(k), &n, ",q=2");

    int fmt = rn(2) ? 32 : 24;
    int w = 1 + rn(4);
    int h = 1 + rn(4);
    int use_z = rn(4) == 0;
    if (rn(40) == 0) {
        w = 1 + rn(3000);
        h = 1 + rn(2500);
        use_z = 1;
    }
    if (a == 'd')
        append_fmt(k, sizeof(k), &n, ",d=%c", dmodes[rn((int)(sizeof(dmodes) - 1))]);

    int key_limit = (a == 't' || a == 'T' || a == 'f' || a == 'q') ? 11 : 13;
    for (int m = rn(5); m > 0; m--) {
        char key = keys[rn(key_limit)];
        char pat[4] = { ',', key, '=', 0 };
        if (memmem(k, (size_t)n, pat, 3))
            continue;
        if (key == 'z' && rn(2))
            append_fmt(k, sizeof(k), &n, ",z=%d", (int)edge_u32());
        else if (key == 'C')
            append_fmt(k, sizeof(k), &n, ",C=%d", rn(2));
        else
            append_fmt(k, sizeof(k), &n, ",%c=%u", key, edge_u32());
    }

    if (a == 't' || a == 'T' || a == 'f' || a == 'q') {
        size_t raw = (size_t)w * (size_t)h * (size_t)(fmt / 8);
        if (rn(20) == 0)
            raw += (size_t)rn(3);
        int pat = rn(4);
        append_fmt(k, sizeof(k), &n, ",f=%d,s=%d,v=%d%s;", fmt, w, h,
                   use_z ? ",o=z" : "");
        if (use_z) {
            /* DEFLATE's maximum compression ratio is 1032:1, so raw payloads
             * above 3.2 MB cannot fit in the 4096-byte base64 cap. Preserve the
             * exact PRNG draws without allocating or compressing doomed frames. */
            if (raw > 3200000u) {
                if (rn(20) == 0)
                    (void)rnd();
                return;
            }
            unsigned char *px = ensure_scratch(&px_scratch, &px_scratch_cap, raw + 1);
            if (pat == 0 || pat == 1) {
                memset(px, pat == 0 ? 0 : 255, raw);
            } else {
                for (size_t i = 0; i < raw; i++)
                    px[i] = (unsigned char)(i * 37u + (size_t)pat);
            }
            uLongf zn = compressBound((uLong)raw);
            unsigned char *zbuf = ensure_scratch(&z_scratch, &z_scratch_cap, (size_t)zn);
            if (compress2(zbuf, &zn, px, (uLong)raw, 6) == Z_OK) {
                if (rn(20) == 0 && zn > 4)
                    zbuf[rn((int)zn)] ^= 1u;
                if ((size_t)zn / 3u * 4u + 4u <= 4096u) {
                    put_bytes(k, (size_t)n);
                    put_b64(zbuf, (size_t)zn);
                    put_str("\033\\");
                }
            }
        } else if (raw / 3u * 4u + 4u <= 4096u) {
            unsigned char *px = ensure_scratch(&px_scratch, &px_scratch_cap, raw + 1);
            if (pat == 0 || pat == 1) {
                memset(px, pat == 0 ? 0 : 255, raw);
            } else {
                for (size_t i = 0; i < raw; i++)
                    px[i] = (unsigned char)(i * 37u + (size_t)pat);
            }
            put_bytes(k, (size_t)n);
            put_b64(px, raw);
            put_str("\033\\");
        }
    } else {
        put_bytes(k, (size_t)n);
        put_str("\033\\");
    }
}

static void gen_screen_op(void)
{
    char k[128];
    switch (rn(16)) {
    case 0:
        snprintf(k, sizeof(k), "\033[%d;%dH", 1 + rn(30), 1 + rn(100));
        break;
    case 1:
        snprintf(k, sizeof(k), "\033[%dJ", rn(4));
        break;
    case 2:
        snprintf(k, sizeof(k), "\033[%dK", rn(3));
        break;
    case 3:
        snprintf(k, sizeof(k), "\033[%d%c", 1 + rn(9), "XP@LMSTbAB"[rn(10)]);
        break;
    case 4:
        snprintf(k, sizeof(k), "text %d \r\n", rn(1000));
        break;
    case 5:
        snprintf(k, sizeof(k), "\033[?1049%c", rn(2) ? 'h' : 'l');
        break;
    case 6:
        snprintf(k, sizeof(k), "%s", rn(6) ? "\r\n\r\n\r\n" : "\033c");
        break;
    case 7:
        snprintf(k, sizeof(k), "\033[%d;%dr", 1 + rn(10), 10 + rn(20));
        break;
    case 8:
        snprintf(k, sizeof(k), "\033[r");
        break;
    case 9:
        snprintf(k, sizeof(k),
                 "\033P%d;%dq\"%d;%d;%d;%d#1;2;100;0;0!%d~-!%d@\033\\",
                 rn(10), rn(3), 1 + rn(3), 1 + rn(3), rn(400), rn(200),
                 1 + rn(300), 1 + rn(300));
        break;
    case 10:
        snprintf(k, sizeof(k), "\033[?80%c", rn(2) ? 'h' : 'l');
        break;
    case 11:
        snprintf(k, sizeof(k), "\033[?8452%c", rn(2) ? 'h' : 'l');
        break;
    case 12:
        snprintf(k, sizeof(k), "\033[?69h\033[%d;%ds", 1 + rn(20), 30 + rn(60));
        break;
    case 13:
        snprintf(k, sizeof(k), "\033[?69l");
        break;
    case 14:
        snprintf(k, sizeof(k), "\033[%d;%d;%d;%d$%c",
                 1 + rn(9), 1 + rn(20), 10 + rn(20), 30 + rn(50), "z{"[rn(2)]);
        break;
    default:
        snprintf(k, sizeof(k), "\033[2J\033[3J\033[H");
        break;
    }
    put_str(k);
}

static void check_public_state(struct wsap_vtcore *term)
{
    /* Hold the terminal lock because the PTY worker can feed echoed replies concurrently. */
    wsap_vtcore_lock(term);
    struct wsap_vtcore_vector2i sz = wsap_vtcore_size(term);
    struct wsap_vtcore_scrollback sb = wsap_vtcore_scrollback(term);
    assert(sz.x > 0 && sz.y > 0);
    assert(sb.offset >= 0 && sb.offset <= sb.total);
    wsap_vtcore_unlock(term);
}

int main(void)
{
    const wui_tk_vec2i canvas = { .x = 800, .y = 480 };
    struct test_app app;
    test_app_init(&app, "/bin/cat", canvas);
    wui_tk_yasl_window *win = test_terminal_window(app.app);
    assert(win && app_tabs_new(win));
    wui_tk_surface_resize(wui_tk_yasl_ui_surface(win), canvas);
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(win));
    struct terminal *terminal = app_tabs_active(win);
    terminal_commit_geometry(terminal);
    struct wsap_vtcore *term = terminal_session(terminal)->term;
    struct wsap_vtcore_vector2i base_grid = wsap_vtcore_size(term);

    wui_tk_framebuffer fb = {
        .size = canvas,
        .pixels = calloc((size_t)canvas.x * (size_t)canvas.y, sizeof(uint32_t)),
    };
    assert(fb.pixels);

    for (uint64_t seed = FUZZ_SEED_START;
         seed < FUZZ_SEED_START + FUZZ_SEED_COUNT; seed++) {
        rng_state = seed * UINT64_C(0x9E3779B97F4A7C15) + 77u;
        if (!rng_state)
            rng_state = 1u;
        for (int i = 0; i < 8; i++)
            (void)rnd();

        assert(wsap_vtcore_resize(term, base_grid));
        assert(wsap_vtcore_feed(term, "\033c", 2, 0));
        uint64_t now = 1000;

        for (int step = 0; step < FUZZ_STEPS_PER_SEED; step++) {
            seq_len = 0;
            for (int k = 1 + rn(6); k > 0; k--) {
                if (rn(3))
                    gen_kitty();
                else
                    gen_screen_op();
            }
            assert(wsap_vtcore_feed(term, seq_buf, seq_len, 0));
            check_public_state(term);

            int op = rn(12);
            if (op == 0) {
                (void)wsap_vtcore_resize(term, (struct wsap_vtcore_vector2i){
                    .x = 1 + rn(120), .y = 1 + rn(40),
                });
            } else if (op == 1) {
                wsap_vtcore_scroll(term, rn(40) - 15);
            } else if (op == 2) {
                wsap_vtcore_set_cell_pixels(term, (struct wsap_vtcore_vector2i){
                    .x = 1 + rn(40), .y = 1 + rn(60),
                });
            }
            (void)terminal_graphics_next_ms(terminal, now);

            if (rn(3) == 0) {
                now += (uint64_t)rn(300);
                terminal_prepare(terminal, now);
                struct terminal_frame_source source;
                if (terminal_frame_source(terminal, now, &source)) {
                    struct terminal_frame grid;
                    terminal_frame_init(&grid, source.snapshot, false);
                    render_draw(app.app->renderer, &fb, &(struct render_frame){
                        .grid = { .frame = &grid, .font = source.font, .rect = source.rect },
                        .graphics = source.graphics.above_text,
                        .behind_text = source.graphics.behind_text,
                        .behind_cells = source.graphics.behind_cells,
                    });
                }
                check_public_state(term);
            }
        }
    }

    free(px_scratch);
    free(z_scratch);
    free(fb.pixels);
    wui_tk_yasl_window_close(win);
    test_app_fini(&app);
    return 0;
}
