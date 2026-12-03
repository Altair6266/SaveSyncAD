// SPDX-License-Identifier: GPL-3.0-or-later
#include "library.h"
#include "sfo.h"
#include "transfer.h"
#include "hbcatalog.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#if defined(__vita__) || defined(SX_VITA)
#define lstat stat
#endif

/* out = a + "/" + b; -1 if it does not fit. */
static int pjoin(char *out, size_t cap, const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    if (la + 1 + lb + 1 > cap) return -1;
    memcpy(out, a, la);
    out[la] = '/';
    memcpy(out + la + 1, b, lb + 1);
    return 0;
}

static int is_dir(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISDIR(st.st_mode); }
static int is_file(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISREG(st.st_mode); }

static int member_add(sx_game *g, const char *rel)
{
    char **nm = realloc(g->members, (g->n_members + 1) * sizeof *nm);
    if (!nm) return SX_ERR_NOMEM;
    g->members = nm;
    char *c = strdup(rel);
    if (!c) return SX_ERR_NOMEM;
    g->members[g->n_members++] = c;
    return SX_OK;
}

static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static int cmp_game(const void *a, const void *b)
{
    const sx_game *x = a, *y = b;
    int ux = strcmp(x->name, x->title_id) == 0, uy = strcmp(y->name, y->title_id) == 0;   /* no known name: last */
    if (ux != uy) return ux - uy;
    int c = strcasecmp(x->name, y->name);
    return c ? c : strcmp(x->title_id, y->title_id);
}

/* The app's title from its param.sfo; newlines (multi-line titles) become spaces. */
static int read_title(const char *sfo_path, char *name, size_t cap)
{
    sx_sfo *s = sx_sfo_load(sfo_path);
    int ok = 0;
    if (!s) return 0;
    char t[96];
    if (sx_sfo_get_string(s, "TITLE", t, sizeof t) == 0 && t[0]) {
        for (char *c = t; *c; c++) if (*c == '\n' || *c == '\r') *c = ' ';
        snprintf(name, cap, "%s", t);
        ok = 1;
    }
    sx_sfo_free(s);
    return ok;
}

/* pattern with one "%s" -> out */
static int expand(const char *pattern, const char *id, char *out, size_t cap)
{
    const char *p = strstr(pattern, "%s");
    if (!p) return -1;
    size_t head = (size_t)(p - pattern), tail = strlen(p + 2), li = strlen(id);
    if (head + li + tail + 1 > cap) return -1;
    memcpy(out, pattern, head);
    memcpy(out + head, id, li);
    memcpy(out + head + li, p + 2, tail + 1);
    return 0;
}

/* The first icon found is the preferred one, the next ones are kept as alternatives. */
static void icon_add(sx_game *g, const char *path, int source)
{
    if (strlen(path) >= SX_PATH_MAX) return;
    if (!g->icon_path[0]) { memcpy(g->icon_path, path, strlen(path) + 1); g->icon_source = source; return; }
    if (!strcmp(g->icon_path, path)) return;
    for (int i = 0; i < g->n_icon_alt; i++) if (!strcmp(g->icon_alt[i], path)) return;
    if (g->n_icon_alt < 3) memcpy(g->icon_alt[g->n_icon_alt++], path, strlen(path) + 1);
}

/* Name and icon from the info dirs. Returns with g->installed set if an installed dir matched. */
static void lookup_info(sx_game *g, const sx_info_dir *info, size_t n_info, const char *id)
{
    int have_name = 0;
    for (size_t i = 0; i < n_info; i++) {
        char dir[SX_PATH_MAX * 2], f[SX_PATH_MAX * 2];
        if (expand(info[i].pattern, id, dir, sizeof dir) || !is_dir(dir)) continue;
        if (info[i].installed) g->installed = 1;
        if (!have_name) {
            if (pjoin(f, sizeof f, dir, "sce_sys/param.sfo") == 0 && read_title(f, g->name, sizeof g->name)) have_name = 1;
            else if (pjoin(f, sizeof f, dir, "param.sfo") == 0 && read_title(f, g->name, sizeof g->name)) have_name = 1;
        }
        char icon[SX_PATH_MAX * 2];
        icon[0] = 0;
        if (pjoin(f, sizeof f, dir, "sce_sys/icon0.png") == 0 && is_file(f)) memcpy(icon, f, strlen(f) + 1);
        else if (pjoin(f, sizeof f, dir, "icon0.png") == 0 && is_file(f)) memcpy(icon, f, strlen(f) + 1);
        if (icon[0]) icon_add(g, icon, info[i].installed ? 1 : 2);
    }
}

int sx_is_official_id(const char *id)
{
    if (strlen(id) != 9 || strncmp(id, "PCS", 3) != 0 || id[3] < 'A' || id[3] > 'I') return 0;
    for (int i = 4; i < 9; i++) if (id[i] < '0' || id[i] > '9') return 0;
    return 1;
}

int sx_library_scan(const char *const *save_roots, size_t n_save, const sx_info_dir *info, size_t n_info,
                    int official_only, sx_game **out, size_t *count)
{
    sx_game *v = NULL;
    size_t n = 0, cap = 0;
    int opened = 0;
    *out = NULL; *count = 0;
    for (size_t r = 0; r < n_save; r++) {
        DIR *d = opendir(save_roots[r]);
        struct dirent *e;
        if (!d) continue;
        opened++;
        while ((e = readdir(d))) {
            char path[SX_PATH_MAX * 2];
            if (e->d_name[0] == '.' || strlen(e->d_name) >= SX_TITLE_LEN) continue;
            char id[SX_TITLE_LEN];
            memcpy(id, e->d_name, strlen(e->d_name) + 1);          /* length checked above */
            if (!sx_title_ok(id) || (official_only && !sx_is_official_id(id))) continue;
            if (pjoin(path, sizeof path, save_roots[r], id) || !is_dir(path)) continue;
            int dup = 0;
            for (size_t i = 0; i < n; i++) if (!strcmp(v[i].title_id, id)) { dup = 1; break; }
            if (dup) continue;                                       /* first root wins */

            if (n == cap) {
                size_t nc = cap ? cap * 2 : 64;
                sx_game *nv = realloc(v, nc * sizeof *nv);
                if (!nv) { sx_library_free(v, n); closedir(d); return SX_ERR_NOMEM; }
                v = nv; cap = nc;
            }
            if (strlen(path) >= sizeof v[0].save_path || strlen(save_roots[r]) >= sizeof v[0].base) continue;
            sx_game *g = &v[n++];
            memset(g, 0, sizeof *g);
            memcpy(g->title_id, id, strlen(id) + 1);
            memcpy(g->name, id, strlen(id) + 1);
            memcpy(g->save_path, path, strlen(path) + 1);
            memcpy(g->base, save_roots[r], strlen(save_roots[r]) + 1);
            g->root_index = (int)r;
            g->kind = SX_KIND_VITA;
            if (member_add(g, id) != SX_OK) { sx_library_free(v, n); closedir(d); return SX_ERR_NOMEM; }

            lookup_info(g, info, n_info, id);
            char f[SX_PATH_MAX * 2];
            if (pjoin(f, sizeof f, path, "sce_sys/icon0.png") == 0 && is_file(f)) icon_add(g, f, 3);   /* last resort: the save's own icon */
            if (pjoin(f, sizeof f, path, "sce_sys/param.sfo") == 0) {
                sx_sfo *sf = sx_sfo_load(f);
                if (sf) { sx_sfo_get_u64(sf, "ACCOUNT_ID", &g->account_id); sx_sfo_free(sf); }
            }
        }
        closedir(d);
    }
    if (!opened) return SX_ERR_FS;
    if (n) qsort(v, n, sizeof *v, cmp_game);
    *out = v; *count = n;
    return SX_OK;
}

void sx_library_free(sx_game *g, size_t count)
{
    if (!g) return;
    for (size_t i = 0; i < count; i++) {
        for (size_t j = 0; j < g[i].n_members; j++) free(g[i].members[j]);
        free(g[i].members);
    }
    free(g);
}

static int stats_rec(const char *dir, int depth, uint64_t *bytes, uint32_t *files, int64_t *mtime, uint32_t max_files, int *hit)
{
    if (depth > SX_MAX_DEPTH) return SX_ERR_LIMIT;
    DIR *d = opendir(dir);
    struct dirent *e;
    int rc = SX_OK;
    if (!d) return SX_ERR_FS;
    while (rc == SX_OK && !(hit && *hit) && (e = readdir(d))) {
        char p[SX_PATH_MAX * 2];
        struct stat st;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (max_files && *files >= max_files) { if (hit) *hit = 1; break; }
        if (pjoin(p, sizeof p, dir, e->d_name)) { rc = SX_ERR_LIMIT; break; }
        if (lstat(p, &st)) { rc = SX_ERR_FS; break; }
        if (S_ISDIR(st.st_mode)) rc = stats_rec(p, depth + 1, bytes, files, mtime, max_files, hit);
        else if (S_ISREG(st.st_mode)) {
            *bytes += (uint64_t)st.st_size; (*files)++;
            if ((int64_t)st.st_mtime > *mtime) *mtime = (int64_t)st.st_mtime;
        }
    }
    closedir(d);
    return rc;
}

int sx_dir_stats_limited(const char *dir, uint32_t max_files, uint64_t *bytes, uint32_t *files, int64_t *newest_mtime, int *complete)
{
    uint64_t b = 0; uint32_t f = 0; int64_t m = 0;
    int hit = 0;
    int rc = stats_rec(dir, 0, &b, &f, &m, max_files, &hit);
    if (rc) return rc;
    if (bytes) *bytes = b;
    if (files) *files = f;
    if (newest_mtime) *newest_mtime = m;
    if (complete) *complete = !hit;
    return SX_OK;
}

int sx_dir_stats(const char *dir, uint64_t *bytes, uint32_t *files, int64_t *newest_mtime)
{
    return sx_dir_stats_limited(dir, 0, bytes, files, newest_mtime, NULL);
}

/* ---------- PSP (Adrenaline) ---------- */

static int psp_prefix_ok(const char *name)
{
    if (strlen(name) < 9) return 0;
    for (int i = 0; i < 4; i++) if (!((name[i] >= 'A' && name[i] <= 'Z') || (name[i] >= 'a' && name[i] <= 'z'))) return 0;
    for (int i = 4; i < 9; i++) if (!(name[i] >= '0' && name[i] <= '9')) return 0;
    return 1;
}

static void free_names(char **v, size_t n) { for (size_t i = 0; i < n; i++) free(v[i]); free(v); }

int sx_library_scan_psp(const char *root, sx_game **out, size_t *count)
{
    DIR *d = opendir(root);
    struct dirent *e;
    char **names = NULL;
    size_t nn = 0, cap = 0;
    *out = NULL; *count = 0;
    if (!d) return SX_ERR_FS;
    while ((e = readdir(d))) {
        char path[SX_PATH_MAX * 2];
        if (e->d_name[0] == '.' || strlen(e->d_name) >= 64 || !sx_path_ok(e->d_name, strlen(e->d_name))) continue;
        if (!psp_prefix_ok(e->d_name)) continue;
        if (pjoin(path, sizeof path, root, e->d_name) || !is_dir(path)) continue;
        if (nn == cap) {
            size_t nc = cap ? cap * 2 : 32;
            char **nv = realloc(names, nc * sizeof *nv);
            if (!nv) { free_names(names, nn); closedir(d); return SX_ERR_NOMEM; }
            names = nv; cap = nc;
        }
        names[nn] = strdup(e->d_name);
        if (!names[nn]) { free_names(names, nn); closedir(d); return SX_ERR_NOMEM; }
        nn++;
    }
    closedir(d);
    if (nn) qsort(names, nn, sizeof *names, cmp_str);          /* slots of one game become neighbours */

    sx_game *v = NULL;
    size_t n = 0;
    if (nn) {
        v = calloc(nn, sizeof *v);
        if (!v) { free_names(names, nn); return SX_ERR_NOMEM; }
    }
    for (size_t i = 0; i < nn;) {
        size_t j = i;
        while (j < nn && strncmp(names[j], names[i], 9) == 0) j++;
        sx_game *g = &v[n++];
        char prefix[10], path[SX_PATH_MAX * 2], f[SX_PATH_MAX * 2];
        memcpy(prefix, names[i], 9); prefix[9] = 0;
        g->kind = SX_KIND_PSP;
        snprintf(g->title_id, sizeof g->title_id, "PSP_%s", prefix);
        memcpy(g->name, prefix, 10);
        g->installed = 1;
        if (strlen(root) >= sizeof g->base) { sx_library_free(v, n); free_names(names, nn); return SX_ERR_LIMIT; }
        memcpy(g->base, root, strlen(root) + 1);
        size_t primary = i;                                       /* prefer the PROFILE slot (icon) */
        for (size_t k = i; k < j; k++) if (strstr(names[k], "PROFILE")) { primary = k; break; }
        for (size_t k = i; k < j; k++) {
            if (member_add(g, names[k]) != SX_OK) { sx_library_free(v, n); free_names(names, nn); return SX_ERR_NOMEM; }
            if (g->icon_path[0] == 0 || k == primary) {
                if (pjoin(path, sizeof path, root, names[k]) == 0 && pjoin(f, sizeof f, path, "ICON0.PNG") == 0 &&
                    is_file(f) && strlen(f) < sizeof g->icon_path && (g->icon_path[0] == 0 || k == primary))
                    memcpy(g->icon_path, f, strlen(f) + 1);
            }
        }
        if (pjoin(path, sizeof path, root, names[primary]) == 0 && strlen(path) < sizeof g->save_path)
            memcpy(g->save_path, path, strlen(path) + 1);
        for (size_t k = i; k < j; k++) {                          /* the title lives in one of the slots' PARAM.SFO */
            if (pjoin(path, sizeof path, root, names[k]) || pjoin(f, sizeof f, path, "PARAM.SFO")) continue;
            sx_sfo *sf = sx_sfo_load(f);
            if (!sf) continue;
            char t[96];
            int ok = sx_sfo_get_string(sf, "TITLE", t, sizeof t) == 0 && t[0];
            sx_sfo_free(sf);
            if (ok) {
                for (char *c = t; *c; c++) if (*c == '\n' || *c == '\r') *c = ' ';
                snprintf(g->name, sizeof g->name, "%s", t);
                break;
            }
        }
        i = j;
    }
    free_names(names, nn);
    if (n) qsort(v, n, sizeof *v, cmp_game);
    *out = v; *count = n;
    return SX_OK;
}

/* ---------- RetroArch ---------- */

static uint32_t fnv1a(const char *s)
{
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h;
}

static int ci_equal(const char *a, const char *b) { return strcasecmp(a, b) == 0; }

/* If `file` is a RetroArch save or savestate, copy the ROM name into stem and return 1. */
static int ra_stem(const char *file, char *stem, size_t cap)
{
    static const char *const exts[] = { "srm", "sav", "rtc", "eep", "fla", "mcr", "dsv", "bsv" };
    const char *dot = strrchr(file, '.');
    if (!dot || dot == file) return 0;
    for (size_t i = 0; i < sizeof exts / sizeof exts[0]; i++)
        if (ci_equal(dot + 1, exts[i])) { size_t n = (size_t)(dot - file); if (n >= cap) return 0; memcpy(stem, file, n); stem[n] = 0; return 1; }
    /* savestates: <rom>.state, <rom>.state<N>, <rom>.state.auto */
    const char *st = NULL;
    for (const char *p = file; *p; p++) if (strncasecmp(p, ".state", 6) == 0) st = p;   /* the last one */
    if (!st || st == file) return 0;
    const char *rest = st + 6;
    int ok = (*rest == 0) || ci_equal(rest, ".auto");
    if (!ok) { ok = 1; for (const char *c = rest; *c; c++) if (*c < '0' || *c > '9') { ok = 0; break; } }
    if (!ok) return 0;
    size_t n = (size_t)(st - file);
    if (n >= cap) return 0;
    memcpy(stem, file, n); stem[n] = 0;
    return 1;
}

typedef struct { sx_game *v; size_t n, cap; } ra_set;

static int ra_add(ra_set *rs, const char *stem, const char *rel)
{
    size_t i;
    for (i = 0; i < rs->n; i++) if (strcmp(rs->v[i].name, stem) == 0) break;
    if (i == rs->n) {
        if (rs->n == rs->cap) {
            size_t nc = rs->cap ? rs->cap * 2 : 32;
            sx_game *nv = realloc(rs->v, nc * sizeof *nv);
            if (!nv) return SX_ERR_NOMEM;
            rs->v = nv; rs->cap = nc;
        }
        sx_game *g = &rs->v[rs->n++];
        memset(g, 0, sizeof *g);
        g->kind = SX_KIND_RETROARCH;
        g->installed = 1;
        snprintf(g->name, sizeof g->name, "%s", stem);
        uint32_t h = fnv1a(stem);
        for (;;) {                                               /* keep ids unique even if two names collide */
            int clash = 0;
            snprintf(g->title_id, sizeof g->title_id, "RA_%08x", (unsigned)h);
            for (size_t k = 0; k + 1 < rs->n; k++) if (!strcmp(rs->v[k].title_id, g->title_id)) { clash = 1; break; }
            if (!clash) break;
            h = h * 31u + 1u;
        }
        i = rs->n - 1;
    }
    return member_add(&rs->v[i], rel);
}

static int ra_scan_dir(ra_set *rs, const char *root, const char *sub, const char *rel_dir, int depth)
{
    char dir[SX_PATH_MAX * 2];
    (void)sub;
    if (rel_dir[0]) { if (pjoin(dir, sizeof dir, root, rel_dir)) return SX_OK; }
    else if (snprintf(dir, sizeof dir, "%s", root) >= (int)sizeof dir) return SX_OK;
    DIR *d = opendir(dir);
    struct dirent *e;
    int rc = SX_OK;
    if (!d) return SX_OK;
    while (rc == SX_OK && (e = readdir(d))) {
        char rel[SX_PATH_MAX], full[SX_PATH_MAX * 2], stem[96];
        if (e->d_name[0] == '.' || strlen(e->d_name) >= 128) continue;
        if (pjoin(rel, sizeof rel, rel_dir, e->d_name) || pjoin(full, sizeof full, root, rel)) continue;
        if (is_dir(full)) { if (depth > 0) rc = ra_scan_dir(rs, root, sub, rel, depth - 1); continue; }
        if (!sx_path_ok(rel, strlen(rel))) continue;
        if (ra_stem(e->d_name, stem, sizeof stem)) rc = ra_add(rs, stem, rel);
    }
    closedir(d);
    return rc;
}

int sx_library_scan_retroarch(const char *root, sx_game **out, size_t *count)
{
    static const char *const subs[] = { "savefiles", "savestates" };
    ra_set rs = { NULL, 0, 0 };
    int found = 0, rc = SX_OK;
    *out = NULL; *count = 0;
    for (size_t i = 0; i < 2 && rc == SX_OK; i++) {
        char dir[SX_PATH_MAX * 2];
        if (pjoin(dir, sizeof dir, root, subs[i]) || !is_dir(dir)) continue;
        found = 1;
        rc = ra_scan_dir(&rs, root, subs[i], subs[i], 1);          /* depth 1: the "sort by core" level */
    }
    if (rc) { sx_library_free(rs.v, rs.n); return rc; }
    if (!found) return SX_ERR_FS;
    if (strlen(root) >= sizeof rs.v[0].base && rs.n) { sx_library_free(rs.v, rs.n); return SX_ERR_LIMIT; }
    for (size_t i = 0; i < rs.n; i++) {
        memcpy(rs.v[i].base, root, strlen(root) + 1);
        qsort(rs.v[i].members, rs.v[i].n_members, sizeof(char *), cmp_str);
    }
    if (rs.n) qsort(rs.v, rs.n, sizeof *rs.v, cmp_game);
    *out = rs.v; *count = rs.n;
    return SX_OK;
}

int sx_game_stats_limited(const sx_game *g, uint32_t max_files, uint64_t *bytes, uint32_t *files, int64_t *newest_mtime, int *complete)
{
    uint64_t b = 0; uint32_t f = 0; int64_t m = 0;
    int hit = 0;
    for (size_t i = 0; i < g->n_members && !hit; i++) {
        char p[SX_PATH_MAX * 2];
        struct stat st;
        if (pjoin(p, sizeof p, g->base, g->members[i]) || lstat(p, &st)) return SX_ERR_FS;
        if (S_ISDIR(st.st_mode)) { int rc = stats_rec(p, 0, &b, &f, &m, max_files, &hit); if (rc) return rc; }
        else if (S_ISREG(st.st_mode)) { b += (uint64_t)st.st_size; f++; if ((int64_t)st.st_mtime > m) m = (int64_t)st.st_mtime; if (max_files && f >= max_files) hit = 1; }
    }
    if (bytes) *bytes = b;
    if (files) *files = f;
    if (newest_mtime) *newest_mtime = m;
    if (complete) *complete = !hit;
    return SX_OK;
}

int sx_game_stats(const sx_game *g, uint64_t *bytes, uint32_t *files, int64_t *newest_mtime)
{
    uint64_t b = 0; uint32_t f = 0; int64_t m = 0;
    for (size_t i = 0; i < g->n_members; i++) {
        char p[SX_PATH_MAX * 2];
        struct stat st;
        if (pjoin(p, sizeof p, g->base, g->members[i]) || lstat(p, &st)) return SX_ERR_FS;
        if (S_ISDIR(st.st_mode)) { int rc = stats_rec(p, 0, &b, &f, &m, 0, NULL); if (rc) return rc; }
        else if (S_ISREG(st.st_mode)) { b += (uint64_t)st.st_size; f++; if ((int64_t)st.st_mtime > m) m = (int64_t)st.st_mtime; }
    }
    if (bytes) *bytes = b;
    if (files) *files = f;
    if (newest_mtime) *newest_mtime = m;
    return SX_OK;
}

int sx_game_install_depth(const sx_game *g)
{
    if (g->kind == SX_KIND_RETROARCH) return 0;
    if (g->kind == SX_KIND_HOMEBREW)
        for (size_t i = 0; i < g->n_members; i++) if (strchr(g->members[i], '/')) return 0;
    return 1;
}

const char *sx_kind_name(sx_kind k)
{
    switch (k) {
    case SX_KIND_VITA: return "vita";
    case SX_KIND_PSP: return "psp";
    case SX_KIND_RETROARCH: return "retroarch";
    case SX_KIND_HOMEBREW: return "homebrew";
    }
    return "vita";
}

/* ---------- Homebrew profiles ---------- */

static int starts_with(const char *s, const char *p) { return strncmp(s, p, strlen(p)) == 0; }

int sx_hb_profile_remove(sx_kv *kv, const char *id)
{
    char prefix[40];
    if (snprintf(prefix, sizeof prefix, "hb.%s.", id) >= (int)sizeof prefix) return -1;
    for (size_t i = sx_kv_count(kv); i-- > 0;) {
        const char *k = sx_kv_key_at(kv, i);
        if (k && starts_with(k, prefix)) {
            char key[96];
            snprintf(key, sizeof key, "%s", k);                      /* the store frees its copy when removing */
            sx_kv_set(kv, key, NULL);
        }
    }
    return 0;
}

int sx_hb_profile_set(sx_kv *kv, const char *id, const char *name, const char *base, const char *const *members, size_t n)
{
    char key[96], num[24];
    if (!sx_title_ok(id) || strlen(id) >= SX_TITLE_LEN || !base || !base[0] || n == 0 || n > 64) return -1;
    for (size_t i = 0; i < n; i++) if (!sx_path_ok(members[i], strlen(members[i]))) return -1;
    sx_hb_profile_remove(kv, id);
    snprintf(key, sizeof key, "hb.%s.base", id);
    if (sx_kv_set(kv, key, base)) return -1;
    snprintf(key, sizeof key, "hb.%s.name", id);
    if (sx_kv_set(kv, key, name && name[0] ? name : id)) return -1;
    snprintf(key, sizeof key, "hb.%s.n", id);
    snprintf(num, sizeof num, "%u", (unsigned)n);
    if (sx_kv_set(kv, key, num)) return -1;
    for (size_t i = 0; i < n; i++) {
        snprintf(key, sizeof key, "hb.%s.m%u", id, (unsigned)i);
        if (sx_kv_set(kv, key, members[i])) return -1;
    }
    return 0;
}

static const char *const HIDE_WORDS[] = {         /* known non-games, matched in the name or id (case-insensitive) */
    "mgba", "moonlight", "ezremote", "media importer", "mediaimporter", "vitashell", "retroarch", "adrenaline",
    "pkgj", "download enabler", "vitadb", "psvimgtools", "henkaku", "molecularshell",
};

static int contains_ci(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    for (; *hay; hay++) if (strncasecmp(hay, needle, n) == 0) return 1;
    return 0;
}

/* Exact title aliases, ignoring ASCII case and common word separators. Do not
 * hide everything containing "manager", "theme" or "TLS": those can be games. */
static int title_alias(const char *name, const char *alias)
{
    while (*name || *alias) {
        while (*name == ' ' || *name == '\t' || *name == '\r' || *name == '\n' || *name == '-' || *name == '_' || *name == '.') name++;
        unsigned char c = (unsigned char)*name;
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if (c != (unsigned char)*alias) return 0;
        if (!c) return 1;
        name++; alias++;
    }
    return 1;
}

const char *sx_hb_hide_reason(const sx_kv *kv, const char *id, const char *name)
{
    char key[40];
    snprintf(key, sizeof key, "hide.%s", id);
    const char *v = sx_kv_get(kv, key);
    if (v && *v) return atoi(v) != 0 ? "hidden by user" : NULL;
    char profile_key[96];
    snprintf(profile_key, sizeof profile_key, "hb.%s.base", id);
    if (sx_kv_get(kv, profile_key)) return NULL; /* an explicitly configured save profile */
    if (!strcmp(id, "SSAD00001") || !strcmp(id, "SXDB00001")) return "Save SyncAD utility";
    /* Explicit product exception: DSVita saves are wanted even though VitaDB
     * correctly categorises the application as an emulator. User hide wins above. */
    if (!strcmp(id, "DSVITA000")) return NULL;
    int category=sx_hb_catalog_type(id);
    if(category==4)return "catalog: utility";
    if(category==5)return "catalog: emulator";
    if(category==1||category==2)return NULL;
    static const char *const aliases[] = {
        "customthememanager", "customthemesmanager", "itlsenso", "itslenso", "itlsensoinstaller",
        "yamtinstaller", "switchfin", "vitadeploy"
    };
    for (size_t i = 0; i < sizeof aliases / sizeof aliases[0]; i++)
        if (title_alias(name, aliases[i]) || title_alias(id, aliases[i])) return "known utility";
    for (size_t i = 0; i < sizeof HIDE_WORDS / sizeof HIDE_WORDS[0]; i++)
        if (contains_ci(name, HIDE_WORDS[i]) || contains_ci(id, HIDE_WORDS[i])) return "known utility";
    return NULL;
}

int sx_hb_is_hidden(const sx_kv *kv, const char *id, const char *name)
{
    return sx_hb_hide_reason(kv, id, name) != NULL;
}

int sx_hb_set_hidden(sx_kv *kv, const char *id, int hidden)
{
    char key[40];
    if (!sx_title_ok(id)) return -1;
    snprintf(key, sizeof key, "hide.%s", id);
    return sx_kv_set_int(kv, key, hidden ? 1 : 0);
}

static int hb_has_profile(const sx_kv *kv, const char *id)
{
    char key[96];
    snprintf(key, sizeof key, "hb.%s.base", id);
    return sx_kv_get(kv, key) != NULL;
}

static int hb_push(sx_game **v, size_t *n, size_t *cap)
{
    if (*n == *cap) {
        size_t nc = *cap ? *cap * 2 : 16;
        sx_game *nv = realloc(*v, nc * sizeof **v);
        if (!nv) return SX_ERR_NOMEM;
        *v = nv; *cap = nc;
    }
    memset(&(*v)[*n], 0, sizeof **v);
    (*n)++;
    return SX_OK;
}

static int hb_add_at(sx_game *g, const char *base, const char *member)
{
    const char *suffix = base + strlen(g->base);
    while (*suffix == '/') suffix++;
    char rel[SX_PATH_MAX];
    if (*suffix) { if (pjoin(rel,sizeof rel,suffix,member)) return SX_ERR_LIMIT; }
    else { if (strlen(member) >= sizeof rel) return SX_ERR_LIMIT; memcpy(rel,member,strlen(member)+1); }
    if (!sx_path_ok(rel,strlen(rel))) return SX_ERR_PATH;
    for (size_t i = 0; i < g->n_members; i++) {
        size_t n=strlen(g->members[i]);
        if (!strcmp(g->members[i],rel) || (!strncmp(g->members[i],rel,n) && rel[n]=='/')) return SX_OK;
    }
    return member_add(g,rel);
}
/* Hollow Knight keeps slot files beside its resources on the user's Vita.
 * Match user<N>[_<version>].dat[.bak<N>] only, not arbitrary DAT assets. */
static int hb_hollow_slot_file(const char *name)
{
    if (strncasecmp(name,"user",4)) return 0;
    const char *p=name+4;
    if (*p<'0' || *p>'9') return 0;
    while (*p>='0' && *p<='9') p++;
    if (*p=='_') {
        p++;
        if (*p<'0' || *p>'9') return 0;
        while (*p>='0' && *p<='9') p++;
        while (*p=='.' && p[1]>='0' && p[1]<='9') {
            p++;
            while (*p>='0' && *p<='9') p++;
        }
    }
    if (strncasecmp(p,".dat",4)) return 0;
    p+=4;
    if (!*p) return 1;
    if (strncasecmp(p,".bak",4)) return 0;
    p+=4;
    if (*p<'0' || *p>'9') return 0;
    while (*p>='0' && *p<='9') p++;
    return !*p;
}
static int hb_add_data(sx_game *g, const char *base, const char *folder, int strict)
{
    const char *leaf = strrchr(folder,'/'); leaf = leaf ? leaf+1 : folder;
    if (!strcasecmp(leaf,"save") || !strcasecmp(leaf,"saves") || !strcasecmp(leaf,"savegames")) return hb_add_at(g,base,folder);
    char full[SX_PATH_MAX*2];
    if (pjoin(full,sizeof full,base,folder)) return SX_ERR_LIMIT;
    DIR *d = opendir(full); if (!d) return SX_ERR_FS;
    struct dirent *e; size_t before = g->n_members, visited = 0;
    int hollow_knight = !strcmp(g->title_id,"HKVT12222") || title_alias(g->name,"hollowknight") || title_alias(g->name,"hollowknightvita");
    int rc = SX_OK;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name,".") || !strcmp(e->d_name,"..")) continue;
        if (++visited > 4096) { rc = SX_ERR_LIMIT; break; }
        size_t n = strlen(e->d_name);
        int save_dir = !strcasecmp(e->d_name,"save") || !strcasecmp(e->d_name,"saves") || !strcasecmp(e->d_name,"savegames");
        int save_file = (n > 4 && !strcasecmp(e->d_name+n-4,".sav")) || !strcasecmp(e->d_name,"save.bin");
        if (hollow_knight && hb_hollow_slot_file(e->d_name)) save_file=1;
        if (!save_dir && !save_file) continue;
        char path[SX_PATH_MAX*2], member[SX_PATH_MAX];
        if (pjoin(path,sizeof path,full,e->d_name) || pjoin(member,sizeof member,folder,e->d_name)) { rc = SX_ERR_LIMIT; break; }
        if ((save_dir && is_dir(path)) || (save_file && is_file(path))) {
            if (g->n_members-before >= 64) { rc = SX_ERR_LIMIT; break; }
            if ((rc = hb_add_at(g,base,member))) break;
        }
    }
    closedir(d);
    /* Preserve the old broad guess for unrecognised layouts; known profiles
     * and the log make that fallback explicit rather than claiming certainty. */
    if (!rc && g->n_members == before) rc = strict ? SX_ERR_NOTFOUND : hb_add_at(g,base,folder);
    return rc;
}

int sx_library_scan_homebrew_logged(const sx_kv *kv, const sx_info_dir *info, size_t n_info,
                             const char *const *app_roots, size_t n_app, const char *save_root, const char *data_root,
                             sx_game **out, size_t *count, sx_hb_log_fn log)
{
    sx_game *v = NULL;
    size_t n = 0, cap = 0;
    *out = NULL; *count = 0;

    /* 1. profiles chosen by the user */
    for (size_t i = 0; i < sx_kv_count(kv); i++) {
        const char *k = sx_kv_key_at(kv, i);
        size_t kl = k ? strlen(k) : 0;
        if (!k || !starts_with(k, "hb.") || kl < 3 + 1 + 5 || strcmp(k + kl - 5, ".base") != 0) continue;
        char id[SX_TITLE_LEN];
        size_t il = kl - 3 - 5;
        if (il == 0 || il >= sizeof id) continue;
        memcpy(id, k + 3, il); id[il] = 0;
        if (!sx_title_ok(id)) continue;
        const char *hidden = sx_hb_hide_reason(kv, id, id);
        if (hidden) { if (log) log("homebrew: skipped profile %s: %s", id, hidden); continue; }
        const char *base = sx_kv_value_at(kv, i);
        char key[96];
        snprintf(key, sizeof key, "hb.%s.n", id);
        int nm = sx_kv_get_int(kv, key, 0);
        if (!base || strlen(base) >= SX_PATH_MAX || nm < 1 || nm > 64) continue;
        if (hb_push(&v, &n, &cap)) { sx_library_free(v, n); return SX_ERR_NOMEM; }
        sx_game *g = &v[n - 1];
        g->kind = SX_KIND_HOMEBREW;
        memcpy(g->title_id, id, strlen(id) + 1);
        memcpy(g->base, base, strlen(base) + 1);
        memcpy(g->save_path, base, strlen(base) + 1);
        snprintf(key, sizeof key, "hb.%s.name", id);
        const char *nmv = sx_kv_get(kv, key);
        snprintf(g->name, sizeof g->name, "%s", nmv && nmv[0] ? nmv : id);
        for (int m = 0; m < nm; m++) {
            snprintf(key, sizeof key, "hb.%s.m%d", id, m);
            const char *mv = sx_kv_get(kv, key);
            if (mv && sx_path_ok(mv, strlen(mv)) && member_add(g, mv) != SX_OK) { sx_library_free(v, n); return SX_ERR_NOMEM; }
        }
        if (g->n_members == 0) { free(g->members); n--; continue; }
        lookup_info(g, info, n_info, id);
    }

    /* 2. found automatically: installed non-official apps with a save-like folder, unless hidden */
    sx_hb_candidate *c = NULL;
    size_t nc = 0;
    int rc = sx_hb_candidates(app_roots, n_app, save_root, data_root, &c, &nc);
    if (rc == SX_OK) {
        for (size_t i = 0; i < nc; i++) {
            if (hb_has_profile(kv, c[i].id)) continue;
            const char *reason = sx_hb_hide_reason(kv, c[i].id, c[i].name);
            if (reason) {
                if (log) log("homebrew: skipped %s \"%s\": %s", c[i].id, c[i].name, reason);
                continue;
            }
            if (hb_push(&v, &n, &cap)) { free(c); sx_library_free(v, n); return SX_ERR_NOMEM; }
            sx_game *g = &v[n - 1];
            g->kind = SX_KIND_HOMEBREW;
            memcpy(g->title_id, c[i].id, strlen(c[i].id) + 1);
            memcpy(g->name, c[i].name, strlen(c[i].name) + 1);
            memcpy(g->base, c[i].base, strlen(c[i].base) + 1);
            memcpy(g->save_path, c[i].base, strlen(c[i].base) + 1);
            int add_rc = c[i].selection ? hb_add_at(g,c[i].base,c[i].member) : hb_add_data(g,c[i].base,c[i].member,c[i].known_layout);
            if (add_rc == SX_ERR_NOTFOUND && c[i].known_layout) {
                if(log)log("homebrew: no recognised save content yet for %s",g->title_id);
                for(size_t m=0;m<g->n_members;m++)free(g->members[m]);
                free(g->members);n--;continue;
            }
            if (add_rc) { free(c); sx_library_free(v,n); return add_rc; }
            snprintf(g->save_path,sizeof g->save_path,"%s",g->base);
            if (log) for (size_t m = 0; m < g->n_members; m++) log("homebrew: save candidate %s: %s/%s",g->title_id,g->base,g->members[m]);
            lookup_info(g, info, n_info, c[i].id);
            if (!g->icon_path[0] && c[i].icon_path[0]) icon_add(g, c[i].icon_path, 1);
            g->installed = 1;
        }
    }
    free(c);
    if (rc != SX_OK) { sx_library_free(v, n); return rc; }
    if (n) qsort(v, n, sizeof *v, cmp_game);
    *out = v; *count = n;
    return SX_OK;
}

int sx_library_scan_homebrew(const sx_kv *kv, const sx_info_dir *info, size_t n_info,
                             const char *const *app_roots, size_t n_app, const char *save_root, const char *data_root,
                             sx_game **out, size_t *count)
{
    return sx_library_scan_homebrew_logged(kv, info, n_info, app_roots, n_app, save_root, data_root, out, count, NULL);
}

static int cmp_cand(const void *a, const void *b)
{
    return strcasecmp(((const sx_hb_candidate *)a)->name, ((const sx_hb_candidate *)b)->name);
}

enum { HB_DETECT, HB_DIRECTORY, HB_FILE };
typedef struct { const char *id, *title, *path; int selection; } hb_rule;
/* Release-maintained profiles. Titles below are exact aliases after separator
 * normalisation. A catalog category never supplies a save path by itself. */
static const hb_rule HB_RULES[] = {
    {"ACGC00001","animalcrossing","AnimalCrossing",HB_DETECT},
    {"","animalcrossingvita","AnimalCrossing",HB_DETECT},
    {"","stardewvalley","StardewValley",HB_DETECT},
    {"","stardewvalleyenhanced","StardewValley",HB_DETECT},
    {"DLTVITA01","deltarunevita","deltarune_saves",HB_DIRECTORY},
    {"","deltaruneonvita","deltarune_saves",HB_DIRECTORY},
    {"","deltarune","deltarune_saves",HB_DIRECTORY},
    {"BSHT00016","buckshotroulette","bsht",HB_DETECT},
    {"HKVT12222","hollowknight","HollowKnight",HB_DETECT},
    {"","hollowknightvita","HollowKnight",HB_DETECT},
    {"","celeste","Celeste/save/Saves",HB_DIRECTORY},
    {"","celestevita","Celeste/save/Saves",HB_DIRECTORY},
    {"","mkwiita","mkv/save.bin",HB_FILE},
    {"THUG20001","thug2","thug2-vita/save",HB_DIRECTORY},
    {"","thug2vita","thug2-vita/save",HB_DIRECTORY}
};
static const hb_rule *hb_rule_for(const char *id,const char *name)
{
    for(size_t i=0;i<sizeof HB_RULES/sizeof HB_RULES[0];i++)
        if(HB_RULES[i].id[0] && !strcmp(id,HB_RULES[i].id))return &HB_RULES[i];
    for(size_t i=0;i<sizeof HB_RULES/sizeof HB_RULES[0];i++)
        if(title_alias(name,HB_RULES[i].title))return &HB_RULES[i];
    return NULL;
}
/* Match names without changing their real spelling in paths or archives.
 * Bounded component lookup, with no recursive search through game assets. */
static int hb_resolve_case(const char *base,const char *rel,char out[128])
{
    if(!sx_path_ok(rel,strlen(rel)) || strlen(rel)>=128)return SX_ERR_PATH;
    char rest[128];snprintf(rest,sizeof rest,"%s",rel);out[0]=0;
    char *part=rest;
    while(part && *part) {
        char *next=strchr(part,'/');if(next)*next++=0;
        char parent[SX_PATH_MAX*2];
        if(out[0]) {if(pjoin(parent,sizeof parent,base,out))return SX_ERR_LIMIT;}
        else {if(strlen(base)>=sizeof parent)return SX_ERR_LIMIT;snprintf(parent,sizeof parent,"%s",base);}
        DIR *d=opendir(parent);if(!d)return SX_ERR_NOTFOUND;
        struct dirent *e;char found[128]="";size_t visited=0;int rc=SX_OK;
        while((e=readdir(d))) {
            if(++visited>4096){rc=SX_ERR_LIMIT;break;}
            if(strcasecmp(e->d_name,part))continue;
            if(found[0]){rc=SX_ERR_PATH;break;} /* ambiguous on case-sensitive host FS */
            if(strlen(e->d_name)>=sizeof found){rc=SX_ERR_LIMIT;break;}
            snprintf(found,sizeof found,"%s",e->d_name);
        }
        closedir(d);if(rc)return rc;if(!found[0])return SX_ERR_NOTFOUND;
        char joined[128];
        if(out[0]) {if(pjoin(joined,sizeof joined,out,found))return SX_ERR_LIMIT;}
        else snprintf(joined,sizeof joined,"%s",found);
        snprintf(out,128,"%s",joined);part=next;
    }
    return SX_OK;
}
static int hb_candidate_quality(const char *full)
{
    DIR *d=opendir(full);if(!d)return 0;
    struct dirent *e;size_t visited=0;int score=1;
    while((e=readdir(d))) {
        if(++visited>4096){score=0;break;}
        size_t n=strlen(e->d_name);
        int folder=!strcasecmp(e->d_name,"save") || !strcasecmp(e->d_name,"saves") || !strcasecmp(e->d_name,"savegames");
        int file=(n>4 && !strcasecmp(e->d_name+n-4,".sav")) || !strcasecmp(e->d_name,"save.bin");
        if(!folder && !file)continue;
        char path[SX_PATH_MAX*2];if(pjoin(path,sizeof path,full,e->d_name))continue;
        if((folder && is_dir(path)) || (file && is_file(path))){score=2;break;}
    }
    closedir(d);return score;
}

int sx_hb_candidates(const char *const *app_roots, size_t n_app, const char *save_root, const char *data_root,
                     sx_hb_candidate **out, size_t *count)
{
    (void)save_root; /* retained for API compatibility; auto Homebrew discovery is data-only */
    sx_hb_candidate *v = NULL;
    size_t n = 0, cap = 0;
    *out = NULL; *count = 0;
    for (size_t r = 0; r < n_app; r++) {
        DIR *d = opendir(app_roots[r]);
        struct dirent *e;
        if (!d) continue;
        while ((e = readdir(d))) {
            char id[SX_TITLE_LEN], dir[SX_PATH_MAX * 2], f[SX_PATH_MAX * 2];
            if (e->d_name[0] == '.' || strlen(e->d_name) >= SX_TITLE_LEN) continue;
            memcpy(id, e->d_name, strlen(e->d_name) + 1);
            if (!sx_title_ok(id) || sx_is_official_id(id)) continue;
            int dup = 0;
            for (size_t i = 0; i < n; i++) if (!strcmp(v[i].id, id)) { dup = 1; break; }
            if (dup || pjoin(dir, sizeof dir, app_roots[r], id) || !is_dir(dir)) continue;

            sx_hb_candidate c;
            memset(&c, 0, sizeof c);
            memcpy(c.id, id, strlen(id) + 1);
            memcpy(c.name, id, strlen(id) + 1);
            if (pjoin(f, sizeof f, dir, "sce_sys/param.sfo") == 0) read_title(f, c.name, sizeof c.name);
            if (pjoin(f, sizeof f, dir, "sce_sys/icon0.png") == 0 && is_file(f) && strlen(f) < sizeof c.icon_path)
                memcpy(c.icon_path, f, strlen(f) + 1);

            const hb_rule *rule=hb_rule_for(c.id,c.name);
            if (rule && data_root) {
                char actual[128];
                if(hb_resolve_case(data_root,rule->path,actual)!=SX_OK)continue;
                if(pjoin(f,sizeof f,data_root,actual) || strlen(data_root)>=sizeof c.base)continue;
                if(rule->selection==HB_FILE ? !is_file(f) : !is_dir(f))continue;
                snprintf(c.base,sizeof c.base,"%s",data_root);
                snprintf(c.member,sizeof c.member,"%s",actual);
                c.known_layout=1;
                c.selection=rule->selection;
                goto found_location;
            }

            /* Homebrew automatic discovery is restricted to the supplied data root. */
            char nospace[96];
            size_t k = 0;
            for (const char *p = c.name; *p && k + 1 < sizeof nospace; p++) if (*p != ' ' && *p != '/' && *p != ':') nospace[k++] = *p;
            nospace[k] = 0;
            const char *guess_name[3] = { id, c.name, nospace };
            int found = 0;
            for (int gi = 0; gi < 3; gi++) {
                char p2[SX_PATH_MAX * 2];
                if (!data_root || !guess_name[gi][0] || strlen(guess_name[gi]) >= sizeof c.member || !sx_path_ok(guess_name[gi], strlen(guess_name[gi]))) continue;
                char actual[128];
                if(hb_resolve_case(data_root,guess_name[gi],actual)!=SX_OK)continue;
                if (pjoin(p2, sizeof p2, data_root, actual) || !is_dir(p2) || strlen(data_root) >= sizeof c.base) continue;
                int quality=hb_candidate_quality(p2);
                if(quality<=found)continue;
                memcpy(c.base, data_root, strlen(data_root) + 1);
                memcpy(c.member, actual, strlen(actual) + 1);
                found = quality;
                if(found==2)break;
            }
            if (!found) continue;
found_location:
            if (n == cap) {
                size_t nc = cap ? cap * 2 : 32;
                sx_hb_candidate *nv = realloc(v, nc * sizeof *nv);
                if (!nv) { free(v); closedir(d); return SX_ERR_NOMEM; }
                v = nv; cap = nc;
            }
            v[n++] = c;
        }
        closedir(d);
    }
    if (n) qsort(v, n, sizeof *v, cmp_cand);
    *out = v; *count = n;
    return SX_OK;
}
