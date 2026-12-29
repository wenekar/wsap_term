#ifndef SESSION_SESSION_H
#define SESSION_SESSION_H

#include <pthread.h>
#include <stdalign.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>

#include "session/write_queue.h"
#include "pty/pty.h"
#include "pty/ring.h"
#include "wsap_vtcore/wsap_vtcore.h"
#include <wui_tk/geom.h>

struct yasl_loop;
struct session;

enum {
    SESSION_HOST_NOTIFY_MAX = 4,
    SESSION_NOTIFY_HISTORY_MAX = 5,
};

struct session_host_notify {
    char *title;
    char *body;
};

/* Bounded mailbox transferring host events from the reader thread to the loop
 * thread. Newer title or clipboard payloads overwrite older unread ones. */
struct session_host_mailbox {
    char *title;
    size_t title_len;
    size_t title_cap;
    char *clipboard;
    char *primary;
    struct session_host_notify notify[SESSION_HOST_NOTIFY_MAX];
    unsigned notify_count;
    bool has_title;
    bool has_clipboard;
    bool has_primary;
    bool bell;
};

struct session_notify_record {
    uint64_t time_ns;
    char *title;
    char *body;
};

struct session_host {
    void (*output)(void *ud);
    void (*title)(void *ud);
    /* Copies text to the clipboard, or to the primary selection when primary is true. */
    void (*clipboard)(void *ud, const char *text, bool primary);
    void (*exited)(void *ud);
    void (*bell)(void *ud);
};

struct session_spec {
    /* The app ID that prefixes this session's log lines. It belongs to the
     * caller and must outlive the session; NULL is allowed. */
    const char *app_id;
    const char *command;
    const char *cwd;
    const char *locale;
    wui_tk_vec2i grid, cell_pixels;
    wsap_vtcore_graphics_fn graphics;
    void *graphics_ud;
    int scrollback;
    struct wsap_vtcore_theme theme;
    enum wsap_vtcore_color_scheme color_scheme;
    enum wsap_vtcore_cursor_style cursor_style;
    bool cursor_blink;
};

struct session {
    const char *app_id;
    alignas(64) struct pty_ring ring;
    /* The newline policy for the worker's reads, and the stream that the
     * policy came from. Output read from the pty master keeps the kernel's
     * translation, and the fast pipe gets the ONLCR setting that the session
     * reads from the pty. */
    int newline_fd;
    bool onlcr;
    bool newline_synced;
    bool reaped;
    bool host_lock_ready;
    struct yasl_loop *loop;

    struct session_write_queue input_writer;
    struct wsap_vtcore *term;
    const struct session_host *host;

    /* Bounded mailbox and per-session notification rate-limit state shared
     * between the reader thread and the loop thread under host_lock. */
    pthread_mutex_t host_lock;
    _Atomic bool host_mailbox_dirty;
    struct session_host_mailbox host_mailbox;
    struct session_notify_record notify_recent[SESSION_NOTIFY_HISTORY_MAX];
    uint64_t notify_last_ns;
    unsigned notify_recent_next;
    void *host_ud;

    /* The loop thread owns these handles. The reader worker holds copies of
     * the descriptors, so it never reads the struct. */
    struct pty pty;
    char *title;
    struct session *next_live;
    uint64_t last_keystroke_ms;
    /* The time of the last winsize send, the size that waits for the throttle
     * timer, and the timer. A zero time means no send yet, and a zero timer
     * means no wait. */
    uint64_t pty_resize_ns;
    uint64_t pty_resize_timer;
    wui_tk_vec2i pty_pending;
    wui_tk_vec2i cell_pixels;
    /* Active synchronized output frame (mode 2026) last observed on the loop
     * thread, the monotonic timestamp when that frame began, the timeout
     * timer that ends an overdue frame, and the latest sync frame published
     * under the terminal lock so idle flood wakes skip wsap_vtcore_lock(). */
    uint64_t sync_frame;
    uint64_t sync_since_ns;
    uint64_t sync_timer;
    _Atomic uint64_t worker_sync_frame;
};

/*
 * Initializes session `s` from `spec`, spawns the child process, and starts the
 * pty reader worker.
 * Returns false if it cannot initialize the host lock, create the terminal,
 * spawn the child, or start the write queue or reader. On failure, it
 * releases any resources it acquired. Release a successful session with
 * session_fini().
 */
bool session_init(struct session *s, struct yasl_loop *loop,
                  const struct session_spec *spec);

/*
 * Stops the reader worker, terminates the child process, and releases the
 * resources of session `s`. The caller can pass a session that session_init()
 * did not finish.
 */
void session_fini(struct session *s);

/*
 * Sets the host callbacks and user pointer of session `s`. The `struct
 * session_host` and the user pointer must stay valid until session_fini(), and
 * the session calls the handlers on the loop thread. A handler can be NULL.
 */
void session_set_host(struct session *s, const struct session_host *host, void *ud);

/*
 * Resizes the terminal grid at once. The pty gets the new winsize at once when
 * the last change is old enough, and from a timer otherwise. A fast drag then
 * sends few SIGWINCH signals to the shell, and the shell ends at the final
 * size.
 */
void session_resize(struct session *s, wui_tk_vec2i grid);

/* Updates the cell size in device pixels for terminal and PTY size reports. */
void session_set_cell_pixels(struct session *s, wui_tk_vec2i cell);

/*
 * Enqueues raw bytes for the pseudo-terminal. Any thread can call this. The
 * queue copies the bytes and writes what the pty accepts; the loop thread
 * writes the rest.
 * Returns true when the queue takes every byte. It returns false for a NULL
 * `s`, or when the queue is full (ENOBUFS), has no destination (EINVAL), or
 * cannot grow (ENOMEM).
 */
bool session_write_bytes(struct session *s, const char *data, size_t len);

/*
 * Enqueues clipboard text for the pseudo-terminal. The terminal core filters
 * the text and adds bracketed paste escapes when the terminal has that mode.
 * Returns false when `s` is NULL, `len` is zero, `len` exceeds
 * WUI_TK_TEXT_LIMIT_INPUT, or the write queue refuses the bytes.
 */
bool session_paste(struct session *s, const char *text, size_t len);

/* Returns the title of session `s`, or "shell" when it has none. The session
 * owns the string, which stays valid until the next title change or
 * session_fini(). */
const char *session_title(const struct session *s);

/*
 * Copies the working directory of session `s` into `out` as a NUL-terminated
 * path. It uses the directory that the child reported and falls back to the
 * directory of the foreground process.
 * Returns true when the path fits in `sz` and this process can enter it, or
 * false otherwise.
 */
bool session_cwd(const struct session *s, char *out, size_t sz);

/* Records the time of the last keystroke, which restarts the cursor blink
 * phase. */
void session_on_keystroke(struct session *s, uint64_t time_ms);

/* Returns the recorded keystroke time in milliseconds, or zero before the first
 * keystroke. */
uint64_t session_last_keystroke_ms(const struct session *s);

/*
 * Stops the host output callback for new output until session_begin_read().
 * Call it on the loop thread when a later read of the terminal is certain, for
 * example by a requested frame. The other host callbacks continue.
 */
void session_hold_output(struct session *s);

/*
 * Permits the host output callback again. Call it on the loop thread before
 * each read of the terminal for a frame, so output that the read misses calls
 * the callback.
 */
void session_begin_read(struct session *s);

/*
 * Reaps the exited child of each live session and ends its output. The host
 * exit callback follows the last byte of that session's output. Call it on the
 * loop thread.
 */
void session_reap_exited(void);

#endif
