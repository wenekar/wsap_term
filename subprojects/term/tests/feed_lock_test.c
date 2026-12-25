#define _POSIX_C_SOURCE 200809L

#include "wsap_vtcore/wsap_vtcore.h"

#include <assert.h>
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
    struct timespec delay = { .tv_sec = 0, .tv_nsec = 1000000 };
    nanosleep(&delay, NULL);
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
    static const char sixel[] = "\033Pq\"1;1;2896;2896\033\\";
    size_t one_len = sizeof(sixel) - 1;
    size_t total_len = one_len * SIXEL_COUNT;
    char *input = malloc(total_len);
    assert(input);
    for (int i = 0; i < SIXEL_COUNT; i++)
        memcpy(input + (size_t)i * one_len, sixel, one_len);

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
