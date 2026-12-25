#define _GNU_SOURCE
#include <poll.h>
#include <wui_tk/platform.h>
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "yasl/yasl.h"
#include "session/write_queue.h"
#include <wui_tk/input.h>

#include <wui_tk/types.h>

static int pipe_nonblocking_cloexec(int fds[2])
{
    if (pipe(fds) < 0)
        return -1;
    for (int i = 0; i < 2; i++) {
        if (fcntl(fds[i], F_SETFD, FD_CLOEXEC) < 0 ||
            fcntl(fds[i], F_SETFL,
                  fcntl(fds[i], F_GETFL) | O_NONBLOCK) < 0) {
            close(fds[0]);
            close(fds[1]);
            return -1;
        }
    }
    return 0;
}

struct receiver {
    struct yasl_loop *loop;
    const char *expected;
    size_t length, received;
    struct session_write_queue *queue;
    size_t append_after, suffix_len;
    bool appended;
};

static void receive_bytes(void *data, int fd, short events)
{
    (void)events;
    struct receiver *r = data;
    char buf[8192];
    ssize_t n;
    while ((n = read(fd, buf, sizeof(buf))) > 0) {
        assert(r->received + (size_t)n <= r->length);
        assert(memcmp(buf, r->expected + r->received, (size_t)n) == 0);
        r->received += (size_t)n;
    }
    assert(n < 0 && errno == EAGAIN);
    if (r->queue && !r->appended && r->received >= r->append_after) {
        assert(session_write_queue_push_bytes(r->queue,
                    r->expected + r->length - r->suffix_len, r->suffix_len));
        r->appended = true;
    }
    if (r->received == r->length)
        yasl_loop_quit(r->loop);
}

static uint64_t timeout(void *data, uint64_t id, uint64_t interval_ns)
{
    (void)id;
    (void)interval_ns;
    (void)data;
    assert(!"paste did not complete before deadline");
    return 0;
}

static void fill_pipe(int fd)
{
    char fill[4096];
    memset(fill, 'f', sizeof(fill));
    while (write(fd, fill, sizeof(fill)) > 0)
        ;
}

static void run_receiver(struct yasl_loop *loop, int read_fd,
                         struct receiver *receiver, uint64_t timeout_ms)
{
    assert(yasl_loop_add_fd(loop, read_fd, POLLIN, receive_bytes, receiver) > 0);
    assert(yasl_loop_add_timer(loop, WUI_TK_MS_TO_NS(timeout_ms), timeout, NULL) != 0);
    assert(yasl_loop_run(loop) == 0);
}

static void check_paste(const char *text, size_t len, bool bracketed,
                        const char *suffix, const char *expected, size_t expected_len, bool raw)
{
    int fds[2];
    assert(pipe_nonblocking_cloexec(fds) == 0);
    struct yasl_loop *loop = yasl_loop_create();
    assert(loop);
    struct session_write_queue queue = {0};
    assert(session_write_queue_bind(&queue, loop, fds[1]));
    assert(raw ? session_write_queue_push_bytes(&queue, text, len)
               : session_write_queue_push_paste(&queue, text, len, bracketed));
    if (suffix)
        assert(session_write_queue_push_bytes(&queue, suffix, strlen(suffix)));
    struct receiver receiver = { .loop = loop, .expected = expected, .length = expected_len };
    run_receiver(loop, fds[0], &receiver, 2000);
    assert(receiver.received == expected_len);
    session_write_queue_destroy(&queue);
    close(fds[0]);
    close(fds[1]);
    yasl_loop_destroy(loop);
}

static void check_reply_cap(void)
{
    int fds[2];
    assert(pipe_nonblocking_cloexec(fds) == 0);
    fill_pipe(fds[1]);
    struct yasl_loop *loop = yasl_loop_create();
    assert(loop);
    struct session_write_queue queue = {0};
    assert(session_write_queue_bind(&queue, loop, fds[1]));

    static const char reply[] = "\033[?62;4;6;21;22;28c";
    const size_t reply_len = sizeof(reply) - 1;
    bool refused = false;
    for (int i = 0; i < 10000; i++) {
        errno = 0;
        if (!session_write_queue_push_reply(&queue, reply, reply_len)) {
            assert(errno == ENOBUFS);
            refused = true;
            break;
        }
    }
    assert(refused);
    assert(queue.length <= 64u * 1024u + reply_len);

    /* User input and pastes keep using the remaining queue capacity. */
    assert(session_write_queue_push_bytes(&queue, "\003", 1));
    const size_t paste_len = 1024u * 1024u;
    char *paste = malloc(paste_len);
    assert(paste);
    memset(paste, 'p', paste_len);
    assert(session_write_queue_push_paste(&queue, paste, paste_len, true));
    free(paste);

    /* Refused-input logging triggers once and re-arms only after draining. */
    assert(session_write_queue_note_drop(&queue));
    assert(!session_write_queue_note_drop(&queue));

    char drain[8192];
    while (read(fds[0], drain, sizeof(drain)) > 0)
        ;
    while (queue.length > 0) {
        assert(session_write_queue_push_bytes(&queue, "x", 1));
        while (read(fds[0], drain, sizeof(drain)) > 0)
            ;
    }
    assert(session_write_queue_note_drop(&queue));

    session_write_queue_destroy(&queue);
    close(fds[0]);
    close(fds[1]);
    yasl_loop_destroy(loop);
}

static void check_queue_cap(void)
{
    int fds[2];
    assert(pipe_nonblocking_cloexec(fds) == 0);
    fill_pipe(fds[1]);
    struct yasl_loop *loop = yasl_loop_create();
    assert(loop);
    struct session_write_queue queue = {0};
    assert(session_write_queue_bind(&queue, loop, fds[1]));

    const size_t chunk = 1024 * 1024;
    char *buf = malloc(chunk);
    assert(buf);
    memset(buf, 'q', chunk);

    size_t queued = 0;
    bool failed = false;
    for (int i = 0; i < 20; i++) {
        if (!session_write_queue_push_bytes(&queue, buf, chunk)) {
            failed = true;
            break;
        }
        queued += chunk;
    }
    assert(failed);
    assert(queued <= 16 * 1024 * 1024);
    assert(!session_write_queue_push_bytes(&queue, buf, chunk));
    assert(!session_write_queue_push_paste(&queue, buf, chunk, true));
    session_write_queue_destroy(&queue);
    close(fds[0]);
    close(fds[1]);
    yasl_loop_destroy(loop);
    free(buf);
}

static void check_reuse_and_atomic_rejection(void)
{
    int fds[2];
    assert(pipe_nonblocking_cloexec(fds) == 0);
    struct yasl_loop *loop = yasl_loop_create();
    struct session_write_queue queue = {0};
    assert(session_write_queue_bind(&queue, loop, fds[1]));
    const size_t suffix = 1024 * 1024;
    size_t len = WUI_TK_TEXT_LIMIT_INPUT + suffix;
    char *text = malloc(len);
    assert(text);
    for (size_t i = 0; i < len; i++) text[i] = (char)(i % 251);

    assert(!session_write_queue_push_bytes(&queue, text, len));
    char byte;
    assert(read(fds[0], &byte, 1) < 0 && errno == EAGAIN);
    assert(session_write_queue_push_bytes(&queue, text, WUI_TK_TEXT_LIMIT_INPUT));
    assert(!session_write_queue_push_bytes(&queue, text, suffix));
    assert(!session_write_queue_bind(&queue, loop, -1));
    struct receiver receiver = {
        .loop = loop, .expected = text, .length = len, .queue = &queue,
        .append_after = WUI_TK_TEXT_LIMIT_INPUT / 2, .suffix_len = suffix,
    };
    run_receiver(loop, fds[0], &receiver, 5000);
    assert(receiver.appended && receiver.received == len);
    session_write_queue_destroy(&queue);
    yasl_loop_destroy(loop);
    close(fds[0]); close(fds[1]); free(text);
}

static void check_failure_recovery(void)
{
    struct session_write_queue queue = {0};
    session_write_queue_destroy(&queue);
    assert(!session_write_queue_push_bytes(&queue, "x", 1));
    int fds[2];
    assert(pipe_nonblocking_cloexec(fds) == 0);
    struct yasl_loop *loop = yasl_loop_create();
    assert(session_write_queue_bind(&queue, loop, fds[1]));
    char buf[32];
    assert(session_write_queue_push_bytes(&queue, "ok", 2));
    assert(read(fds[0], buf, sizeof(buf)) == 2 && !memcmp(buf, "ok", 2));

    int saved = dup(fds[1]);
    assert(saved >= 0);
    close(fds[1]);
    assert(!session_write_queue_push_bytes(&queue, "lost", 4));
    assert(errno == EBADF);
    assert(dup2(saved, fds[1]) == fds[1]);
    close(saved);
    assert(session_write_queue_push_bytes(&queue, "new", 3));
    assert(read(fds[0], buf, sizeof(buf)) == 3 && !memcmp(buf, "new", 3));
    session_write_queue_destroy(&queue);
    session_write_queue_destroy(&queue);
    assert(session_write_queue_bind(&queue, loop, fds[1]));
    assert(session_write_queue_push_bytes(&queue, "again", 5));
    assert(read(fds[0], buf, sizeof(buf)) == 5 && !memcmp(buf, "again", 5));
    session_write_queue_destroy(&queue);
    yasl_loop_destroy(loop);
    close(fds[0]); close(fds[1]);
}

static void check_paste_over_limit(void)
{
    int fds[2];
    assert(pipe_nonblocking_cloexec(fds) == 0);
    struct yasl_loop *loop = yasl_loop_create();
    assert(loop);
    struct session_write_queue queue = {0};
    assert(session_write_queue_bind(&queue, loop, fds[1]));

    size_t len = (size_t)WUI_TK_TEXT_LIMIT_INPUT + 1;
    char *text = malloc(len);
    assert(text);
    memset(text, 'p', len);
    for (int bracketed = 0; bracketed <= 1; bracketed++) {
        errno = 0;
        assert(!session_write_queue_push_paste(&queue, text, len, bracketed != 0));
        assert(errno == EMSGSIZE);
        char byte;
        assert(read(fds[0], &byte, 1) < 0 && errno == EAGAIN);
    }

    free(text);
    session_write_queue_destroy(&queue);
    yasl_loop_destroy(loop);
    close(fds[0]);
    close(fds[1]);
}

static void check_maximum_paste(void)
{
    char *text = malloc(WUI_TK_TEXT_LIMIT_INPUT);
    char *expected = malloc(WUI_TK_TEXT_LIMIT_INPUT + 12);
    assert(text && expected);
    memset(text, 'x', WUI_TK_TEXT_LIMIT_INPUT);
    memcpy(expected, "\033[200~", 6);
    memcpy(expected + 6, text, WUI_TK_TEXT_LIMIT_INPUT);
    memcpy(expected + 6 + WUI_TK_TEXT_LIMIT_INPUT, "\033[201~", 6);
    check_paste(text, WUI_TK_TEXT_LIMIT_INPUT, true, NULL,
                expected, WUI_TK_TEXT_LIMIT_INPUT + 12, false);
    free(expected);
    free(text);
}

static void check_whole_event(void)
{
    char text[9000];
    memset(text, 'x', sizeof(text));
    memcpy(text + 4095, "\xe2\x82\xac", 3);
    memcpy(text + 8191, "\r\n", 2);
    char expected[sizeof(text) + 12];
    memcpy(expected, "\033[200~", 6);
    memcpy(expected + 6, text, 8192);
    memcpy(expected + 6 + 8192, text + 8193, sizeof(text) - 8193);
    memcpy(expected + 6 + sizeof(text) - 1, "\033[201~", 6);
    wui_tk_input_queue input = {0};
    assert(wui_tk_input_queue_push_paste(&input, text, sizeof(text)) == sizeof(text));
    wui_tk_input_event ev;
    assert(wui_tk_input_queue_take(&input, &ev));
    check_paste(ev.paste.data, ev.paste.len, true, NULL,
                expected, sizeof(text) + 11, false);
    wui_tk_input_event_release(&ev);
    assert(!wui_tk_input_queue_take(&input, &ev));
}

/* A push from another thread writes what the pty accepts and leaves the rest
 * for the loop thread. The loop thread must then write it without a push on
 * its own thread. */
struct thread_push {
    struct session_write_queue *queue;
    const char *data;
    size_t len;
    bool ok;
};

static void *thread_push_main(void *data)
{
    struct thread_push *push = data;
    push->ok = session_write_queue_push_bytes(push->queue, push->data, push->len);
    return NULL;
}

static void check_push_from_another_thread(void)
{
    int fds[2];
    assert(pipe_nonblocking_cloexec(fds) == 0);
    struct yasl_loop *loop = yasl_loop_create();
    assert(loop);
    struct session_write_queue queue = {0};
    assert(session_write_queue_bind(&queue, loop, fds[1]));

    fill_pipe(fds[1]);

    struct thread_push push = { .queue = &queue, .data = "hello", .len = 5 };
    pthread_t thread;
    assert(pthread_create(&thread, NULL, thread_push_main, &push) == 0);
    assert(pthread_join(thread, NULL) == 0);
    assert(push.ok);

    /* Make room in the pty. The queue writes the bytes that it kept. */
    char drain[8192];
    while (read(fds[0], drain, sizeof(drain)) > 0)
        ;

    struct receiver receiver = { .loop = loop, .expected = "hello", .length = 5 };
    run_receiver(loop, fds[0], &receiver, 2000);
    assert(receiver.received == 5);

    session_write_queue_destroy(&queue);
    close(fds[0]);
    close(fds[1]);
    yasl_loop_destroy(loop);
}

int main(void)
{
    const char input[] = "hi 世界\r\nnext\n\033\003";
    const char expected[] = "\033[200~hi 世界\rnext\r\033[201~";
    check_paste(input, sizeof(input) - 1, true, NULL, expected, sizeof(expected) - 1, false);

    size_t len = 256 * 1024;
    char *text = malloc(len + 4);
    assert(text);
    memset(text, 'z', len);
    memcpy(text + len, "tail", 4);
    check_paste(text, len, false, "tail", text, len + 4, false);
    memcpy(text + len, "\033\003\n\177", 4);
    check_paste(text, len, false, "\033\003\n\177", text, len + 4, false);
    text[0] = '\0';
    text[1] = '\033';
    text[2] = '\n';
    check_paste(text, len, false, "\033\003\n\177", text, len + 4, true);
    free(text);

    check_paste("\033\003\177", 3, false, "ok", "ok", 2, false);
    check_paste("", 0, true, "ok", "ok", 2, false);

    const char invalid[] = "a\xff\x80\xc0\xaf\xed\xa0\x80\xf4\x90\x80\x80"
                           "\xc2\x9b" "b\xe2\x82";
    check_paste(invalid, sizeof(invalid) - 1, true, NULL,
                "\033[200~ab\033[201~", 14, false);
    check_paste("\r\n\r\n\n\t", 6, false, NULL, "\r\r\r\t", 4, false);
    check_paste("\033\003\177", 3, true, "ok", "ok", 2, false);
    check_maximum_paste();
    check_paste_over_limit();
    check_whole_event();
    check_reuse_and_atomic_rejection();
    check_failure_recovery();
    check_queue_cap();
    check_reply_cap();
    check_push_from_another_thread();
    puts("PASS: paste framing, filtering, ordering, partial-write, queue-cap, and cross-thread tests");
    return 0;
}
