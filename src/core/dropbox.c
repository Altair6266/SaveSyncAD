// SPDX-License-Identifier: GPL-3.0-or-later
#include "dropbox.h"
#include "jsonlite.h"
#include "kvstore.h"
#include "backup.h"
#include "transfer.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define TOKEN_URL "https://api.dropboxapi.com/oauth2/token"
#define API "https://api.dropboxapi.com/2/"
#define CONTENT "https://content.dropboxapi.com/2/"
#define TOKEN_MARGIN 300           /* renew the access token this many seconds before it expires */
#define MAX_PATH_LEN 300

struct db_client {
    db_transport_fn tx; void *tx_user;
    db_clock_fn clock; void *clock_user;
    char app_key[64], refresh[256];
    char access[2300];
    long expires_at;
    db_state state;
    char account[100], err[160];
    uint64_t max_upload;
    int configured;
};

/* the transport allocates the body with malloc; the client frees it itself so it does not depend on vcurl.c */
static void resp_free(vc_resp *r) { if (r) { free(r->body); r->body = NULL; r->len = 0; } }

static long default_clock(void *u) { (void)u; return (long)time(NULL); }

db_client *db_new(db_transport_fn tx, void *tx_user)
{
    db_client *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->tx = tx; c->tx_user = tx_user;
    c->clock = default_clock;
    c->state = DB_NOT_SET_UP;
    c->max_upload = 140ull * 1024 * 1024;
    return c;
}

void db_free(db_client *c)
{
    if (!c) return;
    memset(c->access, 0, sizeof c->access);             /* do not leave tokens in freed memory */
    memset(c->refresh, 0, sizeof c->refresh);
    free(c);
}

void db_set_clock(db_client *c, db_clock_fn fn, void *user) { c->clock = fn ? fn : default_clock; c->clock_user = user; }
void db_set_max_upload(db_client *c, uint64_t bytes) { c->max_upload = bytes; }
db_state db_get_state(const db_client *c) { return c->state; }
const char *db_account(const db_client *c) { return c->account; }
const char *db_error_text(const db_client *c) { return c->err; }

const char *db_state_text(db_state s)
{
    switch (s) {
    case DB_NOT_SET_UP: return "not set up";
    case DB_OFFLINE: return "offline";
    case DB_AUTH_ERROR: return "sign-in expired";
    case DB_CONNECTED: return "connected";
    default: return "error";
    }
}

static void seterr(db_client *c, const char *fmt, const char *a)
{
    snprintf(c->err, sizeof c->err, fmt, a ? a : "");
}

/* ---------------- configuration ---------------- */

static int key_ok(const char *s)
{
    size_t n = strlen(s);
    if (n < 8 || n > 40) return 0;
    for (; *s; s++) if (!((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z'))) return 0;
    return 1;
}
static int token_chars_ok(const char *s)
{
    size_t n = strlen(s);
    if (n < 16 || n > 250) return 0;
    for (; *s; s++) if ((unsigned char)*s <= 0x20 || (unsigned char)*s >= 0x7f) return 0;
    return 1;
}

int db_load_config(db_client *c, const char *ini_path)
{
    c->configured = 0;
    c->state = DB_NOT_SET_UP;
    sx_kv *kv = sx_kv_new();
    if (!kv) { seterr(c, "out of memory", NULL); return -1; }
    int rc = -1;
    if (sx_kv_load(kv, ini_path) != 0) seterr(c, "no dropbox.ini (see tools/dropbox_setup.html)", NULL);
    else {
        const char *k = sx_kv_get(kv, "app_key"), *r = sx_kv_get(kv, "refresh_token");
        if (!k || !r) seterr(c, "dropbox.ini lacks %s", !k ? "app_key" : "refresh_token");
        else if (!key_ok(k) || !token_chars_ok(r)) seterr(c, "dropbox.ini has a malformed %s", !key_ok(k) ? "app_key" : "refresh_token");
        else {
            snprintf(c->app_key, sizeof c->app_key, "%s", k);
            snprintf(c->refresh, sizeof c->refresh, "%s", r);
            c->configured = 1;
            c->state = DB_OFFLINE;
            c->err[0] = 0;
            rc = 0;
        }
    }
    sx_kv_free(kv);
    return rc;
}

/* ---------------- plumbing ---------------- */

static void form_encode(const char *s, char *out, size_t cap)
{
    size_t p = 0;
    for (; *s && p + 4 < cap; s++) {
        unsigned char ch = (unsigned char)*s;
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' || ch == '~') out[p++] = (char)ch;
        else p += (size_t)snprintf(out + p, cap - p, "%%%02X", ch);
    }
    out[p] = 0;
}

/* a path the API accepts; only plain ASCII goes into the Dropbox-API-Arg header */
static int path_ok(const char *p)
{
    size_t n = strlen(p);
    if (n > MAX_PATH_LEN) return 0;
    if (n == 0) return 1;                                  /* the app folder itself (listing only) */
    if (p[0] != '/') return 0;
    for (; *p; p++) if ((unsigned char)*p < 0x20 || (unsigned char)*p >= 0x7f) return 0;
    return 1;
}

static const char *body_text(const vc_resp *r) { return r->body ? (const char *)r->body : ""; }

/* what the server said, shortened, for the status line */
static void remember_server_error(db_client *c, int status, const char *body, size_t len)
{
    char sum[120] = "";
    if (sx_json_get_string(body, len, "error_summary", sum, sizeof sum) != 0) sx_json_get_string(body, len, "error_description", sum, sizeof sum);
    if (!sum[0]) sx_json_get_string(body, len, "error", sum, sizeof sum);
    snprintf(c->err, sizeof c->err, "Dropbox said HTTP %d%s%.100s", status, sum[0] ? ": " : "", sum);
}

static int refresh_token(db_client *c)
{
    char ek[200], er[800], body[1100];
    vc_resp r;
    form_encode(c->app_key, ek, sizeof ek);
    form_encode(c->refresh, er, sizeof er);
    int bl = snprintf(body, sizeof body, "grant_type=refresh_token&refresh_token=%s&client_id=%s", er, ek);
    const char *hdr[] = { "Content-Type", "application/x-www-form-urlencoded", NULL };
    vc_req q;
    memset(&q, 0, sizeof q);
    q.method = "POST"; q.url = TOKEN_URL; q.headers = hdr; q.body = body; q.body_len = (size_t)bl; q.max_resp = 16384;
    int rc = c->tx(&q, &r, c->tx_user);
    memset(body, 0, sizeof body);
    if (rc != 0) {
        resp_free(&r);
        c->state = DB_OFFLINE;
        snprintf(c->err, sizeof c->err, "no connection: %.120s", r.errmsg);
        return DB_ERR_NET;
    }
    int result;
    char tok[2300];
    int64_t expires = 0;
    if (r.status == 200 && sx_json_get_string(body_text(&r), r.len, "access_token", tok, sizeof tok) == 0 && strlen(tok) > 8 && strlen(tok) < sizeof c->access) {
        if (sx_json_get_int(body_text(&r), r.len, "expires_in", &expires) != 0 || expires < 60) expires = 3600;
        snprintf(c->access, sizeof c->access, "%s", tok);
        c->expires_at = c->clock(c->clock_user) + (long)expires;
        result = DB_OK;
    } else if (r.status == 400 || r.status == 401) {
        c->state = DB_AUTH_ERROR;
        remember_server_error(c, r.status, body_text(&r), r.len);
        c->access[0] = 0;
        result = DB_ERR_AUTH;
    } else {
        c->state = DB_ERROR;
        remember_server_error(c, r.status, body_text(&r), r.len);
        result = r.status == 429 ? DB_ERR_LIMIT : DB_ERR_SERVER;
    }
    memset(tok, 0, sizeof tok);
    resp_free(&r);
    return result;
}

static int ensure_token(db_client *c)
{
    if (c->access[0] && c->clock(c->clock_user) < c->expires_at - TOKEN_MARGIN) return DB_OK;
    return refresh_token(c);
}

typedef struct {
    const char *url;
    const char *api_arg;            /* Dropbox-API-Arg header, or NULL */
    const char *content_type;       /* NULL: none given; "": remove curl's default; else the value */
    const void *body; size_t body_len;
    const char *upload_path, *download_path;
    size_t max_resp;
    vc_progress_fn progress; void *user;
} call_t;

/* One authenticated call. Renews the token first when needed, and once more if the server says it expired. */
static int send_call(db_client *c, const call_t *k, vc_resp *r)
{
    if (!c->configured) { seterr(c, "not set up", NULL); return DB_ERR_STATE; }
    for (int attempt = 0; attempt < 2; attempt++) {
        int rc = ensure_token(c);
        if (rc != DB_OK) return rc;
        char bearer[2400];
        snprintf(bearer, sizeof bearer, "Bearer %s", c->access);
        const char *hdr[8];
        int h = 0;
        hdr[h++] = "Authorization"; hdr[h++] = bearer;
        if (k->api_arg) { hdr[h++] = "Dropbox-API-Arg"; hdr[h++] = k->api_arg; }
        if (k->content_type) { hdr[h++] = "Content-Type"; hdr[h++] = k->content_type; }
        hdr[h] = NULL;
        vc_req q;
        memset(&q, 0, sizeof q);
        q.method = "POST"; q.url = k->url; q.headers = hdr; q.body = k->body; q.body_len = k->body_len;
        q.upload_path = k->upload_path; q.download_path = k->download_path;
        q.max_resp = k->max_resp ? k->max_resp : 256 * 1024; q.progress = k->progress; q.user = k->user;
        rc = c->tx(&q, r, c->tx_user);
        memset(bearer, 0, sizeof bearer);
        if (rc != 0) {
            int cancelled = r->err == VC_ERR_ABORTED;                 /* the user stopped it: not a network problem */
            if (cancelled) snprintf(c->err, sizeof c->err, "cancelled");
            else {
                snprintf(c->err, sizeof c->err, "no connection: %.120s", r->errmsg);
                if (c->state == DB_CONNECTED) c->state = DB_OFFLINE;
            }
            resp_free(r);
            return cancelled ? DB_ERR_CANCELLED : DB_ERR_NET;
        }
        if (r->status == 401 && attempt == 0) {                  /* the token was rejected: get a new one and try again once */
            resp_free(r);
            c->access[0] = 0;
            continue;
        }
        return DB_OK;
    }
    return DB_ERR_AUTH;
}

/* map an HTTP answer to a result; `err_json` is the error text (from memory, or read back from a file) */
static int classify(db_client *c, int status, const char *err_json, size_t len)
{
    if (status >= 200 && status < 300) { c->err[0] = 0; return DB_OK; }
    remember_server_error(c, status, err_json, len);
    char sum[120] = "";
    sx_json_get_string(err_json, len, "error_summary", sum, sizeof sum);
    if (status == 401) { c->state = DB_AUTH_ERROR; return DB_ERR_AUTH; }
    if (status == 429) return DB_ERR_LIMIT;
    if (status == 409) {
        if (strstr(sum, "not_found")) return DB_ERR_NOTFOUND;
        if (strstr(sum, "conflict")) return DB_ERR_CONFLICT;
    }
    return DB_ERR_SERVER;
}

/* ---------------- connect ---------------- */

int db_connect(db_client *c)
{
    if (!c->configured) { c->state = DB_NOT_SET_UP; return DB_ERR_STATE; }
    c->account[0] = 0;
    c->access[0] = 0;
    int rc = refresh_token(c);
    if (rc != DB_OK) return rc;
    vc_resp r;
    call_t k;
    memset(&k, 0, sizeof k);
    k.url = API "users/get_current_account"; k.content_type = "";          /* no body and no content type */
    k.max_resp = 16384;
    rc = send_call(c, &k, &r);
    if (rc != DB_OK) return rc;
    rc = classify(c, r.status, body_text(&r), r.len);
    if (rc == DB_OK) {
        sx_json_get_string(body_text(&r), r.len, "display_name", c->account, sizeof c->account);
        c->state = DB_CONNECTED;
        c->err[0] = 0;
    } else if (c->state != DB_AUTH_ERROR) c->state = DB_ERROR;
    resp_free(&r);
    return rc;
}

/* ---------------- calls ---------------- */

static int json_call(db_client *c, const char *url, const char *json, vc_resp *r)
{
    call_t k;
    memset(&k, 0, sizeof k);
    k.url = url; k.content_type = "application/json"; k.body = json; k.body_len = strlen(json);
    return send_call(c, &k, r);
}

typedef struct { db_entry *v; size_t n, cap; int oom; } list_acc;

static int on_entry(const char *obj, size_t len, void *u)
{
    list_acc *a = u;
    char tag[16] = "";
    if (a->n == a->cap) {
        size_t nc = a->cap ? a->cap * 2 : 32;
        db_entry *nv = realloc(a->v, nc * sizeof *nv);
        if (!nv) { a->oom = 1; return 1; }
        a->v = nv; a->cap = nc;
    }
    db_entry *e = &a->v[a->n];
    memset(e, 0, sizeof *e);
    if (sx_json_get_string(obj, len, "name", e->name, sizeof e->name) != 0 || !e->name[0]) return 0;
    sx_json_get_string(obj, len, ".tag", tag, sizeof tag);
    e->is_folder = !strcmp(tag, "folder");
    int64_t sz;
    if (sx_json_get_int(obj, len, "size", &sz) == 0 && sz >= 0) e->size = (uint64_t)sz;
    a->n++;
    return 0;
}

int db_list(db_client *c, const char *folder, db_entry **out, size_t *count)
{
    *out = NULL; *count = 0;
    if (!path_ok(folder)) { seterr(c, "bad folder name", NULL); return DB_ERR_ARG; }
    list_acc acc = { 0 };
    char json[2 * MAX_PATH_LEN + 64], q[2 * MAX_PATH_LEN + 8], cursor[512] = "";
    if (sx_json_quote(folder, q, sizeof q) < 0) return DB_ERR_ARG;
    snprintf(json, sizeof json, "{\"path\":%s,\"limit\":1000}", q);
    int rc = DB_OK;
    for (int page = 0; page < 200; page++) {
        vc_resp r;
        rc = json_call(c, page == 0 ? API "files/list_folder" : API "files/list_folder/continue", json, &r);
        if (rc != DB_OK) break;
        rc = classify(c, r.status, body_text(&r), r.len);
        if (rc == DB_ERR_NOTFOUND && page == 0) { rc = DB_OK; c->err[0] = 0; resp_free(&r); break; } /* no folder yet */
        if (rc != DB_OK) { resp_free(&r); break; }
        int has_more = 0;
        if (sx_json_array_foreach(body_text(&r), r.len, "entries", on_entry, &acc) < 0 || acc.oom) { seterr(c, "unreadable folder listing", NULL); rc = DB_ERR_SERVER; resp_free(&r); break; }
        sx_json_get_bool(body_text(&r), r.len, "has_more", &has_more);
        if (!has_more) { resp_free(&r); break; }
        if (sx_json_get_string(body_text(&r), r.len, "cursor", cursor, sizeof cursor) != 0 || sx_json_quote(cursor, q, sizeof q) < 0) {
            seterr(c, "unreadable folder listing", NULL); rc = DB_ERR_SERVER; resp_free(&r); break;
        }
        snprintf(json, sizeof json, "{\"cursor\":%s}", q);
        resp_free(&r);
        if (page == 199) { seterr(c, "folder listing too long", NULL); rc = DB_ERR_LIMIT; }
    }
    if (rc != DB_OK) { free(acc.v); return rc; }
    *out = acc.v; *count = acc.n;
    return DB_OK;
}

static int file_size(const char *path, uint64_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long n = ftell(f);
    fclose(f);
    if (n < 0) return -1;
    *size = (uint64_t)n;
    return 0;
}

int db_upload(db_client *c, const char *local_path, const char *dbx_path, vc_progress_fn cb, void *user)
{
    uint64_t size;
    char q[2 * MAX_PATH_LEN + 8], arg[2 * MAX_PATH_LEN + 96];
    if (!dbx_path[0] || !path_ok(dbx_path) || sx_json_quote(dbx_path, q, sizeof q) < 0) { seterr(c, "bad Dropbox path", NULL); return DB_ERR_ARG; }
    if (file_size(local_path, &size) != 0) { seterr(c, "cannot read %s", local_path); return DB_ERR_IO; }
    if (size > c->max_upload) { seterr(c, "the file is too big for a single upload%s", ""); return DB_ERR_LIMIT; }
    snprintf(arg, sizeof arg, "{\"path\":%s,\"mode\":\"add\",\"autorename\":false,\"mute\":true}", q);
    call_t k;
    memset(&k, 0, sizeof k);
    k.url = CONTENT "files/upload"; k.api_arg = arg; k.content_type = "application/octet-stream";
    k.upload_path = local_path; k.max_resp = 16384; k.progress = cb; k.user = user;
    vc_resp r;
    int rc = send_call(c, &k, &r);
    if (rc != DB_OK) return rc;
    rc = classify(c, r.status, body_text(&r), r.len);
    resp_free(&r);
    return rc;
}

int db_download(db_client *c, const char *dbx_path, const char *local_path, vc_progress_fn cb, void *user)
{
    char q[2 * MAX_PATH_LEN + 8], arg[2 * MAX_PATH_LEN + 32];
    if (!dbx_path[0] || !path_ok(dbx_path) || sx_json_quote(dbx_path, q, sizeof q) < 0) { seterr(c, "bad Dropbox path", NULL); return DB_ERR_ARG; }
    snprintf(arg, sizeof arg, "{\"path\":%s}", q);
    call_t k;
    memset(&k, 0, sizeof k);
    k.url = CONTENT "files/download"; k.api_arg = arg; k.content_type = "";
    k.download_path = local_path; k.progress = cb; k.user = user;
    vc_resp r;
    int rc = send_call(c, &k, &r);
    if (rc != DB_OK) { remove(local_path); return rc; }
    int status = r.status;
    resp_free(&r);
    if (status >= 200 && status < 300) { c->err[0] = 0; return DB_OK; }
    char err[600] = "";                                   /* the error text went into the file: read it back, then drop the file */
    FILE *f = fopen(local_path, "rb");
    size_t n = 0;
    if (f) { n = fread(err, 1, sizeof err - 1, f); fclose(f); }
    err[n] = 0;
    remove(local_path);
    return classify(c, status, err, n);
}

int db_delete(db_client *c, const char *dbx_path)
{
    char q[2 * MAX_PATH_LEN + 8], json[2 * MAX_PATH_LEN + 32];
    if (!dbx_path[0] || !path_ok(dbx_path) || sx_json_quote(dbx_path, q, sizeof q) < 0) { seterr(c, "bad Dropbox path", NULL); return DB_ERR_ARG; }
    snprintf(json, sizeof json, "{\"path\":%s}", q);
    vc_resp r;
    int rc = json_call(c, API "files/delete_v2", json, &r);
    if (rc != DB_OK) return rc;
    rc = classify(c, r.status, body_text(&r), r.len);
    resp_free(&r);
    return rc;
}

static int head_ok(const db_head *h)
{
    uint8_t hash[32];
    return sx_backup_parse_name(h->file, NULL, NULL) == 0 && sx_hex_decode(h->hash, hash, 32) == 0;
}

int db_head_get(db_client *c, const char *id, db_head *head)
{
    memset(head, 0, sizeof *head);
    if (!sx_title_ok(id)) return DB_ERR_ARG;
    char arg[100];
    snprintf(arg, sizeof arg, "{\"path\":\"/%s/latest.json\"}", id);
    call_t k = {0};
    k.url = CONTENT "files/download"; k.api_arg = arg; k.content_type = ""; k.max_resp = 2048;
    vc_resp r;
    int rc = send_call(c, &k, &r);
    if (rc != DB_OK) return rc;
    rc = classify(c, r.status, body_text(&r), r.len);
    if (rc == DB_OK) {
        char saved_id[SX_TITLE_LEN] = "";
        int64_t version = 0;
        if (r.truncated || sx_json_get_int(body_text(&r), r.len, "ssad", &version) != 0 || version != 1 ||
            sx_json_get_string(body_text(&r), r.len, "id", saved_id, sizeof saved_id) != 0 || strcmp(saved_id, id) ||
            sx_json_get_string(body_text(&r), r.len, "file", head->file, sizeof head->file) != 0 ||
            sx_json_get_string(body_text(&r), r.len, "hash", head->hash, sizeof head->hash) != 0 || !head_ok(head) ||
            sx_json_get_string(r.api_result, strlen(r.api_result), "rev", head->rev, sizeof head->rev) != 0 || !head->rev[0]) {
            seterr(c, "invalid latest.json or missing revision", NULL); rc = DB_ERR_SERVER;
        }
    }
    resp_free(&r);
    return rc;
}

int db_head_put(db_client *c, const char *id, const db_head *head, const char *expected_rev)
{
    if (!sx_title_ok(id) || !head_ok(head) || !expected_rev || strlen(expected_rev) >= 128) return DB_ERR_ARG;
    char arg[500], body[300], rev[260], mode[300];
    if (sx_json_quote(expected_rev, rev, sizeof rev) < 0) return DB_ERR_ARG;
    if (expected_rev[0]) snprintf(mode, sizeof mode, "{\".tag\":\"update\",\"update\":%s}", rev);
    else snprintf(mode, sizeof mode, "\"add\"");
    snprintf(arg, sizeof arg, "{\"path\":\"/%s/latest.json\",\"mode\":%s,\"autorename\":false,\"strict_conflict\":true,\"mute\":true}", id, mode);
    int n = snprintf(body, sizeof body, "{\"ssad\":1,\"id\":\"%s\",\"file\":\"%s\",\"hash\":\"%s\"}", id, head->file, head->hash);
    call_t k = {0};
    k.url = CONTENT "files/upload"; k.api_arg = arg; k.content_type = "application/octet-stream";
    k.body = body; k.body_len = (size_t)n; k.max_resp = 16384;
    vc_resp r;
    int rc = send_call(c, &k, &r);
    if (rc != DB_OK) return rc;
    rc = classify(c, r.status, body_text(&r), r.len);
    resp_free(&r);
    return rc;
}
