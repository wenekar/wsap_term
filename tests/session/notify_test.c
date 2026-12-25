#define _GNU_SOURCE

#include <assert.h>
#include <dirent.h>
#include <signal.h>
#include <stdalign.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "session/session.h"
#include "yasl/yasl.h"
#include <wui_tk/types.h>

#ifndef __linux__
int main(void)
{
    return 0;
}
#else

static void on_exited(void *ud)
{
    yasl_loop_quit(ud);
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

static bool has_forbidden_chars(const char *s, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7f)
            return true;
        if (c == 0xc2 && i + 1 < len) {
            unsigned char c1 = (unsigned char)s[i + 1];
            if (c1 >= 0x80 && c1 <= 0x9f)
                return true;
        }
        if (c == 0xe2 && i + 2 < len) {
            unsigned char b1 = (unsigned char)s[i + 1];
            unsigned char b2 = (unsigned char)s[i + 2];
            if (b1 == 0x80 && b2 >= 0xaa && b2 <= 0xae)
                return true;
            if (b1 == 0x81 && b2 >= 0xa6 && b2 <= 0xa9)
                return true;
        }
    }
    return false;
}

static void scan_calls(const char *dir, int *calls, int *pending,
                       char *first_path, size_t first_cap)
{
    *calls = 0;
    *pending = 0;
    if (first_cap)
        first_path[0] = '\0';

    DIR *d = opendir(dir);
    assert(d);
    struct dirent *e;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "tmp.", 4) == 0) {
            (*pending)++;
        } else if (strncmp(e->d_name, "call.", 5) == 0) {
            (*calls)++;
            if (first_cap && (!first_path[0] || strcmp(e->d_name, first_path) < 0))
                snprintf(first_path, first_cap, "%s", e->d_name);
        }
    }
    closedir(d);
}

static void cleanup_dir(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d)
        return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        char path[1024];
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        unlink(path);
    }
    closedir(d);
    rmdir(dir);
}

static void write_padded(FILE *fp, const char *prefix, size_t target, char fill)
{
    size_t plen = strlen(prefix);
    assert(plen <= target);
    assert(fwrite(prefix, 1, plen, fp) == plen);
    for (size_t i = plen; i < target; i++)
        assert(fputc(fill, fp) == fill);
}

int main(void)
{
    const char *base = getenv("TMPDIR");
    if (!base || !base[0])
        base = ".";
    char dir[512];
    int dn = snprintf(dir, sizeof(dir), "%s/wsap-notify-test-XXXXXX", base);
    assert(dn > 0 && (size_t)dn < sizeof(dir));
    assert(mkdtemp(dir));

    char stub[640];
    char payload[640];
    snprintf(stub, sizeof(stub), "%s/notify-send", dir);
    snprintf(payload, sizeof(payload), "%s/payload.bin", dir);

    FILE *sf = fopen(stub, "w");
    assert(sf);
    fprintf(sf,
            "#!/bin/sh\n"
            "printf -- '%%s\\0' \"$@\" > '%s/tmp.'$$ && "
            "mv '%s/tmp.'$$ '%s/call.'$$\n",
            dir, dir, dir);
    assert(fclose(sf) == 0);
    assert(chmod(stub, 0755) == 0);

    FILE *pf = fopen(payload, "wb");
    assert(pf);
    fputs("\033]777;notify;", pf);
    write_padded(pf, "--icon=/etc/hostname\x7f\xc2\x9b\xe2\x80\xae", 5000, 'T');
    fputc(';', pf);
    write_padded(pf, "-w\x7f\xc2\x85\xe2\x81\xa6", 5000, 'B');
    fputc('\007', pf);
    for (int i = 1; i < 100; i++)
        fprintf(pf, "\033]777;notify;BurstTitle%d;BurstBody%d\007", i, i);
    assert(fclose(pf) == 0);

    const char *old_path = getenv("PATH");
    char *saved_path = old_path ? strdup(old_path) : NULL;
    size_t path_len = strlen(dir) + 1 + (saved_path ? strlen(saved_path) : 0) + 1;
    char *new_path = malloc(path_len);
    assert(new_path);
    snprintf(new_path, path_len, "%s:%s", dir, saved_path ? saved_path : "");
    assert(setenv("PATH", new_path, 1) == 0);
    free(new_path);

    char command[768];
    snprintf(command, sizeof(command), "/bin/sh -c 'cat \"%s\"'", payload);

    static const struct session_host host = { .exited = on_exited };
    static alignas(64) struct session s;
    struct yasl_loop *loop = yasl_loop_create();
    assert(loop);
    assert(yasl_loop_watch_signals(loop, (const int[]){ SIGCHLD }, 1,
                                   on_signal, NULL) == 0);
    assert(session_init(&s, loop, &(struct session_spec){
        .command = command,
        .grid = { .x = 80, .y = 24 },
    }));
    session_set_host(&s, &host, loop);
    assert(yasl_loop_add_timer(loop, WUI_TK_MS_TO_NS(5000), on_timeout, loop));
    assert(yasl_loop_run(loop) == 0);
    session_fini(&s);
    yasl_loop_unwatch_signals(loop);
    assert(yasl_loop_destroy(loop) == 0);

    /* Detached notify-send stub processes finish asynchronously after the
     * session exits; wait until invocations settle. */
    int calls = 0, pending = 0, prev_calls = -1, stable_ticks = 0;
    char first_name[256] = {0};
    for (int i = 0; i < 200; i++) {
        scan_calls(dir, &calls, &pending, first_name, sizeof(first_name));
        if (calls > 0 && pending == 0 && calls == prev_calls) {
            if (++stable_ticks >= 25)
                break;
        } else {
            stable_ticks = 0;
        }
        prev_calls = calls;
        usleep(10000);
    }

    int failures = 0;
    if (calls != 1) {
        fprintf(stderr, "FAIL boundary-6: expected 1 notification, started %d\n",
                calls);
        failures++;
    }

    if (first_name[0]) {
        char call_path[1024];
        snprintf(call_path, sizeof(call_path), "%s/%s", dir, first_name);
        FILE *cf = fopen(call_path, "rb");
        assert(cf);
        assert(fseek(cf, 0, SEEK_END) == 0);
        long sz = ftell(cf);
        assert(sz >= 0);
        rewind(cf);
        char *buf = malloc((size_t)sz + 1);
        assert(buf);
        size_t got = fread(buf, 1, (size_t)sz, cf);
        fclose(cf);
        buf[got] = '\0';

        const char *args[16];
        size_t arg_lens[16];
        int argc = 0;
        for (size_t off = 0; off < got && argc < 16;) {
            size_t len = strlen(buf + off);
            args[argc] = buf + off;
            arg_lens[argc] = len;
            argc++;
            off += len + 1;
        }

        int pos_base = 0;
        for (int i = 0; i < argc; i++) {
            if (strcmp(args[i], "--") == 0) {
                pos_base = i + 1;
                break;
            }
        }

        const char *title = pos_base < argc ? args[pos_base] : "";
        size_t title_len = pos_base < argc ? arg_lens[pos_base] : 0;
        const char *body = pos_base + 1 < argc ? args[pos_base + 1] : "";
        size_t body_len = pos_base + 1 < argc ? arg_lens[pos_base + 1] : 0;

        if (title_len > 256) {
            fprintf(stderr, "FAIL boundary-6: title length %zu exceeds 256 bytes\n",
                    title_len);
            failures++;
        }
        if (body_len > 1024) {
            fprintf(stderr, "FAIL boundary-6: body length %zu exceeds 1024 bytes\n",
                    body_len);
            failures++;
        }
        if (has_forbidden_chars(title, title_len)) {
            fprintf(stderr, "FAIL boundary-6: title retained control or bidi characters\n");
            failures++;
        }
        if (has_forbidden_chars(body, body_len)) {
            fprintf(stderr, "FAIL boundary-6: body retained control or bidi characters\n");
            failures++;
        }
        free(buf);
    }

    if (saved_path) {
        assert(setenv("PATH", saved_path, 1) == 0);
        free(saved_path);
    } else {
        unsetenv("PATH");
    }
    cleanup_dir(dir);
    return failures ? 1 : 0;
}
#endif
