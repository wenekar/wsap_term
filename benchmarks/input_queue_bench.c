#define _POSIX_C_SOURCE 200809L
#include "bench.h"
#include <wui_tk/input.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static wui_tk_input_queue queue;

static uint64_t round_trip(const wui_tk_input_event *ev, long iterations)
{
    wui_tk_input_event in = *ev, out;
    uint64_t sink = 0;
    for (long i = 0; i < iterations; i++) {

        in.key.codepoint = (uint32_t)i;
        __asm__ volatile("" : "+m"(in));
        assert(wui_tk_input_queue_add(&queue, &in) != WUI_TK_INPUT_PUSH_DROPPED);
        assert(wui_tk_input_queue_take(&queue, &out));
        __asm__ volatile("" : : "m"(out));
        sink += (uint64_t)out.kind + out.key.codepoint;
    }
    return sink;
}

static double drain_paste(const char *text, size_t len, long iterations)
{
    wui_tk_input_event out;
    uint64_t start = bench_now_ns();
    for (long i = 0; i < iterations; i++) {
        assert(wui_tk_input_queue_push_paste(&queue, text, len) == len);
        while (wui_tk_input_queue_take(&queue, &out))
            wui_tk_input_event_release(&out);
    }
    return (double)(bench_now_ns() - start) / (double)iterations;
}

int main(int argc, char **argv)
{
    long iterations = argc > 1 ? atol(argv[1]) : 5000000;
    size_t paste_len = argc > 2 ? (size_t)atol(argv[2]) : 64 * 1024;
    if (iterations < 1 || paste_len < 1 || paste_len > 16 * 1024 * 1024) {
        fprintf(stderr, "usage: %s [iterations:1..] [paste_bytes:1..16Mi]\n",
                argv[0]);
        return 1;
    }

    const wui_tk_input_event key = {
        .kind = WUI_TK_INPUT_KIND_KEY,
        .key = {.key = WUI_TK_INPUT_KEY_RETURN, .action = WUI_TK_INPUT_PRESS},
    };
    const wui_tk_input_event motion = {
        .kind = WUI_TK_INPUT_KIND_MOUSE,
        .mouse = {.kind = WUI_TK_PTR_MOTION, .button = 1},
    };

    uint64_t sink = 0;
    uint64_t start = bench_now_ns();
    sink += round_trip(&key, iterations);
    double key_ns = (double)(bench_now_ns() - start) / (double)iterations;

    start = bench_now_ns();
    sink += round_trip(&motion, iterations);
    double motion_ns = (double)(bench_now_ns() - start) / (double)iterations;

    char *text = malloc(paste_len);
    assert(text);
    memset(text, 'x', paste_len);
    long paste_iterations = iterations / 1000 + 1;
    double paste_ns = drain_paste(text, paste_len, paste_iterations);
    free(text);
    wui_tk_input_queue_reset(&queue);

    printf("event %zu bytes\n", sizeof(wui_tk_input_event));
    printf("key   push+pop   %6.2f ns/event\n", key_ns);
    printf("motion push+pop  %6.2f ns/event\n", motion_ns);
    printf("paste %zu KiB    %6.2f us/paste (%.0f MiB/s)\n", paste_len / 1024,
           paste_ns / 1000.0,
           (double)paste_len / paste_ns * 1e9 / (1024.0 * 1024.0));
    return sink == 0;
}
