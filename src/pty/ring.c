#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

#include "pty/ring.h"
#include "pty/sync.h"
#include "yasl/yasl.h"

#include <wui_tk/platform.h>

#if defined(__APPLE__)
#include <sys/ucred.h>
#endif

/* The maximum number of bytes in one read from a source. The worker parses
 * each chunk before the next read, so this is also the size of its buffer. */
#define PTY_READ_SIZE PTY_CHUNK_MAX
#define PTY_SPIN_ITERS 128
#define PTY_SPIN_MIN_TOTAL 4096u
#define PTY_SPIN_MIN_READ 512u
#define PTY_SYNC_REQUEST_MS 100
/* The number of bytes that the worker parses between wake checks while a source
 * still has data. */
#define PTY_WAKE_BYTES (32u * 1024u)
/* The maximum number of output wakes in one interval. The Linux pty runs dry
 * after less than 1 KiB in a flood, so a wake at each dry source would wake the
 * loop thread tens of thousands of times a second. The limit exceeds one
 * because a shell can answer a key with several writes, and each of them must
 * wake the loop thread immediately. */
#define PTY_WAKE_BURST 4u
#define PTY_WAKE_INTERVAL_NS 1000000u
/* The poll timeout for a held wake. It must be at least PTY_WAKE_INTERVAL_NS,
 * so that the interval has ended when the worker requests the wake again. */
#define PTY_WAKE_HOLD_MS 1
/* Per-pass byte budget for one source before polling the other source and
 * control requests. Exceeding the kernel pipe buffer guarantees a single pass
 * drains everything an exited child wrote while preventing a flooding source
 * from starving stop requests or the other stream. */
#define PTY_PASS_BYTES (2u * PTY_PIPE_SIZE)

enum { PFD_SRC0, PFD_SRC1, PFD_REQUEST, PFD_SYNC, PFD_COUNT };

enum pump_result { PUMP_EMPTY, PUMP_EOF };

struct worker {
    struct pty_ring *r;
    struct pollfd pfd[PFD_COUNT];
    /* The number of parsed bytes that no wake covers. */
    size_t unsignaled;
    /* The start of the current wake interval and its number of wakes. */
    uint64_t interval_ns;
    unsigned interval_wakes;
    bool end_done;
};

static void event_signal(int fd)
{
    uint64_t one = 1;
    ssize_t n = write(fd, &one, sizeof(one));
    (void)n;
}

static void drain_fd(int fd)
{
    char drain[64];
    while (read(fd, drain, sizeof(drain)) > 0) {}
}

static inline void cpu_relax(void)
{
#if defined(__aarch64__)
    __asm__ volatile("yield" ::: "memory");
#elif defined(__x86_64__) || defined(__i386__)
    __asm__ volatile("pause" ::: "memory");
#endif
}

/* Wakes the loop thread once for the content that waits. A signal that is
 * already pending covers this content too: the loop thread drains all the
 * content before it reads wake_pending again. */
static void wake_consumer(struct pty_ring *r)
{
    if (atomic_exchange_explicit(&r->wake_pending, 1, memory_order_seq_cst) == 0)
        event_signal(r->event_wr);
}

void pty_ring_wake(struct pty_ring *r)
{
    if (r && r->event_wr >= 0)
        wake_consumer(r);
}

void pty_ring_hold_output(struct pty_ring *r)
{
    atomic_store_explicit(&r->output_held, 1, memory_order_seq_cst);
}

void pty_ring_resume_output(struct pty_ring *r)
{
    atomic_store_explicit(&r->output_held, 0, memory_order_seq_cst);
}

/* Wakes the loop thread for parsed output that no wake covers. While the
 * output is held, the loop thread reads it without a wake. */
static void release_output_wake(struct worker *w)
{
    if (!w->unsignaled)
        return;
    w->unsignaled = 0;
    if (atomic_load_explicit(&w->r->output_held, memory_order_seq_cst))
        return;
    w->interval_wakes++;
    wake_consumer(w->r);
}

/* Wakes the loop thread for parsed output, or holds the wake if the current
 * interval already has PTY_WAKE_BURST wakes. The caller must return to the
 * worker's poll loop, which requests a held wake again after a timeout. */
static void request_output_wake(struct worker *w)
{
    if (!w->unsignaled)
        return;
    uint64_t now = yasl_time_ns();
    if (now - w->interval_ns >= PTY_WAKE_INTERVAL_NS) {
        w->interval_ns = now;
        w->interval_wakes = 0;
    }
    if (w->interval_wakes < PTY_WAKE_BURST)
        release_output_wake(w);
}

static void publish_end(struct pty_ring *r)
{
    atomic_store_explicit(&r->end_published, 1, memory_order_release);
    if (r->event_wr >= 0)
        event_signal(r->event_wr);
}

static void close_source(struct worker *w, unsigned i)
{
    w->pfd[i].fd = -1;
}

/* Reads up to PTY_PASS_BYTES from one source into the terminal, delivering each
 * chunk to the data callback immediately to keep the kernel buffer drained. A
 * stop request terminates the pass after the current chunk. */
static enum pump_result pump(struct worker *w, unsigned i)
{
    struct pty_ring *r = w->r;
    int fd = r->src_fd[i];
    enum pump_result result = PUMP_EMPTY;
    size_t unchecked = 0;
#if defined(__APPLE__)
    size_t last_read = 0;
    int spin = 0;
#endif
    for (size_t total = 0; total < PTY_PASS_BYTES &&
                           !atomic_load_explicit(&r->stop, memory_order_relaxed);) {
        ssize_t n = read(fd, r->buf, PTY_READ_SIZE);
        if (n <= 0) {
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
#if defined(__APPLE__)
                /* Request the wake before any spin so a small burst does not
                 * wait for the spin to end. */
                request_output_wake(w);
                /* The pty returns short reads during a flood. Spin only after
                 * a large read or sustained burst so small echoes return to
                 * poll() immediately. */
                if ((total >= PTY_SPIN_MIN_TOTAL || last_read >= PTY_SPIN_MIN_READ) &&
                    ++spin <= PTY_SPIN_ITERS) {
                    cpu_relax();
                    continue;
                }
#endif
                break;
            }
            if (n < 0 && errno == EINTR)
                continue;
            result = PUMP_EOF;
            break;
        }
#if defined(__APPLE__)
        spin = 0;
        last_read = (size_t)n;
#endif
        r->cbs.data(r->ud, fd, r->buf, (size_t)n);
        total += (size_t)n;
        w->unsignaled += (size_t)n;
        unchecked += (size_t)n;
        if (unchecked >= PTY_WAKE_BYTES) {
            request_output_wake(w);
            unchecked = 0;
        }
    }
    request_output_wake(w);
    return result;
}

static void drain_source(struct worker *w, unsigned i)
{
    if (w->pfd[i].fd < 0)
        return;
    if (pump(w, i) == PUMP_EOF)
        close_source(w, i);
}

/* Drains up to one bounded pass per source after the child exits and publishes
 * end-of-output. Because PTY_PASS_BYTES exceeds kernel buffering, all data
 * written by the exited child arrives before the end callback, while surviving
 * background descendants cannot delay the exit notification indefinitely. */
static void serve_end(struct worker *w)
{
    if (w->end_done ||
        !atomic_load_explicit(&w->r->end_requested, memory_order_acquire))
        return;
    drain_source(w, PFD_SRC0);
    drain_source(w, PFD_SRC1);
    w->end_done = true;
    publish_end(w->r);
}

static bool sync_peer_trusted(int fd)
{
#if defined(__linux__)
    struct ucred cred;
    socklen_t len = sizeof(cred);
    return getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) == 0 &&
           cred.uid == getuid();
#else
    struct xucred cred;
    socklen_t len = sizeof(cred);
    return getsockopt(fd, 0, LOCAL_PEERCRED, &cred, &len) == 0 &&
           cred.cr_uid == getuid();
#endif
}

/* The child changes the stream that it writes to. Drain the stream that it
 * leaves before it sends the answer, so the terminal sees the bytes in program
 * order. */
static void serve_sync(struct worker *w)
{
    for (;;) {
#if defined(__linux__)
        int c = accept4(w->r->sync_fd, NULL, NULL, SOCK_CLOEXEC);
#else
        int c = accept(w->r->sync_fd, NULL, NULL);
        if (c >= 0)
            fcntl(c, F_SETFD, FD_CLOEXEC);
#endif
        if (c < 0)
            return;
        /* The peer can delay its request by up to PTY_SYNC_REQUEST_MS, which
         * is too long to hold a wake. */
        release_output_wake(w);
        char req = 0;
        struct pollfd pfd = { .fd = c, .events = POLLIN };
        if (sync_peer_trusted(c) &&
            poll(&pfd, 1, PTY_SYNC_REQUEST_MS) == 1 &&
            recv(c, &req, 1, 0) == 1 &&
            (req == PTY_SYNC_LEAVE_PIPE || req == PTY_SYNC_LEAVE_TTY)) {
            drain_source(w, req == PTY_SYNC_LEAVE_PIPE ? PFD_SRC0 : PFD_SRC1);
            (void)!send(c, &req, 1, PTY_SYNC_SEND_FLAGS);
        }
        close(c);
    }
}

static void *pty_ring_worker(void *arg)
{
    struct pty_ring *r = arg;
    wui_tk_platform_thread_interactive();
    struct worker w = {
        .r = r,
        .pfd = {
            [PFD_SRC0] = { .fd = r->src_fd[0], .events = POLLIN },
            [PFD_SRC1] = { .fd = r->src_fd[1], .events = POLLIN },
            [PFD_REQUEST] = { .fd = r->request_fd, .events = POLLIN },
            [PFD_SYNC] = { .fd = r->sync_fd, .events = POLLIN },
        },
    };

    while (!atomic_load_explicit(&r->stop, memory_order_relaxed) &&
           (w.pfd[PFD_SRC0].fd >= 0 || w.pfd[PFD_SRC1].fd >= 0)) {
        if (atomic_load_explicit(&r->end_requested, memory_order_acquire)) {
            serve_end(&w);
            break;
        }
        int pr = poll(w.pfd, PFD_COUNT, w.unsignaled ? PTY_WAKE_HOLD_MS : -1);
        if (pr < 0 && errno != EINTR)
            break;
        if (pr == 0)
            request_output_wake(&w);
        if (pr <= 0)
            continue;
        if (w.pfd[PFD_REQUEST].revents & POLLIN)
            drain_fd(r->request_fd);
        if (atomic_load_explicit(&r->stop, memory_order_relaxed))
            break;
        serve_end(&w);
        if (w.end_done)
            break;
        for (unsigned i = PFD_SRC0; i <= PFD_SRC1; i++) {
            if (w.pfd[i].fd >= 0 &&
                (w.pfd[i].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) &&
                pump(&w, i) == PUMP_EOF)
                close_source(&w, i);
        }
        if (w.pfd[PFD_SYNC].revents & POLLIN)
            serve_sync(&w);
    }
    release_output_wake(&w);
    atomic_store(&r->worker_done, 1);
    if (!atomic_load_explicit(&r->stop, memory_order_relaxed) &&
        atomic_load_explicit(&r->end_requested, memory_order_acquire) &&
        !w.end_done)
        publish_end(r);
    return NULL;
}

/* Drains the wake signal and notifies the loop thread. It parses no data. */
static void on_ring_event(void *ud, int fd, short revents)
{
    (void)revents;
    struct pty_ring *r = ud;
    drain_fd(fd);
    atomic_store_explicit(&r->wake_pending, 0, memory_order_seq_cst);
    /* Read the end flag before the wake callback. The worker publishes the end
     * after its last data callback, so this load sees every queued event, and
     * the wake callback delivers them before the end callback runs. */
    bool ending = !r->ended_delivered &&
        atomic_load_explicit(&r->end_published, memory_order_acquire);
    if (r->cbs.wake)
        r->cbs.wake(r->ud);
    if (!ending)
        return;
    r->ended_delivered = true;
    if (r->cbs.ended)
        r->cbs.ended(r->ud);
}

static void ring_release(struct pty_ring *r)
{
    if (r->event_watch > 0)
        yasl_loop_del_fd(r->loop, r->event_watch);
    r->event_watch = 0;
    wui_tk_proc_eventfd_close(r->event_fd, r->event_wr);
    r->event_fd = r->event_wr = -1;
    wui_tk_proc_eventfd_close(r->request_fd, r->request_wr);
    r->request_fd = r->request_wr = -1;
    if (r->buf) {
        munmap(r->buf, PTY_READ_SIZE);
        r->buf = NULL;
    }
    r->active = false;
}

int pty_ring_start(struct pty_ring *r, struct yasl_loop *loop, const struct pty *p,
                   const struct pty_ring_cbs *cbs, void *ud)
{
    int pipe_fd = pty_pipe_fd(p);
    int master = pty_master_fd(p);
    *r = (struct pty_ring){
        .loop = loop,
        .src_fd = { pipe_fd >= 0 ? pipe_fd : master,
                    pipe_fd >= 0 ? master : -1 },
        .sync_fd = pty_sync_fd(p),
        .event_fd = -1,
        .event_wr = -1,
        .request_fd = -1,
        .request_wr = -1,
        .cbs = *cbs,
        .ud = ud,
    };
    if (r->src_fd[0] < 0)
        return -1;
    r->buf = mmap(NULL, PTY_READ_SIZE, PROT_READ | PROT_WRITE,
                  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (!r->buf || r->buf == MAP_FAILED) {
        r->buf = NULL;
        return -1;
    }
    wui_tk_platform_madv_dontfork(r->buf, PTY_READ_SIZE);
    wui_tk_platform_madv_nohugepage(r->buf, PTY_READ_SIZE);
    r->event_fd = wui_tk_platform_eventfd(&r->event_wr);
    if (r->event_fd < 0)
        goto fail;
    r->request_fd = wui_tk_platform_eventfd(&r->request_wr);
    if (r->request_fd < 0)
        goto fail;
    r->event_watch = yasl_loop_add_fd(loop, r->event_fd, POLLIN, on_ring_event, r);
    if (r->event_watch <= 0 ||
        pthread_create(&r->thread, NULL, pty_ring_worker, r) != 0)
        goto fail;
    r->active = true;
    return 0;

fail:
    ring_release(r);
    return -1;
}

void pty_ring_stop(struct pty_ring *r)
{
    if (!r->active)
        return;
    atomic_store(&r->stop, 1);
    if (r->event_wr >= 0)
        event_signal(r->event_wr);
    if (r->request_wr >= 0)
        event_signal(r->request_wr);
    pthread_join(r->thread, NULL);
    ring_release(r);
}

void pty_ring_end(struct pty_ring *r)
{
    if (!r->active)
        return;
    atomic_store(&r->end_requested, 1);
    event_signal(r->request_wr);
    if (atomic_load(&r->worker_done))
        publish_end(r);
}
