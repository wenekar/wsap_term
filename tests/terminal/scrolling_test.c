#define _GNU_SOURCE

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "helpers/app_fixture.h"
#include "helpers/session_test.h"
#include "app/tabs/tabs.h"
#include "helpers/terminal_window.h"
#include "session/session.h"
#include "terminal/internal.h"
#include "terminal/terminal.h"
#include <wui_tk/css.h>
#include <wui_tk/geom.h>
#include <wui_tk/host_yasl.h>
#include <wui_tk/host_yasl_testing.h>
#include <wui_tk/input.h>
#include <wui_tk/view.h>
#include <wui_tk/widgets.h>
#include <yasl/yasl.h>

static int scroll_pipe[2];
static wui_tk_yasl_window *test_window;
static int failures;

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

static size_t read_pipe(char *buf, size_t cap)
{
    return test_read_nonblock(scroll_pipe[0], buf, cap);
}

static void drain_pipe(void)
{
    test_drain_nonblock(scroll_pipe[0]);
}

static void print_escaped(const char *buf, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)buf[i];
        if (c == '\033')
            fputs("\\x1b", stderr);
        else if (c >= 0x20 && c < 0x7f)
            fputc(c, stderr);
        else
            fprintf(stderr, "\\x%02x", c);
    }
}

static bool check_pipe_eq(const char *name, const char *want, size_t want_len)
{
    char got[4096];
    size_t got_len = read_pipe(got, sizeof(got));
    if (got_len == want_len && !memcmp(got, want, want_len))
        return true;
    fprintf(stderr, "FAIL %s: got \"", name);
    print_escaped(got, got_len);
    fprintf(stderr, "\" (%zu bytes), want \"", got_len);
    print_escaped(want, want_len);
    fprintf(stderr, "\" (%zu bytes)\n", want_len);
    failures++;
    return false;
}

static bool check_pipe_suffix(const char *name, const char *want, size_t want_len)
{
    char got[4096];
    size_t got_len = read_pipe(got, sizeof(got));
    if (got_len >= want_len && !memcmp(got + got_len - want_len, want, want_len))
        return true;
    fprintf(stderr, "FAIL %s: got \"", name);
    print_escaped(got, got_len);
    fprintf(stderr, "\" (%zu bytes), want suffix \"", got_len);
    print_escaped(want, want_len);
    fprintf(stderr, "\" (%zu bytes)\n", want_len);
    failures++;
    return false;
}

static void pointer_send(wui_tk_pointer_kind kind, int x, int y,
                         uint32_t button, uint32_t mods)
{
    wui_tk_rect2i view = terminal_view_rect(app_tabs_active(test_window));
    struct wui_tk_surface *surface = wui_tk_yasl_ui_surface(test_window);
    wui_tk_surface_prepare(surface);
    wui_tk_ui_event event = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = kind,
        .pos = { .x = view.x + x, .y = view.y + y },
        .button = button,
        .mods = mods,
    }, wui_tk_yasl_window_frame_time_ms(test_window));
    wui_tk_surface_dispatch(surface, &event);
}

static void scroll_at_notches(int x, int y, uint32_t button, int lines,
                              float delta, bool notches)
{
    wui_tk_rect2i view = terminal_view_rect(app_tabs_active(test_window));
    struct wui_tk_surface *surface = wui_tk_yasl_ui_surface(test_window);
    wui_tk_surface_prepare(surface);
    wui_tk_ui_event event = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_SCROLL,
        .pos = { .x = view.x + x, .y = view.y + y },
        .button = button,
        .scroll_lines = lines,
        .scroll_delta = delta,
        .notches = notches,
    }, wui_tk_yasl_window_frame_time_ms(test_window));
    assert(wui_tk_surface_dispatch(surface, &event));
}

static bool scroll_px(float x, float y)
{
    wui_tk_rect2i view = terminal_view_rect(app_tabs_active(test_window));
    struct wui_tk_surface *surface = wui_tk_yasl_ui_surface(test_window);
    wui_tk_surface_prepare(surface);
    wui_tk_ui_event event = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_SCROLL,
        .pos = { .x = view.x + 3, .y = view.y + 4 },
        .scroll_x = x,
        .scroll_y = y,
        .scroll_is_distance = true,
    }, wui_tk_yasl_window_frame_time_ms(test_window));
    return wui_tk_surface_dispatch(surface, &event);
}

static void scroll_at(int x, int y, uint32_t button, int lines, float delta)
{
    scroll_at_notches(x, y, button, lines, delta, false);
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
    pointer_send(kind, x, y, WUI_TK_POINTER_BUTTON_PRIMARY, 0);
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

static void wait_for_autoscroll_stop(struct session *session,
                                     const struct terminal *content)
{
    uint64_t end = yasl_time_ns() + UINT64_C(5000000000);
    while (content->view.autoscroll_timer) {
        assert(yasl_time_ns() < end);
        assert(yasl_loop_step(session->loop, 100) >= 0);
    }
}

/* A selection drag that holds the pointer outside the view keeps scrolling
 * and selecting without more pointer events. */
static void drag_outside_scrolls_test(struct session *session)
{
    struct terminal *content = app_tabs_active(test_window);
    char line[16];
    for (int i = 0; i < 100; i++) {
        snprintf(line, sizeof(line), "line%03d\r\n", i);
        feed(session->term, line);
    }
    int total = wsap_vtcore_scrollback(session->term).total;
    int height = terminal_view_rect(content).height;
    assert(total > 50 && view_offset(session) == 0);

    drag(WUI_TK_POINTER_PRESS, 1, height / 2);
    drag(WUI_TK_POINTER_MOTION, 1, height / 3);
    assert(content->view.autoscroll_timer == 0);
    assert(view_offset(session) == 0);

    /* Far enough outside the view to step a full page per tick. */
    drag(WUI_TK_POINTER_MOTION, 1, -1000);
    wait_for_offset(session, total);
    char *text = wsap_vtcore_selection_text(session->term);
    assert(text && !strncmp(text, "line000\nline001\n", 16));
    wsap_vtcore_text_free(text);

    /* The steps end at the oldest line, and a drag to the other side starts
     * them again. */
    wait_for_autoscroll_stop(session, content);
    drag(WUI_TK_POINTER_MOTION, 1, height + 1000);
    wait_for_offset(session, 0);

    /* A pointer that returns to the view stops the steps. */
    drag(WUI_TK_POINTER_MOTION, 1, -1);
    wait_for_offset(session, 1);
    drag(WUI_TK_POINTER_MOTION, 1, height / 2);
    int offset = view_offset(session);
    wait_for_autoscroll_stop(session, content);
    assert(view_offset(session) == offset);

    /* A release outside the view stops the steps and keeps the selection. */
    drag(WUI_TK_POINTER_MOTION, 1, -1);
    wait_for_offset(session, offset + 1);
    drag(WUI_TK_POINTER_RELEASE, 1, -1);
    offset = view_offset(session);
    wait_for_autoscroll_stop(session, content);
    assert(view_offset(session) == offset);
    assert(wsap_vtcore_has_selection(session->term));

    /* A drag that loses the pointer capture stops too. */
    drag(WUI_TK_POINTER_PRESS, 1, height / 2);
    drag(WUI_TK_POINTER_MOTION, 1, -1);
    wui_tk_surface_cancel_capture(wui_tk_yasl_ui_surface(test_window));
    wait_for_autoscroll_stop(session, content);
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

/* input-7: a drag that leaves the grid keeps sending clamped motion and release. */
static void drag_outside_reports_clamped_test(struct session *session)
{
    struct terminal *content = app_tabs_active(test_window);
    const wui_tk_grid_cell_metrics *met = terminal_font_metrics(content);
    struct wsap_vtcore_vector2i size = wsap_vtcore_size(session->term);
    assert(size.x > 4 && size.y > 4 && met->cell_w > 0 && met->cell_h > 0);
    int in_x = (size.x / 2) * met->cell_w + met->cell_w / 2;
    int in_y = (size.y / 2) * met->cell_h + met->cell_h / 2;
    int out_x = size.x * met->cell_w + 50;
    int row = size.y / 2 + 1;

    drain_pipe();
    feed(session->term, "\033[?1002h\033[?1006h");
    pointer_send(WUI_TK_POINTER_PRESS, in_x, in_y, WUI_TK_POINTER_BUTTON_PRIMARY, 0);
    pointer_send(WUI_TK_POINTER_MOTION, out_x, in_y, WUI_TK_POINTER_BUTTON_PRIMARY, 0);
    pointer_send(WUI_TK_POINTER_RELEASE, out_x, in_y, WUI_TK_POINTER_BUTTON_PRIMARY, 0);

    char want[128];
    int n = snprintf(want, sizeof(want), "\033[<32;%d;%dM\033[<0;%d;%dm",
                     size.x, row, size.x, row);
    check_pipe_suffix("input-7 drag-outside-clamped", want, (size_t)n);

    pointer_send(WUI_TK_POINTER_LEAVE, out_x, in_y, WUI_TK_POINTER_BUTTON_NONE, 0);
    feed(session->term, "\033[?1002l\033[?1006l");
    drain_pipe();
}

/* input-8: mode 1003+1006 suppresses same-cell motion; mode 1016 reports every pixel move. */
static void motion_coalesced_per_cell_test(struct session *session)
{
    struct terminal *content = app_tabs_active(test_window);
    const wui_tk_grid_cell_metrics *met = terminal_font_metrics(content);
    assert(met->cell_w >= 4 && met->cell_h > 0);
    int x0 = 2 * met->cell_w + 1;
    int y0 = 2 * met->cell_h + 1;
    char want[128];
    int n;

    drain_pipe();
    feed(session->term, "\033[?1003h\033[?1006h");
    pointer_send(WUI_TK_POINTER_LEAVE, 0, 0, WUI_TK_POINTER_BUTTON_NONE, 0);
    drain_pipe();

    pointer_send(WUI_TK_POINTER_MOTION, x0, y0, WUI_TK_POINTER_BUTTON_NONE, 0);
    n = snprintf(want, sizeof(want), "\033[<35;3;3M");
    check_pipe_eq("input-8 1006-first-motion", want, (size_t)n);

    pointer_send(WUI_TK_POINTER_MOTION, x0 + 1, y0, WUI_TK_POINTER_BUTTON_NONE, 0);
    check_pipe_eq("input-8 1006-same-cell-suppressed", "", 0);

    pointer_send(WUI_TK_POINTER_MOTION, x0 + met->cell_w, y0, WUI_TK_POINTER_BUTTON_NONE, 0);
    n = snprintf(want, sizeof(want), "\033[<35;4;3M");
    check_pipe_eq("input-8 1006-next-cell-motion", want, (size_t)n);

    feed(session->term, "\033[?1006l\033[?1016h");
    pointer_send(WUI_TK_POINTER_LEAVE, 0, 0, WUI_TK_POINTER_BUTTON_NONE, 0);
    drain_pipe();

    pointer_send(WUI_TK_POINTER_MOTION, x0, y0, WUI_TK_POINTER_BUTTON_NONE, 0);
    n = snprintf(want, sizeof(want), "\033[<35;%d;%dM", x0 + 1, y0 + 1);
    check_pipe_eq("input-8 1016-first-motion", want, (size_t)n);

    pointer_send(WUI_TK_POINTER_MOTION, x0 + 1, y0, WUI_TK_POINTER_BUTTON_NONE, 0);
    n = snprintf(want, sizeof(want), "\033[<35;%d;%dM", x0 + 2, y0 + 1);
    check_pipe_eq("input-8 1016-same-cell-motion", want, (size_t)n);

    pointer_send(WUI_TK_POINTER_LEAVE, 0, 0, WUI_TK_POINTER_BUTTON_NONE, 0);
    feed(session->term, "\033[?1003l\033[?1016l");
    drain_pipe();
}

/* input-9: horizontal scroll deltas accumulate; multi-line vertical deltas emit one report per line. */
static void scroll_wheel_accumulates_and_expands_test(struct session *session)
{
    struct terminal *content = app_tabs_active(test_window);
    const wui_tk_grid_cell_metrics *met = terminal_font_metrics(content);
    struct wsap_vtcore_vector2i size = wsap_vtcore_size(session->term);
    int cx = size.x / 2;
    int cy = size.y / 2;
    int x = cx * met->cell_w + 1;
    int y = cy * met->cell_h + 1;
    char want[192];
    int n;

    drain_pipe();
    feed(session->term, "\033[?1002h\033[?1006h");

    scroll_at(x, y, WUI_TK_POINTER_WHEEL_RIGHT, 0, 0.5f);
    check_pipe_eq("input-9 horiz-first-half", "", 0);

    scroll_at(x, y, WUI_TK_POINTER_WHEEL_RIGHT, 0, 0.5f);
    n = snprintf(want, sizeof(want), "\033[<67;%d;%dM", cx + 1, cy + 1);
    check_pipe_eq("input-9 horiz-second-half", want, (size_t)n);

    scroll_at(x, y, WUI_TK_POINTER_WHEEL_UP, 0, 3.0f);
    n = snprintf(want, sizeof(want),
                 "\033[<64;%d;%dM\033[<64;%d;%dM\033[<64;%d;%dM",
                 cx + 1, cy + 1, cx + 1, cy + 1, cx + 1, cy + 1);
    check_pipe_eq("input-9 vert-three-lines", want, (size_t)n);

    feed(session->term, "\033[?1002l\033[?1006l");
    drain_pipe();
}

static void scroll_distance_test(struct session *session)
{
    const wui_tk_grid_cell_metrics *met = terminal_font_metrics(app_tabs_active(test_window));
    float cw = met->cell_w, ch = met->cell_h;
    wsap_vtcore_scroll_to(session->term, 0);
    assert(scroll_px(0, -ch / 2));
    assert(scroll_px(2 * ch, ch / 2));
    assert(view_offset(session) == 0);
    assert(scroll_px(0, ch / 2));
    assert(view_offset(session) == 1);
    assert(!scroll_px(2 * cw, 0));
    assert(view_offset(session) == 1);
    assert(scroll_px(0, -ch));
    assert(view_offset(session) == 0);

    for (int i = 0; i < met->cell_h; i++)
        assert(scroll_px(0, 1.0f));
    assert(view_offset(session) == 1);
    assert(scroll_px(0, -ch));

    /* A partial history row cannot complete a cursor key on the alternate screen. */
    assert(scroll_px(0, ch / 2));
    feed(session->term, "\033[?1049h\033[?1007h");
    drain_pipe();
    assert(scroll_px(2 * cw, ch / 2));
    expect_no_bytes();
    assert(scroll_px(0, ch / 2));
    expect_arrows('A', 1);

    feed(session->term, "\033[?1000h\033[?1016h");
    assert(scroll_px(-cw / 2, -ch / 2));
    expect_no_bytes();
    assert(scroll_px(-cw / 2, -ch / 2));
    static const char diagonal[] = "\033[<66;4;5M\033[<65;4;5M";
    expect_bytes(diagonal, sizeof(diagonal) - 1);
    feed(session->term, "\033[?1000l\033[?1016l\033[?1049l");
}

/* input-10: Shift + right click opens the context menu while mode 1000 is enabled. */
static void shift_right_click_opens_menu_test(struct session *session)
{
    struct terminal *content = app_tabs_active(test_window);
    const wui_tk_grid_cell_metrics *met = terminal_font_metrics(content);
    int x = 2 * met->cell_w + 1;
    int y = 2 * met->cell_h + 1;

    drain_pipe();
    feed(session->term, "\033[?1000h\033[?1006h");

    /* Update window modifier state the same way native input does. */
    wui_tk_yasl_window_native_input(test_window, &(struct yasl_event){
        .type = YASL_EVENT_KEY,
        .action = YASL_KEY_PRESS,
        .mods = YASL_MOD_SHIFT,
        .key = { .key = YASL_KEY_LEFT_SHIFT, .text_input = YASL_KEY_TEXT_NONE },
    });
    test_drain_native_queue(test_window);

    pointer_send(WUI_TK_POINTER_PRESS, x, y, WUI_TK_POINTER_BUTTON_SECONDARY,
                 WUI_TK_INPUT_MOD_SHIFT);
    wui_tk_menu *menu = wui_tk_yasl_ui_menu(test_window);
    if (!menu || !wui_tk_menu_is_open(menu)) {
        fprintf(stderr, "FAIL input-10 shift-right-click-menu: context menu did not open under mode 1000\n");
        failures++;
    }
    check_pipe_eq("input-10 shift-right-click-no-mouse-report", "", 0);

    wui_tk_yasl_menu_close(test_window);
    wui_tk_yasl_window_native_input(test_window, &(struct yasl_event){
        .type = YASL_EVENT_KEY,
        .action = YASL_KEY_RELEASE,
        .mods = 0,
        .key = { .key = YASL_KEY_LEFT_SHIFT, .text_input = YASL_KEY_TEXT_NONE },
    });
    test_drain_native_queue(test_window);
    feed(session->term, "\033[?1000l\033[?1006l");
    drain_pipe();
}

/* input-11: a new session enables alternate scroll (mode 1007) by default. */
static void default_alternate_scroll_test(struct session *session)
{
    drain_pipe();
    feed(session->term, "\033[?1007$p");
    static const char want[] = "\033[?1007;1$y";
    check_pipe_eq("input-11 default-mode-1007", want, sizeof(want) - 1);
}

/* input-11: wheel notches multiply history and mode 1007 steps by 3, while
 * mouse reports and touchpad scrolls keep a 1:1 step ratio. */
static void wheel_notches_test(struct session *session)
{
    struct terminal *content = app_tabs_active(test_window);
    const wui_tk_grid_cell_metrics *met = terminal_font_metrics(content);
    struct wsap_vtcore_vector2i size = wsap_vtcore_size(session->term);
    int cx = size.x / 2;
    int cy = size.y / 2;
    int x = cx * met->cell_w + 1;
    int y = cy * met->cell_h + 1;

    assert(wsap_vtcore_scrollback(session->term).total >= 4);
    wsap_vtcore_scroll_to(session->term, 0);

    scroll_at_notches(x, y, WUI_TK_POINTER_WHEEL_UP, 0, 1.0f, true);
    assert(view_offset(session) == 3);
    scroll_at_notches(x, y, WUI_TK_POINTER_WHEEL_UP, 0, 1.0f, false);
    assert(view_offset(session) == 4);
    scroll_at_notches(x, y, WUI_TK_POINTER_WHEEL_DOWN, -1, 0.0f, true);
    assert(view_offset(session) == 1);
    scroll_at_notches(x, y, WUI_TK_POINTER_WHEEL_DOWN, -1, 0.0f, false);
    assert(view_offset(session) == 0);

    drain_pipe();
    feed(session->term, "\033[?1049h");
    scroll_at_notches(x, y, WUI_TK_POINTER_WHEEL_UP, 0, 1.0f, true);
    expect_arrows('A', 3);

    feed(session->term, "\033[?1000h\033[?1006h");
    drain_pipe();
    scroll_at_notches(x, y, WUI_TK_POINTER_WHEEL_UP, 0, 1.0f, true);
    char want[64];
    int n = snprintf(want, sizeof(want), "\033[<64;%d;%dM", cx + 1, cy + 1);
    check_pipe_eq("input-11 notch-mode-1000-single-report", want, (size_t)n);

    feed(session->term, "\033[?1000l\033[?1006l\033[?1049l");
    wsap_vtcore_scroll_to(session->term, 0);
    drain_pipe();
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

    test_session_bind_pipe(session, scroll_pipe);

    default_alternate_scroll_test(session);
    wheel_notches_test(session);
    drag_outside_reports_clamped_test(session);
    motion_coalesced_per_cell_test(session);
    scroll_wheel_accumulates_and_expands_test(session);
    scroll_distance_test(session);
    shift_right_click_opens_menu_test(session);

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
    return failures ? 1 : 0;
}
