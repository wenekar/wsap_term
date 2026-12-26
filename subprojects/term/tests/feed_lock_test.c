#define _POSIX_C_SOURCE 200809L

#include "wsap_vtcore/wsap_vtcore.h"

#include <assert.h>
#if defined(__GLIBC__) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
#if defined(__has_feature)
#if !__has_feature(address_sanitizer) && !__has_feature(thread_sanitizer) && \
    !__has_feature(memory_sanitizer)
#define TEST_USE_MALLOPT 1
#endif
#else
#define TEST_USE_MALLOPT 1
#endif
#endif
#ifdef TEST_USE_MALLOPT
#include <malloc.h>
#endif
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { SIXEL_COUNT = 200 };

struct feed_state {
    struct wsap_vtcore *term;
    const char *input;
    size_t input_len;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    bool started;
    _Atomic int images_seen;
    _Atomic bool feed_done;
    _Atomic bool lock_acquired;
};

static enum wsap_vtcore_graphics_result receive_sixel(
    void *ud, const struct wsap_vtcore_graphics *cmd,
    struct wsap_vtcore_graphics_reply *reply)
{
    (void)cmd;
    (void)reply;
    struct feed_state *st = ud;
    if (atomic_load_explicit(&st->images_seen, memory_order_relaxed) == 0) {
        pthread_mutex_lock(&st->mu);
        st->started = true;
        pthread_cond_signal(&st->cv);
        pthread_mutex_unlock(&st->mu);
    }
    /* Pause only until the main thread completes its lock probe so passing runs
     * do not sleep through the remaining commands. */
    if (!atomic_load_explicit(&st->lock_acquired, memory_order_acquire)) {
        struct timespec delay = { .tv_sec = 0, .tv_nsec = 1000000 };
        nanosleep(&delay, NULL);
    }
    atomic_fetch_add_explicit(&st->images_seen, 1, memory_order_release);
    return WSAP_VTCORE_GRAPHICS_OK;
}

static void *feed_worker(void *arg)
{
    struct feed_state *st = arg;
    assert(wsap_vtcore_feed(st->term, st->input, st->input_len, 0));
    atomic_store_explicit(&st->feed_done, true, memory_order_release);
    return NULL;
}

int main(void)
{
#ifdef TEST_USE_MALLOPT
    /* Keep the 260x260 sixel pixel buffer (~270 KiB) in the glibc heap so the
     * 199 follow-up images do not thrash mmap/munmap under parallel test runs. */
    mallopt(M_MMAP_THRESHOLD, 1024 * 1024);
#endif
    /* Image 0 declares a 2896x2896 raster (~32 MiB) and the remaining images
     * declare 260x260 (67,600 pixels > 64 KiB FEED_COST_MAX), so all 200 short
     * sequences fit in <4 KiB and every image triggers a lock yield. */
    static const char first_sixel[] = "\033Pq\"1;1;2896;2896\033\\";
    static const char next_sixel[] = "\033Pq\"1;1;260;260\033\\";
    size_t first_len = sizeof(first_sixel) - 1;
    size_t next_len = sizeof(next_sixel) - 1;
    size_t total_len = first_len + next_len * (SIXEL_COUNT - 1);
    char *input = malloc(total_len);
    assert(input);
    memcpy(input, first_sixel, first_len);
    for (int i = 1; i < SIXEL_COUNT; i++)
        memcpy(input + first_len + (size_t)(i - 1) * next_len, next_sixel, next_len);

    struct wsap_vtcore *term = wsap_vtcore_new(&(struct wsap_vtcore_options){
        .size = { .x = 100, .y = 28 },
        .scrollback = 1000,
    });
    assert(term);

    struct feed_state st = {
        .term = term,
        .input = input,
        .input_len = total_len,
    };
    assert(pthread_mutex_init(&st.mu, NULL) == 0);
    assert(pthread_cond_init(&st.cv, NULL) == 0);
    atomic_init(&st.images_seen, 0);
    atomic_init(&st.feed_done, false);
    atomic_init(&st.lock_acquired, false);

    wsap_vtcore_set_graphics(term, receive_sixel, &st);

    pthread_t worker;
    assert(pthread_create(&worker, NULL, feed_worker, &st) == 0);

    pthread_mutex_lock(&st.mu);
    while (!st.started)
        pthread_cond_wait(&st.cv, &st.mu);
    pthread_mutex_unlock(&st.mu);

    wsap_vtcore_lock(term);
    int seen_on_lock = atomic_load_explicit(&st.images_seen, memory_order_acquire);
    bool done_on_lock = atomic_load_explicit(&st.feed_done, memory_order_acquire);
    wsap_vtcore_unlock(term);
    atomic_store_explicit(&st.lock_acquired, true, memory_order_release);

    assert(pthread_join(worker, NULL) == 0);
    assert(atomic_load_explicit(&st.images_seen, memory_order_acquire) == SIXEL_COUNT);

    pthread_cond_destroy(&st.cv);
    pthread_mutex_destroy(&st.mu);
    wsap_vtcore_free(term);
    free(input);

    if (done_on_lock || seen_on_lock >= SIXEL_COUNT) {
        fprintf(stderr,
                "wsap_vtcore_lock waited until feed completed (images_seen=%d/%d, feed_done=%d)\n",
                seen_on_lock, SIXEL_COUNT, (int)done_on_lock);
        return 1;
    }
    return 0;
}
