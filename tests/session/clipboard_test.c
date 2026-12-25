#define _GNU_SOURCE

#include <assert.h>
#include <signal.h>
#include <stdalign.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "session/session.h"
#include "yasl/yasl.h"
#include <wui_tk/types.h>

enum { LARGE_CLIP_BYTES = 128 * 1024 };

struct clip_watch {
    struct yasl_loop *loop;
    char *text;
    char *primary_text;
    unsigned calls;
    unsigned primary_calls;
    bool exited;
};

static void on_clipboard(void *ud, const char *text, bool primary)
{
    struct clip_watch *w = ud;
    if (primary) {
        w->primary_calls++;
        free(w->primary_text);
        w->primary_text = text ? strdup(text) : NULL;
    } else {
        w->calls++;
        free(w->text);
        w->text = text ? strdup(text) : NULL;
    }
}

static void on_exited(void *ud)
{
    struct clip_watch *w = ud;
    w->exited = true;
    yasl_loop_quit(w->loop);
}

static void on_signal(void *ud, int signo)
{
    (void)ud;
    if (signo == SIGCHLD)
        session_reap_exited();
}

static uint64_t on_timeout(void *ud, uint64_t id, uint64_t interval_ns)
{
    (void)id;
    (void)interval_ns;
    yasl_loop_quit(ud);
    return 0;
}

/* Each case runs in its own session so a coalescing host-event mailbox cannot
 * overwrite an earlier clipboard payload before the loop dispatches it. */
static struct clip_watch run_payload(const char *data, size_t len)
{
    const char *dir = getenv("TMPDIR");
    if (!dir || !dir[0])
        dir = ".";
    char path[512];
    int pn = snprintf(path, sizeof(path), "%s/wsap-clip-XXXXXX", dir);
    assert(pn > 0 && (size_t)pn < sizeof(path));
    int fd = mkstemp(path);
    assert(fd >= 0);
    for (size_t off = 0; off < len;) {
        ssize_t n = write(fd, data + off, len - off);
        assert(n > 0);
        off += (size_t)n;
    }
    close(fd);

    char command[600];
    snprintf(command, sizeof(command), "/bin/sh -c 'cat \"%s\"'", path);

    static const struct session_host host = {
        .clipboard = on_clipboard,
        .exited = on_exited,
    };
    static alignas(64) struct session s;
    struct yasl_loop *loop = yasl_loop_create();
    assert(loop);
    assert(yasl_loop_watch_signals(loop, (const int[]){ SIGCHLD }, 1,
                                   on_signal, NULL) == 0);
    struct clip_watch w = { .loop = loop };
    assert(session_init(&s, loop, &(struct session_spec){
        .command = command,
        .grid = { .x = 80, .y = 24 },
    }));
    session_set_host(&s, &host, &w);
    assert(yasl_loop_add_timer(loop, WUI_TK_MS_TO_NS(5000), on_timeout, loop));
    assert(yasl_loop_run(loop) == 0);
    unlink(path);

    session_fini(&s);
    yasl_loop_unwatch_signals(loop);
    assert(yasl_loop_destroy(loop) == 0);
    assert(w.exited);
    return w;
}

static char *encode_b64(const unsigned char *in, size_t len, size_t *out_len)
{
    static const char lut[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char *out = malloc(((len + 2) / 3) * 4 + 1);
    assert(out);
    char *p = out;
    for (size_t i = 0; i < len; i += 3) {
        unsigned v = ((unsigned)in[i] << 16) |
                     (i + 1 < len ? (unsigned)in[i + 1] << 8 : 0u) |
                     (i + 2 < len ? (unsigned)in[i + 2] : 0u);
        *p++ = lut[(v >> 18) & 63u];
        *p++ = lut[(v >> 12) & 63u];
        *p++ = i + 1 < len ? lut[(v >> 6) & 63u] : '=';
        *p++ = i + 2 < len ? lut[v & 63u] : '=';
    }
    *p = '\0';
    *out_len = (size_t)(p - out);
    return out;
}

int main(void)
{
    int failures = 0;

    static const char explicit_c[] = "\033]52;c;aGVsbG8=\007";
    struct clip_watch w = run_payload(explicit_c, sizeof(explicit_c) - 1);
    if (w.calls != 1 || w.primary_calls != 0 || !w.text || strcmp(w.text, "hello") != 0) {
        fprintf(stderr, "FAIL clipboard explicit c: calls=%u primary=%u text=\"%s\"\n",
                w.calls, w.primary_calls, w.text ? w.text : "(null)");
        failures++;
    }
    free(w.text);
    free(w.primary_text);

    static const char empty_sel[] = "\033]52;;aGVsbG8=\007";
    w = run_payload(empty_sel, sizeof(empty_sel) - 1);
    if (w.calls != 1 || w.primary_calls != 0 || !w.text || strcmp(w.text, "hello") != 0) {
        fprintf(stderr,
                "FAIL lead-2 empty-selection OSC 52: calls=%u primary=%u text=\"%s\" (expected \"hello\")\n",
                w.calls, w.primary_calls, w.text ? w.text : "(null)");
        failures++;
    }
    free(w.text);
    free(w.primary_text);

    static const char primary_p[] = "\033]52;p;cHJpbQ==\007";
    w = run_payload(primary_p, sizeof(primary_p) - 1);
    if (w.calls != 0 || w.primary_calls != 1 ||
        !w.primary_text || strcmp(w.primary_text, "prim") != 0) {
        fprintf(stderr,
                "FAIL boundary-10 OSC 52 primary (p): calls=%u primary=%u text=\"%s\"\n",
                w.calls, w.primary_calls, w.primary_text ? w.primary_text : "(null)");
        failures++;
    }
    free(w.text);
    free(w.primary_text);

    static const char primary_s[] = "\033]52;s;c2Vs\007";
    w = run_payload(primary_s, sizeof(primary_s) - 1);
    if (w.calls != 0 || w.primary_calls != 1 ||
        !w.primary_text || strcmp(w.primary_text, "sel") != 0) {
        fprintf(stderr,
                "FAIL boundary-10 OSC 52 primary (s): calls=%u primary=%u text=\"%s\"\n",
                w.calls, w.primary_calls, w.primary_text ? w.primary_text : "(null)");
        failures++;
    }
    free(w.text);
    free(w.primary_text);

    static const char both_pc[] = "\033]52;pc;Ym90aA==\007";
    w = run_payload(both_pc, sizeof(both_pc) - 1);
    if (w.calls != 1 || w.primary_calls != 1 ||
        !w.text || strcmp(w.text, "both") != 0 ||
        !w.primary_text || strcmp(w.primary_text, "both") != 0) {
        fprintf(stderr,
                "FAIL boundary-10 OSC 52 both (pc): calls=%u clip=\"%s\" primary=%u prim=\"%s\"\n",
                w.calls, w.text ? w.text : "(null)",
                w.primary_calls, w.primary_text ? w.primary_text : "(null)");
        failures++;
    }
    free(w.text);
    free(w.primary_text);

    static const char ignored_q[] = "\033]52;q;aWdu\007";
    w = run_payload(ignored_q, sizeof(ignored_q) - 1);
    if (w.calls != 0 || w.primary_calls != 0) {
        fprintf(stderr,
                "FAIL boundary-10 OSC 52 ignored (q): calls=%u primary=%u\n",
                w.calls, w.primary_calls);
        failures++;
    }
    free(w.text);
    free(w.primary_text);

    unsigned char *raw = malloc(LARGE_CLIP_BYTES);
    assert(raw);
    memset(raw, 'A', LARGE_CLIP_BYTES);
    size_t b64_len = 0;
    char *b64 = encode_b64(raw, LARGE_CLIP_BYTES, &b64_len);
    free(raw);

    size_t seq_len = 7 + b64_len + 1;
    char *seq = malloc(seq_len + 1);
    assert(seq);
    memcpy(seq, "\033]52;c;", 7);
    memcpy(seq + 7, b64, b64_len);
    seq[7 + b64_len] = '\007';
    seq[seq_len] = '\0';
    free(b64);

    w = run_payload(seq, seq_len);
    free(seq);
    bool large_ok = w.calls == 1 && w.primary_calls == 0 && w.text &&
                    strlen(w.text) == LARGE_CLIP_BYTES;
    for (size_t i = 0; large_ok && i < LARGE_CLIP_BYTES; i++) {
        if (w.text[i] != 'A')
            large_ok = false;
    }
    if (!large_ok) {
        fprintf(stderr,
                "FAIL boundary-10 large OSC 52 (>100 KiB): calls=%u len=%zu (expected %d)\n",
                w.calls, w.text ? strlen(w.text) : 0u, LARGE_CLIP_BYTES);
        failures++;
    }
    free(w.text);
    free(w.primary_text);

    return failures ? 1 : 0;
}
