#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include "yasl/yasl.h"
#include "session/session.h"

#include "pty/shell.h"
#include "session/latency_probe.h"
#include "wsap_vtcore/unicode/unicode.h"

#include <wui_tk/platform.h>
#include <wui_tk/str.h>
#include <wui_tk/types.h>
#include <wui_tk/unicode.h>

/* The terminal write lock is released between feed calls, so the loop thread
 * can snapshot a flood without a long wait. */
#define SESSION_FEED_PIECE (32u * 1024u)

/* Maximum duration mode 2026 can hold display updates before the session ends
 * the frame so a stalled program cannot freeze the screen. */
#define SYNC_FRAME_MAX_NS WUI_TK_MS_TO_NS(1000)

#define NOTIFY_TITLE_MAX 256u
#define NOTIFY_BODY_MAX 1024u
#define NOTIFY_INTERVAL_NS WUI_TK_MS_TO_NS(1000)
#define NOTIFY_DUP_INTERVAL_NS WUI_TK_MS_TO_NS(5000)

#ifdef WSAP_VERSION
#define SESSION_TERM_NAME "wsap_term " WSAP_VERSION
#else
#define SESSION_TERM_NAME "wsap_term"
#endif

static struct session *live_sessions;

static uint64_t on_sync_timer(void *ud, uint64_t id, uint64_t delay_ns);

static void publish_worker_sync_frame(struct session *s, uint64_t frame)
{
    if (atomic_load_explicit(&s->worker_sync_frame, memory_order_relaxed) != frame)
        atomic_store_explicit(&s->worker_sync_frame, frame, memory_order_release);
}

static void sync_timer_cancel(struct session *s)
{
    if (!s->sync_timer)
        return;
    yasl_loop_del_timer(s->loop, s->sync_timer);
    s->sync_timer = 0;
}

/* Tracks active synchronized output frames on the loop thread and ends a frame
 * that remains open past SYNC_FRAME_MAX_NS. Repeated mode 2026 sets keep the
 * same frame number and do not extend the deadline. Returns true when the view
 * has new content to paint. */
static bool sync_frame_poll(struct session *s)
{
    if (atomic_load_explicit(&s->worker_sync_frame, memory_order_acquire) == 0 &&
        s->sync_frame == 0)
        return true;
    uint64_t now = yasl_time_ns();
    wsap_vtcore_lock(s->term);
    uint64_t frame = wsap_vtcore_sync_frame(s->term);
    bool same = frame && frame == s->sync_frame;
    if (same && now - s->sync_since_ns >= SYNC_FRAME_MAX_NS) {
        wsap_vtcore_sync_end(s->term);
        frame = 0;
        same = false;
    }
    publish_worker_sync_frame(s, frame);
    wsap_vtcore_unlock(s->term);
    if (frame && !same)
        s->sync_since_ns = now;
    s->sync_frame = frame;
    if (frame) {
        if (!s->sync_timer)
            s->sync_timer = yasl_loop_add_timer(s->loop, SYNC_FRAME_MAX_NS, on_sync_timer, s);
    } else {
        sync_timer_cancel(s);
    }
    return !same;
}

static void notify_output(struct session *s)
{
    if (sync_frame_poll(s) && s->host && s->host->output)
        s->host->output(s->host_ud);
}

void session_hold_output(struct session *s)
{
    pty_ring_hold_output(&s->ring);
}

void session_begin_read(struct session *s)
{
    pty_ring_resume_output(&s->ring);
    /* A synchronized frame can begin while the output is held. Track it here,
     * because no wake starts its time limit. */
    (void)sync_frame_poll(s);
}

static uint64_t on_sync_timer(void *ud, uint64_t id, uint64_t delay_ns)
{
    struct session *s = ud;
    (void)id;
    (void)delay_ns;
    if (!s->sync_frame) {
        s->sync_timer = 0;
        return 0;
    }
    notify_output(s);
    if (s->sync_frame) {
        uint64_t age = yasl_time_ns() - s->sync_since_ns;
        return age < SYNC_FRAME_MAX_NS ? SYNC_FRAME_MAX_NS - age : 1;
    }
    s->sync_timer = 0;
    return 0;
}

void session_on_keystroke(struct session *s, uint64_t time_ms)
{
    s->last_keystroke_ms = time_ms;
}

uint64_t session_last_keystroke_ms(const struct session *s)
{
    return s->last_keystroke_ms;
}

/* Runs on the worker thread. */
static void session_feed(struct session *s, const char *buf, size_t len)
{
    unsigned flags = s->onlcr ? WSAP_VTCORE_FEED_ONLCR : 0;
    while (len) {
        size_t piece = len < SESSION_FEED_PIECE ? len : SESSION_FEED_PIECE;
        wsap_vtcore_lock(s->term);
        wsap_vtcore_feed(s->term, buf, piece, flags);
        publish_worker_sync_frame(s, wsap_vtcore_sync_frame(s->term));
        wsap_vtcore_unlock(s->term);
        buf += piece;
        len -= piece;
    }
}

static bool host_mailbox_empty(const struct session_host_mailbox *m)
{
    return !m->has_title && !m->has_clipboard && !m->has_primary &&
           m->notify_count == 0 && !m->bell;
}

static void host_mailbox_release(struct session_host_mailbox *m)
{
    free(m->title);
    free(m->clipboard);
    free(m->primary);
    for (unsigned i = 0; i < m->notify_count; i++) {
        free(m->notify[i].title);
        free(m->notify[i].body);
    }
    *m = (struct session_host_mailbox){0};
}

/* Runs on the loop thread. Moves the pending mailbox out under host_lock and
 * dispatches title, clipboard, primary, notifications, and bell in order so
 * final updates reach the host before the exit callback. */
static void host_events_dispatch(struct session *s)
{
    if (!atomic_load_explicit(&s->host_mailbox_dirty, memory_order_acquire))
        return;
    char *dispatch_title = NULL;
    bool dispatch_title_ready = false;

    pthread_mutex_lock(&s->host_lock);
    atomic_store_explicit(&s->host_mailbox_dirty, false, memory_order_relaxed);
    struct session_host_mailbox batch = s->host_mailbox;
    if (batch.has_title) {
        if (batch.title_len > 0) {
            dispatch_title = malloc(batch.title_len + 1);
            if (dispatch_title) {
                memcpy(dispatch_title, batch.title, batch.title_len + 1);
                dispatch_title_ready = true;
            }
        } else {
            dispatch_title_ready = true;
        }
        s->host_mailbox.has_title = false;
        s->host_mailbox.title_len = 0;
        /* Retain a small reusable title buffer across turns to avoid heap churn
         * during title floods. */
        if (s->host_mailbox.title_cap > 4096) {
            free(s->host_mailbox.title);
            s->host_mailbox.title = NULL;
            s->host_mailbox.title_cap = 0;
        }
    }
    s->host_mailbox.clipboard = NULL;
    s->host_mailbox.primary = NULL;
    s->host_mailbox.has_clipboard = false;
    s->host_mailbox.has_primary = false;
    s->host_mailbox.notify_count = 0;
    s->host_mailbox.bell = false;
    pthread_mutex_unlock(&s->host_lock);

    batch.title = NULL;
    if (dispatch_title_ready) {
        free(s->title);
        s->title = dispatch_title;
        if (s->host && s->host->title)
            s->host->title(s->host_ud);
    }
    if (batch.has_clipboard && batch.clipboard && s->host && s->host->clipboard)
        s->host->clipboard(s->host_ud, batch.clipboard, false);
    if (batch.has_primary && batch.primary && s->host && s->host->clipboard)
        s->host->clipboard(s->host_ud, batch.primary, true);
    for (unsigned i = 0; i < batch.notify_count; i++)
        wui_tk_platform_notify(batch.notify[i].title, batch.notify[i].body);
    if (batch.bell) {
        wui_tk_platform_bell();
        if (s->host && s->host->bell)
            s->host->bell(s->host_ud);
    }
    host_mailbox_release(&batch);
}

static void host_events_free(struct session *s)
{
    if (!s->host_lock_ready)
        return;
    pthread_mutex_lock(&s->host_lock);
    atomic_store_explicit(&s->host_mailbox_dirty, false, memory_order_relaxed);
    host_mailbox_release(&s->host_mailbox);
    for (unsigned i = 0; i < SESSION_NOTIFY_HISTORY_MAX; i++) {
        free(s->notify_recent[i].title);
        free(s->notify_recent[i].body);
        s->notify_recent[i] = (struct session_notify_record){0};
    }
    pthread_mutex_unlock(&s->host_lock);
    pthread_mutex_destroy(&s->host_lock);
    s->host_lock_ready = false;
}

static void on_term_response(void *ud, const char *data, size_t len)
{
    struct session *s = ud;
    (void)session_write_queue_push_reply(&s->input_writer, data, len);
}

static void on_term_title(void *ud, const char *title)
{
    struct session *s = ud;
    size_t len = (title && title[0]) ? strlen(title) : 0;
    pthread_mutex_lock(&s->host_lock);
    bool was_empty = host_mailbox_empty(&s->host_mailbox);
    if (len > 0) {
        if (len + 1 > s->host_mailbox.title_cap) {
            size_t cap = len + 1 < 64 ? 64 : len + 1;
            char *buf = realloc(s->host_mailbox.title, cap);
            if (!buf) {
                pthread_mutex_unlock(&s->host_lock);
                return;
            }
            s->host_mailbox.title = buf;
            s->host_mailbox.title_cap = cap;
        }
        memcpy(s->host_mailbox.title, title, len + 1);
    }
    s->host_mailbox.title_len = len;
    s->host_mailbox.has_title = true;
    atomic_store_explicit(&s->host_mailbox_dirty, true, memory_order_release);
    pthread_mutex_unlock(&s->host_lock);
    if (was_empty)
        pty_ring_wake(&s->ring);
}

static void on_term_clipboard(void *ud, const char *selection, const char *data,
                              size_t len)
{
    if (!data || !selection)
        return;
    bool clip = strchr(selection, 'c') != NULL;
    bool primary = strpbrk(selection, "ps") != NULL;
    if (!clip && !primary)
        return;
    char *clip_text = clip ? strndup(data, len) : NULL;
    char *primary_text = primary ? strndup(data, len) : NULL;
    if ((clip && !clip_text) || (primary && !primary_text)) {
        free(clip_text);
        free(primary_text);
        return;
    }
    struct session *s = ud;
    pthread_mutex_lock(&s->host_lock);
    bool was_empty = host_mailbox_empty(&s->host_mailbox);
    if (clip) {
        free(s->host_mailbox.clipboard);
        s->host_mailbox.clipboard = clip_text;
        s->host_mailbox.has_clipboard = true;
    }
    if (primary) {
        free(s->host_mailbox.primary);
        s->host_mailbox.primary = primary_text;
        s->host_mailbox.has_primary = true;
    }
    atomic_store_explicit(&s->host_mailbox_dirty, true, memory_order_release);
    pthread_mutex_unlock(&s->host_lock);
    if (was_empty)
        pty_ring_wake(&s->ring);
}

static bool notify_drop_cp(uint32_t cp)
{
    return cp < 0x20u || cp == 0x7fu ||
           (cp >= 0x80u && cp <= 0x9fu) ||
           (cp >= 0x202au && cp <= 0x202eu) ||
           (cp >= 0x2066u && cp <= 0x2069u);
}

static size_t notify_sanitize(char *dst, size_t max_bytes, const char *src)
{
    if (!src) {
        dst[0] = '\0';
        return 0;
    }
    size_t len = strlen(src);
    size_t off = 0, out = 0;
    while (off < len) {
        uint32_t cp = 0;
        int n = wui_tk_utf8_decode_one(wui_tk_str_from(src + off, len - off), &cp);
        if (n <= 0) {
            off++;
            continue;
        }
        if (notify_drop_cp(cp)) {
            off += (size_t)n;
            continue;
        }
        if (out + (size_t)n > max_bytes)
            break;
        memcpy(dst + out, src + off, (size_t)n);
        out += (size_t)n;
        off += (size_t)n;
    }
    dst[out] = '\0';
    return out;
}

static void on_term_notify(void *ud, const char *title, const char *body)
{
    struct session *s = ud;
    char clean_title[NOTIFY_TITLE_MAX + 1];
    char clean_body[NOTIFY_BODY_MAX + 1];
    size_t title_len = notify_sanitize(clean_title, NOTIFY_TITLE_MAX, title);
    size_t body_len = notify_sanitize(clean_body, NOTIFY_BODY_MAX, body);
    if (!title_len && !body_len)
        return;

    uint64_t now = yasl_time_ns();
    /* Zero marks an unused timestamp slot in notify_last_ns and notify_recent. */
    if (!now)
        now = 1;

    bool wake = false;
    pthread_mutex_lock(&s->host_lock);
    if (s->host_mailbox.notify_count >= SESSION_HOST_NOTIFY_MAX ||
        (s->notify_last_ns && now - s->notify_last_ns < NOTIFY_INTERVAL_NS)) {
        pthread_mutex_unlock(&s->host_lock);
        return;
    }
    for (unsigned i = 0; i < SESSION_NOTIFY_HISTORY_MAX; i++) {
        const struct session_notify_record *rec = &s->notify_recent[i];
        if (rec->time_ns && now - rec->time_ns < NOTIFY_DUP_INTERVAL_NS &&
            rec->title && rec->body &&
            strcmp(rec->title, clean_title) == 0 &&
            strcmp(rec->body, clean_body) == 0) {
            pthread_mutex_unlock(&s->host_lock);
            return;
        }
    }

    char *title_copy = malloc(title_len + 1);
    char *body_copy = malloc(body_len + 1);
    char *rec_title = malloc(title_len + 1);
    char *rec_body = malloc(body_len + 1);
    if (!title_copy || !body_copy || !rec_title || !rec_body) {
        free(title_copy);
        free(body_copy);
        free(rec_title);
        free(rec_body);
        pthread_mutex_unlock(&s->host_lock);
        return;
    }
    memcpy(title_copy, clean_title, title_len + 1);
    memcpy(body_copy, clean_body, body_len + 1);
    memcpy(rec_title, clean_title, title_len + 1);
    memcpy(rec_body, clean_body, body_len + 1);

    wake = host_mailbox_empty(&s->host_mailbox);
    s->host_mailbox.notify[s->host_mailbox.notify_count++] = (struct session_host_notify){
        .title = title_copy,
        .body = body_copy,
    };
    unsigned slot = s->notify_recent_next % SESSION_NOTIFY_HISTORY_MAX;
    s->notify_recent_next = slot + 1;
    free(s->notify_recent[slot].title);
    free(s->notify_recent[slot].body);
    s->notify_recent[slot] = (struct session_notify_record){
        .time_ns = now,
        .title = rec_title,
        .body = rec_body,
    };
    s->notify_last_ns = now;
    atomic_store_explicit(&s->host_mailbox_dirty, true, memory_order_release);
    pthread_mutex_unlock(&s->host_lock);
    if (wake)
        pty_ring_wake(&s->ring);
}

static void on_term_bell(void *ud)
{
    struct session *s = ud;
    pthread_mutex_lock(&s->host_lock);
    bool was_empty = host_mailbox_empty(&s->host_mailbox);
    s->host_mailbox.bell = true;
    atomic_store_explicit(&s->host_mailbox_dirty, true, memory_order_release);
    pthread_mutex_unlock(&s->host_lock);
    if (was_empty)
        pty_ring_wake(&s->ring);
}

static void on_term_trace(void *ud, const char *line)
{
    (void)ud;
    fprintf(stderr, "%s\n", line);
}

static void sync_transport_newline(struct session *s, int fd)
{
    int master_fd = pty_master_fd(&s->pty);
    if (master_fd < 0)
        return;

    if (fd == master_fd) {
        s->onlcr = false;
        return;
    }
    if (fd != pty_pipe_fd(&s->pty))
        return;

    struct termios tio;
    if (tcgetattr(master_fd, &tio) < 0)
        return;
    s->onlcr = (tio.c_oflag & ONLCR) && (tio.c_oflag & OPOST);
}

/* Runs on the worker thread: it parses the chunk into the terminal. */
static void on_ring_data(void *ud, int fd, const char *buf, size_t len)
{
    struct session *s = ud;
    if (!s->newline_synced || s->newline_fd != fd) {
        sync_transport_newline(s, fd);
        s->newline_synced = true;
        s->newline_fd = fd;
    }
    session_feed(s, buf, len);
    wsap_latency_probe_scan_output(buf, len);
}

/* Runs on the loop thread: it applies the queued host events and asks for a
 * frame. It parses no bytes. */
static void on_ring_wake(void *ud)
{
    struct session *s = ud;
    host_events_dispatch(s);
    notify_output(s);
}

static void report_exit(struct session *s)
{
    if (s->host && s->host->exited)
        s->host->exited(s->host_ud);
}

static void on_ring_ended(void *ud)
{
    struct session *s = ud;
    /* End any unfinished synchronized output frame so final output renders
     * before the exit callback runs. */
    wsap_vtcore_lock(s->term);
    bool had_sync = wsap_vtcore_sync_frame(s->term) != 0;
    if (had_sync) {
        wsap_vtcore_sync_end(s->term);
        publish_worker_sync_frame(s, 0);
    }
    wsap_vtcore_unlock(s->term);
    s->sync_frame = 0;
    sync_timer_cancel(s);
    if (had_sync)
        notify_output(s);
    report_exit(s);
}

static const struct pty_ring_cbs ring_callbacks = {
    .data = on_ring_data,
    .wake = on_ring_wake,
    .ended = on_ring_ended,
};

static const char *const child_env[] = {
    "UNICODE_VERSION=" WSAP_VTCORE_UNICODE_DATA_VERSION,
    NULL,
};

static bool start_pty(struct session *s, const struct session_spec *spec)
{
    struct wsap_vtcore_vector2i size = wsap_vtcore_size(s->term);
    struct pty_spec pty_spec = {
        .grid = { .x = size.x, .y = size.y },
        .cell_pixels = s->cell_pixels,
        .command = spec->command,
        .cwd = spec->cwd,
        .locale = spec->locale,
        .env = child_env,
    };
    if (pty_spawn(&s->pty, &pty_spec) < 0)
        return false;

    s->onlcr = pty_pipe_fd(&s->pty) >= 0;

    /* The write queue comes first, so the worker can answer the terminal
     * during its first read. */
    if (pty_master_fd(&s->pty) < 0 ||
        !session_write_queue_bind(&s->input_writer, s->loop, pty_master_fd(&s->pty)))
        return false;
    if (pty_ring_start(&s->ring, s->loop, &s->pty, &ring_callbacks, s) < 0) {
        fprintf(stderr, "[%s] pty_ring_start failed\n", s->app_id ? s->app_id : "");
        return false;
    }
    return true;
}

bool session_init(struct session *s, struct yasl_loop *loop,
                  const struct session_spec *spec)
{
    memset(s, 0, sizeof(*s));
    s->loop = loop;
    s->app_id = spec->app_id;
    if (pthread_mutex_init(&s->host_lock, NULL) != 0)
        return false;
    s->host_lock_ready = true;

    wui_tk_vec2i grid_size = wui_tk_vec2i_max(spec->grid, wui_tk_vec2i_splat(1));
    s->term = wsap_vtcore_new(&(struct wsap_vtcore_options){
        .size = { .x = grid_size.x, .y = grid_size.y },
        .scrollback = spec->scrollback,
        .theme = spec->theme,
        .cursor_style = spec->cursor_style,
        .cursor_steady = !spec->cursor_blink,
        .name = SESSION_TERM_NAME,
        .callbacks = {
            .ud = s,
            .reply = on_term_response,
            .title = on_term_title,
            .clipboard = on_term_clipboard,
            .notify = on_term_notify,
            .bell = on_term_bell,
            .trace = getenv("WSAP_ESC_TRACE") ? on_term_trace : NULL,
        },
    });
    if (!s->term) {
        session_fini(s);
        return false;
    }
    /* Alternate scroll is enabled by default so wheel input scrolls pagers
     * such as less and man without mouse reporting. */
    wsap_vtcore_feed(s->term, "\033[?1007h", 8, 0);
    wsap_vtcore_set_color_scheme(s->term, spec->color_scheme);
    session_set_cell_pixels(s, spec->cell_pixels);
    wsap_vtcore_set_graphics(s->term, spec->graphics, spec->graphics_ud);

    s->next_live = live_sessions;
    live_sessions = s;
    if (!start_pty(s, spec)) {
        session_fini(s);
        return false;
    }
    return true;
}

static void unlink_live(struct session *s)
{
    for (struct session **p = &live_sessions; *p; p = &(*p)->next_live) {
        if (*p == s) {
            *p = s->next_live;
            break;
        }
    }
    s->next_live = NULL;
}

void session_fini(struct session *s)
{
    unlink_live(s);
    if (s->pty_resize_timer)
        yasl_loop_del_timer(s->loop, s->pty_resize_timer);
    sync_timer_cancel(s);
    /* Stop the worker before the terminal and the write queue are released. */
    pty_ring_stop(&s->ring);
    session_write_queue_destroy(&s->input_writer);
    host_events_free(s);
    pty_destroy(&s->pty);
    wsap_vtcore_free(s->term);
    free(s->title);
    memset(s, 0, sizeof(*s));
}

void session_set_host(struct session *s, const struct session_host *host, void *ud)
{
    s->host = host;
    s->host_ud = ud;
}

/* The shortest time between two winsize changes that the shell sees. */
#define PTY_RESIZE_INTERVAL_MS 40

static void send_pty_size(struct session *s, wui_tk_vec2i grid)
{
    pty_resize(&s->pty, grid, s->cell_pixels);
    s->pty_resize_ns = yasl_time_ns();
    s->pty_pending = (wui_tk_vec2i){0};
}

static uint64_t on_pty_resize_timer(void *ud, uint64_t id, uint64_t delay_ns)
{
    struct session *s = ud;
    (void)id;
    (void)delay_ns;
    s->pty_resize_timer = 0;
    if (s->pty_pending.x > 0 && s->pty_pending.y > 0 && pty_master_fd(&s->pty) >= 0)
        send_pty_size(s, s->pty_pending);
    return 0;
}

static void schedule_pty_size(struct session *s, wui_tk_vec2i grid)
{
    if (pty_master_fd(&s->pty) < 0)
        return;
    uint64_t now = yasl_time_ns();
    uint64_t interval = WUI_TK_MS_TO_NS(PTY_RESIZE_INTERVAL_MS);
    uint64_t age = now - s->pty_resize_ns;
    if (!s->pty_resize_ns || age >= interval) {
        send_pty_size(s, grid);
        return;
    }
    s->pty_pending = grid;
    if (s->pty_resize_timer)
        return;
    s->pty_resize_timer = yasl_loop_add_timer(s->loop, interval - age, on_pty_resize_timer, s);
    if (!s->pty_resize_timer)
        send_pty_size(s, grid);
}

void session_resize(struct session *s, wui_tk_vec2i grid)
{
    struct wsap_vtcore_vector2i size = wsap_vtcore_size(s->term);
    if (grid.x == size.x && grid.y == size.y)
        return;
    if (wsap_vtcore_resize(s->term, (struct wsap_vtcore_vector2i){ .x = grid.x, .y = grid.y }))
        schedule_pty_size(s, grid);
}

void session_set_cell_pixels(struct session *s, wui_tk_vec2i cell)
{
    if (cell.x <= 0 || cell.y <= 0)
        cell = (wui_tk_vec2i){0};
    if (wui_tk_vec2i_eq(cell, s->cell_pixels))
        return;
    s->cell_pixels = cell;
    wsap_vtcore_set_cell_pixels(s->term, (struct wsap_vtcore_vector2i){cell.x, cell.y});
    struct wsap_vtcore_vector2i size = wsap_vtcore_size(s->term);
    schedule_pty_size(s, (wui_tk_vec2i){.x = size.x, .y = size.y});
}

bool session_write_bytes(struct session *s, const char *data, size_t len)
{
    if (!s) return false;
    if (!len) return true;
    if (!session_write_queue_push_bytes(&s->input_writer, data, len)) {
        if (session_write_queue_note_drop(&s->input_writer))
            fprintf(stderr, "[%s] failed to queue terminal input\n", s->app_id ? s->app_id : "");
        return false;
    }
    wsap_latency_probe_stage(WSAP_LATENCY_STAGE_PTY_WRITTEN);
    return true;
}

bool session_paste(struct session *s, const char *text, size_t len)
{
    return s && len &&
           session_write_queue_push_paste(&s->input_writer, text, len, wsap_vtcore_modes(s->term).bracketed_paste);
}

const char *session_title(const struct session *s)
{
    return s && s->title && s->title[0] ? s->title : "shell";
}

bool session_cwd(const struct session *s, char *out, size_t sz)
{
    if (!s || !out || sz == 0)
        return false;

    char *cwd = wsap_vtcore_cwd(s->term);
    bool valid = false;
    if (cwd && cwd[0] == '/' && strlen(cwd) < sz) {
        struct stat st;
        valid = stat(cwd, &st) == 0 && S_ISDIR(st.st_mode) && access(cwd, X_OK) == 0;
        if (valid)
            memcpy(out, cwd, strlen(cwd) + 1);
    }
    wsap_vtcore_text_free(cwd);
    if (valid)
        return true;

    pid_t fg_pid = pty_master_fd(&s->pty) >= 0 ? tcgetpgrp(pty_master_fd(&s->pty)) : -1;
    pid_t target_pid = fg_pid > 0 ? fg_pid : s->pty.pid;
    if (target_pid <= 0)
        return false;
    if (pty_read_pid_cwd_buf(target_pid, out, sz))
        return true;
    return target_pid != s->pty.pid && pty_read_pid_cwd_buf(s->pty.pid, out, sz);
}

void session_reap_exited(void)
{
    for (struct session *s = live_sessions; s; s = s->next_live) {
        if (s->pty.pid > 0 && waitpid(s->pty.pid, NULL, WNOHANG) == s->pty.pid) {
            s->pty.pid = 0;
            s->reaped = true;
        }
    }
    for (struct session *s = live_sessions; s; s = s->next_live) {
        if (!s->reaped)
            continue;
        s->reaped = false;
        /* The worker drains the last output and then publishes the end. */
        pty_ring_end(&s->ring);
    }
}
