#define _GNU_SOURCE
#include "render/render.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "font/font.h"
#include "font/glyph_cache.h"
#include "paint/blend.h"
#include "paint/damage.h"
#include "paint/scene.h"
#include "paint/shadow.h"
#include "render/cpu/cell_cache.h"
#include "render/cpu/decor.h"
#include "render/cpu/isa.h"
#include "render/cpu/kernels.h"
#include "render/cpu/pool.h"
#include "render/grid.h"
#include "render/cpu/raster.h"
#include "render/gpu/gpu.h"
#include "render/plan.h"
#include "render/scene_paint.h"
#include "render/scratch.h"
#include "render/surface.h"

#include <wui_tk/scene.h>

/*
 * renderer_draw() runs one frame in the order described in render/README.md.
 * This file owns no pixel math. It plans,
 * moves rows, starts the row raster on the pool, and paints the UI.
 */

struct renderer {
    raster_row_fn row;
    const struct render_kernels *k;
    struct pool *pool;
    struct raster_worker *workers;
    struct cell_cache_worker *cache_workers[POOL_WORKERS_MAX + 1];
    struct cell_cache *cache;
    struct decor_cache *decor;
    struct render_gpu *gpu;
    /* The paint cost of one cell on one thread, in ps. 0: not known yet. */
    int64_t paint_ps;
    /* The frame arrays. They hold `cap` rows and grow only. */
    uint64_t *keys;
    struct plan_span *ui;
    uint16_t *reach;
    struct plan_row *ops;
    struct plan_move *moves;
    struct plan_window *windows;
    struct raster_job *jobs;
    struct render_surface scratch;
    /* The state of renderer_cursor_band(): one raster worker with no cell
     * cache, and the buffer that the raster paints the cursor cells into. */
    struct raster_worker *cursor_worker;
    uint32_t *cursor_band;
    size_t cursor_band_px;

    int isa;
    int threads;
    ptrdiff_t cache_bytes;
    /* The main thread and each pool worker have one raster worker. */
    int n_workers;
    /* Each thread of the renderer has walk scratch for rows of this many
     * columns (render_walk_thread_reserve). */
    int walk_cols;
    int cap;
    /* WSAP_RENDER_SCROLL, read once. SCROLL_AUTO (0) follows the cost. */
    enum { SCROLL_AUTO, SCROLL_MOVE, SCROLL_PAINT } scroll_mode;

    bool cpu_initialized;
    bool pool_failed;
    bool gpu_initialized;
    bool disable_gpu;
    bool force_full;
};

static int render_users;

bool render_init(void)
{
    if (render_users > 0) {
        render_users++;
        return true;
    }
    srgb_build_luts();
    if (!font_system_init())
        return false;
    render_users = 1;
    return true;
}

void render_shutdown(void)
{
    if (render_users == 0 || --render_users > 0)
        return;
    font_system_shutdown();
    ui_shadow_cache_destroy();
    wui_tk_shadow_release_thread_cache();
    render_thread_scratch_release();
}

static void cpu_release(struct renderer *r)
{
    pool_destroy(r->pool);
    r->pool = NULL;
    if (r->workers) {
        for (int i = 0; i < r->n_workers; i++)
            raster_worker_release(&r->workers[i]);
        free(r->workers);
        r->workers = NULL;
    }
    for (int i = 0; i < r->n_workers; i++)
        r->cache_workers[i] = NULL;
    r->n_workers = 0;
    cell_cache_destroy(r->cache);
    r->cache = NULL;
    decor_cache_destroy(r->decor);
    r->decor = NULL;
    r->cpu_initialized = false;
    r->pool_failed = false;
}

/* Starts the main-thread CPU state at the first CPU frame. The worker pool
 * starts separately, when a frame has POOL_SERIAL_CELLS cells or more
 * (cpu_pool_ensure()). */
static bool cpu_ensure(struct renderer *r)
{
    if (r->cpu_initialized)
        return true;
    if (r->cache_bytes > 0)
        r->cache = cell_cache_create((size_t)r->cache_bytes);

    int max_workers = 1 + (r->threads > 0 ? r->threads : 0);
    size_t workers_bytes = (size_t)max_workers * sizeof(*r->workers);
    r->workers = aligned_alloc(64, (workers_bytes + 63) & ~(size_t)63);
    if (r->workers)
        memset(r->workers, 0, workers_bytes);
    /* renderer_cursor_band() can make the decor cache before the first CPU
     * frame. Keep that cache. */
    if (!r->decor)
        r->decor = decor_cache_create();
    if (!r->workers || !r->decor)
        goto fail;
    if (!raster_worker_init(&r->workers[0], r->cache))
        goto fail;
    r->cache_workers[0] = r->workers[0].cache;
    r->n_workers = 1;
    r->cpu_initialized = true;
    return true;
fail:
    cpu_release(r);
    return false;
}

/* Starts the worker thread pool when a CPU frame has enough work to gain from it. */
static void cpu_pool_ensure(struct renderer *r)
{
    if (r->pool || r->pool_failed || r->threads <= 0)
        return;
    r->pool = pool_create(r->threads);
    if (!r->pool) {
        r->pool_failed = true;
        return;
    }
    int workers = pool_workers(r->pool);
    for (int i = 1; i <= workers; i++) {
        if (!raster_worker_init(&r->workers[i], r->cache)) {
            for (int j = 1; j < i; j++) {
                raster_worker_release(&r->workers[j]);
                r->cache_workers[j] = NULL;
            }
            pool_destroy(r->pool);
            r->pool = NULL;
            r->pool_failed = true;
            return;
        }
        r->cache_workers[i] = r->workers[i].cache;
    }
    r->n_workers = 1 + workers;
    r->walk_cols = 0;
}

struct renderer *renderer_create(const struct render_options *opt)
{
    struct render_options o = opt ? *opt : (struct render_options){0};
    struct renderer *r = calloc(1, sizeof(*r));
    if (!r)
        return NULL;
    r->isa = render_isa_resolve(o.isa);
    r->row = raster_row_for(r->isa);
    r->k = render_kernels_for(r->isa);
    const char *full = getenv("WSAP_RENDER_FULL");
    r->force_full = full && !strcmp(full, "1");
    const char *scroll = getenv("WSAP_RENDER_SCROLL");
    if (scroll && !strcmp(scroll, "move"))
        r->scroll_mode = SCROLL_MOVE;
    else if (scroll && !strcmp(scroll, "paint"))
        r->scroll_mode = SCROLL_PAINT;

    int threads = o.threads == 0 ? pool_default_workers() : o.threads < 0 ? 0 : o.threads;
    if (threads > POOL_WORKERS_MAX)
        threads = POOL_WORKERS_MAX;
    r->threads = threads;
    r->cache_bytes = o.cache_bytes == 0 ? RENDER_CACHE_DEFAULT_BYTES : o.cache_bytes;
    r->disable_gpu = o.disable_gpu;
    render_surface_init(&r->scratch);
    return r;
}

static struct render_gpu *renderer_gpu_ensure(struct renderer *r)
{
    if (!r || r->disable_gpu)
        return NULL;
    if (!r->gpu_initialized) {
        r->gpu_initialized = true;
        r->gpu = render_gpu_new();
    }
    return r->gpu;
}

void renderer_destroy(struct renderer *r)
{
    if (!r)
        return;
    cpu_release(r);
    if (r->cursor_worker) {
        raster_worker_release(r->cursor_worker);
        free(r->cursor_worker);
    }
    free(r->cursor_band);
    render_surface_release(&r->scratch);
    render_gpu_free(r->gpu);
    free(r->keys);
    free(r->ui);
    free(r->reach);
    free(r->ops);
    free(r->moves);
    free(r->windows);
    free(r->jobs);
    free(r);
}

void *renderer_device(struct renderer *r)
{
    return (r && !r->disable_gpu) ? render_gpu_native_device(renderer_gpu_ensure(r)) : NULL;
}

bool renderer_start_gpu(struct renderer *r)
{
    return renderer_gpu_ensure(r) != NULL;
}

void renderer_drop_gpu(struct renderer *r)
{
    if (!r)
        return;
    render_gpu_free(r->gpu);
    r->gpu = NULL;
    r->gpu_initialized = true;
}

bool renderer_idle_gpu(struct renderer *r)
{
    return !r || !r->gpu || render_gpu_idle(r->gpu);
}

/*
 * The cursor cells come from the row raster, as every other cell does. So
 * the overlay and a CPU frame give the same pixels, with the same glyph
 * spill from the neighbor cells.
 *
 * The raster writes pixel (x, y) of the row band at origin[y * stride + x].
 * The window is [x0, x1) and the stride is x1 - x0. Thus the band is one
 * block of (x1 - x0) * ch pixels that starts at origin + x0, and a buffer
 * with x0 more pixels holds it.
 */
bool renderer_cursor_band(struct renderer *r, const struct render_grid_view *grid, int row,
                          int span_begin, int span_cols,
                          uint32_t *out, size_t max_px,
                          int *out_w, int *out_h)
{
    if (!r || !grid || !out || !out_w || !out_h ||
        span_cols < 1 || span_cols > 2 || span_begin < 0 ||
        span_begin + span_cols > grid->cells.x || row < 0 || row >= grid->cells.y ||
        grid->ops->line_size(grid->source, row) != RENDER_LINE_SINGLE)
        return false;
    struct font_instance *gfont = grid->font ? grid->font : font_instance_default();
    if (!gfont)
        return false;
    glyph_cache_refresh(gfont);
    const struct font_metrics *m = font_instance_metrics(gfont);
    if (!m || m->cell_w <= 0 || m->cell_h <= 0)
        return false;
    const int cw = m->cell_w, ch = m->cell_h;
    const int x0 = span_begin * cw, width = span_cols * cw;
    size_t need = (size_t)width * (size_t)ch;
    if (need > max_px)
        return false;

    if (!r->decor)
        r->decor = decor_cache_create();
    if (!r->cursor_worker) {
        size_t bytes = (sizeof(*r->cursor_worker) + 63) & ~(size_t)63;
        r->cursor_worker = aligned_alloc(64, bytes);
        if (r->cursor_worker)
            memset(r->cursor_worker, 0, bytes);
    }
    size_t band_px = (size_t)x0 + need;
    if (band_px > r->cursor_band_px) {
        uint32_t *band = realloc(r->cursor_band, band_px * sizeof(*band));
        if (band) {
            r->cursor_band = band;
            r->cursor_band_px = band_px;
        }
    }
    if (!r->decor || !r->cursor_worker || band_px > r->cursor_band_px)
        return false;

    struct raster_frame rf = {
        .font = gfont,
        .grid = grid,
        .decor = decor_get(r->decor, m),
        .font_version = font_instance_version(gfont),
        .origin = r->cursor_band,
        .stride = width,
        .cw = cw,
        .ch = ch,
        .cols = grid->cells.x,
        .width = grid->cells.x * cw,
        .row0 = row,
    };
    /* The reach of the row is not known here. The full width is always
     * enough: the raster then reads the spill of each cell of the row. */
    struct raster_job job = {
        .row = row, .x0 = x0, .x1 = x0 + width, .reach = rf.width,
    };
    (void)grid->ops->reserve_walk(grid->cells.x);
    /* The raster runs in parallel mode, as in renderer_draw(). No worker
     * runs here, so the flush is safe. */
    glyph_cache_set_parallel(true);
    (void)r->row(&rf, r->cursor_worker, &job);
    glyph_cache_set_parallel(false);
    glyph_cache_flush_frame();

    memcpy(out, r->cursor_band + x0, need * sizeof(*out));
    *out_w = width;
    *out_h = ch;
    return true;
}

int renderer_isa(const struct renderer *r)
{
    return r ? r->isa : render_isa_resolve(RENDER_ISA_AUTO);
}

/* Makes room for `rows` rows in the frame arrays. Allocates only to grow. */
static bool frame_reserve(struct renderer *r, int rows)
{
    if (rows <= r->cap && r->keys)
        return true;
    int cap = rows > r->cap ? rows : r->cap;
    size_t n = (size_t)cap + 1;
    size_t windows = (size_t)PLAN_WINDOWS_MAX(cap);
#define GROW(field, count)                                                  \
    do {                                                                    \
        void *p_ = realloc(r->field, (count) * sizeof(*r->field));          \
        if (!p_)                                                            \
            return false;                                                   \
        r->field = p_;                                                      \
    } while (0)
    GROW(keys, n);
    GROW(ui, n);
    GROW(reach, n);
    GROW(ops, n);
    GROW(moves, n);
    GROW(windows, windows);
    GROW(jobs, n + windows);
#undef GROW
    r->cap = cap;
    return true;
}

/* ---- Pixels outside the raster --------------------------------------- */

static void fill_rect(const struct renderer *r, uint32_t *px, int stride, struct rect2i q,
                      uint32_t color)
{
    if (rect2i_is_empty(q))
        return;
    uint32_t *p = px + (size_t)q.y * (size_t)stride + q.x;
    if (q.x == 0 && q.width == stride) {
        size_t n = (size_t)q.width * (size_t)q.height;
        while (n) {
            int m = n > (size_t)1 << 30 ? 1 << 30 : (int)n;
            r->k->fill(p, m, color);
            p += m;
            n -= (size_t)m;
        }
        return;
    }
    for (int y = 0; y < q.height; y++)
        r->k->fill(p + (size_t)y * (size_t)stride, q.width, color);
}

/* Fills q minus the grid rect with `color`. */
static void fill_outside(const struct renderer *r, uint32_t *px, int stride, struct rect2i q,
                         struct rect2i grid, uint32_t color)
{
    struct rect2i in = rect2i_intersect(q, grid);
    if (rect2i_is_empty(in)) {
        fill_rect(r, px, stride, q, color);
        return;
    }
    struct vector2i qe = rect2i_end(q), ie = rect2i_end(in);
    fill_rect(r, px, stride, (struct rect2i){
        .pos = q.pos, .size = { .x = q.width, .y = in.y - q.y } }, color);
    fill_rect(r, px, stride, (struct rect2i){
        .pos = { .x = q.x, .y = ie.y }, .size = { .x = q.width, .y = qe.y - ie.y } }, color);
    fill_rect(r, px, stride, (struct rect2i){
        .pos = { .x = q.x, .y = in.y }, .size = { .x = in.x - q.x, .y = in.height } }, color);
    fill_rect(r, px, stride, (struct rect2i){
        .pos = { .x = ie.x, .y = in.y }, .size = { .x = qe.x - ie.x, .y = in.height } }, color);
}

/* Copies the plan's move blocks. Each block covers the full grid width. */
static void run_moves(uint32_t *px, int stride, struct rect2i grid, int ch,
                      const struct plan_move *moves, int n)
{
    for (int i = 0; i < n; i++) {
        const struct plan_move *m = &moves[i];
        size_t lines = (size_t)m->count * (size_t)ch;
        uint32_t *dst = px + ((size_t)grid.y + (size_t)m->dst * ch) * stride + grid.x;
        uint32_t *src = px + ((size_t)grid.y + (size_t)m->src * ch) * stride + grid.x;
        if (grid.x == 0 && grid.width == stride) {
            memmove(dst, src, lines * (size_t)stride * sizeof(*px));
            continue;
        }
        /* Lines move one at a time. Go against the move so that no line is read
         * after it was written. */
        size_t row_bytes = (size_t)grid.width * sizeof(*px);
        if (m->dst < m->src) {
            for (size_t l = 0; l < lines; l++)
                memmove(dst + l * stride, src + l * stride, row_bytes);
        } else {
            for (size_t l = lines; l-- > 0;)
                memmove(dst + l * stride, src + l * stride, row_bytes);
        }
    }
}

/*
 * The cost of a move, in picoseconds per byte. A move is one memmove on
 * the main thread: about 80 GB/s for rows that the cache holds.
 */
#define MOVE_PS_PER_BYTE 12

/*
 * The cost of a paint comes from the paints of the last frames: the time
 * of the raster phase times its threads, over its cells. The cost of a
 * cell changes a lot with its content (a code cell hits L0, a cell of
 * one-off colors composes), so a constant does not work. A frame with
 * fewer cells than this gives no sample.
 */
#define PAINT_SAMPLE_CELLS 64

static int64_t clock_ps(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return ((int64_t)t.tv_sec * 1000000000 + t.tv_nsec) * 1000;
}

/*
 * Turns the moves of the plan into paints when the pool paints those rows
 * faster than the main thread copies them. Both give the same pixels, so
 * the choice can follow timing: it changes only the speed. The damage and
 * the UI regions of the plan stay right: they already hold the bands of
 * the moved rows. The windows of those rows go, because a full row paint
 * covers them. It paints only when the estimate wins by a margin of one
 * quarter, so that the noise of the samples does not cost time.
 */
static void paint_moves(const struct renderer *r, struct plan_output *out, int rows, int cols,
                        int ch, int width)
{
    if (!out->n_moves || r->scroll_mode == SCROLL_MOVE)
        return;
    if (r->scroll_mode == SCROLL_AUTO && (!r->pool || !r->paint_ps))
        return;
    int64_t moved = 0, painted = 0;
    for (int i = 0; i < out->n_moves; i++)
        moved += out->moves[i].count;
    for (int i = 0; i < rows; i++)
        painted += out->rows[i].op == PLAN_PAINT;
    int64_t cells = (moved + painted) * cols;
    int64_t threads = cells < POOL_SERIAL_CELLS ? 1 : r->n_workers;
    int64_t move_ps = moved * ch * width * (int64_t)sizeof(uint32_t) * MOVE_PS_PER_BYTE;
    int64_t paint_ps = moved * cols * r->paint_ps / threads;
    if (r->scroll_mode == SCROLL_AUTO && 4 * paint_ps >= 3 * move_ps)
        return;
    for (int i = 0; i < rows; i++)
        if (out->rows[i].op == PLAN_MOVE)
            out->rows[i] = (struct plan_row){ .op = PLAN_PAINT };
    out->n_moves = 0;
    int n = 0;
    for (int i = 0; i < out->n_windows; i++) {
        const struct plan_window *w = &out->windows[i];
        if (w->row >= rows || out->rows[w->row].op != PLAN_PAINT)
            out->windows[n++] = *w;
    }
    out->n_windows = n;
}

/* ---- The parallel phase ---------------------------------------------- */

struct walk_reserve {
    const struct render_grid_ops *ops;
    int cols;
    _Atomic bool failed;
};

static void walk_reserve_run(void *ctx, int worker)
{
    struct walk_reserve *w = ctx;
    (void)worker;
    if (!w->ops->reserve_walk(w->cols))
        atomic_store_explicit(&w->failed, true, memory_order_relaxed);
}

/*
 * Gives each thread walk scratch for rows of `cols` columns before the
 * phase. Timing decides which thread walks which row. A scratch that grew
 * in the phase would make the allocations of a frame depend on timing.
 * After a failure the next frame tries again.
 */
static void reserve_walk(struct renderer *r, const struct render_grid_ops *ops, int cols)
{
    if (cols <= r->walk_cols)
        return;
    struct walk_reserve w = { .ops = ops, .cols = cols };
    pool_each(r->pool, walk_reserve_run, &w);
    if (!atomic_load_explicit(&w.failed, memory_order_relaxed))
        r->walk_cols = cols;
}

struct phase {
    const struct renderer *r;
    const struct raster_frame *rf;
    const struct raster_job *jobs;
    int n_full;
    uint16_t *reach;
};

static void phase_run(void *ctx, int worker, int begin, int end)
{
    const struct phase *p = ctx;
    struct raster_worker *w = &p->r->workers[worker];
    for (int i = begin; i < end; i++) {
        int reach = p->r->row(p->rf, w, &p->jobs[i]);
        if (i < p->n_full)
            p->reach[p->jobs[i].row] = (uint16_t)(reach > UINT16_MAX ? UINT16_MAX : reach);
    }
}

/* ---- Frame rendering ------------------------------------------------- */

static struct render_result result_all(void)
{
    struct render_result res = {0};
    damage_add_all(&res.damage);
    return res;
}

/* Gives the frame its CPU canvas, on demand. A frame with a drawable needs no
 * canvas before the GPU decides, and that frame asks for it here only when
 * the CPU paints. The window allocates the buffer in this call. */
static bool pixels_ensure(struct framebuffer *fb)
{
    if (!fb->pixels && fb->acquire_pixels)
        fb->pixels = fb->acquire_pixels(fb->acquire_pixels_ud, fb->size);
    return fb->pixels != NULL;
}

struct background_walk {
    const struct renderer *renderer;
    uint32_t *pixels;
    struct rect2i clip;
    struct vector2i origin, cell;
    int stride;
    uint32_t base;
};

static void background_run(void *ud, int first, int end, uint32_t color)
{
    const struct background_walk *w = ud;
    if (color == w->base)
        return;
    struct rect2i rect = {
        .x = w->origin.x + first * w->cell.x, .y = w->origin.y,
        .width = (end - first) * w->cell.x, .height = w->cell.y,
    };
    rect = rect2i_intersect(rect, w->clip);
    if (!rect2i_is_empty(rect))
        fill_rect(w->renderer, w->pixels, w->stride, rect, color);
}

static void background_cell(void *ud, int col, const struct render_cell *cell,
                            const struct render_glyph_ref *ref)
{
    (void)ref;
    background_run(ud, col, col + 1, cell->bg);
}

static int background_text(void *ud, int first, int end, uint32_t fg, uint32_t bg,
                           uint16_t style, const uint32_t *text, int stride)
{
    (void)fg; (void)style; (void)text; (void)stride;
    background_run(ud, first, end, bg);
    return end;
}

static int background_span(void *ud, int first, int end, uint32_t fg, uint32_t bg,
                           const uint64_t *ids)
{
    (void)fg; (void)ids;
    background_run(ud, first, end, bg);
    return end;
}

static void paint_cell_backgrounds(struct background_walk *w, const struct render_grid_view *grid,
                                   struct font_instance *font, int cols, int rows)
{
    const struct render_walk_sink sink = {.cell = background_cell, .run = background_run,
        .text = background_text, .span = background_span, .ctx = w};
    int cw = w->cell.x;
    for (int y = 0; y < rows; y++, w->origin.y += w->cell.y) {
        bool wide = grid->ops->line_size(grid->source, y) != RENDER_LINE_SINGLE;
        w->cell.x = wide ? 2 * cw : cw;
        grid->ops->walk(font, grid->source, y, 0, wide ? geom_max_i(1, cols / 2) : cols,
                        RENDER_WALK_PEEK, &sink);
    }
}

struct render_result renderer_draw(struct renderer *r, struct framebuffer *fb,
                                   const struct renderer_frame *frame)
{
    if (!r || !fb || !frame)
        return (struct render_result){0};

    struct render_surface *s = fb->history ? render_surface_of(fb->history) : NULL;
    bool keep = s != NULL;
    if (!s)
        s = &r->scratch;
    /* The GPU draws the whole frame into the drawable and reads no pixels, so
     * a frame with a drawable and without cpu_only needs no canvas yet. */
    const bool gpu_first = (fb->drawable || fb->acquire) && !frame->cpu_only;
    if (fb->size.x <= 0 || fb->size.y <= 0 || (!gpu_first && !pixels_ensure(fb))) {
        render_surface_invalidate(s);
        return result_all();
    }
    const struct vector2i canvas = fb->size;
    const int stride = canvas.x;

    /* 1. Fonts. A refresh can rebuild, so it comes before any fetch and
     * before the metrics are read. */
    const struct render_grid_view *grid_view = frame->grid;
    struct font_instance *gfont = grid_view && grid_view->font
        ? grid_view->font : font_instance_default();
    struct font_instance *ufont = frame->ui_font ? frame->ui_font : font_instance_default();
    if (gfont)
        glyph_cache_refresh(gfont);
    if (ufont && ufont != gfont)
        glyph_cache_refresh(ufont);

    /* 2. The grid, the surface key, the row keys, and the UI ink. */
    struct rect2i grid = grid_view ? grid_view->rect : (struct rect2i){0};
    int cw = 0, ch = 0, cols = 0, rows = 0;
    bool has_grid = grid_view && gfont && grid.x >= 0 && grid.y >= 0 &&
                    rect2i_clip(&grid, canvas);
    if (has_grid) {
        const struct font_metrics *m = font_instance_metrics(gfont);
        cw = m->cell_w;
        ch = m->cell_h;
        has_grid = cw > 0 && ch > 0;
    }
    if (has_grid) {
        cols = grid.width / cw < grid_view->cells.x ? grid.width / cw : grid_view->cells.x;
        rows = grid.height / ch < grid_view->cells.y ? grid.height / ch : grid_view->cells.y;
    } else {
        grid = (struct rect2i){0};
        grid_view = NULL;
    }

    struct render_surface_key key = { .canvas = canvas, .base = frame->base };
    if (has_grid) {
        key.grid = grid;
        /* The terminal size, not the visible size: a reflow keeps the row
         * keys of rows that it rewraps. */
        key.cells = grid_view->cells;
        key.cell = (struct vector2i){ .x = cw, .y = ch };
        key.font_version = font_instance_version(gfont);
        key.palette_gen = grid_view->palette_gen;
        key.default_fg = grid_view->default_fg;
        key.default_bg = grid_view->default_bg;
        key.cursor_color = grid_view->cursor_color;
        key.selection_fg = grid_view->selection_fg;
        key.selection_bg = grid_view->selection_bg;
        key.reverse_video = grid_view->reverse_video;
        key.blink_on = grid_view->blink_on;
    }

    if (!frame_reserve(r, rows) || !render_surface_reserve(s, rows)) {
        render_surface_invalidate(s);
        return result_all();
    }
    const struct ui_scene *scene = frame->ui;
    bool scene_ok = scene && ui_scene_is_valid(scene);
    for (int i = 0; i < rows; i++)
        r->keys[i] = grid_view->ops->row_key(grid_view->source, i);
    plan_ui_ink(scene_ok ? scene : NULL, grid, ch, rows, r->ui);

    uint64_t ufont_version = ufont ? font_instance_version(ufont) : 0;
    const struct ui_damage *ui_damage = frame->ui_damage;
    if ((scene && !scene_ok) || ufont_version != s->ui_font_version)
        ui_damage = NULL;
    const struct ui_scene *graphics = frame->graphics;
    bool graphics_ok = graphics && ui_scene_is_valid(graphics);
    bool behind_cells = has_grid && frame->behind_cells && ui_scene_is_valid(frame->behind_cells);
    bool behind_text = has_grid && frame->behind_text && ui_scene_is_valid(frame->behind_text);
    bool underlay = behind_cells || behind_text;
    bool invalid = !keep || !s->valid || fb->fresh || frame->repaint || r->force_full ||
                   graphics_ok || underlay || !render_surface_key_eq(&s->key, &key);

    /* 3. Plan. */
    struct plan_input in = {
        .canvas = canvas,
        .grid = grid,
        .rows = rows,
        .ch = ch,
        .invalid = invalid,
        .old_keys = s->keys,
        .new_keys = r->keys,
        .old_ui = s->ui,
        .ui_damage = ui_damage,
    };
    struct plan_output out = {
        .rows = r->ops,
        .moves = r->moves,
        .windows = r->windows,
    };
    plan_frame(&in, &out);

    /* 4. The GPU draws a whole frame or nothing. A frame with no drawable yet
     * asks for one inside the backend, after it builds the frame data. */
    if (gpu_first) {
        switch (render_gpu_draw_frame(renderer_gpu_ensure(r), s, fb, frame)) {
        case RENDER_GPU_PRESENTED: {
            render_surface_invalidate(s);
            struct render_result res = result_all();
            res.presented = true;
            return res;
        }
        case RENDER_GPU_DROPPED:
            return (struct render_result){0};
        case RENDER_GPU_UNUSED:
            break;
        }
    }

    /* 5. The CPU paints the frame, so it takes the canvas and starts the CPU
     * state when they do not exist yet. */
    if (!pixels_ensure(fb) || !cpu_ensure(r)) {
        render_surface_invalidate(s);
        return result_all();
    }
    uint32_t *px = fb->pixels;

    paint_moves(r, &out, rows, cols, ch, grid.width);
    run_moves(px, stride, grid, ch, out.moves, out.n_moves);

    /* 6. Raster: the painted rows, then the windows of kept and moved rows. */
    int n_jobs = 0, n_full = 0;
    long cells = 0;
    for (int i = 0; i < rows; i++) {
        switch (out.rows[i].op) {
        case PLAN_PAINT:
            r->jobs[n_jobs++] = (struct raster_job){ .row = i, .x1 = grid.width };
            cells += cols;
            break;
        case PLAN_KEEP:
            r->reach[i] = s->reach[i];
            break;
        case PLAN_MOVE:
            r->reach[i] = s->reach[out.rows[i].src];
            break;
        }
    }
    n_full = n_jobs;
    struct rect2i margin = {
        .pos = { .x = grid.x, .y = grid.y + rows * ch },
        .size = { .x = grid.width, .y = grid.height - rows * ch },
    };
    if (underlay) {
        /* Cells normally rasterize into opaque tiles. Lay down the image
         * backgrounds first, then blend the glyphs into the same pixels. */
        fill_rect(r, px, stride, grid, grid_view->default_bg);
        if (behind_cells)
            (void)ui_scene_paint_clipped(ufont, px, canvas.x, canvas.y, frame->behind_cells, grid);
        reserve_walk(r, grid_view->ops, grid_view->cells.x);
        struct background_walk bg = {
            .renderer = r, .pixels = px, .clip = grid, .origin = grid.pos,
            .stride = stride, .cell = {.x = cw, .y = ch}, .base = grid_view->default_bg,
        };
        paint_cell_backgrounds(&bg, grid_view, gfont, cols, rows);
        if (behind_text)
            (void)ui_scene_paint_clipped(ufont, px, canvas.x, canvas.y, frame->behind_text, grid);
    } else if (out.all) {
        fill_rect(r, px, stride, margin, has_grid ? grid_view->default_bg : frame->base);
    }
    for (int i = 0; i < out.n_windows; i++) {
        const struct plan_window *win = &out.windows[i];
        if (win->row >= rows) {
            struct rect2i q = margin;
            q.x = grid.x + win->x.x0;
            q.width = win->x.x1 - win->x.x0;
            fill_rect(r, px, stride, q, has_grid ? grid_view->default_bg : frame->base);
            continue;
        }
        int src = out.rows[win->row].op == PLAN_MOVE ? out.rows[win->row].src : win->row;
        r->jobs[n_jobs++] = (struct raster_job){
            .row = win->row, .x0 = win->x.x0, .x1 = win->x.x1, .reach = s->reach[src],
        };
        /* A window job reads the spill reach on both sides of its window
         * (render/cpu/raster.h, "Spill reach"). */
        cells += (win->x.x1 - win->x.x0 + 2 * s->reach[src]) / cw + 2;
    }
    if (n_jobs) {
        if (cells >= POOL_SERIAL_CELLS)
            cpu_pool_ensure(r);
        const struct decor_set *decor = decor_get(r->decor, font_instance_metrics(gfont));
        uint32_t l0_fg = grid_view->reverse_video ? grid_view->default_bg : grid_view->default_fg;
        uint32_t l0_bg = grid_view->reverse_video ? grid_view->default_fg : grid_view->default_bg;
        bool serial = cells < POOL_SERIAL_CELLS || !r->pool;
        int n_cache = serial ? 1 : r->n_workers;
        struct cell_class *klass = underlay ? NULL :
            cell_cache_begin(r->cache, key.cell, key.font_version, l0_fg, l0_bg,
                             cells > INT32_MAX ? INT32_MAX : (int)cells, r->cache_workers,
                             n_cache);
        struct raster_frame rf = {
            .font = gfont,
            .grid = grid_view,
            .decor = decor,
            .cache = klass,
            .font_version = key.font_version,
            .origin = px + (size_t)grid.y * (size_t)stride + grid.x,
            .stride = stride,
            .cw = cw,
            .ch = ch,
            .cols = cols,
            .width = grid.width,
            .preserve_background = underlay,
        };
        struct phase ph = {
            .r = r, .rf = &rf, .jobs = r->jobs, .n_full = n_full, .reach = r->reach,
        };
        reserve_walk(r, grid_view->ops, grid_view->cells.x);
        int64_t t0 = clock_ps();
        glyph_cache_set_parallel(true);
        pool_run(r->pool, n_jobs, serial ? n_jobs : 1, phase_run, &ph);
        glyph_cache_set_parallel(false);
        if (cells >= PAINT_SAMPLE_CELLS) {
            int64_t sample = (clock_ps() - t0) * (serial ? 1 : r->n_workers) / cells;
            r->paint_ps = r->paint_ps ? (3 * r->paint_ps + sample) / 4 : sample;
        }
        raster_workers_balance(r->workers, r->n_workers);
        /* 7. Publish. */
        cell_cache_publish(r->cache, klass, r->cache_workers, n_cache);
    }

    /* 8. Graphics over the grid, then the UI over both. */
    if (graphics_ok)
        (void)ui_scene_paint_clipped(ufont, px, canvas.x, canvas.y, graphics, grid);
    struct rect2i bounds = scene_ok ? ui_scene_bounds(scene) : (struct rect2i){0};
    for (int i = 0; i < out.ui.n; i++) {
        struct rect2i q = out.ui.rects[i];
        if (!rect2i_clip(&q, canvas))
            continue;
        fill_outside(r, px, stride, q, grid, frame->base);
        struct rect2i p = rect2i_intersect(q, bounds);
        if (scene_ok && ufont && !rect2i_is_empty(p))
            (void)ui_scene_paint_clipped(ufont, px, canvas.x, canvas.y, scene, p);
    }

    /* 9. Flush. 10. Commit. */
    glyph_cache_flush_frame();
    if (keep && !graphics_ok && !underlay) {
        render_surface_commit(s, &key, rows, r->keys, r->ui, r->reach);
        s->ui_font_version = ufont_version;
    } else {
        render_surface_invalidate(s);
    }

    struct render_result res = { .damage = out.damage };
    if (res.damage.n < 0) {
        res.damage.n = 1;
        res.damage.rects[0] = res.damage.bounds;
    }
    /* 11. Present the CPU pixels into a drawable. */
    if (fb->drawable || fb->acquire)
        res.presented = render_gpu_present(renderer_gpu_ensure(r), s, fb, &res.damage);
    return res;
}
