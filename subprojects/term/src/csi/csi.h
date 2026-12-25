#ifndef CSI_H
#define CSI_H

#include <stddef.h>
#include <stdint.h>
#include <limits.h>

/* A full SGR status report uses up to 26 fields including subparameters. */
#define MAX_PARAMS 32

struct csi {
    int nparams;
    uint32_t subparams;
    char prefix, intermediate, final;
    int params[MAX_PARAMS];
};

enum csi_phase { CSI_ENTRY, CSI_PARAMETERS, CSI_EXCESS, CSI_INTERMEDIATES, CSI_IGNORE };
enum csi_result { CSI_MORE, CSI_DISPATCH, CSI_DISCARD, CSI_CONTROL };

struct csi_parser {
    enum csi_phase phase;
    struct csi csi;
};

static inline void csi_parser_reset(struct csi_parser *p)
{
    p->csi.params[0] = 0;
    p->csi.nparams = 0;
    p->csi.subparams = 0;
    p->csi.prefix = p->csi.intermediate = p->csi.final = 0;
    p->phase = CSI_ENTRY;
}

static inline int csi_count(const struct csi *csi)
{
    return csi->params[0] > 0 ? csi->params[0] : 1;
}

static inline int csi_count_max(const struct csi *csi, int max)
{
    int n = csi_count(csi);
    return n < max ? n : max;
}

static inline enum csi_result csi_read(struct csi_parser *restrict p, const char *restrict s,
                                     size_t len, size_t *restrict consumed)
{
    size_t i = 0;
    enum csi_result result = CSI_MORE;
    while (i < len) {
        unsigned char ch = (unsigned char)s[i];
        if (ch < 0x20 || ch >= 0x80) {
            result = CSI_CONTROL;
            break;
        }
        i++;
        if (ch == 0x7f) continue;
        if (ch >= 0x40) {
            p->csi.final = (char)ch;
            result = p->phase == CSI_IGNORE ? CSI_DISCARD : CSI_DISPATCH;
            break;
        }
        if (p->phase == CSI_IGNORE) continue;

        unsigned digit = (unsigned)(ch - '0');
        if (digit <= (unsigned)(';' - '0')) {
            if (p->phase == CSI_EXCESS) continue;
            if (p->phase == CSI_INTERMEDIATES) {
                p->phase = CSI_IGNORE;
                continue;
            }
            p->phase = CSI_PARAMETERS;
            int n = p->csi.nparams ? p->csi.nparams : 1;
            int value = p->csi.params[n - 1];
            for (;;) {
                if (digit <= 9) {
                    for (;;) {
                        value = value < 214748364 || (value == 214748364 && digit <= 7) ? value * 10 + (int)digit : INT_MAX;
                        if (i == len) break;
                        ch = (unsigned char)s[i];
                        digit = (unsigned)(ch - '0');
                        if (digit > 9) break;
                        i++;
                    }
                } else {
                    p->csi.params[n - 1] = value;
                    if (n == MAX_PARAMS) {
                        p->phase = CSI_EXCESS;
                        break;
                    }
                    if (ch == ':') p->csi.subparams |= 1u << n;
                    n++;
                    value = 0;
                }
                if (i == len) break;
                ch = (unsigned char)s[i];
                digit = (unsigned)(ch - '0');
                if (digit > (unsigned)(';' - '0')) break;
                i++;
            }
            p->csi.params[n - 1] = value;
            p->csi.nparams = n;
        } else if (ch >= '<') {
            if (p->phase != CSI_ENTRY || p->csi.prefix) p->phase = CSI_IGNORE;
            else p->csi.prefix = (char)ch;
        } else {
            if (p->phase == CSI_INTERMEDIATES) p->phase = CSI_IGNORE;
            else {
                p->phase = CSI_INTERMEDIATES;
                p->csi.intermediate = (char)ch;
            }
        }
    }
    *consumed = i;
    return result;
}

#endif
