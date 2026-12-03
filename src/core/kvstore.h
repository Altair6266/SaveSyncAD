// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Tiny key=value store for settings, per-game marks and the "last synced"
 * state. Text file, one "key=value" per line, '#' starts a comment. Keys use
 * [A-Za-z0-9_.:-]. Saving is atomic (write a temp file, then rename).
 *
 * Keys in use:
 *   mark.<TITLEID>=1                     game is marked for auto-sync
 *   mode.<TITLEID>=raw|decrypted         transfer mode for that game
 *   base.<remote>.<TITLEID>=<64 hex>     content hash at the last sync with <remote>
 *   device.name=<text>                   this console's name
 */
#ifndef SX_KVSTORE_H
#define SX_KVSTORE_H
#include <stddef.h>
#include <stdint.h>

typedef struct sx_kv sx_kv;

sx_kv *sx_kv_new(void);
void sx_kv_free(sx_kv *kv);
int sx_kv_load(sx_kv *kv, const char *path);        /* a missing file is fine (empty store) */
int sx_kv_save(const sx_kv *kv, const char *path);  /* 0 ok */
const char *sx_kv_get(const sx_kv *kv, const char *key);   /* NULL if absent */
int sx_kv_set(sx_kv *kv, const char *key, const char *value); /* value NULL removes; 0 ok */
size_t sx_kv_count(const sx_kv *kv);                       /* iteration, in insertion order */
const char *sx_kv_key_at(const sx_kv *kv, size_t i);
const char *sx_kv_value_at(const sx_kv *kv, size_t i);
int sx_kv_get_int(const sx_kv *kv, const char *key, int def);
int sx_kv_set_int(sx_kv *kv, const char *key, int value);

void sx_hex_encode(const uint8_t *in, size_t n, char *out);   /* out needs 2n+1 bytes */
int sx_hex_decode(const char *hex, uint8_t *out, size_t n);   /* exactly 2n hex digits; 0 ok */

#endif
