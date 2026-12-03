// SPDX-License-Identifier: GPL-3.0-or-later
#include "kvstore.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { char *k, *v; } kv_pair;
struct sx_kv { kv_pair *p; size_t n, cap; };

sx_kv *sx_kv_new(void) { return calloc(1, sizeof(sx_kv)); }

void sx_kv_free(sx_kv *kv)
{
    if (!kv) return;
    for (size_t i = 0; i < kv->n; i++) { free(kv->p[i].k); free(kv->p[i].v); }
    free(kv->p);
    free(kv);
}

static int key_ok(const char *k)
{
    if (!*k) return 0;
    for (; *k; k++) {
        char c = *k;
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '.' || c == ':' || c == '-')) return 0;
    }
    return 1;
}

static size_t find(const sx_kv *kv, const char *key)
{
    for (size_t i = 0; i < kv->n; i++) if (strcmp(kv->p[i].k, key) == 0) return i;
    return (size_t)-1;
}

const char *sx_kv_get(const sx_kv *kv, const char *key)
{
    size_t i = find(kv, key);
    return i == (size_t)-1 ? NULL : kv->p[i].v;
}

int sx_kv_set(sx_kv *kv, const char *key, const char *value)
{
    if (!key_ok(key)) return -1;
    size_t i = find(kv, key);
    if (!value) {                                   /* remove */
        if (i != (size_t)-1) {
            free(kv->p[i].k); free(kv->p[i].v);
            memmove(&kv->p[i], &kv->p[i + 1], (kv->n - i - 1) * sizeof kv->p[0]);
            kv->n--;
        }
        return 0;
    }
    if (strchr(value, '\n') || strchr(value, '\r')) return -1;
    char *v = strdup(value);
    if (!v) return -1;
    if (i != (size_t)-1) { free(kv->p[i].v); kv->p[i].v = v; return 0; }
    if (kv->n == kv->cap) {
        size_t nc = kv->cap ? kv->cap * 2 : 32;
        kv_pair *np = realloc(kv->p, nc * sizeof *np);
        if (!np) { free(v); return -1; }
        kv->p = np; kv->cap = nc;
    }
    char *k = strdup(key);
    if (!k) { free(v); return -1; }
    kv->p[kv->n].k = k; kv->p[kv->n].v = v; kv->n++;
    return 0;
}

size_t sx_kv_count(const sx_kv *kv) { return kv->n; }
const char *sx_kv_key_at(const sx_kv *kv, size_t i) { return i < kv->n ? kv->p[i].k : NULL; }
const char *sx_kv_value_at(const sx_kv *kv, size_t i) { return i < kv->n ? kv->p[i].v : NULL; }

int sx_kv_get_int(const sx_kv *kv, const char *key, int def)
{
    const char *v = sx_kv_get(kv, key);
    if (!v || !*v) return def;
    char *end;
    long x = strtol(v, &end, 10);
    return *end ? def : (int)x;
}

int sx_kv_set_int(sx_kv *kv, const char *key, int value)
{
    char b[24];
    snprintf(b, sizeof b, "%d", value);
    return sx_kv_set(kv, key, b);
}

int sx_kv_load(sx_kv *kv, const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        char bak[1024];
        if (snprintf(bak, sizeof bak, "%s.bak", path) >= (int)sizeof bak) return -1;
        f = fopen(bak, "r"); /* interrupted replacement on filesystems without rename-over */
        if (!f) return 0;
    }
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        if (!n || line[0] == '#') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;                          /* ignore malformed lines */
        *eq = 0;
        sx_kv_set(kv, line, eq + 1);                /* invalid keys are skipped */
    }
    fclose(f);
    return 0;
}

int sx_kv_save(const sx_kv *kv, const char *path)
{
    char tmp[1024];
    if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp) return -1;
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;
    fputs("# Save SyncAD settings\n", f);
    for (size_t i = 0; i < kv->n; i++) fprintf(f, "%s=%s\n", kv->p[i].k, kv->p[i].v);
    if (fclose(f) != 0) { remove(tmp); return -1; }
    if (rename(tmp, path) == 0) return 0;
    char bak[1024];
    if (snprintf(bak, sizeof bak, "%s.bak", path) >= (int)sizeof bak) { remove(tmp); return -1; }
    remove(bak);
    if (rename(path, bak) != 0) { remove(tmp); return -1; }
    if (rename(tmp, path) != 0) { rename(bak, path); remove(tmp); return -1; }
    remove(bak);
    return 0;
}

void sx_hex_encode(const uint8_t *in, size_t n, char *out)
{
    static const char d[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) { out[2 * i] = d[in[i] >> 4]; out[2 * i + 1] = d[in[i] & 15]; }
    out[2 * n] = 0;
}

int sx_hex_decode(const char *hex, uint8_t *out, size_t n)
{
    if (strlen(hex) != 2 * n) return -1;
    for (size_t i = 0; i < n; i++) {
        int v = 0;
        for (int j = 0; j < 2; j++) {
            char c = hex[2 * i + j];
            int x = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10
                  : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
            if (x < 0) return -1;
            v = v * 16 + x;
        }
        out[i] = (uint8_t)v;
    }
    return 0;
}
