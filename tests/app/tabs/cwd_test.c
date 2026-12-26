#define _GNU_SOURCE

#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "app/tabs/tabs.h"
#include "app/tabs/terminal_content.h"
#include "helpers/app_fixture.h"
#include "helpers/test_util.h"
#include "session/session.h"
#include <wui_tk/geom.h>
#include <wui_tk/host_yasl.h>
#include <yasl/yasl.h>

struct fixture {
    struct test_app app;
    wui_tk_yasl_window *opened;
};

static void *create_content(void *ud, wui_tk_yasl_window *window, const char *cwd,
                            wui_tk_vec2i content_size, int font_size)
{
    struct fixture *f = ud;
    return app_terminal_content_create(window, &f->app.app->tabs, cwd,
        content_size, font_size, &(struct app_terminal_content_spec){
            .config = &f->app.app->config.terminal,
            .theme = &f->app.app->palette,
        });
}

static wui_tk_yasl_window *open_window(void *ud, app_tab_id tab, const char *cwd,
                                       wui_tk_vec2i size)
{
    struct fixture *f = ud;
    wui_tk_yasl_window *w = wui_tk_yasl_window_create(
        &f->app.app->host, &(wui_tk_yasl_open_spec){ .size = size });
    assert(w);
    assert(app_tabs_mount(w, &(struct app_tabs_spec){
        .model = &f->app.app->tabs,
        .tab = tab,
        .cwd = cwd,
        .create_content = create_content,
        .create_ud = f,
        .content_ops = &app_terminal_content_ops,
        .open_window = open_window,
        .ud = f,
    }));
    f->opened = w;
    return w;
}

static void expect_cwd(wui_tk_yasl_window *w, const char *want)
{
    struct session *session = terminal_session(app_tabs_active(w));
    char got[PATH_MAX];
    uint64_t end = yasl_time_ns() + 2000000000ull;
    do {
        if (session_cwd(session, got, sizeof(got)) && !strcmp(got, want))
            return;
        assert(yasl_loop_step(wui_tk_yasl_window_host(w)->loop, 10) >= 0);
    } while (yasl_time_ns() < end);
    assert(!"the terminal did not start in the requested directory");
}

int main(void)
{
    struct fixture f = {0};
    test_app_init(&f.app, "/bin/cat", (wui_tk_vec2i){ .x = 800, .y = 600 });
    char path[PATH_MAX];
    test_make_temp_dir(path, sizeof(path), "wsap-tabs-cwd");
    char resolved[PATH_MAX];
    assert(realpath(path, resolved));

    wui_tk_yasl_window *first = open_window(&f, 0, resolved,
                                            (wui_tk_vec2i){ .x = 800, .y = 600 });
    expect_cwd(first, resolved);
    assert(app_tabs_new(first));
    expect_cwd(first, resolved);

    assert(app_tabs_new_window(first));
    assert(f.opened != first);
    expect_cwd(f.opened, resolved);

    test_app_fini(&f.app);
    assert(rmdir(path) == 0);
    puts("PASS: new tabs and windows keep the requested directory");
    return 0;
}
