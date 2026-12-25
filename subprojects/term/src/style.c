#include "style.h"
#include "internal.h"
#include "screen.h"
#include <stdlib.h>
#include <string.h>

#define STYLE_MAX (CELL_EXT_ID + 1u)

struct style_history {
    uint64_t epoch, first, end;
    uint64_t used[STYLE_MAX / 64];
};

static uint32_t style_bucket(const struct wsap_vtcore_styles *s, uint32_t hash, uint32_t ul)
{
    return (uint32_t)hash64_finish(hash64_step(hash, ul)) & (s->cap - 1u);
}

static void style_insert(struct wsap_vtcore_styles *s, uint16_t id)
{
    struct style_entry *e = &s->entry[id];
    uint32_t bucket = style_bucket(s, e->uri ? e->uri->hash : 0, e->ul);
    e->next = s->slot[bucket];
    s->slot[bucket] = id;
}

static bool style_grow(struct wsap_vtcore_styles *s)
{
    if (s->cap == STYLE_MAX)
        return false;
    uint16_t cap = s->cap ? s->cap * 2 : 64;
    uint16_t *slot = calloc(cap, sizeof(*slot));
    if (!slot)
        return false;
    struct style_entry *entry = realloc(s->entry, cap * sizeof(*entry));
    if (!entry) {
        free(slot);
        return false;
    }
    free(s->slot);
    s->entry = entry;
    s->slot = slot;
    s->cap = cap;
    for (uint16_t id = 1; id < s->next; id++)
        style_insert(s, id);
    return true;
}

static void style_mark_screen(const struct screen *scr, uint64_t *bits)
{
    for (int y = 0; y < scr->rows; y++) {
        const struct srow *row = screen_get_row(scr, y);
        if (!row->len)
            continue;
        if (row->kind == ROW_CELLS) {
            for (int x = 0; x < row->len; x++)
                cell_mark_style(bits, row->cells[x].pad);
        } else {
            wsap_vtcore_hist_text_mark_styles(&row->text, bits);
        }
    }
}

static void style_mark_history(struct wsap_vtcore_styles *s, const struct hist *h, uint64_t *bits)
{
    if (h->tail == h->head)
        return;
    if (!s->history) {
        s->history = calloc(1, sizeof(*s->history));
        if (!s->history) {
            wsap_vtcore_hist_mark_styles(h, h->tail, h->head, bits);
            return;
        }
    }
    struct style_history *c = s->history;
    uint64_t end = h->head - hist_is_open(h);
    /* Closed parts are immutable until eviction or an epoch change. At
     * capacity leave a small prefix uncached so successive evictions do
     * not force a new walk of the entire history for each link. */
    if (c->epoch != h->index_epoch || c->first < h->tail || c->end > end) {
        c->epoch = h->index_epoch;
        c->first = h->tail;
        if (end - h->tail > 128)
            c->first += 128;
        c->end = c->first;
        memset(c->used, 0, sizeof(c->used));
    }
    wsap_vtcore_hist_mark_styles(h, c->end, end, c->used);
    c->end = end;
    memcpy(bits, c->used, sizeof(c->used));
    wsap_vtcore_hist_mark_styles(h, h->tail, c->first, bits);
    wsap_vtcore_hist_mark_styles(h, end, h->head, bits);
}

static void style_uri_release(struct style_uri *uri)
{
    if (uri && --uri->refs == 0)
        free(uri);
}

static void style_reclaim(struct wsap_vtcore *t, struct wsap_vtcore_styles *s)
{
    uint64_t used[STYLE_MAX / 64] = { 0 };
    style_mark_history(s, &t->hist, used);
    cell_mark_style(used, 0);
    cell_mark_style(used, t->base_pad);
    cell_mark_style(used, t->cur_pad);
    style_mark_screen(&t->scr, used);
    if (t->alt_allocated)
        style_mark_screen(&t->alt_scr, used);

    /* Reclamation only runs when every slot is allocated. Unlink dead
     * entries in place so releasing a single style never rehashes its peers. */
    for (uint32_t word = 0; word < s->cap / 64u; word++) {
        for (uint64_t dead = ~used[word]; dead; dead &= dead - 1) {
            uint16_t id = (uint16_t)(word * 64 + wsap_vtcore_ctz64(dead));
            struct style_entry *e = &s->entry[id];
            uint16_t *slot = &s->slot[style_bucket(s, e->uri ? e->uri->hash : 0, e->ul)];
            while (*slot != id)
                slot = &s->entry[*slot].next;
            *slot = e->next;
            style_uri_release(e->uri);
            *e = (struct style_entry){ .next = s->free };
            s->free = id;
        }
    }
}

static uint16_t style_alloc(struct wsap_vtcore *t, struct wsap_vtcore_styles *s)
{
    if (!s->free) {
        if (s->next < s->cap || style_grow(s))
            return s->next++;
        if (!s->cap)
            return 0;
        style_reclaim(t, s);
        if (!s->free) {
            /* All style slots are referenced; reclaim from the oldest closed
             * history lines so new output retains hyperlinks and underline
             * colors. */
            wsap_vtcore_hist_drop_styles(&t->hist, STYLE_MAX / 8);
            if (s->history)
                s->history->epoch = UINT64_MAX;
            t->serial = wsap_vtcore_next_serial();
            style_reclaim(t, s);
            if (!s->free)
                return 0;
        }
    }
    uint16_t id = s->free;
    s->free = s->entry[id].next;
    return id;
}

/* A new OSC 8 link supplies text. An underline variant borrows the URI
 * of the base style, which stays reachable through base_pad during a sweep. */
static uint16_t style_intern(struct wsap_vtcore *t, const char *text, struct style_uri *uri, uint32_t ul)
{
    struct wsap_vtcore_styles *s = t->styles;
    if (!s) {
        s = calloc(1, sizeof(*s));
        if (!s)
            return 0;
        s->next = 1;
        t->styles = s;
    }
    uint32_t hash = uri ? uri->hash : 0;
    if (text) {
        uint64_t h = HASH64_BASIS;
        for (const char *p = text; *p; ++p)
            h = hash64_step(h, (uint8_t)*p);
        hash = (uint32_t)hash64_finish(h);
    }
    if (s->cap) {
        uint32_t bucket = style_bucket(s, hash, ul);
        for (uint16_t id = s->slot[bucket]; id; id = s->entry[id].next) {
            const struct style_entry *e = &s->entry[id];
            if (e->ul != ul)
                continue;
            if (!text && e->uri == uri)
                return id;
            if (e->uri && e->uri->hash == hash && (text || uri) &&
                !strcmp(e->uri->text, text ? text : uri->text))
                return id;
        }
    }
    uint16_t id = style_alloc(t, s);
    if (!id)
        return 0;
    if (text) {
        size_t len = strlen(text) + 1;
        uri = malloc(sizeof(*uri) + len);
        if (!uri) {
            s->entry[id] = (struct style_entry){ .next = s->free };
            s->free = id;
            return 0;
        }
        uri->hash = hash;
        uri->refs = 0;
        memcpy(uri->text, text, len);
    }
    if (uri)
        uri->refs++;
    s->entry[id] = (struct style_entry){ .uri = uri, .ul = ul };
    style_insert(s, id);
    return id;
}

void wsap_vtcore_style_link(struct wsap_vtcore *t, const char *uri)
{
    t->cur_pad &= CELL_EXT_FLAGS;
    t->base_pad &= CELL_EXT_PROTECTED;
    if (*uri)
        t->base_pad |= style_intern(t, uri, NULL, 0);
    wsap_vtcore_style_update(t);
}

void wsap_vtcore_style_update(struct wsap_vtcore *t)
{
    uint16_t base = t->base_pad & CELL_EXT_ID;
    uint16_t id = base;
    t->cur_pad &= CELL_EXT_FLAGS;
    if (t->cur_ul) {
        struct style_uri *uri = base ? t->styles->entry[base].uri : NULL;
        id = style_intern(t, NULL, uri, t->cur_ul);
        if (!id)
            id = base;
    }
    t->cur_pad |= id;
    t->base_pad = (uint16_t)((t->cur_pad & CELL_EXT_PROTECTED) | base);
    pen_sync_ext(t);
}

void wsap_vtcore_style_free(struct wsap_vtcore *t)
{
    struct wsap_vtcore_styles *s = t->styles;
    if (!s)
        return;
    for (uint16_t id = 1; id < s->next; ++id)
        style_uri_release(s->entry[id].uri);
    free(s->entry);
    free(s->slot);
    free(s->history);
    free(s);
    t->styles = NULL;
}
