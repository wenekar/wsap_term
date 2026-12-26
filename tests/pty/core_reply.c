/* Feeds input to a fresh terminal core and writes its replies to stdout.
 * In default mode, feeds all of stdin to one core. With --batch, reads
 * length-prefixed frames (4-byte little-endian length + bytes) from stdin
 * and writes length-prefixed reply frames to stdout, using a fresh core
 * per frame. */
#include <wsap_vtcore/wsap_vtcore.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct reply_buf {
    char *data;
    size_t len;
    size_t cap;
    int err;
};

static void write_reply(void *ud, const char *bytes, size_t len)
{
    (void)ud;
    if (len > 0 && fwrite(bytes, 1, len, stdout) != len)
        return;
}

static void collect_reply(void *ud, const char *bytes, size_t len)
{
    struct reply_buf *out = ud;
    if (!len || out->err)
        return;
    if (out->len + len > out->cap) {
        size_t next = out->cap ? out->cap * 2 : 256;
        while (next < out->len + len)
            next *= 2;
        char *grown = realloc(out->data, next);
        if (!grown) {
            out->err = 1;
            return;
        }
        out->data = grown;
        out->cap = next;
    }
    memcpy(out->data + out->len, bytes, len);
    out->len += len;
}

static int run_batch(void)
{
    unsigned char hdr[4];
    char *in = NULL;
    size_t in_cap = 0;
    struct reply_buf out = {0};

    while (fread(hdr, 1, 4, stdin) == 4) {
        uint32_t len = (uint32_t)hdr[0] | ((uint32_t)hdr[1] << 8) |
                       ((uint32_t)hdr[2] << 16) | ((uint32_t)hdr[3] << 24);
        if (len > in_cap) {
            char *grown = realloc(in, len);
            if (!grown) {
                free(in);
                free(out.data);
                return 1;
            }
            in = grown;
            in_cap = len;
        }
        if (len > 0 && fread(in, 1, len, stdin) != len) {
            free(in);
            free(out.data);
            return 1;
        }
        out.len = 0;
        out.err = 0;
        struct wsap_vtcore *t = wsap_vtcore_new(&(struct wsap_vtcore_options){
            .callbacks = { .reply = collect_reply, .ud = &out },
        });
        if (!t) {
            free(in);
            free(out.data);
            return 1;
        }
        if (len > 0)
            wsap_vtcore_feed(t, in, len, 0);
        wsap_vtcore_free(t);
        if (out.err) {
            free(in);
            free(out.data);
            return 1;
        }
        uint32_t rlen = (uint32_t)out.len;
        unsigned char rhdr[4] = {
            (unsigned char)(rlen & 0xffu),
            (unsigned char)((rlen >> 8) & 0xffu),
            (unsigned char)((rlen >> 16) & 0xffu),
            (unsigned char)((rlen >> 24) & 0xffu),
        };
        if (fwrite(rhdr, 1, 4, stdout) != 4 ||
            (rlen > 0 && fwrite(out.data, 1, rlen, stdout) != rlen) ||
            fflush(stdout) != 0) {
            free(in);
            free(out.data);
            return 1;
        }
    }
    free(in);
    free(out.data);
    return ferror(stdin) ? 1 : 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--batch") == 0)
        return run_batch();

    struct wsap_vtcore *t = wsap_vtcore_new(&(struct wsap_vtcore_options){
        .callbacks = { .reply = write_reply },
    });
    if (!t)
        return 1;
    char buf[4096];
    for (size_t n; (n = fread(buf, 1, sizeof(buf), stdin)) > 0;)
        wsap_vtcore_feed(t, buf, n, 0);
    wsap_vtcore_free(t);
    return 0;
}
