#define _GNU_SOURCE

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <zlib.h>

#include "app/tabs/tabs.h"
#include <wui_tk/font.h>
#include <wui_tk/grid.h>
#include "helpers/app_fixture.h"
#include "helpers/terminal_window.h"
#include "session/session.h"
#include "terminal/graphics.h"
#include "terminal/render/term_frame.h"
#include "terminal/render/term_render.h"
#include "terminal/terminal.h"
#include <wui_tk/geom.h>
#include <wui_tk/host_yasl.h>
#include <wui_tk/view.h>

static void feedn(struct wsap_vtcore *term, const char *s, size_t n)
{
    assert(wsap_vtcore_feed(term, s, n, 0));
}

static void feed(struct wsap_vtcore *term, const char *s)
{
    feedn(term, s, strlen(s));
}

static size_t read_replies(int fd, char *buf, size_t cap)
{
    size_t used = 0;
    while (used + 1 < cap) {
        ssize_t n = read(fd, buf + used, cap - 1 - used);
        if (n > 0) {
            used += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        assert(n < 0 && errno == EAGAIN);
        break;
    }
    buf[used] = '\0';
    return used;
}

static void drain_replies(int fd)
{
    char scratch[512];
    while (read_replies(fd, scratch, sizeof(scratch)) == sizeof(scratch) - 1)
        ;
}

static char *encode_b64(const unsigned char *in, size_t n, size_t *out_len)
{
    static const char lut[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char *out = malloc(((n + 2) / 3) * 4 + 1);
    assert(out);
    char *p = out;
    for (size_t i = 0; i < n; i += 3) {
        unsigned v = ((unsigned)in[i] << 16) |
                     (i + 1 < n ? (unsigned)in[i + 1] << 8 : 0u) |
                     (i + 2 < n ? (unsigned)in[i + 2] : 0u);
        *p++ = lut[(v >> 18) & 63u];
        *p++ = lut[(v >> 12) & 63u];
        *p++ = i + 1 < n ? lut[(v >> 6) & 63u] : '=';
        *p++ = i + 2 < n ? lut[v & 63u] : '=';
    }
    *p = '\0';
    *out_len = (size_t)(p - out);
    return out;
}

static void send_zlib_chunks(struct wsap_vtcore *term, const char *keys,
                             int w, int h, const char *b64, size_t b64_len)
{
    for (size_t at = 0; at < b64_len; at += 4096) {
        size_t piece = b64_len - at < 4096 ? b64_len - at : 4096;
        int more = at + piece < b64_len ? 1 : 0;
        char head[160];
        int hn = at == 0
            ? snprintf(head, sizeof(head), "\033_G%s,f=32,o=z,s=%d,v=%d,m=%d;",
                       keys, w, h, more)
            : snprintf(head, sizeof(head), "\033_Gm=%d;", more);
        assert(hn > 0 && (size_t)hn < sizeof(head));
        feedn(term, head, (size_t)hn);
        feedn(term, b64 + at, piece);
        feedn(term, "\033\\", 2);
    }
}

static bool case_enabled(const char *only, const char *name)
{
    return !only || strcmp(only, name) == 0;
}

static wui_tk_rect2i paint(struct test_app *app, struct terminal *terminal,
                            wui_tk_framebuffer *fb)
{
    struct terminal_frame_source source;
    assert(terminal_frame_source(terminal, 0, &source));
    struct terminal_frame grid;
    terminal_frame_init(&grid, source.snapshot, false);
    render_draw(app->app->renderer, fb, &(struct render_frame){
        .grid = {.frame = &grid, .font = source.font, .rect = source.rect},
        .graphics = source.graphics.above_text,
        .behind_text = source.graphics.behind_text,
        .behind_cells = source.graphics.behind_cells,
    });
    return source.rect;
}

static wui_tk_rect2i paint_at(struct test_app *app, struct terminal *terminal,
                               wui_tk_framebuffer *fb, uint64_t now_ms)
{
    terminal_prepare(terminal, now_ms);
    return paint(app, terminal, fb);
}

/* Finds the first pixel of `color` in the grid area. */
static bool has_color(const wui_tk_framebuffer *fb, wui_tk_rect2i grid, uint32_t color)
{
    for (int y = grid.y; y < grid.y + grid.height; y++)
        for (int x = grid.x; x < grid.x + grid.width; x++)
            if (fb->pixels[(size_t)y * (size_t)fb->size.x + (size_t)x] == color)
                return true;
    return false;
}

static uint32_t pixel(const wui_tk_framebuffer *fb, wui_tk_rect2i grid, int x, int y)
{
    wui_tk_vec2i pos = {.x = grid.x + x, .y = grid.y + y};
    assert(pos.x >= 0 && pos.x < fb->size.x && pos.y >= 0 && pos.y < fb->size.y);
    return fb->pixels[(size_t)pos.y * (size_t)fb->size.x + (size_t)pos.x];
}

int main(void)
{
    const wui_tk_vec2i canvas = {.x = 800, .y = 480};
    struct test_app app;
    test_app_init(&app, "/bin/cat", canvas);
    wui_tk_yasl_window *win = test_terminal_window(app.app);
    assert(win && app_tabs_new(win));
    wui_tk_surface_resize(wui_tk_yasl_ui_surface(win), canvas);
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(win));
    struct terminal *terminal = app_tabs_active(win);
    terminal_commit_geometry(terminal);
    struct wsap_vtcore *term = terminal_session(terminal)->term;
    wui_tk_grid_cell_metrics fm;
    assert(wui_tk_grid_get_cell_metrics(app.app->fonts, terminal_font(terminal), &fm) == WUI_TK_OK);
    int cw = fm.cell_w, ch = fm.cell_h;
    wui_tk_framebuffer_history history = {0};
    wui_tk_framebuffer fb = {
        .size = canvas, .history = &history,
        .pixels = calloc((size_t)canvas.x * (size_t)canvas.y, sizeof(uint32_t)),
    };
    assert(fb.pixels);
    struct wsap_vtcore_vector2i size = wsap_vtcore_size(term);
    char bottom[96];

    /* Synchronized output (mode 2026) renders placements captured when the
     * frame opened until the frame ends or resets. */
    {
        const uint32_t old_px = 0xFFFF0000u, next_px = 0xFF00FF00u;
        feed(term, "\033[?2026h\033[2;2H\033_Ga=T,f=24,s=1,v=1,i=7,c=1,r=1,C=1,q=2;/wAA\033\\");
        wui_tk_rect2i held = paint(&app, terminal, &fb);
        assert(!has_color(&fb, held, old_px));
        feed(term, "\033[?2026l");
        held = paint(&app, terminal, &fb);
        assert(pixel(&fb, held, cw + cw / 2, ch + ch / 2) == old_px);
        feed(term, "\033[?2026h\033[1;1H\033[L");
        held = paint(&app, terminal, &fb);
        assert(pixel(&fb, held, cw + cw / 2, ch + ch / 2) == old_px &&
               pixel(&fb, held, cw + cw / 2, 2 * ch + ch / 2) != old_px);
        feed(term, "\033_Ga=d,d=I,i=7,q=2\033\\"
                   "\033[2;2H\033_Ga=T,f=24,s=1,v=1,i=8,c=1,r=1,C=1,q=2;AP8A\033\\");
        held = paint(&app, terminal, &fb);
        assert(pixel(&fb, held, cw + cw / 2, ch + ch / 2) == old_px &&
               !has_color(&fb, held, next_px));
        feed(term, "\033[?1049h");
        held = paint(&app, terminal, &fb);
        assert(pixel(&fb, held, cw + cw / 2, ch + ch / 2) == old_px);
        feed(term, "\033[?1049l\033[?2026l");
        held = paint(&app, terminal, &fb);
        assert(pixel(&fb, held, cw + cw / 2, ch + ch / 2) == next_px &&
               !has_color(&fb, held, old_px));
        /* Closing and reopening a synchronized frame in one write retains the
         * completed frame's placements. */
        feed(term, "\033[?2026h\033[2J\033_Ga=d,d=A,q=2\033\\"
                   "\033[4;3H\033_Ga=T,f=24,s=1,v=1,i=9,c=1,r=1,C=1,q=2;/wAA\033\\"
                   "\033[?2026l\033[?2026h\033[2J\033_Ga=d,d=A,q=2\033\\");
        held = paint(&app, terminal, &fb);
        assert(pixel(&fb, held, 2 * cw + cw / 2, 3 * ch + ch / 2) == old_px &&
               !has_color(&fb, held, next_px));
        feed(term, "\033c");
        held = paint(&app, terminal, &fb);
        assert(!has_color(&fb, held, old_px));
    }

    /* The first scrollback line can have ID zero. Scrolling away from
     * the live frame must not discard its placements. */
    feed(term, "\033[2;2H\033_Ga=T,f=24,s=1,v=1,C=1,q=2;/wAA\033\\"
               "\033[3;2H\033P7;1q#1;2;0;100;0!4~\033\\");
    snprintf(bottom, sizeof bottom, "\033[%d;1H\r\nline\r\nline\r\nline\r\n", size.y);
    feed(term, bottom);
    wui_tk_rect2i grid = paint(&app, terminal, &fb);
    assert(pixel(&fb, grid, cw, ch) != 0xFFFF0000u);
    wsap_vtcore_scroll_to(term, 4);
    grid = paint(&app, terminal, &fb);
    assert(has_color(&fb, grid, 0xFFFF0000u));
    assert(has_color(&fb, grid, 0xFF00FF00u));
    feed(term, "\033[3J");
    grid = paint(&app, terminal, &fb);
    assert(!has_color(&fb, grid, 0xFFFF0000u));
    feed(term, "\033c");

    feed(term, "\033[2;2H\033_Ga=T,f=100,i=7,C=1,q=2;"
         "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAIAAACQd1PeAAAADElEQVR4nGP4z8AAAAMBAQDJ/pLvAAAAAElFTkSuQmCC\033\\"
         "\033[3;2H\033P7;1q#1;2;0;100;0!4~\033\\");
    grid = paint(&app, terminal, &fb);
    assert(pixel(&fb, grid, cw, ch) == 0xFFFF0000u);
    assert(pixel(&fb, grid, cw + 3, 2 * ch + 5) == 0xFF00FF00u);
    assert(pixel(&fb, grid, cw + 4, 2 * ch + 5) != 0xFF00FF00u);

    session_resize(terminal_session(terminal), (wui_tk_vec2i){.x = size.x - 1, .y = size.y});
    grid = paint(&app, terminal, &fb);
    assert(pixel(&fb, grid, cw, ch) == 0xFFFF0000u);
    assert(pixel(&fb, grid, cw, 2 * ch) == 0xFF00FF00u);

    /* Scrolling carries both images with their rows. The alternate screen
     * hides them without touching the normal screen's images. */
    feed(term, "\033[1S\033[?1049h");
    grid = paint(&app, terminal, &fb);
    assert(pixel(&fb, grid, cw, 0) != 0xFFFF0000u);
    feed(term, "\033[?1049l");
    grid = paint(&app, terminal, &fb);
    assert(pixel(&fb, grid, cw, 0) == 0xFFFF0000u);
    assert(pixel(&fb, grid, cw, ch) == 0xFF00FF00u);

    feed(term, "\033_Ga=d,d=I,i=7,q=2\033\\");
    grid = paint(&app, terminal, &fb);
    assert(pixel(&fb, grid, cw, 0) != 0xFFFF0000u);
    assert(pixel(&fb, grid, cw, ch) == 0xFF00FF00u);
    feed(term, "\033[2J");
    grid = paint(&app, terminal, &fb);
    assert(pixel(&fb, grid, cw, ch) != 0xFF00FF00u);

    /* A bitmap sent at the bottom makes room for its full height. */
    snprintf(bottom, sizeof bottom, "\033[%d;2H\033P0;2q\"1;1;4;%d#1;2;0;100;0!4~\033\\",
             size.y, ch + 2);
    feed(term, bottom);
    grid = paint(&app, terminal, &fb);
    assert(pixel(&fb, grid, cw, (size.y - 3) * ch) == 0xFF00FF00u);
    assert(wsap_vtcore_cursor(term).pos.y == size.y - 1);

    /* Deep placements sit behind a colored background. A regular negative
     * placement covers the background but leaves the glyph visible. */
    feed(term, "\033c\033[?25l\033[38;2;0;0;255;48;2;0;255;0mX \033[0m"
               "\033[H\033_Ga=T,f=24,s=1,v=1,c=1,z=-1,C=1,q=2;/wAA\033\\"
               "\033[1;2H\033_Ga=T,f=24,s=1,v=1,c=1,z=-2147483648,C=1,q=2;/wAA\033\\");
    grid = paint(&app, terminal, &fb);
    int red = 0, ink = 0;
    for (int y = (ch - cw) / 2; y < (ch - cw) / 2 + cw; y++) {
        for (int x = 0; x < cw; x++) {
            uint32_t p = pixel(&fb, grid, x, y);
            red += p == 0xFFFF0000u;
            ink += (p & 255) > 0;
        }
    }
    assert(red > 0 && ink > 0);
    assert(pixel(&fb, grid, cw + cw / 2, ch / 2) == 0xFF00FF00u);

    /* Decompression must produce the exact advertised byte count. Erasing
     * just the middle cell must leave the two sides of the image visible. */
    feed(term, "\033c\033_Ga=T,f=24,s=3,v=1,o=z,c=3,C=1,q=2;eJz7z8DwH4wAEfcC/g==\033\\"
               "\033[1;2H\033[X"
               "\033[2;1H\033_Ga=T,f=100,o=z,S=69,C=1,q=2;"
               "eJzrDPBz5+WS4mJgYOD19HAJYmBgYARhDiYGBoYJ5cH3GBgYeDxdHEMq5iT/OH+AgYGZkZHh5L9J7xkYGBg8Xf1c1jklNAEAzm0QjQ==\033\\"
               "\033[3;1H\033_Ga=T,f=24,s=2,v=1,o=z,C=1,q=2;eJz7z8AAAAMAAQA=\033\\");
    grid = paint(&app, terminal, &fb);
    assert(pixel(&fb, grid, 0, 0) == 0xFFFF0000u);
    assert(pixel(&fb, grid, cw, 0) != 0xFFFF0000u);
    assert(pixel(&fb, grid, 2 * cw, 0) == 0xFFFF0000u);
    assert(pixel(&fb, grid, 0, ch) == 0xFFFF0000u);
    assert(pixel(&fb, grid, 0, 2 * ch) != 0xFFFF0000u);

    feed(term, "\033c\033[3;3H\033[?80h\033P7;1q#1;2;0;100;0!4~\033\\");
    grid = paint(&app, terminal, &fb);
    assert(pixel(&fb, grid, 0, 0) == 0xFF00FF00u);
    assert(wsap_vtcore_cursor(term).pos.y == 2 && wsap_vtcore_cursor(term).pos.x == 2);

    /* Animation: the base frame is red, the second frame green. Playback
     * advances on the app clock and stops when it runs out of loops.
     * q=2 suppresses the replies. The tty would echo them into the grid at
     * an arbitrary later time. */
    feed(term, "\033c\033_Ga=T,f=24,s=1,v=1,i=60,z=40,c=1,C=1,q=2;/wAA\033\\"
               "\033_Ga=f,f=24,i=60,s=1,v=1,z=40,q=2;AP8A\033\\"
               "\033_Ga=a,i=60,z=40,s=3,v=3,q=2\033\\");
    grid = paint_at(&app, terminal, &fb, 1000);
    assert(pixel(&fb, grid, 0, 0) == 0xFFFF0000u);
    grid = paint_at(&app, terminal, &fb, 1045);
    assert(pixel(&fb, grid, 0, 0) == 0xFF00FF00u);
    grid = paint_at(&app, terminal, &fb, 1200);
    assert(pixel(&fb, grid, 0, 0) == 0xFFFF0000u);

    /* Overwriting cells with spaces on the alternate screen clears only those
     * SIXEL cells, whereas writing text over a negative-z Kitty placement
     * leaves the Kitty image visible behind the text. */
    feed(term, "\033c\033[?1049h\033[?25l"
               "\033[2;2H\033P7;1q#1;2;0;100;0!40~\033\\"
               "\033[2;2H  ");
    grid = paint(&app, terminal, &fb);
    assert(pixel(&fb, grid, cw, ch) != 0xFF00FF00u);
    assert(pixel(&fb, grid, cw * 3, ch) == 0xFF00FF00u);

    feed(term, "\033[2;2H\033[2K"
               "\033[1;1H\033_Ga=T,f=24,s=1,v=1,c=2,z=-1,C=1,q=2;/wAA\033\\"
               "\033[1;1H  ");
    grid = paint(&app, terminal, &fb);
    assert(pixel(&fb, grid, 0, 0) == 0xFFFF0000u);

    /* Deleting by image_number resolves the allocated image ID. */
    feed(term, "\033[3;1H\033_Ga=T,f=24,s=1,v=1,I=12,C=1,q=2;/wAA\033\\");
    grid = paint(&app, terminal, &fb);
    assert(pixel(&fb, grid, 0, 2 * ch) == 0xFFFF0000u);
    feed(term, "\033_Ga=d,d=I,I=12,q=2\033\\");
    grid = paint(&app, terminal, &fb);
    assert(pixel(&fb, grid, 0, 2 * ch) != 0xFFFF0000u);

    int reply_fds[2];
    assert(pipe(reply_fds) == 0);
    for (int i = 0; i < 2; i++) {
        assert(fcntl(reply_fds[i], F_SETFD, FD_CLOEXEC) == 0);
        assert(fcntl(reply_fds[i], F_SETFL,
                     fcntl(reply_fds[i], F_GETFL) | O_NONBLOCK) == 0);
    }
    struct session *session = terminal_session(terminal);
    assert(session_write_queue_bind(&session->input_writer, session->loop,
                                    reply_fds[1]));

    const char *only = getenv("WSAP_GRAPHICS_CASE");
    int failures = 0;

    /* Earlier checks ended on the alternate screen; return to the main screen
     * before placing new test images. */
    feed(term, "\033[?1049l");

    if (case_enabled(only, "boundary-15")) {
        /* Clear placements with lowercase d=a instead of RIS so named animated
         * images stay stored while checking animation protocol behavior. */
        feed(term, "\033_Ga=d,d=a,q=2\033\\\033[H\033[?25l"
                   "\033_Ga=T,f=24,s=1,v=1,i=80,c=1,C=1,q=2;/wAA\033\\"
                   "\033_Ga=f,i=80,f=32,s=1,v=1,c=1,z=1000,q=2;AAAAAA==\033\\"
                   "\033_Ga=a,i=80,c=2,q=2\033\\");
        grid = paint_at(&app, terminal, &fb, 4000);
        if (pixel(&fb, grid, 0, 0) != 0xFFFF0000u) {
            fprintf(stderr,
                    "FAIL boundary-15 compose-over-frame-1: pixel=%08x expected=ffff0000\n",
                    pixel(&fb, grid, 0, 0));
            failures++;
        }

        feed(term, "\033_Ga=d,d=a,q=2\033\\\033[H"
                   "\033_Ga=T,f=24,s=1,v=1,i=81,c=1,C=1,q=2;/wAA\033\\"
                   "\033_Ga=f,i=81,f=24,s=1,v=1,z=1000,q=2;AP8A\033\\"
                   "\033_Ga=f,i=81,f=32,s=1,v=1,c=2,z=1000,q=2;AAAAAA==\033\\"
                   "\033_Ga=a,i=81,c=3,q=2\033\\");
        grid = paint_at(&app, terminal, &fb, 4100);
        if (pixel(&fb, grid, 0, 0) != 0xFF00FF00u) {
            fprintf(stderr,
                    "FAIL boundary-15 compose-over-frame-2: pixel=%08x expected=ff00ff00\n",
                    pixel(&fb, grid, 0, 0));
            failures++;
        }

        /* Omitting z on a=f requests the protocol default gap of 40 ms. */
        feed(term, "\033_Ga=d,d=a,q=2\033\\\033[H"
                   "\033_Ga=T,f=24,s=1,v=1,i=82,c=1,C=1,q=2;/wAA\033\\"
                   "\033_Ga=f,i=82,f=24,s=1,v=1,q=2;AP8A\033\\"
                   "\033_Ga=a,i=82,r=1,z=40,q=2\033\\"
                   "\033_Ga=a,i=82,c=2,s=3,v=1,q=2\033\\");
        grid = paint_at(&app, terminal, &fb, 5000);
        uint32_t at_5000 = pixel(&fb, grid, 0, 0);
        uint64_t next_5000 = terminal_graphics_next_ms(terminal, 5000);
        grid = paint_at(&app, terminal, &fb, 5020);
        uint32_t at_5020 = pixel(&fb, grid, 0, 0);
        grid = paint_at(&app, terminal, &fb, 5045);
        uint32_t at_5045 = pixel(&fb, grid, 0, 0);
        if (at_5000 != 0xFF00FF00u || next_5000 != 5040 ||
            at_5020 != 0xFF00FF00u || at_5045 != 0xFFFF0000u) {
            fprintf(stderr,
                    "FAIL boundary-15 default-40ms-gap: at5000=%08x next=%llu at5020=%08x at5045=%08x\n",
                    at_5000, (unsigned long long)next_5000, at_5020, at_5045);
            failures++;
        }
        feed(term, "\033_Ga=a,i=82,s=1,q=2\033\\");

        feed(term, "\033_Ga=d,d=a,q=2\033\\\033[H"
                   "\033_Ga=T,f=24,s=1,v=1,i=83,c=1,C=1,q=2;/wAA\033\\"
                   "\033_Ga=f,i=83,f=24,s=1,v=1,z=1000,q=2;AP8A\033\\"
                   "\033_Ga=a,i=83,c=2,q=2\033\\");
        grid = paint_at(&app, terminal, &fb, 5200);
        assert(pixel(&fb, grid, 0, 0) == 0xFF00FF00u);
        feed(term, "\033_Ga=d,d=f,i=83,r=2,q=2\033\\");
        grid = paint_at(&app, terminal, &fb, 5216);
        if (pixel(&fb, grid, 0, 0) != 0xFFFF0000u) {
            fprintf(stderr,
                    "FAIL boundary-15 delete-frame: pixel=%08x expected=ffff0000\n",
                    pixel(&fb, grid, 0, 0));
            failures++;
        }

        feed(term, "\033_Ga=d,d=a,q=2\033\\\033[H"
                   "\033_Ga=T,f=24,s=1,v=1,I=90,c=1,C=1,q=2;/wAA\033\\");
        grid = paint_at(&app, terminal, &fb, 5300);
        assert(pixel(&fb, grid, 0, 0) == 0xFFFF0000u);
        feed(term, "\033_Ga=d,d=n,I=90,q=2\033\\");
        grid = paint_at(&app, terminal, &fb, 5316);
        if (pixel(&fb, grid, 0, 0) == 0xFFFF0000u) {
            fprintf(stderr, "FAIL boundary-15 delete-by-number-soft (d=n): placement remained visible\n");
            failures++;
        }
        feed(term, "\033_Ga=p,I=90,c=1,C=1,q=2\033\\");
        grid = paint_at(&app, terminal, &fb, 5332);
        if (pixel(&fb, grid, 0, 0) != 0xFFFF0000u) {
            fprintf(stderr, "FAIL boundary-15 delete-by-number-soft (d=n): image data was discarded\n");
            failures++;
        }
        feed(term, "\033_Ga=d,d=N,I=90,q=2\033\\");
        grid = paint_at(&app, terminal, &fb, 5348);
        if (pixel(&fb, grid, 0, 0) == 0xFFFF0000u) {
            fprintf(stderr, "FAIL boundary-15 delete-by-number-hard (d=N): placement remained visible\n");
            failures++;
        }
        feed(term, "\033_Ga=p,I=90,c=1,C=1,q=2\033\\");
        grid = paint_at(&app, terminal, &fb, 5364);
        if (pixel(&fb, grid, 0, 0) == 0xFFFF0000u) {
            fprintf(stderr, "FAIL boundary-15 delete-by-number-hard (d=N): image data survived hard delete\n");
            failures++;
        }
    }

    if (case_enabled(only, "boundary-16")) {
        feed(term, "\033_Ga=d,d=a,q=2\033\\\033[H\033[?25l"
                   "\033_Ga=T,f=24,s=1,v=1,i=84,c=1,C=1,q=2;/wAA\033\\"
                   "\033_Ga=f,i=84,f=24,s=1,v=1,z=100,q=2;AP8A\033\\"
                   "\033_Ga=a,i=84,r=1,z=100,q=2\033\\"
                   "\033_Ga=a,i=84,s=3,v=1,q=2\033\\");
        grid = paint_at(&app, terminal, &fb, 6000);
        uint64_t visible_next = terminal_graphics_next_ms(terminal, 6000);
        if (visible_next <= 6000 || visible_next > 6100) {
            fprintf(stderr,
                    "FAIL boundary-16 visible-deadline: next=%llu (expected in (6000, 6100])\n",
                    (unsigned long long)visible_next);
            failures++;
        }
        feed(term, "\033[?1049h");
        grid = paint_at(&app, terminal, &fb, 6016);
        uint64_t hidden_next = terminal_graphics_next_ms(terminal, 6016);
        if (hidden_next != 0) {
            fprintf(stderr,
                    "FAIL boundary-16 hidden-alt-screen: next=%llu (expected 0)\n",
                    (unsigned long long)hidden_next);
            failures++;
        }
        feed(term, "\033[?1049l");
        grid = paint_at(&app, terminal, &fb, 6200);
        uint64_t restored_next = terminal_graphics_next_ms(terminal, 6200);
        if (restored_next <= 6200 || restored_next > 6300) {
            fprintf(stderr,
                    "FAIL boundary-16 restored-main-screen: next=%llu (expected in (6200, 6300])\n",
                    (unsigned long long)restored_next);
            failures++;
        }
        feed(term, "\033_Ga=a,i=84,s=1,q=2\033\\");
    }

    if (case_enabled(only, "boundary-2-quota")) {
        const int dim = 2048;
        const size_t frame_bytes = (size_t)dim * (size_t)dim * 4u;
        unsigned char *zeros = calloc(1, frame_bytes);
        assert(zeros);
        uLongf zlen = compressBound((uLong)frame_bytes);
        unsigned char *zbuf = malloc((size_t)zlen);
        assert(zbuf);
        assert(compress2(zbuf, &zlen, zeros, (uLong)frame_bytes, 1) == Z_OK);
        free(zeros);
        size_t b64_len = 0;
        char *b64 = encode_b64(zbuf, (size_t)zlen, &b64_len);
        free(zbuf);

        drain_replies(reply_fds[0]);
        send_zlib_chunks(term, "a=t,i=73", dim, dim, b64, b64_len);
        char reply[256];
        (void)read_replies(reply_fds[0], reply, sizeof(reply));
        assert(strstr(reply, ";OK") != NULL);
        size_t decoded_total = frame_bytes;
        bool got_enospc = false;

        for (int f = 0; f < 6; f++) {
            drain_replies(reply_fds[0]);
            send_zlib_chunks(term, "a=f,i=73", dim, dim, b64, b64_len);
            (void)read_replies(reply_fds[0], reply, sizeof(reply));
            if (strstr(reply, "ENOSPC") != NULL) {
                got_enospc = true;
                break;
            }
            assert(strstr(reply, ";OK") != NULL);
            decoded_total += frame_bytes;
        }
        free(b64);

        if (!got_enospc || decoded_total > (64u << 20)) {
            fprintf(stderr,
                    "FAIL boundary-2 frame-quota: got_enospc=%d decoded_total=%zu MiB (limit 64 MiB)\n",
                    got_enospc ? 1 : 0, decoded_total >> 20);
            failures++;
        }
    }

    if (case_enabled(only, "boundary-1")) {
        static const uint32_t oob_1frame[] = {
            2u, 2147483648u, 4000000000u, 4294967295u,
        };
        feed(term, "\033_Ga=d,d=a,q=2\033\\\033[H\033[?25l"
                   "\033_Ga=T,f=24,s=1,v=1,i=70,c=1,C=1,q=2;/wAA\033\\");
        uint64_t t_ms = 7000;
        for (size_t i = 0; i < sizeof(oob_1frame) / sizeof(oob_1frame[0]); i++) {
            uint32_t v = oob_1frame[i];
            char seq[128];
            char reply[256];
            const char *const forms[] = {
                "\033_Ga=a,i=70,r=%u,z=77\033\\",
                "\033_Ga=a,i=70,c=%u\033\\",
                "\033_Ga=a,i=70,c=%u,z=77\033\\",
                "\033_Ga=f,i=70,c=%u,f=32,s=1,v=1;AAAAAA==\033\\",
            };
            for (size_t j = 0; j < sizeof(forms) / sizeof(forms[0]); j++) {
                drain_replies(reply_fds[0]);
                snprintf(seq, sizeof(seq), forms[j], v);
                feed(term, seq);
                (void)read_replies(reply_fds[0], reply, sizeof(reply));
                if (!strstr(reply, "ENOENT")) {
                    fprintf(stderr,
                            "FAIL boundary-1 form=%zu val=%u: reply=\"%s\" (expected ENOENT)\n",
                            j, v, reply);
                    failures++;
                }
                t_ms += 16;
                grid = paint_at(&app, terminal, &fb, t_ms);
                (void)terminal_graphics_next_ms(terminal, t_ms);
                if (pixel(&fb, grid, 0, 0) != 0xFFFF0000u) {
                    fprintf(stderr,
                            "FAIL boundary-1 form=%zu val=%u: pixel=%08x expected=ffff0000\n",
                            j, v, pixel(&fb, grid, 0, 0));
                    failures++;
                }
            }
        }

        static const uint32_t oob_2frame[] = {
            3u, 2147483648u, 4000000000u, 4294967295u,
        };
        feed(term, "\033_Ga=d,d=a,q=2\033\\\033[H"
                   "\033_Ga=T,f=24,s=1,v=1,i=75,c=1,C=1,q=2;/wAA\033\\"
                   "\033_Ga=f,i=75,f=24,s=1,v=1,z=1000,q=2;AP8A\033\\"
                   "\033_Ga=a,i=75,r=1,z=1000,q=2\033\\"
                   "\033_Ga=a,i=75,s=3,v=1,q=2\033\\");
        for (size_t i = 0; i < sizeof(oob_2frame) / sizeof(oob_2frame[0]); i++) {
            uint32_t v = oob_2frame[i];
            char seq[128];
            char reply[256];
            drain_replies(reply_fds[0]);
            snprintf(seq, sizeof(seq), "\033_Ga=a,i=75,s=3,v=1,c=%u\033\\", v);
            feed(term, seq);
            (void)read_replies(reply_fds[0], reply, sizeof(reply));
            if (!strstr(reply, "ENOENT")) {
                fprintf(stderr,
                        "FAIL boundary-1 playing-c val=%u: reply=\"%s\" (expected ENOENT)\n",
                        v, reply);
                failures++;
            }
            t_ms += 16;
            (void)terminal_graphics_next_ms(terminal, t_ms);
            grid = paint_at(&app, terminal, &fb, t_ms);
            if (pixel(&fb, grid, 0, 0) != 0xFFFF0000u) {
                fprintf(stderr,
                        "FAIL boundary-1 playing-c val=%u: pixel=%08x expected=ffff0000\n",
                        v, pixel(&fb, grid, 0, 0));
                failures++;
            }
        }
    }

    if (case_enabled(only, "boundary-2-underflow")) {
        static const char *const cleanup_seqs[] = {
            "\033_Ga=T,f=24,s=1,v=1,i=71,c=1,C=1,q=2;AP8A\033\\",
            "\033_Ga=d,d=I,i=71,q=2\033\\",
            "\033_Ga=d,d=A,q=2\033\\",
            "\033c",
        };
        for (size_t i = 0; i < sizeof(cleanup_seqs) / sizeof(cleanup_seqs[0]); i++) {
            /* Use a 2x1 (8-byte) extra frame followed by a 1x1 (4-byte) image
             * so an unaccounted frame subtraction stays wrapped past the quota. */
            feed(term, "\033c\033[?25l"
                       "\033_Ga=T,f=32,s=2,v=1,i=71,c=1,C=1,q=2;AAAAAAAAAAA=\033\\"
                       "\033_Ga=f,f=32,s=2,v=1,i=71,q=2;AAAAAAAAAAA=\033\\");
            feed(term, cleanup_seqs[i]);
            feed(term, "\033[H\033_Ga=T,f=24,s=1,v=1,i=72,c=1,C=1,q=2;/wAA\033\\");
            grid = paint_at(&app, terminal, &fb, 8000 + (uint64_t)i * 16u);
            if (pixel(&fb, grid, 0, 0) != 0xFFFF0000u) {
                fprintf(stderr,
                        "FAIL boundary-2 underflow-step=%zu: pixel=%08x expected=ffff0000\n",
                        i, pixel(&fb, grid, 0, 0));
                failures++;
            }
        }
    }

    if (history.destroy)
        history.destroy(history.data);
    free(fb.pixels);
    wui_tk_yasl_window_close(win);
    test_app_fini(&app);
    close(reply_fds[0]);
    close(reply_fds[1]);
    return failures ? 1 : 0;
}
