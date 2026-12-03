// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/core/http1.h"
#include "../src/core/proto.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("  FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

typedef struct {
    const uint8_t *in; size_t in_len, pos;
    uint32_t rng; size_t max_piece;            /* the answer arrives in pieces of 1..max_piece bytes */
    long fail_read_at;                         /* read error once this many bytes were delivered (-1: never) */
    int fail_write;
    uint8_t out[8192]; size_t out_len;
} fake;

static uint32_t rnd(fake *f) { f->rng ^= f->rng << 13; f->rng ^= f->rng >> 17; f->rng ^= f->rng << 5; return f->rng; }

static int f_read(void *c, void *buf, size_t n)
{
    fake *f = c;
    if (f->fail_read_at >= 0 && f->pos >= (size_t)f->fail_read_at) return -1;
    if (f->pos >= f->in_len) return 0;
    size_t piece = 1 + rnd(f) % f->max_piece;
    if (piece > n) piece = n;
    if (piece > f->in_len - f->pos) piece = f->in_len - f->pos;
    memcpy(buf, f->in + f->pos, piece);
    f->pos += piece;
    return (int)piece;
}

static int f_write(void *c, const void *buf, size_t n)
{
    fake *f = c;
    if (f->fail_write) return -1;
    if (f->out_len + n <= sizeof f->out) memcpy(f->out + f->out_len, buf, n);
    f->out_len += n;
    return 0;
}

static void fake_init(fake *f, const char *answer, size_t len, size_t max_piece)
{
    memset(f, 0, sizeof *f);
    f->in = (const uint8_t *)answer; f->in_len = len; f->rng = 2463534242u; f->max_piece = max_piece; f->fail_read_at = -1;
}

#define RUN(ans, piece, ...) ({ fake f; fake_init(&f, ans, sizeof(ans) - 1, piece); sx_stream st = { f_read, f_write, &f }; \
                                int rc_ = sx_http1_request(&st, __VA_ARGS__); rc_; })

static int get(const char *answer, size_t len, size_t piece, size_t max, sx_http_resp *r)
{
    fake f; fake_init(&f, answer, len, piece);
    sx_stream st = { f_read, f_write, &f };
    return sx_http1_request(&st, "api.example.com", "GET", "/x", NULL, NULL, 0, max, r);
}
#define GET(ans, piece, max, r) get(ans, sizeof(ans) - 1, piece, max, r)

static void test_basic(void)
{
    printf("a normal exchange\n");
    fake f; sx_http_resp r;
    const char ans[] = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 17\r\nX-Other:   spaced  \r\n\r\n{\"ok\": \"yes\"}\r\nxx";
    fake_init(&f, ans, sizeof ans - 1, 1000);
    sx_stream st = { f_read, f_write, &f };
    const char *hdr[] = { "Authorization", "Bearer abc", "Content-Type", "application/json", NULL };
    CHECK(sx_http1_request(&st, "api.dropboxapi.com", "POST", "/2/files/list_folder", hdr, "{\"path\":\"\"}", 11, 4096, &r) == SX_OK);
    CHECK(r.status == 200 && r.len == 17 && !memcmp(r.body, "{\"ok\": \"yes\"}\r\nxx", 17) && r.body[17] == 0 && !r.truncated);
    const char want[] = "POST /2/files/list_folder HTTP/1.1\r\nHost: api.dropboxapi.com\r\nConnection: close\r\nUser-Agent: SaveSyncAD\r\n"
                        "Authorization: Bearer abc\r\nContent-Type: application/json\r\nContent-Length: 11\r\n\r\n{\"path\":\"\"}";
    CHECK(f.out_len == sizeof want - 1 && !memcmp(f.out, want, f.out_len));
    sx_http1_free(&r);

    /* the same answer, one byte at a time and in random pieces */
    for (size_t piece = 1; piece <= 7; piece += 3) {
        fake_init(&f, ans, sizeof ans - 1, piece);
        CHECK(sx_http1_request(&st, "h.example", "GET", "/", NULL, NULL, 0, 4096, &r) == SX_OK && r.status == 200 && r.len == 17);
        sx_http1_free(&r);
    }
    /* a GET without a body sends no Content-Length; a POST without one sends 0 */
    fake_init(&f, ans, sizeof ans - 1, 100);
    sx_http1_request(&st, "h.example", "GET", "/", NULL, NULL, 0, 4096, &r); sx_http1_free(&r);
    CHECK(!strstr((char *)f.out, "Content-Length"));
    fake_init(&f, ans, sizeof ans - 1, 100);
    sx_http1_request(&st, "h.example", "POST", "/", NULL, NULL, 0, 4096, &r); sx_http1_free(&r);
    CHECK(strstr((char *)f.out, "Content-Length: 0\r\n") != NULL);
}

static void test_bodies(void)
{
    printf("body framing\n");
    sx_http_resp r;
    CHECK(GET("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n6;ext=1\r\n world\r\n0\r\nTrailer: x\r\n\r\n", 3, 4096, &r) == SX_OK
          && r.len == 11 && !memcmp(r.body, "hello world", 11));
    sx_http1_free(&r);
    CHECK(GET("HTTP/1.1 200 OK\r\nTransfer-Encoding: gzip, chunked\r\nContent-Length: 999\r\n\r\n3\r\nabc\r\n0\r\n\r\n", 5, 4096, &r) == SX_OK
          && r.len == 3);                                                          /* chunked wins over Content-Length */
    sx_http1_free(&r);
    CHECK(GET("HTTP/1.0 200 OK\r\n\r\nuntil the end", 4, 4096, &r) == SX_OK && r.len == 13 && !memcmp(r.body, "until the end", 13));   /* no length: to EOF */
    sx_http1_free(&r);
    CHECK(GET("HTTP/1.1 204 No Content\r\nContent-Length: 5\r\n\r\nhello", 9, 4096, &r) == SX_OK && r.len == 0);                  /* 204 has no body */
    sx_http1_free(&r);
    CHECK(GET("HTTP/1.1 304 Not Modified\r\n\r\n", 9, 4096, &r) == SX_OK && r.len == 0 && r.body != NULL && r.body[0] == 0);
    sx_http1_free(&r);
    CHECK(GET("HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nhi", 6, 4096, &r) == SX_OK && r.status == 200 && r.len == 2);   /* interim answer skipped */
    sx_http1_free(&r);
    CHECK(GET("HTTP/1.1 404 Not Found\r\nContent-Length: 4\r\nContent-Length: 4\r\n\r\nnope", 6, 4096, &r) == SX_OK && r.status == 404 && r.len == 4);  /* identical duplicates are fine */
    sx_http1_free(&r);
    /* binary bodies keep their NUL bytes */
    const char bin[] = "HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\na\0b\0c\xff";
    CHECK(get(bin, sizeof bin - 1, 2, 100, &r) == SX_OK && r.len == 6 && r.body[1] == 0 && r.body[5] == 0xff);
    sx_http1_free(&r);
    /* HEAD never reads a body */
    fake f; fake_init(&f, "HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\n", 40, 100);
    sx_stream st = { f_read, f_write, &f };
    CHECK(sx_http1_request(&st, "h.example", "HEAD", "/", NULL, NULL, 0, 100, &r) == SX_OK && r.len == 0);
    sx_http1_free(&r);

    printf("the size limit\n");
    char big[400];
    memcpy(big, "HTTP/1.1 200 OK\r\nContent-Length: 300\r\n\r\n", 40);
    memset(big + 40, 'z', 300);
    CHECK(get(big, 340, 50, 10, &r) == SX_OK && r.len == 10 && r.truncated);
    sx_http1_free(&r);
    CHECK(get(big, 340, 50, 300, &r) == SX_OK && r.len == 300 && !r.truncated);
    sx_http1_free(&r);
    CHECK(GET("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nA\r\n0123456789\r\n0\r\n\r\n", 7, 4, &r) == SX_OK && r.len == 4 && r.truncated);
    sx_http1_free(&r);

    printf("3 MiB\n");
    size_t n = 3u * 1024 * 1024;
    char *huge = malloc(n + 64);
    int hl = snprintf(huge, 64, "HTTP/1.1 200 OK\r\nContent-Length: %zu\r\n\r\n", n);
    for (size_t i = 0; i < n; i++) huge[hl + (int)i] = (char)(i * 31 + (i >> 8));
    CHECK(get(huge, (size_t)hl + n, 4096, 8u * 1024 * 1024, &r) == SX_OK && r.len == n && !memcmp(r.body, huge + hl, n));
    sx_http1_free(&r);
    CHECK(get(huge, (size_t)hl + n, 4096, 1024 * 1024, &r) == SX_OK && r.len == 1024 * 1024 && r.truncated);
    sx_http1_free(&r);
    free(huge);
}

static void test_bad_answers(void)
{
    printf("damaged and hostile answers\n");
    sx_http_resp r;
    CHECK(GET("", 10, 100, &r) != SX_OK);
    CHECK(GET("HTTP/2 200 OK\r\n\r\n", 10, 100, &r) == SX_ERR_PROTO);
    CHECK(GET("HTTP/1.1 20 OK\r\n\r\n", 10, 100, &r) == SX_ERR_PROTO);
    CHECK(GET("HTTP/1.1 999 OK\r\n\r\n", 10, 100, &r) == SX_ERR_PROTO);
    CHECK(GET("garbage\r\n\r\n", 10, 100, &r) == SX_ERR_PROTO);
    CHECK(GET("HTTP/1.1 200 OK\n\n", 10, 100, &r) == SX_ERR_PROTO);                                     /* bare LF */
    CHECK(GET("HTTP/1.1 200 OK\r\nNo colon here\r\n\r\n", 10, 100, &r) == SX_ERR_PROTO);
    CHECK(GET("HTTP/1.1 200 OK\r\n: empty name\r\n\r\n", 10, 100, &r) == SX_ERR_PROTO);
    CHECK(GET("HTTP/1.1 200 OK\r\nBad Name: x\r\n\r\n", 10, 100, &r) == SX_ERR_PROTO);
    CHECK(GET("HTTP/1.1 200 OK\r\nContent-Length: -5\r\n\r\n", 10, 100, &r) == SX_ERR_PROTO);
    CHECK(GET("HTTP/1.1 200 OK\r\nContent-Length: 12abc\r\n\r\n", 10, 100, &r) == SX_ERR_PROTO);
    CHECK(GET("HTTP/1.1 200 OK\r\nContent-Length: 99999999999999999999999999\r\n\r\n", 10, 100, &r) == SX_ERR_PROTO);
    CHECK(GET("HTTP/1.1 200 OK\r\nContent-Length: 4\r\nContent-Length: 5\r\n\r\n12345", 10, 100, &r) == SX_ERR_PROTO);   /* smuggling: two lengths */
    CHECK(GET("HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nshort", 10, 100, &r) == SX_ERR_PROTO);                          /* ended early */
    CHECK(GET("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked, gzip\r\n\r\n0\r\n\r\n", 10, 100, &r) == SX_ERR_PROTO);   /* chunked not last */
    CHECK(GET("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nZZ\r\nabc\r\n", 10, 100, &r) == SX_ERR_PROTO);      /* not hex */
    CHECK(GET("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n\r\nabc\r\n", 10, 100, &r) == SX_ERR_PROTO);        /* empty size */
    CHECK(GET("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n10000000000000000\r\nabc", 10, 100, &r) == SX_ERR_PROTO);   /* 17 digits */
    CHECK(GET("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nFFFFFFFFFFFFFFF\r\nabc", 10, 100, &r) == SX_ERR_PROTO);  /* huge claim, no data */
    CHECK(GET("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabcXX0\r\n\r\n", 10, 100, &r) == SX_ERR_PROTO);   /* no CRLF after the chunk */
    CHECK(GET("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nab", 10, 100, &r) == SX_ERR_PROTO);                 /* truncated chunk */
    CHECK(GET("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n", 10, 100, &r) == SX_ERR_PROTO);          /* no last chunk */

    char huge_hdr[20000];
    int n = snprintf(huge_hdr, sizeof huge_hdr, "HTTP/1.1 200 OK\r\n");
    for (int i = 0; i < 400 && n < (int)sizeof huge_hdr - 64; i++) n += snprintf(huge_hdr + n, sizeof huge_hdr - (size_t)n, "X-Pad-%d: 0123456789012345678901234567890123456789\r\n", i);
    snprintf(huge_hdr + n, sizeof huge_hdr - (size_t)n, "\r\n");
    CHECK(get(huge_hdr, strlen(huge_hdr), 100, 100, &r) == SX_ERR_LIMIT);                                    /* too many header bytes */
    char long_line[2200];
    memcpy(long_line, "HTTP/1.1 200 OK\r\nX: ", 20);
    memset(long_line + 20, 'a', 2100);
    memcpy(long_line + 2120, "\r\n\r\n", 5);
    CHECK(get(long_line, 2124, 100, 100, &r) == SX_ERR_LIMIT);                                               /* one line too long */

    fake f;
    sx_stream st = { f_read, f_write, &f };
    fake_init(&f, "HTTP/1.1 200 OK\r\nContent-Length: 50\r\n\r\n0123456789", 45, 10);
    f.fail_read_at = 40;
    CHECK(sx_http1_request(&st, "h.example", "GET", "/", NULL, NULL, 0, 100, &r) == SX_ERR_IO);               /* the link breaks mid-body */
    fake_init(&f, "x", 1, 10);
    f.fail_write = 1;
    CHECK(sx_http1_request(&st, "h.example", "GET", "/", NULL, NULL, 0, 100, &r) == SX_ERR_IO);               /* cannot send */
    CHECK(r.body == NULL && r.len == 0);
}

static void test_request_smuggling(void)
{
    printf("request smuggling is refused before anything is sent\n");
    fake f;
    sx_http_resp r;
    sx_stream st = { f_read, f_write, &f };
    struct { const char *host, *method, *path, *h0, *h1; } bad[] = {
        { "h.example", "GET", "/a b", NULL, NULL },
        { "h.example", "GET", "/a\r\nX: y", NULL, NULL },
        { "h.example", "GET", "a", NULL, NULL },
        { "h.example\r\nX: y", "GET", "/", NULL, NULL },
        { "h.example", "GET\r\n", "/", NULL, NULL },
        { "h.example", "GET /x HTTP/1.1\r\n\r\nGET", "/", NULL, NULL },
        { "h.example", "GET", "/", "X-A", "v\r\nInjected: 1" },
        { "h.example", "GET", "/", "X-A:", "v" },
        { "h.example", "GET", "/", "X A", "v" },
        { "h.example", "GET", "/", "Content-Length", "5" },
        { "h.example", "GET", "/", "host", "evil.example" },
        { "h.example", "GET", "/", "Transfer-Encoding", "chunked" },
        { "", "GET", "/", NULL, NULL },
        { "h.example", "", "/", NULL, NULL },
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        fake_init(&f, "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n", 38, 10);
        const char *hdr[3] = { bad[i].h0, bad[i].h1, NULL };
        int rc = sx_http1_request(&st, bad[i].host, bad[i].method, bad[i].path, bad[i].h0 ? hdr : NULL, NULL, 0, 100, &r);
        CHECK(rc == SX_ERR_PROTO && f.out_len == 0);
    }
    fake_init(&f, "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n", 38, 10);
    const char *odd[] = { "X-Odd", "tabs\tare fine", NULL };
    CHECK(sx_http1_request(&st, "h.example", "GET", "/a/b?x=1&y=%20z", odd, NULL, 0, 100, &r) == SX_OK);     /* normal oddities are allowed */
    sx_http1_free(&r);
}

static void test_fuzz(void)
{
    printf("random corruption never crashes (4000 rounds)\n");
    const char base[] = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nTransfer-Encoding: chunked\r\n\r\n"
                        "1a\r\n{\"access_token\": \"abcdefgh\"}\r\n8;x=y\r\n12345678\r\n0\r\nT: v\r\n\r\n";
    const char base2[] = "HTTP/1.1 400 Bad Request\r\nContent-Length: 30\r\nX: y\r\n\r\n{\"error\": \"bad_request_error\"}";
    uint32_t seed = 12345;
    int ok = 0, refused = 0;
    for (int round = 0; round < 4000; round++) {
        char buf[300];
        const char *src = round % 2 ? base : base2;
        size_t len = round % 2 ? sizeof base - 1 : sizeof base2 - 1;
        memcpy(buf, src, len);
        seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
        int flips = (int)(seed % 4);
        for (int k = 0; k < flips; k++) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; buf[seed % len] = (char)(seed >> 8); }
        seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
        size_t cut = (seed % 4 == 0) ? seed % len : len;
        fake f;
        fake_init(&f, buf, cut, 1 + seed % 9);
        sx_stream st = { f_read, f_write, &f };
        sx_http_resp r;
        int rc = sx_http1_request(&st, "h.example", "GET", "/", NULL, NULL, 0, 64, &r);
        if (rc == SX_OK) { ok++; CHECK(r.len <= 64 && r.body[r.len] == 0); sx_http1_free(&r); } else refused++;
    }
    printf("  (%d accepted, %d refused)\n", ok, refused);
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    test_basic();
    test_bodies();
    test_bad_answers();
    test_request_smuggling();
    test_fuzz();
    printf(failures ? "\n%d FAILURE(S)\n" : "\nALL PASSED\n", failures);
    return failures != 0;
}
