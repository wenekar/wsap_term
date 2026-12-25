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

enum {
    FLOOD_BELLS = 500000,
    FLOOD_TITLES = 50000,
    RSS_GROWTH_MAX_KIB = 8 * 1024,
};

struct flood_watch {
    struct session *session;
    struct yasl_loop *loop;
    unsigned bells;
    unsigned titles;
    bool exited;
    char final_title[64];
};

static long read_rss_kib(void)
{
#ifdef __linux__
    FILE *fp = fopen("/proc/self/status", "r");
    if (!fp)
        return 0;
    char line[256];
    long kib = 0;
    while (fgets(line, sizeof(line), fp)) {
        if (sscanf(line, "VmRSS: %ld", &kib) == 1)
            break;
    }
    fclose(fp);
    return kib;
#else
    return 0;
#endif
}

static void on_bell(void *ud)
{
    struct flood_watch *w = ud;
    w->bells++;
}

static void on_title(void *ud)
{
    struct flood_watch *w = ud;
    w->titles++;
    const char *title = session_title(w->session);
    snprintf(w->final_title, sizeof(w->final_title), "%s", title ? title : "");
}

static void on_exited(void *ud)
{
    struct flood_watch *w = ud;
    w->exited = true;
    const char *title = session_title(w->session);
    snprintf(w->final_title, sizeof(w->final_title), "%s", title ? title : "");
    yasl_loop_quit(w->loop);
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

static bool screen_has_marker(struct wsap_vtcore *term,
                              struct wsap_vtcore_snapshot *snap)
{
    if (!wsap_vtcore_snapshot_update(snap, term))
        return false;
    const struct wsap_vtcore_cell *cells = wsap_vtcore_snapshot_row(snap, 0);
    return cells && cells[0].text == 'D' && cells[1].text == 'O' &&
           cells[2].text == 'N' && cells[3].text == 'E';
}

int main(void)
{
    const char *dir = getenv("TMPDIR");
    if (!dir || !dir[0])
        dir = ".";
    char payload[512];
    int pn = snprintf(payload, sizeof(payload), "%s/wsap-evflood-XXXXXX", dir);
    assert(pn > 0 && (size_t)pn < sizeof(payload));
    int fd = mkstemp(payload);
    assert(fd >= 0);

    FILE *fp = fdopen(fd, "wb");
    assert(fp);
    static char bel_block[4096];
    memset(bel_block, '\a', sizeof(bel_block));
    for (int left = FLOOD_BELLS; left > 0;) {
        size_t chunk = (size_t)left < sizeof(bel_block) ? (size_t)left : sizeof(bel_block);
        assert(fwrite(bel_block, 1, chunk, fp) == chunk);
        left -= (int)chunk;
    }
    for (int i = 0; i < FLOOD_TITLES; i++)
        assert(fprintf(fp, "\033]2;t%05d\007", i) > 0);
    assert(fputs("\033]2;FINAL-TITLE\007DONE", fp) >= 0);
    assert(fclose(fp) == 0);

    char command[600];
    snprintf(command, sizeof(command), "/bin/sh -c 'cat \"%s\"'", payload);

    struct yasl_loop *loop = yasl_loop_create();
    assert(loop);
    assert(yasl_loop_watch_signals(loop, (const int[]){ SIGCHLD }, 1,
                                   on_signal, NULL) == 0);

    static const struct session_host host = {
        .title = on_title,
        .bell = on_bell,
        .exited = on_exited,
    };
    static alignas(64) struct session s;
    struct flood_watch w = { .session = &s, .loop = loop };
    assert(session_init(&s, loop, &(struct session_spec){
        .command = command,
        .grid = { .x = 80, .y = 24 },
    }));
    session_set_host(&s, &host, &w);
    long rss_before = read_rss_kib();

    /* Keep the loop thread blocked for at least 200 ms and until the worker
     * has parsed the trailing marker so the entire burst queues before the
     * first loop turn runs. */
    struct wsap_vtcore_snapshot *snap = wsap_vtcore_snapshot_new();
    assert(snap);
    usleep(200000);
    for (int i = 0; i < 500 && !screen_has_marker(s.term, snap); i++)
        usleep(10000);
    wsap_vtcore_snapshot_free(snap);

    long rss_after = read_rss_kib();
    long rss_growth = rss_after > rss_before ? (rss_after - rss_before) : 0;

    assert(yasl_loop_add_timer(loop, WUI_TK_MS_TO_NS(10000), on_timeout, loop));
    assert(yasl_loop_run(loop) == 0);
    unlink(payload);

    int failures = 0;
    if (!w.exited) {
        fprintf(stderr, "FAIL boundary-8: child did not exit before deadline\n");
        failures++;
    }
    if (w.bells != 1) {
        fprintf(stderr, "FAIL boundary-8: expected 1 bell callback, got %u\n",
                w.bells);
        failures++;
    }
    if (w.titles != 1) {
        fprintf(stderr, "FAIL boundary-8: expected 1 title callback, got %u\n",
                w.titles);
        failures++;
    }
    if (strcmp(w.final_title, "FINAL-TITLE") != 0) {
        fprintf(stderr, "FAIL boundary-8: final title \"%s\", expected \"FINAL-TITLE\"\n",
                w.final_title);
        failures++;
    }
#if !defined(__SANITIZE_ADDRESS__)
    /* ASan retains freed allocations in its quarantine by design, so enforce
     * the resident-memory ceiling on unsanitized builds. */
    if (rss_before > 0 && rss_growth > RSS_GROWTH_MAX_KIB) {
        fprintf(stderr,
                "FAIL boundary-8: RSS grew by %ld KiB (limit %d KiB)\n",
                rss_growth, RSS_GROWTH_MAX_KIB);
        failures++;
    }
#else
    (void)rss_before;
    (void)rss_growth;
#endif

    session_fini(&s);
    yasl_loop_unwatch_signals(loop);
    assert(yasl_loop_destroy(loop) == 0);
    return failures ? 1 : 0;
}
