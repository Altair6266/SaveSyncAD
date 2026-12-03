// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Dropbox probe (libcurl, our own TLS and root certificates). Checks, on a real console:
 *   T/A. HTTPS works: a few ordinary sites and the Dropbox servers, certificates checked against
 *        the bundled list (cacert.pem inside the VPK);
 *   B.   with ux0:data/SaveSyncAD/dropbox.ini (from tools/dropbox_setup.html): token refresh, account
 *        name, folder listing, a small file there and back, a 3 MiB file streamed from / to disk with
 *        an SHA-256 check and its speed, cleanup.
 * Needs Wi-Fi connected to the internet (infrastructure mode, not Ad-Hoc).
 * Everything is logged on screen and to ux0:data/SaveSyncAD/dbprobe.log. Tokens are never logged.
 */
#include <psp2/ctrl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/rtc.h>
#include <psp2/sysmodule.h>
#include <vita2d.h>

#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/core/jsonlite.h"
#include "../src/core/kvstore.h"
#include "../src/core/sha256.h"
#include "../src/vita/vcurl.h"

#define DIR_PATH "ux0:data/SaveSyncAD"
#define INI_PATH DIR_PATH "/dropbox.ini"
#define LOG_PATH DIR_PATH "/dbprobe.log"
#define BIG_PATH DIR_PATH "/probe_big.bin"
#define BIG_DL_PATH DIR_PATH "/probe_big_dl.bin"
#define CACERT "app0:cacert.pem"
#define CACERT_SMALL "app0:cacert_small.pem"     /* the most common roots only: a fallback if the full list does not load */
#define LOG_LINES 27
#define LOG_WIDTH 124
#define BIG_SIZE (3u * 1024 * 1024)

static char g_lines[LOG_LINES][LOG_WIDTH];
static unsigned g_nlines;
static FILE *g_logfile;
static SceUID g_mtx;
static volatile int g_done;
static char g_net_memory[1024 * 1024];

static uint32_t now_ms(void) { return (uint32_t)(sceKernelGetProcessTimeWide() / 1000); }

static void plog(const char *fmt, ...)
{
    char buf[LOG_WIDTH];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    sceKernelLockMutex(g_mtx, 1, NULL);
    snprintf(g_lines[g_nlines % LOG_LINES], LOG_WIDTH, "%s", buf);
    g_nlines++;
    if (g_logfile) { fprintf(g_logfile, "%s\n", buf); fflush(g_logfile); }
    sceKernelUnlockMutex(g_mtx, 1);
}

/* one request, logged; 0 if an HTTP answer arrived (any status) */
static int run(const char *label, const vc_req *rq, vc_resp *r, int show_body)
{
    uint32_t t0 = now_ms();
    int rc = vc_perform(rq, r);
    uint32_t ms = now_ms() - t0;
    if (rc) {
        plog("[FAIL] %s: curl error %d after %u ms", label, rc, (unsigned)ms);
        plog("      %.110s", r->errmsg);
        if (r->verify_result) plog("      certificate check result: %ld", r->verify_result);
        return rc;
    }
    plog("[ok] %s -> HTTP %d, %u bytes, %u ms%s", label, r->status, (unsigned)r->len, (unsigned)ms, r->truncated ? " (truncated)" : "");
    if (show_body && r->len) {
        char b[96];
        size_t n = r->len < sizeof b - 1 ? r->len : sizeof b - 1;
        for (size_t i = 0; i < n; i++) b[i] = (r->body[i] >= 32 && r->body[i] < 127) ? (char)r->body[i] : '.';
        b[n] = 0;
        plog("      %s", b);
    }
    return 0;
}

static int simple(const char *label, const char *method, const char *url, const char *const *hdr, const char *body, int show)
{
    vc_req q = { method, url, hdr, body, body ? strlen(body) : 0, NULL, NULL, 4096, NULL, NULL };
    vc_resp r;
    int rc = run(label, &q, &r, show);
    vc_free(&r);
    return rc;
}

/* ---- why would OpenSSL refuse the certificate list? ask OpenSSL directly ---- */

static void log_openssl_errors(const char *what)
{
    unsigned long e;
    int n = 0;
    while ((e = ERR_get_error()) != 0 && n < 4) {
        char b[160];
        ERR_error_string_n(e, b, sizeof b);
        plog("      %s: %.100s", what, b);
        n++;
    }
}

/* Returns 1 if OpenSSL loads the file the way curl does; *all_parsed = 1 if every certificate in it parses. */
static int ca_selftest(const char *path, int *all_parsed)
{
    *all_parsed = 0;

    /* 1. exactly what curl does with a file: X509_STORE_load_locations */
    X509_STORE *st = X509_STORE_new();
    uint32_t t0 = now_ms();
    ERR_clear_error();
    int ok = st ? X509_STORE_load_locations(st, path, NULL) : 0;
    plog("OpenSSL loads the file %s: %s in %u ms", path, ok ? "OK" : "FAILED", (unsigned)(now_ms() - t0));
    if (!ok) log_openssl_errors("file load");
    if (st) X509_STORE_free(st);

    /* 2. certificate by certificate from memory: how many parse, and where it breaks */
    FILE *f = fopen(path, "rb");
    if (!f) { plog("cannot open %s", path); return ok; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = n > 0 ? malloc((size_t)n + 1) : NULL;
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) { plog("cannot read the file into memory (%ld bytes)", n); fclose(f); free(buf); return ok; }
    fclose(f);
    buf[n] = 0;
    int begins = 0;
    for (const char *p = buf; (p = strstr(p, "-----BEGIN CERTIFICATE-----")) != NULL; p++) begins++;
    plog("the file holds %d certificates (BEGIN lines)", begins);
    BIO *bio = BIO_new_mem_buf(buf, (int)n);
    int parsed = 0;
    X509_STORE *st2 = X509_STORE_new();
    t0 = now_ms();
    ERR_clear_error();
    for (;;) {
        X509 *x = PEM_read_bio_X509(bio, NULL, NULL, NULL);
        if (!x) break;
        parsed++;
        if (st2 && !X509_STORE_add_cert(st2, x)) { plog("      certificate #%d could not be added to the store", parsed); log_openssl_errors("add"); }
        X509_free(x);
    }
    unsigned long last = ERR_peek_last_error();
    plog("parsed %d of %d certificates in %u ms", parsed, begins, (unsigned)(now_ms() - t0));
    if (parsed < begins) {
        plog("      the parsing stopped after #%d%s", parsed, last ? "; OpenSSL says:" : "");
        log_openssl_errors("parse");
    }
    if (st2) X509_STORE_free(st2);
    BIO_free(bio);
    free(buf);
    *all_parsed = begins > 0 && parsed == begins;
    return ok;
}

/* ---- T and A: can we talk HTTPS? ---- */

static void phase_t(int *ok)
{
    ok[0] = simple("plain HTTP (example.com)", "GET", "http://example.com/", NULL, NULL, 0) == 0;
    ok[1] = simple("google.com (first TLS: loads the certificates)", "GET", "https://www.google.com/", NULL, NULL, 0) == 0;
    ok[2] = simple("github.com", "GET", "https://github.com/", NULL, NULL, 0) == 0;
}

static int phase_a(void)
{
    static const char *const form[] = { "Content-Type", "application/x-www-form-urlencoded", NULL };
    int fails = 0;
    fails += simple("Dropbox token endpoint (bogus token)", "POST", "https://api.dropboxapi.com/oauth2/token", form,
                    "grant_type=refresh_token&refresh_token=invalid&client_id=probe", 1) != 0;
    fails += simple("Dropbox content server (no login)", "POST", "https://content.dropboxapi.com/2/files/download", NULL, NULL, 1) != 0;
    fails += simple("dropbox.com", "GET", "https://www.dropbox.com/", NULL, NULL, 0) != 0;
    return fails;
}

/* ---- B: the Dropbox calls the app needs ---- */

static void url_encode(const char *s, char *out, size_t cap)
{
    size_t p = 0;
    for (; *s && p + 4 < cap; s++) {
        unsigned char c = (unsigned char)*s;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') out[p++] = (char)c;
        else p += (size_t)snprintf(out + p, cap - p, "%%%02X", c);
    }
    out[p] = 0;
}

static char g_bearer[2200];

static int api_json(const char *label, const char *url, const char *json, vc_resp *r, int show)
{
    const char *hdr[] = { "Authorization", g_bearer, "Content-Type", "application/json", NULL };
    vc_req q = { "POST", url, hdr, json, strlen(json), NULL, NULL, 256 * 1024, NULL, NULL };
    return run(label, &q, r, show);
}

static int g_pct_logged;
static int progress_cb(uint64_t done, uint64_t total, void *user)
{
    (void)user;
    if (total == 0) return 0;
    int pct = (int)(done * 100 / total);
    int step = pct / 25;
    if (step > g_pct_logged) { g_pct_logged = step; plog("      ... %d%%", step * 25); }
    return 0;
}

/* upload a file from disk (streamed) or a buffer; 1 if Dropbox said 200 */
static int upload(const char *dbx_path, const void *data, size_t n, const char *file, uint32_t *ms_out)
{
    char arg[400], label[96];
    vc_resp r;
    snprintf(arg, sizeof arg, "{\"path\":\"%s\",\"mode\":\"overwrite\",\"mute\":true}", dbx_path);
    const char *hdr[] = { "Authorization", g_bearer, "Dropbox-API-Arg", arg, "Content-Type", "application/octet-stream", NULL };
    snprintf(label, sizeof label, "upload %s%s", dbx_path, file ? " (streamed from disk)" : "");
    g_pct_logged = 0;
    vc_req q = { "POST", "https://content.dropboxapi.com/2/files/upload", hdr, data, n, file, NULL, 8192, file ? progress_cb : NULL, NULL };
    uint32_t t0 = now_ms();
    int rc = run(label, &q, &r, 0);
    if (ms_out) *ms_out = now_ms() - t0;
    int ok = rc == 0 && r.status == 200;
    if (rc == 0 && r.status != 200) plog("      the server said: %.90s", r.body ? (const char *)r.body : "");
    vc_free(&r);
    return ok;
}

/* download into a file (streamed) or into memory (*mem, caller frees); 1 on HTTP 200 */
static int download(const char *dbx_path, const char *file, uint8_t **mem, size_t *mem_len, uint32_t *ms_out)
{
    char arg[400], label[96];
    vc_resp r;
    snprintf(arg, sizeof arg, "{\"path\":\"%s\"}", dbx_path);
    const char *hdr[] = { "Authorization", g_bearer, "Dropbox-API-Arg", arg, "Content-Type", "", NULL };
    snprintf(label, sizeof label, "download %s%s", dbx_path, file ? " (streamed to disk)" : "");
    g_pct_logged = 0;
    vc_req q = { "POST", "https://content.dropboxapi.com/2/files/download", hdr, NULL, 0, NULL, file, BIG_SIZE + 4096, file ? progress_cb : NULL, NULL };
    uint32_t t0 = now_ms();
    int rc = run(label, &q, &r, 0);
    if (ms_out) *ms_out = now_ms() - t0;
    if (rc != 0 || r.status != 200) {
        if (rc == 0 && !file) plog("      the server said: %.90s", r.body ? (const char *)r.body : "");
        vc_free(&r);
        return 0;
    }
    if (!file) { *mem = r.body; *mem_len = r.len; r.body = NULL; }
    vc_free(&r);
    return 1;
}

static void speed(const char *what, size_t bytes, uint32_t ms)
{
    plog("      %s: %u KiB in %u ms = %u KiB/s", what, (unsigned)(bytes / 1024), (unsigned)ms, ms ? (unsigned)((uint64_t)bytes * 1000 / 1024 / ms) : 0u);
}

static int sha_file(const char *path, uint8_t out[32], size_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    sx_sha256 h;
    sx_sha256_init(&h);
    static uint8_t buf[32768];
    size_t n, total = 0;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) { sx_sha256_update(&h, buf, n); total += n; }
    fclose(f);
    sx_sha256_final(&h, out);
    *size = total;
    return 0;
}

static int make_big_file(const char *path, uint8_t want[32])
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    sx_sha256 h;
    sx_sha256_init(&h);
    static uint8_t buf[65536];
    uint32_t x = 2463534242u;
    for (size_t done = 0; done < BIG_SIZE; done += sizeof buf) {
        for (size_t i = 0; i < sizeof buf; i++) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; buf[i] = (uint8_t)x; }
        sx_sha256_update(&h, buf, sizeof buf);
        if (fwrite(buf, 1, sizeof buf, f) != sizeof buf) { fclose(f); return -1; }
    }
    fclose(f);
    sx_sha256_final(&h, want);
    return 0;
}

static void phase_b(int *res)
{
    sx_kv *kv = sx_kv_new();
    sx_kv_load(kv, INI_PATH);
    const char *key = sx_kv_get(kv, "app_key"), *rt = sx_kv_get(kv, "refresh_token");
    if (!key || !rt || !key[0] || !rt[0]) {
        plog("No dropbox.ini (or it lacks app_key / refresh_token): skipping the Dropbox calls.");
        plog("Make it with tools/dropbox_setup.html and put it in %s", INI_PATH);
        sx_kv_free(kv);
        return;
    }
    plog("dropbox.ini found: app key %s, refresh token %u characters", key, (unsigned)strlen(rt));

    /* 1. a fresh access token from the refresh token */
    static char body[1200], ekey[200], ert[800];
    url_encode(key, ekey, sizeof ekey);
    url_encode(rt, ert, sizeof ert);
    snprintf(body, sizeof body, "grant_type=refresh_token&refresh_token=%s&client_id=%s", ert, ekey);
    const char *form[] = { "Content-Type", "application/x-www-form-urlencoded", NULL };
    vc_req tq = { "POST", "https://api.dropboxapi.com/oauth2/token", form, body, strlen(body), NULL, NULL, 16384, NULL, NULL };
    vc_resp r;
    char tok[2000];
    int rc = run("refresh the access token", &tq, &r, 0);
    sx_kv_free(kv);
    if (rc != 0) { vc_free(&r); return; }
    char scope[300] = "";
    int64_t expires = 0;
    if (r.status == 200 && sx_json_get_string((const char *)r.body, r.len, "access_token", tok, sizeof tok) == 0) {
        sx_json_get_string((const char *)r.body, r.len, "scope", scope, sizeof scope);
        sx_json_get_int((const char *)r.body, r.len, "expires_in", &expires);
        plog("      got an access token (%u characters), valid %d s", (unsigned)strlen(tok), (int)expires);
        plog("      rights: %.100s", scope);
        res[1] = 1;
    } else {
        char sum[160] = "";
        sx_json_get_string((const char *)r.body, r.len, "error_description", sum, sizeof sum);
        plog("      refused (HTTP %d): %.100s", r.status, sum[0] ? sum : (const char *)r.body);
    }
    vc_free(&r);
    if (!res[1]) return;
    snprintf(g_bearer, sizeof g_bearer, "Bearer %s", tok);
    memset(tok, 0, sizeof tok);

    /* 2. whose Dropbox is it (a POST with no body and no Content-Type) */
    const char *auth_only[] = { "Authorization", g_bearer, "Content-Type", "", NULL };
    vc_req aq = { "POST", "https://api.dropboxapi.com/2/users/get_current_account", auth_only, NULL, 0, NULL, NULL, 16384, NULL, NULL };
    rc = run("account", &aq, &r, 0);
    if (rc == 0 && r.status == 200) {
        char nm[100] = "";
        sx_json_get_string((const char *)r.body, r.len, "display_name", nm, sizeof nm);
        plog("      connected as: %s", nm);
        res[2] = 1;
    } else if (rc == 0) plog("      the server said: %.100s", (const char *)r.body);
    vc_free(&r);

    /* 3. the app folder (path "" = its root) */
    rc = api_json("list the app folder", "https://api.dropboxapi.com/2/files/list_folder", "{\"path\":\"\"}", &r, 0);
    if (rc == 0 && r.status == 200) {
        plog("      %u entries in the app folder", (unsigned)sx_json_count_key((const char *)r.body, r.len, ".tag"));
        res[3] = 1;
    } else if (rc == 0) plog("      the server said: %.100s", (const char *)r.body);
    vc_free(&r);

    /* 4. a small file from memory, there and back */
    static const char hello[] = "hello from Save SyncAD\n";
    uint8_t *got = NULL;
    size_t gn = 0;
    uint32_t ms;
    if (upload("/probe/hello.txt", hello, sizeof hello - 1, NULL, &ms) && download("/probe/hello.txt", NULL, &got, &gn, &ms)) {
        if (gn == sizeof hello - 1 && memcmp(got, hello, gn) == 0) { plog("      the small file came back identical"); res[4] = 1; }
        else plog("      MISMATCH: sent %u bytes, got %u", (unsigned)(sizeof hello - 1), (unsigned)gn);
    }
    free(got);

    /* 5. 3 MiB streamed from and to the memory card: speed, and an SHA-256 check */
    uint8_t want[32], have[32];
    size_t sz = 0;
    uint32_t up_ms = 0, down_ms = 0;
    if (make_big_file(BIG_PATH, want) != 0) plog("      could not create the test file on the memory card");
    else if (upload("/probe/big.bin", NULL, 0, BIG_PATH, &up_ms)) {
        speed("upload", BIG_SIZE, up_ms);
        if (download("/probe/big.bin", BIG_DL_PATH, NULL, NULL, &down_ms)) {
            if (sha_file(BIG_DL_PATH, have, &sz) == 0) {
                speed("download", sz, down_ms);
                if (sz == BIG_SIZE && memcmp(want, have, 32) == 0) { plog("      the 3 MiB file came back identical (SHA-256)"); res[5] = 1; }
                else plog("      MISMATCH: sent %u bytes, got %u", (unsigned)BIG_SIZE, (unsigned)sz);
            }
        }
    }
    remove(BIG_PATH);
    remove(BIG_DL_PATH);

    /* 6. clean up */
    rc = api_json("delete the probe folder", "https://api.dropboxapi.com/2/files/delete_v2", "{\"path\":\"/probe\"}", &r, 0);
    if (rc == 0 && r.status == 200) res[6] = 1;
    vc_free(&r);
    memset(g_bearer, 0, sizeof g_bearer);
}

static int worker(SceSize args, void *argp)
{
    (void)args; (void)argp;
    SceDateTime d;
    sceRtcGetCurrentClockLocalTime(&d);
    plog("=== Dropbox probe (libcurl). Console date: %04d-%02d-%02d %02d:%02d (a wrong date breaks HTTPS) ===", d.year, d.month, d.day, d.hour, d.minute);

    int rc = sceSysmoduleLoadModule(SCE_SYSMODULE_NET);
    plog("sysmodule NET -> 0x%08x", (unsigned)rc);
    SceNetInitParam p;
    p.memory = g_net_memory; p.size = sizeof g_net_memory; p.flags = 0;
    rc = sceNetInit(&p);
    plog("sceNetInit -> 0x%08x", (unsigned)rc);
    rc = sceNetCtlInit();
    plog("sceNetCtlInit -> 0x%08x", (unsigned)rc);
    int st = -1;
    rc = sceNetCtlInetGetState(&st);
    plog("Wi-Fi state: %d (rc 0x%08x). It must be connected to your router (not Ad-Hoc).", st, (unsigned)rc);

    FILE *ca = fopen(CACERT, "rb");
    long ca_size = -1;
    if (ca) { fseek(ca, 0, SEEK_END); ca_size = ftell(ca); fclose(ca); }
    plog("certificate list %s: %ld bytes%s", CACERT, ca_size, ca_size > 0 ? "" : " (MISSING: HTTPS cannot be verified)");

    OPENSSL_init_ssl(0, NULL);
    plog("OpenSSL: %s", OPENSSL_VERSION_TEXT);
    plog("--- C. the certificate list, checked by OpenSSL itself ---");
    const char *ca_use = CACERT;
    int all_parsed = 0;
    int file_ok = ca_selftest(CACERT, &all_parsed);
    if (!file_ok && !all_parsed) {
        plog("The full list does not load: trying the short list of common roots.");
        int small_parsed = 0;
        int small_ok = ca_selftest(CACERT_SMALL, &small_parsed);
        if (small_ok || small_parsed) { ca_use = CACERT_SMALL; plog("Using the SHORT list for the HTTPS tests."); }
        else plog("The short list does not load either.");
    } else if (!file_ok) plog("The file load fails but every certificate parses: libcurl gets the list from memory instead.");
    else plog("The full list loads fine.");

    if (vc_init(ca_use, plog) != 0) { plog("libcurl could not start: stopping."); g_done = 1; return sceKernelExitDeleteThread(0); }

    int res[7] = { 0 };          /* 0 TLS/Dropbox hosts, 1 token, 2 account, 3 list, 4 small, 5 big, 6 delete */
    int t_ok[3] = { 0 };
    plog("--- T. ordinary sites ---");
    phase_t(t_ok);
    plog("--- A. the Dropbox servers ---");
    int fails = phase_a();
    if (fails == 0) { res[0] = 1; plog("HTTPS verdict: Dropbox answers over our own TLS."); }
    else if (t_ok[1] || t_ok[2]) plog("HTTPS verdict: other sites work but Dropbox does not: see the lines above.");
    else if (t_ok[0]) plog("HTTPS verdict: plain HTTP works, HTTPS does not: see the curl error text above (TLS / certificates).");
    else plog("HTTPS verdict: not even plain HTTP works: a network problem.");
    if (res[0]) { plog("--- B. the Dropbox calls ---"); phase_b(res); }

    plog("=== SUMMARY: https %s | token %s | account %s | list %s | small file %s | 3 MiB streamed %s | delete %s ===",
         res[0] ? "OK" : "FAIL", res[1] ? "OK" : "-", res[2] ? "OK" : "-", res[3] ? "OK" : "-", res[4] ? "OK" : "-", res[5] ? "OK" : "-", res[6] ? "OK" : "-");
    plog("Done. Send dbprobe.log. Start = exit");
    g_done = 1;
    return sceKernelExitDeleteThread(0);
}

int main(void)
{
    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir(DIR_PATH, 0777);
    g_logfile = fopen(LOG_PATH, "a");
    g_mtx = sceKernelCreateMutex("log", 0, 0, NULL);
    vita2d_init();
    vita2d_set_clear_color((unsigned)RGBA8(0, 0, 0, 255));
    vita2d_pgf *font = vita2d_load_default_pgf();

    SceUID th = sceKernelCreateThread("probe", worker, 0x40, 0x80000, 0, 0, NULL);
    if (th >= 0) sceKernelStartThread(th, 0, NULL);
    else plog("could not start the worker thread");

    for (;;) {
        SceCtrlData pad;
        sceCtrlPeekBufferPositive(0, &pad, 1);
        if (pad.buttons & SCE_CTRL_START) break;
        vita2d_start_drawing();
        vita2d_clear_screen();
        vita2d_pgf_draw_text(font, 10, 24, (unsigned)RGBA8(255, 255, 0, 255), 1.0f, g_done ? "Dropbox probe: done (Start = exit)" : "Dropbox probe: running...");
        unsigned total = g_nlines, first = total > LOG_LINES ? total - LOG_LINES : 0;
        int y = 52;
        sceKernelLockMutex(g_mtx, 1, NULL);
        for (unsigned i = first; i < total; i++, y += 18)
            vita2d_pgf_draw_text(font, 10, y, (unsigned)RGBA8(255, 255, 255, 255), 0.62f, g_lines[i % LOG_LINES]);
        sceKernelUnlockMutex(g_mtx, 1);
        vita2d_end_drawing();
        vita2d_swap_buffers();
    }
    if (g_logfile) fclose(g_logfile);
    vita2d_free_pgf(font);
    vita2d_fini();
    sceKernelExitProcess(0);
    return 0;
}
