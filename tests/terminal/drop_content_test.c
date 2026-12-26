#define _GNU_SOURCE

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "app/tabs/tabs.h"
#include "helpers/app_fixture.h"
#include "helpers/session_test.h"
#include "helpers/terminal_window.h"
#include "helpers/test_util.h"
#include <wui_tk/css.h>
#include <wui_tk/geom.h>
#include <wui_tk/host_yasl.h>
#include <wui_tk/host_yasl_testing.h>
#include <wui_tk/input.h>
#include <wui_tk/view.h>
#include <yasl/yasl.h>
#include "session/session.h"
#include "terminal/terminal.h"
#include "terminal/internal.h"

static void drop(wui_tk_yasl_window *w, const char *mime, const char *data,
                 size_t len, wui_tk_vec2i pos)
{
    struct yasl_event event = {
        .type = YASL_EVENT_DROP,
        .action = YASL_DROP_RELEASE,
        .x = pos.x,
        .y = pos.y,
        .text = data,
        .length = len,
    };
    snprintf(event.drop.mime, sizeof(event.drop.mime), "%s", mime);
    wui_tk_yasl_window_native_input(w, &event);
    test_drain_native_queue(w);
}

/* Returns the number of bytes that the terminal wrote, or 0 when none wait. */
static ssize_t take(int fd, char *out, size_t size)
{
    ssize_t length = read(fd, out, size);
    if (length < 0 && errno == EAGAIN)
        return 0;
    assert(length >= 0);
    return length;
}

static void expect_text(int fd, const char *value)
{
    char received[512];
    ssize_t length = take(fd, received, sizeof(received));
    if (length != (ssize_t)strlen(value) ||
        memcmp(received, value, (size_t)length)) {
        fprintf(stderr, "Expected terminal input: %s\nReceived bytes:", value);
        for (ssize_t i = 0; i < length; i++)
            fprintf(stderr, " %02x", (unsigned char)received[i]);
        fputc('\n', stderr);
        assert(false);
    }
    assert(take(fd, received, sizeof(received)) == 0);
}

int main(void)
{
    char runtime[PATH_MAX];
    test_make_temp_dir(runtime, sizeof(runtime), "wsap-drop-test");
    assert(setenv("XDG_RUNTIME_DIR", runtime, 1) == 0);

    struct test_app app;
    test_app_init(&app, "/bin/cat", (wui_tk_vec2i){ .x = 800, .y = 480 });
    wui_tk_yasl_window *w = test_terminal_window(app.app);
    assert(w && app_tabs_new(w));
    struct terminal *content = app_tabs_active(w);
    struct session *session = terminal_session(content);
    assert(session);
    int fds[2];
    test_session_bind_pipe(session, fds);
    /* The drop goes to the widget at its own position. The pointer never
     * entered the window, so it sits outside the surface. */
    struct wui_tk_surface *surface = wui_tk_yasl_ui_surface(w);
    wui_tk_surface_set_scale(surface, (wui_tk_css_scale_ctx){
        .dpi_scale = 1.0f, .cell_w = 8.0f, .cell_h = 16.0f,
    });
    wui_tk_surface_resize(surface, (wui_tk_vec2i){ .x = 800, .y = 480 });
    wui_tk_surface_prepare(surface);
    wui_tk_rect2i view = terminal_view_rect(content);
    wui_tk_vec2i at = wui_tk_vec2i_add(wui_tk_rect2i_pos(view),
                                       (wui_tk_vec2i){ .x = view.width / 2,
                                                        .y = view.height / 2 });
    assert(!wui_tk_yasl_window_pointer(w).inside);

    /* An image drop saves the bytes and pastes the quoted file path. */
    const char image[] = "image bytes";
    drop(w, "image/png", image, sizeof(image) - 1, at);
    char pasted[PATH_MAX + 128];
    ssize_t length = take(fds[0], pasted, sizeof(pasted));
    char prefix[PATH_MAX + 64];
    int need = snprintf(prefix, sizeof(prefix), "'%s/wsap_term/drops/drop-",
                        runtime);
    assert(need > 0 && (size_t)need < sizeof(prefix));
    if (length < need + 5 || memcmp(pasted, prefix, (size_t)need) ||
        memcmp(pasted + length - 5, ".png'", 5)) {
        fprintf(stderr, "The image drop did not paste a saved path: %.*s\n",
                (int)length, pasted);
        assert(false);
    }
    pasted[length - 1] = 0;
    char *path = pasted + 1;
    FILE *file = fopen(path, "rb");
    assert(file);
    char saved[32];
    size_t saved_len = fread(saved, 1, sizeof(saved), file);
    fclose(file);
    assert(saved_len == sizeof(image) - 1);
    assert(memcmp(saved, image, saved_len) == 0);
    assert(take(fds[0], pasted, sizeof(pasted)) == 0);

    /* A uri list with no local file becomes one line, joined by spaces. */
    const char uris[] = "https://example.com/a\r\nhttps://example.com/b\n";
    drop(w, "text/uri-list", uris, sizeof(uris) - 1, at);
    expect_text(fds[0], "https://example.com/a https://example.com/b");

    wui_tk_yasl_window_close(w);
    test_app_fini(&app);
    close(fds[0]);
    close(fds[1]);
    assert(unlink(path) == 0);
    char drops_dir[PATH_MAX + 32];
    char app_dir[PATH_MAX + 32];
    int dn = snprintf(drops_dir, sizeof(drops_dir), "%s/wsap_term/drops", runtime);
    int an = snprintf(app_dir, sizeof(app_dir), "%s/wsap_term", runtime);
    assert(dn > 0 && (size_t)dn < sizeof(drops_dir));
    assert(an > 0 && (size_t)an < sizeof(app_dir));
    assert(rmdir(drops_dir) == 0);
    assert(rmdir(app_dir) == 0);
    assert(rmdir(runtime) == 0);
    return 0;
}
