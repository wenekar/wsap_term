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

static void on_signal(void *ud, int signo)
{
    (void)ud;
    if (signo == SIGCHLD)
        session_reap_exited();
}

static uint64_t on_timeout(void *ud, uint64_t id, uint64_t interval_ns)
{
    (void)id;
    (void)interval_ns;
    yasl_loop_quit(ud);
    return 0;
}

static uint64_t now_ms(void)
{
    return yasl_time_ns() / UINT64_C(1000000);
}

struct exit_watch {
    struct yasl_loop *loop;
    bool exited;
    uint64_t exit_ms;
};

static void on_bg_exited(void *ud)
{
    struct exit_watch *w = ud;
    w->exited = true;
    w->exit_ms = now_ms();
    yasl_loop_quit(w->loop);
}

struct tty_watch {
    struct session *session;
    struct yasl_loop *loop;
    bool got_title;
    uint64_t title_ms;
};

static void on_tty_title(void *ud)
{
    struct tty_watch *w = ud;
    const char *title = session_title(w->session);
    if (title && strcmp(title, "FROM-TTY") == 0) {
        w->got_title = true;
        w->title_ms = now_ms();
        yasl_loop_quit(w->loop);
    }
}

static void on_tty_exited(void *ud)
{
    struct tty_watch *w = ud;
    yasl_loop_quit(w->loop);
}

static bool test_bg_flood_exit(void)
{
    struct yasl_loop *loop = yasl_loop_create();
    assert(loop);
    assert(yasl_loop_watch_signals(loop, (const int[]){ SIGCHLD }, 1,
                                   on_signal, NULL) == 0);

    static alignas(64) struct session s;
    static const struct session_host host = { .exited = on_bg_exited };
    struct exit_watch w = { .loop = loop };

    uint64_t start = now_ms();
    assert(session_init(&s, loop, &(struct session_spec){
        .command = "/bin/sh -c '( trap \"\" HUP; exec yes \"$(printf \"\\033[2J\\033[H\\033[38;2;1;2;3mhello\\033[48;2;4;5;6mworld\\033[0m\")\" ) & sleep 0.1; exit 0'",
        .grid = { .x = 80, .y = 24 },
    }));
    pid_t pgid = s.pty.pid;
    session_set_host(&s, &host, &w);
    assert(yasl_loop_add_timer(loop, WUI_TK_MS_TO_NS(2000), on_timeout, loop));
    assert(yasl_loop_run(loop) == 0);

    /* Stop the background flooder before session_fini so cleanup cannot hang
     * or leave an orphaned process after a failed or passing run. */
    if (pgid > 0)
        kill(-pgid, SIGKILL);
    session_fini(&s);
    yasl_loop_unwatch_signals(loop);
    assert(yasl_loop_destroy(loop) == 0);

    uint64_t elapsed = w.exited ? (w.exit_ms - start) : 2000;
    if (!w.exited || elapsed > 2000) {
        fprintf(stderr,
                "FAIL boundary-4(b): exit callback did not arrive within 2000 ms "
                "(exited=%d, elapsed=%llu ms)\n",
                w.exited ? 1 : 0, (unsigned long long)elapsed);
        return false;
    }
    return true;
}

static bool test_tty_title_during_flood(void)
{
    struct yasl_loop *loop = yasl_loop_create();
    assert(loop);
    assert(yasl_loop_watch_signals(loop, (const int[]){ SIGCHLD }, 1,
                                   on_signal, NULL) == 0);

    static alignas(64) struct session s;
    static const struct session_host host = {
        .title = on_tty_title,
        .exited = on_tty_exited,
    };
    struct tty_watch w = { .session = &s, .loop = loop };

    uint64_t start = now_ms();
    assert(session_init(&s, loop, &(struct session_spec){
        .command = "/bin/sh -c 'yes \"$(printf \"\\033[2J\\033[H\\033[38;2;1;2;3mhello\\033[48;2;4;5;6mworld\\033[0m\")\" & flood=$!; sleep 0.2; "
                   "printf \"\\033]2;FROM-TTY\\007\" > /dev/tty; sleep 2.5; "
                   "kill $flood 2>/dev/null'",
        .grid = { .x = 80, .y = 24 },
    }));
    pid_t pgid = s.pty.pid;
    session_set_host(&s, &host, &w);
    assert(yasl_loop_add_timer(loop, WUI_TK_MS_TO_NS(1200), on_timeout, loop));
    assert(yasl_loop_run(loop) == 0);

    if (pgid > 0)
        kill(-pgid, SIGKILL);
    session_fini(&s);
    yasl_loop_unwatch_signals(loop);
    assert(yasl_loop_destroy(loop) == 0);

    uint64_t elapsed = w.got_title ? (w.title_ms - start) : 1200;
    if (!w.got_title || elapsed > 1200) {
        fprintf(stderr,
                "FAIL boundary-4(c): /dev/tty title did not arrive within 1000 ms "
                "of write during stdout flood (got=%d, elapsed=%llu ms)\n",
                w.got_title ? 1 : 0, (unsigned long long)elapsed);
        return false;
    }
    return true;
}

static bool test_fini_during_flood(void)
{
    struct yasl_loop *loop = yasl_loop_create();
    assert(loop);
    assert(yasl_loop_watch_signals(loop, (const int[]){ SIGCHLD }, 1,
                                   on_signal, NULL) == 0);

    static alignas(64) struct session s;
    assert(session_init(&s, loop, &(struct session_spec){
        .command = "/bin/sh -c 'exec yes \"$(printf \"\\033[2J\\033[H\\033[38;2;1;2;3mhello\\033[48;2;4;5;6mworld\\033[0m\")\"'",
        .grid = { .x = 80, .y = 24 },
    }));
    pid_t pgid = s.pty.pid;
    assert(yasl_loop_add_timer(loop, WUI_TK_MS_TO_NS(200), on_timeout, loop));
    assert(yasl_loop_run(loop) == 0);

    struct sigaction sa = { .sa_handler = on_alarm };
    sigemptyset(&sa.sa_mask);
    struct sigaction prev = {0};
    watchdog_pgid = pgid;
    assert(sigaction(SIGALRM, &sa, &prev) == 0);
    alarm(2);

    uint64_t close_start = now_ms();
    session_fini(&s);
    uint64_t close_ms = now_ms() - close_start;

    alarm(0);
    watchdog_pgid = 0;
    assert(sigaction(SIGALRM, &prev, NULL) == 0);
    if (pgid > 0)
        kill(-pgid, SIGKILL);

    yasl_loop_unwatch_signals(loop);
    assert(yasl_loop_destroy(loop) == 0);

    if (close_ms > 1000) {
        fprintf(stderr,
                "FAIL boundary-4(a): session_fini() took %llu ms, expected <= 1000 ms\n",
                (unsigned long long)close_ms);
        return false;
    }
    return true;
}

int main(void)
{
    bool ok = true;
    /* Run bounded-timeout cases before the session_fini watchdog case so all
     * failures appear in one run. */
    if (!test_bg_flood_exit())
        ok = false;
    if (!test_tty_title_during_flood())
        ok = false;
    if (!test_fini_during_flood())
        ok = false;
    return ok ? 0 : 1;
}
