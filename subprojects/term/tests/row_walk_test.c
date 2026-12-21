#include "internal.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

/* A fixed frame count above one, so a per-frame walk shows up. */
#define FRAMES 20

static struct wsap_vtcore *new_term(int cols, int rows)
{
    struct wsap_vtcore *term = wsap_vtcore_new(&(struct wsap_vtcore_options){
        .size = { .x = cols, .y = rows },
        .scrollback = 60000,
    });
    assert(term);
    return term;
}

static void feed(struct wsap_vtcore *term, const char *text)
{
    assert(wsap_vtcore_feed(term, text, strlen(text), 0));
}

/* The input alternates between plain ASCII lines and lines with wide cells. */
static int affected_lines(struct wsap_vtcore *term)
{
    int n = 0;
    uint64_t end = hist_end_id(&term->hist);
    for (uint64_t id = hist_first_id(&term->hist); id < end; id++)
        if (wsap_vtcore_hist_line_flags(&term->hist, id) &
            (HLINE_HAS_WIDE | HLINE_HAS_CLUSTER))
            n++;
    return n;
}

static uint64_t walks(struct wsap_vtcore *term)
{
    return wsap_vtcore_hist_walk_calls(&term->hist);
}

/* At 40 columns the uniform lines take two rows. A leading ASCII cell
 * forces the mixed lines to leave a gap and wrap the final B to row three. */
static void walk_once_per_ambiguous_line(bool mixed, bool query_first)
{
    struct wsap_vtcore *term = new_term(80, 24);
    char line[512];
    for (int i = 0; i < 60; i++) {
        if (i & 1) {
            int n = 0;
            if (mixed)
                line[n++] = 'A';
            for (int k = 0; k < (mixed ? 39 : 30); k++) {
                memcpy(line + n, "\u4e2d", 3);
                n += 3;
            }
            if (mixed)
                line[n++] = 'B';
            line[n++] = '\r';
            line[n++] = '\n';
            line[n] = '\0';
            feed(term, line);
        } else {
            int n = snprintf(line, sizeof(line), "line %04d abcdefghijklmnop\r\n", i);
            assert(n > 0 && (size_t)n < sizeof(line));
            feed(term, line);
        }
    }

    struct wsap_vtcore_snapshot *snapshot = wsap_vtcore_snapshot_new();
    assert(snapshot);
    /* The lines fit one row at 80 columns, so this draw needs no walk. */
    assert(wsap_vtcore_snapshot_update(snapshot, term));
    uint64_t fixed = walks(term);
    for (int frame = 0; frame < FRAMES; frame++)
        assert(wsap_vtcore_snapshot_update(snapshot, term));
    assert(walks(term) == fixed);

    assert(wsap_vtcore_resize(term, (struct wsap_vtcore_vector2i){ .x = 40, .y = 24 }));
    assert(walks(term) == fixed);
    int affected = affected_lines(term);
    assert(affected > 0);

    int total = 30 * (mixed ? 4 : 3) + 1 - 24;
    uint64_t expected = mixed ? (uint64_t)affected : 0;
    if (query_first) {
        assert(wsap_vtcore_scrollback(term).total == total);
        assert(walks(term) - fixed == expected);
        assert(wsap_vtcore_history_rows(term) == total);
        assert(walks(term) - fixed == expected);
    }
    assert(wsap_vtcore_snapshot_update(snapshot, term));
    uint64_t after = walks(term);
    assert(after - fixed == expected);
    assert(wsap_vtcore_history_rows(term) == total);

    /* The counts stay exact, so the next frames walk no line. */
    for (int frame = 0; frame < FRAMES; frame++)
        assert(wsap_vtcore_snapshot_update(snapshot, term));
    assert(walks(term) == after);
    printf("row walk: %llu walks for %d wide lines, then %d frames walked none\n",
           (unsigned long long)expected, affected, FRAMES);

    wsap_vtcore_snapshot_free(snapshot);
    wsap_vtcore_free(term);
}

/* A wider change needs no walk: the cells of each line fit one row. The walk
 * count also must not grow when the width does not change. */
static void no_walk_when_wider(void)
{
    struct wsap_vtcore *term = new_term(40, 24);
    char line[512];
    for (int i = 0; i < 40; i++) {
        int n = 0;
        for (int k = 0; k < 30; k++) {
            memcpy(line + n, "\u4e2d", 3);
            n += 3;
        }
        line[n++] = '\r';
        line[n++] = '\n';
        line[n] = '\0';
        feed(term, line);
    }
    struct wsap_vtcore_snapshot *snapshot = wsap_vtcore_snapshot_new();
    assert(snapshot);
    assert(wsap_vtcore_snapshot_update(snapshot, term));
    uint64_t narrow = walks(term);
    assert(wsap_vtcore_resize(term, (struct wsap_vtcore_vector2i){ .x = 200, .y = 24 }));
    assert(wsap_vtcore_snapshot_update(snapshot, term));
    assert(walks(term) == narrow);
    for (int frame = 0; frame < FRAMES; frame++)
        assert(wsap_vtcore_snapshot_update(snapshot, term));
    assert(walks(term) == narrow);
    printf("row walk: a wider change walked none\n");
    wsap_vtcore_snapshot_free(snapshot);
    wsap_vtcore_free(term);
}

/* A line with wide cells that wraps reaches the history one row at a time.
 * The walk of the open line counts its rows as they arrive, so the line
 * closes with that count and needs no second walk. At 39 columns, a row
 * holds 19 wide cells, so 39 wide cells take three rows, not the two that
 * the cell count gives. */
static void closed_line_reuses_its_walk(void)
{
    enum { LINES = 100, ROWS = 24, COLS = 39 };
    struct wsap_vtcore *term = new_term(COLS, ROWS);
    char line[512];
    int n = 0;
    for (int k = 0; k < 39; k++) {
        memcpy(line + n, "\u4e2d", 3);
        n += 3;
    }
    line[n++] = '\r';
    line[n++] = '\n';
    line[n] = '\0';
    uint64_t before = walks(term);
    for (int i = 0; i < LINES; i++)
        feed(term, line);
    uint64_t during = walks(term) - before;
    int closed = affected_lines(term) - 1;
    assert(closed > 0);
    /* Each line takes three rows, and the cursor row is empty. */
    assert(wsap_vtcore_history_rows(term) == LINES * 3 + 1 - ROWS);
    printf("row walk: %d closed wide lines, %llu walks while feeding\n", closed,
           (unsigned long long)during);
    fflush(stdout);
    assert(during == 0);
    wsap_vtcore_free(term);
}

/* The leading ASCII cell leaves a gap at the first wide wrap. Each
 * subsequent group adds two rows and extends the same history line. */
static void growing_line_reuses_its_walk(void)
{
    struct wsap_vtcore *term = new_term(4, 2);
    for (int i = 0; i < 4; i++)
        feed(term, "a界界界b");
    assert(hist_is_open(&term->hist));
    /* Drop the cached width without changing the screen contents. */
    wsap_vtcore_hist_set_width(&term->hist, 3);
    wsap_vtcore_hist_set_width(&term->hist, 4);
    uint64_t before = walks(term);
    wsap_vtcore_scroll_to(term, 0);
    assert(walks(term) == before);
    assert(wsap_vtcore_history_rows(term) == 7);
    assert(walks(term) == before + 1);

    struct wsap_vtcore_snapshot *s = wsap_vtcore_snapshot_new();
    assert(s);
    wsap_vtcore_scroll_to(term, 1);
    for (int i = 1; i <= FRAMES; i++) {
        feed(term, "a界界界b");
        assert(wsap_vtcore_snapshot_update(s, term));
        assert(wsap_vtcore_snapshot_view(s)->scroll_offset == 1 + i * 2);
        assert(wsap_vtcore_history_rows(term) == 7 + i * 2);
        assert(walks(term) == before + 1);
    }
    wsap_vtcore_snapshot_free(s);
    wsap_vtcore_free(term);
}

int main(void)
{
    closed_line_reuses_its_walk();
    growing_line_reuses_its_walk();
    walk_once_per_ambiguous_line(false, false);
    walk_once_per_ambiguous_line(true, false);
    walk_once_per_ambiguous_line(true, true);
    no_walk_when_wider();
    return 0;
}
