#include "render/plan.h"

#include <stddef.h>
#include <stdlib.h>

#include <wui_tk/grid.h>

#include "paint/scene.h"

_Static_assert((int)PLAN_KEEP == (int)WUI_TK_PLAN_KEEP &&
               (int)PLAN_MOVE == (int)WUI_TK_PLAN_MOVE &&
               (int)PLAN_PAINT == (int)WUI_TK_PLAN_PAINT,
               "plan_row_op enum values must match wui_tk_plan_row_op");
_Static_assert(sizeof(struct plan_row) == sizeof(wui_tk_plan_row) &&
               offsetof(struct plan_row, src) == offsetof(wui_tk_plan_row, src) &&
               offsetof(struct plan_row, op) == offsetof(wui_tk_plan_row, op),
               "plan_row must match wui_tk_plan_row layout");
_Static_assert(sizeof(struct plan_move) == sizeof(wui_tk_plan_move) &&
               offsetof(struct plan_move, dst) == offsetof(wui_tk_plan_move, dst) &&
               offsetof(struct plan_move, src) == offsetof(wui_tk_plan_move, src) &&
               offsetof(struct plan_move, count) == offsetof(wui_tk_plan_move, count),
               "plan_move must match wui_tk_plan_move layout");
_Static_assert(sizeof(struct plan_window) == sizeof(wui_tk_plan_window) &&
               offsetof(struct plan_window, row) == offsetof(wui_tk_plan_window, row) &&
               offsetof(struct plan_window, x) == offsetof(wui_tk_plan_window, x),
               "plan_window must match wui_tk_plan_window layout");
_Static_assert(sizeof(struct plan_span) == sizeof(wui_tk_plan_span) &&
               offsetof(struct plan_span, x0) == offsetof(wui_tk_plan_span, x0) &&
               offsetof(struct plan_span, x1) == offsetof(wui_tk_plan_span, x1),
               "plan_span must match wui_tk_plan_span layout");
_Static_assert(UI_DAMAGE_MAX_RECTS == WUI_TK_GRID_MAX_UI_RECTS,
               "UI_DAMAGE_MAX_RECTS must match WUI_TK_GRID_MAX_UI_RECTS");

void plan_frame(const struct plan_input *in, struct plan_output *out)
{
    if (!in || !out)
        return;

    struct rect2i canvas = { .size = vector2i_max(in->canvas, vector2i_splat(0)) };
    bool ui_all = !in->ui_damage || in->ui_damage->all;

    wui_tk_damage w_ui_in = {0};
    if (ui_all) {
        if (!rect2i_is_empty(canvas)) {
            w_ui_in.count = 1;
            w_ui_in.rects[0] = rect2i_to_wui(canvas);
        } else {
            w_ui_in.flags = WUI_TK_DAMAGE_ALL;
        }
    } else {
        int n = in->ui_damage->n;
        if (n < 0)
            n = 0;
        if (n > UI_DAMAGE_MAX_RECTS)
            n = UI_DAMAGE_MAX_RECTS;
        w_ui_in.count = n;
        for (int i = 0; i < n; i++)
            w_ui_in.rects[i] = rect2i_to_wui(in->ui_damage->rects[i]);
    }

    wui_tk_plan_input win = {
        .canvas = vector2i_to_wui(in->canvas),
        .grid = rect2i_to_wui(in->grid),
        .old_keys = in->old_keys,
        .new_keys = in->new_keys,
        .old_ui = (const wui_tk_plan_span *)in->old_ui,
        .ui_damage = &w_ui_in,
        .rows = in->rows,
        .ch = in->ch,
        .invalid = in->invalid,
    };

    wui_tk_plan_output wout = {
        .rows = (wui_tk_plan_row *)out->rows,
        .moves = (wui_tk_plan_move *)out->moves,
        .windows = (wui_tk_plan_window *)out->windows,
    };

    wui_tk_grid_plan_frame(&win, &wout);

    out->n_moves = wout.n_moves;
    out->n_windows = wout.n_windows;
    out->shift = wout.shift;
    out->all = wout.all;

    out->ui = (struct ui_damage){0};
    if (wui_tk_damage_is_all(&wout.ui) || ui_all) {
        out->ui.all = true;
        if (!rect2i_is_empty(canvas))
            out->ui.rects[out->ui.n++] = canvas;
    } else {
        int n = wout.ui.count;
        if (n > UI_DAMAGE_MAX_RECTS)
            n = UI_DAMAGE_MAX_RECTS;
        out->ui.n = n;
        for (int i = 0; i < n; i++)
            out->ui.rects[i] = rect2i_from_wui(wout.ui.rects[i]);
    }

    out->damage = (struct damage_list){0};
    if (wui_tk_damage_is_all(&wout.damage)) {
        damage_add_all(&out->damage);
        if (!rect2i_is_empty(canvas))
            damage_add(&out->damage, canvas);
    } else {
        for (int32_t i = 0; i < wout.damage.count; i++)
            damage_add(&out->damage, rect2i_from_wui(wout.damage.rects[i]));
        if (out->damage.n < 0) {
            out->damage.n = 1;
            out->damage.rects[0] = out->damage.bounds;
        }
    }
}

void plan_ui_ink(const struct ui_scene *scene, struct rect2i grid, int ch, int rows,
                 struct plan_span *out)
{
    if (!out || rows < 0)
        return;
    if (!ui_scene_is_valid(scene)) {
        wui_tk_grid_plan_ui_ink(NULL, rect2i_to_wui(grid), ch, rows,
                                (wui_tk_plan_span *)out);
        return;
    }

    wui_tk_scene_op stack_ops[256];
    wui_tk_scene_op *ops = stack_ops;
    if (scene->n_ops > (int)(sizeof(stack_ops) / sizeof(stack_ops[0]))) {
        ops = malloc((size_t)scene->n_ops * sizeof(*ops));
        if (!ops) {
            wui_tk_grid_plan_ui_ink(NULL, rect2i_to_wui(grid), ch, rows,
                                    (wui_tk_plan_span *)out);
            return;
        }
    }

    uint32_t n = 0;
    for (int i = 0; i < scene->n_ops; i++) {
        const struct ui_scene_op *op = &scene->ops[i];
        if (op->kind == UI_SCENE_OP_PUSH_CLIP) {
            ops[n++] = (wui_tk_scene_op){
                .kind = WUI_TK_OP_PUSH_CLIP,
                .bounds = wui_tk_rect2f_make((float)op->rect.x, (float)op->rect.y,
                                             (float)op->rect.width, (float)op->rect.height),
            };
        } else if (op->kind == UI_SCENE_OP_POP_CLIP) {
            ops[n++] = (wui_tk_scene_op){
                .kind = WUI_TK_OP_POP_CLIP,
            };
        } else if (ui_scene_op_draws(op)) {
            struct rect2i ink = op->kind == UI_SCENE_OP_TEXT
                ? ui_scene_text_ink(scene, op) : op->rect;
            ops[n++] = (wui_tk_scene_op){
                .kind = WUI_TK_OP_RECT,
                .bounds = wui_tk_rect2f_make((float)ink.x, (float)ink.y,
                                             (float)ink.width, (float)ink.height),
            };
        }
    }

    wui_tk_scene wscene = {
        .ops = ops,
        .op_count = n,
        .op_cap = n,
    };
    wui_tk_grid_plan_ui_ink(&wscene, rect2i_to_wui(grid), ch, rows,
                            (wui_tk_plan_span *)out);
    if (ops != stack_ops)
        free(ops);
}
