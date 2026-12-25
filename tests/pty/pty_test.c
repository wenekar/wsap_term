#define _GNU_SOURCE
#include "pty/internal.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <termios.h>
#include <unistd.h>

static int spawn(struct pty *p, const char *cmd)
{
    return pty_spawn(p, &(struct pty_spec){
        .grid = { .x = 80, .y = 24 },
        .command = cmd,
    });
}

static size_t drain_child(struct pty *p, unsigned char *out, size_t cap)
{
    int fd = pty_pipe_fd(p) >= 0 ? pty_pipe_fd(p) : pty_master_fd(p);
    size_t used = 0;
    for (int idle = 0; idle < 400 && used < cap;) {
        ssize_t n = read(fd, out + used, cap - used);
        if (n > 0) {
            used += (size_t)n;
            idle = 0;
            continue;
        }
        if (n == 0)
            break;
        if (errno == EINTR)
            continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            struct pollfd pfd = { .fd = fd, .events = POLLIN };
            poll(&pfd, 1, 10);
            idle++;
            continue;
        }
        break;
    }
    return used;
}

static const char *temp_dir_root(void)
{
    const char *dir = getenv("TMPDIR");
    return dir && dir[0] ? dir : ".";
}

static char *dup_env(const char *name)
{
    const char *val = getenv(name);
    return val ? strdup(val) : NULL;
}

static void restore_env(const char *name, char *saved)
{
    if (saved) {
        setenv(name, saved, 1);
        free(saved);
    } else {
        unsetenv(name);
    }
}

static bool ends_with(const char *s, const char *suffix)
{
    size_t slen = strlen(s);
    size_t suflen = strlen(suffix);
    return slen >= suflen && !strcmp(s + slen - suflen, suffix);
}

static bool find_line_value(const char *buf, const char *prefix,
                            char *out, size_t cap)
{
    size_t plen = strlen(prefix);
    for (const char *p = buf; *p;) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        while (len > 0 && p[len - 1] == '\r')
            len--;
        if (len >= plen && !strncmp(p, prefix, plen)) {
            size_t vlen = len - plen;
            if (vlen >= cap)
                vlen = cap - 1;
            memcpy(out, p + plen, vlen);
            out[vlen] = '\0';
            return true;
        }
        if (!nl)
            break;
        p = nl + 1;
    }
    return false;
}

static void test_child_output_is_byte_exact(void)
{
    enum { PAYLOAD = 64 * 1024 };
    static unsigned char want[PAYLOAD];
    uint64_t s = 0x243F6A8885A308D3ull;
    for (size_t i = 0; i < PAYLOAD; i++) {
        s ^= s << 13; s ^= s >> 7; s ^= s << 17;
        want[i] = (unsigned char)s;
    }

    char path[PATH_MAX];
    int pn = snprintf(path, sizeof(path), "%s/wsap-pty-fidelity-XXXXXX",
                      temp_dir_root());
    assert(pn > 0 && (size_t)pn < sizeof(path));
    int fd = mkstemp(path);
    assert(fd >= 0);
    assert(write(fd, want, PAYLOAD) == (ssize_t)PAYLOAD);
    close(fd);

    char cmd[PATH_MAX + 64];
    int cn = snprintf(cmd, sizeof(cmd), "/bin/sh -c 'stty -opost; cat \"%s\"'",
                      path);
    assert(cn > 0 && (size_t)cn < sizeof(cmd));

    struct pty p = {0};
    assert(spawn(&p, cmd) == 0);

    static unsigned char got[PAYLOAD * 2];
    size_t n = drain_child(&p, got, sizeof(got));
    pty_destroy(&p);
    unlink(path);

    assert(n == PAYLOAD);
    assert(!memcmp(got, want, PAYLOAD));
}

static void expect_env(const char *cmd, const char *needle, const char *alt)
{
    struct pty p = {0};
    assert(spawn(&p, cmd) == 0);

    unsigned char buf[512];
    size_t n = drain_child(&p, buf, sizeof(buf) - 1);
    pty_destroy(&p);

    assert(n > 0);
    buf[n] = '\0';
    assert(strstr((char *)buf, needle) != NULL ||
           (alt && strstr((char *)buf, alt) != NULL));
}

static void test_spawn_locale_env(void)
{
    unsetenv("LANG");
    unsetenv("LC_ALL");
    unsetenv("LC_CTYPE");
    expect_env("printenv LANG", "UTF-8", "utf8");

    setenv("LANG", "test_LOCALE.UTF-8", 1);
    expect_env("printenv LANG", "test_LOCALE.UTF-8", NULL);
}

static int test_spawn_term_env(void)
{
    char *saved_ti = dup_env("TERMINFO");
    char *saved_dirs = dup_env("TERMINFO_DIRS");
    unsetenv("TERMINFO");
    unsetenv("TERMINFO_DIRS");

    struct pty p = {0};
    assert(spawn(&p, "/bin/sh -c 'printf \"TERMINFO=%s\\nTERM=%s\\n\" \"${TERMINFO:-}\" \"${TERM:-}\"'") == 0);
    unsigned char buf[4096];
    size_t n = drain_child(&p, buf, sizeof(buf) - 1);
    pty_destroy(&p);
    buf[n] = '\0';

    restore_env("TERMINFO", saved_ti);
    restore_env("TERMINFO_DIRS", saved_dirs);

    char terminfo[PATH_MAX] = "";
    char term[128] = "";
    int failures = 0;
    if (!find_line_value((char *)buf, "TERMINFO=", terminfo, sizeof(terminfo)) ||
        !find_line_value((char *)buf, "TERM=", term, sizeof(term))) {
        fprintf(stderr, "FAIL terminfo-1/4 spawn_term_env: missing output lines: %s\n",
                (char *)buf);
        return 1;
    }
#ifdef WSAP_DEV_TERMINFO_DIR
    if (strcmp(terminfo, WSAP_DEV_TERMINFO_DIR) != 0) {
        fprintf(stderr, "FAIL terminfo-1 spawn_term_env: TERMINFO=\"%s\", expected \"%s\"\n",
                terminfo, WSAP_DEV_TERMINFO_DIR);
        failures++;
    }
    if (strcmp(term, "xterm-wsap-256color") != 0) {
        fprintf(stderr, "FAIL terminfo-4 spawn_term_env: TERM=\"%s\", expected \"xterm-wsap-256color\"\n",
                term);
        failures++;
    }
#else
    if (strcmp(term, "xterm-wsap-256color") != 0 &&
        strcmp(term, "xterm-256color") != 0) {
        fprintf(stderr, "FAIL terminfo-4 spawn_term_env: TERM=\"%s\", expected \"xterm-wsap-256color\" or \"xterm-256color\"\n",
                term);
        failures++;
    }
#endif
    return failures;
}

static int test_stale_home_terminfo(void)
{
#ifdef WSAP_DEV_TERMINFO_DIR
    char home[PATH_MAX];
    int hn = snprintf(home, sizeof(home), "%s/wsap-home-XXXXXX", temp_dir_root());
    assert(hn > 0 && (size_t)hn < sizeof(home));
    assert(mkdtemp(home) != NULL);

    char ti_src[PATH_MAX + 32];
    char ti_dir[PATH_MAX + 32];
    int sn = snprintf(ti_src, sizeof(ti_src), "%s/stale.ti", home);
    int dn = snprintf(ti_dir, sizeof(ti_dir), "%s/.terminfo", home);
    assert(sn > 0 && (size_t)sn < sizeof(ti_src));
    assert(dn > 0 && (size_t)dn < sizeof(ti_dir));
    assert(mkdir(ti_dir, 0755) == 0);

    FILE *f = fopen(ti_src, "w");
    assert(f != NULL);
    fputs("xterm-wsap-256color|stale 2-color copy,\n\tcolors#2,\n", f);
    assert(fclose(f) == 0);

    pid_t tic_pid = fork();
    assert(tic_pid >= 0);
    if (tic_pid == 0) {
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO)
                close(devnull);
        }
        execlp("tic", "tic", "-x", "-o", ti_dir, ti_src, (char *)NULL);
        _exit(127);
    }
    int status = 0;
    assert(waitpid(tic_pid, &status, 0) == tic_pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);

    char stale_sub[PATH_MAX + 48];
    char stale_entry[PATH_MAX + 80];
    int subn = snprintf(stale_sub, sizeof(stale_sub), "%s/x", ti_dir);
    int entn = snprintf(stale_entry, sizeof(stale_entry), "%s/xterm-wsap-256color", stale_sub);
    assert(subn > 0 && (size_t)subn < sizeof(stale_sub));
    assert(entn > 0 && (size_t)entn < sizeof(stale_entry));
    if (access(stale_entry, R_OK) != 0) {
        subn = snprintf(stale_sub, sizeof(stale_sub), "%s/78", ti_dir);
        entn = snprintf(stale_entry, sizeof(stale_entry), "%s/xterm-wsap-256color", stale_sub);
        assert(subn > 0 && (size_t)subn < sizeof(stale_sub));
        assert(entn > 0 && (size_t)entn < sizeof(stale_entry));
    }
    assert(access(stale_entry, R_OK) == 0);

    char *saved_home = dup_env("HOME");
    char *saved_ti = dup_env("TERMINFO");
    char *saved_dirs = dup_env("TERMINFO_DIRS");
    setenv("HOME", home, 1);
    unsetenv("TERMINFO");
    unsetenv("TERMINFO_DIRS");

    struct pty p = {0};
    assert(spawn(&p, "/bin/sh -c 'c=no-tput; if command -v tput >/dev/null 2>&1; then c=$(tput colors 2>/dev/null || echo err); fi; printf \"TERMINFO=%s\\nTERM=%s\\nCOLORS=%s\\n\" \"${TERMINFO:-}\" \"${TERM:-}\" \"$c\"'") == 0);
    unsigned char buf[4096];
    size_t n = drain_child(&p, buf, sizeof(buf) - 1);
    pty_destroy(&p);
    buf[n] = '\0';

    restore_env("HOME", saved_home);
    restore_env("TERMINFO", saved_ti);
    restore_env("TERMINFO_DIRS", saved_dirs);

    unlink(stale_entry);
    rmdir(stale_sub);
    rmdir(ti_dir);
    unlink(ti_src);
    rmdir(home);

    char terminfo[PATH_MAX] = "";
    char term[128] = "";
    char colors[64] = "";
    int failures = 0;
    if (!find_line_value((char *)buf, "TERMINFO=", terminfo, sizeof(terminfo)) ||
        !find_line_value((char *)buf, "TERM=", term, sizeof(term)) ||
        !find_line_value((char *)buf, "COLORS=", colors, sizeof(colors))) {
        fprintf(stderr, "FAIL terminfo-1 stale_home: missing output lines: %s\n",
                (char *)buf);
        return 1;
    }
    if (strcmp(terminfo, WSAP_DEV_TERMINFO_DIR) != 0) {
        fprintf(stderr, "FAIL terminfo-1 stale_home: TERMINFO=\"%s\", expected \"%s\"\n",
                terminfo, WSAP_DEV_TERMINFO_DIR);
        failures++;
    }
    if (strcmp(term, "xterm-wsap-256color") != 0) {
        fprintf(stderr, "FAIL terminfo-4 stale_home: TERM=\"%s\", expected \"xterm-wsap-256color\"\n",
                term);
        failures++;
    }
    if (strcmp(colors, "no-tput") != 0 && strcmp(colors, "256") != 0) {
        fprintf(stderr, "FAIL terminfo-1 stale_home: tput colors=\"%s\", expected \"256\"\n",
                colors);
        failures++;
    }
    return failures;
#else
    return 0;
#endif
}

static int test_shell_function_autoload(void)
{
#ifndef WSAP_DEV_THEMES_DIR
    /* Package builds disable dev_paths; skip only when shell integration is not installed. */
    if (access(WSAP_DATADIR "/wsap_term/shell/bashrc", R_OK) != 0)
        return 0;
#endif
    char *saved_shell = dup_env("SHELL");
    char *saved_zdot = dup_env("ZDOTDIR");
    char *saved_wsap_zdot = dup_env("WSAP_ZDOTDIR");
    int failures = 0;
    struct pty_spec spec = { .grid = { .x = 80, .y = 24 } };

    setenv("SHELL", "/bin/bash", 1);
    unsetenv("ZDOTDIR");
    unsetenv("WSAP_ZDOTDIR");
    struct pty_plan plan;
    assert(pty_plan_init(&plan, &spec) == 0);
    assert(pty_plan_env(&plan, &spec, -1, -1, NULL) == 0);
    if (!plan.argv[0] || strcmp(plan.argv[0], "/bin/bash") != 0 ||
        !plan.argv[1] || strcmp(plan.argv[1], "--rcfile") != 0 ||
        !plan.argv[2] || !ends_with(plan.argv[2], "/bashrc") ||
        plan.argv[3] != NULL) {
        fprintf(stderr, "FAIL ssh-1 bash autoload: argv=[%s, %s, %s]\n",
                plan.argv[0] ? plan.argv[0] : "(null)",
                plan.argv[1] ? plan.argv[1] : "(null)",
                (plan.argv[1] && plan.argv[2]) ? plan.argv[2] : "(null)");
        failures++;
    }
    pty_plan_free(&plan);

    setenv("SHELL", "/usr/bin/fish", 1);
    assert(pty_plan_init(&plan, &spec) == 0);
    assert(pty_plan_env(&plan, &spec, -1, -1, NULL) == 0);
    if (!plan.argv[0] || strcmp(plan.argv[0], "/usr/bin/fish") != 0 ||
        !plan.argv[1] || strcmp(plan.argv[1], "-C") != 0 ||
        !plan.argv[2] || !strstr(plan.argv[2], "source ") ||
        !strstr(plan.argv[2], "wsap-ssh.fish") ||
        plan.argv[3] != NULL) {
        fprintf(stderr, "FAIL ssh-1 fish autoload: argv=[%s, %s, %s]\n",
                plan.argv[0] ? plan.argv[0] : "(null)",
                plan.argv[1] ? plan.argv[1] : "(null)",
                (plan.argv[1] && plan.argv[2]) ? plan.argv[2] : "(null)");
        failures++;
    }
    pty_plan_free(&plan);

    setenv("SHELL", "/usr/bin/zsh", 1);
    setenv("ZDOTDIR", "/custom/zdotdir", 1);
    unsetenv("WSAP_ZDOTDIR");
    assert(pty_plan_init(&plan, &spec) == 0);
    assert(pty_plan_env(&plan, &spec, -1, -1, NULL) == 0);
    const char *zdot = pty_env_get(&plan.env, "ZDOTDIR");
    const char *wsap_zdot = pty_env_get(&plan.env, "WSAP_ZDOTDIR");
    if (!plan.argv[0] || strcmp(plan.argv[0], "/usr/bin/zsh") != 0 ||
        plan.argv[1] != NULL ||
        !zdot || !ends_with(zdot, "/zsh") ||
        !wsap_zdot || strcmp(wsap_zdot, "/custom/zdotdir") != 0) {
        fprintf(stderr, "FAIL ssh-1 zsh autoload (existing ZDOTDIR): ZDOTDIR=\"%s\" WSAP_ZDOTDIR=\"%s\"\n",
                zdot ? zdot : "(null)", wsap_zdot ? wsap_zdot : "(null)");
        failures++;
    }
    pty_plan_free(&plan);

    unsetenv("ZDOTDIR");
    unsetenv("WSAP_ZDOTDIR");
    assert(pty_plan_init(&plan, &spec) == 0);
    assert(pty_plan_env(&plan, &spec, -1, -1, NULL) == 0);
    zdot = pty_env_get(&plan.env, "ZDOTDIR");
    wsap_zdot = pty_env_get(&plan.env, "WSAP_ZDOTDIR");
    if (!zdot || !ends_with(zdot, "/zsh") || wsap_zdot != NULL) {
        fprintf(stderr, "FAIL ssh-1 zsh autoload (unset ZDOTDIR): ZDOTDIR=\"%s\" WSAP_ZDOTDIR=\"%s\"\n",
                zdot ? zdot : "(null)", wsap_zdot ? wsap_zdot : "(null)");
        failures++;
    }
    pty_plan_free(&plan);

    setenv("SHELL", "/bin/dash", 1);
    unsetenv("ZDOTDIR");
    unsetenv("WSAP_ZDOTDIR");
    assert(pty_plan_init(&plan, &spec) == 0);
    assert(pty_plan_env(&plan, &spec, -1, -1, NULL) == 0);
    if (!plan.argv[0] || strcmp(plan.argv[0], "/bin/dash") != 0 ||
        plan.argv[1] != NULL ||
        pty_env_get(&plan.env, "ZDOTDIR") != NULL ||
        pty_env_get(&plan.env, "WSAP_ZDOTDIR") != NULL) {
        fprintf(stderr, "FAIL ssh-1 dash: unexpected argv or ZDOTDIR modification\n");
        failures++;
    }
    pty_plan_free(&plan);

    struct pty_spec bash_args = { .grid = { .x = 80, .y = 24 }, .command = "/bin/bash -l" };
    assert(pty_plan_init(&plan, &bash_args) == 0);
    assert(pty_plan_env(&plan, &bash_args, -1, -1, NULL) == 0);
    if (!plan.argv[0] || strcmp(plan.argv[0], "/bin/bash") != 0 ||
        !plan.argv[1] || strcmp(plan.argv[1], "-l") != 0 ||
        plan.argv[2] != NULL) {
        fprintf(stderr, "FAIL ssh-1 bash with args: argv was modified\n");
        failures++;
    }
    pty_plan_free(&plan);

    struct pty_spec fish_args = { .grid = { .x = 80, .y = 24 }, .command = "/usr/bin/fish -c true" };
    assert(pty_plan_init(&plan, &fish_args) == 0);
    assert(pty_plan_env(&plan, &fish_args, -1, -1, NULL) == 0);
    if (!plan.argv[0] || strcmp(plan.argv[0], "/usr/bin/fish") != 0 ||
        !plan.argv[1] || strcmp(plan.argv[1], "-c") != 0 ||
        !plan.argv[2] || strcmp(plan.argv[2], "true") != 0 ||
        plan.argv[3] != NULL) {
        fprintf(stderr, "FAIL ssh-1 fish with args: argv was modified\n");
        failures++;
    }
    pty_plan_free(&plan);

    setenv("ZDOTDIR", "/custom/zdotdir", 1);
    unsetenv("WSAP_ZDOTDIR");
    struct pty_spec zsh_args = { .grid = { .x = 80, .y = 24 }, .command = "/usr/bin/zsh -f" };
    assert(pty_plan_init(&plan, &zsh_args) == 0);
    assert(pty_plan_env(&plan, &zsh_args, -1, -1, NULL) == 0);
    zdot = pty_env_get(&plan.env, "ZDOTDIR");
    wsap_zdot = pty_env_get(&plan.env, "WSAP_ZDOTDIR");
    if (!plan.argv[0] || strcmp(plan.argv[0], "/usr/bin/zsh") != 0 ||
        !plan.argv[1] || strcmp(plan.argv[1], "-f") != 0 ||
        plan.argv[2] != NULL ||
        !zdot || strcmp(zdot, "/custom/zdotdir") != 0 ||
        wsap_zdot != NULL) {
        fprintf(stderr, "FAIL ssh-1 zsh with args: argv or ZDOTDIR was modified\n");
        failures++;
    }
    pty_plan_free(&plan);

    restore_env("SHELL", saved_shell);
    restore_env("ZDOTDIR", saved_zdot);
    restore_env("WSAP_ZDOTDIR", saved_wsap_zdot);
    return failures;
}

static void test_window_pixels(void)
{
    struct pty p = {0};
    const wui_tk_vec2i cell = {.x = 8, .y = 16};
    assert(pty_spawn(&p, &(struct pty_spec){
        .grid = {.x = 80, .y = 24}, .cell_pixels = cell, .command = "/bin/cat",
    }) == 0);
    struct winsize size;
    int master = pty_master_fd(&p);
    assert(ioctl(master, TIOCGWINSZ, &size) == 0);
    assert(size.ws_xpixel == 640 && size.ws_ypixel == 384);
    pty_resize(&p, (wui_tk_vec2i){.x = 120, .y = 40}, cell);
    assert(ioctl(master, TIOCGWINSZ, &size) == 0);
    assert(size.ws_xpixel == 960 && size.ws_ypixel == 640);
    pty_destroy(&p);
}

static void test_spec_env_overrides(void)
{
    static const char *const env[] = {
        "TERM=dumb",
        "WSAP_SPEC_VAR=from_spec",
        NULL,
    };
    struct pty p = {0};
    assert(pty_spawn(&p, &(struct pty_spec){
        .grid = { .x = 80, .y = 24 },
        .command = "/bin/sh -c 'echo $TERM $WSAP_SPEC_VAR'",
        .env = env,
    }) == 0);

    unsigned char buf[512];
    size_t n = drain_child(&p, buf, sizeof(buf) - 1);
    pty_destroy(&p);

    buf[n] = '\0';
    assert(strstr((char *)buf, "dumb") != NULL);
    assert(strstr((char *)buf, "from_spec") != NULL);
}

static void test_master_fd_is_cloexec(void)
{
    struct pty p = {0};
    assert(spawn(&p, "true") == 0);
    int flags = fcntl(pty_master_fd(&p), F_GETFD);
    pty_destroy(&p);
    assert(flags >= 0);
    assert(flags & FD_CLOEXEC);
}

static void test_priv_cmd_spelling_no_fast_pipe(void)
{
    char dir[PATH_MAX];
    int dn = snprintf(dir, sizeof(dir), "%s/wsap-privcmd-XXXXXX",
                      temp_dir_root());
    assert(dn > 0 && (size_t)dn < sizeof(dir));
    assert(mkdtemp(dir) != NULL);
    char script[PATH_MAX + 32];
    int sn = snprintf(script, sizeof(script), "%s/sudo", dir);
    assert(sn > 0 && (size_t)sn < sizeof(script));
    FILE *f = fopen(script, "w");
    assert(f);
    fputs("#!/bin/sh\necho FASTPIPE=${WSAP_FAST_PIPE:-unset}\n", f);
    fclose(f);
    assert(chmod(script, 0755) == 0);

    const char *cmds[] = {
        "  %s",
        "env %s",
        "env A=1 %s",
        "env -u A %s",
        "nice -n 5 %s",
    };
    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        char cmd[PATH_MAX + 128];
        int cn = snprintf(cmd, sizeof(cmd), cmds[i], script);
        assert(cn > 0 && (size_t)cn < sizeof(cmd));

        struct pty p = {0};
        assert(spawn(&p, cmd) == 0);
        unsigned char buf[256];
        size_t n = drain_child(&p, buf, sizeof(buf) - 1);
        pty_destroy(&p);
        buf[n] = '\0';
        assert(strstr((char *)buf, "FASTPIPE=unset") != NULL);
    }

    unlink(script);
    rmdir(dir);
}

static char *write_script(char *dir, const char *body)
{
    assert(mkdtemp(dir) != NULL);
    static char script[PATH_MAX + 32];
    int sn = snprintf(script, sizeof(script), "%s/script", dir);
    assert(sn > 0 && (size_t)sn < sizeof(script));
    FILE *f = fopen(script, "w");
    assert(f);
    fputs(body, f);
    fclose(f);
    assert(chmod(script, 0755) == 0);
    return script;
}

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static void test_destroy_lets_child_handle_hangup(void)
{
    char dir[PATH_MAX];
    int dn = snprintf(dir, sizeof(dir), "%s/wsap-hangup-XXXXXX",
                      temp_dir_root());
    assert(dn > 0 && (size_t)dn < sizeof(dir));
    char *script = write_script(dir,
        "#!/bin/sh\n"
        "trap 'sleep 0.2; echo saved > \"$(dirname \"$0\")/marker\"; exit 0' HUP\n"
        "echo ready\n"
        "while :; do sleep 1 & wait; done\n");
    char marker[PATH_MAX + 32];
    int mn = snprintf(marker, sizeof(marker), "%s/marker", dir);
    assert(mn > 0 && (size_t)mn < sizeof(marker));

    struct pty p = {0};
    assert(spawn(&p, script) == 0);
    unsigned char buf[64];
    assert(drain_child(&p, buf, 5) == 5 && !memcmp(buf, "ready", 5));

    uint64_t t0 = now_ms();
    pty_destroy(&p);
    assert(now_ms() - t0 < 100);

    bool saved = false;
    for (int i = 0; i < 300 && !saved; i++) {
        saved = access(marker, F_OK) == 0;
        if (!saved)
            usleep(10000);
    }
    unlink(marker);
    unlink(script);
    rmdir(dir);
    assert(saved);
}

#ifdef __linux__
static void test_child_inherits_only_stdio(void)
{
    struct pty p = {0};
    assert(spawn(&p, "cat /proc/self/fdinfo/3") == 0);
    unsigned char buf[1024];
    size_t n = drain_child(&p, buf, sizeof(buf) - 1);
    pty_destroy(&p);
    buf[n] = '\0';
    assert(strstr((char *)buf, "No such file") != NULL);
}
#endif

static void test_command_quoting(void)
{
    expect_env("printf [%s] \"a b\" 'c d' e\\ f \"\"", "[a b][c d][e f][]", NULL);
}

static void test_empty_and_fd_zero(void)
{
    for (int failed_spawn = 0; failed_spawn < 2; failed_spawn++) {
        pid_t child = fork();
        assert(child >= 0);
        if (child == 0) {
            struct pty p = {0};
            int fd = open("/dev/null", O_RDWR);
            assert(fd >= 0);
            assert(dup2(fd, STDIN_FILENO) == STDIN_FILENO);
            if (fd != STDIN_FILENO) close(fd);
            if (failed_spawn) {
                struct rlimit limit;
                assert(getrlimit(RLIMIT_NOFILE, &limit) == 0);
                limit.rlim_cur = 0;
                assert(setrlimit(RLIMIT_NOFILE, &limit) == 0);
                assert(spawn(&p, "true") < 0);
                pty_destroy(&p);
                assert(fcntl(STDIN_FILENO, F_GETFD) >= 0);
            } else {
                close(STDIN_FILENO);
                assert(spawn(&p, "true") == 0);
                assert(pty_master_fd(&p) == STDIN_FILENO);
                assert(isatty(pty_master_fd(&p)));
                pty_destroy(&p);
                assert(fcntl(STDIN_FILENO, F_GETFD) < 0 && errno == EBADF);
                fd = open("/dev/null", O_RDWR);
                assert(fd == STDIN_FILENO);
                pty_destroy(&p);
                assert(fcntl(fd, F_GETFD) >= 0);
                assert(spawn(&p, "true") == 0);
                pty_destroy(&p);
            }
            assert(pty_master_fd(&p) == -1 && pty_pipe_fd(&p) == -1);
            _exit(0);
        }
        int status;
        assert(waitpid(child, &status, 0) == child);
        assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
}

static void output_mode_child(void)
{
    assert(write(STDOUT_FILENO, "cooked\n", 7) == 7);
    struct termios tio;
    assert(tcgetattr(STDIN_FILENO, &tio) == 0);
    tio.c_lflag &= ~(ICANON | ECHO);
    tio.c_oflag &= ~OPOST;
    assert(tcsetattr(STDIN_FILENO, TCSANOW, &tio) == 0);
    assert(write(STDOUT_FILENO, "raw\n", 4) == 4);
    char ack;
    assert(read(STDIN_FILENO, &ack, 1) == 1);
}

static void test_output_mode_changes(const char *program)
{
    const char *value = getenv("WSAP_FAST_PIPE");
    char *saved = value ? strdup(value) : NULL;
    setenv("WSAP_FAST_PIPE", "0", 1);
    char cmd[4096];
    snprintf(cmd, sizeof(cmd), "\"%s\" --output-mode-child", program);
    struct pty p = {0};
    assert(spawn(&p, cmd) == 0);
    bool raw = false;
    for (int i = 0; i < 1000 && !raw; i++) {
        struct termios tio;
        assert(tcgetattr(pty_master_fd(&p), &tio) == 0);
        raw = !(tio.c_lflag & ICANON);
        if (!raw) usleep(1000);
    }
    assert(raw);
    const char expected[] = "cooked\r\nraw\n";
    unsigned char got[64];
    size_t n = drain_child(&p, got, sizeof(expected) - 1);
    assert(write(pty_master_fd(&p), "x", 1) == 1);
    int status;
    assert(waitpid(p.pid, &status, 0) == p.pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    p.pid = 0;
    pty_destroy(&p);
    if (saved) {
        setenv("WSAP_FAST_PIPE", saved, 1);
        free(saved);
    } else {
        unsetenv("WSAP_FAST_PIPE");
    }
    assert(n == sizeof(expected) - 1);
    assert(!memcmp(got, expected, n));
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--output-mode-child")) {
        output_mode_child();
        return 0;
    }
    int failures = 0;
    test_output_mode_changes(argv[0]);
    test_empty_and_fd_zero();
    test_child_output_is_byte_exact();
    test_spawn_locale_env();
    failures += test_spawn_term_env();
    failures += test_stale_home_terminfo();
    failures += test_shell_function_autoload();
    test_spec_env_overrides();
    test_window_pixels();
    test_master_fd_is_cloexec();
    test_priv_cmd_spelling_no_fast_pipe();
    test_command_quoting();
#ifdef __linux__
    test_child_inherits_only_stdio();
#endif
    test_destroy_lets_child_handle_hangup();
    if (failures) {
        fprintf(stderr, "FAIL: pty fast-pipe transport tests (%d failure%s)\n",
                failures, failures == 1 ? "" : "s");
        return 1;
    }
    puts("PASS: pty fast-pipe transport tests");
    return 0;
}
