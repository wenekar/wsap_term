#ifndef WSAP_VTCORE_OSC_H
#define WSAP_VTCORE_OSC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct wsap_vtcore;

#define WSAP_VTCORE_OSC_MAX (16u << 20)

size_t wsap_vtcore_osc_room(const struct wsap_vtcore *t);
char *wsap_vtcore_osc_tail(struct wsap_vtcore *t);
bool wsap_vtcore_osc_grow(struct wsap_vtcore *t);

void wsap_vtcore_osc_finish(struct wsap_vtcore *t);

void wsap_vtcore_osc_cleanup(struct wsap_vtcore *t);

void wsap_vtcore_osc8(struct wsap_vtcore *t, const char *params);
void wsap_vtcore_osc52(struct wsap_vtcore *t, const char *params);
void wsap_vtcore_osc_misc_dispatch(struct wsap_vtcore *t, long code, const char *params);

/* Decode n bytes of base64. out needs room for (n / 4 + 1) * 3 bytes. */
bool wsap_vtcore_b64_decode(const char *s, size_t n, char *out, size_t *out_len);

/* Shell integration (shell.c). params follows the code and its ';'. */
void wsap_vtcore_osc133(struct wsap_vtcore *t, const char *params);
/* OSC 9 forms of ConEmu: 4 (progress) and 9 (current directory). Return
 * false for other OSC 9 text, which is a notification. */
bool wsap_vtcore_osc9_conemu(struct wsap_vtcore *t, const char *params);
void wsap_vtcore_osc1337(struct wsap_vtcore *t, const char *params);

/* Validates and stores a working directory path for OSC 7, OSC 9;9, and
 * OSC 1337;CurrentDir. Preserves the prior path on invalid input. */
void wsap_vtcore_cwd_set(struct wsap_vtcore *t, const char *path, size_t len);

/* Titles from OSC 0 and 2. */
void wsap_vtcore_title_set(struct wsap_vtcore *t, const char *title);
void wsap_vtcore_title_push(struct wsap_vtcore *t);
void wsap_vtcore_title_pop(struct wsap_vtcore *t);
void wsap_vtcore_title_stack_clear(struct wsap_vtcore *t);

#endif
