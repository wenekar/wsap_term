#include "bench.h"
#include "app/style.h"
#include <wui_tk/color.h>
#include <wui_tk/css.h>
#include <wui_tk/damage.h>
#include <wui_tk/font.h>
#include <wui_tk/geom.h>
#include <wui_tk/render.h>
#include <wui_tk/scene.h>
#include <wui_tk/unicode.h>
#include <wui_tk/view.h>

#include <string.h>

static void bench_text(void)
{
    static const struct { const char *name, *text; } cases[] = {
        { "text/ascii", "File Edit View Terminal Tabs Help Configuration Options Preferences" },
        { "text/mixed", "Türkçe: İstanbul — αβγ 日本語 🚀 mixed utf-8" },
    };
    volatile int sink = 0;
    for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
        size_t len = strlen(cases[c].text);
        wui_tk_str s = wui_tk_str_from(cases[c].text, len);
        BENCH_RUN(cases[c].name, 100000, {
            for (int i = 0; i < 100000; i++)
                sink += wui_tk_utf8_run_cells(s);
        });
    }
    (void)sink;
}

static void bench_css(void)
{
    /* The app gives every window its own sheet: the UI core rules and the
       app rules. The probe classes below are app classes, so this context
       needs the same sheet. */
    const wui_tk_css_sheet *sheet = app_style_sheet();
    wui_tk_style_context context;
    wui_tk_style_context_init(&context);
    wui_tk_style_context_set_sheet(&context, sheet);
    const char *classes[] = { "tab", "tab active", "tab-close", "scrollbar-thumb",
                              "menu-item", "menu-label", "tooltip", "unknown-class" };
    BENCH_RUN("css/resolve", 50000, {
        for (int i = 0; i < 50000; i++) {
            wui_tk_css_style style = wui_tk_style_context_style(&context,
                classes[i % 8], i & 1 ? WUI_TK_CSS_PSEUDO_HOVER : WUI_TK_CSS_PSEUDO_NONE);
            __asm__ volatile("" : : "m"(style) : "memory");
        }
    });
    wui_tk_style_context_destroy(&context);
}

static void bench_scene(void)
{
    wui_tk_scene scene = {0};
    wui_tk_damage_tracker tracker = {0};
    wui_tk_damage damage;
    char owners[16];
    wui_tk_scene_reset(&scene, wui_tk_rect2f_make(0, 0, 0, 0));
    for (int i = 0; i < 16; i++) {
        wui_tk_rect2i bounds = wui_tk_rect2i_make(0, 0, 50, 30);
        wui_tk_scene_begin_node(&scene, &owners[i], wui_tk_vec2i_make(i * 50, 0));
        wui_tk_scene_push_clip_px(&scene, bounds);
        wui_tk_scene_add_rect_px(&scene, bounds, wui_tk_color_from_argb32(0xFF1E1E2E));
        wui_tk_scene_add_blend_rect_px(&scene, bounds,
                                       wui_tk_color_from_argb32(0xFF89B4FA), 128);
        wui_tk_scene_add_grid_text_px(
            &scene, bounds,
            (wui_tk_grid_text_style){ .advance = 8, .cell_h = 16 },
            wui_tk_color_from_argb32(0xFFCDD6F4), wui_tk_str_from("TabTitle", 8));
        wui_tk_scene_pop_clip_px(&scene);
        wui_tk_scene_end_scope(&scene);
    }
    BENCH_RUN("scene/damage", 25000, {
        for (int i = 0; i < 25000; i++)
            wui_tk_damage_track(&tracker, &scene, &damage);
    });
    wui_tk_damage_tracker_destroy(&tracker);
    wui_tk_scene_destroy(&scene);
}

static void bench_layout(void)
{
    wui_tk_box root, rows[16];
    struct wui_tk_widget children[64];
    wui_tk_css_sheet sheet = {0};
    assert(wui_tk_css_parse(&sheet,
                            WUI_TK_LIT(".bench-root { gap: 4px; padding: 8px; }"
                                       ".bench-row { gap: 2px; }")) == WUI_TK_OK);
    wui_tk_box_init(&root);
    wui_tk_box_set_direction(&root, WUI_TK_BOX_COLUMN);
    wui_tk_widget_set_style_identity(&root.widget, "bench-root", NULL, "box");
    for (int r = 0; r < 16; r++) {
        wui_tk_box_init(&rows[r]);
        wui_tk_box_set_direction(&rows[r], WUI_TK_BOX_ROW);
        wui_tk_widget_set_style_identity(&rows[r].widget, "bench-row", NULL, "box");
        wui_tk_widget_add_child(&root.widget, &rows[r].widget);
        for (int c = 0; c < 4; c++) {
            struct wui_tk_widget *child = &children[r * 4 + c];
            wui_tk_widget_init(child, NULL, NULL);
            wui_tk_widget_set_fixed_size(child, (wui_tk_vec2i){ .x = 80, .y = 24 });
            wui_tk_widget_add_child(&rows[r].widget, child);
        }
    }
    wui_tk_rect2i bounds = { .width = 1024, .height = 768 };
    wui_tk_surface surface = {0};
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_sheet(&surface, &sheet);
    wui_tk_surface_set_root(&surface, &root.widget);
    wui_tk_surface_resize(&surface, wui_tk_rect2i_size(bounds));
    /* The public path adds the invalidate call and the bounds test of place to
     * each iteration. A comparison with a build that calls the tree layout
     * function once measures those calls too. */
    BENCH_RUN("layout/16x4", 1000, {
        for (int i = 0; i < 1000; i++) {
            wui_tk_widget_measure(&root.widget,
                                  (wui_tk_constraints){ .max = wui_tk_rect2i_size(bounds) });
            wui_tk_widget_invalidate_flags(&root.widget, WUI_TK_WIDGET_INVALIDATE_LAYOUT);
            wui_tk_widget_place(&root.widget, bounds);
        }
    });
    wui_tk_surface_destroy(&surface);
    wui_tk_widget_destroy(&root.widget);
    wui_tk_css_sheet_destroy(&sheet);
}

static void bench_blend(void)
{
    wui_tk_vec2i size = { .x = 1920, .y = 1080 };
    uint32_t *pixels = calloc((size_t)size.x * size.y, sizeof(*pixels));
    if (!pixels)
        exit(EXIT_FAILURE);
    wui_tk_scene scene = {0};
    wui_tk_scene_reset(&scene, wui_tk_rect2f_make(0, 0, 0, 0));
    for (int i = 0; i < 10; i++)
        wui_tk_scene_add_blend_rect_px(
            &scene, wui_tk_rect2i_make(100 + i * 50, 50 + i * 30, 800, 400),
            wui_tk_color_from_argb32(0xFF89B4FA), 128);
    if (!wui_tk_scene_is_valid(&scene))
        exit(EXIT_FAILURE);
    BENCH_RUN("paint/blend", 1, {
        wui_tk_grid_font paint_font = {0};
        wui_tk_render_scene_cpu_clipped(
            &scene, NULL, &paint_font,
            pixels, size.x, size.y, size.x, wui_tk_rect2i_make(0, 0, 0, 0));
    });
    wui_tk_scene_destroy(&scene);
    free(pixels);
}

int main(void)
{
    bench_text();
    bench_css();
    bench_scene();
    bench_layout();
    bench_blend();
    return 0;
}
