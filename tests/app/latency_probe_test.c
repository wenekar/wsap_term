#ifndef _POSIX_C_SOURCE
#  define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DEFAULT_SOURCE
#  define _DEFAULT_SOURCE
#endif
#ifdef NDEBUG
#  undef NDEBUG
#endif

#include "session/latency_probe.h"

#include <wui_tk/platform.h>
#include <wui_tk/types.h>

#include <assert.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static void start_sample(wsap_latency_probe_shm *p, unsigned long long id)
{
    wsap_latency_probe_shm_set_request(p, id);
    wsap_latency_probe_stage(WSAP_LATENCY_STAGE_KEY_IN);
    wsap_latency_probe_stage(WSAP_LATENCY_STAGE_PTY_WRITTEN);
    char marker[64];
    int n = snprintf(marker, sizeof(marker), "\033]777;latency=%llu\007a", id);
    assert(n > 0 && (size_t)n < sizeof(marker));
    wsap_latency_probe_scan_output(marker, (size_t)n);
    wsap_latency_probe_stage(WSAP_LATENCY_STAGE_RENDER_START);
}

struct reporter {
    _Atomic int *ready;
    uint64_t sample;
    uint64_t presented_ns;
    uint32_t refresh_ns;
    uint32_t flags;
};

#define REPORTERS 8

static void *report(void *ud)
{
    struct reporter *r = ud;
    atomic_fetch_add_explicit(r->ready, 1, memory_order_acq_rel);
    while (atomic_load_explicit(r->ready, memory_order_acquire) < REPORTERS) {
    }
    wsap_latency_probe_presented(r->sample, r->presented_ns, r->presented_ns + 1000u,
                                 r->refresh_ns, r->flags);
    return NULL;
}

static bool record_of(const wsap_latency_probe_shm *p, const struct reporter *reporters)
{
    for (int i = 0; i < REPORTERS; i++) {
        if (p->presentation_ns == reporters[i].presented_ns &&
            p->presentation_received_ns == reporters[i].presented_ns + 1000u &&
            p->presentation_refresh_ns == reporters[i].refresh_ns &&
            p->presentation_flags == reporters[i].flags) {
            return true;
        }
    }
    return false;
}

struct late_report {
    _Atomic int *go;
    _Atomic bool *stop;
    _Atomic unsigned long *calls;
    uint64_t sample;
    uint64_t presented_ns;
};

static void *report_late(void *ud)
{
    struct late_report *r = ud;
    while (!atomic_load_explicit(r->go, memory_order_acquire)) {
    }
    while (!atomic_load_explicit(r->stop, memory_order_acquire)) {
        wsap_latency_probe_presented(r->sample, r->presented_ns, r->presented_ns + 1000u,
                                     8333333u, 0u);
        atomic_fetch_add_explicit(r->calls, 1, memory_order_relaxed);
    }
    return NULL;
}

struct record_reader {
    wsap_latency_probe_shm *p;
    _Atomic bool *stop;
    uint64_t sample;
    uint64_t presented_ns;
    uint32_t refresh_ns;
    uint32_t flags;
    _Atomic unsigned long reads;
    bool changed;
    bool regressed;
};

static void *read_record(void *ud)
{
    struct record_reader *r = ud;
    bool seen = false;
    while (!atomic_load_explicit(r->stop, memory_order_acquire)) {
        uint64_t id = wsap_latency_probe_shm_presented(r->p);
        if (id != r->sample) {
            if (seen && id) {
                r->regressed = true;
            }
            continue;
        }
        seen = true;
        atomic_fetch_add_explicit(&r->reads, 1, memory_order_relaxed);
        if (r->p->presentation_ns != r->presented_ns ||
            r->p->presentation_received_ns != r->presented_ns + 1000u ||
            r->p->presentation_refresh_ns != r->refresh_ns ||
            r->p->presentation_flags != r->flags) {
            r->changed = true;
        }
    }
    return NULL;
}

static void late_reports_across_requests(wsap_latency_probe_shm *p)
{
    enum { LATE_REPORTERS = 8, ROUNDS = 200 };

    for (int round = 0; round < ROUNDS; round++) {
        uint64_t old = 20000u + 2u * (uint64_t)round;
        uint64_t cur = old + 1u;
        start_sample(p, old);
        wsap_latency_probe_complete();
        wsap_latency_probe_presented(old, 2000000u, 2001000u, 8333333u, 0u);
        assert(wsap_latency_probe_shm_presented(p) == old);

        _Atomic int go = 0;
        _Atomic bool stop = false;
        _Atomic unsigned long calls = 0;
        struct late_report reports[LATE_REPORTERS];
        pthread_t threads[LATE_REPORTERS];
        for (int i = 0; i < LATE_REPORTERS; i++) {
            reports[i] = (struct late_report){
                .go = &go,
                .stop = &stop,
                .calls = &calls,
                .sample = old,
                .presented_ns = 3000000ull + (unsigned long long)i * 1000u,
            };
            assert(pthread_create(&threads[i], NULL, report_late, &reports[i]) == 0);
        }
        _Atomic bool stop_reader = false;
        struct record_reader reader = {
            .p = p,
            .stop = &stop_reader,
            .sample = cur,
            .presented_ns = 4000000u,
            .refresh_ns = 4166667u,
            .flags = WSAP_LATENCY_PRESENTATION_VSYNC,
        };
        pthread_t reader_thread;
        assert(pthread_create(&reader_thread, NULL, read_record, &reader) == 0);

        atomic_store_explicit(&go, 1, memory_order_release);
        for (uint64_t deadline = wui_tk_time_now_ns() + 2000000000ull;
             wui_tk_time_now_ns() < deadline &&
             atomic_load_explicit(&calls, memory_order_relaxed) <
                 (unsigned long)LATE_REPORTERS * 64;) {
            sched_yield();
        }
        wsap_latency_probe_shm_set_request(p, cur);
        wsap_latency_probe_presented(cur, 4000000u, 4001000u, 4166667u,
                                     WSAP_LATENCY_PRESENTATION_VSYNC);
        assert(wsap_latency_probe_shm_presented(p) == cur);
        for (uint64_t deadline = wui_tk_time_now_ns() + 2000000000ull;
             wui_tk_time_now_ns() < deadline &&
             !atomic_load_explicit(&reader.reads, memory_order_acquire);) {
            sched_yield();
        }

        atomic_store_explicit(&stop, true, memory_order_release);
        for (int i = 0; i < LATE_REPORTERS; i++) {
            assert(pthread_join(threads[i], NULL) == 0);
        }
        atomic_store_explicit(&stop_reader, true, memory_order_release);
        assert(pthread_join(reader_thread, NULL) == 0);

        assert(!reader.changed);
        assert(!reader.regressed);
        assert(atomic_load_explicit(&reader.reads, memory_order_acquire) > 0);
        assert(wsap_latency_probe_shm_presented(p) == cur);
        assert(p->presentation_ns == 4000000u);
        assert(p->presentation_received_ns == 4001000u);
        assert(p->presentation_refresh_ns == 4166667u);
        assert(p->presentation_flags == WSAP_LATENCY_PRESENTATION_VSYNC);
    }
}

int main(void)
{
    const char *dir = getenv("TMPDIR");
    if (!dir || !*dir) {
        dir = ".";
    }
    char path[PATH_MAX];
    int path_len = snprintf(path, sizeof(path), "%s/wsap-latency-probe-test-XXXXXX", dir);
    assert(path_len > 0 && (size_t)path_len < sizeof(path));
    int fd = mkstemp(path);
    assert(fd >= 0);
    assert(ftruncate(fd, (off_t)sizeof(wsap_latency_probe_shm)) == 0);
    wsap_latency_probe_shm *p =
        mmap(NULL, sizeof(*p), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    assert(p != MAP_FAILED);
    close(fd);
    assert(!wsap_latency_probe_active());
    setenv("WSAP_LATENCY_PROBE", path, 1);
    assert(wsap_latency_probe_init());
    assert(wsap_latency_probe_active());
    unlink(path);

    wsap_latency_probe_set_focus(true);
    assert(wsap_latency_probe_shm_focused(p) == 1u);
    assert(wsap_latency_probe_shm_focus_losses(p) == 0u);
    wsap_latency_probe_set_focus(false);
    assert(wsap_latency_probe_shm_focused(p) == 0u);
    assert(wsap_latency_probe_shm_focus_losses(p) == 1u);
    wsap_latency_probe_fullscreen(true);
    assert(wsap_latency_probe_shm_fullscreen(p) == 1u);
    wsap_latency_probe_fullscreen(false);
    assert(wsap_latency_probe_shm_fullscreen(p) == 0u);

    wsap_latency_probe_presented(0, 0, 1000, 8333333, 0);
    assert(wsap_latency_probe_shm_presentation_supported(p) == 0);
    assert(wsap_latency_probe_shm_presented(p) == 0);

    wsap_latency_probe_presented(0, 50000, 60000, 8333333,
                                 WSAP_LATENCY_PRESENTATION_VSYNC);
    assert(wsap_latency_probe_shm_presentation_supported(p) == 1);
    assert(wsap_latency_probe_shm_presented(p) == 0);
    assert(p->presentation_ns == 0);
    assert(p->presentation_received_ns == 0);
    assert(p->presentation_flags == 0);

    wsap_latency_probe_shm_set_request(p, 1);
    wsap_latency_probe_stage(WSAP_LATENCY_STAGE_KEY_IN);
    wsap_latency_probe_stage(WSAP_LATENCY_STAGE_PTY_WRITTEN);
    wsap_latency_probe_scan_output("unrelated", 9);
    wsap_latency_probe_stage(WSAP_LATENCY_STAGE_RENDER_START);
    wsap_latency_probe_complete();
    assert(wsap_latency_probe_shm_completed(p) == 0);

    const char reply[] = "\033]777;latency=1\007a";
    for (size_t i = 0; i < sizeof(reply) - 2; i++) {
        wsap_latency_probe_scan_output(reply + i, 1);
    }
    wsap_latency_probe_stage(WSAP_LATENCY_STAGE_RENDER_START);
    wsap_latency_probe_complete();
    assert(wsap_latency_probe_shm_completed(p) == 0);
    wsap_latency_probe_scan_output(reply + sizeof(reply) - 2, 1);
    wsap_latency_probe_stage(WSAP_LATENCY_STAGE_RENDER_START);
    wsap_latency_probe_complete();
    assert(wsap_latency_probe_shm_completed(p) == 1);

    for (int i = 0; i < WSAP_LATENCY_STAGE_COUNT; i++) {
        assert(p->stage_ns[i]);
        if (i) {
            assert(p->stage_ns[i] >= p->stage_ns[i - 1]);
        }
    }
    uint64_t commit = p->stage_ns[WSAP_LATENCY_STAGE_COMMIT];
    wsap_latency_probe_complete();
    assert(p->stage_ns[WSAP_LATENCY_STAGE_COMMIT] == commit);

    wsap_latency_probe_shm_set_request(p, 2);
    wsap_latency_probe_stage(WSAP_LATENCY_STAGE_KEY_IN);
    wsap_latency_probe_stage(WSAP_LATENCY_STAGE_PTY_WRITTEN);
    wsap_latency_probe_scan_output(reply, sizeof(reply) - 1);
    wsap_latency_probe_stage(WSAP_LATENCY_STAGE_RENDER_START);
    wsap_latency_probe_complete();
    assert(wsap_latency_probe_shm_completed(p) == 1);
    const char second[] = "\033]777;latency=2\007a";
    wsap_latency_probe_scan_output(second, sizeof(second) - 1);
    wsap_latency_probe_stage(WSAP_LATENCY_STAGE_RENDER_START);
    wsap_latency_probe_complete();
    assert(wsap_latency_probe_shm_completed(p) == 2);

    assert(wsap_latency_probe_frame_target() == 2);
    start_sample(p, 3);
    assert(wsap_latency_probe_frame_target() == 3);
    wsap_latency_probe_complete();
    assert(wsap_latency_probe_shm_completed(p) == 3);
    uint64_t commit3 = p->stage_ns[WSAP_LATENCY_STAGE_COMMIT];
    assert(commit3);
    assert(wsap_latency_probe_frame_target() == 3);

    wsap_latency_probe_presented(2, 40000, 45000, 8333333,
                                 WSAP_LATENCY_PRESENTATION_VSYNC);
    assert(wsap_latency_probe_shm_presented(p) == 0);
    assert(p->presentation_flags == 0 && p->presentation_ns == 0);

    wsap_latency_probe_presented(3, 0, 55000, 8333333,
                                 WSAP_LATENCY_PRESENTATION_VSYNC);
    assert(wsap_latency_probe_shm_discarded(p) == 3);
    assert(wsap_latency_probe_shm_presented(p) == 0);

    assert(wsap_latency_probe_frame_target() == 3);
    wsap_latency_probe_complete();
    assert(p->stage_ns[WSAP_LATENCY_STAGE_COMMIT] == commit3);
    wsap_latency_probe_presented(3, 50000, 60000, 8333333,
                                 WSAP_LATENCY_PRESENTATION_VSYNC);
    assert(wsap_latency_probe_shm_presented(p) == 3);
    assert(wsap_latency_probe_shm_presentation_supported(p) == 1);
    assert(p->presentation_ns == 50000);
    assert(p->presentation_received_ns == 60000);
    assert(p->presentation_refresh_ns == 8333333);
    assert(p->presentation_flags == WSAP_LATENCY_PRESENTATION_VSYNC);
    assert(wsap_latency_probe_frame_target() == 0);

    wsap_latency_probe_presented(3, 90000, 95000, 4166667, 0);
    assert(wsap_latency_probe_shm_presented(p) == 3);
    assert(p->presentation_ns == 50000);
    assert(p->presentation_received_ns == 60000);
    assert(p->presentation_refresh_ns == 8333333);
    assert(p->presentation_flags == WSAP_LATENCY_PRESENTATION_VSYNC);

    start_sample(p, 4);
    assert(wsap_latency_probe_frame_target() == 4);
    wsap_latency_probe_complete();
    wsap_latency_probe_presented(4, 0, 70000, 8333333,
                                 WSAP_LATENCY_PRESENTATION_VSYNC);
    assert(wsap_latency_probe_shm_discarded(p) == 4);
    assert(wsap_latency_probe_shm_presented(p) == 3);
    assert(p->presentation_ns == 50000);
    assert(p->presentation_received_ns == 60000);
    assert(p->presentation_flags == WSAP_LATENCY_PRESENTATION_VSYNC);

    start_sample(p, 5);
    wsap_latency_probe_complete();
    wsap_latency_probe_presented(4, 80000, 90000, 8333333, 0);
    assert(wsap_latency_probe_shm_discarded(p) == 4);
    assert(wsap_latency_probe_shm_presented(p) == 3);
    wsap_latency_probe_presented(5, 80000, 90000, 4166667, 0);
    assert(wsap_latency_probe_shm_presented(p) == 5);
    assert(p->presentation_ns == 80000);
    assert(p->presentation_refresh_ns == 4166667);
    assert(p->presentation_flags == 0);
    assert(wsap_latency_probe_frame_target() == 0);

    wsap_latency_probe_presented(0, 1, 2, 3, 0);
    assert(wsap_latency_probe_shm_presented(p) == 5);
    assert(p->presentation_ns == 80000);

    start_sample(p, 6);
    assert(wsap_latency_probe_frame_target() == 6);
    wsap_latency_probe_presented(6, 110000, 120000, 8333333,
                                 WSAP_LATENCY_PRESENTATION_VSYNC);
    assert(wsap_latency_probe_shm_presented(p) == 6);
    assert(wsap_latency_probe_shm_completed(p) == 5);
    wsap_latency_probe_complete();
    assert(wsap_latency_probe_shm_completed(p) == 6);
    uint64_t stages6[WSAP_LATENCY_STAGE_COUNT];
    memcpy(stages6, p->stage_ns, sizeof(stages6));
    for (int i = 0; i < WSAP_LATENCY_STAGE_COUNT; i++) {
        assert(stages6[i]);
        if (i) {
            assert(stages6[i] >= stages6[i - 1]);
        }
    }
    wsap_latency_probe_complete();
    assert(memcmp(p->stage_ns, stages6, sizeof(stages6)) == 0);
    assert(wsap_latency_probe_shm_completed(p) == 6);

    for (unsigned long long round = 0; round < 200; round++) {
        unsigned long long id = 1000u + round;
        start_sample(p, id);
        wsap_latency_probe_complete();
        wsap_latency_probe_shm_set_presented(p, 0);
        p->presentation_ns = 0;
        p->presentation_received_ns = 0;
        p->presentation_refresh_ns = 0;
        p->presentation_flags = 0;
        _Atomic int ready = 0;
        struct reporter reporters[REPORTERS];
        pthread_t threads[REPORTERS];
        for (int i = 0; i < REPORTERS; i++) {
            reporters[i] = (struct reporter){
                .ready = &ready,
                .sample = id,
                .presented_ns = 1000000ull + (unsigned long long)i * 1000u,
                .refresh_ns = 8333333u - (uint32_t)i,
                .flags = (i % 2) ? 0u : WSAP_LATENCY_PRESENTATION_VSYNC,
            };
            assert(pthread_create(&threads[i], NULL, report, &reporters[i]) == 0);
        }
        for (uint64_t deadline = wui_tk_time_now_ns() + 5000000000ull;
             wui_tk_time_now_ns() < deadline &&
             wsap_latency_probe_shm_presented(p) != id;) {
            sched_yield();
        }
        assert(wsap_latency_probe_shm_presented(p) == id);
        assert(record_of(p, reporters));
        for (int i = 0; i < REPORTERS; i++) {
            assert(pthread_join(threads[i], NULL) == 0);
        }
        assert(record_of(p, reporters));
        uint64_t taken = p->presentation_ns;
        wsap_latency_probe_presented(id, 7000000, 7001000, 1000000, 0);
        assert(p->presentation_ns == taken);
    }

    assert(wsap_latency_probe_flags_from_host(0u) == 0u);
    assert(wsap_latency_probe_flags_from_host(
               WUI_TK_HOST_PRESENT_VSYNC | WUI_TK_HOST_PRESENT_HW_CLOCK |
               WUI_TK_HOST_PRESENT_HW_COMPLETION | WUI_TK_HOST_PRESENT_ZERO_COPY |
               WUI_TK_HOST_PRESENT_FIXED_RATE | WUI_TK_HOST_PRESENT_VARIABLE_RATE) ==
           (WSAP_LATENCY_PRESENTATION_VSYNC | WSAP_LATENCY_PRESENTATION_HW_CLOCK |
            WSAP_LATENCY_PRESENTATION_HW_COMPLETION | WSAP_LATENCY_PRESENTATION_ZERO_COPY));
    assert(wsap_latency_probe_flags_from_host(
               WUI_TK_HOST_PRESENT_ESTIMATED | WUI_TK_HOST_PRESENT_FIXED_RATE) ==
           WSAP_LATENCY_PRESENTATION_ESTIMATED);
    assert(wsap_latency_probe_flags_from_host(
               WUI_TK_HOST_PRESENT_ESTIMATED | WUI_TK_HOST_PRESENT_VSYNC |
               WUI_TK_HOST_PRESENT_HW_CLOCK | WUI_TK_HOST_PRESENT_HW_COMPLETION |
               WUI_TK_HOST_PRESENT_ZERO_COPY) ==
           (WSAP_LATENCY_PRESENTATION_ESTIMATED | WSAP_LATENCY_PRESENTATION_ZERO_COPY));
    assert(wsap_latency_probe_flags_from_host(WUI_TK_HOST_PRESENT_UNTRACKED) == 0u);

    start_sample(p, 7);
    wsap_latency_probe_complete();
    wsap_latency_probe_presented(
        7, 130000, 140000, 16666667,
        wsap_latency_probe_flags_from_host(
            WUI_TK_HOST_PRESENT_ESTIMATED | WUI_TK_HOST_PRESENT_FIXED_RATE));
    assert(wsap_latency_probe_shm_presented(p) == 7);
    assert(p->presentation_ns == 130000);
    assert(p->presentation_received_ns == 140000);
    assert(p->presentation_refresh_ns == 16666667);
    assert(p->presentation_flags == WSAP_LATENCY_PRESENTATION_ESTIMATED);

    late_reports_across_requests(p);

    munmap(p, sizeof(*p));
    return 0;
}
