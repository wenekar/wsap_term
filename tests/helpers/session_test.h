#ifndef WSAP_TEST_SESSION_TEST_H
#define WSAP_TEST_SESSION_TEST_H

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <unistd.h>

#include "session/session.h"
#include "yasl/yasl.h"

static inline uint64_t test_session_now_ms(void)
{
    return yasl_time_ns() / UINT64_C(1000000);
}

static inline void test_session_on_signal(void *ud, int signo)
{
    (void)ud;
    if (signo == SIGCHLD)
        session_reap_exited();
}

static inline uint64_t test_session_on_timeout(void *ud, uint64_t id,
                                               uint64_t interval_ns)
{
    (void)id;
    (void)interval_ns;
    yasl_loop_quit(ud);
    return 0;
}

static inline void test_session_bind_pipe(struct session *session, int fds[2])
{
    assert(session != NULL);
    assert(pipe(fds) == 0);
    for (int i = 0; i < 2; i++) {
        assert(fcntl(fds[i], F_SETFD, FD_CLOEXEC) == 0);
        assert(fcntl(fds[i], F_SETFL,
                     fcntl(fds[i], F_GETFL) | O_NONBLOCK) == 0);
    }
    assert(session_write_queue_bind(&session->input_writer, session->loop,
                                    fds[1]));
}

static inline size_t test_read_nonblock(int fd, char *buf, size_t cap)
{
    size_t used = 0;
    while (used + 1 < cap) {
        ssize_t n = read(fd, buf + used, cap - 1 - used);
        if (n > 0) {
            used += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        assert(n < 0 && errno == EAGAIN);
        break;
    }
    buf[used] = '\0';
    return used;
}

static inline void test_drain_nonblock(int fd)
{
    char scratch[512];
    while (test_read_nonblock(fd, scratch, sizeof(scratch)) == sizeof(scratch) - 1)
        ;
}

#endif
