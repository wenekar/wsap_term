#define _GNU_SOURCE

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include "helpers/app_fixture.h"
#include "app/tabs/tabs.h"
#include "helpers/terminal_window.h"
#include "session/session.h"
#include "terminal/internal.h"
#include "terminal/terminal.h"
#include <wui_tk/css.h>
#include <wui_tk/geom.h>
#include <wui_tk/host_yasl.h>
#include <wui_tk/input.h>
#include <wui_tk/view.h>

static int scroll_pipe[2];
static wui_tk_yasl_window *test_window;

static void feed(struct wsap_vtcore *term, const char *bytes)
{
    assert(wsap_vtcore_feed(term, bytes, strlen(bytes), 0));
}

static void expect_bytes(const char *want, size_t len)
{
    char got[4096];
    assert(len <= sizeof(got));
    size_t off = 0;
    while (off < len) {
        ssize_t n = read(scroll_pipe[0], got + off, len - off);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        assert(n == -1 && (errno == EAGAIN || errno == EINTR));
        if (n < 0 && errno == EINTR)
            continue;
        break;
    }
    assert(off == len);
    assert(!memcmp(got, want, len));
    char extra[1];
    assert(read(scroll_pipe[0], extra, sizeof(extra)) == -1 && errno == EAGAIN);
}

static void expect_no_bytes(void)
{
    char extra[1];
    assert(read(scroll_pipe[0], extra, sizeof(extra)) == -1 && errno == EAGAIN);
}

static void scroll(int lines, float delta)
{
    wui_tk_rect2i view = terminal_view_rect(app_tabs_active(test_window));
    assert(view.width > 0 && view.height > 0);
    wui_tk_vec2i pos = {
        .x = view.x + view.width / 2,
        .y = view.y + view.height / 2,
    };
    struct wui_tk_surface *surface = wui_tk_yasl_ui_surface(test_window);
    wui_tk_surface_prepare(surface);
    wui_tk_ui_event event = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_SCROLL,
        .pos = pos,
        .button = lines >= 0 ? WUI_TK_POINTER_WHEEL_UP
                             : WUI_TK_POINTER_WHEEL_DOWN,
        .scroll_lines = lines,
        .scroll_delta = delta,
    }, wui_tk_yasl_window_frame_time_ms(test_window));
    assert(wui_tk_surface_dispatch(surface, &event));
}

static void expect_arrows(char key, unsigned lines)
{
    char want[4096];
    assert(lines * 3 <= sizeof(want));
    for (unsigned i = 0; i < lines; i++) {
        want[i * 3] = '\033';
        want[i * 3 + 1] = '[';
        want[i * 3 + 2] = key;
    }
    expect_bytes(want, (size_t)lines * 3);
}

/* Mode 1007 sends a cursor key for each wheel line. A large line count is
 * split into chunks and is not truncated. */
int main(void)
{
    struct test_app app;
    test_app_init(&app, "/bin/cat", (wui_tk_vec2i){ .x = 800, .y = 480 });
    wui_tk_yasl_window *w = test_terminal_window(app.app);
    assert(w);
    test_window = w;
    struct wui_tk_surface *surface = wui_tk_yasl_ui_surface(w);
    wui_tk_surface_set_scale(surface, (wui_tk_css_scale_ctx){
        .dpi_scale = 1.0f, .cell_w = 8.0f, .cell_h = 16.0f,
    });
    wui_tk_surface_resize(surface, (wui_tk_vec2i){ .x = 800, .y = 480 });
    assert(app_tabs_new(w));
    struct session *session = terminal_session(app_tabs_active(w));
    assert(session);

    assert(pipe(scroll_pipe) == 0);
    for (int i = 0; i < 2; i++)
        assert(fcntl(scroll_pipe[i], F_SETFL,
                     fcntl(scroll_pipe[i], F_GETFL) | O_NONBLOCK) == 0);
    assert(session_write_queue_bind(&session->input_writer, session->loop,
                                    scroll_pipe[1]));

    feed(session->term, "\033[?1049h\033[?1007h");

    scroll(30, 0.0f);
    expect_arrows('A', 30);
    scroll(-30, 0.0f);
    expect_arrows('B', 30);
    scroll(1000, 0.0f);
    expect_arrows('A', 1000);
    scroll(-1000, 0.0f);
    expect_arrows('B', 1000);

    scroll(0, 25.5f);
    expect_arrows('A', 25);
    scroll(0, 0.5f);
    expect_arrows('A', 1);
    scroll(0, -30.5f);
    expect_arrows('B', 30);
    scroll(0, -0.5f);
    expect_arrows('B', 1);

    feed(session->term, "\033[?1007l");
    scroll(30, 0.0f);
    expect_no_bytes();

    wui_tk_yasl_window_close(w);
    test_app_fini(&app);
    close(scroll_pipe[0]);
    close(scroll_pipe[1]);
    return 0;
}
