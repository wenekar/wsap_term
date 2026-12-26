#include "gstore.h"
#include "internal.h"
#include "unicode/grapheme.h"

#include <stdlib.h>
#include <string.h>

#define GSTORE_MAX_ENTRIES 0x00FFFFFFu

enum {
    GENTRY_LEN_MASK      = 0x003Fu,
    GENTRY_METRICS_VALID = 0x0040u,
    GENTRY_WIDTH_WIDE    = 0x0080u,
    GENTRY_PRES_EMOJI    = 0x0100u,
    GENTRY_PRES_TEXT     = 0x0200u,
};

struct gentry {
    union {
        uint32_t offset;
        uint32_t next_free;
    };
    /* Low 6 bits store codepoint length; high bits cache display width and presentation. */
    uint16_t len;
    bool mark;
    bool allocated;
    uint32_t cp0;
    uint32_t cp1;
};

_Static_assert(sizeof(struct gentry) == 16,
               "struct gentry must stay 16 bytes (4 entries per cache line)");

struct gslot {
    uint32_t hash;
    uint32_t entry_idx;
};

struct gstore {
    struct wsap_vtcore *term;
    uint32_t *arena;
    size_t arena_len;
    size_t arena_cap;

    struct gentry *entries;
    uint32_t entries_count;
    uint32_t entries_cap;
    uint32_t free_head;

    uint32_t live_count;
    uint32_t last_live;
    uint32_t sweep_threshold;
    uint32_t pin_depth;

    struct gslot *slots;
    size_t slot_count;
};

static uint64_t hash_cps(const uint32_t *cps, int len)
{
    uint64_t h = HASH64_BASIS;
    for (int i = 0; i < len; i++)
        h = hash64_step(h, cps[i]);
    return hash64_finish(h);
}

static inline bool gentry_matches(const struct gstore *g, const struct gentry *e,
                                  const uint32_t *cps, int n)
{
    if ((int)(e->len & GENTRY_LEN_MASK) != n)
        return false;
    if (e->cp0 != cps[0] || e->cp1 != cps[1])
        return false;
    if (n == 2)
        return true;
    return !memcmp(&g->arena[e->offset], &cps[2], (size_t)(n - 2) * sizeof(*cps));
}

int wsap_vtcore_gstore_expand(const struct gstore *g, uint32_t handle, uint32_t *cps, int cap)
{
    if (cap <= 0)
        return 0;
    if (!g || !wsap_vtcore_grapheme_is_handle(handle)) {
        cps[0] = handle;
        return 1;
    }
    uint32_t idx = handle - WSAP_VTCORE_GRAPHEME_HANDLE_BASE;
    if (idx >= g->entries_count || !g->entries[idx].allocated) {
        cps[0] = 0xFFFD;
        return 1;
    }
    const struct gentry *e = &g->entries[idx];
    int n = (int)(e->len & GENTRY_LEN_MASK);
    if (n > cap) {
        cps[0] = 0xFFFD;
        return 1;
    }
    cps[0] = e->cp0;
    cps[1] = e->cp1;
    if (n > 2)
        memcpy(&cps[2], &g->arena[e->offset], (size_t)(n - 2) * sizeof(*cps));
    return n;
}

bool wsap_vtcore_gstore_get_metrics(const struct gstore *g, uint32_t handle,
                                    int *width, uint16_t *pres_flags)
{
    if (!g || !wsap_vtcore_grapheme_is_handle(handle))
        return false;
    uint32_t idx = handle - WSAP_VTCORE_GRAPHEME_HANDLE_BASE;
    if (idx >= g->entries_count || !g->entries[idx].allocated)
        return false;
    uint16_t meta = g->entries[idx].len;
    if (!(meta & GENTRY_METRICS_VALID))
        return false;
    *width = (meta & GENTRY_WIDTH_WIDE) ? 2 : 1;
    *pres_flags = (uint16_t)(((meta & GENTRY_PRES_EMOJI) ? CELL_EMOJI : 0) |
                             ((meta & GENTRY_PRES_TEXT) ? CELL_TEXT : 0));
    return true;
}

void wsap_vtcore_gstore_set_metrics(struct gstore *g, uint32_t handle,
                                    int width, uint16_t pres_flags)
{
    if (!g || !wsap_vtcore_grapheme_is_handle(handle))
        return;
    uint32_t idx = handle - WSAP_VTCORE_GRAPHEME_HANDLE_BASE;
    if (idx >= g->entries_count || !g->entries[idx].allocated)
        return;
    uint16_t bits = (uint16_t)(GENTRY_METRICS_VALID |
                               (width == 2 ? GENTRY_WIDTH_WIDE : 0) |
                               ((pres_flags & CELL_EMOJI) ? GENTRY_PRES_EMOJI : 0) |
                               ((pres_flags & CELL_TEXT) ? GENTRY_PRES_TEXT : 0));
    g->entries[idx].len = (uint16_t)((g->entries[idx].len & GENTRY_LEN_MASK) | bits);
}

static void gstore_insert_slot(struct gstore *g, uint32_t h32, uint32_t entry_idx)
{
    uint32_t mask = (uint32_t)g->slot_count - 1;
    uint32_t idx = h32 & mask;
    for (uint32_t probe = 0; probe <= mask; probe++) {
        struct gslot *slot = &g->slots[idx];
        if (slot->entry_idx == 0) {
            slot->hash = h32;
            slot->entry_idx = entry_idx + 1;
            return;
        }
        idx = (idx + 1) & mask;
    }
}

static bool grow_slots(struct gstore *g)
{
    size_t want = g->slot_count ? g->slot_count * 2 : 256;
    struct gslot *next = calloc(want, sizeof(*next));
    if (!next)
        return false;

    free(g->slots);
    g->slots = next;
    g->slot_count = want;

    for (uint32_t i = 0; i < g->entries_count; i++) {
        struct gentry *e = &g->entries[i];
        if (!e->allocated)
            continue;
        uint32_t cps_buf[WSAP_VTCORE_GRAPHEME_MAX_LEN];
        int n = wsap_vtcore_gstore_expand(g, WSAP_VTCORE_GRAPHEME_HANDLE_BASE + i, cps_buf, WSAP_VTCORE_GRAPHEME_MAX_LEN);
        uint64_t h = hash_cps(cps_buf, n);
        uint32_t h32 = (uint32_t)h ? (uint32_t)h : 1;
        gstore_insert_slot(g, h32, i);
    }
    return true;
}

static uint32_t gstore_find(const struct gstore *g, const uint32_t *cps, int n, uint32_t h32)
{
    if (!g->slots || g->slot_count == 0)
        return 0;
    uint32_t mask = (uint32_t)g->slot_count - 1;
    uint32_t idx = h32 & mask;
    for (uint32_t probe = 0; probe <= mask; probe++) {
        const struct gslot *slot = &g->slots[idx];
        if (slot->entry_idx == 0)
            return 0;
        if (slot->hash == h32) {
            uint32_t e_idx = slot->entry_idx - 1;
            const struct gentry *e = &g->entries[e_idx];
            if (e->allocated && gentry_matches(g, e, cps, n))
                return WSAP_VTCORE_GRAPHEME_HANDLE_BASE + e_idx;
        }
        idx = (idx + 1) & mask;
    }
    return 0;
}

struct gstore *wsap_vtcore_gstore_new(struct wsap_vtcore *t)
{
    struct gstore *g = calloc(1, sizeof(*g));
    if (!g)
        return NULL;
    g->term = t;
    g->sweep_threshold = 1024;
    return g;
}

void wsap_vtcore_gstore_free(struct gstore *g)
{
    if (!g)
        return;
    free(g->arena);
    free(g->entries);
    free(g->slots);
    free(g);
}

uint32_t wsap_vtcore_gstore_count(const struct gstore *g)
{
    return g ? g->live_count : 0;
}

void wsap_vtcore_gstore_pin(struct gstore *g)
{
    if (g)
        g->pin_depth++;
}

void wsap_vtcore_gstore_unpin(struct gstore *g)
{
    if (g && g->pin_depth > 0)
        g->pin_depth--;
}

void wsap_vtcore_gstore_mark(struct gstore *g, uint32_t handle)
{
    if (!g || !wsap_vtcore_grapheme_is_handle(handle))
        return;
    uint32_t idx = handle - WSAP_VTCORE_GRAPHEME_HANDLE_BASE;
    if (idx < g->entries_count && g->entries[idx].allocated)
        g->entries[idx].mark = true;
}

static void sweep_mark_screen(struct gstore *g, const struct screen *screen)
{
    for (int y = 0; y < screen->rows; y++) {
        const struct srow *row = &screen->slot[y];
        if (row->kind != ROW_CELLS)
            continue;
        for (int x = 0; x < row->len; x++) {
            uint32_t c = row->cells[x].c;
            if (wsap_vtcore_grapheme_is_handle(c))
                wsap_vtcore_gstore_mark(g, c);
        }
    }
}

void wsap_vtcore_gstore_sweep(struct gstore *g, struct wsap_vtcore *t)
{
    if (!g)
        return;

    if (t) {
        if (wsap_vtcore_grapheme_is_handle(t->last_char))
            wsap_vtcore_gstore_mark(g, t->last_char);

        sweep_mark_screen(g, &t->scr);
        if (t->alt_allocated)
            sweep_mark_screen(g, &t->alt_scr);
    }

    uint32_t needed_arena_len = 0;
    for (uint32_t i = 0; i < g->entries_count; i++) {
        const struct gentry *e = &g->entries[i];
        uint16_t n = (uint16_t)(e->len & GENTRY_LEN_MASK);
        if (e->allocated && e->mark && n > 2)
            needed_arena_len += (uint32_t)(n - 2);
    }

    if (needed_arena_len == 0) {
        free(g->arena);
        g->arena = NULL;
        g->arena_len = 0;
        g->arena_cap = 0;
    } else if (needed_arena_len < g->arena_len) {
        size_t new_cap = wsap_vtcore_grow_cap(512, needed_arena_len);
        uint32_t *packed = malloc(new_cap * sizeof(*packed));
        if (packed) {
            uint32_t new_arena_len = 0;
            for (uint32_t i = 0; i < g->entries_count; i++) {
                struct gentry *e = &g->entries[i];
                uint16_t n = (uint16_t)(e->len & GENTRY_LEN_MASK);
                if (e->allocated && e->mark && n > 2) {
                    size_t extra = (size_t)(n - 2);
                    memcpy(&packed[new_arena_len], &g->arena[e->offset],
                           extra * sizeof(*packed));
                    e->offset = new_arena_len;
                    new_arena_len += (uint32_t)extra;
                }
            }
            free(g->arena);
            g->arena = packed;
            g->arena_len = new_arena_len;
            g->arena_cap = new_cap;
        }
    }

    g->free_head = 0;
    uint32_t live = 0;
    if (g->slots)
        memset(g->slots, 0, g->slot_count * sizeof(*g->slots));

    for (uint32_t i = 0; i < g->entries_count; i++) {
        struct gentry *e = &g->entries[i];
        if (e->allocated) {
            if (e->mark) {
                live++;
                e->mark = false;
                if (g->slots) {
                    uint32_t cps_buf[WSAP_VTCORE_GRAPHEME_MAX_LEN];
                    int n = wsap_vtcore_gstore_expand(g, WSAP_VTCORE_GRAPHEME_HANDLE_BASE + i, cps_buf, WSAP_VTCORE_GRAPHEME_MAX_LEN);
                    uint64_t h = hash_cps(cps_buf, n);
                    uint32_t h32 = (uint32_t)h ? (uint32_t)h : 1;
                    gstore_insert_slot(g, h32, i);
                }
            } else {
                e->allocated = false;
                e->len = 0;
                e->offset = 0;
                e->cp0 = 0;
                e->cp1 = 0;
                e->next_free = g->free_head;
                g->free_head = i + 1;
            }
        } else {
            e->next_free = g->free_head;
            g->free_head = i + 1;
        }
    }

    uint32_t dead = (g->live_count > live) ? (g->live_count - live) : 0;
    g->live_count = live;
    g->last_live = live;
    uint32_t allowance = 1024;
    if (dead < 256)
        allowance = 2048;
    g->sweep_threshold = live + allowance;
    if (g->sweep_threshold < 1024)
        g->sweep_threshold = 1024;
}

uint32_t wsap_vtcore_gstore_intern(struct gstore *g, const uint32_t *cps, int n)
{
    if (!g || n <= 0)
        return 0;
    if (n == 1)
        return cps[0];
    if (n > WSAP_VTCORE_GRAPHEME_MAX_LEN)
        n = WSAP_VTCORE_GRAPHEME_MAX_LEN;

    uint64_t h = hash_cps(cps, n);
    uint32_t h32 = (uint32_t)h ? (uint32_t)h : 1;

    uint32_t existing = gstore_find(g, cps, n, h32);
    if (existing)
        return existing;

    if (g->term && g->pin_depth == 0 &&
        (g->live_count >= g->sweep_threshold ||
         g->live_count >= GSTORE_MAX_ENTRIES)) {
        wsap_vtcore_gstore_sweep(g, g->term);
        existing = gstore_find(g, cps, n, h32);
        if (existing)
            return existing;
    }

    if (!g->slots || (g->live_count + 1) * 2 > g->slot_count) {
        if (!grow_slots(g) && !g->slots)
            return cps[0];
    }

    uint32_t entry_idx;
    if (g->free_head) {
        entry_idx = g->free_head - 1;
        g->free_head = g->entries[entry_idx].next_free;
    } else {
        if (g->entries_count >= GSTORE_MAX_ENTRIES)
            return cps[0];
        if (g->entries_count == g->entries_cap) {
            size_t new_cap = g->entries_cap ? (size_t)g->entries_cap * 2 : 128;
            if (new_cap > GSTORE_MAX_ENTRIES)
                new_cap = GSTORE_MAX_ENTRIES;
            struct gentry *next = realloc(g->entries, new_cap * sizeof(*next));
            if (!next)
                return cps[0];
            g->entries = next;
            g->entries_cap = (uint32_t)new_cap;
        }
        entry_idx = g->entries_count++;
    }

    struct gentry *e = &g->entries[entry_idx];
    e->cp0 = cps[0];
    e->cp1 = cps[1];
    e->len = (uint16_t)n;
    e->mark = false;
    e->allocated = true;
    e->offset = 0;

    if (n > 2) {
        size_t extra = (size_t)(n - 2);
        if (g->arena_len + extra > g->arena_cap) {
            size_t new_cap = wsap_vtcore_grow_cap(g->arena_cap ? g->arena_cap * 2 : 512,
                                           g->arena_len + extra);
            uint32_t *next = realloc(g->arena, new_cap * sizeof(*next));
            if (!next) {
                e->allocated = false;
                e->next_free = g->free_head;
                g->free_head = entry_idx + 1;
                return cps[0];
            }
            g->arena = next;
            g->arena_cap = new_cap;
        }
        uint32_t off = (uint32_t)g->arena_len;
        memcpy(&g->arena[off], &cps[2], extra * sizeof(*cps));
        g->arena_len += extra;
        e->offset = off;
    }

    gstore_insert_slot(g, h32, entry_idx);
    g->live_count++;
    return WSAP_VTCORE_GRAPHEME_HANDLE_BASE + entry_idx;
}
