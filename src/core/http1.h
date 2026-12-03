// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * A small HTTP/1.1 client that runs over any byte stream: a TLS connection (our own
 * TLS, see docs/DROPBOX.md) or a plain socket. It sends one request with
 * "Connection: close" and reads the whole answer into memory.
 *
 * The answer comes from the network, so it is treated as hostile: header and body sizes
 * are limited, Content-Length and chunk sizes are validated (no overflow, no negative or
 * conflicting values), chunked bodies are decoded, and a body that ends early is an error.
 * Request parts that could smuggle extra requests (CR / LF in a path, host or header) are refused.
 */
#ifndef SX_HTTP1_H
#define SX_HTTP1_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
    int (*read)(void *ctx, void *buf, size_t n);          /* bytes read (>0), 0 = the peer closed, <0 = error */
    int (*write)(void *ctx, const void *buf, size_t n);   /* all n bytes written: 0, else <0 */
    void *ctx;
} sx_stream;

typedef struct {
    int status;
    uint8_t *body;         /* NUL-terminated, len bytes; free with sx_http1_free */
    size_t len;
    int truncated;         /* the body was longer than max_resp (the rest was not read) */
} sx_http_resp;

#define SX_HTTP1_MAX_HEADER 16384

/* headers: name, value, name, value, ..., NULL. Content-Length is added for a body (and for POST/PUT).
 * Returns 0, or an SX_ERR_* (SX_ERR_PROTO: bad answer or bad request parts; SX_ERR_IO: stream failure;
 * SX_ERR_LIMIT: headers too big). */
int sx_http1_request(sx_stream *s, const char *host, const char *method, const char *path,
                     const char *const *headers, const void *body, size_t body_len, size_t max_resp,
                     sx_http_resp *out);
void sx_http1_free(sx_http_resp *r);

#endif
