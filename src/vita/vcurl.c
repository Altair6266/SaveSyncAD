// SPDX-License-Identifier: GPL-3.0-or-later
#include "vcurl.h"

#include <curl/curl.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(VC_ERR_ABORTED == CURLE_ABORTED_BY_CALLBACK, "VC_ERR_ABORTED must match libcurl");

static int g_inited;
/* Calls are serialized by the app's Dropbox worker. Reset options after each call,
 * retaining libcurl's connection, DNS and TLS session caches. */
static CURL *g_easy;
static char g_cacert[256];
static uint8_t *g_ca_blob;          /* the certificate list, kept in memory and given to curl as a blob */
static size_t g_ca_len;
static vc_log_fn g_log;
#define LOG(...) do { if (g_log) g_log(__VA_ARGS__); } while (0)

int vc_init(const char *cacert_path, vc_log_fn log)
{
    g_log = log;
    if (g_inited) return 0;
    snprintf(g_cacert, sizeof g_cacert, "%s", cacert_path ? cacert_path : "");
    if (g_cacert[0]) {                                  /* a blob is more forgiving than a file: one odd certificate does not sink the list */
        FILE *f = fopen(g_cacert, "rb");
        if (f && fseek(f, 0, SEEK_END) == 0) {
            long n = ftell(f);
            if (n > 0 && n < 4 * 1024 * 1024 && fseek(f, 0, SEEK_SET) == 0) {
                uint8_t *b = malloc((size_t)n);
                if (b && fread(b, 1, (size_t)n, f) == (size_t)n) { g_ca_blob = b; g_ca_len = (size_t)n; }
                else free(b);
            }
        }
        if (f) fclose(f);
        LOG("certificate list %s: %s (%u bytes)", g_cacert, g_ca_blob ? "loaded into memory, used as a blob" : "could not be read into memory, will use the file path", (unsigned)g_ca_len);
    }
    CURLcode rc = curl_global_init(CURL_GLOBAL_DEFAULT);
    LOG("curl_global_init -> %d", (int)rc);
    if (rc != CURLE_OK) return (int)rc;
    curl_version_info_data *vi = curl_version_info(CURLVERSION_NOW);
    if (vi) {
        LOG("libcurl %s, TLS backend: %s, SSL feature %s", vi->version ? vi->version : "?", vi->ssl_version ? vi->ssl_version : "NONE",
            (vi->features & CURL_VERSION_SSL) ? "yes" : "NO");
        if (vi->protocols) {
            int https = 0;
            for (const char *const *p = vi->protocols; *p; p++) if (!strcmp(*p, "https")) https = 1;
            LOG("https supported: %s", https ? "yes" : "NO");
        }
    }
    g_inited = 1;
    return 0;
}

void vc_term(void)
{
    vc_disconnect();
    if (g_inited) curl_global_cleanup();
    free(g_ca_blob);
    g_ca_blob = NULL; g_ca_len = 0;
    g_inited = 0;
}

void vc_disconnect(void)
{
    if (g_easy) curl_easy_cleanup(g_easy);
    g_easy = NULL;
}

void vc_free(vc_resp *r) { if (r) { free(r->body); r->body = NULL; r->len = 0; } }

typedef struct {
    uint8_t *buf; size_t len, cap, max; int truncated, nomem;
    FILE *out, *in;
    int write_failed;
    vc_progress_fn progress; void *user; int aborted;
} ctx_t;

static size_t on_write_mem(char *ptr, size_t size, size_t nmemb, void *ud)
{
    ctx_t *c = ud;
    size_t n = size * nmemb;
    size_t take = n;
    if (c->len + take > c->max) { take = c->max - c->len; c->truncated = 1; }
    if (take && c->len + take + 1 > c->cap) {
        size_t nc = c->cap ? c->cap : 8192;
        while (nc < c->len + take + 1) nc *= 2;
        uint8_t *nb = realloc(c->buf, nc);
        if (!nb) { c->nomem = 1; return 0; }
        c->buf = nb; c->cap = nc;
    }
    if (take) { memcpy(c->buf + c->len, ptr, take); c->len += take; }
    return c->truncated ? 0 : n;                     /* returning less stops the transfer: we have what we want */
}

static size_t on_write_file(char *ptr, size_t size, size_t nmemb, void *ud)
{
    ctx_t *c = ud;
    size_t n = fwrite(ptr, size, nmemb, c->out);
    if (n != nmemb) c->write_failed = 1;
    return n * size;
}

static size_t on_read_file(char *ptr, size_t size, size_t nmemb, void *ud)
{
    ctx_t *c = ud;
    return fread(ptr, size, nmemb, c->in);
}

static int on_progress(void *ud, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal, curl_off_t ulnow)
{
    ctx_t *c = ud;
    if (!c->progress) return 0;
    int stop = ulnow > 0 || ultotal > 0 ? c->progress((uint64_t)ulnow, (uint64_t)ultotal, c->user)
                                        : c->progress((uint64_t)dlnow, (uint64_t)dltotal, c->user);
    if (stop) c->aborted = 1;
    return stop ? 1 : 0;
}

static int header_ok(const char *s) { for (; *s; s++) if (*s == '\r' || *s == '\n' || *s == 0) return 0; return 1; }

static size_t on_header(char *ptr, size_t size, size_t nmemb, void *ud)
{
    vc_resp *r = ud;
    size_t n = size * nmemb;
    const char key[] = "dropbox-api-result:";
    if (n >= 5 && !memcmp(ptr, "HTTP/", 5)) r->api_result[0] = 0;
    if (n >= sizeof key - 1) {
        size_t i;
        for (i = 0; i < sizeof key - 1; i++) {
            unsigned char ch = (unsigned char)ptr[i];
            if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
            if (ch != (unsigned char)key[i]) break;
        }
        if (i == sizeof key - 1) {
            size_t end = n;
            while (i < end && (ptr[i] == ' ' || ptr[i] == '\t')) i++;
            while (end > i && (ptr[end - 1] == '\r' || ptr[end - 1] == '\n')) end--;
            if (end - i >= sizeof r->api_result) return 0;
            memcpy(r->api_result, ptr + i, end - i);
            r->api_result[end - i] = 0;
        }
    }
    return n;
}

int vc_perform(const vc_req *rq, vc_resp *out)
{
    memset(out, 0, sizeof *out);
    if (!g_inited) { out->err = CURLE_FAILED_INIT; snprintf(out->errmsg, sizeof out->errmsg, "vc_init was not called"); return out->err; }
    int is_post = rq->method && !strcmp(rq->method, "POST");
    if (!rq->method || (strcmp(rq->method, "GET") && !is_post) || !rq->url) { out->err = CURLE_BAD_FUNCTION_ARGUMENT; return out->err; }

    ctx_t c;
    memset(&c, 0, sizeof c);
    c.max = rq->max_resp ? rq->max_resp : 1024 * 1024;
    c.progress = rq->progress; c.user = rq->user;
    int rc_out = 0;
    struct curl_slist *hl = NULL;
    uint64_t up_size = 0;
    if (!g_easy) g_easy = curl_easy_init();
    CURL *h = g_easy;
    char errbuf[CURL_ERROR_SIZE];
    errbuf[0] = 0;
    if (!h) { out->err = CURLE_FAILED_INIT; return out->err; }

    if (rq->upload_path) {
        c.in = fopen(rq->upload_path, "rb");
        if (!c.in || fseek(c.in, 0, SEEK_END) != 0) { out->err = CURLE_READ_ERROR; snprintf(out->errmsg, sizeof out->errmsg, "cannot open the upload file"); rc_out = out->err; goto done; }
        long sz = ftell(c.in);
        if (sz < 0) { out->err = CURLE_READ_ERROR; rc_out = out->err; goto done; }
        up_size = (uint64_t)sz;
        fseek(c.in, 0, SEEK_SET);
    }
    if (rq->download_path) {
        c.out = fopen(rq->download_path, "wb");
        if (!c.out) { out->err = CURLE_WRITE_ERROR; snprintf(out->errmsg, sizeof out->errmsg, "cannot create the download file"); rc_out = out->err; goto done; }
    }

    for (size_t i = 0; rq->headers && rq->headers[i]; i += 2) {
        char line[2600];
        if (!rq->headers[i + 1] || !header_ok(rq->headers[i]) || !header_ok(rq->headers[i + 1]) || !*rq->headers[i]) {
            out->err = CURLE_BAD_FUNCTION_ARGUMENT; snprintf(out->errmsg, sizeof out->errmsg, "bad header"); rc_out = out->err; goto done;
        }
        if (snprintf(line, sizeof line, *rq->headers[i + 1] ? "%s: %s" : "%s:", rq->headers[i], rq->headers[i + 1]) >= (int)sizeof line) {
            out->err = CURLE_BAD_FUNCTION_ARGUMENT; snprintf(out->errmsg, sizeof out->errmsg, "header too long"); rc_out = out->err; goto done;
        }
        hl = curl_slist_append(hl, line);
    }
    hl = curl_slist_append(hl, "Expect:");                      /* no "100-continue" round trip */

    curl_easy_setopt(h, CURLOPT_URL, rq->url);
    curl_easy_setopt(h, CURLOPT_HTTPHEADER, hl);
    curl_easy_setopt(h, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(h, CURLOPT_HEADERDATA, out);
    curl_easy_setopt(h, CURLOPT_USERAGENT, "SaveSyncAD");
    curl_easy_setopt(h, CURLOPT_ERRORBUFFER, errbuf);
    curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 20L);
    curl_easy_setopt(h, CURLOPT_LOW_SPEED_LIMIT, 1L);           /* give up when nothing moves for 40 s */
    curl_easy_setopt(h, CURLOPT_LOW_SPEED_TIME, 40L);
    curl_easy_setopt(h, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(h, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(h, CURLOPT_SSLVERSION, (long)CURL_SSLVERSION_TLSv1_2);
    if (g_ca_blob) {
        struct curl_blob blob;
        blob.data = g_ca_blob; blob.len = g_ca_len; blob.flags = CURL_BLOB_NOCOPY;
        curl_easy_setopt(h, CURLOPT_CAINFO_BLOB, &blob);
    } else if (g_cacert[0]) {
        curl_easy_setopt(h, CURLOPT_CAINFO, g_cacert);
    }

    if (is_post) {
        curl_easy_setopt(h, CURLOPT_POST, 1L);
        if (c.in) {
            curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)up_size);
            curl_easy_setopt(h, CURLOPT_READFUNCTION, on_read_file);
            curl_easy_setopt(h, CURLOPT_READDATA, &c);
        } else {
            curl_easy_setopt(h, CURLOPT_POSTFIELDS, rq->body_len ? (const char *)rq->body : "");
            curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)rq->body_len);
        }
    }
    curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, c.out ? on_write_file : on_write_mem);
    curl_easy_setopt(h, CURLOPT_WRITEDATA, &c);
    if (rq->progress) {
        curl_easy_setopt(h, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(h, CURLOPT_XFERINFOFUNCTION, on_progress);
        curl_easy_setopt(h, CURLOPT_XFERINFODATA, &c);
    }

    CURLcode res = curl_easy_perform(h);
    long code = 0, vr = 0;
    curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_getinfo(h, CURLINFO_SSL_VERIFYRESULT, &vr);
    long connects = 0;
    double elapsed = 0, tls = 0;
    curl_easy_getinfo(h, CURLINFO_NUM_CONNECTS, &connects);
    curl_easy_getinfo(h, CURLINFO_TOTAL_TIME, &elapsed);
    curl_easy_getinfo(h, CURLINFO_APPCONNECT_TIME, &tls);
    LOG("https: status=%ld curl=%d new_connections=%ld total_ms=%.0f tls_ms=%.0f", code, (int)res, connects, elapsed * 1000, tls * 1000);
    out->status = (int)code;
    out->verify_result = vr;
    if (res == CURLE_WRITE_ERROR && c.truncated && !c.nomem) res = CURLE_OK;      /* we stopped it on purpose */
    if (res == CURLE_OK && c.write_failed) res = CURLE_WRITE_ERROR;
    if (res != CURLE_OK) {
        out->err = (int)res;
        snprintf(out->errmsg, sizeof out->errmsg, "%s", errbuf[0] ? errbuf : curl_easy_strerror(res));
        if (c.aborted) snprintf(out->errmsg, sizeof out->errmsg, "aborted by the caller");
        rc_out = out->err;
    } else if (!c.out) {
        if (!c.buf) c.buf = malloc(1);
        if (!c.buf) { out->err = CURLE_OUT_OF_MEMORY; rc_out = out->err; goto done; }
        c.buf[c.len] = 0;
        out->body = c.buf; out->len = c.len; out->truncated = c.truncated;
        c.buf = NULL;
    }
done:
    /* Drop stack pointers, headers and callbacks before releasing their storage.
     * curl_easy_reset preserves the connection cache. */
    curl_easy_reset(h);
    if (c.in) fclose(c.in);
    if (c.out && fclose(c.out) != 0 && rc_out == 0) { out->err = CURLE_WRITE_ERROR; rc_out = out->err; }
    free(c.buf);
    if (hl) curl_slist_free_all(hl);
    return rc_out;
}
