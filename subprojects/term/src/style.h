#ifndef WSAP_VTCORE_STYLE_H
#define WSAP_VTCORE_STYLE_H

#include "cell.h"
#include <stddef.h>
#include <stdint.h>

struct wsap_vtcore;

/* A link and its underline variants share the URI. References count
 * interned styles, so copying cells or reflowing text needs no updates. */
struct style_uri {
    uint32_t hash;
    uint16_t refs;
    char text[];
};

struct style_entry {
    struct style_uri *uri;
    uint32_t ul;
    uint16_t next;
};

struct wsap_vtcore_styles {
    struct style_entry *entry;
    uint16_t *slot;
    struct style_history *history;
    uint16_t cap, next, free;
};

/* Returns the style referenced by a cell, or NULL for plain text. */
static inline const struct style_entry *wsap_vtcore_style_entry(const struct wsap_vtcore_styles *s,
                                                                uint16_t pad)
{
    uint16_t id = pad & CELL_EXT_ID;
    if (!s || !id || id >= s->next)
        return NULL;
    return &s->entry[id];
}

/* Sets the pen's hyperlink from a NUL-terminated URI. An empty URI or
 * allocation failure clears the link. */
void wsap_vtcore_style_link(struct wsap_vtcore *t, const char *uri);

/* Applies the pen's underline color and flags to its base hyperlink.
 * Falls back to the base style if the pair cannot be interned. */
void wsap_vtcore_style_update(struct wsap_vtcore *t);

/* Releases all terminal styles and the URIs they own. */
void wsap_vtcore_style_free(struct wsap_vtcore *t);

#endif
