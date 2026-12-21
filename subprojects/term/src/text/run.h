#ifndef WSAP_VTCORE_TEXT_RUN_H
#define WSAP_VTCORE_TEXT_RUN_H

#include "cell.h"
#include "unicode/unicode.h"
#include "unicode/grapheme.h"

#define UTF8_LEAD_MIN 0xc2
#define UTF8_LEAD_MAX 0xf4
#define UTF8_LEAD3_TAG 0xE0
#define UTF8_LEAD3_MASK 0xF0

#define WSAP_VTCORE_WIDTH_SLOTS 4
struct width_cache {
    uint32_t lo[WSAP_VTCORE_WIDTH_SLOTS];
    uint32_t span[WSAP_VTCORE_WIDTH_SLOTS];
    uint8_t klass;
    uint8_t next;
};

bool wsap_vtcore_tables_ready(void);
void wsap_vtcore_text_tables_init(void);

int wsap_vtcore_text_class(uint32_t cp);

struct text_run_result {
    int bytes;
    int cols;
    uint32_t last;
};

struct text_run_result wsap_vtcore_text_run(struct cell *restrict row, const char *restrict buf,
                                    int len, int max_cols, uint32_t fg, uint32_t bg,
                                    uint32_t flags, uint32_t last, struct width_cache *restrict wc);

struct text_run_bytes {
    int bytes;
    int cols;
    int out;
    int chars;
    uint32_t last;
    bool wide, narrow;
};

struct text_run_bytes wsap_vtcore_text_run_bytes(uint8_t *restrict dst, const char *restrict buf, int len,
                                          int max_cols, uint32_t last, struct width_cache *restrict wc);

/* Initializes the packed BMP width and break properties and the fast run widths. */
void wsap_vtcore_text_init_classes(uint8_t fast[65536]);

/* Returns whether the run decoder must defer this code point to the cluster builder. */
bool wsap_vtcore_text_contextual(uint32_t cp);

/* Returns whether cp prefixes the following base under GB9b. */
bool wsap_vtcore_text_prepend(uint32_t cp);

/* Returns whether cp can join a scalar that would otherwise start a fast run. */
bool wsap_vtcore_text_prefix(uint32_t cp);

/* Applies the extended grapheme boundary rules to a nonempty cluster and its next scalar. */
bool wsap_vtcore_cluster_joins(const uint32_t *cps, int len, uint32_t cp);

static inline bool needs_cluster_context(uint32_t last)
{
    return last >= 0x600 && (wsap_vtcore_grapheme_is_handle(last) || wsap_vtcore_text_prefix(last));
}

static inline bool can_extend_cluster(uint32_t last, uint32_t cp, int klass)
{
    return klass == 0 || needs_cluster_context(last) || wsap_vtcore_text_contextual(cp);
}

#endif
