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

static inline const char *test_temp_dir_root(void)
{
    const char *dir = getenv("TMPDIR");
    return dir && dir[0] ? dir : ".";
}

static inline void test_make_temp_dir(char *out, size_t cap, const char *prefix)
{
    int n = snprintf(out, cap, "%s/%s-XXXXXX", test_temp_dir_root(), prefix);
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
    int n = snprintf(out, cap, "%s/%s-XXXXXX", test_temp_dir_root(), prefix);
    assert(n > 0 && (size_t)n < cap);
    int fd = mkstemp(out);
    assert(fd >= 0);
    for (size_t off = 0; off < len;) {
        ssize_t w = write(fd, data + off, len - off);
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
