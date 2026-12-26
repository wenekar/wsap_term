#ifndef APP_H
#define APP_H

#include <stdbool.h>

#include <wui_tk/geom.h>
#include <wui_tk/gpu.h>
#include <wui_tk/host_yasl.h>
#include <wui_tk/look.h>
#include <wui_tk/render.h>

#include "app/config/config.h"
#include "app/stats.h"
#include "app/tabs/model.h"

struct app_runtime;

struct app {
    struct app_config config;
    /* The terminal palette: the configured palette with the `ansi` values of
     * the active theme applied. */
    struct wsap_vtcore_theme palette;
    char *config_path;
    struct yasl_loop *loop;
    wui_tk_font_session *fonts;
    wui_tk_renderer *renderer;
    wui_tk_gpu_native_handles gpu_handles;
    /* The frame state above render and wui_tk host for work that outlives one
     * window: scene capture, thumbnails, and the GPU idle release. It borrows
     * the renderer and the loop. */
    struct app_runtime *runtime;
    wui_tk_look look;
    wui_tk_yasl_host host;
    /* The tab table. It owns every terminal of the app. Windows hold tab
     * IDs. */
    struct app_tab_model tabs;
    struct app_stats stats;
    char **argv;
    uint32_t *cursor_px;
    size_t cursor_px_cap;
    uint64_t cursor_px_key;
    wui_tk_vec2i cursor_px_size;
    int argc;
    bool render_started;
};

struct app *app_create(int argc, char **argv, int *status);
/* Like app_create(), but it creates the GPU device right after it reads the
 * configuration. The driver load sets the peak RSS of startup, so the device
 * starts before the font system and the window are resident. Use it only when
 * a window opens next; app_create() leaves the device to the first window. */
struct app *app_create_gpu_first(int argc, char **argv, int *status);
void app_destroy(struct app *a);
int app_run(struct app *a);
/* Opens a terminal window. A nonzero tab is a tab of the app that no window
 * holds. The window holds it only on success. A zero tab starts a new
 * terminal in `cwd`. */
wui_tk_yasl_window *app_open_terminal(struct app *a, app_tab_id tab,
                                      const char *cwd, wui_tk_vec2i size);

/* Shows the settings window, and opens it when it is not open. */
void app_open_settings(struct app *a);

bool app_apply_config(struct app *a, const struct app_config *draft);
bool app_save_config(struct app *a, const struct app_config *draft,
                     const char *const *keys, size_t count);

bool app_watch_signals(struct app *a);

#endif
