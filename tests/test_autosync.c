// SPDX-License-Identifier: GPL-3.0-or-later
/* Real backup/restore, hash, JSON, Dropbox client and autosync core against an
 * in-memory HTTP transport. No Dropbox credentials or shell commands needed. */
#include "../src/core/autosync.h"
#include "../src/core/transfer.h"
#include "../src/core/jsonlite.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)
typedef struct { char path[200]; unsigned char *data; size_t len; unsigned rev; } blob;
static struct { blob v[48]; size_t n; unsigned rev; int fail_upload, race, abort_upload, downloads, head_reads; } S;
static blob *find(const char *p) { for (size_t i = 0; i < S.n; i++) if (!strcmp(p, S.v[i].path)) return &S.v[i]; return NULL; }
static void put(const char *p, const void *data, size_t len)
{
    blob *b = find(p);
    if (!b) { b = &S.v[S.n++]; memset(b, 0, sizeof *b); snprintf(b->path, sizeof b->path, "%s", p); }
    free(b->data); b->data = malloc(len + 1); memcpy(b->data, data, len); b->data[len] = 0; b->len = len; b->rev = ++S.rev;
}
static void drop(const char *p)
{
    blob *b = find(p); CHECK(b != NULL);
    if (b) { free(b->data); *b = S.v[--S.n]; }
}
static void reply(vc_resp *r, int status, const char *s) { r->status = status; r->len = strlen(s); r->body = malloc(r->len + 1); memcpy(r->body, s, r->len + 1); }
static const char *header(const vc_req *q, const char *key)
{
    for (size_t i = 0; q->headers && q->headers[i]; i += 2) if (!strcmp(q->headers[i], key)) return q->headers[i + 1];
    return "";
}
static int fake_tx(const vc_req *q, vc_resp *r, void *u)
{
    (void)u; memset(r, 0, sizeof *r);
    if (strstr(q->url, "oauth2/token")) { reply(r, 200, "{\"access_token\":\"test-token-123456789\",\"expires_in\":14400}"); return 0; }
    if (strstr(q->url, "get_current_account")) { reply(r, 200, "{\"display_name\":\"Test\"}"); return 0; }
    char path[200] = "";
    const char *arg = header(q, "Dropbox-API-Arg");
    sx_json_get_string(arg, strlen(arg), "path", path, sizeof path);
    if (strstr(q->url, "list_folder")) {
        char out[4096] = "{\"entries\":["; size_t pos = strlen(out); int n = 0;
        for (size_t i = 0; i < S.n; i++) {
            if (!strstr(S.v[i].path, ".zip")) continue;
            const char *name = strrchr(S.v[i].path, '/');
            pos += (size_t)snprintf(out + pos, sizeof out - pos, "%s{\".tag\":\"file\",\"name\":\"%s\",\"size\":%u}", n++ ? "," : "", name + 1, (unsigned)S.v[i].len);
        }
        snprintf(out + pos, sizeof out - pos, "],\"has_more\":false}"); reply(r, 200, out); return 0;
    }
    blob *b = find(path);
    if (strstr(q->url, "files/download")) {
        if (q->download_path) {
            S.downloads++;
            if (q->progress && q->progress(0, b ? b->len : 0, q->user)) { r->err = VC_ERR_ABORTED; return r->err; }
            FILE *f = fopen(q->download_path, "wb");
            if (!f) { r->err = 23; return 23; }
            if (b) fwrite(b->data, 1, b->len, f); else fputs("{\"error_summary\":\"path/not_found/\"}", f);
            fclose(f); r->status = b ? 200 : 409;
        } else {
            S.head_reads++;
            if (!b) reply(r, 409, "{\"error_summary\":\"path/not_found/\"}");
            else { reply(r, 200, (const char *)b->data); snprintf(r->api_result, sizeof r->api_result, "{\"rev\":\"r%u\"}", b->rev); }
        }
        return 0;
    }
    if (strstr(q->url, "files/upload")) {
        int is_head = strstr(path, "latest.json") != NULL;
        if (S.fail_upload) { r->err = 7; return 7; }
        if (!is_head && S.abort_upload) { S.abort_upload = 0; r->err = VC_ERR_ABORTED; return r->err; }
        if (q->progress && q->progress(0, 1, q->user)) { r->err = VC_ERR_ABORTED; return r->err; }
        if (is_head && S.race && b) { S.race = 0; b->rev = ++S.rev; }
        char update[128] = "", current[128];
        sx_json_get_string(arg, strlen(arg), "update", update, sizeof update);
        snprintf(current, sizeof current, "r%u", b ? b->rev : 0);
        if ((update[0] && (!b || strcmp(update, current))) || (!update[0] && b)) {
            reply(r, 409, "{\"error_summary\":\"path/conflict/file/\"}"); return 0;
        }
        if (q->upload_path) {
            FILE *f = fopen(q->upload_path, "rb"); if (!f) { r->err = 26; return 26; }
            fseek(f, 0, SEEK_END); long n = ftell(f); rewind(f);
            unsigned char *data = malloc((size_t)n); CHECK(fread(data, 1, (size_t)n, f) == (size_t)n); fclose(f);
            put(path, data, (size_t)n); free(data);
        } else put(path, q->body, q->body_len);
        reply(r, 200, "{\"name\":\"stored\"}"); return 0;
    }
    reply(r, 500, "{}"); return 0;
}
static const char *T = "build/autosync-fixture";
static void write_file(const char *p, const char *s)
{
    CHECK(sx_mkdir_parent(p) == 0); FILE *f = fopen(p, "wb"); CHECK(f != NULL);
    if (f) { CHECK(fwrite(s, 1, strlen(s), f) == strlen(s)); fclose(f); }
}
static int content_is(const char *p, const char *s)
{
    char b[200] = {0}; FILE *f = fopen(p, "rb"); if (!f) return 0; fread(b, 1, sizeof b - 1, f); fclose(f); return !strcmp(b, s);
}
static sx_game game(const char *console)
{
    sx_game g = {0}; static char *members[] = { "PCSB00079" };
    g.kind = SX_KIND_VITA; snprintf(g.title_id, sizeof g.title_id, "PCSB00079"); snprintf(g.name, sizeof g.name, "Test Game");
    snprintf(g.base, sizeof g.base, "%s/%s/saves", T, console); g.members = members; g.n_members = 1; return g;
}
static sx_auto_ctx context(const char *console, db_client *db)
{
    sx_auto_ctx c = {0}; c.db = db; c.state = sx_kv_new(); c.device = console;
    c.now = (sx_datetime){ 2026, 12, 2, 12, 0, 0 };
    /* Paths are owned by this fixture for its entire lifetime. */
    char p[300]; snprintf(p, sizeof p, "%s/%s/backups", T, console); c.backup_root = strdup(p);
    snprintf(p, sizeof p, "%s/%s/sync.ini", T, console); c.state_path = strdup(p); return c;
}
static sx_auto_result run(sx_auto_ctx *c, const sx_game *g) { c->now.sec++; return sx_autosync_game(c, g); }
static int cancel_progress(uint64_t d, uint64_t t, void *u) { (void)d; (void)t; *(volatile int *)u = 1; return 1; }
int main(void)
{
    CHECK(sx_remove_tree(T) == 0); CHECK(sx_mkdir_p(T) == 0);
    char ini[300], pa[300], pb[300];
    snprintf(ini, sizeof ini, "%s/dropbox.ini", T);
    write_file(ini, "app_key=utg52ylj48j3176\nrefresh_token=abcdefghijklmnop\n");
    db_client *db = db_new(fake_tx, NULL); CHECK(db_load_config(db, ini) == 0); CHECK(db_connect(db) == DB_OK);
    sx_game a = game("A"), b = game("B");
    snprintf(pa, sizeof pa, "%s/PCSB00079/data.bin", a.base); snprintf(pb, sizeof pb, "%s/PCSB00079/data.bin", b.base);
    write_file(pa, "v1"); write_file(pb, "unrelated");
    sx_auto_ctx ca = context("A", db), cb = context("B", db);
    CHECK(run(&ca, &a) == SX_AUTO_PUSHED);
    int downloads = S.downloads;
    CHECK(run(&ca, &a) == SX_AUTO_SYNCED); CHECK(S.downloads == downloads); /* no ZIP download when already synced */
    CHECK(run(&cb, &b) == SX_AUTO_CONFLICT); CHECK(content_is(pb, "unrelated"));
    write_file(pb, "v1"); CHECK(run(&cb, &b) == SX_AUTO_SYNCED);
    write_file(pa, "v2"); CHECK(run(&ca, &a) == SX_AUTO_PUSHED);
    CHECK(run(&cb, &b) == SX_AUTO_PULLED); CHECK(content_is(pb, "v2"));
    sx_backup *backups = NULL; size_t nb = 0;
    CHECK(sx_backup_list(cb.backup_root, b.title_id, &backups, &nb) == SX_OK && nb > 0); free(backups);
    write_file(pa, "v3-A"); write_file(pb, "v3-B");
    CHECK(run(&ca, &a) == SX_AUTO_PUSHED); CHECK(run(&cb, &b) == SX_AUTO_CONFLICT); CHECK(content_is(pb, "v3-B"));
    write_file(pa, "v4");
    sx_ver before, after; sx_base_get(ca.state, "dropbox", a.title_id, &before);
    S.fail_upload = 1; CHECK(run(&ca, &a) == SX_AUTO_FAILED); S.fail_upload = 0;
    sx_base_get(ca.state, "dropbox", a.title_id, &after); CHECK(!memcmp(before.hash, after.hash, 32));
    CHECK(db_connect(db) == DB_OK);
    S.race = 1; CHECK(run(&ca, &a) == SX_AUTO_CONFLICT);
    sx_base_get(ca.state, "dropbox", a.title_id, &after); CHECK(!memcmp(before.hash, after.hash, 32));
    CHECK(run(&ca, &a) == SX_AUTO_PUSHED); /* already uploaded same-hash archive is verified and reused */
    /* A failed durable base write must not advance the in-memory base either. */
    sx_base_get(ca.state, "dropbox", a.title_id, &before);
    const char *saved_state_path = ca.state_path;
    ca.state_path = "build/autosync-fixture/missing/parent/sync.ini";
    write_file(pa, "v5"); CHECK(run(&ca, &a) == SX_AUTO_FAILED);
    sx_base_get(ca.state, "dropbox", a.title_id, &after); CHECK(!memcmp(before.hash, after.hash, 32));
    ca.state_path = saved_state_path;
    CHECK(run(&ca, &a) == SX_AUTO_SYNCED); /* pointer committed before the disk error; recover without uploading */
    volatile int stop = 1; ca.cancel = &stop; CHECK(run(&ca, &a) == SX_AUTO_CANCELLED); ca.cancel = NULL;
    /* Bootstrap old dated backups only when their content agrees with local. */
    drop("/PCSB00079/latest.json"); CHECK(run(&ca, &a) == SX_AUTO_SYNCED); CHECK(find("/PCSB00079/latest.json") != NULL);
    drop("/PCSB00079/latest.json"); write_file(pa, "legacy-divergence");
    CHECK(run(&ca, &a) == SX_AUTO_CONFLICT); CHECK(find("/PCSB00079/latest.json") == NULL);
    write_file(pa, "v5"); CHECK(run(&ca, &a) == SX_AUTO_SYNCED);
    sx_base_get(ca.state, "dropbox", a.title_id, &before);
    write_file(pa, "cancelled-change"); stop = 0; ca.cancel = &stop; ca.progress = cancel_progress; ca.user = (void *)&stop;
    CHECK(run(&ca, &a) == SX_AUTO_CANCELLED);
    sx_base_get(ca.state, "dropbox", a.title_id, &after); CHECK(!memcmp(before.hash, after.hash, 32));
    ca.cancel = NULL; ca.progress = NULL; ca.user = NULL;
    /* Corrupt pointers must never be interpreted as an empty cloud. */
    put("/PCSB00079/latest.json", "{}", 2); CHECK(run(&ca, &a) == SX_AUTO_FAILED);
    /* Reject archives whose metadata claims one game but whose payload targets another. */
    sx_datetime dt = {2026,12,2,12,0,0}; char bad[300], verify[300];
    snprintf(bad, sizeof bad, "%s/bad.zip", T); snprintf(verify, sizeof verify, "%s/verify", T);
    sx_zip_writer *w = sx_zip_create(bad, &dt); CHECK(w != NULL);
    const char *meta = "ssad=1\nkind=vita\nid=PCSB00079\ndepth=1\nhash=0000000000000000000000000000000000000000000000000000000000000000\n";
    CHECK(sx_zip_add_buffer(w, "PCSB99999/data.bin", "x", 1) == SX_OK);
    CHECK(sx_zip_add_buffer(w, SX_BACKUP_META, meta, strlen(meta)) == SX_OK); CHECK(sx_zip_close(w) == SX_OK);
    CHECK(sx_backup_unpack_checked(bad, &a, verify, NULL) == SX_ERR_PATH);
    /* Backing up a folder containing backup_root must fail before creating a ZIP. */
    sx_game self = a; static char *self_members[] = { "A" }; self.members = self_members;
    snprintf(self.base, sizeof self.base, "%s", T);
    int created = 0;
    CHECK(sx_backup_create(ca.backup_root, &self, &dt, 0, "A", 0, &created, NULL, 0) == SX_ERR_PATH && !created);
    sx_kv_free(ca.state); sx_kv_free(cb.state); free((void *)ca.backup_root); free((void *)ca.state_path); free((void *)cb.backup_root); free((void *)cb.state_path);
    for (size_t i = 0; i < S.n; i++) free(S.v[i].data);
    db_free(db);
    printf("autosync integration: %s (%d failures)\n", failures ? "FAILED" : "PASSED", failures);
    return failures != 0;
}
