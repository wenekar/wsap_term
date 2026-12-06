/* Shared-memory input-to-presentation latency probe for wsap_term. */

#ifndef _WIN32
#  ifndef _POSIX_C_SOURCE
#    define _POSIX_C_SOURCE 200809L
#  endif
#endif

#include "session/latency_probe.h"

#include <wui_tk/platform.h>
#include <wui_tk/types.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#  include <fcntl.h>
#  include <pthread.h>
#  include <sys/mman.h>
#  include <unistd.h>
#endif

uint32_t wsap_latency_probe_flags_from_host(uint32_t host_flags)
{
    uint32_t flags = 0;
    /* Estimated reports carry platform scheduling times rather than display scanout times,
     * so keep display-timing bits clear when WUI_TK_HOST_PRESENT_ESTIMATED is set. */
    if (host_flags & WUI_TK_HOST_PRESENT_ESTIMATED) {
        flags |= WSAP_LATENCY_PRESENTATION_ESTIMATED;
    } else {
        if (host_flags & WUI_TK_HOST_PRESENT_VSYNC) {
            flags |= WSAP_LATENCY_PRESENTATION_VSYNC;
        }
        if (host_flags & WUI_TK_HOST_PRESENT_HW_CLOCK) {
            flags |= WSAP_LATENCY_PRESENTATION_HW_CLOCK;
        }
        if (host_flags & WUI_TK_HOST_PRESENT_HW_COMPLETION) {
            flags |= WSAP_LATENCY_PRESENTATION_HW_COMPLETION;
        }
    }
    if (host_flags & WUI_TK_HOST_PRESENT_ZERO_COPY) {
        flags |= WSAP_LATENCY_PRESENTATION_ZERO_COPY;
    }
    return flags;
}

#ifndef _WIN32

static wsap_latency_probe_shm *g_probe;

/* Guards publication of a single presentation record across concurrent display
 * threads and concurrent benchmark readers. Holds no callback or renderer work. */
static pthread_mutex_t g_present_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_published_sample;

static uint64_t g_active;
static uint64_t g_rendered;
static uint64_t g_stamps[WSAP_LATENCY_STAGE_COUNT];
static uint64_t g_pending;

/* Guards stage timestamps and OSC marker state shared between the PTY worker
 * thread and the UI loop thread. Holds no callback. */
static pthread_mutex_t g_state_lock = PTHREAD_MUTEX_INITIALIZER;

static inline uint32_t load_u32_acq(const uint32_t *p)
{
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}

static inline uint64_t load_u64_acq(const uint64_t *p)
{
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}

static inline uint64_t load_u64_rlx(const uint64_t *p)
{
    return __atomic_load_n(p, __ATOMIC_RELAXED);
}

static inline void store_u32_rel(uint32_t *p, uint32_t v)
{
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
}

static inline void store_u32_rlx(uint32_t *p, uint32_t v)
{
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
}

static inline void store_u64_rel(uint64_t *p, uint64_t v)
{
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
}

static inline void store_u64_rlx(uint64_t *p, uint64_t v)
{
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
}

bool wsap_latency_probe_init(void)
{
    if (g_probe) {
        return true;
    }
    const char *path = getenv("WSAP_LATENCY_PROBE");
    if (!path || !*path) {
        return false;
    }

    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0 || ftruncate(fd, (off_t)sizeof(*g_probe)) < 0) {
        fprintf(stderr, "latency probe: cannot set up %s\n", path);
        if (fd >= 0) {
            close(fd);
        }
        return false;
    }
    void *map = mmap(NULL, sizeof(*g_probe), PROT_READ | PROT_WRITE,
                     MAP_SHARED, fd, 0);
    close(fd);
    if (map == MAP_FAILED) {
        fprintf(stderr, "latency probe: mmap failed\n");
        return false;
    }
    g_probe = (wsap_latency_probe_shm *)map;
    return true;
}

bool wsap_latency_probe_active(void)
{
    return g_probe != NULL;
}

static void sync_request_locked(void)
{
    if (!g_probe) {
        return;
    }
    uint64_t id = load_u64_acq(&g_probe->request);
    if (id != g_active) {
        g_active = id;
        g_rendered = 0;
        memset(g_stamps, 0, sizeof(g_stamps));
    }
}

static void stage_locked(wsap_latency_stage stage)
{
    if (!g_probe) {
        return;
    }
    if (!g_active || load_u64_rlx(&g_probe->completed) == g_active) {
        return;
    }
    if (stage == WSAP_LATENCY_STAGE_RENDER_START) {
        if (!g_stamps[WSAP_LATENCY_STAGE_PTY_READ]) {
            return;
        }
        g_rendered = g_active;
    }
    if ((unsigned)stage < WSAP_LATENCY_STAGE_COUNT && !g_stamps[stage]) {
        g_stamps[stage] = wui_tk_time_now_ns();
    }
}

void wsap_latency_probe_stage(wsap_latency_stage stage)
{
    if (!g_probe) {
        return;
    }
    pthread_mutex_lock(&g_state_lock);
    sync_request_locked();
    stage_locked(stage);
    pthread_mutex_unlock(&g_state_lock);
}

void wsap_latency_probe_scan_output(const char *data, size_t len)
{
    if (!g_probe || !data) {
        return;
    }
    static char marker[64];
    static size_t used;
    pthread_mutex_lock(&g_state_lock);
    sync_request_locked();
    for (size_t i = 0; i < len; i++) {
        if (g_pending) {
            if (data[i] == 'a' && g_pending == g_active &&
                g_stamps[WSAP_LATENCY_STAGE_KEY_IN]) {
                stage_locked(WSAP_LATENCY_STAGE_PTY_READ);
            }
            g_pending = 0;
        }
        if (data[i] == '\033') {
            used = 0;
        }
        if (used < sizeof(marker) - 1u) {
            marker[used++] = data[i];
        }
        if (data[i] == '\007') {
            marker[used] = '\0';
            unsigned long long id = 0;
            int end = 0;
            if (sscanf(marker, "\033]777;latency=%llu\007%n", &id, &end) == 1 &&
                end == (int)used && id == g_active) {
                g_pending = id;
            }
            used = 0;
        }
    }
    pthread_mutex_unlock(&g_state_lock);
}

static uint64_t waiting_sample(void)
{
    if (!g_probe) {
        return 0;
    }
    pthread_mutex_lock(&g_state_lock);
    sync_request_locked();
    uint64_t sample = 0;
    if (g_rendered) {
        if (load_u64_acq(&g_probe->presented) != g_rendered) {
            sample = g_rendered;
        }
    }
    pthread_mutex_unlock(&g_state_lock);
    return sample;
}

void wsap_latency_probe_complete(void)
{
    if (!g_probe) {
        return;
    }
    pthread_mutex_lock(&g_state_lock);
    sync_request_locked();
    uint64_t id = g_rendered;
    if (!id) {
        pthread_mutex_unlock(&g_state_lock);
        return;
    }
    if (load_u64_rlx(&g_probe->completed) == id) {
        pthread_mutex_unlock(&g_state_lock);
        return;
    }
    if (!g_stamps[WSAP_LATENCY_STAGE_COMMIT]) {
        g_stamps[WSAP_LATENCY_STAGE_COMMIT] = wui_tk_time_now_ns();
    }
    memcpy(g_probe->stage_ns, g_stamps, sizeof(g_probe->stage_ns));
    store_u64_rel(&g_probe->completed, id);
    pthread_mutex_unlock(&g_state_lock);
}

uint64_t wsap_latency_probe_frame_target(void)
{
    return waiting_sample();
}

void wsap_latency_probe_presented(
    uint64_t sample,
    uint64_t presented_ns,
    uint64_t received_ns,
    uint32_t refresh_ns,
    uint32_t flags)
{
    if (!g_probe) {
        return;
    }
    if (presented_ns) {
        store_u32_rel(&g_probe->presentation_supported, 1u);
    }
    if (!sample || load_u64_acq(&g_probe->request) != sample) {
        return;
    }
    pthread_mutex_lock(&g_present_lock);
    if (load_u64_acq(&g_probe->request) == sample && g_published_sample != sample) {
        if (!presented_ns) {
            store_u64_rlx(&g_probe->discarded, sample);
        } else {
            g_probe->presentation_ns = presented_ns;
            g_probe->presentation_received_ns = received_ns;
            g_probe->presentation_refresh_ns = refresh_ns;
            g_probe->presentation_flags = flags;
            g_published_sample = sample;
            store_u64_rel(&g_probe->presented, sample);
        }
    }
    pthread_mutex_unlock(&g_present_lock);
}

void wsap_latency_probe_set_focus(bool focused)
{
    if (!g_probe) {
        return;
    }
    if (!focused) {
        __atomic_fetch_add(&g_probe->focus_losses, 1u, __ATOMIC_RELAXED);
    }
    store_u32_rlx(&g_probe->focused, focused ? 1u : 0u);
}

void wsap_latency_probe_fullscreen(bool fullscreen)
{
    if (g_probe) {
        store_u32_rel(&g_probe->fullscreen, fullscreen ? 1u : 0u);
    }
}

void wsap_latency_probe_shm_set_request(wsap_latency_probe_shm *shm, uint64_t sample)
{
    if (shm) {
        store_u64_rel(&shm->request, sample);
    }
}

uint64_t wsap_latency_probe_shm_request(const wsap_latency_probe_shm *shm)
{
    return shm ? load_u64_acq(&shm->request) : 0u;
}

uint64_t wsap_latency_probe_shm_completed(const wsap_latency_probe_shm *shm)
{
    return shm ? load_u64_acq(&shm->completed) : 0u;
}

uint64_t wsap_latency_probe_shm_presented(const wsap_latency_probe_shm *shm)
{
    return shm ? load_u64_acq(&shm->presented) : 0u;
}

void wsap_latency_probe_shm_set_presented(wsap_latency_probe_shm *shm, uint64_t sample)
{
    if (shm) {
        store_u64_rel(&shm->presented, sample);
    }
}

uint64_t wsap_latency_probe_shm_discarded(const wsap_latency_probe_shm *shm)
{
    return shm ? load_u64_rlx(&shm->discarded) : 0u;
}

uint32_t wsap_latency_probe_shm_presentation_supported(const wsap_latency_probe_shm *shm)
{
    return shm ? load_u32_acq(&shm->presentation_supported) : 0u;
}

uint32_t wsap_latency_probe_shm_focused(const wsap_latency_probe_shm *shm)
{
    return shm ? load_u32_acq(&shm->focused) : 0u;
}

uint32_t wsap_latency_probe_shm_ready(const wsap_latency_probe_shm *shm)
{
    return shm ? load_u32_acq(&shm->ready) : 0u;
}

uint32_t wsap_latency_probe_shm_fullscreen(const wsap_latency_probe_shm *shm)
{
    return shm ? load_u32_acq(&shm->fullscreen) : 0u;
}

uint64_t wsap_latency_probe_shm_focus_losses(const wsap_latency_probe_shm *shm)
{
    return shm ? load_u64_rlx(&shm->focus_losses) : 0u;
}

#else

bool wsap_latency_probe_init(void) { return false; }
bool wsap_latency_probe_active(void) { return false; }
void wsap_latency_probe_complete(void) {}
void wsap_latency_probe_set_focus(bool focused) { (void)focused; }
void wsap_latency_probe_stage(wsap_latency_stage stage) { (void)stage; }
void wsap_latency_probe_scan_output(const char *data, size_t len) { (void)data; (void)len; }
void wsap_latency_probe_fullscreen(bool fullscreen) { (void)fullscreen; }
uint64_t wsap_latency_probe_frame_target(void) { return 0u; }
void wsap_latency_probe_presented(
    uint64_t sample, uint64_t presented_ns, uint64_t received_ns,
    uint32_t refresh_ns, uint32_t flags)
{
    (void)sample; (void)presented_ns; (void)received_ns; (void)refresh_ns; (void)flags;
}
void wsap_latency_probe_shm_set_request(wsap_latency_probe_shm *shm, uint64_t sample)
{
    if (shm) shm->request = sample;
}
uint64_t wsap_latency_probe_shm_request(const wsap_latency_probe_shm *shm) { return shm ? shm->request : 0u; }
uint64_t wsap_latency_probe_shm_completed(const wsap_latency_probe_shm *shm) { return shm ? shm->completed : 0u; }
uint64_t wsap_latency_probe_shm_presented(const wsap_latency_probe_shm *shm) { return shm ? shm->presented : 0u; }
void wsap_latency_probe_shm_set_presented(wsap_latency_probe_shm *shm, uint64_t sample)
{
    if (shm) shm->presented = sample;
}
uint64_t wsap_latency_probe_shm_discarded(const wsap_latency_probe_shm *shm) { return shm ? shm->discarded : 0u; }
uint32_t wsap_latency_probe_shm_presentation_supported(const wsap_latency_probe_shm *shm) { return shm ? shm->presentation_supported : 0u; }
uint32_t wsap_latency_probe_shm_focused(const wsap_latency_probe_shm *shm) { return shm ? shm->focused : 0u; }
uint32_t wsap_latency_probe_shm_ready(const wsap_latency_probe_shm *shm) { return shm ? shm->ready : 0u; }
uint32_t wsap_latency_probe_shm_fullscreen(const wsap_latency_probe_shm *shm) { return shm ? shm->fullscreen : 0u; }
uint64_t wsap_latency_probe_shm_focus_losses(const wsap_latency_probe_shm *shm) { return shm ? shm->focus_losses : 0u; }

#endif
