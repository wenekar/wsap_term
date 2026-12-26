#include <assert.h>

#include "helpers/app_fixture.h"
#include "helpers/terminal_window.h"
#include "app/tabs/tabs.h"
#include "terminal/terminal.h"
#include <wui_tk/geom.h>
#include <wui_tk/host_yasl.h>
#include <yasl/yasl.h>

static void step_until_closed(wui_tk_yasl_host *host)
{
    uint64_t deadline = yasl_time_ns() + 5000000000ull;
    while (host->count > 0 && yasl_time_ns() < deadline)
        assert(yasl_loop_step(host->loop, 50) >= 0);
    assert(host->count == 0);
}

int main(void)
{
    struct test_app app;
    test_app_init(&app, "printf '\\a'", (wui_tk_vec2i){ .x = 800, .y = 480 });
    app.app->config.terminal.visual_bell = true;
    assert(app_watch_signals(app.app));
    wui_tk_yasl_host *host = &app.app->host;

    wui_tk_yasl_window *w = test_terminal_window(app.app);
    assert(w);
    assert(app_tabs_new(w));
    step_until_closed(host);
    wui_tk_yasl_host_reap(host);

    /* Run past the 100 ms visual bell window to verify no timer fires on a closed window. */
    uint64_t end = yasl_time_ns() + 150000000ull;
    while (yasl_time_ns() < end)
        assert(yasl_loop_step(host->loop, 10) >= 0);

    test_app_fini(&app);
    return 0;
}
