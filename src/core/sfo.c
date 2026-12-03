// SPDX-License-Identifier: GPL-3.0-or-later
#include "sfo.h"
#include "proto.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SFO_MAGIC 0x46535000u /* "\0PSF" read as little-endian */
#define SFO_MAX_SIZE (256 * 1024)
#define SFO_FMT_UTF8_SPECIAL 0x0004
#define SFO_FMT_UTF8 0x0204

struct sx_sfo { uint8_t *d; size_t n; };

sx_sfo *sx_sfo_load(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size < 20 || size > SFO_MAX_SIZE) { fclose(f); return NULL; }
    sx_sfo *s = calloc(1, sizeof *s);
    uint8_t *d = malloc((size_t)size);
    if (!s || !d) { free(s); free(d); fclose(f); return NULL; }
    if (fread(d, 1, (size_t)size, f) != (size_t)size || sx_get32(d) != SFO_MAGIC) {
        free(s); free(d); fclose(f); return NULL;
    }
    fclose(f);
    s->d = d; s->n = (size_t)size;
    return s;
}

void sx_sfo_free(sx_sfo *s) { if (s) { free(s->d); free(s); } }

/* Locate a key. Every offset is bounds-checked: the file is untrusted. */
static int find(const sx_sfo *s, const char *key, uint16_t *fmt, size_t *off, uint32_t *len)
{
    uint32_t kt = sx_get32(s->d + 8), dt = sx_get32(s->d + 12), cnt = sx_get32(s->d + 16);
    if (kt > s->n || dt > s->n || cnt > 512 || 20 + (size_t)cnt * 16 > s->n) return -1;
    for (uint32_t i = 0; i < cnt; i++) {
        const uint8_t *e = s->d + 20 + (size_t)i * 16;
        size_t koff = (size_t)kt + sx_get16(e);
        if (koff >= s->n) continue;
        size_t room = s->n - koff;
        if (strnlen((const char *)s->d + koff, room) == room) continue; /* not terminated */
        if (strcmp((const char *)s->d + koff, key) != 0) continue;
        uint32_t plen = sx_get32(e + 4);
        uint64_t doff = (uint64_t)dt + sx_get32(e + 12);
        if (doff + plen > s->n) return -1;
        *fmt = sx_get16(e + 2); *off = (size_t)doff; *len = plen;
        return 0;
    }
    return -1;
}

int sx_sfo_get_string(const sx_sfo *s, const char *key, char *out, size_t cap)
{
    uint16_t fmt; size_t off; uint32_t len;
    if (cap == 0 || find(s, key, &fmt, &off, &len)) return -1;
    if (fmt != SFO_FMT_UTF8) return -1;           /* NUL-terminated text only; 0x0004 fields are binary blobs */
    size_t n = strnlen((const char *)s->d + off, len);
    if (n >= cap) n = cap - 1;
    memcpy(out, s->d + off, n);
    out[n] = 0;
    return 0;
}

int sx_sfo_get_u64(const sx_sfo *s, const char *key, uint64_t *out)
{
    uint16_t fmt; size_t off; uint32_t len;
    if (find(s, key, &fmt, &off, &len) || fmt != SFO_FMT_UTF8_SPECIAL || len != 8) return -1;
    *out = sx_get64(s->d + off);
    return 0;
}

int sx_sfo_set_u64_file(const char *path, const char *key, uint64_t value)
{
    sx_sfo *s = sx_sfo_load(path);
    uint16_t fmt; size_t off; uint32_t len;
    if (!s) return -1;
    /* Only a genuine 8-byte blob (ACCOUNT_ID): never patch text or other fields. */
    if (find(s, key, &fmt, &off, &len) || fmt != SFO_FMT_UTF8_SPECIAL || len != 8) { sx_sfo_free(s); return -1; }
    if (sx_get64(s->d + off) == value) { sx_sfo_free(s); return 1; }
    sx_sfo_free(s);
    FILE *f = fopen(path, "r+b");
    if (!f) return -1;
    uint8_t b[8];
    sx_put64(b, value);
    int ok = fseek(f, (long)off, SEEK_SET) == 0 && fwrite(b, 1, 8, f) == 8;
    ok = (fclose(f) == 0) && ok;
    return ok ? 0 : -1;
}
