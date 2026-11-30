#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <wui_tk/audit.h>
#include <wui_tk/color.h>
#include <wui_tk/css.h>
#include <wui_tk/geom.h>
#include <wui_tk/platform.h>
#include <wui_tk/scene.h>
#include <wui_tk/str.h>
#include <wui_tk/view.h>
#include <wui_tk/widgets.h>
#include "app/style.h"

static uint32_t pixels[400 * 300];

struct fixture {
    wui_tk_surface surface;
    wui_tk_widget root;
    wui_tk_tab_preview card;
    wui_tk_css_sheet sheet;
    wui_tk_scene scene;
    wui_tk_image_ref image;
    char title[32];
    int tabs;
    int captures;
    int last_width;
    int last_max_height;
    int rows_extra;
    bool unchanged;
};

static bool capture(void *userdata, int index, int width, int max_height,
                    bool dragging, const char **title,
                    const wui_tk_image_ref **image)
{
    (void)dragging;
    struct fixture *f = userdata;
    if (index < 0 || index >= f->tabs)
        return false;
    f->captures++;
    f->last_width = width;
    f->last_max_height = max_height;
    snprintf(f->title, sizeof(f->title), "tab %d", index);
    *title = f->title;
    if (max_height <= 0) {
        f->image = (wui_tk_image_ref){0};
        *image = NULL;
        return true;
    }
    int img_w = width;
    int img_h = img_w / 2 + f->rows_extra;
    if (img_h > max_height) {
        img_w = img_h > 0 ? img_w * max_height / img_h : 0;
        img_h = max_height;
    }
    if (img_w <= 0 || img_h <= 0) {
        f->image = (wui_tk_image_ref){0};
        *image = NULL;
        return true;
    }
    f->image = (wui_tk_image_ref){
        .pixels = pixels,
        .size = wui_tk_vec2i_make(img_w, img_h),
        .gen = f->unchanged ? f->image.gen : (uint64_t)f->captures,
    };
    *image = &f->image;
    return true;
}

static void setup(struct fixture *f, const char *css)
{
    *f = (struct fixture){ .tabs = 4 };
    if (css)
        assert(wui_tk_css_parse(&f->sheet, wui_tk_cstr(css)) == WUI_TK_OK);
    wui_tk_widget_init(&f->root, NULL, NULL);
    wui_tk_tab_preview_init(&f->card);
    wui_tk_tab_preview_set_source(&f->card, &(wui_tk_tab_preview_source){
        .capture = capture, .userdata = f,
    });
    assert(wui_tk_widget_add_child(&f->root, wui_tk_tab_preview_widget(&f->card)));
    wui_tk_surface_set_sheet(&f->surface, css ? &f->sheet : app_style_sheet());
    wui_tk_surface_set_scale(&f->surface, (wui_tk_css_scale_ctx){
        .dpi_scale = 1, .cell_w = 8, .cell_h = 16,
    });
    wui_tk_surface_set_root(&f->surface, &f->root);
    wui_tk_surface_resize(&f->surface, (wui_tk_vec2i){ .x = 400, .y = 300 });
    wui_tk_surface_prepare(&f->surface);
}

static void teardown(struct fixture *f)
{
    wui_tk_surface_destroy(&f->surface);
    wui_tk_widget_destroy(&f->root);
    wui_tk_scene_destroy(&f->scene);
    wui_tk_css_sheet_destroy(&f->sheet);
}

static void tick(struct fixture *f, uint64_t now_ms)
{
    wui_tk_surface_tick(&f->surface, now_ms);
    wui_tk_surface_prepare(&f->surface);
}

static wui_tk_rect2i bounds(struct fixture *f)
{
    return wui_tk_tab_preview_widget(&f->card)->bounds;
}

static const wui_tk_debug_part_item *find_part(const wui_tk_debug_parts *parts,
                                             const char *name)
{
    for (int i = 0; i < parts->n; i++)
        if (!strcmp(parts->items[i].name, name))
            return &parts->items[i];
    return NULL;
}

static const wui_tk_scene_op *find_op(const wui_tk_scene *s,
                                      wui_tk_scene_op_kind kind)
{
    for (uint32_t i = 0; i < s->op_count; i++)
        if (s->ops[i].kind == kind)
            return &s->ops[i];
    return NULL;
}

static const wui_tk_rect2i TAB0 = { .x = 10, .width = 150, .height = 30 };
static const wui_tk_rect2i TAB1 = { .x = 170, .width = 150, .height = 30 };

static void hover_shows_card_below_tab_after_delay_test(void)
{
    struct fixture f;
    setup(&f, ".tab-preview { width: 120px; padding: 4px; gap: 2px; }");
    wui_tk_tab_preview_hover(&f.card, 0, TAB0);
    tick(&f, 1000);
    assert(!wui_tk_tab_preview_is_visible(&f.card));
    uint64_t due = wui_tk_surface_next_deadline(&f.surface);
    assert(due > 1000);
    tick(&f, due - 1);
    assert(!wui_tk_tab_preview_is_visible(&f.card) && f.captures == 0);
    tick(&f, due);
    assert(wui_tk_tab_preview_is_visible(&f.card));
    assert(f.last_width == wui_tk_tab_preview_image_width(&f.card, false));
    assert(f.last_width >= 100 && f.last_width <= 112);

    wui_tk_rect2i b = bounds(&f);
    assert(b.y >= wui_tk_rect2i_end(TAB0).y && b.x == TAB0.x);
    assert(b.width == 120);

    assert(wui_tk_surface_build_scene(&f.surface, &f.scene) == WUI_TK_OK);
    const wui_tk_scene_op *image = find_op(&f.scene, WUI_TK_OP_IMAGE);
    const wui_tk_image_ref *src = image ? wui_tk_scene_op_cpu_image(&f.scene, image) : NULL;
    assert(image && src && src->pixels == f.image.pixels);
    assert(wui_tk_vec2i_eq(src->size, f.image.size));
    wui_tk_debug_parts parts = {0};
    wui_tk_debug_collect_parts(wui_tk_tab_preview_widget(&f.card), &parts);
    const wui_tk_debug_part_item *title = find_part(&parts, "title");
    const wui_tk_debug_part_item *pic = find_part(&parts, "image");
    assert(title && pic && !strcmp(title->text, "tab 0"));
    assert(wui_tk_rect2i_end(title->rect).y <= pic->rect.y);
    assert(wui_tk_vec2i_eq(wui_tk_rect2i_pos(pic->rect),
                           wui_tk_vec2i_make(image->bounds_px.x, image->bounds_px.y)));
    assert(wui_tk_rect2i_eq(wui_tk_rect2i_intersect(b, pic->rect), pic->rect));
    wui_tk_debug_parts_free(&parts);
    wui_tk_debug_view view = {
        .root = &f.root, .scene = &f.scene, .surface = &f.surface,
    };
    assert(wui_tk_debug_lint_scene(&view, NULL, 0) == 0);

    wui_tk_tab_preview_hover(&f.card, -1, (wui_tk_rect2i){0});
    assert(!wui_tk_tab_preview_is_visible(&f.card));
    tick(&f, due + 10);
    assert(wui_tk_surface_next_deadline(&f.surface) == 0);
    assert(wui_tk_surface_build_scene(&f.surface, &f.scene) == WUI_TK_OK);
    assert(!find_op(&f.scene, WUI_TK_OP_IMAGE));
    teardown(&f);
}

static void shown_card_follows_hover_and_refreshes_test(void)
{
    struct fixture f;
    setup(&f, NULL);
    wui_tk_tab_preview_hover(&f.card, 0, TAB0);
    tick(&f, 1000);
    tick(&f, wui_tk_surface_next_deadline(&f.surface));
    assert(wui_tk_tab_preview_is_visible(&f.card) && f.captures == 1);

    wui_tk_tab_preview_hover(&f.card, 1, TAB1);
    wui_tk_surface_prepare(&f.surface);
    assert(f.captures == 2 && !strcmp(f.title, "tab 1"));
    assert(bounds(&f).y >= wui_tk_rect2i_end(TAB1).y);

    uint64_t now = 3000;
    tick(&f, now);
    int captures = f.captures;
    uint64_t refresh = wui_tk_surface_next_deadline(&f.surface);
    assert(refresh > now);
    tick(&f, refresh - 1);
    assert(f.captures == captures);
    tick(&f, refresh);
    assert(f.captures == captures + 1);

    f.tabs = 1;
    tick(&f, wui_tk_surface_next_deadline(&f.surface));
    assert(!wui_tk_tab_preview_is_visible(&f.card));
    teardown(&f);
}

static void suppress_lasts_until_pointer_leaves_tabs_test(void)
{
    struct fixture f;
    setup(&f, NULL);
    wui_tk_tab_preview_hover(&f.card, 0, TAB0);
    wui_tk_tab_preview_suppress(&f.card);
    wui_tk_tab_preview_hover(&f.card, 1, TAB1);
    tick(&f, 1000);
    tick(&f, 5000);
    assert(!wui_tk_tab_preview_is_visible(&f.card) && f.captures == 0);

    wui_tk_tab_preview_hover(&f.card, -1, (wui_tk_rect2i){0});
    wui_tk_tab_preview_hover(&f.card, 1, TAB1);
    tick(&f, 6000);
    tick(&f, wui_tk_surface_next_deadline(&f.surface));
    assert(wui_tk_tab_preview_is_visible(&f.card));
    teardown(&f);
}

static void dragged_card_follows_pointer_inside_surface_test(void)
{
    struct fixture f;
    setup(&f, ".tab-preview.dragging { width: 100px; }");
    wui_tk_tab_preview_follow(&f.card, 2, (wui_tk_vec2i){ .x = 200, .y = 150 });
    wui_tk_surface_prepare(&f.surface);
    assert(wui_tk_tab_preview_is_visible(&f.card));
    wui_tk_rect2i b = bounds(&f);
    assert(b.width == 100);
    assert(b.x + b.width / 2 == 200 && b.y + b.height / 2 == 150);

    wui_tk_tab_preview_follow(&f.card, 2, (wui_tk_vec2i){ .x = 395, .y = 295 });
    wui_tk_surface_prepare(&f.surface);
    b = bounds(&f);
    assert(b.x >= 0 && b.y >= 0);
    assert(wui_tk_rect2i_end(b).x <= 400 && wui_tk_rect2i_end(b).y <= 300);

    wui_tk_tab_preview_hover(&f.card, 0, TAB0);
    assert(f.title[4] == '2');
    teardown(&f);
}

static void hover_picture_is_larger_than_drag_picture_test(void)
{
    struct fixture f;
    setup(&f, NULL);
    int hover = wui_tk_tab_preview_image_width(&f.card, false);
    int drag = wui_tk_tab_preview_image_width(&f.card, true);
    assert(hover > drag && drag > 0);
    teardown(&f);
}

static bool has_text_color(const wui_tk_scene *s, uint32_t color)
{
    for (uint32_t i = 0; i < s->op_count; i++)
        if (s->ops[i].kind == WUI_TK_OP_GRID_TEXT &&
            wui_tk_color_to_argb32(s->ops[i].color0) == color)
            return true;
    return false;
}

static void restyled_sheet_updates_card_and_title_test(void)
{
    struct fixture f;
    setup(&f, ".tab-preview { width: 120px; }");
    wui_tk_tab_preview_hover(&f.card, 0, TAB0);
    tick(&f, 1000);
    tick(&f, wui_tk_surface_next_deadline(&f.surface));
    assert(wui_tk_tab_preview_is_visible(&f.card) && bounds(&f).width == 120);
    int before = wui_tk_tab_preview_image_width(&f.card, false);

    wui_tk_css_sheet_clear(&f.sheet);
    assert(wui_tk_css_parse(&f.sheet,
                            WUI_TK_LIT(".tab-preview { width: 200px; } "
                                       ".tab-preview.dragging { width: 90px; } "
                                       ".tab-preview-title { color: #112233; }")) == WUI_TK_OK);
    wui_tk_surface_set_sheet(&f.surface, &f.sheet);
    wui_tk_surface_prepare(&f.surface);
    assert(wui_tk_tab_preview_is_visible(&f.card) && bounds(&f).width == 200);
    assert(wui_tk_tab_preview_image_width(&f.card, false) > before);

    assert(wui_tk_surface_build_scene(&f.surface, &f.scene) == WUI_TK_OK);
    assert(has_text_color(&f.scene, 0xff112233u));

    wui_tk_tab_preview_follow(&f.card, 1, (wui_tk_vec2i){ .x = 200, .y = 150 });
    wui_tk_surface_prepare(&f.surface);
    assert(bounds(&f).width == 90);
    teardown(&f);
}

enum card_dirty {
    CARD_CLEAN = 0,
    CARD_MEASURE,
};

/* The layout state of the card, as the inspector reports it. */
static enum card_dirty card_dirty(struct fixture *f)
{
    wui_tk_json_writer j = {0};
    wui_tk_debug_view view = {
        .root = &f->root, .surface = &f->surface, .scene = &f->scene,
    };
    wui_tk_debug_write_widget(&j, &view, wui_tk_tab_preview_widget(&f->card));
    char *dump = wui_tk_json_take(&j, NULL);
    const char *flags = dump ? strstr(dump, "\"dirty\":[") : NULL;
    assert(flags);
    flags += strlen("\"dirty\":[");
    const char *end = strchr(flags, ']');
    assert(end);
    enum card_dirty dirty = CARD_CLEAN;
    for (const char *p = flags; p + 7 < end; p++)
        if (!strncmp(p, "measure", 7))
            dirty = CARD_MEASURE;
    free(dump);
    return dirty;
}

static void unchanged_refresh_requests_no_redraw_test(void)
{
    struct fixture f;
    setup(&f, NULL);
    wui_tk_tab_preview_hover(&f.card, 0, TAB0);
    tick(&f, 1000);
    tick(&f, wui_tk_surface_next_deadline(&f.surface));
    assert(wui_tk_tab_preview_is_visible(&f.card));
    assert(wui_tk_surface_build_scene(&f.surface, &f.scene) == WUI_TK_OK);

    /* A poll that finds the same picture and the same title keeps the same
     * scene. */
    f.unchanged = true;
    int captures = f.captures;
    uint64_t gen = f.image.gen;
    tick(&f, wui_tk_surface_next_deadline(&f.surface));
    assert(f.captures == captures + 1);
    assert(card_dirty(&f) == CARD_CLEAN);
    assert(f.image.gen == gen);

    /* A new picture of the same size repaints the card, and only that. */
    f.unchanged = false;
    tick(&f, wui_tk_surface_next_deadline(&f.surface));
    assert(f.captures == captures + 2);
    assert(card_dirty(&f) == CARD_CLEAN);
    assert(wui_tk_surface_build_scene(&f.surface, &f.scene) == WUI_TK_OK);
    const wui_tk_scene_op *image = find_op(&f.scene, WUI_TK_OP_IMAGE);
    const wui_tk_image_ref *src = image ? wui_tk_scene_op_cpu_image(&f.scene, image) : NULL;
    assert(image && src && src->gen == (uint64_t)f.captures);

    /* A taller picture relayouts the card. */
    assert(wui_tk_surface_build_scene(&f.surface, &f.scene) == WUI_TK_OK);
    wui_tk_rect2i was = bounds(&f);
    f.rows_extra = 8;
    wui_tk_surface_tick(&f.surface, wui_tk_surface_next_deadline(&f.surface));
    assert(card_dirty(&f) == CARD_MEASURE);
    wui_tk_surface_prepare(&f.surface);
    assert(bounds(&f).height == was.height + 8);
    teardown(&f);
}

static void assert_lint_clean(struct fixture *f)
{
    assert(wui_tk_surface_build_scene(&f->surface, &f->scene) == WUI_TK_OK);
    wui_tk_debug_view view = {
        .root = &f->root, .scene = &f->scene, .surface = &f->surface,
    };
    assert(wui_tk_debug_lint_scene(&view, NULL, 0) == 0);
}

static void short_window_hides_too_small_preview_and_shows_title_only_test(void)
{
    struct fixture f;
    setup(&f, ".tab-preview { width: 200px; padding: 4px; gap: 6px; border: 1px solid #444; }");
    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 400, .y = 60 });
    wui_tk_surface_prepare(&f.surface);

    wui_tk_tab_preview_hover(&f.card, 0, TAB0);
    tick(&f, 1000);
    tick(&f, wui_tk_surface_next_deadline(&f.surface));
    assert(!wui_tk_tab_preview_is_visible(&f.card));
    assert(f.captures == 0);
    assert(wui_tk_rect2i_is_empty(bounds(&f)));
    assert_lint_clean(&f);
    assert(!find_op(&f.scene, WUI_TK_OP_IMAGE));
    assert(!find_op(&f.scene, WUI_TK_OP_GRID_TEXT));

    /* Growing enough for the title row shows a title-only card below TAB0. */
    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 400, .y = 66 });
    wui_tk_surface_prepare(&f.surface);
    assert(wui_tk_tab_preview_is_visible(&f.card));
    assert(f.last_max_height == 0);
    wui_tk_rect2i b = bounds(&f);
    assert(b.y >= wui_tk_rect2i_end(TAB0).y);
    assert(wui_tk_rect2i_end(b).y <= 66);
    assert_lint_clean(&f);
    assert(!find_op(&f.scene, WUI_TK_OP_IMAGE));
    wui_tk_debug_parts parts = {0};
    wui_tk_debug_collect_parts(wui_tk_tab_preview_widget(&f.card), &parts);
    assert(find_part(&parts, "title") && !find_part(&parts, "image"));
    wui_tk_debug_parts_free(&parts);

    /* Shrinking below the title card height hides the shown card. */
    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 400, .y = 60 });
    wui_tk_surface_prepare(&f.surface);
    assert(!wui_tk_tab_preview_is_visible(&f.card));
    assert(wui_tk_rect2i_is_empty(bounds(&f)));
    assert_lint_clean(&f);
    teardown(&f);
}

static void height_constrained_window_narrows_and_resizes_test(void)
{
    struct fixture f;
    setup(&f, ".tab-preview { width: 200px; padding: 4px; gap: 6px; border: 1px solid #444; }");
    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 400, .y = 120 });
    wui_tk_surface_prepare(&f.surface);

    wui_tk_tab_preview_hover(&f.card, 0, TAB0);
    tick(&f, 1000);
    tick(&f, wui_tk_surface_next_deadline(&f.surface));
    assert(wui_tk_tab_preview_is_visible(&f.card));
    assert(f.last_max_height == 52);
    assert(f.image.size.y > 0 && f.image.size.y <= 52);
    wui_tk_rect2i b = bounds(&f);
    assert(b.y >= wui_tk_rect2i_end(TAB0).y && wui_tk_rect2i_end(b).y <= 120);
    assert(wui_tk_rect2i_end(b).x <= 400);
    assert_lint_clean(&f);
    assert(find_op(&f.scene, WUI_TK_OP_IMAGE));

    /* Narrowing width clamps the card cleanly inside the viewport. */
    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 100, .y = 120 });
    wui_tk_surface_prepare(&f.surface);
    assert(wui_tk_tab_preview_is_visible(&f.card));
    b = bounds(&f);
    assert(b.width <= 100 && wui_tk_rect2i_end(b).x <= 100);
    assert(wui_tk_tab_preview_image_width(&f.card, false) <= 90);
    assert_lint_clean(&f);

    /* Growing gives back full image dimensions. */
    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 400, .y = 300 });
    wui_tk_surface_prepare(&f.surface);
    assert(wui_tk_tab_preview_is_visible(&f.card));
    assert(f.last_max_height > 52);
    assert(f.image.size.y > 52);
    b = bounds(&f);
    assert(b.width == 200 && b.y >= wui_tk_rect2i_end(TAB0).y);
    assert(wui_tk_rect2i_end(b).y <= 300);
    assert_lint_clean(&f);

    /* Shrinking to title-only height drops the image without covering TAB0. */
    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 400, .y = 64 });
    wui_tk_surface_prepare(&f.surface);
    assert(wui_tk_tab_preview_is_visible(&f.card));
    b = bounds(&f);
    assert(b.y >= wui_tk_rect2i_end(TAB0).y && wui_tk_rect2i_end(b).y <= 64);
    assert_lint_clean(&f);
    assert(!find_op(&f.scene, WUI_TK_OP_IMAGE));

    /* Shrinking too narrow for chrome hides the preview and growing restores it. */
    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 10, .y = 120 });
    wui_tk_surface_prepare(&f.surface);
    assert(!wui_tk_tab_preview_is_visible(&f.card));
    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 400, .y = 300 });
    wui_tk_surface_prepare(&f.surface);
    assert(wui_tk_tab_preview_is_visible(&f.card));
    assert_lint_clean(&f);
    teardown(&f);
}

static void style_scale_change_recomputes_budget_test(void)
{
    struct fixture f;
    setup(&f, ".tab-preview { width: 200px; padding: 4px; gap: 6px; border: 1px solid #444; }");
    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 400, .y = 80 });
    wui_tk_surface_prepare(&f.surface);

    wui_tk_tab_preview_hover(&f.card, 0, TAB0);
    tick(&f, 1000);
    tick(&f, wui_tk_surface_next_deadline(&f.surface));
    assert(wui_tk_tab_preview_is_visible(&f.card));

    /* At 2x scale the title card no longer fits below TAB0 inside 80px. */
    wui_tk_surface_set_scale(&f.surface, (wui_tk_css_scale_ctx){
        .dpi_scale = 2, .cell_w = 16, .cell_h = 32,
    });
    wui_tk_surface_prepare(&f.surface);
    assert(!wui_tk_tab_preview_is_visible(&f.card));
    assert_lint_clean(&f);

    /* Restoring 1x scale reveals the preview again without covering TAB0. */
    wui_tk_surface_set_scale(&f.surface, (wui_tk_css_scale_ctx){
        .dpi_scale = 1, .cell_w = 8, .cell_h = 16,
    });
    wui_tk_surface_prepare(&f.surface);
    assert(wui_tk_tab_preview_is_visible(&f.card));
    wui_tk_rect2i b = bounds(&f);
    assert(b.y >= wui_tk_rect2i_end(TAB0).y && wui_tk_rect2i_end(b).y <= 80);
    assert_lint_clean(&f);
    teardown(&f);
}

static void short_window_drag_budget_test(void)
{
    struct fixture f;
    setup(&f, ".tab-preview { width: 200px; padding: 4px; gap: 6px; border: 1px solid #444; }");
    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 400, .y = 80 });
    wui_tk_surface_prepare(&f.surface);

    wui_tk_tab_preview_follow(&f.card, 0, (wui_tk_vec2i){ .x = 200, .y = 40 });
    wui_tk_surface_prepare(&f.surface);
    assert(wui_tk_tab_preview_is_visible(&f.card));
    wui_tk_rect2i b = bounds(&f);
    assert(b.y >= 0 && wui_tk_rect2i_end(b).y <= 80);
    assert_lint_clean(&f);

    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 400, .y = 20 });
    wui_tk_surface_prepare(&f.surface);
    assert(!wui_tk_tab_preview_is_visible(&f.card));

    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 400, .y = 200 });
    wui_tk_surface_prepare(&f.surface);
    assert(wui_tk_tab_preview_is_visible(&f.card));
    b = bounds(&f);
    assert(b.y >= 0 && wui_tk_rect2i_end(b).y <= 200);
    assert_lint_clean(&f);
    teardown(&f);
}

static bool capture_oversized(void *userdata, int index, int width,
                              int max_height, bool dragging,
                              const char **title,
                              const wui_tk_image_ref **image)
{
    (void)index;
    (void)max_height;
    (void)dragging;
    struct fixture *f = userdata;
    f->captures++;
    snprintf(f->title, sizeof(f->title), "oversized");
    f->image = (wui_tk_image_ref){
        .pixels = pixels,
        .size = wui_tk_vec2i_make(width, 200),
        .gen = (uint64_t)f->captures,
    };
    *title = f->title;
    *image = &f->image;
    return true;
}

static void bottom_anchor_flips_above_within_budget_test(void)
{
    struct fixture f;
    setup(&f, ".tab-preview { width: 200px; padding: 4px; gap: 6px; border: 1px solid #444; }");
    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 400, .y = 120 });
    wui_tk_surface_prepare(&f.surface);

    wui_tk_rect2i bottom_tab = { .x = 10, .y = 90, .width = 150, .height = 30 };
    wui_tk_tab_preview_hover(&f.card, 0, bottom_tab);
    tick(&f, 1000);
    tick(&f, wui_tk_surface_next_deadline(&f.surface));
    assert(wui_tk_tab_preview_is_visible(&f.card));
    assert(f.last_max_height == 52);
    wui_tk_rect2i b = bounds(&f);
    assert(b.y >= 0 && wui_tk_rect2i_end(b).y <= bottom_tab.y);
    assert_lint_clean(&f);

    /* Moving anchor into a shorter bottom window leaves too little room above. */
    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 400, .y = 50 });
    bottom_tab.y = 20;
    wui_tk_tab_preview_hover(&f.card, 0, bottom_tab);
    wui_tk_surface_prepare(&f.surface);
    assert(!wui_tk_tab_preview_is_visible(&f.card));
    teardown(&f);
}

static void oversized_source_image_is_dropped_test(void)
{
    struct fixture f;
    setup(&f, ".tab-preview { width: 200px; padding: 4px; gap: 6px; border: 1px solid #444; }");
    wui_tk_tab_preview_set_source(&f.card, &(wui_tk_tab_preview_source){
        .capture = capture_oversized, .userdata = &f,
    });
    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 400, .y = 120 });
    wui_tk_surface_prepare(&f.surface);

    wui_tk_tab_preview_hover(&f.card, 0, TAB0);
    tick(&f, 1000);
    tick(&f, wui_tk_surface_next_deadline(&f.surface));
    assert(wui_tk_tab_preview_is_visible(&f.card));
    wui_tk_rect2i b = bounds(&f);
    assert(b.y >= wui_tk_rect2i_end(TAB0).y && wui_tk_rect2i_end(b).y <= 120);
    assert_lint_clean(&f);
    assert(!find_op(&f.scene, WUI_TK_OP_IMAGE));
    teardown(&f);
}

static void hidden_for_size_transitions_test(void)
{
    struct fixture f;
    setup(&f, ".tab-preview { width: 120px; padding: 4px; gap: 2px; border: 1px solid #444; }");

    /* Switch hovered tab while hidden for tiny window, then grow back. */
    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 400, .y = 40 });
    wui_tk_surface_prepare(&f.surface);
    wui_tk_tab_preview_hover(&f.card, 0, TAB0);
    tick(&f, 1000);
    tick(&f, wui_tk_surface_next_deadline(&f.surface));
    assert(!wui_tk_tab_preview_is_visible(&f.card) && f.captures == 0);

    wui_tk_tab_preview_hover(&f.card, 1, TAB1);
    wui_tk_surface_prepare(&f.surface);
    assert(!wui_tk_tab_preview_is_visible(&f.card) && f.captures == 0);

    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 400, .y = 300 });
    wui_tk_surface_prepare(&f.surface);
    assert(wui_tk_tab_preview_is_visible(&f.card));
    assert(!strcmp(f.title, "tab 1"));
    assert(bounds(&f).x >= TAB1.x && bounds(&f).y >= wui_tk_rect2i_end(TAB1).y);
    assert_lint_clean(&f);

    /* Leaving tabs while hidden cancels restoration on later growth. */
    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 400, .y = 40 });
    wui_tk_surface_prepare(&f.surface);
    assert(!wui_tk_tab_preview_is_visible(&f.card));
    wui_tk_tab_preview_hover(&f.card, -1, (wui_tk_rect2i){0});
    int captures = f.captures;
    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 400, .y = 300 });
    wui_tk_surface_prepare(&f.surface);
    assert(!wui_tk_tab_preview_is_visible(&f.card) && f.captures == captures);

    /* A fresh hover after leaving restarts the normal show delay. */
    wui_tk_tab_preview_hover(&f.card, 0, TAB0);
    tick(&f, 3000);
    assert(!wui_tk_tab_preview_is_visible(&f.card));
    uint64_t due = wui_tk_surface_next_deadline(&f.surface);
    assert(due > 3000);
    tick(&f, due);
    assert(wui_tk_tab_preview_is_visible(&f.card) && !strcmp(f.title, "tab 0"));

    /* Suppressing while hidden keeps previews blocked after growing back. */
    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 400, .y = 40 });
    wui_tk_surface_prepare(&f.surface);
    assert(!wui_tk_tab_preview_is_visible(&f.card));
    wui_tk_tab_preview_suppress(&f.card);
    captures = f.captures;
    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 400, .y = 300 });
    wui_tk_surface_prepare(&f.surface);
    wui_tk_tab_preview_hover(&f.card, 1, TAB1);
    tick(&f, 5000);
    tick(&f, 7000);
    assert(!wui_tk_tab_preview_is_visible(&f.card) && f.captures == captures);

    wui_tk_tab_preview_hover(&f.card, -1, (wui_tk_rect2i){0});
    wui_tk_tab_preview_hover(&f.card, 1, TAB1);
    tick(&f, 8000);
    tick(&f, wui_tk_surface_next_deadline(&f.surface));
    assert(wui_tk_tab_preview_is_visible(&f.card) && !strcmp(f.title, "tab 1"));
    teardown(&f);
}

struct sync_root {
    wui_tk_tab_preview *card;
    int sync_index;
    wui_tk_rect2i sync_anchor;
};

static wui_tk_vec2i sync_root_measure(const wui_tk_widget *widget,
                                      wui_tk_constraints constraints)
{
    struct sync_root *sr = widget->userdata;
    wui_tk_widget_measure(wui_tk_tab_preview_widget(sr->card), constraints);
    return wui_tk_constraints_clamp(constraints, constraints.max);
}

static void sync_root_layout(wui_tk_widget *widget, wui_tk_rect2i bounds)
{
    struct sync_root *sr = widget->userdata;
    if (wui_tk_tab_preview_sync_anchor(sr->card, sr->sync_index, sr->sync_anchor))
        wui_tk_widget_measure(wui_tk_tab_preview_widget(sr->card),
                              (wui_tk_constraints){ .max = wui_tk_rect2i_size(bounds) });
    wui_tk_widget_place_child(wui_tk_tab_preview_widget(sr->card), bounds);
}

static const wui_tk_widget_ops SYNC_ROOT_OPS = {
    .name = "preview-sync-root",
    .measure = sync_root_measure,
    .layout = sync_root_layout,
};

static void managed_anchor_sync_test(void)
{
    struct fixture f;
    setup(&f, ".tab-preview { width: 120px; padding: 4px; gap: 2px; border: 1px solid #444; }");
    struct sync_root sr = { .card = &f.card, .sync_index = -1 };
    f.root.ops = &SYNC_ROOT_OPS;
    f.root.userdata = &sr;
    wui_tk_tab_preview_set_managed_anchor(&f.card, true);

    /* Sync never starts a hover when the preview is idle. */
    assert(!wui_tk_tab_preview_sync_anchor(&f.card, 0, TAB0));
    assert(!wui_tk_tab_preview_is_visible(&f.card) && f.captures == 0);

    /* Pending hover receives updated anchor during resize before showing. */
    wui_tk_rect2i moved = { .x = 40, .width = 120, .height = 30 };
    sr.sync_index = 0;
    sr.sync_anchor = moved;
    wui_tk_tab_preview_hover(&f.card, 0, TAB0);
    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 400, .y = 280 });
    tick(&f, 1000);
    tick(&f, wui_tk_surface_next_deadline(&f.surface));
    assert(wui_tk_tab_preview_is_visible(&f.card));
    assert(bounds(&f).x == moved.x);

    /* Scale change captures once at new scale inside root_layout cleanly. */
    int before = f.captures;
    wui_tk_rect2i scaled = { .x = 80, .width = 240, .height = 60 };
    sr.sync_anchor = scaled;
    wui_tk_surface_set_scale(&f.surface, (wui_tk_css_scale_ctx){
        .dpi_scale = 2, .cell_w = 16, .cell_h = 32,
    });
    (void)wui_tk_surface_take_frame_request(&f.surface);
    assert(wui_tk_surface_build_scene(&f.surface, &f.scene) == WUI_TK_OK);
    assert(!wui_tk_surface_frame_pending(&f.surface));
    assert(f.captures == before + 1);
    assert(bounds(&f).x == scaled.x && bounds(&f).y >= wui_tk_rect2i_end(scaled).y);

    /* Index mismatch in layout hides card without setting frame pending. */
    sr.sync_index = -1;
    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 420, .y = 280 });
    (void)wui_tk_surface_take_frame_request(&f.surface);
    assert(wui_tk_surface_build_scene(&f.surface, &f.scene) == WUI_TK_OK);
    assert(!wui_tk_tab_preview_is_visible(&f.card) && wui_tk_rect2i_is_empty(bounds(&f)));
    assert(!wui_tk_surface_frame_pending(&f.surface));

    /* Suppressed preview stays suppressed even when sync sees index < 0. */
    sr.sync_index = 0;
    sr.sync_anchor = TAB0;
    wui_tk_tab_preview_hover(&f.card, 0, TAB0);
    tick(&f, 3000);
    tick(&f, wui_tk_surface_next_deadline(&f.surface));
    assert(wui_tk_tab_preview_is_visible(&f.card));
    wui_tk_tab_preview_suppress(&f.card);
    sr.sync_index = -1;
    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 400, .y = 300 });
    before = f.captures;
    wui_tk_tab_preview_hover(&f.card, 1, TAB1);
    tick(&f, 4000);
    tick(&f, 6000);
    assert(!wui_tk_tab_preview_is_visible(&f.card) && f.captures == before);

    /* Explicitly leaving tabs lifts suppression cleanly. */
    sr.sync_index = 1;
    sr.sync_anchor = TAB1;
    wui_tk_tab_preview_hover(&f.card, -1, (wui_tk_rect2i){0});
    wui_tk_tab_preview_hover(&f.card, 1, TAB1);
    tick(&f, 7000);
    tick(&f, wui_tk_surface_next_deadline(&f.surface));
    assert(wui_tk_tab_preview_is_visible(&f.card) && !strcmp(f.title, "tab 1"));

    /* Dragging preview still updates budget on scale and sheet changes. */
    wui_tk_surface_set_scale(&f.surface, (wui_tk_css_scale_ctx){
        .dpi_scale = 1, .cell_w = 8, .cell_h = 16,
    });
    wui_tk_tab_preview_follow(&f.card, 0, (wui_tk_vec2i){ .x = 200, .y = 150 });
    assert(wui_tk_tab_preview_is_visible(&f.card));
    int drag_w_1x = f.last_width;
    before = f.captures;
    wui_tk_surface_set_scale(&f.surface, (wui_tk_css_scale_ctx){
        .dpi_scale = 2, .cell_w = 16, .cell_h = 32,
    });
    assert(wui_tk_tab_preview_is_visible(&f.card));
    assert(f.captures > before && f.last_width > drag_w_1x);

    wui_tk_css_sheet narrow_sheet = {0};
    assert(wui_tk_css_parse(&narrow_sheet,
                            WUI_TK_LIT(".tab-preview { width: 80px; padding: 4px; gap: 2px; border-width: 1px; border-color: #444; }\n"
                                       ".tab-preview.dragging { width: 80px; }")) == WUI_TK_OK);
    int drag_w_2x = f.last_width;
    before = f.captures;
    wui_tk_surface_set_sheet(&f.surface, &narrow_sheet);
    wui_tk_surface_prepare(&f.surface);
    assert(wui_tk_tab_preview_is_visible(&f.card));
    assert(f.captures > before && f.last_width < drag_w_2x);
    wui_tk_css_sheet_destroy(&narrow_sheet);

    /* Bare resize on a fills-root container defers budget to parent layout. */
    wui_tk_widget wrapper;
    wui_tk_widget_init(&wrapper, NULL, NULL);
    wui_tk_widget_remove_child(&f.root, wui_tk_tab_preview_widget(&f.card));
    wui_tk_surface_set_root(&f.surface, &wrapper);
    wui_tk_widget_add_child(&wrapper, &f.root);
    wui_tk_widget_add_child(&f.root, wui_tk_tab_preview_widget(&f.card));
    wui_tk_surface_set_scale(&f.surface, (wui_tk_css_scale_ctx){
        .dpi_scale = 1, .cell_w = 8, .cell_h = 16,
    });
    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 400, .y = 300 });
    sr.sync_index = 1;
    sr.sync_anchor = TAB1;
    wui_tk_tab_preview_follow(&f.card, -1, (wui_tk_vec2i){0});
    wui_tk_tab_preview_hover(&f.card, 1, TAB1);
    tick(&f, 8000);
    tick(&f, wui_tk_surface_next_deadline(&f.surface));
    assert(wui_tk_tab_preview_is_visible(&f.card));
    before = f.captures;
    wui_tk_surface_resize(&f.surface, (wui_tk_vec2i){ .x = 400, .y = 100 });
    (void)wui_tk_surface_take_frame_request(&f.surface);
    assert(wui_tk_surface_build_scene(&f.surface, &f.scene) == WUI_TK_OK);
    assert(!wui_tk_surface_frame_pending(&f.surface));
    assert(f.captures == before + 1);
    assert(wui_tk_rect2i_end(bounds(&f)).y <= 100);
    teardown(&f);
    wui_tk_widget_destroy(&wrapper);
}

static void card_opacity_and_border_test(void)
{
    struct fixture f;
    setup(&f,
          ".tab-preview { width: 120px; padding: 4px; gap: 2px; "
          "background: #112233; border-color: #445566; border-width: 2px; "
          "border-radius: 6px; box-shadow: 0 4px 12px #00000080; "
          "opacity: 0.5; }"
          ".tab-preview-title { color: #aabbcc; }");
    wui_tk_tab_preview_hover(&f.card, 0, TAB0);
    tick(&f, 1000);
    tick(&f, wui_tk_surface_next_deadline(&f.surface));
    assert(wui_tk_tab_preview_is_visible(&f.card));
    assert_lint_clean(&f);

    const wui_tk_scene_op *shadow = find_op(&f.scene, WUI_TK_OP_SHADOW);
    assert(shadow && wui_tk_color_to_argb32(shadow->color0) == 0x40000000u &&
           shadow->corner_radii[0] == 6.0f);
    bool saw_border = false, saw_bg = false;
    for (uint32_t i = 0; i < f.scene.op_count; i++) {
        const wui_tk_scene_op *op = &f.scene.ops[i];
        uint32_t c = wui_tk_color_to_argb32(op->color0);
        if (op->kind == WUI_TK_OP_RECT && c == 0x80445566u &&
            op->corner_radii[0] == 6.0f)
            saw_border = true;
        if (op->kind == WUI_TK_OP_RECT && c == 0x80112233u &&
            op->corner_radii[0] == 4.0f)
            saw_bg = true;
    }
    assert(saw_border && saw_bg);
    assert(has_text_color(&f.scene, 0x80AABBCCu));
    teardown(&f);
}

int main(void)
{
    hover_shows_card_below_tab_after_delay_test();
    shown_card_follows_hover_and_refreshes_test();
    unchanged_refresh_requests_no_redraw_test();
    suppress_lasts_until_pointer_leaves_tabs_test();
    dragged_card_follows_pointer_inside_surface_test();
    hover_picture_is_larger_than_drag_picture_test();
    restyled_sheet_updates_card_and_title_test();
    short_window_hides_too_small_preview_and_shows_title_only_test();
    height_constrained_window_narrows_and_resizes_test();
    style_scale_change_recomputes_budget_test();
    short_window_drag_budget_test();
    bottom_anchor_flips_above_within_budget_test();
    oversized_source_image_is_dropped_test();
    hidden_for_size_transitions_test();
    managed_anchor_sync_test();
    card_opacity_and_border_test();
    puts("PASS: tab preview tests");
    return 0;
}
