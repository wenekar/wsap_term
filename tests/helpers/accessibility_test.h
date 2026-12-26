#ifndef WSAP_TEST_ACCESSIBILITY_TEST_H
#define WSAP_TEST_ACCESSIBILITY_TEST_H

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "app/tabs/tabs.h"
#include "helpers/app_fixture.h"
#include "helpers/terminal_window.h"
#include "session/session.h"
#include "terminal/internal.h"
#include <wui_tk/accessibility.h>
#include <wui_tk/geom.h>
#include <wui_tk/host_yasl.h>
#include <yasl/yasl.h>

static inline void test_a11y_feed_lines(struct wsap_vtcore *term,
                                        const char *prefix, int first, int last,
                                        int width)
{
    char block[8192];
    size_t used = 0;
    for (int i = first; i <= last; i++) {
        char line[32];
        int n = snprintf(line, sizeof(line), "%s %0*d\n", prefix, width, i);
        assert(n > 0 && (size_t)n < sizeof(line));
        if (used + (size_t)n > sizeof(block)) {
            assert(wsap_vtcore_feed(term, block, used, 0));
            used = 0;
        }
        memcpy(block + used, line, (size_t)n);
        used += (size_t)n;
    }
    if (used)
        assert(wsap_vtcore_feed(term, block, used, 0));
}

static inline const wui_tk_accessibility_node *test_a11y_build_node(
    struct terminal *content, wui_tk_accessibility_tree *tree)
{
    wui_tk_accessibility_tree_destroy(tree);
    assert(wui_tk_accessibility_tree_build(&content->view.widget, tree));
    assert(tree->count > 0);
    return &tree->nodes[0];
}

/* Advances the host frame clock past the text build interval so each build
 * measures the current terminal state rather than an earlier throttled pass. */
static inline const wui_tk_accessibility_node *test_a11y_build_node_fresh(
    wui_tk_yasl_window *window, struct terminal *content,
    wui_tk_accessibility_tree *tree, uint64_t *frame_ms)
{
    wui_tk_yasl_host *host = wui_tk_yasl_window_host(window);
    *frame_ms = *frame_ms ? *frame_ms + 1000 : yasl_time_ns() / 1000000 + 1000;
    host->frame_ms = *frame_ms;
    const wui_tk_accessibility_node *node = test_a11y_build_node(content, tree);
    host->frame_ms = 0;
    return node;
}

static inline uint64_t test_a11y_next_random(uint64_t *state)
{
    *state ^= *state << 13;
    *state ^= *state >> 7;
    *state ^= *state << 17;
    return *state;
}

#endif
