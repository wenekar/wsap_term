#define _GNU_SOURCE

#include <assert.h>
#include <signal.h>
#include <stdalign.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "helpers/session_test.h"
#include "session/session.h"
#include "yasl/yasl.h"
#include <wui_tk/types.h>

static volatile sig_atomic_t watchdog_pgid;

static void on_alarm(int sig)
{
    (void)sig;
    pid_t pgid = (pid_t)watchdog_pgid;
    if (pgid > 0)
        kill(-pgid, SIGKILL);
    static const char msg[] =
        "FAIL boundary-4(a): session_fini() exceeded 2000 ms watchdog\n";
    (void)!write(STDERR_FILENO, msg, sizeof(msg) - 1);
    _exit(1);
}

struct flood_state {
    struct yasl_loop *loop;
    struct session *tty_session;
    bool bg_done;
    bool bg_exited;
    uint64_t bg_exit_ms;
    bool tty_done;
    bool tty_got_title;
    uint64_t tty_title_ms;
    bool fini_warmed;
};

static void maybe_quit(struct flood_state *st)
{
    if (st->bg_done && st->tty_done && st->fini_warmed)
        yasl_loop_quit(st->loop);
}

static void on_bg_exited(void *ud)
{
    struct flood_state *st = ud;
    st->bg_exited = true;
    st->bg_exit_ms = test_session_now_ms();
    st->bg_done = true;
    maybe_quit(st);
}

static void on_tty_title(void *ud)
{
    struct flood_state *st = ud;
    const char *title = session_title(st->tty_session);
    if (title && strcmp(title, "FROM-TTY") == 0) {
        st->tty_got_title = true;
        st->tty_title_ms = test_session_now_ms();
        st->tty_done = true;
        maybe_quit(st);
    }
}

static void on_tty_exited(void *ud)
{
    struct flood_state *st = ud;
    st->tty_done = true;
    maybe_quit(st);
}

static uint64_t on_fini_warm(void *ud, uint64_t id, uint64_t interval_ns)
{
    (void)id;
    (void)interval_ns;
    struct flood_state *st = ud;
    st->fini_warmed = true;
    maybe_quit(st);
    return 0;
}

static uint64_t on_tty_deadline(void *ud, uint64_t id, uint64_t interval_ns)
{
    (void)id;
    (void)interval_ns;
    struct flood_state *st = ud;
    st->tty_done = true;
    maybe_quit(st);
    return 0;
}

int main(void)
{
    struct yasl_loop *loop = yasl_loop_create();
    assert(loop != NULL);
    assert(yasl_loop_watch_signals(loop, (const int[]){ SIGCHLD }, 1,
                                   test_session_on_signal, NULL) == 0);

    static alignas(64) struct session bg_s;
    static alignas(64) struct session tty_s;
    static alignas(64) struct session fini_s;
    static const struct session_host bg_host = { .exited = on_bg_exited };
    static const struct session_host tty_host = {
        .title = on_tty_title,
        .exited = on_tty_exited,
    };

    struct flood_state st = {
        .loop = loop,
        .tty_session = &tty_s,
    };

    /* Overlap the sleep/warmup windows of all three flood cases on one loop,
     * then run the bounded-timeout assertions before the session_fini watchdog. */
    uint64_t bg_start = test_session_now_ms();
    assert(session_init(&bg_s, loop, &(struct session_spec){
        .command = "/bin/sh -c '( trap \"\" HUP; exec yes \"$(printf \"\\033[2J\\033[H\\033[38;2;1;2;3mhello\\033[48;2;4;5;6mworld\\033[0m\")\" ) & sleep 0.1; exit 0'",
        .grid = { .x = 80, .y = 24 },
    }));
    pid_t bg_pgid = bg_s.pty.pid;
    session_set_host(&bg_s, &bg_host, &st);

    uint64_t tty_start = test_session_now_ms();
    assert(session_init(&tty_s, loop, &(struct session_spec){
        .command = "/bin/sh -c 'yes \"$(printf \"\\033[2J\\033[H\\033[38;2;1;2;3mhello\\033[48;2;4;5;6mworld\\033[0m\")\" & flood=$!; sleep 0.2; "
                   "printf \"\\033]2;FROM-TTY\\007\" > /dev/tty; sleep 2.5; "
                   "kill $flood 2>/dev/null'",
        .grid = { .x = 80, .y = 24 },
    }));
    pid_t tty_pgid = tty_s.pty.pid;
    session_set_host(&tty_s, &tty_host, &st);

    assert(session_init(&fini_s, loop, &(struct session_spec){
        .command = "/bin/sh -c 'exec yes \"$(printf \"\\033[2J\\033[H\\033[38;2;1;2;3mhello\\033[48;2;4;5;6mworld\\033[0m\")\"'",
        .grid = { .x = 80, .y = 24 },
    }));
    pid_t fini_pgid = fini_s.pty.pid;

    assert(yasl_loop_add_timer(loop, WUI_TK_MS_TO_NS(200), on_fini_warm, &st));
    assert(yasl_loop_add_timer(loop, WUI_TK_MS_TO_NS(1200), on_tty_deadline, &st));
    assert(yasl_loop_add_timer(loop, WUI_TK_MS_TO_NS(2000),
                               test_session_on_timeout, loop));
    assert(yasl_loop_run(loop) == 0);

    if (bg_pgid > 0)
        kill(-bg_pgid, SIGKILL);
    session_fini(&bg_s);
    if (tty_pgid > 0)
        kill(-tty_pgid, SIGKILL);
    session_fini(&tty_s);

    bool ok = true;
    uint64_t bg_elapsed = st.bg_exited ? (st.bg_exit_ms - bg_start) : 2000;
    if (!st.bg_exited || bg_elapsed > 2000) {
        fprintf(stderr,
                "FAIL boundary-4(b): exit callback did not arrive within 2000 ms "
                "(exited=%d, elapsed=%llu ms)\n",
                st.bg_exited ? 1 : 0, (unsigned long long)bg_elapsed);
        ok = false;
    }

    uint64_t tty_elapsed = st.tty_got_title ? (st.tty_title_ms - tty_start) : 1200;
    if (!st.tty_got_title || tty_elapsed > 1200) {
        fprintf(stderr,
                "FAIL boundary-4(c): /dev/tty title did not arrive within 1000 ms "
                "of write during stdout flood (got=%d, elapsed=%llu ms)\n",
                st.tty_got_title ? 1 : 0, (unsigned long long)tty_elapsed);
        ok = false;
    }

    struct sigaction sa = { .sa_handler = on_alarm };
    sigemptyset(&sa.sa_mask);
    struct sigaction prev = {0};
    watchdog_pgid = fini_pgid;
    assert(sigaction(SIGALRM, &sa, &prev) == 0);
    alarm(2);

    uint64_t close_start = test_session_now_ms();
    session_fini(&fini_s);
    uint64_t close_ms = test_session_now_ms() - close_start;

    alarm(0);
    watchdog_pgid = 0;
    assert(sigaction(SIGALRM, &prev, NULL) == 0);
    if (fini_pgid > 0)
        kill(-fini_pgid, SIGKILL);

    yasl_loop_unwatch_signals(loop);
    assert(yasl_loop_destroy(loop) == 0);

    if (close_ms > 1000) {
        fprintf(stderr,
                "FAIL boundary-4(a): session_fini() took %llu ms, expected <= 1000 ms\n",
                (unsigned long long)close_ms);
        ok = false;
    }

    return ok ? 0 : 1;
}
