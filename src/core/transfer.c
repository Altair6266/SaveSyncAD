// SPDX-License-Identifier: GPL-3.0-or-later
#include "transfer.h"
#include "sha256.h"
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The Vita has no symlinks; its newlib may not provide lstat. */
#if defined(__vita__) || defined(SX_VITA)
#define lstat stat
#endif

/* ---------- small fs helpers ---------- */

static int join(char *out, size_t cap, const char *a, const char *b)
{
    int n = snprintf(out, cap, "%s/%s", a, b);
    return (n < 0 || (size_t)n >= cap) ? -1 : 0;
}

static int mkdir_p(const char *path)
{
    char tmp[SX_PATH_MAX * 2];
    size_t len = strlen(path);
    struct stat st;
    if (len == 0 || len >= sizeof tmp) return -1;
    memcpy(tmp, path, len + 1);
    for (size_t i = 1; i < len; i++) {
        if (tmp[i] == '/') {
            tmp[i] = 0;
            mkdir(tmp, 0777); /* parents may exist or be device roots ("ux0:data"): ignore errors */
            tmp[i] = '/';
        }
    }
    if (mkdir(tmp, 0777) != 0 && (stat(tmp, &st) != 0 || !S_ISDIR(st.st_mode))) return -1;
    return 0;
}

static int mkdir_parent(const char *file)
{
    char tmp[SX_PATH_MAX * 2];
    size_t len = strlen(file);
    if (len >= sizeof tmp) return -1;
    memcpy(tmp, file, len + 1);
    char *slash = strrchr(tmp, '/');
    if (!slash) return 0;
    *slash = 0;
    return mkdir_p(tmp);
}

int sx_remove_tree(const char *path)
{
    struct stat st;
    if (lstat(path, &st)) return errno == ENOENT ? 0 : -1;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (!d) return -1;
        struct dirent *e;
        int rc = 0;
        while ((e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char child[SX_PATH_MAX * 2];
            if (join(child, sizeof child, path, e->d_name) || sx_remove_tree(child)) rc = -1;
        }
        closedir(d);
        return rmdir(path) ? -1 : rc;
    }
    return unlink(path);
}


int sx_commit_dir(const char *staging, const char *dest)
{
    char bak[SX_PATH_MAX * 2];
    struct stat st;
    if (snprintf(bak, sizeof bak, "%s.bak", dest) >= (int)sizeof bak) return SX_ERR_FS;
    int had_old = (lstat(dest, &st) == 0);
    if (had_old) {
        if (sx_remove_tree(bak)) return SX_ERR_FS;
        if (rename(dest, bak)) return SX_ERR_FS;
    }
    if (rename(staging, dest)) {
        if (had_old) rename(bak, dest); /* roll back */
        return SX_ERR_FS;
    }
    return SX_OK;
}

const char *sx_strerror(int err)
{
    switch (err) {
    case SX_OK: return "OK";
    case SX_ERR_IO: return "Connection lost";
    case SX_ERR_PROTO: return "Protocol error";
    case SX_ERR_CRC: return "Data corrupted in transit";
    case SX_ERR_PEER: return "The other console reported an error";
    case SX_ERR_REJECTED: return "The other console declined the transfer";
    case SX_ERR_CANCEL: return "Cancelled";
    case SX_ERR_FS: return "File system error";
    case SX_ERR_HASH: return "File verification failed";
    case SX_ERR_LIMIT: return "Save is too large or has too many files";
    case SX_ERR_PATH: return "Unsafe file path received";
    case SX_ERR_NOMEM: return "Out of memory";
    case SX_ERR_BUSY: return "The other console is busy";
    case SX_ERR_NOTFOUND: return "The other console does not have this save";
    case SX_ERR_ARCHIVE: return "The backup archive is damaged or not supported";
    default: return "Unknown error";
    }
}

/* ---------- file list ---------- */

typedef struct { char *rel; uint64_t size; } entry;
typedef struct { entry *v; size_t n, cap; } list;

static void list_free(list *l)
{
    for (size_t i = 0; i < l->n; i++) free(l->v[i].rel);
    free(l->v);
    memset(l, 0, sizeof *l);
}

static int list_add(list *l, const char *rel, uint64_t size)
{
    if (l->n >= SX_MAX_FILES) return SX_ERR_LIMIT;
    if (l->n == l->cap) {
        size_t nc = l->cap ? l->cap * 2 : 64;
        entry *nv = realloc(l->v, nc * sizeof *nv);
        if (!nv) return SX_ERR_NOMEM;
        l->v = nv; l->cap = nc;
    }
    char *dup = strdup(rel);
    if (!dup) return SX_ERR_NOMEM;
    l->v[l->n].rel = dup;
    l->v[l->n].size = size;
    l->n++;
    return SX_OK;
}

static int cmp_entry(const void *a, const void *b)
{
    return strcmp(((const entry *)a)->rel, ((const entry *)b)->rel);
}

static int walk(const char *root, const char *rel, list *l, int depth)
{
    char full[SX_PATH_MAX * 2];
    if (depth > SX_MAX_DEPTH) return SX_ERR_LIMIT;
    if (rel[0]) { if (join(full, sizeof full, root, rel)) return SX_ERR_LIMIT; }
    else if (snprintf(full, sizeof full, "%s", root) >= (int)sizeof full) return SX_ERR_LIMIT;

    DIR *d = opendir(full);
    if (!d) return SX_ERR_FS;
    struct dirent *e;
    int rc = SX_OK;
    while (rc == SX_OK && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char crel[SX_PATH_MAX], cfull[SX_PATH_MAX * 2];
        if (rel[0]) { if (join(crel, sizeof crel, rel, e->d_name)) { rc = SX_ERR_LIMIT; break; } }
        else if (snprintf(crel, sizeof crel, "%s", e->d_name) >= (int)sizeof crel) { rc = SX_ERR_LIMIT; break; }
        if (join(cfull, sizeof cfull, root, crel)) { rc = SX_ERR_LIMIT; break; }
        struct stat st;
        if (lstat(cfull, &st)) { rc = SX_ERR_FS; break; }
        if (S_ISDIR(st.st_mode)) rc = walk(root, crel, l, depth + 1);
        else if (S_ISREG(st.st_mode)) rc = list_add(l, crel, (uint64_t)st.st_size);
        /* symlinks and special files are skipped on purpose */
    }
    closedir(d);
    return rc;
}

static int hash_file(const char *path, uint8_t out[32]);

/* ---------- copy / move / commit of member sets ---------- */

static int copy_file(const char *src, const char *dst)
{
    FILE *in = fopen(src, "rb");
    if (!in) return -1;
    FILE *out = fopen(dst, "wb");
    uint8_t *buf = malloc(SX_CHUNK);
    int ok = out && buf;
    size_t n;
    while (ok && (n = fread(buf, 1, SX_CHUNK, in)) > 0) ok = fwrite(buf, 1, n, out) == n;
    if (ferror(in)) ok = 0;
    free(buf);
    fclose(in);
    if (out && fclose(out) != 0) ok = 0;
    return ok ? 0 : -1;
}

static int copy_tree(const char *src, const char *dst, int depth)
{
    struct stat st;
    if (depth > SX_MAX_DEPTH + 2 || lstat(src, &st)) return -1;
    if (S_ISREG(st.st_mode)) return copy_file(src, dst);
    if (!S_ISDIR(st.st_mode)) return 0;
    if (mkdir(dst, 0777) && errno != EEXIST) return -1;
    DIR *d = opendir(src);
    if (!d) return -1;
    struct dirent *e;
    int rc = 0;
    while (!rc && (e = readdir(d))) {
        char a[SX_PATH_MAX * 2], b[SX_PATH_MAX * 2];
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (join(a, sizeof a, src, e->d_name) || join(b, sizeof b, dst, e->d_name)) { rc = -1; break; }
        rc = copy_tree(a, b, depth + 1);
    }
    closedir(d);
    return rc;
}

/* rename(), falling back to copy + delete (different devices, e.g. grw0: -> ux0:). */
static int move_path(const char *src, const char *dst)
{
    if (rename(src, dst) == 0) return 0;
    if (copy_tree(src, dst, 0) != 0) { sx_remove_tree(dst); return -1; }
    return sx_remove_tree(src) == 0 ? 0 : -1;
}

static int collect_unit(const char *root, const char *rel, int level, int depth, list *out)
{
    char dir[SX_PATH_MAX * 2];
    if (level > SX_MAX_DEPTH) return SX_ERR_LIMIT;
    if (rel[0]) { if (join(dir, sizeof dir, root, rel)) return SX_ERR_LIMIT; }
    else if (snprintf(dir, sizeof dir, "%s", root) >= (int)sizeof dir) return SX_ERR_LIMIT;
    DIR *d = opendir(dir);
    struct dirent *e;
    int rc = SX_OK;
    if (!d) return SX_ERR_FS;
    while (rc == SX_OK && (e = readdir(d))) {
        char crel[SX_PATH_MAX], cfull[SX_PATH_MAX * 2];
        struct stat st;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (rel[0]) { if (join(crel, sizeof crel, rel, e->d_name)) { rc = SX_ERR_LIMIT; break; } }
        else if (snprintf(crel, sizeof crel, "%s", e->d_name) >= (int)sizeof crel) { rc = SX_ERR_LIMIT; break; }
        if (join(cfull, sizeof cfull, root, crel) || lstat(cfull, &st)) { rc = SX_ERR_FS; break; }
        int is_dir = S_ISDIR(st.st_mode), is_reg = S_ISREG(st.st_mode);
        if (!is_dir && !is_reg) continue;
        if (depth >= 1 && level + 1 == depth) rc = list_add(out, crel, 0);          /* a member at this level */
        else if (is_dir) rc = collect_unit(root, crel, level + 1, depth, out);      /* look deeper */
        else rc = list_add(out, crel, 0);                                           /* a file above the level */
    }
    closedir(d);
    return rc;
}

int sx_commit_members(const char *staging, const char *base, const char *backup_dir, int depth)
{
    list members = {0};
    int rc = collect_unit(staging, "", 0, depth, &members);
    size_t done = 0;
    unsigned char *had_old = NULL;
    if (rc) { list_free(&members); return rc; }
    qsort(members.v, members.n, sizeof *members.v, cmp_entry);
    had_old = calloc(members.n ? members.n : 1, 1);
    if (!had_old) { list_free(&members); return SX_ERR_NOMEM; }

    for (size_t i = 0; i < members.n; i++) {
        char src[SX_PATH_MAX * 2], dst[SX_PATH_MAX * 2], bak[SX_PATH_MAX * 2];
        struct stat st;
        if (join(src, sizeof src, staging, members.v[i].rel) || join(dst, sizeof dst, base, members.v[i].rel) ||
            join(bak, sizeof bak, backup_dir, members.v[i].rel)) { rc = SX_ERR_LIMIT; break; }
        if (mkdir_parent(dst)) { rc = SX_ERR_FS; break; }
        had_old[i] = lstat(dst, &st) == 0;
        if (had_old[i]) {
            if (mkdir_parent(bak) || sx_remove_tree(bak) || move_path(dst, bak)) { rc = SX_ERR_FS; break; }
        }
        if (move_path(src, dst) != 0) {
            if (had_old[i]) move_path(bak, dst);        /* put this one back; earlier ones are rolled back below */
            rc = SX_ERR_FS;
            break;
        }
        done = i + 1;
    }
    if (rc != SX_OK) {                                   /* roll back every member installed so far */
        for (size_t i = done; i-- > 0;) {
            char src[SX_PATH_MAX * 2], dst[SX_PATH_MAX * 2], bak[SX_PATH_MAX * 2];
            if (join(src, sizeof src, staging, members.v[i].rel) || join(dst, sizeof dst, base, members.v[i].rel) ||
                join(bak, sizeof bak, backup_dir, members.v[i].rel)) continue;
            /* the received data goes back to staging, so a retry does not need a new transfer */
            if (move_path(dst, src) != 0) sx_remove_tree(dst);
            if (had_old[i]) move_path(bak, dst);
        }
    } else {
        sx_remove_tree(staging);
    }
    free(had_old);
    list_free(&members);
    return rc;
}



/* ---------- tree hash ---------- */

static int hash_list(const char *base, list *l, sx_keep_fn keep, void *user, uint8_t out[32],
                     uint64_t *total_bytes, uint32_t *file_count)
{
    int rc = SX_OK;
    qsort(l->v, l->n, sizeof *l->v, cmp_entry);
    sx_sha256 h;
    sx_sha256_init(&h);
    uint64_t total = 0;
    uint32_t count = 0;
    for (size_t i = 0; i < l->n; i++) {
        if (keep && !keep(l->v[i].rel, user)) continue;
        char full[SX_PATH_MAX * 2];
        uint8_t fh[32], sz[8];
        if (join(full, sizeof full, base, l->v[i].rel)) { rc = SX_ERR_LIMIT; break; }
        if ((rc = hash_file(full, fh))) break;
        sx_put64(sz, l->v[i].size);
        sx_sha256_update(&h, l->v[i].rel, strlen(l->v[i].rel) + 1); /* include the NUL: no ambiguity */
        sx_sha256_update(&h, sz, 8);
        sx_sha256_update(&h, fh, 32);
        total += l->v[i].size;
        count++;
    }
    if (rc) return rc;
    sx_sha256_final(&h, out);
    if (total_bytes) *total_bytes = total;
    if (file_count) *file_count = count;
    return SX_OK;
}

int sx_tree_hash(const char *dir, sx_keep_fn keep, void *user, uint8_t out[32],
                 uint64_t *total_bytes, uint32_t *file_count)
{
    list l = {0};
    int rc = walk(dir, "", &l, 0);
    if (!rc) rc = hash_list(dir, &l, keep, user, out, total_bytes, file_count);
    list_free(&l);
    return rc;
}

/* Collect the files of a member set: a folder member contributes every file below it. */
static int collect_members(const char *base, const char *const *members, size_t n, list *l)
{
    for (size_t i = 0; i < n; i++) {
        char full[SX_PATH_MAX * 2];
        struct stat st;
        if (!sx_path_ok(members[i], strlen(members[i]))) return SX_ERR_PATH;
        if (join(full, sizeof full, base, members[i])) return SX_ERR_LIMIT;
        if (lstat(full, &st)) return SX_ERR_FS;
        int rc;
        if (S_ISDIR(st.st_mode)) rc = walk(base, members[i], l, 1);
        else if (S_ISREG(st.st_mode)) rc = list_add(l, members[i], (uint64_t)st.st_size);
        else rc = SX_OK;                              /* special files are skipped */
        if (rc) return rc;
    }
    return SX_OK;
}

int sx_members_enum(const char *base, const char *const *members, size_t n,
                    int (*cb)(const char *rel, uint64_t size, void *user), void *user)
{
    list l = {0};
    int rc = collect_members(base, members, n, &l);
    if (!rc) {
        qsort(l.v, l.n, sizeof *l.v, cmp_entry);
        for (size_t i = 0; i < l.n && !rc; i++) rc = cb(l.v[i].rel, l.v[i].size, user);
    }
    list_free(&l);
    return rc;
}

int sx_tree_hash_members(const char *base, const char *const *members, size_t n, sx_keep_fn keep, void *user,
                         uint8_t out[32], uint64_t *total_bytes, uint32_t *file_count)
{
    list l = {0};
    int rc = collect_members(base, members, n, &l);
    if (!rc) rc = hash_list(base, &l, keep, user, out, total_bytes, file_count);
    list_free(&l);
    return rc;
}

/* ---------- sender ---------- */

static int hash_file(const char *path, uint8_t out[32])
{
    FILE *f = fopen(path, "rb");
    if (!f) return SX_ERR_FS;
    sx_sha256 c;
    sx_sha256_init(&c);
    uint8_t *buf = malloc(SX_CHUNK);
    if (!buf) { fclose(f); return SX_ERR_NOMEM; }
    size_t n;
    while ((n = fread(buf, 1, SX_CHUNK, f)) > 0) sx_sha256_update(&c, buf, n);
    int bad = ferror(f);
    free(buf);
    fclose(f);
    if (bad) return SX_ERR_FS;
    sx_sha256_final(&c, out);
    return SX_OK;
}

/* Wait for a frame of `want`; translate peer ERROR frames. */
static int expect(sx_transport *t, uint8_t want, uint8_t *buf, uint32_t *len)
{
    uint8_t type;
    int rc = sx_read_frame(t, &type, buf, len);
    if (rc) return rc;
    if (type == SX_T_ERROR) return SX_ERR_PEER;
    return type == want ? SX_OK : SX_ERR_PROTO;
}

static void send_error(sx_transport *t, int code)
{
    uint8_t p[4];
    sx_put32(p, (uint32_t)code);
    sx_write_frame(t, SX_T_ERROR, p, sizeof p); /* best effort */
}

#define CANCELLED() (cancel && *cancel)

struct sx_plan { list l; uint64_t total; };

sx_plan *sx_plan_new(const char *dir, int *err)
{
    sx_plan *p = calloc(1, sizeof *p);
    int rc;
    if (!p) { if (err) *err = SX_ERR_NOMEM; return NULL; }
    if ((rc = walk(dir, "", &p->l, 0))) { list_free(&p->l); free(p); if (err) *err = rc; return NULL; }
    qsort(p->l.v, p->l.n, sizeof *p->l.v, cmp_entry);
    for (size_t i = 0; i < p->l.n; i++) p->total += p->l.v[i].size;
    if (err) *err = SX_OK;
    return p;
}

sx_plan *sx_plan_new_members(const char *base, const char *const *members, size_t n, int *err)
{
    sx_plan *p = calloc(1, sizeof *p);
    int rc;
    if (!p) { if (err) *err = SX_ERR_NOMEM; return NULL; }
    if ((rc = collect_members(base, members, n, &p->l))) { list_free(&p->l); free(p); if (err) *err = rc; return NULL; }
    qsort(p->l.v, p->l.n, sizeof *p->l.v, cmp_entry);
    for (size_t i = 0; i < p->l.n; i++) p->total += p->l.v[i].size;
    if (err) *err = SX_OK;
    return p;
}

void sx_plan_free(sx_plan *p) { if (p) { list_free(&p->l); free(p); } }

void sx_plan_totals(const sx_plan *p, uint64_t *bytes, uint32_t *files)
{
    if (bytes) *bytes = p->total;
    if (files) *files = (uint32_t)p->l.n;
}

int sx_plan_send_offer(sx_transport *t, const sx_plan *p, const char *title_id)
{
    size_t tl = strlen(title_id);
    uint8_t offer[SX_TITLE_LEN + 4 + 8] = {0};
    if (tl == 0 || tl >= SX_TITLE_LEN) return SX_ERR_PROTO;
    memcpy(offer, title_id, tl);
    sx_put32(offer + SX_TITLE_LEN, (uint32_t)p->l.n);
    sx_put64(offer + SX_TITLE_LEN + 4, p->total);
    return sx_write_frame(t, SX_T_OFFER, offer, sizeof offer);
}

int sx_plan_stream(sx_transport *t, const char *dir, const sx_plan *plan, sx_progress_cb on_progress,
                   void *user, volatile int *cancel)
{
    const list *l = &plan->l;
    uint8_t *buf = malloc(SX_MAX_PAYLOAD);
    int rc = SX_OK;
    uint32_t len;
    if (!buf) return SX_ERR_NOMEM;

    sx_progress pr = { 0, plan->total, 0, (uint32_t)l->n, NULL };
    for (size_t i = 0; i < l->n; i++) {
        char full[SX_PATH_MAX * 2];
        uint8_t sha[32];
        if (CANCELLED()) { rc = SX_ERR_CANCEL; goto out; }
        if (join(full, sizeof full, dir, l->v[i].rel)) { rc = SX_ERR_LIMIT; goto out; }
        if ((rc = hash_file(full, sha))) goto out;

        size_t plen = strlen(l->v[i].rel);
        uint8_t *hdr = malloc(2 + plen + 8 + 32);
        if (!hdr) { rc = SX_ERR_NOMEM; goto out; }
        sx_put16(hdr, (uint16_t)plen);
        memcpy(hdr + 2, l->v[i].rel, plen);
        sx_put64(hdr + 2 + plen, l->v[i].size);
        memcpy(hdr + 2 + plen + 8, sha, 32);
        rc = sx_write_frame(t, SX_T_FILE, hdr, (uint32_t)(2 + plen + 8 + 32));
        free(hdr);
        if (rc) goto out;

        FILE *f = fopen(full, "rb");
        if (!f) { rc = SX_ERR_FS; goto out; }
        uint64_t sent = 0;
        pr.file_index = (uint32_t)i;
        pr.file = l->v[i].rel;
        size_t n;
        while ((n = fread(buf, 1, SX_CHUNK, f)) > 0) {
            if (CANCELLED()) { fclose(f); rc = SX_ERR_CANCEL; goto out; }
            if ((rc = sx_write_frame(t, SX_T_DATA, buf, (uint32_t)n))) { fclose(f); goto out; }
            sent += n;
            pr.done += n;
            if (on_progress) on_progress(&pr, user);
        }
        int bad = ferror(f);
        fclose(f);
        /* file changed under us between hashing and sending */
        if (bad || sent != l->v[i].size) { rc = SX_ERR_FS; goto out; }
        if ((rc = sx_write_frame(t, SX_T_FILE_END, NULL, 0))) goto out;
    }
    if ((rc = sx_write_frame(t, SX_T_DONE, NULL, 0))) goto out;
    if ((rc = expect(t, SX_T_RESULT, buf, &len))) goto out;
    rc = (len == 1 && buf[0]) ? SX_OK : SX_ERR_PEER;
out:
    if (rc == SX_ERR_CANCEL || rc == SX_ERR_FS || rc == SX_ERR_LIMIT) send_error(t, rc);
    free(buf);
    return rc;
}

static int send_with_plan(sx_transport *t, const char *dir, sx_plan *plan, const char *title_id,
                          sx_progress_cb on_progress, void *user, volatile int *cancel)
{
    int rc;
    uint32_t len;
    uint8_t hello[2];
    uint8_t *big = malloc(SX_MAX_PAYLOAD);
    if (!big) return SX_ERR_NOMEM;
    sx_put16(hello, SX_VERSION);
    if ((rc = sx_write_frame(t, SX_T_HELLO, hello, 2))) goto out;
    rc = expect(t, SX_T_HELLO, big, &len);
    if (!rc && (len != 2 || sx_get16(big) != SX_VERSION)) rc = SX_ERR_PROTO;
    if (rc) goto out;
    if ((rc = sx_plan_send_offer(t, plan, title_id))) goto out;
    if ((rc = expect(t, SX_T_ACCEPT, big, &len))) goto out;
    if (len != 1) { rc = SX_ERR_PROTO; goto out; }
    if (!big[0]) { rc = SX_ERR_REJECTED; goto out; }
    free(big);
    big = NULL;
    return sx_plan_stream(t, dir, plan, on_progress, user, cancel);
out:
    free(big);
    return rc;
}

int sx_send_dir(sx_transport *t, const char *dir, const char *title_id,
                sx_progress_cb on_progress, void *user, volatile int *cancel)
{
    int rc;
    sx_plan *plan = sx_plan_new(dir, &rc);
    if (!plan) { send_error(t, rc); return rc; }
    rc = send_with_plan(t, dir, plan, title_id, on_progress, user, cancel);
    sx_plan_free(plan);
    return rc;
}

int sx_send_members(sx_transport *t, const char *base, const char *const *members, size_t n,
                    const char *title_id, sx_progress_cb on_progress, void *user, volatile int *cancel)
{
    int rc;
    sx_plan *plan = sx_plan_new_members(base, members, n, &rc);
    if (!plan) { send_error(t, rc); return rc; }
    rc = send_with_plan(t, base, plan, title_id, on_progress, user, cancel);
    sx_plan_free(plan);
    return rc;
}

/* ---------- receiver ---------- */

int sx_title_ok(const char title[SX_TITLE_LEN])
{
    /* works for any NUL-terminated string, not only for a full 16-byte buffer: never reads past the NUL
     * or past SX_TITLE_LEN bytes */
    size_t n = strnlen(title, SX_TITLE_LEN);
    if (n == 0 || n >= SX_TITLE_LEN) return 0;
    for (size_t i = 0; i < n; i++) {
        char c = title[i];
        int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return 0;
    }
    return 1;
}

int sx_offer_parse(const uint8_t *p, uint32_t len, uint64_t max_total, sx_offer *o)
{
    if (len != SX_TITLE_LEN + 4 + 8) return SX_ERR_PROTO;
    memcpy(o->title_id, p, SX_TITLE_LEN);
    if (!sx_title_ok(o->title_id)) return SX_ERR_PROTO;
    o->file_count = sx_get32(p + SX_TITLE_LEN);
    o->total_bytes = sx_get64(p + SX_TITLE_LEN + 4);
    if (o->file_count > SX_MAX_FILES || o->total_bytes > max_total) return SX_ERR_LIMIT;
    return SX_OK;
}

static int stream_impl(sx_transport *t, const char *staging, const sx_offer *offer,
                       sx_progress_cb on_progress, void *user, volatile int *cancel, uint8_t *buf)
{
    uint32_t len;
    uint8_t type;
    int rc;
    struct stat st;
    if (lstat(staging, &st) == 0) return SX_ERR_FS; /* refuse to reuse; NOT removed by the caller */
    if (mkdir_p(staging)) return SX_ERR_FS;

    sx_progress pr = { 0, offer->total_bytes, 0, offer->file_count, NULL };
    uint64_t received_total = 0;
    uint8_t *data = malloc(SX_MAX_PAYLOAD);
    if (!data) { rc = SX_ERR_NOMEM; goto fail; }

    for (uint32_t i = 0; i < offer->file_count; i++) {
        if (CANCELLED()) { rc = SX_ERR_CANCEL; goto fail; }
        if ((rc = expect(t, SX_T_FILE, buf, &len))) goto fail;
        if (len < 2) { rc = SX_ERR_PROTO; goto fail; }
        uint16_t plen = sx_get16(buf);
        if ((uint32_t)plen + 2 + 8 + 32 != len) { rc = SX_ERR_PROTO; goto fail; }
        char rel[SX_PATH_MAX];
        if (plen >= sizeof rel) { rc = SX_ERR_PATH; goto fail; }
        memcpy(rel, buf + 2, plen);
        rel[plen] = 0;
        if (!sx_path_ok(rel, plen)) { rc = SX_ERR_PATH; goto fail; }
        uint64_t fsize = sx_get64(buf + 2 + plen);
        uint8_t want[32];
        memcpy(want, buf + 2 + plen + 8, 32);
        if (fsize > offer->total_bytes - received_total) { rc = SX_ERR_LIMIT; goto fail; }

        char out[SX_PATH_MAX * 2];
        if (join(out, sizeof out, staging, rel)) { rc = SX_ERR_PATH; goto fail; }
        if (mkdir_parent(out)) { rc = SX_ERR_FS; goto fail; }
        FILE *f = fopen(out, "wb");
        if (!f) { rc = SX_ERR_FS; goto fail; }

        sx_sha256 h;
        sx_sha256_init(&h);
        uint64_t got = 0;
        pr.file_index = i;
        pr.file = rel;
        for (;;) {
            if (CANCELLED()) { fclose(f); rc = SX_ERR_CANCEL; goto fail; }
            rc = sx_read_frame(t, &type, data, &len);
            if (rc) { fclose(f); goto fail; }
            if (type == SX_T_FILE_END) break;
            if (type == SX_T_ERROR) { fclose(f); rc = SX_ERR_PEER; goto fail; }
            if (type != SX_T_DATA || len > fsize - got) { fclose(f); rc = SX_ERR_PROTO; goto fail; }
            if (len && fwrite(data, 1, len, f) != len) { fclose(f); rc = SX_ERR_FS; goto fail; }
            sx_sha256_update(&h, data, len);
            got += len;
            pr.done += len;
            if (on_progress) on_progress(&pr, user);
        }
        if (fclose(f)) { rc = SX_ERR_FS; goto fail; }
        uint8_t have[32];
        sx_sha256_final(&h, have);
        if (got != fsize || memcmp(have, want, 32)) { rc = SX_ERR_HASH; goto fail; }
        received_total += got;
    }
    if ((rc = expect(t, SX_T_DONE, buf, &len))) goto fail;
    {
        uint8_t yes = 1;
        free(data);
        data = NULL;
        rc = sx_write_frame(t, SX_T_RESULT, &yes, 1);
        if (rc) { sx_remove_tree(staging); }
        return rc;
    }
fail:
    free(data);
    sx_remove_tree(staging);
    return rc;
}

int sx_recv_stream(sx_transport *t, const char *staging, const sx_offer *offer,
                   sx_progress_cb on_progress, void *user, volatile int *cancel)
{
    uint8_t *buf = malloc(SX_MAX_PAYLOAD);
    if (!buf) return SX_ERR_NOMEM;
    int rc = stream_impl(t, staging, offer, on_progress, user, cancel, buf);
    free(buf);
    if (rc != SX_OK && rc != SX_ERR_IO && rc != SX_ERR_PEER && rc != SX_ERR_REJECTED) send_error(t, rc);
    return rc;
}

int sx_recv_dir(sx_transport *t, const char *staging, uint64_t max_total,
                sx_offer_cb on_offer, sx_progress_cb on_progress, void *user,
                volatile int *cancel, sx_offer *offer_out)
{
    uint8_t *buf = malloc(SX_MAX_PAYLOAD);
    uint32_t len;
    sx_offer offer;
    int rc;
    if (!buf) return SX_ERR_NOMEM;

    if ((rc = expect(t, SX_T_HELLO, buf, &len))) goto out;
    if (len != 2 || sx_get16(buf) != SX_VERSION) { rc = SX_ERR_PROTO; goto out; }
    {
        uint8_t hello[2];
        sx_put16(hello, SX_VERSION);
        if ((rc = sx_write_frame(t, SX_T_HELLO, hello, 2))) goto out;
    }
    if ((rc = expect(t, SX_T_OFFER, buf, &len))) goto out;
    if ((rc = sx_offer_parse(buf, len, max_total, &offer))) goto out;
    if (offer_out) *offer_out = offer;
    {
        uint8_t yes = (!on_offer || on_offer(&offer, user)) ? 1 : 0;
        if ((rc = sx_write_frame(t, SX_T_ACCEPT, &yes, 1))) goto out;
        if (!yes) { rc = SX_ERR_REJECTED; goto out; }
    }
    free(buf);
    return sx_recv_stream(t, staging, &offer, on_progress, user, cancel);
out:
    free(buf);
    if (rc != SX_ERR_IO && rc != SX_ERR_PEER && rc != SX_ERR_REJECTED) send_error(t, rc);
    return rc;
}

int sx_mkdir_p(const char *path) { return mkdir_p(path); }
int sx_mkdir_parent(const char *file) { return mkdir_parent(file); }
