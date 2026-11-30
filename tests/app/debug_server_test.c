#define _GNU_SOURCE

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "app/tabs/tabs.h"
#include "helpers/app_fixture.h"
#include "helpers/terminal_window.h"
#include <wui_tk/color.h>
#include <wui_tk/css.h>
#include <wui_tk/geom.h>
#include <wui_tk/host_yasl.h>
#include <wui_tk/host_yasl_inspector.h>
#include <wui_tk/host_yasl_testing.h>
#include <wui_tk/scene.h>
#include <wui_tk/types.h>
#include <wui_tk/view.h>
#include <yasl/yasl.h>

struct client {
    struct yasl_loop *loop;
    int fd;
    char buf[1 << 16];
    size_t len;
    int want_lines;
    uint64_t deadline_ns;
};

static int count_lines(const struct client *c)
{
    int n = 0;
    for (size_t i = 0; i < c->len; i++)
        n += c->buf[i] == '\n';
    return n;
}

static uint64_t client_poll(void *ud, uint64_t id, uint64_t interval_ns)
{
    (void)id;
    (void)interval_ns;
    struct client *c = ud;
    for (;;) {
        ssize_t n = recv(c->fd, c->buf + c->len, sizeof(c->buf) - 1 - c->len,
                         MSG_DONTWAIT);
        if (n <= 0)
            break;
        c->len += (size_t)n;
        c->buf[c->len] = '\0';
    }
    if (count_lines(c) >= c->want_lines || yasl_time_ns() >= c->deadline_ns)
        yasl_loop_quit(c->loop);
    else
        assert(yasl_loop_add_timer(c->loop, WUI_TK_MS_TO_NS(2), client_poll, c) != 0);
    return 0;
}

static void exchange(struct client *c, const char *lines, int replies)
{
    assert(send(c->fd, lines, strlen(lines), 0) == (ssize_t)strlen(lines));
    c->want_lines = count_lines(c) + replies;
    c->deadline_ns = yasl_time_ns() + 2000000000ull;
    assert(yasl_loop_add_timer(c->loop, WUI_TK_MS_TO_NS(1), client_poll, c) != 0);
    assert(yasl_loop_run(c->loop) == 0);
    assert(count_lines(c) == c->want_lines);
}

static const char *line_at(const struct client *c, int index)
{
    const char *p = c->buf;
    while (index-- > 0) {
        p = strchr(p, '\n');
        assert(p);
        p++;
    }
    return p;
}

static char font_asked[64];

static bool record_option(void *ud, const char *key, const char *value)
{
    (void)ud;
    if (strcmp(key, "font") != 0)
        return false;
    snprintf(font_asked, sizeof(font_asked), "%s", value);
    return true;
}

static uint64_t mark_fired(void *ud, uint64_t id, uint64_t interval_ns)
{
    (void)id;
    (void)interval_ns;
    bool *fired = ud;
    *fired = true;
    return 0;
}

static uint64_t quit_loop(void *ud, uint64_t id, uint64_t interval_ns)
{
    (void)id;
    (void)interval_ns;
    yasl_loop_quit(ud);
    return 0;
}

static void capture_survives_next_build_test(void)
{
    struct test_app ta;
    test_app_init(&ta, "/bin/cat", (wui_tk_vec2i){ .x = 800, .y = 600 });
    wui_tk_yasl_window *w = test_terminal_window(ta.app);
    assert(w && app_tabs_new(w));
    wui_tk_surface_set_scale(wui_tk_yasl_ui_surface(w), (wui_tk_css_scale_ctx){
        .dpi_scale = 1.0f, .cell_w = 8.0f, .cell_h = 16.0f,
    });
    wui_tk_surface_resize(wui_tk_yasl_ui_surface(w), (wui_tk_vec2i){ .x = 800, .y = 600 });
    wui_tk_yasl_debug_toggle_overlay(w);

    wui_tk_scene *scene = wui_tk_yasl_ui_scene_scratch(w);
    assert(wui_tk_surface_build_scene(wui_tk_yasl_ui_surface(w), scene) == WUI_TK_OK);
    wui_tk_yasl_debug_end_scene(w, WUI_TK_YASL_DEBUG_MAIN, scene);
    char *before = wui_tk_yasl_debug_eval("scene");
    assert(before && strstr(before, "\"ok\":true"));

    scene = wui_tk_yasl_ui_scene_scratch(w);
    for (int i = 0; i < 4096; i++)
        assert(wui_tk_scene_add_rect_px(scene, wui_tk_rect2i_make(0, 0, i + 1, 1),
                                         wui_tk_color_from_argb32(0xFF00FF00u)) == WUI_TK_OK);
    char *after = wui_tk_yasl_debug_eval("scene");
    assert(after && !strcmp(before, after));
    free(before);
    free(after);

    wui_tk_yasl_window_close(w);
    test_app_fini(&ta);
}

int main(void)
{
    capture_survives_next_build_test();
    char dir[] = "/tmp/wsap-debug-test-XXXXXX";
    assert(mkdtemp(dir));
    char path[128];
    snprintf(path, sizeof(path), "%s/sock", dir);

    struct test_app ta;
    test_app_init(&ta, "/bin/cat", (wui_tk_vec2i){ .x = 800, .y = 600 });
    struct yasl_loop *loop = ta.app->loop;
    wui_tk_yasl_host *windows = &ta.app->host;
    wui_tk_yasl_window *w = test_terminal_window(ta.app);
    assert(w && app_tabs_new(w) && app_tabs_new(w));
    wui_tk_surface_set_scale(wui_tk_yasl_ui_surface(w), (wui_tk_css_scale_ctx){
        .dpi_scale = 1.0f, .cell_w = 8.0f, .cell_h = 16.0f,
    });
    wui_tk_surface_resize(wui_tk_yasl_ui_surface(w), (wui_tk_vec2i){ .x = 800, .y = 600 });
    wui_tk_surface_tick(wui_tk_yasl_ui_surface(w), wui_tk_yasl_window_frame_time_ms(w) + 100000);

    wui_tk_yasl_debug_set_hooks(&(wui_tk_yasl_debug_hooks){ .option_set = record_option });
    assert(wui_tk_yasl_debug_server_start(loop, windows, path));
    struct stat st;
    assert(stat(path, &st) == 0 && S_ISSOCK(st.st_mode));
    assert((st.st_mode & 0077) == 0);
    assert(!wui_tk_yasl_debug_server_start(loop, windows, path));

    static struct client c;
    c.loop = loop;
    c.fd = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    assert(connect(c.fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);

    exchange(&c, "windows\ntree --depth 2\nbogus\nwidget tabbar\n", 4);
    assert(strstr(line_at(&c, 0), "{\"ok\":true,\"result\":[{\"index\":0,"));
    assert(strstr(line_at(&c, 0), "\"tabs\":2"));
    const char *tree = line_at(&c, 1);
    assert(strstr(tree, "\"type\":\"window-root\""));
    assert(strstr(tree, "\"type\":\"app-tabs-root\""));
    assert(strstr(tree, "\"type\":\"tabbar\""));
    assert(strstr(tree, "\"type\":\"scrollview\""));
    assert(!strncmp(line_at(&c, 2), "{\"ok\":false,\"error\":\"unknown command", 36));
    assert(strstr(line_at(&c, 3), "\"name\":\"tab\",\"index\":1"));

    exchange(&c, "screenshot /nonexistent.png\n", 1);
    assert(!strncmp(line_at(&c, 4), "{\"ok\":false,", 12));

    exchange(&c, "text a b\n", 1);
    assert(!strncmp(line_at(&c, 5), "{\"ok\":true,\"result\":3}", 22));

    exchange(&c, "font Mono\n", 1);
    assert(!strncmp(line_at(&c, 6), "{\"ok\":true,", 11));
    assert(!strcmp(font_asked, "Mono"));

    /* A second window keeps its own inspector state. Closing it leaves the
     * first window and the registry lookup intact. */
    wui_tk_yasl_window *second = test_terminal_window(ta.app);
    assert(second && app_tabs_new(second));
    exchange(&c, "windows\n", 1);
    assert(strstr(line_at(&c, 7), "\"index\":1"));
    exchange(&c, "-w 1 tree --depth 0\n", 1);
    assert(strstr(line_at(&c, 8), "\"type\":\"window-root\""));
    wui_tk_yasl_window_close(second);
    exchange(&c, "windows\n", 1);
    assert(!strstr(line_at(&c, 9), "\"index\":1"));
    exchange(&c, "tree --depth 0\n", 1);
    assert(strstr(line_at(&c, 10), "\"type\":\"window-root\""));

    close(c.fd);
    bool fired = false;
    assert(yasl_loop_add_timer(loop, WUI_TK_MS_TO_NS(20), mark_fired, &fired) != 0);
    assert(yasl_loop_add_timer(loop, WUI_TK_MS_TO_NS(40), quit_loop, loop) != 0);
    assert(yasl_loop_run(loop) == 0);
    assert(fired);

    wui_tk_yasl_debug_server_stop();
    assert(stat(path, &st) < 0 && errno == ENOENT);
    rmdir(dir);

    char *reply = wui_tk_yasl_debug_eval("tree --depth 0");
    assert(reply && strstr(reply, "\"ok\":true") &&
           strstr(reply, "\"type\":\"window-root\""));
    free(reply);
    reply = wui_tk_yasl_debug_eval("-p x tree");
    assert(reply && !strncmp(reply, "{\"ok\":false,", 12));
    free(reply);
    reply = wui_tk_yasl_debug_eval("key a");
    assert(reply && !strncmp(reply, "{\"ok\":false,", 12));
    free(reply);
    reply = wui_tk_yasl_debug_eval("font Sans");
    assert(reply && !strncmp(reply, "{\"ok\":true,", 11));
    assert(!strcmp(font_asked, "Sans"));
    free(reply);

    wui_tk_yasl_window_close(w);
    test_app_fini(&ta);
    puts("PASS: debug server");
    return 0;
}
