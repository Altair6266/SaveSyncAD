// SPDX-License-Identifier: GPL-3.0-or-later
#define _GNU_SOURCE
#include "../src/core/dropbox.h"
#include "../src/core/jsonlite.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("  FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)
static const char *T = "/tmp/sx_dropbox_test";

static int sh(const char *fmt, ...)
{
    char cmd[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(cmd, sizeof cmd, fmt, ap);
    va_end(ap);
    return system(cmd);
}
static int exists(const char *p) { struct stat st; return stat(p, &st) == 0; }

/* ------------------------------------------------------------------ a fake Dropbox ------------------------------------------------------------------ */

typedef struct { char path[420]; uint8_t *data; size_t len; } sfile;
typedef struct {
    sfile files[24]; int nfiles;
    char valid_token[64]; int token_calls, calls;
    int net_down, always_401, rate_limit, invalid_grant, expire_now, chaos, abort_next;
    int page_size;
    struct { char name[96]; uint64_t size; int folder; } list[24]; int nlist;
    /* what the last call looked like */
    char last_url[200], last_arg[400], last_ctype[80]; int last_ctype_given, last_had_auth, last_progress;
    int token_form_ok;
    uint32_t rng;
} server;

static server S;
static long g_now = 1000000;
static long clock_fn(void *u) { (void)u; return g_now; }
static uint32_t rnd(void) { S.rng ^= S.rng << 13; S.rng ^= S.rng >> 17; S.rng ^= S.rng << 5; return S.rng; }

static const char *hv(const vc_req *rq, const char *name)
{
    for (size_t i = 0; rq->headers && rq->headers[i]; i += 2) if (!strcasecmp(rq->headers[i], name)) return rq->headers[i + 1];
    return NULL;
}

static void reply(vc_resp *out, int status, const char *json)
{
    out->status = status;
    out->body = (uint8_t *)strdup(json);
    out->len = strlen(json);
}

static sfile *find(const char *path) { for (int i = 0; i < S.nfiles; i++) if (!strcmp(S.files[i].path, path)) return &S.files[i]; return NULL; }

static void fill_list(const char *prefix)
{
    S.nlist = 0;
    for (int i = 0; i < S.nfiles; i++) {
        size_t pl = strlen(prefix);
        if (strncmp(S.files[i].path, prefix, pl) == 0 && S.files[i].path[pl] == '/') {
            snprintf(S.list[S.nlist].name, sizeof S.list[0].name, "%s", S.files[i].path + pl + 1);
            S.list[S.nlist].size = S.files[i].len; S.list[S.nlist].folder = 0; S.nlist++;
        }
    }
}

static void send_page(vc_resp *out, int start)
{
    char b[4096];
    int n = snprintf(b, sizeof b, "{\"entries\": [");
    int end = S.page_size ? start + S.page_size : S.nlist;
    if (end > S.nlist) end = S.nlist;
    for (int i = start; i < end; i++)
        n += snprintf(b + n, sizeof b - (size_t)n, "%s{\".tag\": \"%s\", \"name\": \"%s\", \"path_lower\": \"/x\", \"id\": \"id:%d\"%s}", i > start ? ", " : "",
                      S.list[i].folder ? "folder" : "file", S.list[i].name, i, S.list[i].folder ? "" : ", \"size\": 0");
    /* sizes are patched in below for files */
    n += snprintf(b + n, sizeof b - (size_t)n, "], \"cursor\": \"c%d\", \"has_more\": %s}", end, end < S.nlist ? "true" : "false");
    reply(out, 200, b);
    /* rebuild with real sizes */
    free(out->body);
    n = snprintf(b, sizeof b, "{\"entries\": [");
    for (int i = start; i < end; i++) {
        if (S.list[i].folder) n += snprintf(b + n, sizeof b - (size_t)n, "%s{\".tag\": \"folder\", \"name\": \"%s\", \"id\": \"id:%d\"}", i > start ? ", " : "", S.list[i].name, i);
        else n += snprintf(b + n, sizeof b - (size_t)n, "%s{\".tag\": \"file\", \"name\": \"%s\", \"size\": %llu, \"id\": \"id:%d\"}", i > start ? ", " : "", S.list[i].name, (unsigned long long)S.list[i].size, i);
    }
    snprintf(b + n, sizeof b - (size_t)n, "], \"cursor\": \"c%d\", \"has_more\": %s}", end, end < S.nlist ? "true" : "false");
    reply(out, 200, b);
}

static const char *NOT_FOUND = "{\"error_summary\": \"path/not_found/..\", \"error\": {\".tag\": \"path\", \"path\": {\".tag\": \"not_found\"}}}";

static int fake_tx(const vc_req *rq, vc_resp *out, void *user)
{
    (void)user;
    memset(out, 0, sizeof *out);
    S.calls++;
    snprintf(S.last_url, sizeof S.last_url, "%s", rq->url);
    const char *ct = hv(rq, "Content-Type");
    S.last_ctype_given = ct != NULL;
    snprintf(S.last_ctype, sizeof S.last_ctype, "%s", ct ? ct : "");
    const char *arg = hv(rq, "Dropbox-API-Arg");
    snprintf(S.last_arg, sizeof S.last_arg, "%s", arg ? arg : "");
    S.last_progress = rq->progress != NULL;
    if (S.net_down) { out->err = 6; snprintf(out->errmsg, sizeof out->errmsg, "Could not resolve host"); return 6; }

    if (S.chaos) {                                       /* garbage: random status codes and broken bodies */
        static const int codes[] = { 200, 200, 400, 401, 409, 429, 500, 503, 302, 0 };
        static const char *bodies[] = { "{", "", "{\"access_token\": ", "{\"entries\": [{\"name\": \"a\"", "{\"entries\": 5, \"has_more\": true}", "null", "[]",
                                        "{\"access_token\": \"sl.abcdefghijklmnopqrstuvwxyz\", \"expires_in\": 99999999999999999999}", "{\"error_summary\": \"path/conflict/file\"}",
                                        "{\"entries\": [], \"has_more\": true, \"cursor\": \"x\"}", "\xff\xfe\x01garbage" };
        int c = codes[rnd() % (sizeof codes / sizeof codes[0])];
        if (rnd() % 11 == 0) { out->err = 28; snprintf(out->errmsg, sizeof out->errmsg, "timeout"); return 28; }
        reply(out, c, bodies[rnd() % (sizeof bodies / sizeof bodies[0])]);
        if (rq->download_path && rnd() % 2) { FILE *f = fopen(rq->download_path, "wb"); if (f) { fputs("{\"error_summary\": \"path/not_found/\"}", f); fclose(f); } }
        return 0;
    }

    const char *u = rq->url;
    if (!strcmp(u, "https://api.dropboxapi.com/oauth2/token")) {
        char *body = strndup((const char *)rq->body, rq->body_len);
        S.token_form_ok = strstr(body, "grant_type=refresh_token") && strstr(body, "client_id=utg52ylj48j3176") &&
                          strstr(body, "refresh_token=ab%2Bcd%2Fef%3Dghijklmnop") && !strchr(body, ' ') && !strchr(body, '+');
        free(body);
        if (S.invalid_grant) { reply(out, 400, "{\"error\": \"invalid_grant\", \"error_description\": \"refresh token is invalid or revoked\"}"); return 0; }
        S.token_calls++;
        snprintf(S.valid_token, sizeof S.valid_token, "sl.token-%d-ABCDEFGH", S.token_calls);
        char b[300];
        snprintf(b, sizeof b, "{\"access_token\": \"%s\", \"token_type\": \"bearer\", \"expires_in\": 14400}", S.valid_token);
        reply(out, 200, b);
        return 0;
    }
    const char *auth = hv(rq, "Authorization");
    S.last_had_auth = auth != NULL;
    if (S.expire_now) { S.expire_now = 0; S.valid_token[0] = 0; }     /* the server forgets the token BEFORE it checks this request */
    char want[100];
    snprintf(want, sizeof want, "Bearer %s", S.valid_token);
    if (S.always_401 || !auth || strcmp(auth, want) != 0) { reply(out, 401, "{\"error_summary\": \"expired_access_token/.\", \"error\": {\".tag\": \"expired_access_token\"}}"); return 0; }
    if (S.rate_limit) { reply(out, 429, "{\"error_summary\": \"too_many_requests/..\", \"error\": {\"retry_after\": 5}}"); return 0; }

    if (!strcmp(u, "https://api.dropboxapi.com/2/users/get_current_account")) { reply(out, 200, "{\"account_id\": \"dbid:AAH\", \"name\": {\"given_name\": \"El\", \"display_name\": \"El Gandul\"}}"); return 0; }
    if (!strcmp(u, "https://api.dropboxapi.com/2/files/list_folder") || !strcmp(u, "https://api.dropboxapi.com/2/files/list_folder/continue")) {
        char body[800], path[400], cur[40];
        snprintf(body, sizeof body, "%.*s", (int)rq->body_len, (const char *)rq->body);
        if (strstr(u, "continue")) {
            if (sx_json_get_string(body, strlen(body), "cursor", cur, sizeof cur) != 0 || cur[0] != 'c') { reply(out, 400, "{\"error_summary\": \"bad_cursor\"}"); return 0; }
            send_page(out, atoi(cur + 1));
            return 0;
        }
        if (sx_json_get_string(body, strlen(body), "path", path, sizeof path) != 0) { reply(out, 400, "{\"error_summary\": \"bad_request\"}"); return 0; }
        if (!path[0]) {
            S.nlist = 0;
            snprintf(S.list[S.nlist].name, sizeof S.list[0].name, "PCSB00079"); S.list[S.nlist++].folder = 1;
            snprintf(S.list[S.nlist].name, sizeof S.list[0].name, "PCSE00120"); S.list[S.nlist++].folder = 1;
        } else fill_list(path);
        if (path[0] && S.nlist == 0) { reply(out, 409, NOT_FOUND); return 0; }
        send_page(out, 0);
        return 0;
    }
    if (!strcmp(u, "https://content.dropboxapi.com/2/files/upload") && S.abort_next) {
        S.abort_next = 0;
        out->err = VC_ERR_ABORTED; snprintf(out->errmsg, sizeof out->errmsg, "aborted by the caller");
        return VC_ERR_ABORTED;
    }
    if (!strcmp(u, "https://content.dropboxapi.com/2/files/upload")) {
        char path[400];
        if (!arg || sx_json_get_string(arg, strlen(arg), "path", path, sizeof path) != 0 || strcmp(S.last_ctype, "application/octet-stream") != 0 || !rq->upload_path) { reply(out, 400, "{\"error_summary\": \"bad_upload\"}"); return 0; }
        if (find(path)) { reply(out, 409, "{\"error_summary\": \"path/conflict/file/..\", \"error\": {\".tag\": \"path\"}}"); return 0; }
        FILE *f = fopen(rq->upload_path, "rb");
        if (!f) { reply(out, 400, "{\"error_summary\": \"no_file\"}"); return 0; }
        fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
        sfile *sf = &S.files[S.nfiles++];
        snprintf(sf->path, sizeof sf->path, "%s", path);
        sf->data = malloc(n ? (size_t)n : 1); sf->len = (size_t)n;
        if (fread(sf->data, 1, (size_t)n, f) != (size_t)n) sf->len = 0;
        fclose(f);
        reply(out, 200, "{\"name\": \"x\", \"size\": 1}");
        return 0;
    }
    if (!strcmp(u, "https://content.dropboxapi.com/2/files/download")) {
        char path[400];
        if (!arg || sx_json_get_string(arg, strlen(arg), "path", path, sizeof path) != 0 || !rq->download_path) { reply(out, 400, "{\"error_summary\": \"bad_download\"}"); return 0; }
        sfile *sf = find(path);
        FILE *f = fopen(rq->download_path, "wb");
        if (!f) { out->err = 23; return 23; }
        if (sf) { fwrite(sf->data, 1, sf->len, f); out->status = 200; }
        else { fputs(NOT_FOUND, f); out->status = 409; }
        fclose(f);
        return 0;
    }
    if (!strcmp(u, "https://api.dropboxapi.com/2/files/delete_v2")) {
        char body[500], path[400];
        snprintf(body, sizeof body, "%.*s", (int)rq->body_len, (const char *)rq->body);
        sx_json_get_string(body, strlen(body), "path", path, sizeof path);
        sfile *sf = find(path);
        if (!sf) { reply(out, 409, NOT_FOUND); return 0; }
        free(sf->data);
        *sf = S.files[--S.nfiles];
        reply(out, 200, "{\"metadata\": {\".tag\": \"file\"}}");
        return 0;
    }
    reply(out, 404, "{\"error_summary\": \"unknown_endpoint\"}");
    return 0;
}

static void server_reset(void)
{
    for (int i = 0; i < S.nfiles; i++) free(S.files[i].data);
    memset(&S, 0, sizeof S);
    S.rng = 2463534242u;
}

static int progress_seen;
static int progress_cb(uint64_t d, uint64_t t, void *u) { (void)d; (void)t; (void)u; progress_seen++; return 0; }

static db_client *make_client(void)
{
    char ini[300];
    snprintf(ini, sizeof ini, "%s/dropbox.ini", T);
    FILE *f = fopen(ini, "w");
    fputs("# Save SyncAD: Dropbox sign-in. Keep this file private.\napp_key=utg52ylj48j3176\nrefresh_token=ab+cd/ef=ghijklmnop\n", f);
    fclose(f);
    db_client *c = db_new(fake_tx, NULL);
    db_set_clock(c, clock_fn, NULL);
    CHECK(db_load_config(c, ini) == 0);
    return c;
}

/* ------------------------------------------------------------------ tests ------------------------------------------------------------------ */

static void test_config(void)
{
    printf("configuration\n");
    char ini[300];
    snprintf(ini, sizeof ini, "%s/dropbox.ini", T);
    db_client *c = db_new(fake_tx, NULL);
    sh("rm -f %s", ini);
    CHECK(db_load_config(c, ini) == -1 && db_get_state(c) == DB_NOT_SET_UP);
    CHECK(db_connect(c) == DB_ERR_STATE && db_get_state(c) == DB_NOT_SET_UP);
    CHECK(db_list(c, "", &(db_entry *){ NULL }, &(size_t){ 0 }) == DB_ERR_STATE);
    const char *bad[] = { "app_key=utg52ylj48j3176\n", "refresh_token=ab+cd/ef=ghijklmnop\n", "app_key=bad key!\nrefresh_token=ab+cd/ef=ghijklmnop\n",
                          "app_key=utg52ylj48j3176\nrefresh_token=short\n", "app_key=utg52ylj48j3176\nrefresh_token=has space in the token value\n", "" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        FILE *f = fopen(ini, "w"); fputs(bad[i], f); fclose(f);
        CHECK(db_load_config(c, ini) == -1 && db_get_state(c) == DB_NOT_SET_UP && db_error_text(c)[0]);
    }
    FILE *f = fopen(ini, "w"); fputs(bad[0], f); fclose(f);
    db_load_config(c, ini);
    CHECK(strstr(db_error_text(c), "refresh_token") != NULL);
    db_free(c);
    c = make_client();
    CHECK(db_get_state(c) == DB_OFFLINE);                          /* configured, not connected yet */
    db_free(c);
}

static void test_connect(void)
{
    printf("connecting, going offline, a revoked key\n");
    server_reset();
    db_client *c = make_client();
    CHECK(db_connect(c) == DB_OK && db_get_state(c) == DB_CONNECTED && !strcmp(db_account(c), "El Gandul"));
    CHECK(S.token_form_ok);                                         /* the refresh token is form-encoded (+ / = escaped) */
    CHECK(S.token_calls == 1 && S.last_had_auth && S.last_ctype_given && S.last_ctype[0] == 0);   /* the account call: no content type */
    db_free(c);

    server_reset();
    c = make_client();
    S.net_down = 1;
    CHECK(db_connect(c) == DB_ERR_NET && db_get_state(c) == DB_OFFLINE && strstr(db_error_text(c), "no connection") != NULL);
    S.net_down = 0;
    CHECK(db_connect(c) == DB_OK && db_get_state(c) == DB_CONNECTED);
    S.net_down = 1;
    db_entry *e; size_t n;
    CHECK(db_list(c, "", &e, &n) == DB_ERR_NET && db_get_state(c) == DB_OFFLINE);                   /* the network drops later */
    S.net_down = 0;
    CHECK(db_list(c, "", &e, &n) == DB_OK && n == 2); free(e);
    db_connect(c);
    CHECK(db_get_state(c) == DB_CONNECTED);
    char up[300]; snprintf(up, sizeof up, "%s/cancel_up.bin", T); sh("head -c 5000 /dev/urandom > %s", up);
    S.abort_next = 1;                                                  /* the user presses cancel in the middle of an upload */
    CHECK(db_upload(c, up, "/PCSB00079/cancel.zip", progress_cb, NULL) == DB_ERR_CANCELLED);
    CHECK(db_get_state(c) == DB_CONNECTED && strstr(db_error_text(c), "cancel") != NULL);      /* still connected: not a network failure */
    CHECK(db_upload(c, up, "/PCSB00079/cancel.zip", NULL, NULL) == DB_OK);
    db_free(c);

    server_reset();
    c = make_client();
    S.invalid_grant = 1;
    CHECK(db_connect(c) == DB_ERR_AUTH && db_get_state(c) == DB_AUTH_ERROR && strstr(db_error_text(c), "revoked") != NULL);
    CHECK(!strcmp(db_state_text(DB_AUTH_ERROR), "sign-in expired"));
    db_free(c);
}

static void test_tokens(void)
{
    printf("access tokens are renewed in time\n");
    server_reset();
    g_now = 1000000;
    db_client *c = make_client();
    CHECK(db_connect(c) == DB_OK && S.token_calls == 1);
    db_entry *e; size_t n;
    g_now += 14400 - 301;                                                  /* just inside the 300 s margin: no refresh yet */
    CHECK(db_list(c, "", &e, &n) == DB_OK && S.token_calls == 1); free(e);
    g_now += 3;                                                            /* inside the margin: the next call renews the token first */
    CHECK(db_list(c, "", &e, &n) == DB_OK && S.token_calls == 2); free(e);
    CHECK(db_list(c, "", &e, &n) == DB_OK && S.token_calls == 2); free(e);

    printf("the server drops the token early: one renewal, one retry\n");
    S.expire_now = 1;
    CHECK(db_list(c, "", &e, &n) == DB_OK && S.token_calls == 3 && n == 2); free(e);

    printf("a token that keeps being refused does not loop\n");
    S.always_401 = 1;
    int before = S.calls;
    CHECK(db_list(c, "", &e, &n) == DB_ERR_AUTH && db_get_state(c) == DB_AUTH_ERROR);
    CHECK(S.calls - before <= 4);                                          /* call, refresh, call: then it gives up */
    db_free(c);
}

static void test_list(void)
{
    printf("listing\n");
    server_reset();
    db_client *c = make_client();
    db_connect(c);
    db_entry *e; size_t n;
    CHECK(db_list(c, "", &e, &n) == DB_OK && n == 2 && e[0].is_folder && !strcmp(e[0].name, "PCSB00079") && !strcmp(e[1].name, "PCSE00120")); free(e);
    CHECK(db_list(c, "/PCSZ99999", &e, &n) == DB_OK && n == 0 && e == NULL);                        /* no such folder: empty, not an error */
    for (int i = 0; i < 5; i++) {
        char p[160]; snprintf(p, sizeof p, "%s/f%d.bin", T, i); FILE *f = fopen(p, "wb"); for (int k = 0; k <= i; k++) fputc('a', f); fclose(f);
        char d[100]; snprintf(d, sizeof d, "/PCSB00079/2026071%d-000000.zip", i);
        CHECK(db_upload(c, p, d, NULL, NULL) == DB_OK);
    }
    S.page_size = 2;                                                                                  /* force paging: 2 + 2 + 1 */
    int before = S.calls;
    CHECK(db_list(c, "/PCSB00079", &e, &n) == DB_OK && n == 5 && S.calls - before == 3);
    CHECK(!strcmp(e[0].name, "20260710-000000.zip") && e[0].size == 1 && !strcmp(e[4].name, "20260714-000000.zip") && e[4].size == 5 && !e[4].is_folder); free(e);
    S.page_size = 0;
    before = S.calls;
    CHECK(db_list(c, "PCSB00079", &e, &n) == DB_ERR_ARG && S.calls == before);                       /* a bad name never reaches the network */
    S.rate_limit = 1;
    CHECK(db_list(c, "/PCSB00079", &e, &n) == DB_ERR_LIMIT && strstr(db_error_text(c), "429") != NULL && strstr(db_error_text(c), "too_many") != NULL);
    S.rate_limit = 0;
    db_free(c);
}

static void test_transfers(void)
{
    printf("upload, download, delete\n");
    server_reset();
    db_client *c = make_client();
    db_connect(c);
    char src[300], dst[300];
    snprintf(src, sizeof src, "%s/up.bin", T); snprintf(dst, sizeof dst, "%s/down.bin", T);
    sh("head -c 200000 /dev/urandom > %s && rm -f %s", src, dst);
    progress_seen = 0;
    CHECK(db_upload(c, src, "/PCSB00079/20260711-025241.zip", progress_cb, NULL) == DB_OK && S.last_progress);
    char path[200], mode[20];
    sx_json_get_string(S.last_arg, strlen(S.last_arg), "path", path, sizeof path);
    sx_json_get_string(S.last_arg, strlen(S.last_arg), "mode", mode, sizeof mode);
    CHECK(!strcmp(path, "/PCSB00079/20260711-025241.zip") && !strcmp(mode, "add") && !strcmp(S.last_ctype, "application/octet-stream"));
    CHECK(db_upload(c, src, "/PCSB00079/20260711-025241.zip", NULL, NULL) == DB_ERR_CONFLICT);       /* the same name again: not overwritten */
    CHECK(db_download(c, "/PCSB00079/20260711-025241.zip", dst, progress_cb, NULL) == DB_OK && S.last_progress && !strcmp(S.last_ctype, "") && S.last_ctype_given);
    CHECK(sh("cmp -s %s %s", src, dst) == 0);                                                          /* identical after the round trip */
    CHECK(db_delete(c, "/PCSB00079/20260711-025241.zip") == DB_OK);
    sh("rm -f %s", dst);
    CHECK(db_download(c, "/PCSB00079/20260711-025241.zip", dst, NULL, NULL) == DB_ERR_NOTFOUND && !exists(dst));   /* the error text is not left as a file */
    CHECK(db_delete(c, "/PCSB00079/20260711-025241.zip") == DB_ERR_NOTFOUND);
    sh(": > %s", src);
    CHECK(db_upload(c, src, "/PCSB00079/empty.zip", NULL, NULL) == DB_OK && db_download(c, "/PCSB00079/empty.zip", dst, NULL, NULL) == DB_OK);   /* an empty file is a file */

    printf("limits and bad input never reach the network\n");
    int before = S.calls;
    sh("head -c 2000 /dev/urandom > %s", src);
    db_set_max_upload(c, 1000);
    CHECK(db_upload(c, src, "/a/big.zip", NULL, NULL) == DB_ERR_LIMIT && S.calls == before);
    db_set_max_upload(c, 1 << 20);
    CHECK(db_upload(c, "/tmp/sx_dropbox_test/no_such_file", "/a/b.zip", NULL, NULL) == DB_ERR_IO && S.calls == before);
    const char *bad[] = { "", "no-slash.zip", "/caf\xc3\xa9.zip", "/line\nbreak.zip", "/tab\there.zip", "/ctl\x01.zip" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        CHECK(db_upload(c, src, bad[i], NULL, NULL) == DB_ERR_ARG);
        CHECK(db_download(c, bad[i], dst, NULL, NULL) == DB_ERR_ARG);
        CHECK(db_delete(c, bad[i]) == DB_ERR_ARG);
    }
    char longp[500]; longp[0] = '/'; memset(longp + 1, 'x', 400); longp[401] = 0;
    CHECK(db_upload(c, src, longp, NULL, NULL) == DB_ERR_ARG && S.calls == before);
    /* quotes and backslashes are escaped, so the header stays one valid JSON string and cannot add fields */
    CHECK(db_upload(c, src, "/q\"uote\\and/\"mode\":\"overwrite\".zip", NULL, NULL) == DB_OK);
    sx_json_get_string(S.last_arg, strlen(S.last_arg), "path", path, sizeof path);
    sx_json_get_string(S.last_arg, strlen(S.last_arg), "mode", mode, sizeof mode);
    CHECK(!strcmp(path, "/q\"uote\\and/\"mode\":\"overwrite\".zip") && !strcmp(mode, "add"));
    db_free(c);
}

static void test_chaos(void)
{
    printf("garbage from the server never crashes the client (4000 operations)\n");
    server_reset();
    db_client *c = make_client();
    char src[300], dst[300];
    snprintf(src, sizeof src, "%s/chaos_up.bin", T); snprintf(dst, sizeof dst, "%s/chaos_down.bin", T);
    sh("head -c 3000 /dev/urandom > %s", src);
    S.chaos = 1;
    int outcomes[10] = { 0 };
    for (int i = 0; i < 4000; i++) {
        db_entry *e = NULL; size_t n = 0;
        int rc = 0;
        switch (rnd() % 6) {
        case 0: rc = db_connect(c); break;
        case 1: rc = db_list(c, "/PCSB00079", &e, &n); free(e); break;
        case 2: rc = db_list(c, "", &e, &n); free(e); break;
        case 3: rc = db_upload(c, src, "/PCSB00079/x.zip", NULL, NULL); break;
        case 4: rc = db_download(c, "/PCSB00079/x.zip", dst, NULL, NULL); if (rc != DB_OK) CHECK(!exists(dst)); break;
        default: rc = db_delete(c, "/PCSB00079/x.zip"); break;
        }
        CHECK(rc <= 0 && rc >= DB_ERR_STATE);
        outcomes[-rc]++;
        CHECK(db_get_state(c) >= DB_NOT_SET_UP && db_get_state(c) <= DB_ERROR);
        CHECK(strlen(db_error_text(c)) < 160);
    }
    printf("  (ok %d, net %d, auth %d, server %d, limit %d, not found %d, conflict %d)\n", outcomes[0], outcomes[1], outcomes[2], outcomes[3], outcomes[4], outcomes[5], outcomes[7]);
    db_free(c);
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    sh("rm -rf %s && mkdir -p %s", T, T);
    test_config();
    test_connect();
    test_tokens();
    test_list();
    test_transfers();
    test_chaos();
    server_reset();
    printf(failures ? "\n%d FAILURE(S)\n" : "\nALL PASSED\n", failures);
    return failures != 0;
}
