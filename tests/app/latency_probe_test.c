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

static void assert_presentation(const wsap_latency_probe_shm *p, uint64_t sample,
                                uint64_t presented_ns, uint64_t received_ns,
                                uint32_t refresh_ns, uint32_t flags)
{
    assert(wsap_latency_probe_shm_presented(p) == sample);
    assert(p->presentation_ns == presented_ns);
    assert(p->presentation_received_ns == received_ns);
    assert(p->presentation_refresh_ns == refresh_ns);
    assert(p->presentation_flags == flags);
}

static void assert_stages_monotonic(const uint64_t stages[WSAP_LATENCY_STAGE_COUNT])
{
    for (int i = 0; i < WSAP_LATENCY_STAGE_COUNT; i++) {
        assert(stages[i]);
        if (i) {
            assert(stages[i] >= stages[i - 1]);
        }
    }
}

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

enum { REPORTERS = 8, CONCURRENT_ROUNDS = 200, LATE_ROUNDS = 100 };

struct reporter {
    uint64_t sample;
    uint64_t presented_ns;
    uint32_t refresh_ns;
    uint32_t flags;
};

struct reporter_pool {
    _Atomic uint64_t epoch;
    _Atomic int ready;
    _Atomic int done;
    _Atomic bool stop;
    struct reporter items[REPORTERS];
};

struct reporter_arg {
    struct reporter_pool *pool;
    int index;
};

static void *report(void *ud)
{
    struct reporter_arg *arg = ud;
    struct reporter_pool *pool = arg->pool;
    uint64_t seen = 0;
    for (;;) {
        uint64_t cur;
        while ((cur = atomic_load_explicit(&pool->epoch, memory_order_acquire)) == seen) {
            if (atomic_load_explicit(&pool->stop, memory_order_acquire)) {
                return NULL;
            }
            sched_yield();
        }
        seen = cur;
        struct reporter r = pool->items[arg->index];
        atomic_fetch_add_explicit(&pool->ready, 1, memory_order_acq_rel);
        while (atomic_load_explicit(&pool->ready, memory_order_acquire) < REPORTERS) {
            sched_yield();
        }
        wsap_latency_probe_presented(r.sample, r.presented_ns, r.presented_ns + 1000u,
                                     r.refresh_ns, r.flags);
        atomic_fetch_add_explicit(&pool->done, 1, memory_order_release);
    }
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

static void concurrent_reporters(wsap_latency_probe_shm *p)
{
    struct reporter_pool pool = {0};
    struct reporter_arg args[REPORTERS];
    pthread_t threads[REPORTERS];
    for (int i = 0; i < REPORTERS; i++) {
        args[i] = (struct reporter_arg){ .pool = &pool, .index = i };
        assert(pthread_create(&threads[i], NULL, report, &args[i]) == 0);
    }

    for (unsigned long long round = 0; round < CONCURRENT_ROUNDS; round++) {
        unsigned long long id = 1000u + round;
        start_sample(p, id);
        wsap_latency_probe_complete();
        wsap_latency_probe_shm_set_presented(p, 0);
        p->presentation_ns = 0;
        p->presentation_received_ns = 0;
        p->presentation_refresh_ns = 0;
        p->presentation_flags = 0;
        for (int i = 0; i < REPORTERS; i++) {
            pool.items[i] = (struct reporter){
                .sample = id,
                .presented_ns = 1000000ull + (unsigned long long)i * 1000u,
                .refresh_ns = 8333333u - (uint32_t)i,
                .flags = (i % 2) ? 0u : WSAP_LATENCY_PRESENTATION_VSYNC,
            };
        }
        atomic_store_explicit(&pool.ready, 0, memory_order_relaxed);
        atomic_store_explicit(&pool.done, 0, memory_order_relaxed);
        atomic_store_explicit(&pool.epoch, round + 1u, memory_order_release);

        for (uint64_t deadline = wui_tk_time_now_ns() + 5000000000ull;
             wui_tk_time_now_ns() < deadline &&
             wsap_latency_probe_shm_presented(p) != id;) {
            sched_yield();
        }
        assert(wsap_latency_probe_shm_presented(p) == id);
        assert(record_of(p, pool.items));
        for (uint64_t deadline = wui_tk_time_now_ns() + 5000000000ull;
             wui_tk_time_now_ns() < deadline &&
             atomic_load_explicit(&pool.done, memory_order_acquire) < REPORTERS;) {
            sched_yield();
        }
        assert(atomic_load_explicit(&pool.done, memory_order_acquire) == REPORTERS);
        assert(record_of(p, pool.items));
        uint64_t taken = p->presentation_ns;
        wsap_latency_probe_presented(id, 7000000, 7001000, 1000000, 0);
        assert(p->presentation_ns == taken);
    }

    atomic_store_explicit(&pool.stop, true, memory_order_release);
    for (int i = 0; i < REPORTERS; i++) {
        assert(pthread_join(threads[i], NULL) == 0);
    }
}

struct late_pool {
    wsap_latency_probe_shm *p;
    _Atomic uint64_t epoch;
    _Atomic bool stop_round;
    _Atomic bool stop_all;
    _Atomic unsigned long calls;
    _Atomic unsigned long reads;
    _Atomic int done;
    uint64_t old_sample;
    uint64_t cur_sample;
    bool changed;
    bool regressed;
};

struct late_arg {
    struct late_pool *pool;
    int index;
};

static void *report_late(void *ud)
{
    struct late_arg *arg = ud;
    struct late_pool *pool = arg->pool;
    uint64_t presented_ns = 3000000ull + (unsigned long long)arg->index * 1000u;
    uint64_t seen = 0;
    for (;;) {
        uint64_t cur;
        while ((cur = atomic_load_explicit(&pool->epoch, memory_order_acquire)) == seen) {
            if (atomic_load_explicit(&pool->stop_all, memory_order_acquire)) {
                return NULL;
            }
            sched_yield();
        }
        seen = cur;
        uint64_t sample = pool->old_sample;
        while (!atomic_load_explicit(&pool->stop_round, memory_order_acquire)) {
            wsap_latency_probe_presented(sample, presented_ns, presented_ns + 1000u,
                                         8333333u, 0u);
            atomic_fetch_add_explicit(&pool->calls, 1, memory_order_relaxed);
        }
        atomic_fetch_add_explicit(&pool->done, 1, memory_order_release);
    }
}

static void *read_record(void *ud)
{
    struct late_pool *pool = ud;
    uint64_t seen = 0;
    for (;;) {
        uint64_t cur;
        while ((cur = atomic_load_explicit(&pool->epoch, memory_order_acquire)) == seen) {
            if (atomic_load_explicit(&pool->stop_all, memory_order_acquire)) {
                return NULL;
            }
            sched_yield();
        }
        seen = cur;
        uint64_t sample = pool->cur_sample;
        bool saw_cur = false;
        while (!atomic_load_explicit(&pool->stop_round, memory_order_acquire)) {
            uint64_t id = wsap_latency_probe_shm_presented(pool->p);
            if (id != sample) {
                if (saw_cur && id) {
                    pool->regressed = true;
                }
                continue;
            }
            saw_cur = true;
            atomic_fetch_add_explicit(&pool->reads, 1, memory_order_release);
            if (pool->p->presentation_ns != 4000000u ||
                pool->p->presentation_received_ns != 4001000u ||
                pool->p->presentation_refresh_ns != 4166667u ||
                pool->p->presentation_flags != WSAP_LATENCY_PRESENTATION_VSYNC) {
                pool->changed = true;
            }
        }
        atomic_fetch_add_explicit(&pool->done, 1, memory_order_release);
    }
}

static void late_reports_across_requests(wsap_latency_probe_shm *p)
{
    struct late_pool pool = { .p = p };
    struct late_arg args[REPORTERS];
    pthread_t threads[REPORTERS];
    pthread_t reader_thread;
    for (int i = 0; i < REPORTERS; i++) {
        args[i] = (struct late_arg){ .pool = &pool, .index = i };
        assert(pthread_create(&threads[i], NULL, report_late, &args[i]) == 0);
    }
    assert(pthread_create(&reader_thread, NULL, read_record, &pool) == 0);

    for (int round = 0; round < LATE_ROUNDS; round++) {
        uint64_t old = 20000u + 2u * (uint64_t)round;
        uint64_t cur = old + 1u;
        start_sample(p, old);
        wsap_latency_probe_complete();
        wsap_latency_probe_presented(old, 2000000u, 2001000u, 8333333u, 0u);
        assert(wsap_latency_probe_shm_presented(p) == old);

        pool.old_sample = old;
        pool.cur_sample = cur;
        pool.changed = false;
        pool.regressed = false;
        atomic_store_explicit(&pool.calls, 0, memory_order_relaxed);
        atomic_store_explicit(&pool.reads, 0, memory_order_relaxed);
        atomic_store_explicit(&pool.done, 0, memory_order_relaxed);
        atomic_store_explicit(&pool.stop_round, false, memory_order_relaxed);
        atomic_store_explicit(&pool.epoch, (uint64_t)round + 1u, memory_order_release);

        for (uint64_t deadline = wui_tk_time_now_ns() + 2000000000ull;
             wui_tk_time_now_ns() < deadline &&
             atomic_load_explicit(&pool.calls, memory_order_relaxed) <
                 (unsigned long)REPORTERS * 16;) {
            sched_yield();
        }
        wsap_latency_probe_shm_set_request(p, cur);
        wsap_latency_probe_presented(cur, 4000000u, 4001000u, 4166667u,
                                     WSAP_LATENCY_PRESENTATION_VSYNC);
        assert(wsap_latency_probe_shm_presented(p) == cur);
        for (uint64_t deadline = wui_tk_time_now_ns() + 2000000000ull;
             wui_tk_time_now_ns() < deadline &&
             !atomic_load_explicit(&pool.reads, memory_order_acquire);) {
            sched_yield();
        }

        atomic_store_explicit(&pool.stop_round, true, memory_order_release);
        for (uint64_t deadline = wui_tk_time_now_ns() + 5000000000ull;
             wui_tk_time_now_ns() < deadline &&
             atomic_load_explicit(&pool.done, memory_order_acquire) < REPORTERS + 1;) {
            sched_yield();
        }
        assert(atomic_load_explicit(&pool.done, memory_order_acquire) == REPORTERS + 1);
        assert(!pool.changed);
        assert(!pool.regressed);
        assert(atomic_load_explicit(&pool.reads, memory_order_acquire) > 0);
        assert_presentation(p, cur, 4000000u, 4001000u, 4166667u,
                            WSAP_LATENCY_PRESENTATION_VSYNC);
    }

    atomic_store_explicit(&pool.stop_all, true, memory_order_release);
    for (int i = 0; i < REPORTERS; i++) {
        assert(pthread_join(threads[i], NULL) == 0);
    }
    assert(pthread_join(reader_thread, NULL) == 0);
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
    assert_presentation(p, 0, 0, 0, 0, 0);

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

    assert_stages_monotonic(p->stage_ns);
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
    assert_presentation(p, 0, 0, 0, 0, 0);

    wsap_latency_probe_presented(3, 0, 55000, 8333333,
                                 WSAP_LATENCY_PRESENTATION_VSYNC);
    assert(wsap_latency_probe_shm_discarded(p) == 3);
    assert(wsap_latency_probe_shm_presented(p) == 0);

    assert(wsap_latency_probe_frame_target() == 3);
    wsap_latency_probe_complete();
    assert(p->stage_ns[WSAP_LATENCY_STAGE_COMMIT] == commit3);
    wsap_latency_probe_presented(3, 50000, 60000, 8333333,
                                 WSAP_LATENCY_PRESENTATION_VSYNC);
    assert(wsap_latency_probe_shm_presentation_supported(p) == 1);
    assert_presentation(p, 3, 50000, 60000, 8333333, WSAP_LATENCY_PRESENTATION_VSYNC);
    assert(wsap_latency_probe_frame_target() == 0);

    wsap_latency_probe_presented(3, 90000, 95000, 4166667, 0);
    assert_presentation(p, 3, 50000, 60000, 8333333, WSAP_LATENCY_PRESENTATION_VSYNC);

    start_sample(p, 4);
    assert(wsap_latency_probe_frame_target() == 4);
    wsap_latency_probe_complete();
    wsap_latency_probe_presented(4, 0, 70000, 8333333,
                                 WSAP_LATENCY_PRESENTATION_VSYNC);
    assert(wsap_latency_probe_shm_discarded(p) == 4);
    assert_presentation(p, 3, 50000, 60000, 8333333, WSAP_LATENCY_PRESENTATION_VSYNC);

    start_sample(p, 5);
    wsap_latency_probe_complete();
    wsap_latency_probe_presented(4, 80000, 90000, 8333333, 0);
    assert(wsap_latency_probe_shm_discarded(p) == 4);
    assert(wsap_latency_probe_shm_presented(p) == 3);
    wsap_latency_probe_presented(5, 80000, 90000, 4166667, 0);
    assert_presentation(p, 5, 80000, 90000, 4166667, 0);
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
    assert_stages_monotonic(stages6);
    wsap_latency_probe_complete();
    assert(memcmp(p->stage_ns, stages6, sizeof(stages6)) == 0);
    assert(wsap_latency_probe_shm_completed(p) == 6);

    concurrent_reporters(p);

    static const struct { uint32_t in, want; } flag_cases[] = {
        { 0u, 0u },
        { WUI_TK_HOST_PRESENT_VSYNC | WUI_TK_HOST_PRESENT_HW_CLOCK |
              WUI_TK_HOST_PRESENT_HW_COMPLETION | WUI_TK_HOST_PRESENT_ZERO_COPY |
              WUI_TK_HOST_PRESENT_FIXED_RATE | WUI_TK_HOST_PRESENT_VARIABLE_RATE,
          WSAP_LATENCY_PRESENTATION_VSYNC | WSAP_LATENCY_PRESENTATION_HW_CLOCK |
              WSAP_LATENCY_PRESENTATION_HW_COMPLETION | WSAP_LATENCY_PRESENTATION_ZERO_COPY },
        { WUI_TK_HOST_PRESENT_ESTIMATED | WUI_TK_HOST_PRESENT_FIXED_RATE,
          WSAP_LATENCY_PRESENTATION_ESTIMATED },
        { WUI_TK_HOST_PRESENT_ESTIMATED | WUI_TK_HOST_PRESENT_VSYNC |
              WUI_TK_HOST_PRESENT_HW_CLOCK | WUI_TK_HOST_PRESENT_HW_COMPLETION |
              WUI_TK_HOST_PRESENT_ZERO_COPY,
          WSAP_LATENCY_PRESENTATION_ESTIMATED | WSAP_LATENCY_PRESENTATION_ZERO_COPY },
        { WUI_TK_HOST_PRESENT_UNTRACKED, 0u },
    };
    for (size_t i = 0; i < sizeof(flag_cases) / sizeof(flag_cases[0]); i++) {
        assert(wsap_latency_probe_flags_from_host(flag_cases[i].in) == flag_cases[i].want);
    }

    start_sample(p, 7);
    wsap_latency_probe_complete();
    wsap_latency_probe_presented(
        7, 130000, 140000, 16666667,
        wsap_latency_probe_flags_from_host(
            WUI_TK_HOST_PRESENT_ESTIMATED | WUI_TK_HOST_PRESENT_FIXED_RATE));
    assert_presentation(p, 7, 130000, 140000, 16666667,
                        WSAP_LATENCY_PRESENTATION_ESTIMATED);

    late_reports_across_requests(p);

    munmap(p, sizeof(*p));
    return 0;
}
