#ifndef WSAP_TEST_UTIL_H
#define WSAP_TEST_UTIL_H

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Resolves the scratch directory root to an absolute path without a trailing
 * slash (except "/"): uses TMPDIR when set and non-empty, and falls back to
 * the current working directory. XDG directory lookups ignore relative paths,
 * and tests that call chdir() require absolute cleanup paths. */
static inline void test_temp_dir_root_buf(char *out, size_t cap)
{
    const char *dir = getenv("TMPDIR");
    if (dir && dir[0]) {
        if (dir[0] == '/') {
            int n = snprintf(out, cap, "%s", dir);
            assert(n > 0 && (size_t)n < cap);
        } else {
            char resolved[PATH_MAX];
            assert(realpath(dir, resolved) != NULL);
            int n = snprintf(out, cap, "%s", resolved);
            assert(n > 0 && (size_t)n < cap);
        }
    } else {
        assert(getcwd(out, cap) != NULL);
    }
    size_t len = strlen(out);
    while (len > 1 && out[len - 1] == '/')
        out[--len] = '\0';
}

static inline const char *test_temp_dir_root(void)
{
    static char buf[PATH_MAX];
    test_temp_dir_root_buf(buf, sizeof(buf));
    return buf;
}

static inline void test_make_temp_dir(char *out, size_t cap, const char *prefix)
{
    char root[PATH_MAX];
    test_temp_dir_root_buf(root, sizeof(root));
    const char *sep = (root[0] == '/' && root[1] == '\0') ? "" : "/";
    int n = snprintf(out, cap, "%s%s%s-XXXXXX", root, sep, prefix);
    assert(n > 0 && (size_t)n < cap);
    assert(mkdtemp(out) != NULL);
}

static inline void test_write_file(const char *path, const char *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    assert(f != NULL);
    assert(len == 0 || fwrite(data, 1, len, f) == len);
    assert(fclose(f) == 0);
}

static inline void test_write_text_file(const char *path, const char *content)
{
    test_write_file(path, content, strlen(content));
}

static inline void test_write_temp_file(char *out, size_t cap, const char *prefix,
                                        const char *data, size_t len)
{
    char root[PATH_MAX];
    test_temp_dir_root_buf(root, sizeof(root));
    const char *sep = (root[0] == '/' && root[1] == '\0') ? "" : "/";
    int n = snprintf(out, cap, "%s%s%s-XXXXXX", root, sep, prefix);
    assert(n > 0 && (size_t)n < cap);
    int fd = mkstemp(out);
    assert(fd >= 0);
    for (size_t off = 0; off < len;) {
        ssize_t w = write(fd, data + off, len - off);
        if (w < 0 && errno == EINTR)
            continue;
        assert(w > 0);
        off += (size_t)w;
    }
    assert(close(fd) == 0);
}

static inline void test_remove_tree(const char *path)
{
    struct stat st;
    if (lstat(path, &st) != 0)
        return;
    if (!S_ISDIR(st.st_mode)) {
        unlink(path);
        return;
    }
    DIR *d = opendir(path);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
                continue;
            char child[PATH_MAX];
            int n = snprintf(child, sizeof(child), "%s/%s", path, e->d_name);
            assert(n > 0 && (size_t)n < sizeof(child));
            test_remove_tree(child);
        }
        closedir(d);
    }
    rmdir(path);
}

static inline char *test_env_dup(const char *name)
{
    const char *val = getenv(name);
    return val ? strdup(val) : NULL;
}

static inline void test_env_restore(const char *name, char *saved)
{
    if (saved) {
        assert(setenv(name, saved, 1) == 0);
        free(saved);
    } else {
        unsetenv(name);
    }
}

static inline char *test_encode_b64(const unsigned char *in, size_t len,
                                    size_t *out_len)
{
    static const char lut[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char *out = malloc(((len + 2) / 3) * 4 + 1);
    assert(out != NULL);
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
    if (out_len)
        *out_len = (size_t)(p - out);
    return out;
}

#endif
