#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "helpers/app_fixture.h"
#include "helpers/terminal_window.h"
#include "session/session.h"
#include "terminal/internal.h"
#include <wui_tk/geom.h>
#include <wui_tk/host_yasl.h>
#include <wui_tk/host_yasl_testing.h>
#include <wui_tk/input.h>
#include <yasl/yasl.h>

static void write_file(const char *path, const char *content)
{
    FILE *f = fopen(path, "w");
    assert(f);
    int written = fputs(content, f);
    int closed = fclose(f);
    assert(written >= 0 && closed == 0);
}

static wui_tk_command_id lookup(wui_tk_yasl_window *w, uint32_t codepoint)
{
    wui_tk_input_key_event ev = { .codepoint = codepoint, .mods = WUI_TK_INPUT_MOD_CTRL };
    return wui_tk_keymap_lookup(wui_tk_yasl_window_keymap(w), &ev);
}

/* SIGUSR1 loads input.conf again in every open window. All windows then
 * have the new binding, and none keeps the binding of the old file. One
 * reload reads the file once, so no window can differ: a window that opens
 * after an edit and before the reload has the keymap of the open windows. */
static void test_reload_reaches_open_windows(const char *dir)
{
    char path[128];
    snprintf(path, sizeof(path), "%s/input.conf", dir);
    write_file(path, "ctrl+k = new_tab\n");
    assert(setenv("WUI_TK_INPUT_CONFIG", path, 1) == 0);
    wui_tk_input_config_init(NULL);

    struct test_app t;
    test_app_init(&t, "/bin/cat", (wui_tk_vec2i){ .x = 640, .y = 400 });
    wui_tk_yasl_window *one = test_terminal_window(t.app);
    wui_tk_yasl_window *two = test_terminal_window(t.app);
    assert(one && two);
    assert(lookup(one, 'k') == WUI_TK_COMMAND_NEW_TAB);
    assert(lookup(two, 'k') == WUI_TK_COMMAND_NEW_TAB);

    /* The file changes, and no reload runs yet. A new window gets the same
     * keymap as the open windows. */
    write_file(path, "ctrl+j = new_tab\n");
    wui_tk_yasl_window *three = test_terminal_window(t.app);
    assert(three);
    if (lookup(three, 'k') != WUI_TK_COMMAND_NEW_TAB ||
        lookup(three, 'j') != WUI_TK_COMMAND_NONE) {
        fprintf(stderr, "FAIL: a window that opens before the reload has "
                        "ctrl+j=%u ctrl+k=%u; the open windows have ctrl+k\n",
                lookup(three, 'j'), lookup(three, 'k'));
        exit(1);
    }

    assert(app_watch_signals(t.app));
    raise(SIGUSR1);
    uint64_t deadline = yasl_time_ns() + 2000000000ull;
    while (lookup(one, 'j') != WUI_TK_COMMAND_NEW_TAB &&
           yasl_time_ns() < deadline)
        assert(yasl_loop_step(t.app->loop, 20) >= 0);

    wui_tk_yasl_window *windows[] = { one, two, three };
    for (int i = 0; i < 3; i++) {
        if (lookup(windows[i], 'j') != WUI_TK_COMMAND_NEW_TAB ||
            lookup(windows[i], 'k') != WUI_TK_COMMAND_NONE ||
            wui_tk_yasl_window_keymap(windows[i])->n !=
                wui_tk_yasl_window_keymap(one)->n) {
            fprintf(stderr, "FAIL: after SIGUSR1 window %d has ctrl+j=%u "
                            "ctrl+k=%u; the file binds only ctrl+j\n",
                    i + 1, lookup(windows[i], 'j'), lookup(windows[i], 'k'));
            exit(1);
        }
    }
    /* A window that opens after the reload has the same app keymap. */
    wui_tk_yasl_window *four = test_terminal_window(t.app);
    assert(four);
    assert(wui_tk_yasl_window_keymap(four)->n ==
           wui_tk_yasl_window_keymap(one)->n);
    assert(lookup(four, 'j') == WUI_TK_COMMAND_NEW_TAB);

    wui_tk_yasl_window_close(four);
    wui_tk_yasl_window_close(three);
    wui_tk_yasl_window_close(two);
    wui_tk_yasl_window_close(one);
    test_app_fini(&t);
    unsetenv("WUI_TK_INPUT_CONFIG");
}

/* Routes the queued input of `w`. Returns the number of shortcut events for
 * command `id`. */
static int drain(wui_tk_yasl_window *w, wui_tk_command_id id)
{
    int runs = 0;
    wui_tk_input_event input;
    wui_tk_input_queue *q = wui_tk_yasl_window_input_queue(w);
    while (wui_tk_input_queue_take(q, &input)) {
        if (input.kind == WUI_TK_INPUT_KIND_SHORTCUT && input.shortcut.action == id)
            runs++;
        wui_tk_yasl_ui_test_route(w, &input);
        wui_tk_input_event_release(&input);
    }
    return runs;
}

/* Sends one key event. A non-NULL `text` is the committed text of the key,
 * as a layout that types a symbol with Alt gives it. */
static int send_key(wui_tk_yasl_window *w, enum yasl_key code, unsigned mods,
                    uint32_t label, const char *text, unsigned action,
                    wui_tk_command_id id)
{
    static uint64_t text_id;
    struct yasl_event event = {
        .type = YASL_EVENT_KEY, .action = action, .mods = mods,
        .key = {
            .key = code, .codepoint = label, .shifted = label,
            .text_input = text ? YASL_KEY_TEXT_COMMIT : YASL_KEY_TEXT_NONE,
            .text_id = text ? ++text_id : 0,
            .consumed_mods = text ? mods & YASL_MOD_ALT : 0,
        },
    };
    wui_tk_yasl_window_native_input(w, &event);
    if (text)
        wui_tk_yasl_window_native_input(w, &(struct yasl_event){
            .type = YASL_EVENT_TEXT, .text = text, .length = strlen(text),
            .ime = { .key_id = event.key.text_id },
        });
    return drain(w, id);
}

/* Sends SIGUSR1 and runs the loop until window `w` binds ctrl+`cp` to
 * command `id`, or two seconds pass. */
static void reload_until(struct app *a, wui_tk_yasl_window *w, uint32_t cp,
                         wui_tk_command_id id)
{
    raise(SIGUSR1);
    uint64_t deadline = yasl_time_ns() + 2000000000ull;
    while (lookup(w, cp) != id && yasl_time_ns() < deadline)
        assert(yasl_loop_step(a->loop, 20) >= 0);
    assert(lookup(w, cp) == id);
}

/* Asserts that the shell got no byte. */
static void expect_nothing(int fd)
{
    char buf[64];
    ssize_t n = read(fd, buf, sizeof(buf));
    if (n > 0) {
        fprintf(stderr, "FAIL: the shell got %zd bytes:", n);
        for (ssize_t i = 0; i < n; i++)
            fprintf(stderr, " %02x", (unsigned char)buf[i]);
        fputc('\n', stderr);
        exit(1);
    }
    assert(n == -1 && errno == EAGAIN);
}

/* A reload while a bound chord is down does not change the route of that
 * key. Its repeats keep running the command, and the shell gets no text and
 * no release. */
static void test_held_chord_across_reload(const char *dir)
{
    char path[128];
    snprintf(path, sizeof(path), "%s/held.conf", dir);
    write_file(path, "alt+8 = scroll_down\nf6 = scroll_up\nctrl+k = new_tab\n");
    assert(setenv("WUI_TK_INPUT_CONFIG", path, 1) == 0);
    wui_tk_input_config_init(NULL);

    struct test_app t;
    test_app_init(&t, "/bin/cat", (wui_tk_vec2i){ .x = 640, .y = 400 });
    assert(app_watch_signals(t.app));
    wui_tk_yasl_window *w = test_terminal_window(t.app);
    assert(w && app_tabs_new(w));
    struct session *session = terminal_session(app_tabs_active(w));
    int fds[2];
    assert(pipe(fds) == 0);
    for (int i = 0; i < 2; i++)
        assert(fcntl(fds[i], F_SETFL, fcntl(fds[i], F_GETFL) | O_NONBLOCK) == 0);
    assert(session_write_queue_bind(&session->input_writer, session->loop, fds[1]));

    /* The text chord alt+8 types '[' on a TR-Q layout. */
    assert(send_key(w, YASL_KEY_8, YASL_MOD_ALT, '8', "[", YASL_KEY_PRESS,
                    WUI_TK_COMMAND_SCROLL_DOWN) == 1);
    write_file(path, "alt+8 = scroll_down\nf6 = scroll_up\nctrl+j = new_tab\n");
    reload_until(t.app, w, 'j', WUI_TK_COMMAND_NEW_TAB);
    assert(send_key(w, YASL_KEY_8, YASL_MOD_ALT, '8', "[", YASL_KEY_REPEAT,
                    WUI_TK_COMMAND_SCROLL_DOWN) == 1);
    assert(send_key(w, YASL_KEY_8, YASL_MOD_ALT, '8', "[", YASL_KEY_REPEAT,
                    WUI_TK_COMMAND_SCROLL_DOWN) == 1);
    send_key(w, YASL_KEY_8, YASL_MOD_ALT, '8', NULL, YASL_KEY_RELEASE, 0);
    expect_nothing(fds[0]);

    /* In kitty mode 2 the shell gets key releases. F6 is bound at its
     * press, and the reload unbinds it. The shell gets no repeat and no
     * release of the key. */
    assert(wsap_vtcore_feed(session->term, "\033[>2u", 5, 0));
    assert(send_key(w, YASL_KEY_F6, 0, 0, NULL, YASL_KEY_PRESS,
                    WUI_TK_COMMAND_SCROLL_UP) == 1);
    write_file(path, "ctrl+k = new_tab\n");
    reload_until(t.app, w, 'k', WUI_TK_COMMAND_NEW_TAB);
    send_key(w, YASL_KEY_F6, 0, 0, NULL, YASL_KEY_REPEAT, 0);
    send_key(w, YASL_KEY_F6, 0, 0, NULL, YASL_KEY_RELEASE, 0);
    expect_nothing(fds[0]);

    wui_tk_yasl_window_close(w);
    test_app_fini(&t);
    close(fds[0]);
    unsetenv("WUI_TK_INPUT_CONFIG");
}

static bool f7_bound(wui_tk_yasl_window *w)
{
    wui_tk_input_key_event ev = { .key = WUI_TK_INPUT_KEY_F7 };
    return wui_tk_keymap_lookup(wui_tk_yasl_window_keymap(w), &ev) !=
           WUI_TK_COMMAND_NONE;
}

static void f7(wui_tk_yasl_window *w, unsigned action)
{
    wui_tk_yasl_window_native_input(w, &(struct yasl_event){
        .type = YASL_EVENT_KEY, .action = action,
        .key = { .key = YASL_KEY_F7, .text_input = YASL_KEY_TEXT_NONE },
    });
    wui_tk_input_event input;
    wui_tk_input_queue *q = wui_tk_yasl_window_input_queue(w);
    while (wui_tk_input_queue_take(q, &input)) {
        wui_tk_yasl_ui_test_route(w, &input);
        wui_tk_input_event_release(&input);
    }
}

static void expect_bytes(int fd, const char *want, const char *what)
{
    char got[64];
    ssize_t n = read(fd, got, sizeof(got));
    size_t len = strlen(want);
    bool ok = len ? n == (ssize_t)len && !memcmp(got, want, len) : n < 0;
    if (!ok) {
        fprintf(stderr, "FAIL: %s:", what);
        for (ssize_t i = 0; i < n; i++)
            fprintf(stderr, " %02x", (unsigned char)got[i]);
        fputc('\n', stderr);
        exit(1);
    }
}

/* F7 goes down unbound, so the shell gets the press. A reload binds F7
 * while it is held. The shell still gets the release, so it sees no stuck
 * key. The next press belongs to the binding. */
static void test_reload_keeps_held_key(const char *dir)
{
    char path[128];
    snprintf(path, sizeof(path), "%s/input.conf", dir);
    write_file(path, "ctrl+k = new_tab\n");
    assert(setenv("WUI_TK_INPUT_CONFIG", path, 1) == 0);
    wui_tk_input_config_init(NULL);

    struct test_app t;
    test_app_init(&t, "/bin/cat", (wui_tk_vec2i){ .x = 640, .y = 400 });
    wui_tk_yasl_window *w = test_terminal_window(t.app);
    assert(w && app_tabs_new(w));
    struct session *s = terminal_session(app_tabs_active(w));
    int fds[2];
    assert(pipe(fds) == 0);
    for (int i = 0; i < 2; i++)
        assert(fcntl(fds[i], F_SETFL, fcntl(fds[i], F_GETFL) | O_NONBLOCK) == 0);
    assert(session_write_queue_bind(&s->input_writer, s->loop, fds[1]));
    /* The kitty mode that reports releases. */
    assert(wsap_vtcore_feed(s->term, "\033[>2u", 5, 0));
    assert(!f7_bound(w));

    f7(w, YASL_KEY_PRESS);
    expect_bytes(fds[0], "\033[18;1~", "the shell gets the F7 press");
    write_file(path, "f7 = scroll_up\n");
    assert(app_watch_signals(t.app));
    raise(SIGUSR1);
    uint64_t deadline = yasl_time_ns() + 2000000000ull;
    while (!f7_bound(w) && yasl_time_ns() < deadline)
        assert(yasl_loop_step(t.app->loop, 20) >= 0);
    assert(f7_bound(w));
    f7(w, YASL_KEY_RELEASE);
    expect_bytes(fds[0], "\033[18;1:3~",
                 "the shell gets the F7 release after a reload binds F7");

    f7(w, YASL_KEY_PRESS);
    f7(w, YASL_KEY_RELEASE);
    expect_bytes(fds[0], "", "a bound F7 sends nothing to the shell");

    wui_tk_yasl_window_close(w);
    test_app_fini(&t);
    close(fds[0]);
    close(fds[1]);
    unsetenv("WUI_TK_INPUT_CONFIG");
}

int main(void)
{
    char dir[] = "/tmp/wsap-input-reload-XXXXXX";
    assert(mkdtemp(dir));
    test_reload_reaches_open_windows(dir);
    test_held_chord_across_reload(dir);
    test_reload_keeps_held_key(dir);
    char cleanup[160];
    snprintf(cleanup, sizeof(cleanup), "rm -rf '%s'", dir);
    assert(system(cleanup) == 0);
    puts("PASS: SIGUSR1 reloads input.conf in every open window");
    return 0;
}
