// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * HTTPS for the Vita through libcurl (built with OpenSSL in the tested vitasdk image): our own TLS, so it does not
 * depend on the console's system SSL (which could not talk to Dropbox, see docs/DROPBOX.md).
 * Certificates are checked against a bundled Mozilla root list (cacert.pem in the VPK, app0:cacert.pem).
 *
 * Bodies can go out of / come into FILES while they are transferred, so a big backup archive never has
 * to fit into memory. Calls must be serialized: one shared easy handle keeps
 * reusable connections across calls. A request needs the network (sceNetInit) to be up.
 */
#ifndef SX_VCURL_H
#define SX_VCURL_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
    int status;            /* HTTP status, valid when vc_perform returned 0 */
    uint8_t *body;         /* NUL-terminated copy of the answer (len bytes) unless it went to a file; free with vc_free */
    size_t len;
    int truncated;         /* the answer was longer than max_resp (the rest was dropped) */
    int err;               /* 0 or the CURLcode */
    char errmsg[200];      /* libcurl's text for the failure (TLS and certificate problems are explained here) */
    long verify_result;    /* the certificate check result (0 = ok) */
    char api_result[2048]; /* Dropbox-API-Result response header (download metadata, including rev) */
} vc_resp;

#define VC_ERR_ABORTED 42      /* vc_resp.err when the progress callback stopped the transfer (CURLE_ABORTED_BY_CALLBACK) */

typedef void (*vc_log_fn)(const char *fmt, ...);
/* Called while a transfer runs; return non-zero to abort it. done/total are the bytes of the file part. */
typedef int (*vc_progress_fn)(uint64_t done, uint64_t total, void *user);

typedef struct {
    const char *method;                 /* "GET" or "POST" */
    const char *url;
    const char *const *headers;         /* name, value, name, value, ..., NULL. An EMPTY value removes a header curl would add
                                           on its own (e.g. {"Content-Type", ""} for a POST without a content type). */
    const void *body; size_t body_len;  /* a body from memory ... */
    const char *upload_path;            /* ... or from this file (then body is ignored) */
    const char *download_path;          /* the answer into this file instead of memory */
    size_t max_resp;                    /* memory answers: limit (0 = 1 MiB) */
    vc_progress_fn progress; void *user;
} vc_req;

int vc_init(const char *cacert_path, vc_log_fn log);   /* 0 ok; logs libcurl's version and its TLS backend */
void vc_term(void);
/* Close cached connections before changing network modes. No call may be in progress. */
void vc_disconnect(void);
/* 0 if an answer was received (any HTTP status), else the CURLcode (also in out->err). */
int vc_perform(const vc_req *rq, vc_resp *out);
void vc_free(vc_resp *r);

#endif
