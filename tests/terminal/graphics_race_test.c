#define _GNU_SOURCE

#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#include "app/tabs/tabs.h"
#include "helpers/app_fixture.h"
#include "helpers/terminal_window.h"
#include "session/session.h"
#include "terminal/graphics.h"
#include "terminal/terminal.h"
#include <wui_tk/host_yasl.h>
#include <wui_tk/view.h>

struct feeder_ctx {
    struct wsap_vtcore *term;
    atomic_bool stop;
};

static void *feeder_main(void *ud)
{
    struct feeder_ctx *ctx = ud;
    /* Lowercase d=i removes placements while keeping image i=1 stored, so the
     * loop exercises placement freeing without triggering image-quota underflow. */
    static const char cycle[] =
        "\033_Ga=p,i=1,p=1,c=1,C=1,q=2\033\\"
        "\033_Ga=p,i=1,p=2,c=1,C=1,q=2\033\\"
        "\033_Ga=p,i=1,p=3,c=1,C=1,q=2\033\\"
        "\033_Ga=p,i=1,p=4,c=1,C=1,q=2\033\\"
        "\033_Ga=d,d=i,i=1,q=2\033\\";
    while (!atomic_load_explicit(&ctx->stop, memory_order_relaxed))
        (void)wsap_vtcore_feed(ctx->term, cycle, sizeof(cycle) - 1, 0);
    return NULL;
}

int main(void)
{
    const wui_tk_vec2i canvas = { .x = 800, .y = 480 };
    struct test_app app;
    test_app_init(&app, "/bin/cat", canvas);
    wui_tk_yasl_window *win = test_terminal_window(app.app);
    assert(win && app_tabs_new(win));
    wui_tk_surface *surface = wui_tk_yasl_ui_surface(win);
    wui_tk_surface_resize(surface, canvas);
    wui_tk_surface_prepare(surface);
    struct terminal *terminal = app_tabs_active(win);
    terminal_commit_geometry(terminal);
    struct wsap_vtcore *term = terminal_session(terminal)->term;

    static const char setup[] =
        "\033_Ga=T,f=24,s=1,v=1,i=1,c=1,C=1,q=2;/wAA\033\\"
        "\033_Ga=f,i=1,f=24,s=1,v=1,z=16,q=2;AP8A\033\\"
        "\033_Ga=a,i=1,r=1,z=16,q=2\033\\"
        "\033_Ga=a,i=1,s=3,v=1,q=2\033\\";
    assert(wsap_vtcore_feed(term, setup, sizeof(setup) - 1, 0));

    struct feeder_ctx ctx = { .term = term };
    atomic_init(&ctx.stop, false);
    pthread_t feeder;
    assert(pthread_create(&feeder, NULL, feeder_main, &ctx) == 0);

    uint64_t now = 1000;
    for (int i = 0; i < 2000; i++) {
        now += 16;
        (void)terminal_graphics_next_ms(terminal, now);
        wui_tk_surface_tick(surface, now);
        wui_tk_surface_prepare(surface);
        terminal_prepare(terminal, now);
        struct terminal_frame_source source;
        assert(terminal_frame_source(terminal, now, &source));
        if ((i & 63) == 0) {
            struct timespec nap = { .tv_nsec = 200000 };
            nanosleep(&nap, NULL);
        }
    }

    atomic_store_explicit(&ctx.stop, true, memory_order_relaxed);
    assert(pthread_join(feeder, NULL) == 0);

    wui_tk_yasl_window_close(win);
    test_app_fini(&app);
    return 0;
}
