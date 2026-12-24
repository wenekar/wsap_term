#define _GNU_SOURCE

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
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

static void drag(wui_tk_pointer_kind kind, int x, int y)
{
    wui_tk_rect2i view = terminal_view_rect(app_tabs_active(test_window));
    struct wui_tk_surface *surface = wui_tk_yasl_ui_surface(test_window);
    wui_tk_surface_prepare(surface);
    wui_tk_ui_event event = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = kind, .pos = { .x = view.x + x, .y = view.y + y },
    }, wui_tk_yasl_window_frame_time_ms(test_window));
    wui_tk_surface_dispatch(surface, &event);
}

static int view_offset(const struct session *session)
{
    return wsap_vtcore_scrollback(session->term).offset;
}

/* Runs the loop until the view offset reaches `offset`. */
static void wait_for_offset(struct session *session, int offset)
{
    uint64_t end = yasl_time_ns() + UINT64_C(10000000000);
    while (view_offset(session) != offset) {
        assert(yasl_time_ns() < end);
        assert(yasl_loop_step(session->loop, 100) >= 0);
    }
}

/* Runs the loop for `ms` milliseconds. */
static void run_loop(struct session *session, unsigned ms)
{
    uint64_t end = yasl_time_ns() + ms * UINT64_C(1000000);
    while (yasl_time_ns() < end)
        assert(yasl_loop_step(session->loop, 10) >= 0);
}

/* A selection drag that holds the pointer outside the view keeps scrolling
 * and selecting without more pointer events. */
static void drag_outside_scrolls_test(struct session *session)
{
    char line[16];
    for (int i = 0; i < 100; i++) {
        snprintf(line, sizeof(line), "line%03d\r\n", i);
        feed(session->term, line);
    }
    int total = wsap_vtcore_scrollback(session->term).total;
    int height = terminal_view_rect(app_tabs_active(test_window)).height;
    assert(total > 50 && view_offset(session) == 0);

    drag(WUI_TK_POINTER_PRESS, 1, height / 2);
    drag(WUI_TK_POINTER_MOTION, 1, height / 3);
    run_loop(session, 100);
    assert(view_offset(session) == 0);

    /* Far enough outside the view to step a full page per tick. */
    drag(WUI_TK_POINTER_MOTION, 1, -1000);
    wait_for_offset(session, total);
    char *text = wsap_vtcore_selection_text(session->term);
    assert(text && !strncmp(text, "line000\nline001\n", 16));
    wsap_vtcore_text_free(text);

    /* The steps end at the oldest line, and a drag to the other side starts
     * them again. */
    run_loop(session, 100);
    drag(WUI_TK_POINTER_MOTION, 1, height + 1000);
    wait_for_offset(session, 0);

    /* A pointer that returns to the view stops the steps. */
    drag(WUI_TK_POINTER_MOTION, 1, -1);
    wait_for_offset(session, 1);
    drag(WUI_TK_POINTER_MOTION, 1, height / 2);
    int offset = view_offset(session);
    run_loop(session, 100);
    assert(view_offset(session) == offset);

    /* A release outside the view stops the steps and keeps the selection. */
    drag(WUI_TK_POINTER_MOTION, 1, -1);
    wait_for_offset(session, offset + 1);
    drag(WUI_TK_POINTER_RELEASE, 1, -1);
    offset = view_offset(session);
    run_loop(session, 100);
    assert(view_offset(session) == offset);
    assert(wsap_vtcore_has_selection(session->term));

    /* A drag that loses the pointer capture stops too. */
    drag(WUI_TK_POINTER_PRESS, 1, height / 2);
    drag(WUI_TK_POINTER_MOTION, 1, -1);
    wui_tk_surface_cancel_capture(wui_tk_yasl_ui_surface(test_window));
    run_loop(session, 100);
    assert(view_offset(session) == offset);
    wsap_vtcore_select_clear(session->term);
    wsap_vtcore_scroll_to(session->term, 0);
}

/* Select All takes the scrollback and the screen, and the view stays. */
static void select_all_takes_the_scrollback_test(struct session *session)
{
    assert(wsap_vtcore_scrollback(session->term).total > 50);
    wsap_vtcore_scroll_to(session->term, 7);
    terminal_select_all(app_tabs_active(test_window));
    assert(view_offset(session) == 7);
    char *text = wsap_vtcore_selection_text(session->term);
    assert(text && !strncmp(text, "line000\n", 8) && strstr(text, "line099"));
    wsap_vtcore_text_free(text);
    wsap_vtcore_select_clear(session->term);
    wsap_vtcore_scroll_to(session->term, 0);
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

    drag_outside_scrolls_test(session);
    select_all_takes_the_scrollback_test(session);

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
