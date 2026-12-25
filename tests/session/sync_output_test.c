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

enum { DRAWS_MAX = 64 };

struct draw {
    uint64_t ms;
    char row[24];
};

struct watch {
    struct session *session;
    struct yasl_loop *loop;
    struct wsap_vtcore_snapshot *frame;
    struct draw draws[DRAWS_MAX];
    int n_draws;
    bool exited;
    uint64_t start_ms;
};

static uint64_t now_ms(void)
{
    return yasl_time_ns() / UINT64_C(1000000);
}

static void read_row(struct watch *w, char *out, size_t size)
{
    assert(wsap_vtcore_snapshot_update_frame(w->frame, w->session->term));
    const struct wsap_vtcore_cell *cells = wsap_vtcore_snapshot_row(w->frame, 0);
    size_t n = 0;
    for (size_t x = 0; x + 1 < size; x++)
        out[n++] = cells[x].text ? (char)cells[x].text : ' ';
    while (n && out[n - 1] == ' ')
        n--;
    out[n] = '\0';
}

static void on_output(void *ud)
{
    struct watch *w = ud;
    assert(!w->exited);
    if (w->n_draws >= DRAWS_MAX - 1)
        return;
    struct draw *d = &w->draws[w->n_draws++];
    d->ms = now_ms() - w->start_ms;
    read_row(w, d->row, sizeof(d->row));
}

static void on_exited(void *ud)
{
    struct watch *w = ud;
    w->exited = true;
    yasl_loop_quit(w->loop);
}

static const struct session_host HOST = {
    .output = on_output,
    .exited = on_exited,
};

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

static struct watch run_case(const char *body)
{
    const char *dir = getenv("TMPDIR");
    if (!dir || !dir[0])
        dir = ".";
    char script[512];
    int sn = snprintf(script, sizeof(script), "%s/wsap-sync-XXXXXX", dir);
    assert(sn > 0 && (size_t)sn < sizeof(script));
    int fd = mkstemp(script);
    assert(fd >= 0);
    size_t blen = strlen(body);
    assert(write(fd, body, blen) == (ssize_t)blen);
    close(fd);

    char command[600];
    snprintf(command, sizeof(command), "/bin/sh %s", script);

    static alignas(64) struct session s;
    struct yasl_loop *loop = yasl_loop_create();
    assert(loop);
    assert(yasl_loop_watch_signals(loop, (const int[]){ SIGCHLD }, 1,
                                   on_signal, NULL) == 0);
    struct watch w = {
        .session = &s,
        .loop = loop,
        .frame = wsap_vtcore_snapshot_new(),
    };
    assert(w.frame);
    assert(session_init(&s, loop, &(struct session_spec){
        .command = command,
        .grid = { .x = 40, .y = 4 },
    }));
    w.start_ms = now_ms();
    session_set_host(&s, &HOST, &w);
    assert(yasl_loop_add_timer(loop, WUI_TK_MS_TO_NS(5000), on_timeout, loop));
    assert(yasl_loop_run(loop) == 0);
    unlink(script);
    assert(w.exited);
    read_row(&w, w.draws[DRAWS_MAX - 1].row, sizeof(w.draws[DRAWS_MAX - 1].row));
    session_fini(&s);
    wsap_vtcore_snapshot_free(w.frame);
    yasl_loop_unwatch_signals(loop);
    assert(yasl_loop_destroy(loop) == 0);
    return w;
}

static void dump_draws(const char *name, const struct watch *w)
{
    fprintf(stderr, "%s:", name);
    for (int i = 0; i < w->n_draws; i++)
        fprintf(stderr, " %llums=\"%s\"",
                (unsigned long long)w->draws[i].ms, w->draws[i].row);
    fprintf(stderr, " end=\"%s\"\n", w->draws[DRAWS_MAX - 1].row);
}

static uint64_t shown_at(const struct watch *w, const char *row)
{
    for (int i = 0; i < w->n_draws; i++) {
        if (strcmp(w->draws[i].row, row) == 0)
            return w->draws[i].ms ? w->draws[i].ms : 1;
    }
    return 0;
}

#define SYNC_SET "\\033[?2026h"
#define SYNC_RESET "\\033[?2026l"
#define SCREEN_HOME "\\033[2J\\033[H"

int main(void)
{
    int failures = 0;

    struct watch w = run_case(
        "printf '" SCREEN_HOME "one'; sleep .2; "
        "printf '" SYNC_SET SCREEN_HOME "part'; sleep .2; "
        "printf 'ial'; sleep .2; "
        "printf ' two" SYNC_RESET "'; sleep .2");
    uint64_t closed = shown_at(&w, "partial two");
    if (!shown_at(&w, "one") || shown_at(&w, "part") ||
        shown_at(&w, "partial") || closed < 550 || closed >= 950) {
        fprintf(stderr, "FAIL boundary-7 closed-frame\n");
        dump_draws("closed frame", &w);
        failures++;
    }

    w = run_case(
        "printf '" SCREEN_HOME "one" SYNC_SET SCREEN_HOME "stuck'; "
        "for i in 1 2 3 4 5 6; do sleep .25; printf '" SYNC_SET "'; done");
    uint64_t stuck = shown_at(&w, "stuck");
    if (!shown_at(&w, "one") || stuck < 950 || stuck >= 1450) {
        fprintf(stderr, "FAIL boundary-7 stuck-frame (stuck=%llu ms)\n",
                (unsigned long long)stuck);
        dump_draws("open frame", &w);
        failures++;
    }

    /* Eight back-to-back frames must wake output on each frame boundary, even
     * when the next frame opens immediately in the same write. */
    w = run_case(
        "i=0; while [ $i -lt 8 ]; do "
        "printf '" SYNC_SET SCREEN_HOME "n%d" SYNC_RESET SYNC_SET SCREEN_HOME "x' $i; "
        "sleep .2; i=$((i+1)); done; "
        "printf '" SCREEN_HOME "done" SYNC_RESET "'");
    if (w.n_draws < 8 || !shown_at(&w, "done") || shown_at(&w, "x") ||
        !shown_at(&w, "n0") || !shown_at(&w, "n7")) {
        fprintf(stderr,
                "FAIL boundary-7 back-to-back-frames (draws=%d, done=%llu, x=%llu)\n",
                w.n_draws, (unsigned long long)shown_at(&w, "done"),
                (unsigned long long)shown_at(&w, "x"));
        dump_draws("back to back", &w);
        failures++;
    }

    w = run_case("printf '" SCREEN_HOME "one" SYNC_SET SCREEN_HOME "last words'");
    uint64_t last = shown_at(&w, "last words");
    if (!last || last >= 900) {
        fprintf(stderr, "FAIL boundary-7 exit-inside-frame (last=%llu ms)\n",
                (unsigned long long)last);
        dump_draws("exit inside frame", &w);
        failures++;
    }

    return failures ? 1 : 0;
}
