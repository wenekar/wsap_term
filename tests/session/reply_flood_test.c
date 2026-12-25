#define _GNU_SOURCE

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdalign.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "session/session.h"
#include "yasl/yasl.h"

enum {
    REPLY_LIMIT_SLACK = 64 * 1024 + 256,
    QUERIES_PER_BATCH = 10000,
    MAX_BATCHES = 105,
    PASTE_BYTES = 1024 * 1024,
};

static void fill_pipe(int fd)
{
    char fill[4096];
    memset(fill, 'f', sizeof(fill));
    while (write(fd, fill, sizeof(fill)) > 0)
        ;
}

static size_t count_lines(const char *path)
{
    FILE *fp = fopen(path, "rb");
    assert(fp);
    size_t lines = 0;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) {
        for (size_t i = 0; i < n; i++) {
            if (buf[i] == '\n')
                lines++;
        }
    }
    fclose(fp);
    return lines;
}

int main(void)
{
    int blocked[2];
    assert(pipe(blocked) == 0);
    for (int i = 0; i < 2; i++) {
        assert(fcntl(blocked[i], F_SETFD, FD_CLOEXEC) == 0);
        assert(fcntl(blocked[i], F_SETFL,
                     fcntl(blocked[i], F_GETFL) | O_NONBLOCK) == 0);
    }
    fill_pipe(blocked[1]);

    struct yasl_loop *loop = yasl_loop_create();
    assert(loop);

    static alignas(64) struct session s;
    assert(session_init(&s, loop, &(struct session_spec){
        .app_id = "reply-flood-test",
        .command = "/bin/cat",
        .grid = { .x = 80, .y = 24 },
    }));
    assert(session_write_queue_bind(&s.input_writer, loop, blocked[1]));

    const char *dir = getenv("TMPDIR");
    if (!dir || !dir[0])
        dir = ".";
    char err_path[512];
    int en = snprintf(err_path, sizeof(err_path), "%s/wsap-reply-err-XXXXXX", dir);
    assert(en > 0 && (size_t)en < sizeof(err_path));
    int err_fd = mkstemp(err_path);
    assert(err_fd >= 0);

    fflush(stderr);
    int saved_stderr = dup(STDERR_FILENO);
    assert(saved_stderr >= 0);
    assert(dup2(err_fd, STDERR_FILENO) == STDERR_FILENO);
    close(err_fd);

    size_t batch_len = (size_t)QUERIES_PER_BATCH * 3u;
    char *batch = malloc(batch_len);
    assert(batch);
    for (int i = 0; i < QUERIES_PER_BATCH; i++) {
        batch[i * 3] = '\033';
        batch[i * 3 + 1] = '[';
        batch[i * 3 + 2] = 'c';
    }

    /* Stop two batches after hitting the 16 MiB cap so a failing run records
     * thousands of stderr lines without writing a multi-gigabyte log file. */
    int extra_after_full = 0;
    for (int b = 0; b < MAX_BATCHES; b++) {
        assert(wsap_vtcore_feed(s.term, batch, batch_len, 0));
        if (s.input_writer.length >= (16u << 20) - 1024u) {
            if (++extra_after_full >= 2)
                break;
        }
    }
    free(batch);

    size_t queued = s.input_writer.length;
    bool key_ok = session_write_bytes(&s, "\003", 1);

    char *paste_buf = malloc(PASTE_BYTES);
    assert(paste_buf);
    memset(paste_buf, 'p', PASTE_BYTES);
    bool paste_ok = session_paste(&s, paste_buf, PASTE_BYTES);
    free(paste_buf);

    fflush(stderr);
    assert(dup2(saved_stderr, STDERR_FILENO) == STDERR_FILENO);
    close(saved_stderr);

    size_t stderr_lines = count_lines(err_path);
    unlink(err_path);

    int failures = 0;
    if (queued > REPLY_LIMIT_SLACK) {
        fprintf(stderr,
                "FAIL boundary-9: reply flood queued %zu bytes (expected <= %d)\n",
                queued, REPLY_LIMIT_SLACK);
        failures++;
    }
    if (!key_ok) {
        fprintf(stderr, "FAIL boundary-9: Ctrl+C key was rejected after reply flood\n");
        failures++;
    }
    if (!paste_ok) {
        fprintf(stderr, "FAIL boundary-9: 1 MiB paste was rejected after reply flood\n");
        failures++;
    }
    if (stderr_lines > 1) {
        fprintf(stderr,
                "FAIL boundary-9: stderr received %zu lines during reply flood (expected <= 1)\n",
                stderr_lines);
        failures++;
    }

    session_fini(&s);
    assert(yasl_loop_destroy(loop) == 0);
    close(blocked[0]);
    close(blocked[1]);
    return failures ? 1 : 0;
}
