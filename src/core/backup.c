// SPDX-License-Identifier: GPL-3.0-or-later
#include "backup.h"
#include "kvstore.h"
#include "transfer.h"
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define NEWEST_TO_CHECK 5

static int pjoin(char *out, size_t cap, const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    if (la + 1 + lb + 1 > cap) return -1;
    memcpy(out, a, la); out[la] = '/'; memcpy(out + la + 1, b, lb + 1);
    return 0;
}

/* ---- names ---- */

void sx_backup_file_name(const sx_datetime *t, int is_auto, char out[48])
{
    snprintf(out, 48, "%04d%02d%02d-%02d%02d%02d%s.zip", t->year % 10000, t->month % 100, t->day % 100,
             t->hour % 100, t->min % 100, t->sec % 100, is_auto ? "-auto" : "");
}

int sx_backup_parse_name(const char *f, sx_datetime *t, int *is_auto)
{
    size_t n = strlen(f);
    if (n != 19 && n != 24) return -1;
    for (int i = 0; i < 15; i++) {
        if (i == 8) { if (f[i] != '-') return -1; }
        else if (!isdigit((unsigned char)f[i])) return -1;
    }
    int au = 0;
    if (n == 24) { if (strcmp(f + 15, "-auto.zip") != 0) return -1; au = 1; }
    else if (strcmp(f + 15, ".zip") != 0) return -1;
    char b[5];
    #define NUM(off, len) (memcpy(b, f + (off), (len)), b[(len)] = 0, atoi(b))
    sx_datetime d = { NUM(0, 4), NUM(4, 2), NUM(6, 2), NUM(9, 2), NUM(11, 2), NUM(13, 2) };
    #undef NUM
    if (d.month < 1 || d.month > 12 || d.day < 1 || d.day > 31 || d.hour > 23 || d.min > 59 || d.sec > 59) return -1;
    if (t) *t = d;
    if (is_auto) *is_auto = au;
    return 0;
}

static int cmp_newest(const void *a, const void *b)
{
    const sx_backup *x = a, *y = b;
    int c = strcmp(y->file, x->file);       /* the date-time text sorts chronologically; reversed = newest first */
    return c;
}

/* ---- metadata ---- */

static void oneline(char *s) { for (; *s; s++) if (*s == '\n' || *s == '\r') *s = ' '; }

int sx_backup_read_meta(const char *zip_path, sx_backup_meta *m)
{
    char buf[2048];
    size_t n = 0;
    memset(m, 0, sizeof *m);
    int rc = sx_zip_read_entry(zip_path, SX_BACKUP_META, buf, sizeof buf - 1, &n);
    if (rc == SX_ERR_NOTFOUND || rc == SX_ERR_LIMIT) return SX_ERR_ARCHIVE;
    if (rc) return rc;
    buf[n] = 0;
    sx_kv *kv = sx_kv_new();
    if (!kv) return SX_ERR_NOMEM;
    for (char *line = strtok(buf, "\n"); line; line = strtok(NULL, "\n")) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        sx_kv_set(kv, line, eq + 1);
    }
    const char *v;
    int ok = sx_kv_get_int(kv, "ssad", 0) == 1;
    #define COPY(field, key) do { v = sx_kv_get(kv, key); if (v) snprintf(m->field, sizeof m->field, "%s", v); } while (0)
    COPY(kind, "kind"); COPY(id, "id"); COPY(name, "name"); COPY(device, "device"); COPY(created, "created"); COPY(base_hint, "base");
    #undef COPY
    m->depth = sx_kv_get_int(kv, "depth", 1);
    m->is_auto = sx_kv_get_int(kv, "auto", 0);
    m->files = (uint32_t)sx_kv_get_int(kv, "files", 0);
    v = sx_kv_get(kv, "bytes");
    m->bytes = v ? strtoull(v, NULL, 10) : 0;
    v = sx_kv_get(kv, "hash");
    m->has_hash = v && sx_hex_decode(v, m->hash, 32) == 0;
    sx_kv_free(kv);
    if (!ok || !sx_title_ok(m->id) || (m->depth != 0 && m->depth != 1)) return SX_ERR_ARCHIVE;
    return SX_OK;
}

/* ---- create ---- */

typedef struct { sx_zip_writer *w; const char *base; int rc; } add_ctx;

static int add_cb(const char *rel, uint64_t size, void *u)
{
    add_ctx *c = u;
    char src[SX_PATH_MAX * 2];
    (void)size;
    if (pjoin(src, sizeof src, c->base, rel)) return SX_ERR_LIMIT;
    return sx_zip_add_file(c->w, rel, src);
}

static void newest_hash_matches(const char *dir, const uint8_t hash[32], char *found, size_t cap, int *match)
{
    sx_backup *v = NULL;
    size_t n = 0;
    *match = 0;
    /* list() needs root + id; this helper gets the id folder directly, so scan it here */
    DIR *d = opendir(dir);
    struct dirent *e;
    if (!d) return;
    v = calloc(64, sizeof *v);
    size_t cap_v = 64;
    while (v && (e = readdir(d))) {
        if (sx_backup_parse_name(e->d_name, NULL, NULL) != 0) continue;
        if (n == cap_v) { cap_v *= 2; sx_backup *nv = realloc(v, cap_v * sizeof *v); if (!nv) break; v = nv; }
        memcpy(v[n].file, e->d_name, strlen(e->d_name) + 1);       /* parse_name guarantees <= 24 chars */
        n++;
    }
    closedir(d);
    if (n) qsort(v, n, sizeof *v, cmp_newest);
    for (size_t i = 0; i < n && i < NEWEST_TO_CHECK; i++) {
        char p[SX_PATH_MAX * 2];
        sx_backup_meta m;
        if (pjoin(p, sizeof p, dir, v[i].file) == 0 && sx_backup_read_meta(p, &m) == SX_OK && m.has_hash && !memcmp(m.hash, hash, 32)) {
            if (found) snprintf(found, cap, "%s", p);
            *match = 1;
            break;
        }
    }
    free(v);
}

int sx_backup_create(const char *backup_root, const sx_game *g, const sx_datetime *now, int is_auto,
                     const char *device, int skip_if_unchanged, int *created, char *out_path, size_t out_cap)
{
    char dir[SX_PATH_MAX * 2], name[48], final_path[SX_PATH_MAX * 2], part[SX_PATH_MAX * 2 + 8];
    uint8_t hash[32];
    uint64_t bytes = 0;
    uint32_t files = 0;
    if (created) *created = 0;
    if (g->n_members == 0) return SX_ERR_NOTFOUND;
    /* Never archive our output directory into itself (the app is also visible
     * to the homebrew scanner). A growing .part file would become its own input. */
    for (size_t i = 0; i < g->n_members; i++) {
        char member[SX_PATH_MAX * 2];
        if (pjoin(member, sizeof member, g->base, g->members[i])) return SX_ERR_LIMIT;
        size_t n = strlen(member);
        if (!strncmp(backup_root, member, n) && (backup_root[n] == 0 || backup_root[n] == '/')) return SX_ERR_PATH;
    }
    if (pjoin(dir, sizeof dir, backup_root, g->title_id) || sx_mkdir_p(dir)) return SX_ERR_FS;
    int rc = sx_tree_hash_members(g->base, (const char *const *)g->members, g->n_members, NULL, NULL, hash, &bytes, &files);
    if (rc) return rc;
    if (files == 0) return SX_ERR_NOTFOUND;                        /* nothing to back up */

    if (skip_if_unchanged) {
        int match;
        char found[SX_PATH_MAX * 2];
        newest_hash_matches(dir, hash, found, sizeof found, &match);
        if (match) { if (out_path) snprintf(out_path, out_cap, "%s", found); return SX_OK; }
    }

    sx_datetime t = *now;
    for (int tries = 0;; tries++) {                                /* two backups in one second: use the next second */
        sx_backup_file_name(&t, is_auto, name);
        if (pjoin(final_path, sizeof final_path, dir, name)) return SX_ERR_LIMIT;
        struct stat st;
        if (stat(final_path, &st) != 0) break;
        if (tries >= 5) return SX_ERR_FS;
        if (++t.sec > 59) { t.sec = 0; if (++t.min > 59) { t.min = 0; if (++t.hour > 23) t.hour = 23; } }
    }
    snprintf(part, sizeof part, "%s.part", final_path);

    char meta[1024], hex[65], nm[96];
    snprintf(nm, sizeof nm, "%s", g->name);
    oneline(nm);
    sx_hex_encode(hash, 32, hex);
    char created_s[48];
    sx_backup_file_name(&t, 0, created_s);
    created_s[15] = 0;                                              /* "YYYYMMDD-HHMMSS" */
    int ml = snprintf(meta, sizeof meta, "ssad=1\nkind=%s\nid=%s\nname=%s\ncreated=%s\nauto=%d\ndevice=%s\ndepth=%d\nhash=%s\nfiles=%u\nbytes=%llu\nbase=%s\n",
                      sx_kind_name(g->kind), g->title_id, nm, created_s, is_auto ? 1 : 0, device ? device : "", sx_game_install_depth(g), hex,
                      (unsigned)files, (unsigned long long)bytes, g->base);
    if (ml < 0 || ml >= (int)sizeof meta) return SX_ERR_LIMIT;

    sx_zip_writer *w = sx_zip_create(part, &t);
    if (!w) return SX_ERR_FS;
    add_ctx ctx = { w, g->base, 0 };
    rc = sx_members_enum(g->base, (const char *const *)g->members, g->n_members, add_cb, &ctx);
    if (!rc) rc = sx_zip_add_buffer(w, SX_BACKUP_META, meta, (size_t)ml);
    if (rc) { sx_zip_abort(w); return rc; }
    if ((rc = sx_zip_close(w))) return rc;
    remove(final_path);
    if (rename(part, final_path) != 0) { remove(part); return SX_ERR_FS; }
    if (created) *created = 1;
    if (out_path) snprintf(out_path, out_cap, "%s", final_path);
    return SX_OK;
}

/* ---- list / prune ---- */

int sx_backup_list(const char *backup_root, const char *id, sx_backup **out, size_t *count)
{
    char dir[SX_PATH_MAX * 2];
    sx_backup *v = NULL;
    size_t n = 0, cap = 0;
    *out = NULL; *count = 0;
    if (pjoin(dir, sizeof dir, backup_root, id)) return SX_ERR_LIMIT;
    DIR *d = opendir(dir);
    struct dirent *e;
    if (!d) return SX_OK;                                           /* no backups yet */
    while ((e = readdir(d))) {
        sx_datetime t; int au;
        struct stat st;
        char p[SX_PATH_MAX * 2];
        if (sx_backup_parse_name(e->d_name, &t, &au) != 0) continue;
        if (pjoin(p, sizeof p, dir, e->d_name) || stat(p, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if (n == cap) {
            size_t nc = cap ? cap * 2 : 16;
            sx_backup *nv = realloc(v, nc * sizeof *nv);
            if (!nv) { free(v); closedir(d); return SX_ERR_NOMEM; }
            v = nv; cap = nc;
        }
        memset(&v[n], 0, sizeof v[n]);
        memcpy(v[n].file, e->d_name, strlen(e->d_name) + 1);       /* parse_name guarantees <= 24 chars */
        memcpy(v[n].path, p, strlen(p) + 1);
        v[n].when = t; v[n].is_auto = au; v[n].size = (uint64_t)st.st_size;
        n++;
    }
    closedir(d);
    if (n) qsort(v, n, sizeof *v, cmp_newest);
    *out = v; *count = n;
    return SX_OK;
}

int sx_backup_prune(const char *backup_root, const char *id, size_t keep)
{
    sx_backup *v;
    size_t n;
    int rc = sx_backup_list(backup_root, id, &v, &n);
    if (rc || n <= keep) { free(v); return rc; }
    size_t excess = n - keep;
    /* remove the oldest autos first, then the oldest manual ones */
    for (int pass = 0; pass < 2 && excess; pass++)
        for (size_t i = n; i-- > 0 && excess;)
            if (v[i].path[0] && v[i].is_auto == (pass == 0)) { if (remove(v[i].path) == 0) excess--; v[i].path[0] = 0; }
    free(v);
    return SX_OK;
}

/* ---- restore ---- */

typedef struct { const sx_game *g; int bad; } path_check;
static int check_game_path(const char *rel, void *u)
{
    path_check *c = u;
    const sx_game *g = c->g;
    int ok = 0;
    if (g->kind == SX_KIND_PSP) {
        const char *slash = strchr(rel, '/');
        ok = !strncmp(g->title_id, "PSP_", 4) && slash && slash - rel >= 9 && !strncmp(rel, g->title_id + 4, 9);
    } else {
        for (size_t i = 0; i < g->n_members; i++) {
            size_t n = strlen(g->members[i]);
            if (!strcmp(rel, g->members[i]) || (!strncmp(rel, g->members[i], n) && rel[n] == '/')) { ok = 1; break; }
        }
    }
    if (!ok) c->bad = 1;
    return 1;
}

int sx_backup_unpack_checked(const char *zip_path, const sx_game *g, const char *stage, sx_backup_meta *meta)
{
    sx_backup_meta m;
    int rc = sx_backup_read_meta(zip_path, &m);
    if (rc) return rc;
    if (!g || strcmp(m.id, g->title_id) || strcmp(m.kind, sx_kind_name(g->kind)) || !m.has_hash) return SX_ERR_ARCHIVE;
    int depth = sx_game_install_depth(g);
    if (m.depth != depth && !(g->kind == SX_KIND_HOMEBREW && m.depth == 1 && depth == 0)) return SX_ERR_ARCHIVE;
    m.depth = depth; /* older Homebrew ZIPs must not replace a shared ancestor */
    if (sx_remove_tree(stage)) return SX_ERR_FS;
    rc = sx_zip_extract(zip_path, stage, 1ull << 30, NULL, NULL);
    if (rc) return rc;
    char p[SX_PATH_MAX * 2];
    uint8_t hash[32];
    if (pjoin(p, sizeof p, stage, SX_BACKUP_META) || remove(p)) rc = SX_ERR_FS;
    path_check check = { g, 0 };
    if (!rc) rc = sx_tree_hash(stage, g->kind == SX_KIND_RETROARCH ? NULL : check_game_path, &check, hash, NULL, NULL);
    if (!rc && (check.bad || memcmp(hash, m.hash, 32))) rc = check.bad ? SX_ERR_PATH : SX_ERR_HASH;
    if (!rc && g->kind == SX_KIND_RETROARCH) {
        sx_game *found = NULL; size_t n = 0;
        rc = sx_library_scan_retroarch(stage, &found, &n);
        if (!rc && (n != 1 || strcmp(found[0].title_id, g->title_id))) rc = SX_ERR_PATH;
        if (!rc) rc = sx_tree_hash_members(stage, (const char *const *)found[0].members, found[0].n_members, NULL, NULL, hash, NULL, NULL);
        if (!rc && memcmp(hash, m.hash, 32)) rc = SX_ERR_PATH; /* files the scanner ignored */
        sx_library_free(found, n);
    }
    if (rc) sx_remove_tree(stage);
    else if (meta) *meta = m;
    return rc;
}

int sx_backup_restore(const char *backup_root, const char *device, const sx_datetime *now,
                      const char *zip_path, const sx_game *current, const char *default_base)
{
    sx_backup_meta m;
    char tmp[SX_PATH_MAX * 2], stage[SX_PATH_MAX * 2], undo[SX_PATH_MAX * 2], metaf[SX_PATH_MAX * 2];
    int rc = sx_backup_read_meta(zip_path, &m);
    if (rc) return rc;
    const char *base = current ? current->base : default_base;
    if (!base || !base[0]) return SX_ERR_FS;

    /* 1. never overwrite a save without a backup of it */
    if (current && current->n_members > 0) {
        int created;
        rc = sx_backup_create(backup_root, current, now, 1, device, 1, &created, NULL, 0);
        if (rc != SX_OK && rc != SX_ERR_NOTFOUND) return rc;        /* NOTFOUND: there is no save here yet */
    }
    /* 2. unpack and verify */
    if (pjoin(tmp, sizeof tmp, backup_root, ".tmp") || pjoin(stage, sizeof stage, tmp, "restore") || pjoin(undo, sizeof undo, tmp, "undo")) return SX_ERR_LIMIT;
    sx_remove_tree(stage); sx_remove_tree(undo);
    if (sx_mkdir_p(tmp)) return SX_ERR_FS;
    if (current) {
        rc = sx_backup_unpack_checked(zip_path, current, stage, &m);
        if (rc) return rc;
    } else if ((rc = sx_zip_extract(zip_path, stage, 1ull << 30, NULL, NULL))) return rc;
    if (pjoin(metaf, sizeof metaf, stage, SX_BACKUP_META) == 0) remove(metaf);
    if (m.has_hash) {
        uint8_t h[32];
        rc = sx_tree_hash(stage, NULL, NULL, h, NULL, NULL);
        if (!rc && memcmp(h, m.hash, 32) != 0) rc = SX_ERR_HASH;
        if (rc) { sx_remove_tree(stage); return rc; }
    }
    /* 3. install (rolls back by itself on failure) */
    rc = sx_commit_members(stage, base, undo, m.depth);
    if (rc == SX_OK) sx_remove_tree(undo); /* keep recovery data if any rollback step failed */
    if (rc == SX_OK) sx_remove_tree(stage);                         /* on failure the verified files stay for a retry */
    return rc;
}

/* ---- storing a received archive ---- */

int sx_backup_store_received(const char *staging, const char *backup_root, const char *id,
                             char *out_path, size_t out_cap, sx_backup_meta *meta_out)
{
    char dir[SX_PATH_MAX * 2], src[SX_PATH_MAX * 2], dst[SX_PATH_MAX * 2], dstdir[SX_PATH_MAX * 2], name[48] = "";
    sx_backup_meta m;
    int rc = SX_ERR_ARCHIVE;
    if (!sx_title_ok(id) || pjoin(dir, sizeof dir, staging, id)) { sx_remove_tree(staging); return SX_ERR_PATH; }
    DIR *d = opendir(dir);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (strlen(e->d_name) < sizeof name && sx_backup_parse_name(e->d_name, NULL, NULL) == 0) { memcpy(name, e->d_name, strlen(e->d_name) + 1); break; }
    }
    if (d) closedir(d);
    if (!name[0]) { sx_remove_tree(staging); return SX_ERR_ARCHIVE; }

    if (pjoin(src, sizeof src, dir, name) || pjoin(dstdir, sizeof dstdir, backup_root, id) || pjoin(dst, sizeof dst, dstdir, name)) {
        sx_remove_tree(staging); return SX_ERR_LIMIT;
    }
    struct stat st;
    if (stat(src, &st) != 0 || !S_ISREG(st.st_mode) || sx_mkdir_p(dstdir) != 0) { sx_remove_tree(staging); return SX_ERR_ARCHIVE; }
    remove(dst);                                                     /* the same name again: the new copy wins */
    if (rename(src, dst) != 0) { sx_remove_tree(staging); return SX_ERR_FS; }
    sx_remove_tree(staging);                                          /* everything else the peer sent is dropped */

    rc = sx_backup_read_meta(dst, &m);
    if (rc == SX_OK && strcmp(m.id, id) != 0) rc = SX_ERR_ARCHIVE;   /* an archive of some other game */
    if (rc != SX_OK) { remove(dst); return rc == SX_OK ? SX_ERR_ARCHIVE : rc; }
    if (out_path) snprintf(out_path, out_cap, "%s", dst);
    if (meta_out) *meta_out = m;
    return SX_OK;
}
