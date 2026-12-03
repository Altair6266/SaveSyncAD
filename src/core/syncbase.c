// SPDX-License-Identifier: GPL-3.0-or-later
/* The "base" version of a save per remote: what both sides had at the last sync. */
#include "syncstate.h"
#include <stdio.h>
#include <string.h>

static int base_key(char *out, size_t cap, const char *remote, const char *title)
{
    return snprintf(out, cap, "base.%s.%s", remote, title) < (int)cap ? 0 : -1;
}

int sx_base_get(const sx_kv *kv, const char *remote, const char *title, sx_ver *out)
{
    char key[128];
    memset(out, 0, sizeof *out);
    if (base_key(key, sizeof key, remote, title)) return -1;
    const char *v = sx_kv_get(kv, key);
    if (!v || sx_hex_decode(v, out->hash, 32) != 0) { memset(out, 0, sizeof *out); return 0; }
    out->present = 1;
    return 0;
}

int sx_base_set(sx_kv *kv, const char *remote, const char *title, const sx_ver *v)
{
    char key[128], hex[65];
    if (base_key(key, sizeof key, remote, title)) return -1;
    if (!v || !v->present) return sx_kv_set(kv, key, NULL);
    sx_hex_encode(v->hash, 32, hex);
    return sx_kv_set(kv, key, hex);
}
