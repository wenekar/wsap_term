#ifndef WSAP_SESSION_LATENCY_PROBE_H
#define WSAP_SESSION_LATENCY_PROBE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WSAP_LATENCY_PRESENTATION_VSYNC (1u << 0)
#define WSAP_LATENCY_PRESENTATION_HW_CLOCK (1u << 1)
#define WSAP_LATENCY_PRESENTATION_HW_COMPLETION (1u << 2)
#define WSAP_LATENCY_PRESENTATION_ZERO_COPY (1u << 3)
#define WSAP_LATENCY_PRESENTATION_ESTIMATED (1u << 8)

typedef enum wsap_latency_stage {
    WSAP_LATENCY_STAGE_KEY_IN = 0,
    WSAP_LATENCY_STAGE_PTY_WRITTEN = 1,
    WSAP_LATENCY_STAGE_PTY_READ = 2,
    WSAP_LATENCY_STAGE_RENDER_START = 3,
    WSAP_LATENCY_STAGE_COMMIT = 4,
    WSAP_LATENCY_STAGE_COUNT = 5
} wsap_latency_stage;

/* Shared-memory latency probe layout. Fields match atomic 32/64-bit ABI; use the
 * wsap_latency_probe_shm_* helpers for atomic cross-thread and cross-process reads and writes. */
typedef struct wsap_latency_probe_shm {
    uint32_t focused;
    uint32_t ready;
    uint64_t focus_losses;
    uint32_t presentation_supported;
    uint32_t fullscreen;
    uint64_t request;
    uint64_t completed;
    uint64_t presented;
    uint64_t stage_ns[WSAP_LATENCY_STAGE_COUNT];
    uint64_t presentation_ns;
    uint64_t presentation_received_ns;
    uint32_t presentation_refresh_ns;
    uint32_t presentation_flags;
    uint64_t discarded;
} wsap_latency_probe_shm;

bool wsap_latency_probe_init(void);
bool wsap_latency_probe_active(void);
void wsap_latency_probe_complete(void);
void wsap_latency_probe_set_focus(bool focused);
void wsap_latency_probe_stage(wsap_latency_stage stage);
void wsap_latency_probe_scan_output(const char *data, size_t len);
void wsap_latency_probe_fullscreen(bool fullscreen);
uint64_t wsap_latency_probe_frame_target(void);
uint32_t wsap_latency_probe_flags_from_host(uint32_t host_flags);
void wsap_latency_probe_presented(
    uint64_t sample,
    uint64_t presented_ns,
    uint64_t received_ns,
    uint32_t refresh_ns,
    uint32_t flags);

void wsap_latency_probe_shm_set_request(wsap_latency_probe_shm *shm, uint64_t sample);
uint64_t wsap_latency_probe_shm_request(const wsap_latency_probe_shm *shm);
uint64_t wsap_latency_probe_shm_completed(const wsap_latency_probe_shm *shm);
uint64_t wsap_latency_probe_shm_presented(const wsap_latency_probe_shm *shm);
void wsap_latency_probe_shm_set_presented(wsap_latency_probe_shm *shm, uint64_t sample);
uint64_t wsap_latency_probe_shm_discarded(const wsap_latency_probe_shm *shm);
uint32_t wsap_latency_probe_shm_presentation_supported(const wsap_latency_probe_shm *shm);
uint32_t wsap_latency_probe_shm_focused(const wsap_latency_probe_shm *shm);
uint32_t wsap_latency_probe_shm_ready(const wsap_latency_probe_shm *shm);
uint32_t wsap_latency_probe_shm_fullscreen(const wsap_latency_probe_shm *shm);
uint64_t wsap_latency_probe_shm_focus_losses(const wsap_latency_probe_shm *shm);

#endif /* WSAP_SESSION_LATENCY_PROBE_H */
