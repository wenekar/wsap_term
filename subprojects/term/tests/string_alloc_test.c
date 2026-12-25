#include "wsap_vtcore/wsap_vtcore.h"

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { TRACK_CAP = 16384 };

struct track_slot {
    void *ptr;
    size_t size;
};

static struct track_slot track_table[TRACK_CAP];
static void *const TOMBSTONE = (void *)(uintptr_t)1;

/* The linker renames each allocator call to a wrapper in this file.
 * Marking live_bytes volatile prevents LTO from caching stale values. */
static volatile size_t live_bytes;

static size_t ptr_hash(void *p)
{
    uintptr_t v = (uintptr_t)p;
    v ^= v >> 16;
    v *= (uintptr_t)0x9e3779b9u;
    v ^= v >> 16;
    return (size_t)v & (TRACK_CAP - 1);
}

static void track_insert(void *p, size_t size)
{
    if (!p)
        return;
    size_t idx = ptr_hash(p);
    size_t first_tomb = TRACK_CAP;
    for (size_t step = 0; step < TRACK_CAP; step++) {
        void *cur = track_table[idx].ptr;
        if (cur == NULL) {
            size_t dst = first_tomb < TRACK_CAP ? first_tomb : idx;
            track_table[dst].ptr = p;
            track_table[dst].size = size;
            live_bytes += size;
            return;
        }
        if (cur == TOMBSTONE && first_tomb == TRACK_CAP)
            first_tomb = idx;
        else if (cur == p) {
            live_bytes = live_bytes - track_table[idx].size + size;
            track_table[idx].size = size;
            return;
        }
        idx = (idx + 1) & (TRACK_CAP - 1);
    }
    assert(!"allocation tracking table full");
}

static void track_remove(void *p)
{
    if (!p)
        return;
    size_t idx = ptr_hash(p);
    for (size_t step = 0; step < TRACK_CAP; step++) {
        void *cur = track_table[idx].ptr;
        if (cur == NULL)
            return;
        if (cur == p) {
            live_bytes -= track_table[idx].size;
            track_table[idx].ptr = TOMBSTONE;
            track_table[idx].size = 0;
            return;
        }
        idx = (idx + 1) & (TRACK_CAP - 1);
    }
}

void *__real_malloc(size_t size);
void *__wrap_malloc(size_t size)
{
    void *p = __real_malloc(size);
    track_insert(p, size);
    return p;
}

void *__real_calloc(size_t n, size_t size);
void *__wrap_calloc(size_t n, size_t size)
{
    void *p = __real_calloc(n, size);
    if (p)
        track_insert(p, n * size);
    return p;
}

void *__real_realloc(void *p, size_t size);
void *__wrap_realloc(void *p, size_t size)
{
    void *q = __real_realloc(p, size);
    if (q) {
        track_remove(p);
        track_insert(q, size);
    } else if (size == 0) {
        track_remove(p);
    }
    return q;
}

void __real_free(void *p);
void __wrap_free(void *p)
{
    track_remove(p);
    __real_free(p);
}

enum { BIG_PAYLOAD = 1024 * 1024, MED_PAYLOAD = 256 * 1024 };
static char payload[BIG_PAYLOAD + 32];

static void check_string_release(const char *label, const char *prefix,
                                 size_t body_len, const char *terminator)
{
    struct wsap_vtcore *t = wsap_vtcore_new(&(struct wsap_vtcore_options){
        .size = { .x = 80, .y = 24 },
        .scrollback = 100,
    });
    assert(t);

    size_t prefix_len = strlen(prefix);
    size_t term_len = strlen(terminator);
    assert(prefix_len + body_len + term_len <= sizeof(payload));
    memcpy(payload, prefix, prefix_len);
    memset(payload + prefix_len, 'A', body_len);
    memcpy(payload + prefix_len + body_len, terminator, term_len);

    size_t baseline = live_bytes;
    assert(wsap_vtcore_feed(t, payload, prefix_len + body_len + term_len, 0));
    size_t after = live_bytes;
    wsap_vtcore_free(t);

    if (after > baseline) {
        fprintf(stderr, "%s: retained %zu heap bytes above baseline %zu\n",
                label, after - baseline, baseline);
        assert(after <= baseline);
    }
}

int main(void)
{
    check_string_release("1 MiB OSC + CAN", "\033]9999;", BIG_PAYLOAD, "\x18");
    check_string_release("1 MiB OSC + ST", "\033]9999;", BIG_PAYLOAD, "\033\\");
    check_string_release("256 KiB OSC + ST", "\033]9999;", MED_PAYLOAD, "\033\\");
    check_string_release("1 MiB DCS + CAN", "\033P?~", BIG_PAYLOAD, "\x18");
    check_string_release("1 MiB DCS + ST", "\033P?~", BIG_PAYLOAD, "\033\\");
    check_string_release("256 KiB DCS + ST", "\033P?~", MED_PAYLOAD, "\033\\");
    return 0;
}
