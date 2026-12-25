#define _GNU_SOURCE

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdalign.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "session/session.h"
#include "yasl/yasl.h"
#include <wui_tk/types.h>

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

static bool test_xtversion_name(void)
{
    int fds[2];
    assert(pipe(fds) == 0);
    for (int i = 0; i < 2; i++) {
        assert(fcntl(fds[i], F_SETFD, FD_CLOEXEC) == 0);
        assert(fcntl(fds[i], F_SETFL,
                     fcntl(fds[i], F_GETFL) | O_NONBLOCK) == 0);
    }

    struct yasl_loop *loop = yasl_loop_create();
    assert(loop);

    static alignas(64) struct session s;
    assert(session_init(&s, loop, &(struct session_spec){
        .command = "/bin/cat",
        .grid = { .x = 80, .y = 24 },
    }));
    assert(session_write_queue_bind(&s.input_writer, loop, fds[1]));

    static const char query[] = "\033[>q";
    assert(wsap_vtcore_feed(s.term, query, sizeof(query) - 1, 0));

    char reply[256];
    size_t used = 0;
    while (used + 1 < sizeof(reply)) {
        ssize_t n = read(fds[0], reply + used, sizeof(reply) - 1 - used);
        if (n > 0) {
            used += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        assert(n < 0 && errno == EAGAIN);
        break;
    }
    reply[used] = '\0';

    session_fini(&s);
    assert(yasl_loop_destroy(loop) == 0);
    close(fds[0]);
    close(fds[1]);

    bool ok = used >= 6 &&
              strncmp(reply, "\033P>|", 4) == 0 &&
              strcmp(reply + used - 2, "\033\\") == 0 &&
              strstr(reply, "wsap_term") != NULL &&
              strstr(reply, "wsap_vtcore") == NULL;
    if (!ok) {
        fprintf(stderr,
                "FAIL lead-5 XTVERSION: reply=\"%.*s\" (expected wsap_term, not wsap_vtcore)\n",
                (int)(used >= 6 ? used - 6 : used),
                used >= 6 ? reply + 4 : reply);
    }
    return ok;
}

struct title_watch {
    struct session *session;
    struct yasl_loop *loop;
    unsigned calls;
    bool exited;
    char first_title[64];
    char second_title[64];
    char second_raw[64];
    char exit_title[64];
};

static void on_title(void *ud)
{
    struct title_watch *w = ud;
    const char *shown = session_title(w->session);
    const char *raw = w->session->title ? w->session->title : "";
    w->calls++;
    if (w->calls == 1) {
        snprintf(w->first_title, sizeof(w->first_title), "%s", shown);
        /* Unblock the child after observing the first title so both updates
         * cannot coalesce into one callback. */
        assert(session_write_bytes(w->session, "\n", 1));
    } else if (w->calls == 2) {
        snprintf(w->second_title, sizeof(w->second_title), "%s", shown);
        snprintf(w->second_raw, sizeof(w->second_raw), "%s", raw);
    }
}

static void on_exited(void *ud)
{
    struct title_watch *w = ud;
    const char *shown = session_title(w->session);
    snprintf(w->exit_title, sizeof(w->exit_title), "%s", shown);
    w->exited = true;
    yasl_loop_quit(w->loop);
}

static bool run_clear_title_case(const char *label, const char *command)
{
    struct yasl_loop *loop = yasl_loop_create();
    assert(loop);
    assert(yasl_loop_watch_signals(loop, (const int[]){ SIGCHLD }, 1,
                                   on_signal, NULL) == 0);

    static const struct session_host host = {
        .title = on_title,
        .exited = on_exited,
    };
    static alignas(64) struct session s;
    struct title_watch w = { .session = &s, .loop = loop };
    assert(session_init(&s, loop, &(struct session_spec){
        .command = command,
        .grid = { .x = 80, .y = 24 },
    }));
    session_set_host(&s, &host, &w);
    assert(yasl_loop_add_timer(loop, WUI_TK_MS_TO_NS(5000), on_timeout, loop));
    assert(yasl_loop_run(loop) == 0);

    session_fini(&s);
    yasl_loop_unwatch_signals(loop);
    assert(yasl_loop_destroy(loop) == 0);

    bool ok = w.exited &&
              w.calls == 2 &&
              strcmp(w.first_title, "RemoteHost") == 0 &&
              w.second_raw[0] == '\0' &&
              strcmp(w.second_title, "shell") == 0 &&
              strcmp(w.exit_title, "shell") == 0;
    if (!ok) {
        fprintf(stderr,
                "FAIL lead-6 %s: exited=%d calls=%u first=\"%s\" second_raw=\"%s\" "
                "second=\"%s\" exit=\"%s\"\n",
                label, w.exited ? 1 : 0, w.calls, w.first_title, w.second_raw,
                w.second_title, w.exit_title);
    }
    return ok;
}

int main(void)
{
    bool ok = true;
    if (!test_xtversion_name())
        ok = false;
    if (!run_clear_title_case(
            "osc2-clear",
            "/bin/sh -c 'printf \"\\033]2;RemoteHost\\007\"; read _; printf \"\\033]2;\\007\"'"))
        ok = false;
    if (!run_clear_title_case(
            "title-stack-pop",
            "/bin/sh -c 'printf \"\\033[22;0t\\033]2;RemoteHost\\007\"; read _; printf \"\\033[23;0t\"'"))
        ok = false;
    return ok ? 0 : 1;
}
