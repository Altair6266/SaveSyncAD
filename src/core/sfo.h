// SPDX-License-Identifier: GPL-3.0-or-later
/* Minimal reader/patcher for PSF (param.sfo) files. */
#ifndef SX_SFO_H
#define SX_SFO_H
#include <stddef.h>
#include <stdint.h>

typedef struct sx_sfo sx_sfo;

sx_sfo *sx_sfo_load(const char *path);          /* NULL if missing / not a valid PSF */
void sx_sfo_free(sx_sfo *s);
/* 0 on success; -1 if the key is missing or is not a string. Strips trailing NULs. */
int sx_sfo_get_string(const sx_sfo *s, const char *key, char *out, size_t cap);
/* 8-byte little-endian value (e.g. ACCOUNT_ID). 0 on success, -1 otherwise. */
int sx_sfo_get_u64(const sx_sfo *s, const char *key, uint64_t *out);
/* Patch an 8-byte value in the file in place. 0 = changed, 1 = already equal, -1 = error. */
int sx_sfo_set_u64_file(const char *path, const char *key, uint64_t value);

#endif
