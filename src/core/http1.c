// SPDX-License-Identifier: GPL-3.0-or-later
#include "http1.h"
#include "proto.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define MAX_LINE 1024

typedef struct { sx_stream *s; uint8_t buf[4096]; size_t pos, end; } rdr;

/* 1 byte, 0 on EOF, <0 on error */
static int get_byte(rdr *r, uint8_t *c)
{
    if (r->pos == r->end) {
        int n = r->s->read(r->s->ctx, r->buf, sizeof r->buf);
        if (n <= 0) return n;
        if ((size_t)n > sizeof r->buf) return -1;
        r->pos = 0; r->end = (size_t)n;
    }
    *c = r->buf[r->pos++];
    return 1;
}

/* up to n bytes into out: >0 count, 0 EOF, <0 error */
static int get_some(rdr *r, uint8_t *out, size_t n)
{
    if (r->pos == r->end) {
        int k = r->s->read(r->s->ctx, r->buf, sizeof r->buf);
        if (k <= 0) return k;
        if ((size_t)k > sizeof r->buf) return -1;
        r->pos = 0; r->end = (size_t)k;
    }
    size_t take = r->end - r->pos < n ? r->end - r->pos : n;
    memcpy(out, r->buf + r->pos, take);
    r->pos += take;
    return (int)take;
}

/* A line ending in CRLF (the CRLF is removed). SX_OK, or an error; lines longer than cap are refused. */
static int get_line(rdr *r, char *line, size_t cap)
{
    size_t n = 0;
    for (;;) {
        uint8_t c;
        int k = get_byte(r, &c);
        if (k == 0) return SX_ERR_PROTO;                     /* the stream ended inside a line */
        if (k < 0) return SX_ERR_IO;
        if (c == '\n') {
            if (n == 0 || line[n - 1] != '\r') return SX_ERR_PROTO;   /* a bare LF: refuse */
            line[n - 1] = 0;
            return SX_OK;
        }
        if (c == 0) return SX_ERR_PROTO;
        if (n + 1 >= cap) return SX_ERR_LIMIT;
        line[n++] = (char)c;
    }
}

/* ---------------- request ---------------- */

static int token_ok(const char *s)
{
    if (!*s) return 0;
    for (; *s; s++) if (!isalnum((unsigned char)*s) && !strchr("!#$%&'*+-.^_`|~", *s)) return 0;
    return 1;
}
static int value_ok(const char *s) { for (; *s; s++) if ((unsigned char)*s < 0x20 && *s != '\t') return 0; else if (*s == 0x7f) return 0; return 1; }
static int host_ok(const char *h)
{
    if (!*h || strlen(h) > 253) return 0;
    for (; *h; h++) if (!isalnum((unsigned char)*h) && *h != '.' && *h != '-' && *h != ':') return 0;
    return 1;
}
static int path_ok(const char *p)
{
    if (*p != '/') return 0;
    for (; *p; p++) if ((unsigned char)*p <= 0x20 || *p == 0x7f) return 0;       /* no spaces, no control characters */
    return 1;
}

typedef struct { char *p; size_t n, cap; int fail; } sbuf;
static void sput(sbuf *b, const char *s, size_t n)
{
    if (b->fail) return;
    if (b->n + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 512;
        while (nc < b->n + n + 1) nc *= 2;
        char *np = realloc(b->p, nc);
        if (!np) { b->fail = 1; return; }
        b->p = np; b->cap = nc;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}
static void sputs(sbuf *b, const char *s) { sput(b, s, strlen(s)); }

/* ---------------- response ---------------- */

static int parse_status(const char *line, int *status)
{
    if (strncmp(line, "HTTP/1.", 7) != 0 || (line[7] != '0' && line[7] != '1') || line[8] != ' ') return SX_ERR_PROTO;
    if (!isdigit((unsigned char)line[9]) || !isdigit((unsigned char)line[10]) || !isdigit((unsigned char)line[11])) return SX_ERR_PROTO;
    if (line[12] != 0 && line[12] != ' ') return SX_ERR_PROTO;
    int s = (line[9] - '0') * 100 + (line[10] - '0') * 10 + (line[11] - '0');
    if (s < 100 || s > 599) return SX_ERR_PROTO;
    *status = s;
    return SX_OK;
}

static int parse_u64(const char *s, uint64_t *out)
{
    if (!*s) return -1;
    uint64_t v = 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return -1;
        if (v > (UINT64_MAX - 9) / 10) return -1;
        v = v * 10 + (uint64_t)(*s - '0');
    }
    *out = v;
    return 0;
}

typedef struct { uint8_t *p; size_t n, cap, max; int truncated; int fail; } body;

/* append n bytes, honouring the limit; returns 1 to go on reading, 0 when the limit was reached */
static int body_add(body *b, const uint8_t *d, size_t n)
{
    if (b->n + n > b->max) { n = b->max - b->n; b->truncated = 1; }
    if (b->n + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap : 4096;
        while (nc < b->n + n + 1) nc *= 2;
        uint8_t *np = realloc(b->p, nc);
        if (!np) { b->fail = 1; return 0; }
        b->p = np; b->cap = nc;
    }
    if (n) memcpy(b->p + b->n, d, n);
    b->n += n;
    return !b->truncated;
}

int sx_http1_request(sx_stream *s, const char *host, const char *method, const char *path,
                     const char *const *headers, const void *body_in, size_t body_len, size_t max_resp,
                     sx_http_resp *out)
{
    memset(out, 0, sizeof *out);
    if (!host_ok(host) || !token_ok(method) || !path_ok(path)) return SX_ERR_PROTO;
    for (size_t i = 0; headers && headers[i]; i += 2) {
        if (!headers[i + 1] || !token_ok(headers[i]) || !value_ok(headers[i + 1])) return SX_ERR_PROTO;
        if (!strcasecmp(headers[i], "Content-Length") || !strcasecmp(headers[i], "Host") || !strcasecmp(headers[i], "Connection") ||
            !strcasecmp(headers[i], "Transfer-Encoding")) return SX_ERR_PROTO;        /* we set these ourselves */
    }

    sbuf rq = { 0 };
    char num[32];
    sputs(&rq, method); sputs(&rq, " "); sputs(&rq, path); sputs(&rq, " HTTP/1.1\r\nHost: "); sputs(&rq, host);
    sputs(&rq, "\r\nConnection: close\r\nUser-Agent: SaveSyncAD\r\n");
    for (size_t i = 0; headers && headers[i]; i += 2) { sputs(&rq, headers[i]); sputs(&rq, ": "); sputs(&rq, headers[i + 1]); sputs(&rq, "\r\n"); }
    if (body_len || !strcmp(method, "POST") || !strcmp(method, "PUT")) {
        snprintf(num, sizeof num, "%zu", body_len);
        sputs(&rq, "Content-Length: "); sputs(&rq, num); sputs(&rq, "\r\n");
    }
    sputs(&rq, "\r\n");
    if (rq.fail) { free(rq.p); return SX_ERR_NOMEM; }
    int rc = s->write(s->ctx, rq.p, rq.n);
    free(rq.p);
    if (rc < 0) return SX_ERR_IO;
    if (body_len && s->write(s->ctx, body_in, body_len) < 0) return SX_ERR_IO;

    rdr *r = calloc(1, sizeof *r);
    if (!r) return SX_ERR_NOMEM;
    r->s = s;
    char line[MAX_LINE];
    size_t header_bytes = 0;
    int status = 0, have_cl = 0, chunked = 0;
    uint64_t cl = 0;

    /* skip interim 1xx answers (they have no body) until the real one */
    for (;;) {
        if ((rc = get_line(r, line, sizeof line))) goto fail;
        if ((rc = parse_status(line, &status))) goto fail;
        have_cl = 0; chunked = 0; cl = 0;
        for (;;) {
            if ((rc = get_line(r, line, sizeof line))) goto fail;
            header_bytes += strlen(line) + 2;
            if (header_bytes > SX_HTTP1_MAX_HEADER) { rc = SX_ERR_LIMIT; goto fail; }
            if (!line[0]) break;
            char *colon = strchr(line, ':');
            if (!colon || colon == line) { rc = SX_ERR_PROTO; goto fail; }
            *colon = 0;
            char *val = colon + 1;
            while (*val == ' ' || *val == '\t') val++;
            for (char *e = val + strlen(val); e > val && (e[-1] == ' ' || e[-1] == '\t'); ) *--e = 0;
            if (!token_ok(line)) { rc = SX_ERR_PROTO; goto fail; }
            if (!strcasecmp(line, "Content-Length")) {
                uint64_t v;
                if (parse_u64(val, &v) != 0) { rc = SX_ERR_PROTO; goto fail; }
                if (have_cl && v != cl) { rc = SX_ERR_PROTO; goto fail; }          /* two different lengths: refuse */
                have_cl = 1; cl = v;
            } else if (!strcasecmp(line, "Transfer-Encoding")) {
                const char *c = strcasestr(val, "chunked");
                if (c && strlen(c) == 7) chunked = 1;                              /* "chunked" must be the last coding */
                else if (strcasecmp(val, "identity") != 0) { rc = SX_ERR_PROTO; goto fail; }
            }
        }
        if (status >= 100 && status < 200 && status != 101) { header_bytes = 0; continue; }
        break;
    }

    body b = { 0 };
    b.max = max_resp;
    int no_body = !strcmp(method, "HEAD") || status == 204 || status == 304 || (status >= 100 && status < 200);
    if (!no_body && chunked) {
        for (;;) {
            if ((rc = get_line(r, line, sizeof line))) goto fail_body;
            char *semi = strchr(line, ';');
            if (semi) *semi = 0;
            uint64_t size = 0;
            size_t nd = 0;
            for (const char *c = line; *c; c++, nd++) {
                int h = isdigit((unsigned char)*c) ? *c - '0' : (*c >= 'a' && *c <= 'f') ? *c - 'a' + 10 : (*c >= 'A' && *c <= 'F') ? *c - 'A' + 10 : -1;
                if (h < 0 || nd >= 16) { rc = SX_ERR_PROTO; goto fail_body; }
                size = size * 16 + (uint64_t)h;
            }
            if (nd == 0) { rc = SX_ERR_PROTO; goto fail_body; }
            if (size == 0) {                                                       /* last chunk: skip the trailers */
                for (size_t guard = 0; guard < 64; guard++) {
                    if ((rc = get_line(r, line, sizeof line))) goto fail_body;
                    if (!line[0]) break;
                }
                break;
            }
            while (size > 0) {
                uint8_t tmp[4096];
                int k = get_some(r, tmp, size < sizeof tmp ? (size_t)size : sizeof tmp);
                if (k == 0) { rc = SX_ERR_PROTO; goto fail_body; }                 /* the body ended early */
                if (k < 0) { rc = SX_ERR_IO; goto fail_body; }
                size -= (uint64_t)k;
                if (!body_add(&b, tmp, (size_t)k)) { if (b.fail) { rc = SX_ERR_NOMEM; goto fail_body; } goto body_done; }
            }
            if ((rc = get_line(r, line, sizeof line))) goto fail_body;             /* the CRLF after the chunk */
            if (line[0]) { rc = SX_ERR_PROTO; goto fail_body; }
        }
    } else if (!no_body && have_cl) {
        uint64_t left = cl;
        while (left > 0) {
            uint8_t tmp[4096];
            int k = get_some(r, tmp, left < sizeof tmp ? (size_t)left : sizeof tmp);
            if (k == 0) { rc = SX_ERR_PROTO; goto fail_body; }                     /* fewer bytes than promised */
            if (k < 0) { rc = SX_ERR_IO; goto fail_body; }
            left -= (uint64_t)k;
            if (!body_add(&b, tmp, (size_t)k)) { if (b.fail) { rc = SX_ERR_NOMEM; goto fail_body; } goto body_done; }
        }
    } else if (!no_body) {                                                         /* until the peer closes */
        for (;;) {
            uint8_t tmp[4096];
            int k = get_some(r, tmp, sizeof tmp);
            if (k == 0) break;
            if (k < 0) { rc = SX_ERR_IO; goto fail_body; }
            if (!body_add(&b, tmp, (size_t)k)) { if (b.fail) { rc = SX_ERR_NOMEM; goto fail_body; } goto body_done; }
        }
    }
body_done:
    if (!b.p) { b.p = malloc(1); if (!b.p) { rc = SX_ERR_NOMEM; goto fail; } }
    b.p[b.n] = 0;
    out->status = status; out->body = b.p; out->len = b.n; out->truncated = b.truncated;
    free(r);
    return SX_OK;
fail_body:
    free(b.p);
fail:
    free(r);
    return rc;
}

void sx_http1_free(sx_http_resp *r) { if (r) { free(r->body); r->body = NULL; r->len = 0; } }
