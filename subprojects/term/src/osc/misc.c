#include "osc.h"
#include "../internal.h"
#include "unicode/utf8.h"
#if !defined(_WIN32)
#include <sys/utsname.h>
#endif
#include <stdlib.h>
#include <string.h>

#define CWD_BYTES_MAX 4096
#define POINTER_SHAPE_BYTES_MAX 64
#define TITLE_BYTES_MAX 1024

static unsigned char ascii_lower(unsigned char c)
{
    return (unsigned)(c - 'A') < 26u ? (unsigned char)(c | 0x20u) : c;
}

static bool ascii_eq_ci(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (ascii_lower((unsigned char)a[i]) != ascii_lower((unsigned char)b[i]))
            return false;
    }
    return true;
}

static bool local_hostname(char *buf, size_t cap)
{
    if (!cap)
        return false;
#if defined(_WIN32)
    DWORD len = (DWORD)cap;
    if (!GetComputerNameExA(ComputerNameDnsHostname, buf, &len) || len == 0)
        return false;
    buf[len] = '\0';
    return true;
#else
    /* uname() is available under strict ISO C11 without POSIX feature macros
     * and matches gethostname() on Linux and macOS without DNS lookups. */
    struct utsname u;
    if (uname(&u) != 0 || !u.nodename[0])
        return false;
    size_t n = strlen(u.nodename);
    if (n >= cap)
        n = cap - 1;
    memcpy(buf, u.nodename, n);
    buf[n] = '\0';
    return true;
#endif
}

static bool cwd_host_is_local(const char *host, size_t host_len)
{
    if (host_len == 0)
        return true;
    if (host_len == 9 && ascii_eq_ci(host, "localhost", 9))
        return true;
    char local[256];
    if (!local_hostname(local, sizeof(local)))
        return false;
    size_t local_len = strlen(local);
    if (host_len == local_len && ascii_eq_ci(host, local, host_len))
        return true;
    const char *hdot = memchr(host, '.', host_len);
    const char *ldot = memchr(local, '.', local_len);
    /* Accept a short hostname against an FQDN when exactly one contains a dot
     * and their first DNS labels match. */
    if ((hdot != NULL) == (ldot != NULL))
        return false;
    size_t hlabel = hdot ? (size_t)(hdot - host) : host_len;
    size_t llabel = ldot ? (size_t)(ldot - local) : local_len;
    return hlabel > 0 && hlabel == llabel && ascii_eq_ci(host, local, hlabel);
}

void wsap_vtcore_cwd_set(struct wsap_vtcore *t, const char *path, size_t len)
{
    if (!len || len > CWD_BYTES_MAX || path[0] != '/')
        return;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)path[i];
        if (c < 0x20u || c == 0x7fu)
            return;
    }
    char *cwd = malloc(len + 1);
    if (!cwd)
        return;
    memcpy(cwd, path, len);
    cwd[len] = '\0';
    free(t->cwd);
    t->cwd = cwd;
}

static void osc7_cwd(struct wsap_vtcore *t, const char *uri)
{
    if (!*uri) {
        free(t->cwd);
        t->cwd = NULL;
        return;
    }
    if (!wsap_vtcore_has_prefix_ci(uri, "file://"))
        return;
    const char *host = uri + 7;
    const char *slash = strchr(host, '/');
    if (!slash)
        return;
    if (!cwd_host_is_local(host, (size_t)(slash - host)))
        return;
    char buf[CWD_BYTES_MAX];
    size_t len = 0;
    const char *path = slash;
    while (*path) {
        unsigned char ch;
        int hi, lo;
        if (*path == '%' && (hi = wsap_vtcore_hex_nib(path[1])) >= 0 &&
            (lo = wsap_vtcore_hex_nib(path[2])) >= 0) {
            ch = (unsigned char)(hi * 16 + lo);
            path += 3;
        } else {
            ch = (unsigned char)*path++;
        }
        if (len >= sizeof(buf))
            return;
        buf[len++] = (char)ch;
    }
    wsap_vtcore_cwd_set(t, buf, len);
}

static void osc777_notify(struct wsap_vtcore *t, const char *params)
{
    if (strncmp(params, "notify;", 7))
        return;
    const char *title = params + 7;
    const char *sep = strchr(title, ';');
    if (!sep)
        return;
    char *wsep = (char *)sep;
    *wsep = '\0';
    t->cb.notify(t->cb.ud, title, sep + 1);
    *wsep = ';';
}

static bool title_drop_cp(uint32_t cp)
{
    return cp < 0x20u || cp == 0x7fu ||
           (cp >= 0x80u && cp <= 0x9fu) ||
           (cp >= 0x202au && cp <= 0x202eu) ||
           (cp >= 0x2066u && cp <= 0x2069u);
}

static size_t title_sanitize(char *dst, size_t cap, const char *src)
{
    size_t len = strlen(src);
    size_t off = 0, out = 0;
    while (off < len) {
        uint32_t cp;
        int n = wsap_vtcore_utf8_decode_one(src + off, len - off, &cp);
        if (n <= 0) {
            off++;
            continue;
        }
        if (title_drop_cp(cp)) {
            off += (size_t)n;
            continue;
        }
        if (out + (size_t)n > cap)
            break;
        memcpy(dst + out, src + off, (size_t)n);
        out += (size_t)n;
        off += (size_t)n;
    }
    dst[out] = '\0';
    return out;
}

void wsap_vtcore_title_set(struct wsap_vtcore *t, const char *title)
{
    if (!t->cb.title)
        return;
    char clean[TITLE_BYTES_MAX + 1];
    size_t n = title_sanitize(clean, TITLE_BYTES_MAX, title);
    /* On allocation failure, the core keeps no title, so a later push saves an
     * empty title. */
    free(t->title);
    t->title = malloc(n + 1);
    if (t->title)
        memcpy(t->title, clean, n + 1);
    t->cb.title(t->cb.ud, t->title ? t->title : clean);
}

void wsap_vtcore_title_push(struct wsap_vtcore *t)
{
    if (!t->cb.title)
        return;
    if (t->title_depth == TITLE_STACK_SIZE) {
        free(t->title_stack[0]);
        memmove(t->title_stack, t->title_stack + 1,
                (TITLE_STACK_SIZE - 1) * sizeof(t->title_stack[0]));
        t->title_depth--;
    }
    /* A null entry is an empty title. The depth stays in step on failure. */
    t->title_stack[t->title_depth++] = t->title ? wsap_vtcore_strdup(t->title) : NULL;
}

void wsap_vtcore_title_pop(struct wsap_vtcore *t)
{
    if (!t->title_depth)
        return;
    free(t->title);
    t->title = t->title_stack[--t->title_depth];
    t->title_stack[t->title_depth] = NULL;
    t->cb.title(t->cb.ud, t->title ? t->title : "");
}

void wsap_vtcore_title_stack_clear(struct wsap_vtcore *t)
{
    while (t->title_depth) {
        t->title_depth--;
        free(t->title_stack[t->title_depth]);
        t->title_stack[t->title_depth] = NULL;
    }
}

static bool osc9_is_conemu_command(const char *s)
{
    const char *p = s;
    while (*p >= '0' && *p <= '9')
        p++;
    return p > s && *p == ';';
}

void wsap_vtcore_osc_misc_dispatch(struct wsap_vtcore *t, long code, const char *params)
{
    if (!params)
        return;
    switch (code) {
    case 7:
        osc7_cwd(t, params);
        break;
    case 9:
        if (!wsap_vtcore_osc9_conemu(t, params) && t->cb.notify &&
            *params && !osc9_is_conemu_command(params))
            t->cb.notify(t->cb.ud, t->name, params);
        break;
    case 22: {
        size_t n = strlen(params);
        free(t->pointer_shape);
        t->pointer_shape = (n >= 1 && n <= POINTER_SHAPE_BYTES_MAX) ? wsap_vtcore_strdup(params) : NULL;
        break;
    }
    case 777:
        if (t->cb.notify)
            osc777_notify(t, params);
        break;
    case 1337:
        wsap_vtcore_osc1337(t, params);
        break;
    default:
        break;
    }
}
