#include "bench.h"
#include "wsap_vtcore/wsap_vtcore.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BUDGET_MS_DEFAULT 0.5
#define FILL_EXTRA_ROWS 512
#define MAX_SAMPLES 4096

static const int history_sizes[] = { 100, 4096, 10000 };

enum content { SHORT, WRAPPED, MIXED, PROMPT, WIDE, ALTERNATING, CONTENT_COUNT };
static const char *content_names[] = {"short", "wrapped", "mixed", "prompt", "wide", "alternating"};

static void emit_line(struct wsap_vtcore *t, enum content kind, int n)
{
    char line[4096];
    int len = 0;
    switch (kind) {
    case SHORT:
        len = snprintf(line, sizeof(line), "%d: short output line\r\n", n);
        break;
    case WRAPPED:
        for (int i = 0; i < 420; i++) line[len++] = 'a' + (n + i) % 26;
        line[len++] = '\r';
        line[len++] = '\n';
        break;
    case MIXED:
        if (n % 4 == 0)
            for (int i = 0; i < 300; i++) line[len++] = 'a' + (n + i) % 26;
        else
            len = snprintf(line, sizeof(line), "%d: build step ok", n);
        line[len++] = '\r';
        line[len++] = '\n';
        break;
    case PROMPT:
        if (n % 3 == 0)
            len = snprintf(line, sizeof(line),
                           "\033]133;A\033\\user@host:~/very/long/project/path $ \033]133;B\033\\"
                           "cargo build --release --features=all\r\n");
        else
            len = snprintf(line, sizeof(line), "   Compiling crate v0.%d.0\r\n", n % 100);
        break;
    case WIDE:
    case ALTERNATING: {
        const char *text = kind == WIDE ? "日本語" : "a界";
        int bytes = (int)strlen(text);
        int copies = kind == WIDE ? 60 : 120;
        for (int i = 0; i < copies; i++) {
            memcpy(line + len, text, (size_t)bytes);
            len += bytes;
        }
        line[len++] = '\r';
        line[len++] = '\n';
        break;
    }
    default:
        break;
    }
    if (!wsap_vtcore_feed(t, line, (size_t)len, 0)) {
        fprintf(stderr, "wsap_vtcore_feed failed\n");
        exit(EXIT_FAILURE);
    }
}

static struct wsap_vtcore *make_filled(enum content kind, int cols, int rows, int history)
{
    struct wsap_vtcore *t = wsap_vtcore_new(&(struct wsap_vtcore_options){
        .size = { .x = cols, .y = rows },
        .scrollback = history,
    });
    if (!t) return NULL;
    for (int n = 0; n < history + FILL_EXTRA_ROWS; n++)
        emit_line(t, kind, n);
    return t;
}

static void resize(struct wsap_vtcore *t, int cols, int rows)
{
    if (!wsap_vtcore_resize(t, (struct wsap_vtcore_vector2i){ .x = cols, .y = rows })) {
        fprintf(stderr, "wsap_vtcore_resize failed: out of memory\n");
        exit(EXIT_FAILURE);
    }
}

static void capture(struct wsap_vtcore_snapshot *snapshot, struct wsap_vtcore *t)
{
    if (!wsap_vtcore_snapshot_update(snapshot, t)) {
        fprintf(stderr, "wsap_vtcore_snapshot_update failed\n");
        exit(EXIT_FAILURE);
    }
}

static bool report(const char *content, const char *scenario, const char *phase,
                   double *s, int n, double budget_ms)
{
    bench_sort(s, n);
    double p50 = s[n / 2];
    double p99 = s[(int)((double)(n - 1) * 0.99)];
    double max = s[n - 1];
    bool over = budget_ms >= 0 && max > budget_ms;
    printf("%-11s %-8s %-9s  p50 %7.3f  p99 %7.3f  max %7.3f ms%s\n",
           content, scenario, phase, p50, p99, max,
           budget_ms < 0 ? "" : over ? "  OVER" : "  ok");
    return over;
}

static bool bench_resize(enum content kind, const char *scenario, int from_cols, int to_cols,
                         int rows, int history, int passes, bool drag, double budget_ms)
{
    static double reflow[MAX_SAMPLES], snapshot[MAX_SAMPLES], total[MAX_SAMPLES];
    int n = 0;
    int step = drag ? (from_cols > to_cols ? -1 : 1) : to_cols - from_cols;
    for (int p = 0; p < passes; p++) {
        struct wsap_vtcore *t = make_filled(kind, from_cols, rows, history);
        struct wsap_vtcore_snapshot *s = wsap_vtcore_snapshot_new();
        if (!t || !s) exit(EXIT_FAILURE);
        /* Reuse an initialized snapshot as the host does during a drag. */
        capture(s, t);
        for (int cols = from_cols; cols != to_cols;) {
            cols += step;
            if (n == MAX_SAMPLES) exit(EXIT_FAILURE);
            double start = bench_now();
            resize(t, cols, rows);
            double resized = bench_now();
            capture(s, t);
            double updated = bench_now();
            reflow[n] = (resized - start) * 1e3;
            snapshot[n] = (updated - resized) * 1e3;
            total[n] = (updated - start) * 1e3;
            n++;
        }
        wsap_vtcore_snapshot_free(s);
        wsap_vtcore_free(t);
    }
    const char *name = content_names[kind];
    bool over = report(name, scenario, "resize", reflow, n, budget_ms);
    report(name, scenario, "snapshot", snapshot, n, -1);
    report(name, scenario, "total", total, n, -1);
    return over;
}

int main(int argc, char **argv)
{
    const char *only = argc > 1 && strcmp(argv[1], "all") ? argv[1] : NULL;
    double budget = argc > 2 ? strtod(argv[2], NULL) : BUDGET_MS_DEFAULT;
    int only_history = argc > 3 ? atoi(argv[3]) : 0;
    if (argc > 4 || only_history < 0 || !(budget >= 0)) {
        fprintf(stderr, "usage: %s [content|all [budget-ms [history]]]\n", argv[0]);
        return EXIT_FAILURE;
    }
    int rows = 40, samples = 32;
    static const struct { const char *name; int from, to; } pairs[] = {
        {"grow", 80, 120},
        {"shrink", 120, 80},
        {"double", 80, 160},
        {"halve", 160, 80},
        {"narrow", 120, 20},
        {"widen", 20, 120},
    };
    bool matched = false, over = false;

    for (size_t h = 0; h < sizeof(history_sizes) / sizeof(history_sizes[0]); h++) {
        int history = history_sizes[h];
        if (only_history && only_history != history) continue;
        bool history_over = false;
        printf("resize budget %.3f ms, %d rows, scrollback %d\n", budget, rows, history);
        puts("Snapshot and total include the first capture at the new width. "
             "The budget applies to resize alone.\n");
        for (int k = 0; k < CONTENT_COUNT; k++) {
            if (only && strcmp(only, content_names[k])) continue;
            matched = true;
            for (size_t p = 0; p < sizeof(pairs) / sizeof(pairs[0]); p++)
                history_over |= bench_resize((enum content)k, pairs[p].name, pairs[p].from,
                                             pairs[p].to, rows, history, samples, false, budget);
            history_over |= bench_resize((enum content)k, "drag", 120, 80, rows,
                                         history, 8, true, budget);
            putchar('\n');
        }
        printf("scrollback %d: %s\n\n", history,
               history_over ? "OVER budget" : "within budget");
        over |= history_over;
    }
    if (!matched) {
        if (only_history)
            fprintf(stderr, "unknown content mix or history size: %s %d\n",
                    argv[1], only_history);
        else
            fprintf(stderr, "unknown content mix: %s\n", argv[1]);
        return EXIT_FAILURE;
    }
    printf("%s\n", over ? "FAIL: at least one resize exceeded budget"
                        : "PASS: all resizes within budget");
    return over ? EXIT_FAILURE : EXIT_SUCCESS;
}
