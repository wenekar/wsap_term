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

extern uint8_t wsap_vtcore_unicode_fast_class[65536];
extern uint8_t wsap_vtcore_unicode_fast_class_1f[4096];
extern uint64_t wsap_vtcore_ep_1f000[64];

int wsap_vtcore_text_class(uint32_t cp);

struct text_run_result {
    int bytes;
    int cols;
    uint32_t last;
    bool wide;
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
    bool wide, narrow, has_cluster;
};

struct hist_utf8_line;

struct text_run_bytes wsap_vtcore_text_run_bytes(uint8_t *restrict dst, int out_cap,
                                          const char *restrict buf, int len,
                                          int max_cols, uint32_t last,
                                          struct width_cache *restrict wc,
                                          uint32_t *restrict last_cluster,
                                          int *restrict last_cluster_len);

/* Encodes a batch of terminated UTF-8 lines directly into out_data/meta.
 * Returns the number of valid non-wrapping lines encoded. */
int wsap_vtcore_text_run_utf8_lines(uint8_t *restrict out_data,
                                    struct hist_utf8_line *restrict meta,
                                    const char *restrict buf, int buf_len,
                                    const uint16_t *restrict ends, int count,
                                    int term, int cols, int line_cap,
                                    struct width_cache *restrict wc,
                                    uint32_t *restrict last_cp_io,
                                    uint32_t *restrict last_cluster,
                                    int *restrict last_cluster_len);

/* Initializes the packed BMP/SMP width and break properties and fast run tables. */
void wsap_vtcore_text_init_classes(uint8_t fast[65536], uint8_t fast_1f[4096]);

/* Returns whether cp has the Unicode Extended_Pictographic property via O(1) bitsets. */
bool wsap_vtcore_text_extended_pictographic(uint32_t cp);

/* Returns CELL_EMOJI, CELL_TEXT, or 0 for the presentation of a grapheme cluster. */
uint16_t wsap_vtcore_cluster_presentation(const uint32_t *cps, int len);

/* Computes the display width of a grapheme cluster and updates presentation bits in *flags. */
int wsap_vtcore_cluster_width(const uint32_t *cps, int len, uint16_t *flags);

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
