#define _GNU_SOURCE
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif

#include "pty/internal.h"
#include "pty/shell.h"
#include "pty/sync.h"
#include <wui_tk/platform.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define WSAP_TERMINFO_NAME "xterm-wsap-256color"
#define WSAP_TERM_FALLBACK "xterm-256color"
#define DEFAULT_PATH "/bin:/usr/bin"

extern char **environ;

static bool terminfo_dir_has(const char *dir, const char *name)
{
    char path[4096 + 64];
    int w = snprintf(path, sizeof(path), "%s/%c/%s", dir, name[0], name);
    if (w > 0 && (size_t)w < sizeof(path) && access(path, R_OK) == 0)
        return true;
    /* tic uses a two-digit hex subdirectory on case-insensitive file systems. */
    w = snprintf(path, sizeof(path), "%s/%02x/%s", dir,
                 (unsigned char)name[0], name);
    return w > 0 && (size_t)w < sizeof(path) && access(path, R_OK) == 0;
}

static bool shipped_terminfo_dir(char *out, size_t n)
{
    char bundle[4096];
    if (wui_tk_platform_resource_dir(bundle, sizeof(bundle)) != 0)
        bundle[0] = '\0';
    const char *const dirs[][2] = {
#ifdef WSAP_DEV_TERMINFO_DIR
        { WSAP_DEV_TERMINFO_DIR, "" },
#endif
        { bundle, "/terminfo" },
#ifdef WSAP_DATADIR
        { WSAP_DATADIR, "/wsap_term/terminfo" },
#endif
    };
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        if (!dirs[i][0][0])
            continue;
        int w = snprintf(out, n, "%s%s", dirs[i][0], dirs[i][1]);
        if (w > 0 && (size_t)w < n && terminfo_dir_has(out, WSAP_TERMINFO_NAME))
            return true;
    }
    return false;
}

static void set_terminal_env(struct pty_env *env, const char *preferred_locale)
{
    char terminfo[4096];
    if (shipped_terminfo_dir(terminfo, sizeof(terminfo))) {
        /* ncurses searches TERMINFO before ~/.terminfo and system directories,
         * so a stale user copy cannot shadow the shipped entry while other
         * terminal descriptions remain reachable in the default search path. */
        pty_env_set(env, "TERMINFO", terminfo);
        pty_env_set(env, "TERM", WSAP_TERMINFO_NAME);
    } else {
        pty_env_set(env, "TERM", WSAP_TERM_FALLBACK);
    }
    pty_env_set(env, "COLORTERM", "truecolor");
    pty_env_set(env, "TERM_PROGRAM", "wsap_term");
    pty_env_unset(env, "TERM_PROGRAM_VERSION");

    if (preferred_locale && preferred_locale[0] &&
        strcmp(preferred_locale, "auto") != 0) {
        pty_env_set(env, "LANG", preferred_locale);
        return;
    }

    if (pty_env_get(env, "LANG") || pty_env_get(env, "LC_ALL") ||
        pty_env_get(env, "LC_CTYPE"))
        return;
    char locale[128];
    wui_tk_platform_locale_default(locale, sizeof(locale));
    pty_env_set(env, "LANG", locale);
}

static void set_preload_env(struct pty_env *env)
{
    char exe_dir[4096] = { 0 };
    if (wui_tk_platform_exe_path(exe_dir, sizeof(exe_dir)) != 0)
        return;
    char *last_slash = strrchr(exe_dir, '/');
    if (!last_slash)
        return;
    *last_slash = '\0';

    char preload_path[5000];
    snprintf(preload_path, sizeof(preload_path), "%s/%s", exe_dir,
             PTY_PRELOAD_LIB);
    if (access(preload_path, R_OK) != 0)
        return;

    const char *existing = pty_env_get(env, PTY_PRELOAD_ENV);
    if (existing && existing[0]) {
        char combined[10240];
        snprintf(combined, sizeof(combined), "%s:%s", preload_path, existing);
        pty_env_set(env, PTY_PRELOAD_ENV, combined);
    } else {
        pty_env_set(env, PTY_PRELOAD_ENV, preload_path);
    }
}

static void set_transport_env(struct pty_env *env, int slave_fd, int pipe_wr,
                              const char *sync_name)
{
    pty_env_unset(env, "WSAP_PTY_PATH");
    pty_env_unset(env, PTY_SYNC_ENV);
    if (pipe_wr < 0) {
        pty_env_unset(env, "WSAP_FAST_PIPE");
        pty_env_unset(env, "WSAP_PIPE_ID");
        return;
    }

    if (sync_name)
        pty_env_set(env, PTY_SYNC_ENV, sync_name);
    char slave_path[256];
    if (ttyname_r(slave_fd, slave_path, sizeof(slave_path)) == 0)
        pty_env_set(env, "WSAP_PTY_PATH", slave_path);
    pty_env_unset(env, "WSAP_NO_PRELOAD");
#ifndef __APPLE__
    pty_env_set(env, "fish_use_posix_spawn", "0");
#endif
    pty_env_set(env, "WSAP_FAST_PIPE", "1");

    struct stat pipe_st;
    if (fstat(pipe_wr, &pipe_st) == 0) {
        char id_buf[64];
        snprintf(id_buf, sizeof(id_buf), "%llu:%llu",
                 (unsigned long long)pipe_st.st_dev,
                 (unsigned long long)pipe_st.st_ino);
        pty_env_set(env, "WSAP_PIPE_ID", id_buf);
    }
    set_preload_env(env);
}

static char **split_cmdline(const char *cmd, char **buf_out)
{
    size_t len = strlen(cmd);
    char *buf = malloc(len + 1);
    char **argv = malloc((len / 2 + 2) * sizeof(*argv));
    if (!buf || !argv) {
        free(buf);
        free(argv);
        return NULL;
    }
    size_t argc = 0;
    char *out = buf;
    for (const char *p = cmd;;) {
        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p)
            break;
        argv[argc++] = out;
        for (char quote = 0; *p; p++) {
            char c = *p;
            if (quote == '\'') {
                if (c == '\'')
                    quote = 0;
                else
                    *out++ = c;
            } else if (quote == '"') {
                if (c == '"')
                    quote = 0;
                else if (c == '\\' && p[1] && strchr("\"\\$`", p[1]))
                    *out++ = *++p;
                else
                    *out++ = c;
            } else if (c == ' ' || c == '\t') {
                break;
            } else if (c == '\'' || c == '"') {
                quote = c;
            } else if (c == '\\' && p[1]) {
                *out++ = *++p;
            } else {
                *out++ = c;
            }
        }
        *out++ = '\0';
    }
    argv[argc] = NULL;
    *buf_out = buf;
    return argv;
}

static char *resolve_path(const char *file, const char *path_env)
{
    if (strchr(file, '/'))
        return strdup(file);
    const char *p = path_env ? path_env : DEFAULT_PATH;
    size_t flen = strlen(file);
    for (;;) {
        const char *colon = strchr(p, ':');
        size_t dlen = colon ? (size_t)(colon - p) : strlen(p);
        char *cand = malloc(dlen + flen + 3);
        if (!cand)
            return NULL;
        if (dlen)
            memcpy(cand, p, dlen);
        else
            cand[dlen++] = '.';
        cand[dlen] = '/';
        memcpy(cand + dlen + 1, file, flen + 1);
        struct stat st;
        if (access(cand, X_OK) == 0 && stat(cand, &st) == 0 &&
            S_ISREG(st.st_mode))
            return cand;
        free(cand);
        if (!colon)
            return strdup(file);
        p = colon + 1;
    }
}

int pty_plan_init(struct pty_plan *plan, const struct pty_spec *spec)
{
    *plan = (struct pty_plan){0};
    const char *launch = spec->command && spec->command[0]
                         ? spec->command : pty_default_shell();
    plan->argv = split_cmdline(launch, &plan->argbuf);
    if (!plan->argv)
        return -1;
    if (!plan->argv[0]) {
        plan->argv[0] = (char *)"/bin/sh";
        plan->argv[1] = NULL;
    }
    if (spec->cwd && spec->cwd[0] && !(plan->cwd = strdup(spec->cwd)))
        return -1;
    char cur[4096];
    const char *home = wui_tk_proc_home_dir();
    if (getcwd(cur, sizeof(cur)) && !strcmp(cur, "/") && home && home[0] &&
        !(plan->cwd_fallback = strdup(home)))
        return -1;
    return 0;
}

static bool shipped_shell_dir(char *out, size_t n, const char *probe,
                              bool *from_bundle)
{
    char bundle[4096];
    if (wui_tk_platform_resource_dir(bundle, sizeof(bundle)) != 0)
        bundle[0] = '\0';
    const struct {
        const char *base;
        const char *suffix;
        bool is_bundle;
    } dirs[] = {
#ifdef WSAP_DEV_SHELL_DIR
        { WSAP_DEV_SHELL_DIR, "", false },
#endif
        { bundle, "/shell", true },
#ifdef WSAP_DATADIR
        { WSAP_DATADIR, "/wsap_term/shell", false },
#endif
    };
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        if (!dirs[i].base[0])
            continue;
        int w = snprintf(out, n, "%s%s", dirs[i].base, dirs[i].suffix);
        if (w <= 0 || (size_t)w >= n)
            continue;
        /* Probe a shipped file rather than directory execute permission,
         * because an empty install directory can exist without scripts. */
        char file[4096 + 64];
        int fw = snprintf(file, sizeof(file), "%s/%s", out, probe);
        if (fw > 0 && (size_t)fw < sizeof(file) && access(file, R_OK) == 0) {
            *from_bundle = dirs[i].is_bundle;
            return true;
        }
    }
    return false;
}

static bool path_contains(const char *path, const char *dir)
{
    size_t dlen = strlen(dir);
    for (const char *p = path; p && *p;) {
        const char *colon = strchr(p, ':');
        size_t len = colon ? (size_t)(colon - p) : strlen(p);
        if (len == dlen && !memcmp(p, dir, dlen))
            return true;
        if (!colon)
            break;
        p = colon + 1;
    }
    return false;
}

static void append_path_dir(struct pty_env *env, const char *dir)
{
    const char *existing = pty_env_get(env, "PATH");
    if (existing && path_contains(existing, dir))
        return;
    const char *base = (existing && existing[0]) ? existing : DEFAULT_PATH;
    size_t blen = strlen(base), dlen = strlen(dir);
    char *combined = malloc(blen + 1 + dlen + 1);
    if (!combined) {
        env->failed = true;
        return;
    }
    memcpy(combined, base, blen);
    combined[blen] = ':';
    memcpy(combined + blen + 1, dir, dlen + 1);
    pty_env_set(env, "PATH", combined);
    free(combined);
}

static void load_shell_functions(struct pty_plan *plan)
{
    /* Commands with arguments stay unchanged because their flags can conflict
     * with injected startup options. */
    if (plan->argv[1])
        return;
    const char *slash = strrchr(plan->argv[0], '/');
    const char *name = slash ? slash + 1 : plan->argv[0];
    bool is_bash = !strcmp(name, "bash");
    bool is_zsh = !strcmp(name, "zsh");
    bool is_fish = !strcmp(name, "fish");
    if (!is_bash && !is_zsh && !is_fish)
        return;

    const char *probe = is_bash ? "bashrc"
                        : is_zsh ? "zsh/.zshenv" : "wsap-ssh.fish";
    char dir[4096];
    bool from_bundle = false;
    if (!shipped_shell_dir(dir, sizeof(dir), probe, &from_bundle))
        return;

    /* The macOS app bundle keeps wsap-ssh inside Resources/shell, which is not
     * on the default system PATH. */
    if (from_bundle)
        append_path_dir(&plan->env, dir);

    if (is_zsh) {
        char zdot[4096 + 8];
        int w = snprintf(zdot, sizeof(zdot), "%s/zsh", dir);
        if (w <= 0 || (size_t)w >= sizeof(zdot))
            return;
        const char *user_dir = pty_env_get(&plan->env, "ZDOTDIR");
        if (user_dir)
            pty_env_set(&plan->env, "WSAP_ZDOTDIR", user_dir);
        else
            pty_env_unset(&plan->env, "WSAP_ZDOTDIR");
        pty_env_set(&plan->env, "ZDOTDIR", zdot);
        return;
    }

    size_t a0_len = strlen(plan->argv[0]) + 1;
    size_t dlen = strlen(dir);
    size_t arg2_len = 0;
    if (is_bash) {
        arg2_len = dlen + sizeof("/bashrc");
    } else {
        static const char prefix[] = "functions -q ssh || source '";
        static const char suffix[] = "/wsap-ssh.fish'";
        size_t extra = 0;
        for (const char *p = dir; *p; p++)
            if (*p == '\'' || *p == '\\')
                extra++;
        arg2_len = (sizeof(prefix) - 1) + dlen + extra + sizeof(suffix);
    }

    char *argbuf = malloc(a0_len + arg2_len);
    char **argv = malloc(4 * sizeof(*argv));
    if (!argbuf || !argv) {
        free(argbuf);
        free(argv);
        plan->env.failed = true;
        return;
    }
    memcpy(argbuf, plan->argv[0], a0_len);
    char *dst = argbuf + a0_len;
    if (is_bash) {
        memcpy(dst, dir, dlen);
        memcpy(dst + dlen, "/bashrc", sizeof("/bashrc"));
    } else {
        static const char prefix[] = "functions -q ssh || source '";
        static const char suffix[] = "/wsap-ssh.fish'";
        memcpy(dst, prefix, sizeof(prefix) - 1);
        dst += sizeof(prefix) - 1;
        for (const char *p = dir; *p; p++) {
            if (*p == '\'' || *p == '\\')
                *dst++ = '\\';
            *dst++ = *p;
        }
        memcpy(dst, suffix, sizeof(suffix));
    }
    argv[0] = argbuf;
    argv[1] = is_bash ? (char *)"--rcfile" : (char *)"-C";
    argv[2] = argbuf + a0_len;
    argv[3] = NULL;
    free(plan->argbuf);
    free(plan->argv);
    plan->argbuf = argbuf;
    plan->argv = argv;
}

int pty_plan_env(struct pty_plan *plan, const struct pty_spec *spec,
                 int slave_fd, int pipe_wr, const char *sync_name)
{
    struct pty_env *env = &plan->env;
    pty_env_init(env, environ);
    set_terminal_env(env, spec ? spec->locale : NULL);
    set_transport_env(env, slave_fd, pipe_wr, sync_name);
    for (size_t i = 0; spec && spec->env && spec->env[i]; i++)
        pty_env_put(env, spec->env[i]);
    load_shell_functions(plan);
    if (env->failed)
        return -1;

    plan->path = resolve_path(plan->argv[0], pty_env_get(env, "PATH"));
    size_t argc = 0;
    while (plan->argv[argc])
        argc++;
    plan->sh_argv = malloc((argc + 2) * sizeof(*plan->sh_argv));
    if (!plan->path || !plan->sh_argv)
        return -1;
    plan->sh_argv[0] = (char *)"sh";
    plan->sh_argv[1] = plan->path;
    for (size_t i = 1; i <= argc; i++)
        plan->sh_argv[i + 1] = plan->argv[i];
    return 0;
}

void pty_plan_free(struct pty_plan *plan)
{
    pty_env_free(&plan->env);
    free(plan->argv);
    free(plan->argbuf);
    free(plan->path);
    free(plan->sh_argv);
    free(plan->cwd);
    free(plan->cwd_fallback);
    *plan = (struct pty_plan){0};
}
