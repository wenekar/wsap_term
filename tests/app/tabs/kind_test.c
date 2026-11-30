#include <assert.h>
#include <string.h>

#include "helpers/app_fixture.h"
#include "app/tabs/tabs.h"
#include "terminal/terminal.h"
#include <wui_tk/geom.h>
#include <wui_tk/host_yasl.h>

static const int other_kind;

int main(void)
{
    struct test_app app;
    test_app_init(&app, "/bin/cat", (wui_tk_vec2i){ .x = 800, .y = 480 });

    static unsigned char content[1 << 16];
    memset(content, 0xa5, sizeof(content));
    wui_tk_yasl_window *w = wui_tk_yasl_window_create(
        &app.app->host, &(wui_tk_yasl_open_spec){0});
    assert(w);
    assert(wui_tk_yasl_ui_mount(w, &(wui_tk_yasl_ui_spec){
        .name = "other", .kind = &other_kind, .content = content,
    }));

    assert(!app_tabs_is(w));
    assert(app_tabs_count(w) == 0);
    assert(app_tabs_active(w) == NULL);
    struct terminal_frame_source source;
    assert(!terminal_frame_source(NULL, 0, &source));
    terminal_prepare(NULL, 0);

    wui_tk_yasl_window_close(w);
    test_app_fini(&app);
    return 0;
}
