#include "terminal/graphics.h"
#include "terminal/internal.h"
#include <wui_tk/types.h>
#include <stdatomic.h>
#include <png.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>
#include <stdio.h>

#define IMAGE_BYTES_MAX (64u << 20)
#define IMAGE_DECODE_BYTES_MAX (32u << 20)
#define IMAGE_DIM_MAX 4096
#define IMAGE_COUNT_MAX 256
#define PLACEMENT_COUNT_MAX 256
#define PLACEMENT_PIXELS_MAX 65536
#define FRAME_COUNT_MAX 64

/* Immutable premultiplied pixel buffer shared by a stored frame, active scenes,
 * and held mode 2026 placements. Refcounts change only under the core lock. */
struct graphics_buffer {
    unsigned refs;
    uint32_t pixels[];
};

struct graphics_decoded {
    struct graphics_buffer *buf;
    wui_tk_vec2i size;
    size_t bytes;
};

struct graphics_frame {
    struct graphics_buffer *buf;
    wui_tk_image_ref image;
    size_t bytes;
    int32_t gap;
};

struct graphics_image {
    struct graphics_image *next;
    wui_tk_vec2i size;
    size_t bytes;
    unsigned refs, placements;
    uint32_t id, number;
    bool alternate, sixel;
    struct graphics_frame *frames;
    int n_frames, frames_cap;
    int current;
    uint32_t loops_left;
    uint64_t frame_since_ms;
    bool playing, frame_start_pending;
};

struct graphics_cut {
    int band, first, end;
};

struct graphics_placement {
    struct graphics_placement *next;
    struct graphics_image *image;
    /* Set only on held copies for mode 2026 so rendering stays decoupled from
     * mutations to the live image store while the frame is open. */
    struct graphics_buffer *held_buf;
    wui_tk_image_ref held_image;
    wui_tk_rect2i uv, dst;
    wui_tk_vec2i cell, extent;
    int col, count;
    struct graphics_cut *cuts;
    int n_cuts, cut_cap;
    int32_t z;
    uint32_t id;
    uint64_t min_row, max_row;
    uint64_t rows[];
};

struct graphics_row {
    uint64_t id;
    int y;
};

enum graphics_layer { BEHIND_CELLS, BEHIND_TEXT, ABOVE_TEXT, GRAPHICS_LAYERS };

struct terminal_graphics {
    struct graphics_image *images;
    struct graphics_placement *placements;
    /* Copies of placements visible when mode 2026 started; view_rows holds the
     * matching row index of length held_rows until the frame ends. */
    struct graphics_placement *held;
    size_t bytes;
    unsigned image_count, placement_count;
    wui_tk_scene scenes[GRAPHICS_LAYERS];
    struct graphics_buffer *frame_refs[PLACEMENT_COUNT_MAX];
    unsigned n_frame_refs;
    uint64_t *row_ids;
    struct graphics_row *view_rows;
    uint32_t next_id;
    unsigned sixel_placements;
    unsigned screen_placements[2];
    uint64_t mutation_gen;
    int row_cap, view_cap, held_rows;
    struct terminal_graphics_layers cached_result;
    uint64_t cached_view_version;
    uint64_t cached_mutation_gen;
    uint64_t cached_next_ms;
    wui_tk_rect2i cached_bounds;
    wui_tk_vec2i cached_cell;
    int cached_rows;
    bool cached_sync;
    bool cached_alternate;
    bool cached_live_view;
    bool cached_valid;
};

static uint64_t next_image_gen(void)
{
    /* The GPU cache can retain a key after the allocator reuses an address. */
    static _Atomic uint64_t generation = UINT64_C(1) << 63;
    return atomic_fetch_add_explicit(&generation, 1, memory_order_relaxed);
}

static void buffer_unref(struct graphics_buffer *buf)
{
    if (buf && --buf->refs == 0)
        free(buf);
}

static void image_unref(struct graphics_image *image)
{
    if (--image->refs)
        return;
    for (int i = 0; i < image->n_frames; i++)
        buffer_unref(image->frames[i].buf);
    free(image->frames);
    free(image);
}

static void placement_update_row_bounds(struct graphics_placement *p)
{
    uint64_t min_row = UINT64_MAX, max_row = 0;
    for (int i = 0; i < p->count; i++) {
        uint64_t id = p->rows[i];
        if (id) {
            if (id < min_row) min_row = id;
            if (id > max_row) max_row = id;
        }
    }
    p->min_row = min_row;
    p->max_row = max_row;
}

static void placement_remove(struct terminal_graphics *g, struct graphics_placement **link)
{
    struct graphics_placement *p = *link;
    *link = p->next;
    if (p->image->sixel)
        g->sixel_placements--;
    g->screen_placements[p->image->alternate ? 1 : 0]--;
    p->image->placements--;
    image_unref(p->image);
    free(p->cuts);
    free(p);
    g->placement_count--;
    g->mutation_gen++;
}

static void image_remove(struct terminal_graphics *g, struct graphics_image **link)
{
    struct graphics_image *image = *link;
    for (struct graphics_placement **p = &g->placements; *p;) {
        if ((*p)->image == image)
            placement_remove(g, p);
        else
            p = &(*p)->next;
    }
    *link = image->next;
    g->bytes -= image->bytes;
    g->image_count--;
    g->mutation_gen++;
    image_unref(image);
}

static void free_unplaced(struct terminal_graphics *g, bool anonymous_only, bool alternate,
                          uint32_t id, bool targeted)
{
    for (struct graphics_image **link = &g->images; *link;) {
        struct graphics_image *image = *link;
        if (image->alternate == alternate && (!anonymous_only || !image->id) &&
            (!targeted || image->id == id) && !image->placements)
            image_remove(g, link);
        else
            link = &image->next;
    }
}

static void discard_screen(struct terminal_graphics *g, bool alternate)
{
    for (struct graphics_image **link = &g->images; *link;) {
        if ((*link)->alternate == alternate)
            image_remove(g, link);
        else
            link = &(*link)->next;
    }
}

static void release_held(struct terminal_graphics *g)
{
    bool had_held = g->held != NULL || g->held_rows != 0;
    while (g->held) {
        struct graphics_placement *p = g->held;
        g->held = p->next;
        buffer_unref(p->held_buf);
        free(p->cuts);
        free(p);
    }
    g->held_rows = 0;
    if (had_held)
        g->mutation_gen++;
}

static void clear_frame(struct terminal_graphics *g)
{
    for (int layer = 0; layer < GRAPHICS_LAYERS; layer++)
        wui_tk_scene_reset(&g->scenes[layer], wui_tk_rect2f_make(0, 0, 0, 0));
    for (unsigned i = 0; i < g->n_frame_refs; i++)
        buffer_unref(g->frame_refs[i]);
    g->n_frame_refs = 0;
    g->cached_result = (struct terminal_graphics_layers){0};
    g->cached_valid = false;
}

void terminal_graphics_destroy(struct terminal_graphics *g)
{
    if (!g)
        return;
    clear_frame(g);
    release_held(g);
    while (g->images)
        image_remove(g, &g->images);
    for (int layer = 0; layer < GRAPHICS_LAYERS; layer++)
        wui_tk_scene_destroy(&g->scenes[layer]);
    free(g->row_ids);
    free(g->view_rows);
    free(g);
}

static enum wsap_vtcore_graphics_result decode_pixels(const struct wsap_vtcore_graphics *cmd,
    const uint8_t *input, size_t len, struct graphics_decoded *out)
{
    bool is_png = cmd->format == WSAP_VTCORE_GRAPHICS_PNG;
    png_image png = {.version = PNG_IMAGE_VERSION};
    unsigned w = (unsigned)cmd->size.x, h = (unsigned)cmd->size.y;
    enum wsap_vtcore_graphics_result result = WSAP_VTCORE_GRAPHICS_INVALID;
    if (is_png) {
        if (!png_image_begin_read_from_memory(&png, input, len))
            goto done;
        w = png.width;
        h = png.height;
    }
    if (!w || !h || w > IMAGE_DIM_MAX || h > IMAGE_DIM_MAX)
        goto done;
    size_t count = (size_t)w * h;
    size_t bytes = count * sizeof(uint32_t);
    unsigned channels = cmd->format == WSAP_VTCORE_GRAPHICS_RGB ? 3 : 4;
    if (!is_png && len != count * channels)
        goto done;
    result = WSAP_VTCORE_GRAPHICS_NO_SPACE;
    if (bytes > IMAGE_DECODE_BYTES_MAX)
        goto done;
    struct graphics_buffer *buf = malloc(sizeof(*buf) + bytes);
    if (!buf)
        goto done;
    buf->refs = 1;
    bool png_direct = false;
    if (is_png) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
        if (!(png.format & PNG_FORMAT_FLAG_ALPHA)) {
            /* Little-endian BGRA bytes match 0xAARRGGBB uint32_t directly. */
            png.format = PNG_FORMAT_BGRA;
            png_direct = true;
        } else
#endif
        {
            png.format = PNG_FORMAT_RGBA;
        }
        if (!png_image_finish_read(&png, NULL, buf->pixels, 0, NULL)) {
            buffer_unref(buf);
            result = WSAP_VTCORE_GRAPHICS_INVALID;
            goto done;
        }
        input = (const uint8_t *)buf->pixels;
    }
    if (!png_direct) {
        if (channels == 3) {
            for (size_t i = 0; i < count; i++, input += 3) {
                buf->pixels[i] = 0xFF000000u |
                                 ((uint32_t)input[0] << 16) |
                                 ((uint32_t)input[1] << 8) |
                                 (uint32_t)input[2];
            }
        } else {
            for (size_t i = 0; i < count; i++, input += 4) {
                unsigned a = input[3];
                if (a == 255u) {
                    buf->pixels[i] = 0xFF000000u |
                                     ((uint32_t)input[0] << 16) |
                                     ((uint32_t)input[1] << 8) |
                                     (uint32_t)input[2];
                } else if (a == 0u) {
                    buf->pixels[i] = 0u;
                } else {
                    /* Exact for all 8-bit inputs: matches (x * a + 127) / 255. */
                    unsigned tr = input[0] * a + 128u;
                    unsigned tg = input[1] * a + 128u;
                    unsigned tb = input[2] * a + 128u;
                    unsigned r = (tr + (tr >> 8)) >> 8;
                    unsigned gch = (tg + (tg >> 8)) >> 8;
                    unsigned b = (tb + (tb >> 8)) >> 8;
                    buf->pixels[i] = (a << 24) | (r << 16) | (gch << 8) | b;
                }
            }
        }
    }
    *out = (struct graphics_decoded){
        .buf = buf,
        .size = { .x = (int)w, .y = (int)h },
        .bytes = bytes,
    };
    result = WSAP_VTCORE_GRAPHICS_OK;
done:
    if (is_png) png_image_free(&png);
    return result;
}

static enum wsap_vtcore_graphics_result decode(const struct wsap_vtcore_graphics *cmd,
                                               struct graphics_decoded *out)
{
    if (!cmd->zlib)
        return decode_pixels(cmd, cmd->data, cmd->len, out);
    if (!cmd->uncompressed_size || cmd->uncompressed_size > IMAGE_DECODE_BYTES_MAX)
        return WSAP_VTCORE_GRAPHICS_INVALID;
    uint8_t *raw = malloc(cmd->uncompressed_size);
    if (!raw)
        return WSAP_VTCORE_GRAPHICS_NO_SPACE;
    uLongf size = (uLongf)cmd->uncompressed_size;
    uLong used = (uLong)cmd->len;
    bool ok = uncompress2(raw, &size, cmd->data, &used) == Z_OK &&
              size == cmd->uncompressed_size && used == cmd->len;
    enum wsap_vtcore_graphics_result result = ok ? decode_pixels(cmd, raw, size, out)
                                                : WSAP_VTCORE_GRAPHICS_INVALID;
    free(raw);
    return result;
}

/* Images are newest first, so a number finds the newest image with it. */
static struct graphics_image **find_image(struct terminal_graphics *g, uint32_t id,
                                          uint32_t number, bool alternate)
{
    struct graphics_image **link = &g->images;
    while (*link && ((*link)->alternate != alternate ||
                     (id ? (*link)->id != id : !number || (*link)->number != number)))
        link = &(*link)->next;
    return link;
}

/* Evicts stored images until `bytes` fit within IMAGE_BYTES_MAX (and, when
 * `keep` is NULL, an image slot fits within IMAGE_COUNT_MAX). Unplaced images
 * are evicted first, and `keep` is never evicted. */
static bool reserve_bytes(struct terminal_graphics *g, size_t bytes,
                          const struct graphics_image *keep)
{
    if (bytes > IMAGE_BYTES_MAX)
        return false;
    while (bytes > IMAGE_BYTES_MAX - g->bytes || (!keep && g->image_count >= IMAGE_COUNT_MAX)) {
        struct graphics_image **oldest = NULL, **unused = NULL;
        for (struct graphics_image **link = &g->images; *link; link = &(*link)->next) {
            if (*link == keep)
                continue;
            oldest = link;
            if (!(*link)->placements)
                unused = link;
        }
        if (!oldest)
            return false;
        image_remove(g, unused ? unused : oldest);
    }
    return true;
}

static bool store_image(struct terminal_graphics *g, struct graphics_image *image,
                        struct graphics_buffer *buf)
{
    struct graphics_frame *frames = calloc(4, sizeof(*frames));
    if (!frames)
        return false;
    struct graphics_image **same = image->id ? find_image(g, image->id, 0, image->alternate) : NULL;
    if (same && *same)
        image_remove(g, same);
    if (!reserve_bytes(g, image->bytes, NULL)) {
        free(frames);
        return false;
    }
    image->frames_cap = 4;
    image->frames = frames;
    image->frames[0] = (struct graphics_frame){
        .buf = buf,
        .image = { .pixels = buf->pixels, .size = image->size, .gen = next_image_gen() },
        .bytes = image->bytes,
        .gap = 0,
    };
    image->n_frames = 1;
    image->next = g->images;
    g->images = image;
    g->bytes += image->bytes;
    g->image_count++;
    return true;
}

static int extent_cells(int pixels, int cell)
{
    return (pixels + cell - 1) / cell;
}

static enum wsap_vtcore_graphics_result make_placement(struct wsap_vtcore *term,
    struct graphics_image *image, const struct wsap_vtcore_graphics *cmd,
    struct graphics_placement **out)
{
    wui_tk_vec2i cell = {.x = cmd->cell_pixels.x, .y = cmd->cell_pixels.y};
    if (cell.x <= 0 || cell.y <= 0 || cell.x > PLACEMENT_PIXELS_MAX || cell.y > PLACEMENT_PIXELS_MAX)
        return WSAP_VTCORE_GRAPHICS_INVALID;
    wui_tk_rect2i uv = {.x = cmd->source_pos.x, .y = cmd->source_pos.y};
    int w = image->size.x - uv.x, h = image->size.y - uv.y;
    uv.width = cmd->source_size.x ? wui_tk_min_i32(cmd->source_size.x, w) : w;
    uv.height = cmd->source_size.y ? wui_tk_min_i32(cmd->source_size.y, h) : h;
    wui_tk_rect2i dst = {.x = cmd->offset.x, .y = cmd->offset.y, .width = uv.width, .height = uv.height};
    if (w <= 0 || h <= 0 || dst.x >= cell.x || dst.y >= cell.y)
        return WSAP_VTCORE_GRAPHICS_INVALID;
    int64_t dw = uv.width, dh = uv.height;
    if (cmd->action == WSAP_VTCORE_GRAPHICS_SIXEL) {
        int ax = cmd->pixel_aspect.x, ay = cmd->pixel_aspect.y;
        if (ax > ay) dw = (dw * ax + ay / 2) / ay;
        if (ay > ax) dh = (dh * ay + ax / 2) / ax;
    }
    int64_t box_w = (int64_t)cmd->placement_size.x * cell.x;
    int64_t box_h = (int64_t)cmd->placement_size.y * cell.y;
    if (box_w > PLACEMENT_PIXELS_MAX || box_h > PLACEMENT_PIXELS_MAX)
        return WSAP_VTCORE_GRAPHICS_INVALID;
    if (box_w && (!box_h || box_w * dh <= box_h * dw)) {
        dh = (dh * box_w + dw / 2) / dw;
        dw = box_w;
    } else if (box_h) {
        dw = (dw * box_h + dh / 2) / dh;
        dh = box_h;
    }
    if (dw > PLACEMENT_PIXELS_MAX || dh > PLACEMENT_PIXELS_MAX)
        return WSAP_VTCORE_GRAPHICS_INVALID;
    dst.width = wui_tk_max_i32(1, (int)dw);
    dst.height = wui_tk_max_i32(1, (int)dh);
    if (box_w) dst.x += ((int)box_w - dst.width) / 2;
    if (box_h) dst.y += ((int)box_h - dst.height) / 2;
    wui_tk_vec2i extent = {
        .x = extent_cells((int)(box_w ? box_w : dst.x + dst.width), cell.x),
        .y = extent_cells((int)(box_h ? box_h : dst.y + dst.height), cell.y),
    };
    int count = wui_tk_min_i32(extent_cells(dst.y + dst.height, cell.y), cmd->grid.y - cmd->cursor.y);
    if (count <= 0)
        return WSAP_VTCORE_GRAPHICS_INVALID;
    struct graphics_placement *p = malloc(sizeof(*p) + (size_t)count * sizeof(p->rows[0]));
    if (!p)
        return WSAP_VTCORE_GRAPHICS_NO_SPACE;
    *p = (struct graphics_placement){
        .image = image, .uv = uv, .dst = dst, .cell = cell, .extent = extent,
        .col = cmd->cursor.x, .count = count, .z = cmd->z_index,
        .id = image->id ? cmd->placement_id : 0,
    };
    wsap_vtcore_graphics_rows(term, true, cmd->cursor.y, count, p->rows);
    placement_update_row_bounds(p);
    *out = p;
    return WSAP_VTCORE_GRAPHICS_OK;
}

static void store_placement(struct terminal_graphics *g, struct graphics_placement *p)
{
    if (p->id) {
        for (struct graphics_placement **link = &g->placements; *link; link = &(*link)->next) {
            if ((*link)->image == p->image && (*link)->id == p->id) {
                placement_remove(g, link);
                break;
            }
        }
    }
    if (g->placement_count == PLACEMENT_COUNT_MAX)
        placement_remove(g, &g->placements);
    struct graphics_placement **link = &g->placements;
    while (*link && ((*link)->z < p->z || ((*link)->z == p->z && (*link)->image->id <= p->image->id)))
        link = &(*link)->next;
    p->next = *link;
    *link = p;
    p->image->refs++;
    p->image->placements++;
    if (p->image->sixel)
        g->sixel_placements++;
    g->screen_placements[p->image->alternate ? 1 : 0]++;
    g->placement_count++;
    g->mutation_gen++;
}

static int first_column(const struct graphics_placement *p)
{
    return p->col + p->dst.x / p->cell.x;
}

static int end_column(const struct graphics_placement *p)
{
    return p->col + extent_cells(p->dst.x + p->dst.width, p->cell.x);
}

static bool covers_column(const struct graphics_placement *p, int first, int end)
{
    return first < end_column(p) && end > first_column(p);
}

static int cut_offset(const struct graphics_placement *p, int band)
{
    int lo = 0, hi = p->n_cuts;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (p->cuts[mid].band < band) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

/* Records erased spans in cell coordinates so they scale with the image.
 * If the span budget is full, drop the band rather than keep erased pixels. */
static void cut_band(struct graphics_placement *p, int band, int first, int end)
{
    enum { CUT_LIMIT = 1024 };
    first = wui_tk_max_i32(first, first_column(p));
    end = wui_tk_min_i32(end, end_column(p));
    int at = cut_offset(p, band);
    while (at < p->n_cuts && p->cuts[at].band == band && p->cuts[at].end < first)
        at++;
    int stop = at;
    while (stop < p->n_cuts && p->cuts[stop].band == band && p->cuts[stop].first <= end) {
        first = wui_tk_min_i32(first, p->cuts[stop].first);
        end = wui_tk_max_i32(end, p->cuts[stop].end);
        stop++;
    }
    bool whole = first == first_column(p) && end == end_column(p);
    int count = p->n_cuts - (stop - at) + !whole;
    if (count > CUT_LIMIT || !wui_tk_grow_i32(&p->cuts, &p->cut_cap, count, sizeof(*p->cuts))) {
        p->rows[band] = 0;
        return;
    }
    if (p->n_cuts > stop)
        memmove(p->cuts + at + !whole, p->cuts + stop,
                (size_t)(p->n_cuts - stop) * sizeof(*p->cuts));
    p->n_cuts = count;
    if (whole) p->rows[band] = 0;
    else p->cuts[at] = (struct graphics_cut){band, first, end};
}

static bool covers_row(const struct graphics_placement *p, uint64_t row)
{
    if (!row || row < p->min_row || row > p->max_row)
        return false;
    for (int i = p->dst.y / p->cell.y; i < p->count; i++)
        if (p->rows[i] == row) return true;
    return false;
}

static bool rows_capture(struct terminal_graphics *g, struct wsap_vtcore *term,
                         bool live, int first, int count)
{
    if (!wui_tk_grow_i32(&g->row_ids, &g->row_cap, count, sizeof(*g->row_ids)))
        return false;
    wsap_vtcore_graphics_rows(term, live, first, count, g->row_ids);
    return true;
}

static bool index_view(struct terminal_graphics *g, struct wsap_vtcore *term,
                       bool live_view, int rows)
{
    if (!wui_tk_grow_i32(&g->view_rows, &g->view_cap, rows, sizeof(*g->view_rows)) ||
        !rows_capture(g, term, live_view, 0, rows))
        return false;
    bool sorted = true;
    uint64_t prev = 0;
    for (int y = 0; y < rows; y++) {
        uint64_t id = g->row_ids[y];
        g->view_rows[y] = (struct graphics_row){id, y};
        if (y > 0 && id < prev)
            sorted = false;
        prev = id;
    }
    if (!sorted) {
        for (int i = 1; i < rows; i++) {
            struct graphics_row key = g->view_rows[i];
            int j = i - 1;
            while (j >= 0 && g->view_rows[j].id > key.id) {
                g->view_rows[j + 1] = g->view_rows[j];
                j--;
            }
            g->view_rows[j + 1] = key;
        }
    }
    return true;
}

/* Copies active-screen placements and freezes each placement's current frame
 * buffer so commands inside an open mode 2026 frame do not alter what paints. */
static void hold_placements(struct terminal_graphics *g, struct wsap_vtcore *term,
                            const struct wsap_vtcore_graphics *cmd)
{
    release_held(g);
    g->mutation_gen++;
    if (!g->screen_placements[cmd->alternate ? 1 : 0] || cmd->grid.y <= 0 ||
        !index_view(g, term, wsap_vtcore_scrollback(term).offset == 0, cmd->grid.y))
        return;
    g->held_rows = cmd->grid.y;
    struct graphics_placement **tail = &g->held;
    for (const struct graphics_placement *p = g->placements; p; p = p->next) {
        if (p->image->alternate != cmd->alternate)
            continue;
        size_t size = sizeof(*p) + (size_t)p->count * sizeof(p->rows[0]);
        size_t cuts = (size_t)p->n_cuts * sizeof(*p->cuts);
        struct graphics_placement *copy = malloc(size);
        struct graphics_cut *spans = cuts ? malloc(cuts) : NULL;
        if (!copy || (cuts && !spans)) {
            free(copy);
            free(spans);
            return;
        }
        memcpy(copy, p, size);
        if (cuts)
            memcpy(spans, p->cuts, cuts);
        const struct graphics_frame *frame = &p->image->frames[p->image->current];
        copy->next = NULL;
        copy->image = NULL;
        copy->held_buf = frame->buf;
        copy->held_buf->refs++;
        copy->held_image = frame->image;
        copy->cuts = spans;
        copy->cut_cap = p->n_cuts;
        *tail = copy;
        tail = &copy->next;
    }
}

static void erase_region(struct terminal_graphics *g, struct wsap_vtcore *term,
                         const struct wsap_vtcore_graphics *cmd)
{
    if (!g->screen_placements[cmd->alternate ? 1 : 0] ||
        (cmd->sixel_only && !g->sixel_placements))
        return;
    int x = cmd->source_pos.x, w = cmd->source_size.x;
    int y = cmd->source_pos.y, h = cmd->source_size.y;
    if (w <= 0 || h <= 0 || !rows_capture(g, term, true, y, h))
        return;
    uint64_t erase_min = UINT64_MAX, erase_max = 0;
    for (int j = 0; j < h; j++) {
        uint64_t id = g->row_ids[j];
        if (id) {
            if (id < erase_min) erase_min = id;
            if (id > erase_max) erase_max = id;
        }
    }
    if (erase_min > erase_max)
        return;
    bool removed = false;
    for (struct graphics_placement **link = &g->placements; *link;) {
        struct graphics_placement *p = *link;
        if (p->image->alternate != cmd->alternate || (cmd->sixel_only && !p->image->sixel) ||
            p->max_row < erase_min || p->min_row > erase_max ||
            !covers_column(p, x, x + w)) {
            link = &p->next;
            continue;
        }
        bool any = false;
        bool modified = false;
        for (int band = 0; band < p->count; band++) {
            uint64_t rid = p->rows[band];
            if (rid && rid >= erase_min && rid <= erase_max) {
                for (int j = 0; j < h; j++) {
                    if (rid == g->row_ids[j]) {
                        cut_band(p, band, x, x + w);
                        modified = true;
                        break;
                    }
                }
            }
            any |= p->rows[band] != 0;
        }
        if (modified)
            g->mutation_gen++;
        if (any) {
            if (modified)
                placement_update_row_bounds(p);
            link = &p->next;
        } else {
            placement_remove(g, link);
            removed = true;
        }
    }
    if (removed)
        free_unplaced(g, true, cmd->alternate, 0, false);
}

static enum wsap_vtcore_graphics_result delete_images(struct terminal_graphics *g,
    struct wsap_vtcore *term, const struct wsap_vtcore_graphics *cmd,
    struct wsap_vtcore_graphics_reply *reply)
{
    char mode = cmd->delete_mode;
    bool hard = mode >= 'A' && mode <= 'Z';
    if (hard) mode += 'a' - 'A';
    if (mode == 'f') {
        if (!cmd->image_id && !cmd->image_number)
            return WSAP_VTCORE_GRAPHICS_INVALID;
        struct graphics_image **target = find_image(g, cmd->image_id, cmd->image_number,
                                                    cmd->alternate);
        struct graphics_image *image = *target;
        if (!image || image->sixel)
            return WSAP_VTCORE_GRAPHICS_OK;
        if (cmd->image_number)
            reply->image_id = image->id;
        if (image->n_frames <= 1) {
            if (hard)
                image_remove(g, target);
            return WSAP_VTCORE_GRAPHICS_OK;
        }
        /* Kitty passes the 1-based frame index in `r`, which the parser places
         * in placement_size.y for delete commands; zero defaults to frame 1. */
        int frame = cmd->placement_size.y;
        if (frame <= 0)
            frame = 1;
        if (frame > image->n_frames)
            frame = image->n_frames;
        int idx = frame - 1;
        size_t removed = image->frames[idx].bytes;
        buffer_unref(image->frames[idx].buf);
        if (idx < image->n_frames - 1)
            memmove(&image->frames[idx], &image->frames[idx + 1],
                    (size_t)(image->n_frames - 1 - idx) * sizeof(image->frames[0]));
        image->n_frames--;
        image->bytes -= removed;
        g->bytes -= removed;
        if (image->current >= image->n_frames)
            image->current = image->n_frames - 1;
        else if (image->current > idx)
            image->current--;
        if (image->n_frames < 2)
            image->playing = false;
        g->mutation_gen++;
        return WSAP_VTCORE_GRAPHICS_OK;
    }
    int col = cmd->source_pos.x - 1, row = cmd->source_pos.y - 1;
    if (mode == 'c') {
        col = cmd->cursor.x;
        row = cmd->cursor.y;
    }
    uint32_t target_id = cmd->image_id;
    if ((mode == 'i' && !target_id) || mode == 'n') {
        if (!cmd->image_number)
            return WSAP_VTCORE_GRAPHICS_INVALID;
        struct graphics_image *image = *find_image(g, 0, cmd->image_number, cmd->alternate);
        if (!image)
            return WSAP_VTCORE_GRAPHICS_OK;
        target_id = image->id;
        reply->image_id = target_id;
    }
    if (((mode == 'x' || mode == 'p' || mode == 'q') && col < 0) ||
        ((mode == 'y' || mode == 'p' || mode == 'q') && row < 0))
        return WSAP_VTCORE_GRAPHICS_INVALID;
    if (mode == 'a' && !rows_capture(g, term, true, 0, cmd->grid.y))
        return WSAP_VTCORE_GRAPHICS_NO_SPACE;
    uint64_t row_id = 0;
    if (mode == 'y' || mode == 'p' || mode == 'q' || mode == 'c')
        wsap_vtcore_graphics_rows(term, true, row, 1, &row_id);
    for (struct graphics_placement **link = &g->placements; *link;) {
        struct graphics_placement *p = *link;
        bool match = false;
        if (p->image->alternate == cmd->alternate && !p->image->sixel) {
            switch (mode) {
            case 'a':
                for (int y = 0; y < cmd->grid.y && !match; y++)
                    match = covers_row(p, g->row_ids[y]);
                break;
            case 'i':
            case 'n':
                match = p->image->id == target_id &&
                        (!cmd->placement_id || p->id == cmd->placement_id);
                break;
            case 'r': match = p->image->id && p->image->id >= (uint32_t)cmd->source_pos.x &&
                                             p->image->id <= (uint32_t)cmd->source_pos.y; break;
            case 'z': match = p->z == cmd->z_index; break;
            case 'x': match = covers_column(p, col, col + 1); break;
            case 'y': match = covers_row(p, row_id); break;
            case 'q': if (p->z != cmd->z_index) break;
                /* fall through */
            case 'c': case 'p': match = covers_column(p, col, col + 1) && covers_row(p, row_id); break;
            }
        }
        if (match) {
            struct graphics_image *image = p->image;
            placement_remove(g, link);
            if (hard && !image->placements) {
                struct graphics_image **target = &g->images;
                while (*target != image) target = &(*target)->next;
                image_remove(g, target);
            }
        } else {
            link = &p->next;
        }
    }
    if (hard && (mode == 'i' || mode == 'n') && !cmd->placement_id)
        free_unplaced(g, false, cmd->alternate, target_id, true);
    free_unplaced(g, true, cmd->alternate, 0, false);
    return WSAP_VTCORE_GRAPHICS_OK;
}

static enum wsap_vtcore_graphics_result store_frame(struct terminal_graphics *g,
                                                    struct graphics_image *image,
                                                    const struct wsap_vtcore_graphics *cmd)
{
    if (cmd->frame_target > (uint32_t)image->n_frames)
        return WSAP_VTCORE_GRAPHICS_NOT_FOUND;
    struct graphics_decoded frame = {0};
    enum wsap_vtcore_graphics_result result = decode(cmd, &frame);
    if (result != WSAP_VTCORE_GRAPHICS_OK)
        return result;
    if (!wui_tk_vec2i_eq(frame.size, image->size) ||
        image->n_frames >= FRAME_COUNT_MAX) {
        buffer_unref(frame.buf);
        return image->n_frames >= FRAME_COUNT_MAX ? WSAP_VTCORE_GRAPHICS_NO_SPACE
                                                  : WSAP_VTCORE_GRAPHICS_INVALID;
    }
    if (!reserve_bytes(g, frame.bytes, image)) {
        buffer_unref(frame.buf);
        return WSAP_VTCORE_GRAPHICS_NO_SPACE;
    }
    if (image->n_frames == image->frames_cap) {
        if (!wui_tk_grow_i32(&image->frames, &image->frames_cap, image->n_frames + 1,
                       sizeof(*image->frames))) {
            buffer_unref(frame.buf);
            return WSAP_VTCORE_GRAPHICS_NO_SPACE;
        }
    }
    uint32_t *pixels = frame.buf->pixels;
    /* A frame that names a background composes over it with the straight
     * alpha of its pixels. Full frames are the only sizes accepted. */
    if (cmd->frame_target &&
        cmd->source_size.x == 0 && cmd->source_size.y == 0 &&
        cmd->source_pos.x == 0 && cmd->source_pos.y == 0 &&
        cmd->offset.x == 0 && cmd->offset.y == 0) {
        const uint32_t *below = image->frames[cmd->frame_target - 1].buf->pixels;
        size_t count = frame.bytes / sizeof(*pixels);
        for (size_t i = 0; i < count; i++) {
            unsigned a = pixels[i] >> 24;
            if (a == 255u) continue;
            if (a == 0u) {
                pixels[i] = below[i] | 0xFF000000u;
                continue;
            }
            unsigned inv = 255u - a;
            /* Exact for all 8-bit inputs: matches (below_c * inv) / 255. */
            unsigned br = (below[i] >> 16 & 255u) * inv;
            unsigned bg = (below[i] >> 8 & 255u) * inv;
            unsigned bb = (below[i] & 255u) * inv;
            unsigned r = (pixels[i] >> 16 & 255u) + ((br + 1u + (br >> 8)) >> 8);
            unsigned gch = (pixels[i] >> 8 & 255u) + ((bg + 1u + (bg >> 8)) >> 8);
            unsigned b = (pixels[i] & 255u) + ((bb + 1u + (bb >> 8)) >> 8);
            pixels[i] = 0xFF000000u | r << 16 | gch << 8 | b;
        }
    }
    image->frames[image->n_frames] = (struct graphics_frame){
        .buf = frame.buf,
        .bytes = frame.bytes,
        .gap = cmd->frame_gap ? cmd->frame_gap : 40,
        .image = {
            .pixels = pixels,
            .size = image->size,
            .gen = next_image_gen(),
        },
    };
    image->n_frames++;
    image->bytes += frame.bytes;
    g->bytes += frame.bytes;
    g->mutation_gen++;

    return WSAP_VTCORE_GRAPHICS_OK;
}

static enum wsap_vtcore_graphics_result play_image(struct terminal_graphics *g,
                                                  struct graphics_image *image,
                                                  const struct wsap_vtcore_graphics *cmd)
{
    if (cmd->frame > (uint32_t)image->n_frames || cmd->frame_target > (uint32_t)image->n_frames)
        return WSAP_VTCORE_GRAPHICS_NOT_FOUND;
    if (cmd->frame) image->current = (int)cmd->frame - 1;
    if (cmd->animation) {
        image->playing = cmd->animation != 1;
        /* One loop count plays once forever; two plays twice, and so on. */
        image->loops_left = cmd->loops == 0 ? 1 : cmd->loops == 1 ? UINT32_MAX
                                                                    : cmd->loops - 1;
        image->frame_start_pending = true;
    }
    if (cmd->frame_gap) {
        int at = cmd->frame_target ? (int)cmd->frame_target - 1 : image->current;
        image->frames[at].gap = cmd->frame_gap;
    }
    g->mutation_gen++;
    return WSAP_VTCORE_GRAPHICS_OK;
}

enum wsap_vtcore_graphics_result terminal_graphics_receive(
    void *ud, const struct wsap_vtcore_graphics *cmd, struct wsap_vtcore_graphics_reply *reply)
{
    struct terminal *t = ud;
    struct terminal_graphics *g = t->graphics;
    switch (cmd->action) {
    case WSAP_VTCORE_GRAPHICS_FRAME:
    case WSAP_VTCORE_GRAPHICS_ANIMATE: {
        struct graphics_image *image = g
            ? *find_image(g, cmd->image_id, cmd->image_number, cmd->alternate) : NULL;
        if (!image || image->sixel)
            return WSAP_VTCORE_GRAPHICS_NOT_FOUND;
        if (cmd->image_number) reply->image_id = image->id;
        if (cmd->action == WSAP_VTCORE_GRAPHICS_FRAME)
            return store_frame(g, image, cmd);
        return play_image(g, image, cmd);
    }
    case WSAP_VTCORE_GRAPHICS_RESET:
        if (g) {
            release_held(g);
            while (g->images) image_remove(g, &g->images);
            g->mutation_gen++;
        }
        return WSAP_VTCORE_GRAPHICS_OK;
    case WSAP_VTCORE_GRAPHICS_DISCARD_SCREEN:
        if (g) discard_screen(g, cmd->alternate);
        return WSAP_VTCORE_GRAPHICS_OK;
    case WSAP_VTCORE_GRAPHICS_ERASE:
        if (g) erase_region(g, t->session.term, cmd);
        return WSAP_VTCORE_GRAPHICS_OK;
    case WSAP_VTCORE_GRAPHICS_HOLD:
        if (g) hold_placements(g, t->session.term, cmd);
        return WSAP_VTCORE_GRAPHICS_OK;
    case WSAP_VTCORE_GRAPHICS_DELETE:
        return g ? delete_images(g, t->session.term, cmd, reply) : WSAP_VTCORE_GRAPHICS_OK;
    default: break;
    }
    bool place = cmd->action == WSAP_VTCORE_GRAPHICS_SIXEL ||
        cmd->action == WSAP_VTCORE_GRAPHICS_TRANSMIT_AND_PLACE || cmd->action == WSAP_VTCORE_GRAPHICS_PLACE;
    bool transmit = cmd->action != WSAP_VTCORE_GRAPHICS_PLACE;
    struct graphics_decoded decoded = {0};
    struct graphics_image *image = NULL;
    if (transmit) {
        enum wsap_vtcore_graphics_result result = decode(cmd, &decoded);
        if (result != WSAP_VTCORE_GRAPHICS_OK)
            return result;
        if (cmd->action == WSAP_VTCORE_GRAPHICS_QUERY ||
            (!place && !cmd->image_id && !cmd->image_number)) {
            buffer_unref(decoded.buf);
            return WSAP_VTCORE_GRAPHICS_OK;
        }
        image = calloc(1, sizeof(*image));
        if (!image) {
            buffer_unref(decoded.buf);
            return WSAP_VTCORE_GRAPHICS_NO_SPACE;
        }
        *image = (struct graphics_image){
            .size = decoded.size,
            .bytes = decoded.bytes,
            .refs = 1,
            .id = cmd->image_id,
            .number = cmd->image_number,
            .alternate = cmd->alternate,
            .sixel = cmd->action == WSAP_VTCORE_GRAPHICS_SIXEL,
        };
    } else {
        image = g ? *find_image(g, cmd->image_id, cmd->image_number, cmd->alternate) : NULL;
        if (!image)
            return WSAP_VTCORE_GRAPHICS_NOT_FOUND;
        if (cmd->image_number) reply->image_id = image->id;
    }
    if (!g) {
        g = calloc(1, sizeof(*g));
        if (!g) {
            if (transmit) {
                buffer_unref(decoded.buf);
                image_unref(image);
            }
            return WSAP_VTCORE_GRAPHICS_NO_SPACE;
        }
        t->graphics = g;
    }
    if (transmit && image->number && !image->id) {
        do {
            image->id = ++g->next_id;
        } while (*find_image(g, image->id, 0, image->alternate));
    }
    struct graphics_placement *p = NULL;
    if (place) {
        enum wsap_vtcore_graphics_result result = make_placement(t->session.term, image, cmd, &p);
        if (result != WSAP_VTCORE_GRAPHICS_OK) {
            if (transmit) {
                buffer_unref(decoded.buf);
                image_unref(image);
            }
            return result;
        }
    }
    if (transmit) {
        if (!store_image(g, image, decoded.buf)) {
            free(p);
            buffer_unref(decoded.buf);
            image_unref(image);
            return WSAP_VTCORE_GRAPHICS_NO_SPACE;
        }
        if (image->id && image->number)
            reply->image_id = image->id;
    }
    if (p) {
        reply->extent = (struct wsap_vtcore_vector2i){p->extent.x, p->extent.y};
        wsap_vtcore_graphics_track_rows(t->session.term, cmd->cursor.y, p->count);
        store_placement(g, p);
    }
    return WSAP_VTCORE_GRAPHICS_OK;
}

uint64_t terminal_graphics_next_ms(const struct terminal *t, uint64_t now_ms)
{
    if (!t || !t->graphics_next_ms)
        return 0;
    return t->graphics_next_ms <= now_ms ? now_ms + 1 : t->graphics_next_ms;
}

static inline int find_row(const struct terminal_graphics *g, int count, uint64_t id)
{
    if (!id)
        return -1;
    const struct graphics_row *rows = g->view_rows;
    int lo = 0, hi = count;
    while (lo < hi) {
        int mid = lo + ((hi - lo) >> 1);
        uint64_t mid_id = rows[mid].id;
        if (mid_id < id)
            lo = mid + 1;
        else if (mid_id > id)
            hi = mid;
        else
            return rows[mid].y;
    }
    return -1;
}

static int scale_pixels(int px, int target, int base)
{
    return wui_tk_sat_i32(((int64_t)px * target + base / 2) / base);
}

/* Advances animation state to `now_ms` and returns the active frame. */
static const struct graphics_frame *frame_select(struct graphics_image *image, uint64_t now_ms)
{
    if (!image->playing || image->n_frames < 2)
        return &image->frames[image->current];
    /* The first frame of a new playback starts at the frame that follows
     * the control command. */
    if (image->frame_start_pending) {
        image->frame_since_ms = now_ms;
        image->frame_start_pending = false;
    }
    /* Gapless frames are skipped instantly; the gap of a frame times the
     * wait before the next one. */
    for (int steps = 0; steps < FRAME_COUNT_MAX * 2; steps++) {
        const struct graphics_frame *f = &image->frames[image->current];
        int32_t gap = f->gap < 0 ? 0 : f->gap;
        uint64_t due = image->frame_since_ms + (uint64_t)gap;
        if (now_ms < due)
            break;
        image->frame_since_ms = due;
        if (++image->current == image->n_frames) {
            if (image->loops_left == 1 && image->loops_left != UINT32_MAX) {
                image->playing = false;
                image->current = 0;
                return &image->frames[0];
            }
            if (image->loops_left != UINT32_MAX) image->loops_left--;
            image->current = 0;
        }
        if (image->frames[image->current].gap >= 0 && image->frame_since_ms == due)
            break;
    }
    return &image->frames[image->current];
}

static bool draw_image_clip(wui_tk_scene *scene, const struct graphics_placement *p,
                            const wui_tk_image_ref *frame, wui_tk_rect2i dst, wui_tk_rect2i clip)
{
    return wui_tk_scene_push_clip_px(scene, clip) == WUI_TK_OK &&
           wui_tk_scene_add_cpu_image_rect_px(
               scene, dst, frame,
               &(wui_tk_cpu_image_options){ .uv = p->uv }) == WUI_TK_OK &&
           wui_tk_scene_pop_clip_px(scene) == WUI_TK_OK;
}

static struct graphics_buffer *draw_placement(const struct terminal_graphics *g,
                                              wui_tk_scene *scene,
                                              struct graphics_placement *p, wui_tk_rect2i bounds,
                                              wui_tk_vec2i cell, int count, uint64_t now_ms)
{
    wui_tk_rect2i dst = {
        .x = wui_tk_sat_i32((int64_t)bounds.x + (int64_t)p->col * cell.x +
                            scale_pixels(p->dst.x, cell.x, p->cell.x)),
        .width = wui_tk_max_i32(1, scale_pixels(p->dst.width, cell.x, p->cell.x)),
        .height = wui_tk_max_i32(1, scale_pixels(p->dst.height, cell.y, p->cell.y)),
    };
    int offset = scale_pixels(p->dst.y, cell.y, p->cell.y);
    struct graphics_buffer *frame_buf = NULL;
    const wui_tk_image_ref *frame_ref = NULL;
    bool drew = false;
    for (int i = 0; i < p->count;) {
        int y = find_row(g, count, p->rows[i]);
        if (y < 0) { i++; continue; }
        int start = i++;
        int cut = cut_offset(p, start);
        bool clipped = cut < p->n_cuts && p->cuts[cut].band == start;
        if (!clipped)
            while (i < p->count && (cut == p->n_cuts || i < p->cuts[cut].band) &&
                   find_row(g, count, p->rows[i]) == y + i - start)
                i++;
        wui_tk_rect2i clip = {
            .x = bounds.x, .y = wui_tk_sat_i32((int64_t)bounds.y + (int64_t)y * cell.y),
            .width = bounds.width, .height = wui_tk_sat_i32((int64_t)(i - start) * cell.y),
        };
        dst.y = wui_tk_sat_i32((int64_t)clip.y + offset - (int64_t)start * cell.y);
        clip = wui_tk_rect2i_intersect(clip, dst);
        if (wui_tk_rect2i_is_empty(clip))
            continue;
        int left = clip.x, right = wui_tk_rect2i_end(clip).x;
        while (cut < p->n_cuts && p->cuts[cut].band == start && left < right) {
            const struct graphics_cut *span = &p->cuts[cut++];
            int x = wui_tk_sat_i32((int64_t)bounds.x + (int64_t)span->first * cell.x);
            int stop = wui_tk_min_i32(x, right);
            if (stop > left) {
                if (!frame_ref) {
                    if (p->held_buf) {
                        frame_buf = p->held_buf;
                        frame_ref = &p->held_image;
                    } else {
                        const struct graphics_frame *f = frame_select(p->image, now_ms);
                        frame_buf = f->buf;
                        frame_ref = &f->image;
                    }
                }
                wui_tk_rect2i piece = clip;
                piece.x = left;
                piece.width = stop - left;
                if (!draw_image_clip(scene, p, frame_ref, dst, piece))
                    return drew ? frame_buf : NULL;
                drew = true;
            }
            x = wui_tk_sat_i32((int64_t)bounds.x + (int64_t)span->end * cell.x);
            left = wui_tk_max_i32(left, x);
        }
        if (right > left) {
            if (!frame_ref) {
                if (p->held_buf) {
                    frame_buf = p->held_buf;
                    frame_ref = &p->held_image;
                } else {
                    const struct graphics_frame *f = frame_select(p->image, now_ms);
                    frame_buf = f->buf;
                    frame_ref = &f->image;
                }
            }
            clip.x = left;
            clip.width = right - left;
            if (!draw_image_clip(scene, p, frame_ref, dst, clip))
                return drew ? frame_buf : NULL;
            drew = true;
        }
    }
    return drew ? frame_buf : NULL;
}

struct terminal_graphics_layers terminal_graphics_capture(struct terminal *t, wui_tk_rect2i bounds,
                                                            int rows, bool live_view, uint64_t now_ms)
{
    struct terminal_graphics_layers result = {0};
    t->graphics_next_ms = 0;
    struct terminal_graphics *g = t->graphics;
    if (!g)
        return result;
    bool sync = wsap_vtcore_sync_frame(t->session.term) != 0;
    if (!sync)
        release_held(g);
    bool alternate = wsap_vtcore_modes(t->session.term).alternate;
    if ((!sync && !g->screen_placements[alternate ? 1 : 0]) ||
        (sync && !g->held)) {
        if (g->cached_valid || g->n_frame_refs > 0)
            clear_frame(g);
        return result;
    }
    int view_rows = sync ? g->held_rows : rows;
    if (rows <= 0 || view_rows <= 0 || wui_tk_rect2i_is_empty(bounds)) {
        if (g->cached_valid || g->n_frame_refs > 0)
            clear_frame(g);
        return result;
    }
    const wui_tk_grid_cell_metrics *m = terminal_font_metrics(t);
    wui_tk_vec2i cell = {.x = m->cell_w, .y = m->cell_h};
    if (cell.x <= 0 || cell.y <= 0) {
        if (g->cached_valid || g->n_frame_refs > 0)
            clear_frame(g);
        return result;
    }
    const struct wsap_vtcore_view *snap_view =
        t->snapshot ? wsap_vtcore_snapshot_view(t->snapshot) : NULL;
    uint64_t view_version = snap_view ? snap_view->version : 0;
    if (g->cached_valid &&
        view_version != 0 &&
        view_version == g->cached_view_version &&
        g->mutation_gen == g->cached_mutation_gen &&
        wui_tk_rect2i_eq(bounds, g->cached_bounds) &&
        wui_tk_vec2i_eq(cell, g->cached_cell) &&
        rows == g->cached_rows &&
        sync == g->cached_sync &&
        alternate == g->cached_alternate &&
        live_view == g->cached_live_view &&
        (g->cached_next_ms == 0 || now_ms < g->cached_next_ms)) {
        t->graphics_next_ms = g->cached_next_ms;
        return g->cached_result;
    }
    clear_frame(g);
    struct graphics_placement **list = sync ? &g->held : &g->placements;
    if (!*list || (!sync && !index_view(g, t->session.term, live_view, rows)))
        return result;
    bool prune = !sync && live_view && !wsap_vtcore_graphics_has_history(t->session.term);
    for (int layer = 0; layer < GRAPHICS_LAYERS; layer++)
        if (wui_tk_scene_push_clip_px(&g->scenes[layer], bounds) != WUI_TK_OK)
            return result;
    uint64_t next_ms = 0;
    bool pruned = false;
    for (struct graphics_placement **link = list; *link;) {
        struct graphics_placement *p = *link;
        if (sync || p->image->alternate == alternate) {
            if (prune) {
                bool any = false;
                uint64_t min_row = UINT64_MAX, max_row = 0;
                for (int i = 0; i < p->count; i++) {
                    if (find_row(g, view_rows, p->rows[i]) < 0)
                        p->rows[i] = 0;
                    if (p->rows[i]) {
                        any = true;
                        if (p->rows[i] < min_row) min_row = p->rows[i];
                        if (p->rows[i] > max_row) max_row = p->rows[i];
                    }
                }
                p->min_row = min_row;
                p->max_row = max_row;
                if (!any) {
                    placement_remove(g, link);
                    pruned = true;
                    continue;
                }
            }
            enum graphics_layer layer = p->z < INT32_MIN / 2 ? BEHIND_CELLS :
                                        p->z < 0 ? BEHIND_TEXT : ABOVE_TEXT;
            struct graphics_buffer *drawn =
                draw_placement(g, &g->scenes[layer], p, bounds, cell, view_rows, now_ms);
            if (drawn) {
                drawn->refs++;
                g->frame_refs[g->n_frame_refs++] = drawn;
                if (!sync && p->image->playing && p->image->n_frames >= 2) {
                    int32_t gap = p->image->frames[p->image->current].gap;
                    uint64_t due = p->image->frame_since_ms + (uint64_t)(gap < 0 ? 0 : gap);
                    if (due <= now_ms)
                        due = now_ms + 1;
                    if (!next_ms || due < next_ms)
                        next_ms = due;
                }
            }
        }
        link = &p->next;
    }
    if (pruned)
        free_unplaced(g, true, alternate, 0, false);
    const wui_tk_scene **layers[] = {&result.behind_cells, &result.behind_text, &result.above_text};
    for (int layer = 0; layer < GRAPHICS_LAYERS; layer++) {
        wui_tk_scene *scene = &g->scenes[layer];
        if (wui_tk_scene_pop_clip_px(scene) == WUI_TK_OK && scene->op_count > 2 &&
            wui_tk_scene_is_valid(scene))
            *layers[layer] = scene;
    }
    t->graphics_next_ms = next_ms;
    if (view_version != 0) {
        g->cached_result = result;
        g->cached_view_version = view_version;
        g->cached_mutation_gen = g->mutation_gen;
        g->cached_next_ms = next_ms;
        g->cached_bounds = bounds;
        g->cached_cell = cell;
        g->cached_rows = rows;
        g->cached_sync = sync;
        g->cached_alternate = alternate;
        g->cached_live_view = live_view;
        g->cached_valid = true;
    }
    return result;
}
