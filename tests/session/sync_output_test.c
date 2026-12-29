#define _GNU_SOURCE

#include <assert.h>
#include <limits.h>
#include <signal.h>
#include <stdalign.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "helpers/session_test.h"
#include "helpers/test_util.h"
#include "session/session.h"
#include "yasl/yasl.h"
#include <wui_tk/types.h>

enum { DRAWS_MAX = 64, CASE_COUNT = 7, FRAME_DELAY_MS = 100 };

struct draw {
    uint64_t ms;
    char row[24];
};

struct watch {
    struct session *session;
    struct yasl_loop *loop;
    struct wsap_vtcore_snapshot *frame;
    int *remaining;
    struct draw draws[DRAWS_MAX];
    int n_draws;
    bool exited;
    bool finished;
    bool stop_on_stuck;
    bool stuck_signaled;
    bool ack_numbered;
    bool check_close_cancels_timer;
    bool check_exit_cancels_timer;
    bool timer_armed;
    bool closed_seen;
    bool hold_done;
    /* Reads the terminal in a later frame and holds the output until then. */
    bool deferred_frames;
    uint64_t frame_timer;
    int outputs;
    uint64_t hold_timer;
    uint64_t timer_after_close;
    uint64_t timer_after_exit;
    int spurious_after_close;
    int spurious_after_exit;
    int next_ack;
    uint64_t start_ms;
    char script[PATH_MAX];
};

static uint64_t on_hold_timer(void *ud, uint64_t id, uint64_t interval_ns)
{
    (void)id;
    (void)interval_ns;
    struct watch *w = ud;
    w->hold_timer = 0;
    w->hold_done = true;
    if (w->check_close_cancels_timer && !w->exited)
        assert(session_write_bytes(w->session, "\n", 1));
    if (w->exited) {
        (*w->remaining)--;
        yasl_loop_quit(w->loop);
    }
    return 0;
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

static void draw(struct watch *w);

static uint64_t on_frame(void *ud, uint64_t id, uint64_t interval_ns)
{
    (void)id;
    (void)interval_ns;
    struct watch *w = ud;
    w->frame_timer = 0;
    session_begin_read(w->session);
    draw(w);
    return 0;
}

static void on_output(void *ud)
{
    struct watch *w = ud;
    w->outputs++;
    if (w->exited) {
        w->spurious_after_exit++;
        return;
    }
    if (!w->deferred_frames) {
        draw(w);
        return;
    }
    session_hold_output(w->session);
    if (!w->frame_timer)
        w->frame_timer = yasl_loop_add_timer(
            w->loop, WUI_TK_MS_TO_NS(FRAME_DELAY_MS), on_frame, w);
}

static void draw(struct watch *w)
{
    if (w->check_close_cancels_timer && w->closed_seen && !w->hold_done)
        w->spurious_after_close++;
    if (w->n_draws >= DRAWS_MAX - 1)
        return;
    struct draw *d = &w->draws[w->n_draws++];
    d->ms = test_session_now_ms() - w->start_ms;
    read_row(w, d->row, sizeof(d->row));

    /* End the stuck-frame child once the 1000 ms timeout has delivered the frame
     * so remaining sleep iterations do not pad test wall time. */
    if (w->stop_on_stuck && !w->stuck_signaled && strcmp(d->row, "stuck") == 0) {
        w->stuck_signaled = true;
        if (w->session->pty.pid > 0)
            kill(-w->session->pty.pid, SIGTERM);
    }

    /* Acknowledge each frame boundary so the next frame writes after output
     * wakes rather than sleeping blindly or coalescing in the PTY buffer. */
    if (w->ack_numbered && w->next_ack < 8) {
        char expect[16];
        snprintf(expect, sizeof(expect), "n%d", w->next_ack);
        if (strcmp(d->row, expect) == 0) {
            w->next_ack++;
            assert(session_write_bytes(w->session, "\n", 1));
        }
    }

    /* Wait until sync_timer is armed before advancing the child, then hold past
     * the 1000 ms timeout so a leaked timer fires within this test run. */
    if ((w->check_close_cancels_timer || w->check_exit_cancels_timer) &&
        !w->timer_armed && w->session->sync_timer != 0) {
        w->timer_armed = true;
        w->hold_timer = yasl_loop_add_timer(w->loop, WUI_TK_MS_TO_NS(1100),
                                            on_hold_timer, w);
        assert(w->hold_timer != 0);
        assert(session_write_bytes(w->session, "\n", 1));
    }

    if (w->check_close_cancels_timer && !w->closed_seen &&
        strcmp(d->row, "closed") == 0) {
        w->closed_seen = true;
        w->timer_after_close = w->session->sync_timer;
    }
}

static void on_exited(void *ud)
{
    struct watch *w = ud;
    w->exited = true;
    w->timer_after_exit = w->session->sync_timer;
    read_row(w, w->draws[DRAWS_MAX - 1].row, sizeof(w->draws[DRAWS_MAX - 1].row));
    if (!w->hold_timer) {
        (*w->remaining)--;
        yasl_loop_quit(w->loop);
    }
}

static const struct session_host HOST = {
    .output = on_output,
    .exited = on_exited,
};

static void start_case(struct watch *w, struct session *s, struct yasl_loop *loop,
                       int *remaining, const char *body)
{
    *w = (struct watch){
        .session = s,
        .loop = loop,
        .frame = wsap_vtcore_snapshot_new(),
        .remaining = remaining,
    };
    assert(w->frame != NULL);
    test_write_temp_file(w->script, sizeof(w->script), "wsap-sync", body,
                         strlen(body));
    char command[PATH_MAX + 64];
    int cn = snprintf(command, sizeof(command), "/bin/sh %s", w->script);
    assert(cn > 0 && (size_t)cn < sizeof(command));

    assert(session_init(s, loop, &(struct session_spec){
        .command = command,
        .grid = { .x = 40, .y = 4 },
    }));
    w->start_ms = test_session_now_ms();
    session_set_host(s, &HOST, w);
}

static void finish_case(struct watch *w)
{
    if (w->hold_timer) {
        yasl_loop_del_timer(w->loop, w->hold_timer);
        w->hold_timer = 0;
    }
    if (w->frame_timer) {
        yasl_loop_del_timer(w->loop, w->frame_timer);
        w->frame_timer = 0;
    }
    unlink(w->script);
    assert(w->exited);
    session_fini(w->session);
    wsap_vtcore_snapshot_free(w->frame);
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

/* Returns the time from the last draw of "one" to the first draw of row, or from
 * the start if "one" was not drawn. Upper limits use this time because a loaded
 * machine delays the start of the child. */
static uint64_t shown_after_one(const struct watch *w, const char *row)
{
    uint64_t from = 0;
    for (int i = 0; i < w->n_draws; i++) {
        if (strcmp(w->draws[i].row, row) == 0)
            return w->draws[i].ms - from;
        if (strcmp(w->draws[i].row, "one") == 0)
            from = w->draws[i].ms;
    }
    return 0;
}

#define SYNC_SET "\\033[?2026h"
#define SYNC_RESET "\\033[?2026l"
#define SCREEN_HOME "\\033[2J\\033[H"

struct loop_timeout {
    struct yasl_loop *loop;
    bool timed_out;
};

static uint64_t on_all_timeout(void *ud, uint64_t id, uint64_t interval_ns)
{
    (void)id;
    (void)interval_ns;
    struct loop_timeout *t = ud;
    t->timed_out = true;
    yasl_loop_quit(t->loop);
    return 0;
}

int main(void)
{
    int failures = 0;
    struct yasl_loop *loop = yasl_loop_create();
    assert(loop != NULL);
    assert(yasl_loop_watch_signals(loop, (const int[]){ SIGCHLD }, 1,
                                   test_session_on_signal, NULL) == 0);

    static alignas(64) struct session sessions[CASE_COUNT];
    struct watch watches[CASE_COUNT];
    int remaining = CASE_COUNT;

    /* Run all cases concurrently on one loop so the 1000 ms timeout window
     * bounds total wall time instead of summing every wait. */
    start_case(&watches[0], &sessions[0], loop, &remaining,
        "printf '" SCREEN_HOME "one'; sleep .2; "
        "printf '" SYNC_SET SCREEN_HOME "part'; sleep .1; "
        "printf 'ial'; sleep .1; "
        "printf ' two" SYNC_RESET "'; sleep .2");

    start_case(&watches[1], &sessions[1], loop, &remaining,
        "printf '" SCREEN_HOME "one" SYNC_SET SCREEN_HOME "stuck'; "
        "for i in 1 2 3 4 5 6; do sleep .25; printf '" SYNC_SET "'; done");
    watches[1].stop_on_stuck = true;

    /* Eight back-to-back frames must wake output on each frame boundary, even
     * when the next frame opens immediately in the same write. */
    start_case(&watches[2], &sessions[2], loop, &remaining,
        "stty -echo; i=0; while [ $i -lt 8 ]; do "
        "printf '" SYNC_SET SCREEN_HOME "n%d" SYNC_RESET SYNC_SET SCREEN_HOME "x' $i; "
        "read _; i=$((i+1)); done; "
        "printf '" SCREEN_HOME "done" SYNC_RESET "'");
    watches[2].ack_numbered = true;

    start_case(&watches[3], &sessions[3], loop, &remaining,
        "printf '" SCREEN_HOME "one" SYNC_SET SCREEN_HOME "last words'");

    /* Closing a mode 2026 frame must cancel sync_timer and must not invoke any
     * output callback while the session remains idle. */
    start_case(&watches[4], &sessions[4], loop, &remaining,
        "stty -echo; printf '" SCREEN_HOME "open" SYNC_SET SCREEN_HOME "hidden'; "
        "read _; printf '" SCREEN_HOME "closed" SYNC_RESET "'; read _");
    watches[4].check_close_cancels_timer = true;

    /* Exiting while a mode 2026 frame is open must cancel sync_timer and must
     * not invoke any output callback after exit before session_fini() runs. */
    start_case(&watches[5], &sessions[5], loop, &remaining,
        "stty -echo; printf '" SCREEN_HOME "open" SYNC_SET SCREEN_HOME "last'; "
        "read _; printf ' words'");
    watches[5].check_exit_cancels_timer = true;

    /* A mode 2026 frame that opens while the host holds the output causes no
     * wake. The next read must start the timeout, because no output follows. */
    start_case(&watches[6], &sessions[6], loop, &remaining,
        "for i in 1 2 3 4; do printf '" SCREEN_HOME "one'; sleep .01; done; "
        "printf '" SYNC_SET SCREEN_HOME "stuck'; sleep 3");
    watches[6].stop_on_stuck = true;
    watches[6].deferred_frames = true;

    struct loop_timeout timeout = { .loop = loop };
    assert(yasl_loop_add_timer(loop, WUI_TK_MS_TO_NS(5000),
                               on_all_timeout, &timeout));
    while (remaining > 0 && !timeout.timed_out) {
        assert(yasl_loop_run(loop) == 0);
        for (int i = 0; i < CASE_COUNT; i++) {
            if (watches[i].exited && !watches[i].hold_timer && !watches[i].finished) {
                finish_case(&watches[i]);
                watches[i].finished = true;
            }
        }
    }

    for (int i = 0; i < CASE_COUNT; i++) {
        if (!watches[i].finished)
            finish_case(&watches[i]);
    }
    yasl_loop_unwatch_signals(loop);
    assert(yasl_loop_destroy(loop) == 0);

    uint64_t closed = shown_at(&watches[0], "partial two");
    if (!shown_at(&watches[0], "one") || shown_at(&watches[0], "part") ||
        shown_at(&watches[0], "partial") || closed < 350 ||
        shown_after_one(&watches[0], "partial two") >= 950) {
        fprintf(stderr, "FAIL boundary-7 closed-frame\n");
        dump_draws("closed frame", &watches[0]);
        failures++;
    }

    uint64_t stuck = shown_at(&watches[1], "stuck");
    if (!shown_at(&watches[1], "one") || stuck < 950 ||
        shown_after_one(&watches[1], "stuck") >= 1450) {
        fprintf(stderr, "FAIL boundary-7 stuck-frame (stuck=%llu ms)\n",
                (unsigned long long)stuck);
        dump_draws("open frame", &watches[1]);
        failures++;
    }

    if (watches[2].n_draws < 8 || !shown_at(&watches[2], "done") ||
        shown_at(&watches[2], "x") || !shown_at(&watches[2], "n0") ||
        !shown_at(&watches[2], "n7")) {
        fprintf(stderr,
                "FAIL boundary-7 back-to-back-frames (draws=%d, done=%llu, x=%llu)\n",
                watches[2].n_draws, (unsigned long long)shown_at(&watches[2], "done"),
                (unsigned long long)shown_at(&watches[2], "x"));
        dump_draws("back to back", &watches[2]);
        failures++;
    }

    uint64_t last = shown_at(&watches[3], "last words");
    if (!last || shown_after_one(&watches[3], "last words") >= 900) {
        fprintf(stderr, "FAIL boundary-7 exit-inside-frame (last=%llu ms)\n",
                (unsigned long long)last);
        dump_draws("exit inside frame", &watches[3]);
        failures++;
    }

    if (!watches[4].timer_armed || !watches[4].closed_seen ||
        !watches[4].hold_done || watches[4].timer_after_close != 0 ||
        watches[4].spurious_after_close != 0 || watches[4].spurious_after_exit != 0) {
        fprintf(stderr,
                "FAIL close-cancels-timer (armed=%d closed=%d hold=%d timer=%llu spurious_close=%d spurious_exit=%d)\n",
                watches[4].timer_armed, watches[4].closed_seen, watches[4].hold_done,
                (unsigned long long)watches[4].timer_after_close,
                watches[4].spurious_after_close, watches[4].spurious_after_exit);
        dump_draws("close cancels timer", &watches[4]);
        failures++;
    }

    if (!watches[5].timer_armed || !watches[5].hold_done ||
        watches[5].timer_after_exit != 0 || watches[5].spurious_after_exit != 0 ||
        !shown_at(&watches[5], "last words")) {
        fprintf(stderr,
                "FAIL exit-cancels-timer (armed=%d hold=%d timer=%llu spurious_exit=%d last=%llu)\n",
                watches[5].timer_armed, watches[5].hold_done,
                (unsigned long long)watches[5].timer_after_exit,
                watches[5].spurious_after_exit,
                (unsigned long long)shown_at(&watches[5], "last words"));
        dump_draws("exit cancels timer", &watches[5]);
        failures++;
    }

    uint64_t held = shown_at(&watches[6], "stuck");
    if (!shown_at(&watches[6], "one") || held < 950 ||
        shown_after_one(&watches[6], "stuck") >= 1450 ||
        watches[6].outputs > watches[6].n_draws + 1) {
        fprintf(stderr, "FAIL held-output (stuck=%llu ms, outputs=%d, draws=%d)\n",
                (unsigned long long)held, watches[6].outputs, watches[6].n_draws);
        dump_draws("held output", &watches[6]);
        failures++;
    }

    for (int i = 0; i < 4; i++) {
        if (watches[i].spurious_after_exit != 0) {
            fprintf(stderr, "FAIL case %d spurious output after exit (%d)\n",
                    i, watches[i].spurious_after_exit);
            dump_draws("post exit", &watches[i]);
            failures++;
        }
    }

    return failures ? 1 : 0;
}
