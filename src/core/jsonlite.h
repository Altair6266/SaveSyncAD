// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Just enough JSON to read Dropbox answers: find a key, read a string / number /
 * boolean. Not a validator. Input may come from the network, so every read is
 * bounds-checked and output is always NUL-terminated.
 *
 * A key is searched anywhere in the text, skipping over string contents, so a
 * value such as "name": "\"id\": 5" does not produce a false hit. Nested
 * objects are searched too (first match wins).
 */
#ifndef SX_JSONLITE_H
#define SX_JSONLITE_H
#include <stddef.h>
#include <stdint.h>

/* 0 if `key` exists with a string value (copied, escapes decoded, UTF-8; truncated to cap-1), else -1. */
int sx_json_get_string(const char *json, size_t len, const char *key, char *out, size_t cap);
/* 0 if `key` exists with an integer value. */
int sx_json_get_int(const char *json, size_t len, const char *key, int64_t *out);
/* 0 if `key` exists with true/false. */
int sx_json_get_bool(const char *json, size_t len, const char *key, int *out);
/* How many times the key appears as a key (e.g. ".tag" in a folder listing). */
size_t sx_json_count_key(const char *json, size_t len, const char *key);
/* Call cb(obj, obj_len, user) for every object { ... } in the array stored under `key` (e.g. "entries" in a Dropbox
 * folder listing); cb may read the object's fields with the functions above. Non-object elements are skipped.
 * Stops early if cb returns non-zero (that value is returned). Otherwise returns the number of objects visited,
 * or -1 if the key is missing, is not an array, or the array is cut off. */
int sx_json_array_foreach(const char *json, size_t len, const char *key,
                          int (*cb)(const char *obj, size_t obj_len, void *user), void *user);
/* Write s as a JSON string literal with quotes into out; returns the length, or -1 if cap is too small. */
int sx_json_quote(const char *s, char *out, size_t cap);

#endif
