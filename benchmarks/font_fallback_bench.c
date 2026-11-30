#define _POSIX_C_SOURCE 200809L
#include <wui_tk/font.h>

#include <stdio.h>
#include <time.h>
#if defined(__GLIBC__)
#include <malloc.h>
#endif

static const struct { uint32_t lo, hi; } scan_ranges[] = {
    { 0x20, 0x10000 },
    { 0x1F000, 0x1FB00 },
};

static const struct { uint32_t lo, hi, partner; } run_ranges[] = {
    { 0x20, 0x10000, 'a' },
    { 0x2E80, 0xA000, 0x4E00 },
};

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static long long heap_bytes(void)
{
#if defined(__GLIBC__)
    struct mallinfo2 m = mallinfo2();
    return (long long)(m.uordblks + m.hblkhd);
#else
    return 0;
#endif
}

static uint64_t mix(uint64_t h, uint64_t v)
{
    return (h ^ v) * UINT64_C(0x100000001b3);
}

static bool is_surrogate(uint32_t cp)
{
    return cp >= 0xD800 && cp <= 0xDFFF;
}

static uint64_t scan_all(wui_tk_font_instance *fi, unsigned *count, unsigned *uncovered)
{
    uint64_t h = UINT64_C(0xcbf29ce484222325);
    for (size_t r = 0; r < sizeof(scan_ranges) / sizeof(scan_ranges[0]); r++)
        for (uint32_t cp = scan_ranges[r].lo; cp < scan_ranges[r].hi; cp++) {
            if (is_surrogate(cp))
                continue;
            const wui_tk_glyph *g = wui_tk_glyph_cache_fetch(fi, cp, 0);
            bool miss = !g || !g->width;
            (*count)++;
            *uncovered += miss;
            h = mix(mix(h, cp), miss);
        }
    return h;
}

struct run_ctx {
    bool emitted;
};

static void run_emit(void *ctx, const wui_tk_glyph_span *span)
{
    struct run_ctx *rc = ctx;
    if (span && span->count > 0)
        rc->emitted = true;
}

static uint64_t check_runs(wui_tk_font_instance *fi, unsigned *count, unsigned *covered)
{
    uint64_t h = UINT64_C(0xcbf29ce484222325);
    for (size_t r = 0; r < sizeof(run_ranges) / sizeof(run_ranges[0]); r++)
        for (uint32_t cp = run_ranges[r].lo; cp < run_ranges[r].hi; cp++) {
            if (is_surrogate(cp))
                continue;
            uint32_t run[2] = { cp, run_ranges[r].partner };
            struct run_ctx rc = { .emitted = false };
            wui_tk_glyph_cache_shape_segment(fi, run, 2, 0, run_emit, &rc);
            (*count)++;
            *covered += rc.emitted;
            h = mix(h, rc.emitted);
        }
    return h;
}

int main(void)
{
    if (!wui_tk_cell_font_init())
        return 1;
    wui_tk_font_instance *fi = wui_tk_font_instance_default();
    static wui_tk_glyph glyph;
    wui_tk_font_instance_render_glyph(fi, 'a', 0, &glyph);
    wui_tk_glyph_release(&glyph);

    double start = now();
    wui_tk_font_instance_render_glyph(fi, 0x4E00, 0, &glyph);
    wui_tk_glyph_release(&glyph);
    printf("fallback init  %.3f ms\n", (now() - start) * 1e3);

    long long heap = heap_bytes();
    for (int pass = 1; pass <= 2; pass++) {
        unsigned count = 0, uncovered = 0;
        start = now();
        uint64_t h = scan_all(fi, &count, &uncovered);
        printf("scan pass %d    %.3f ms cps=%u uncovered=%u results=%016llx\n",
               pass, (now() - start) * 1e3, count, uncovered, (unsigned long long)h);
    }

    unsigned count = 0, covered = 0;
    start = now();
    uint64_t h = check_runs(fi, &count, &covered);
    printf("runs           %.3f ms runs=%u covered=%u results=%016llx\n",
           (now() - start) * 1e3, count, covered, (unsigned long long)h);
#if defined(__GLIBC__)
    printf("heap growth    %lld KiB\n", (heap_bytes() - heap) / 1024);
#endif

    wui_tk_cell_font_shutdown();
    return 0;
}
