#define _POSIX_C_SOURCE 200809L
#include "bench.h"
#include "app/style.h"
#include <wui_tk/css.h>
#include <wui_tk/damage.h>
#include <wui_tk/font.h>
#include <wui_tk/geom.h>
#include <wui_tk/render.h>
#include <wui_tk/scene.h>
#include <wui_tk/ui.h>
#include <wui_tk/view.h>
#include <wui_tk/widgets.h>

#include <errno.h>
#include <math.h>
#include <string.h>

static const struct { const char *name, *env; } scenarios[] = {
    { "idle", "UI_FRAME_BENCH_LIMIT_IDLE_US" },
    { "hover", "UI_FRAME_BENCH_LIMIT_HOVER_US" },
    { "tab-open", "UI_FRAME_BENCH_LIMIT_TAB_OPEN_US" },
    { "menu-20", "UI_FRAME_BENCH_LIMIT_MENU_20_US" },
};
enum { IDLE, HOVER, TAB_OPEN, MENU, SCENARIO_COUNT = 4, WARMUP = 50 };

struct fixture {
    wui_tk_surface surface;
    struct wui_tk_widget root;
    wui_tk_tabbar tabbar;
    wui_tk_list list;
    wui_tk_scene scene;
    wui_tk_damage_tracker damage;
    wui_tk_tab_label tabs[51];
    char names[51][24];
    wui_tk_vec2i size;
    uint32_t *pixels;
    uint64_t now_ms;
};

static bool setup(struct fixture *f, int scenario)
{
    f->size = (wui_tk_vec2i){ .x = scenario == MENU ? 400 : 1920, .y = 600 };
    f->pixels = malloc((size_t)f->size.x * f->size.y * sizeof(*f->pixels));
    if (!f->pixels) return false;
    wui_tk_surface_init(&f->surface, NULL, NULL);
    wui_tk_surface_set_sheet(&f->surface, app_style_sheet());
    wui_tk_surface_set_scale(&f->surface, (wui_tk_css_scale_ctx){
        .dpi_scale = 1, .cell_w = 8, .cell_h = 16,
    });
    wui_tk_widget_init(&f->root, NULL, NULL);
    int n = scenario == MENU ? 20 : scenario == TAB_OPEN ? 51 : 12;
    for (int i = 0; i < n; i++) {
        snprintf(f->names[i], sizeof(f->names[i]),
                 scenario == MENU ? "Menu item %02d" : "tab%02d", i);
        f->tabs[i] = (wui_tk_tab_label){ .text = f->names[i], .active = i == 0 };
    }
    struct wui_tk_widget *child;
    if (scenario == MENU) {
        wui_tk_list_init(&f->list);
        child = wui_tk_list_widget(&f->list);
    } else {
        wui_tk_tabbar_init(&f->tabbar);
        child = wui_tk_tabbar_widget(&f->tabbar);
    }
    if (!wui_tk_widget_add_child(&f->root, child)) return false;
    if (scenario == MENU) {
        wui_tk_list_item items[20];
        for (int i = 0; i < 20; i++)
            items[i] = (wui_tk_list_item){ .label = f->names[i], .action = i };
        if (!wui_tk_list_set_items(&f->list, items, 20)) return false;
    } else {
        wui_tk_tabbar_set_tabs(&f->tabbar, f->tabs, scenario == TAB_OPEN ? 50 : 12);
    }
    if (!wui_tk_surface_set_root(&f->surface, &f->root)) return false;
    wui_tk_surface_resize(&f->surface, f->size);
    f->now_ms = 500;
    wui_tk_surface_tick(&f->surface, f->now_ms);
    return true;
}

static bool input(struct fixture *f, int scenario, int frame)
{
    if (scenario == HOVER) {
        wui_tk_rect2i tab;
        if (!wui_tk_tabbar_tab_rect(&f->tabbar, frame % 12, &tab)) return false;
        wui_tk_ui_event event = wui_tk_ui_event_pointer((wui_tk_pointer_event){
            .kind = WUI_TK_POINTER_MOTION,
            .pos = { .x = tab.x + tab.width / 2, .y = tab.y + tab.height / 2 },
        }, f->now_ms);
        return wui_tk_surface_dispatch(&f->surface, &event);
    }
    if (scenario == TAB_OPEN && frame % WUI_TK_TABBAR_RESIZE_ANIM_MS == 0) {
        if (frame) {
            if (!wui_tk_tabbar_remove_tab(&f->tabbar, 50)) return false;
            wui_tk_tabbar_set_tabs(&f->tabbar, f->tabs, 50);
            f->now_ms += 1000;
            wui_tk_surface_tick(&f->surface, f->now_ms);
            wui_tk_surface_prepare(&f->surface);
        }
        if (!wui_tk_tabbar_insert_tab(&f->tabbar, 50)) return false;
        wui_tk_tabbar_set_tabs(&f->tabbar, f->tabs, 51);
        wui_tk_surface_prepare(&f->surface);
        return wui_tk_tabbar_begin_open(&f->tabbar, 50, f->now_ms);
    }
    return true;
}

static bool run(int scenario, double *samples, int n)
{
    struct fixture f = {0};
    wui_tk_font_session *fonts = NULL;
    bool ok = false;
    if (wui_tk_font_new_session(&fonts) != WUI_TK_OK) goto done;
    if (!setup(&f, scenario)) goto done;
    for (int i = -WARMUP; i < n; i++) {
        if (!input(&f, scenario, i + WARMUP)) goto done;
        (void)wui_tk_surface_take_frame_request(&f.surface);
        uint64_t start = bench_now_ns();
        wui_tk_surface_tick(&f.surface, ++f.now_ms);
        if (wui_tk_scene_reset(&f.scene, wui_tk_rect2f_make(0, 0, 0, 0)) != WUI_TK_OK)
            goto done;
        if (wui_tk_surface_build_scene(&f.surface, &f.scene) != WUI_TK_OK || !f.scene.op_count ||
            !wui_tk_scene_is_valid(&f.scene)) goto done;
        wui_tk_damage damage;
        wui_tk_damage_track(&f.damage, &f.scene, &damage);
        wui_tk_grid_font paint_font = {0};
        wui_tk_render_scene_cpu_clipped(
            &f.scene, fonts, &paint_font,
            f.pixels, f.size.x, f.size.y, f.size.x, wui_tk_rect2i_make(0, 0, 0, 0));
        uint64_t elapsed = bench_now_ns() - start;
        if (i >= 0) samples[i] = (double)elapsed * 1e-3;
    }
    ok = true;
done:
    wui_tk_surface_destroy(&f.surface);
    wui_tk_widget_destroy(&f.root);
    wui_tk_scene_destroy(&f.scene);
    wui_tk_damage_tracker_destroy(&f.damage);
    wui_tk_font_done_session(fonts);
    free(f.pixels);
    return ok;
}

static double number(const char *text, double max)
{
    char *end;
    errno = 0;
    double value = strtod(text, &end);
    if (errno || !*text || *end || !isfinite(value) || value <= 0 || value > max) {
        fprintf(stderr, "ui-frame-bench: invalid number: %s\n", text);
        exit(2);
    }
    return value;
}

static int frame_count(const char *text)
{
    double n = number(text, 1000000);
    if (n != (int)n) {
        fprintf(stderr, "ui-frame-bench: frames must be an integer\n");
        exit(2);
    }
    return (int)n;
}

static void usage(void)
{
    fprintf(stderr, "usage: ui-frame-bench [--frames N] [--limit SCENARIO=US]...\n");
    for (int s = 0; s < SCENARIO_COUNT; s++)
        fprintf(stderr, "%s%s", s ? ", " : "scenarios: ", scenarios[s].name);
    fputc('\n', stderr);
    exit(2);
}

int main(int argc, char **argv)
{
    const char *env = getenv("UI_FRAME_BENCH_FRAMES");
    int frames = env && *env ? frame_count(env) : 5000;
    double limits[SCENARIO_COUNT] = {0};
    if (getenv("UI_FRAME_BENCH_LIMIT_TAB_OPEN_50_US")) {
        fprintf(stderr, "use UI_FRAME_BENCH_LIMIT_TAB_OPEN_US\n");
        return 2;
    }
    for (int s = 0; s < SCENARIO_COUNT; s++) {
        env = getenv(scenarios[s].env);
        if (env && *env) limits[s] = number(env, INFINITY);
    }
    for (int i = 1; i < argc; i++) {
        if (i + 1 >= argc) usage();
        const char *option = argv[i], *value = argv[++i];
        if (!strcmp(option, "--frames")) {
            frames = frame_count(value);
        } else if (!strcmp(option, "--limit")) {
            const char *eq = strchr(value, '=');
            int s = 0;
            for (; eq && s < SCENARIO_COUNT; s++)
                if ((size_t)(eq - value) == strlen(scenarios[s].name) &&
                    !strncmp(value, scenarios[s].name, (size_t)(eq - value))) break;
            if (!eq || s == SCENARIO_COUNT) usage();
            limits[s] = number(eq + 1, INFINITY);
        } else {
            usage();
        }
    }
    double *samples = malloc((size_t)frames * sizeof(*samples));
    if (!samples)
        return 2;
    int result = 0;
    for (int s = 0; s < SCENARIO_COUNT; s++) {
        if (!run(s, samples, frames)) {
            fprintf(stderr, "%s: frame failed\n", scenarios[s].name);
            result = 2;
            break;
        }
        struct bench_stats st = bench_stats(samples, frames);
        printf("%-10s median %.2f us | p99 %.2f us | max %.2f us", scenarios[s].name,
               st.median, st.p99, st.max);
        if (limits[s]) {
            bool pass = st.median <= limits[s];
            printf(" | limit %g us: %s", limits[s], pass ? "PASS" : "FAIL");
            if (!pass) result = 1;
        }
        putchar('\n');
    }
    free(samples);
    return result;
}
