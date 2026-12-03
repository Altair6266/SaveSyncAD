// SPDX-License-Identifier: GPL-3.0-or-later
#include "zip.h"
#include "crc32.h"
#include "proto.h"
#include "transfer.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef SX_NO_ZLIB
#include <zlib.h>
#endif

#define SIG_LOCAL 0x04034b50u
#define SIG_CENTRAL 0x02014b50u
#define SIG_EOCD 0x06054b50u
#define MAX_CENTRAL_BYTES (4u * 1024 * 1024)
#define MAX_NAME 511
#define CHUNK 32768
#define SAMPLE 65536

/* ======================================================================= writer */

typedef struct {
    char name[MAX_NAME + 1];
    uint32_t crc, csize, usize, offset;
    uint16_t method;
} wentry;

struct sx_zip_writer {
    FILE *f;
    char *path;
    wentry *e;
    size_t n, cap;
    uint16_t dtime, ddate;
    int err;
};

static void p16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void p32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static uint16_t g16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t g32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

sx_zip_writer *sx_zip_create(const char *path, const sx_datetime *when)
{
    sx_zip_writer *w = calloc(1, sizeof *w);
    if (!w) return NULL;
    w->path = strdup(path);
    w->f = w->path ? fopen(path, "wb") : NULL;
    if (!w->f) { free(w->path); free(w); return NULL; }
    int y = when ? when->year : 1980;
    if (y < 1980) y = 1980;
    if (y > 2107) y = 2107;
    w->ddate = (uint16_t)(((y - 1980) << 9) | ((when ? when->month : 1) << 5) | (when ? when->day : 1));
    w->dtime = (uint16_t)(((when ? when->hour : 0) << 11) | ((when ? when->min : 0) << 5) | ((when ? when->sec : 0) / 2));
    return w;
}

static void w_write(sx_zip_writer *w, const void *p, size_t n)
{
    if (!w->err && n && fwrite(p, 1, n, w->f) != n) w->err = SX_ERR_FS;
}

typedef struct { FILE *f; const uint8_t *buf; size_t n, off; } source;

static size_t src_read(source *s, uint8_t *out, size_t cap)
{
    if (s->f) return fread(out, 1, cap, s->f);
    size_t take = s->n - s->off < cap ? s->n - s->off : cap;
    memcpy(out, s->buf + s->off, take);
    s->off += take;
    return take;
}

static void src_rewind(source *s) { if (s->f) fseek(s->f, 0, SEEK_SET); else s->off = 0; }

/* Would deflate help? Try the first block. */
static int worth_deflating(source *s)
{
#ifdef SX_NO_ZLIB
    (void)s;
    return 0;
#else
    uint8_t *in = malloc(SAMPLE), *out = malloc(compressBound(SAMPLE));
    int yes = 0;
    if (in && out) {
        size_t n = src_read(s, in, SAMPLE);
        uLongf on = compressBound(SAMPLE);
        if (n > 0 && compress2(out, &on, in, (uLong)n, 6) == Z_OK) yes = (uint64_t)on * 100 < (uint64_t)n * 95;
    }
    free(in); free(out);
    src_rewind(s);
    return yes;
#endif
}

static int add_source(sx_zip_writer *w, const char *name, source *s, uint64_t usize)
{
    if (w->err) return w->err;
    size_t nl = strlen(name);
    if (nl == 0 || nl > MAX_NAME || !sx_path_ok(name, nl)) return SX_ERR_PATH;
    if (usize >= 0xFFFFFFF0ull || w->n >= 0xFFF0) return SX_ERR_LIMIT;
    if (w->n == w->cap) {
        size_t nc = w->cap ? w->cap * 2 : 64;
        wentry *ne = realloc(w->e, nc * sizeof *ne);
        if (!ne) return SX_ERR_NOMEM;
        w->e = ne; w->cap = nc;
    }
    long off = ftell(w->f);
    if (off < 0 || (uint64_t)off >= 0xFFFFFFF0ull) return SX_ERR_LIMIT;
    int deflate_it = usize > 0 && worth_deflating(s);
    wentry *e = &w->e[w->n];
    memset(e, 0, sizeof *e);
    memcpy(e->name, name, nl + 1);
    e->offset = (uint32_t)off;
    e->method = deflate_it ? 8 : 0;

    uint8_t h[30];
    memset(h, 0, sizeof h);
    p32(h, SIG_LOCAL); p16(h + 4, 20); p16(h + 6, 0x0800 /* UTF-8 names */); p16(h + 8, e->method);
    p16(h + 10, w->dtime); p16(h + 12, w->ddate); p16(h + 26, (uint32_t)nl);
    w_write(w, h, sizeof h);
    w_write(w, name, nl);

    uint8_t *in = malloc(CHUNK), *out = malloc(CHUNK);
    if (!in || !out) { free(in); free(out); return SX_ERR_NOMEM; }
    uint32_t crc = 0;
    uint64_t total = 0, csize = 0;
    size_t n;
#ifndef SX_NO_ZLIB
    z_stream z;
    int zinit = 0;
    if (deflate_it) {
        memset(&z, 0, sizeof z);
        if (deflateInit2(&z, 6, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK) { free(in); free(out); return SX_ERR_ARCHIVE; }
        zinit = 1;
    }
#endif
    int rc = SX_OK;
    do {
        n = src_read(s, in, CHUNK);
        if (n) { crc = sx_crc32(crc, in, n); total += n; }
        if (total >= 0xFFFFFFF0ull) { rc = SX_ERR_LIMIT; break; }
        if (!deflate_it) { w_write(w, in, n); csize += n; continue; }
#ifndef SX_NO_ZLIB
        z.next_in = in; z.avail_in = (uInt)n;
        int flush = n ? Z_NO_FLUSH : Z_FINISH;
        do {
            z.next_out = out; z.avail_out = CHUNK;
            int zr = deflate(&z, flush);
            if (zr == Z_STREAM_ERROR) { rc = SX_ERR_ARCHIVE; break; }
            size_t have = CHUNK - z.avail_out;
            w_write(w, out, have);
            csize += have;
        } while (z.avail_out == 0 && rc == SX_OK);
#endif
        if (rc) break;
    } while (n > 0);
#ifndef SX_NO_ZLIB
    if (zinit) deflateEnd(&z);
#endif
    free(in); free(out);
    if (rc) return rc;
    if (w->err) return w->err;
    if (total != usize) return SX_ERR_FS;                         /* the source changed while we read it */

    e->crc = crc; e->csize = (uint32_t)csize; e->usize = (uint32_t)total;
    long end = ftell(w->f);                                       /* patch crc and sizes in the local header */
    uint8_t patch[12];
    p32(patch, crc); p32(patch + 4, e->csize); p32(patch + 8, e->usize);
    if (end < 0 || fseek(w->f, off + 14, SEEK_SET) != 0 || fwrite(patch, 1, 12, w->f) != 12 || fseek(w->f, end, SEEK_SET) != 0)
        return SX_ERR_FS;
    w->n++;
    return SX_OK;
}

int sx_zip_add_file(sx_zip_writer *w, const char *name, const char *src_path)
{
    struct stat st;
    if (stat(src_path, &st) != 0 || !S_ISREG(st.st_mode)) return SX_ERR_FS;
    source s = { fopen(src_path, "rb"), NULL, 0, 0 };
    if (!s.f) return SX_ERR_FS;
    int rc = add_source(w, name, &s, (uint64_t)st.st_size);
    fclose(s.f);
    if (rc) w->err = rc;
    return rc;
}

int sx_zip_add_buffer(sx_zip_writer *w, const char *name, const void *data, size_t n)
{
    source s = { NULL, data, n, 0 };
    int rc = add_source(w, name, &s, n);
    if (rc) w->err = rc;
    return rc;
}

static void w_free(sx_zip_writer *w) { free(w->e); free(w->path); free(w); }

int sx_zip_close(sx_zip_writer *w)
{
    long cd_off = ftell(w->f);
    uint64_t cd_size = 0;
    for (size_t i = 0; i < w->n && !w->err; i++) {
        const wentry *e = &w->e[i];
        size_t nl = strlen(e->name);
        uint8_t h[46];
        memset(h, 0, sizeof h);
        p32(h, SIG_CENTRAL); p16(h + 4, 20); p16(h + 6, 20); p16(h + 8, 0x0800); p16(h + 10, e->method);
        p16(h + 12, w->dtime); p16(h + 14, w->ddate); p32(h + 16, e->crc); p32(h + 20, e->csize); p32(h + 24, e->usize);
        p16(h + 28, (uint32_t)nl); p32(h + 42, e->offset);
        w_write(w, h, sizeof h);
        w_write(w, e->name, nl);
        cd_size += sizeof h + nl;
    }
    uint8_t eo[22];
    memset(eo, 0, sizeof eo);
    p32(eo, SIG_EOCD); p16(eo + 8, (uint32_t)w->n); p16(eo + 10, (uint32_t)w->n); p32(eo + 12, (uint32_t)cd_size);
    p32(eo + 16, (uint32_t)cd_off);
    w_write(w, eo, sizeof eo);
    int rc = w->err;
    if (fclose(w->f) != 0 && !rc) rc = SX_ERR_FS;
    if (rc) remove(w->path);
    w_free(w);
    return rc;
}

void sx_zip_abort(sx_zip_writer *w)
{
    if (!w) return;
    fclose(w->f);
    remove(w->path);
    w_free(w);
}

/* ======================================================================= reader */

typedef struct {
    char name[MAX_NAME + 1];
    uint16_t method, flags;
    uint32_t crc, csize, usize, offset;
} rentry;

typedef struct { FILE *f; uint64_t size; rentry *e; size_t n; } zip_r;

static void r_close(zip_r *z) { if (z->f) fclose(z->f); free(z->e); memset(z, 0, sizeof *z); }

static int r_open(zip_r *z, const char *path)
{
    memset(z, 0, sizeof *z);
    z->f = fopen(path, "rb");
    if (!z->f) return SX_ERR_FS;
    if (fseek(z->f, 0, SEEK_END) != 0) { r_close(z); return SX_ERR_FS; }
    long sz = ftell(z->f);
    if (sz < 22) { r_close(z); return SX_ERR_ARCHIVE; }
    z->size = (uint64_t)sz;

    size_t tail = z->size < 65557 ? (size_t)z->size : 65557;     /* end record + maximal comment */
    uint8_t *t = malloc(tail);
    if (!t) { r_close(z); return SX_ERR_NOMEM; }
    if (fseek(z->f, (long)(z->size - tail), SEEK_SET) != 0 || fread(t, 1, tail, z->f) != tail) { free(t); r_close(z); return SX_ERR_FS; }
    long pos = -1;
    for (long i = (long)tail - 22; i >= 0; i--)
        if (g32(t + i) == SIG_EOCD) { pos = i; break; }
    if (pos < 0) { free(t); r_close(z); return SX_ERR_ARCHIVE; }
    const uint8_t *eo = t + pos;
    uint32_t disk = g16(eo + 4), cd_disk = g16(eo + 6), n_here = g16(eo + 8), n_all = g16(eo + 10);
    uint32_t cd_size = g32(eo + 12), cd_off = g32(eo + 16);
    free(t);
    if (disk != 0 || cd_disk != 0 || n_here != n_all || n_all > SX_MAX_FILES + 2 ||
        cd_size > MAX_CENTRAL_BYTES || (uint64_t)cd_off + cd_size > z->size) { r_close(z); return SX_ERR_ARCHIVE; }

    uint8_t *cd = malloc(cd_size ? cd_size : 1);
    z->e = calloc(n_all ? n_all : 1, sizeof *z->e);
    if (!cd || !z->e) { free(cd); r_close(z); return SX_ERR_NOMEM; }
    if (fseek(z->f, (long)cd_off, SEEK_SET) != 0 || fread(cd, 1, cd_size, z->f) != cd_size) { free(cd); r_close(z); return SX_ERR_FS; }
    size_t off = 0;
    for (uint32_t i = 0; i < n_all; i++) {
        if (off + 46 > cd_size || g32(cd + off) != SIG_CENTRAL) { free(cd); r_close(z); return SX_ERR_ARCHIVE; }
        const uint8_t *h = cd + off;
        uint32_t nl = g16(h + 28), xl = g16(h + 30), cl = g16(h + 32);
        if (nl == 0 || nl > MAX_NAME || off + 46 + nl + xl + cl > cd_size) { free(cd); r_close(z); return SX_ERR_ARCHIVE; }
        rentry *e = &z->e[i];
        e->flags = g16(h + 8); e->method = g16(h + 10); e->crc = g32(h + 16); e->csize = g32(h + 20);
        e->usize = g32(h + 24); e->offset = g32(h + 42);
        memcpy(e->name, h + 46, nl);
        e->name[nl] = 0;
        if (strlen(e->name) != nl) { free(cd); r_close(z); return SX_ERR_ARCHIVE; }     /* NUL inside a name */
        off += 46 + nl + xl + cl;
        z->n++;
    }
    free(cd);
    return SX_OK;
}

static int is_dir_entry(const rentry *e) { size_t n = strlen(e->name); return n && e->name[n - 1] == '/'; }

/* Decompress one entry into `sink`. Exactly e->usize bytes must come out, CRC must match. */
typedef int (*sink_fn)(void *ctx, const uint8_t *data, size_t n);

static int r_entry(zip_r *z, const rentry *e, sink_fn sink, void *ctx)
{
    uint8_t lh[30];
    if (e->flags & 1) return SX_ERR_ARCHIVE;                         /* encrypted */
    if (e->method != 0 && e->method != 8) return SX_ERR_ARCHIVE;
    if ((uint64_t)e->offset + 30 > z->size) return SX_ERR_ARCHIVE;
    if (fseek(z->f, (long)e->offset, SEEK_SET) != 0 || fread(lh, 1, 30, z->f) != 30 || g32(lh) != SIG_LOCAL) return SX_ERR_ARCHIVE;
    uint64_t start = (uint64_t)e->offset + 30 + g16(lh + 26) + g16(lh + 28);
    if (start + e->csize > z->size) return SX_ERR_ARCHIVE;
    if (e->method == 0 && e->csize != e->usize) return SX_ERR_ARCHIVE;
    if (fseek(z->f, (long)start, SEEK_SET) != 0) return SX_ERR_FS;

    uint8_t *in = malloc(CHUNK), *out = malloc(CHUNK);
    if (!in || !out) { free(in); free(out); return SX_ERR_NOMEM; }
    uint32_t crc = 0;
    uint64_t left = e->csize, produced = 0;
    int rc = SX_OK;
#ifndef SX_NO_ZLIB
    z_stream zs;
    int zinit = 0, zend = 0;
    if (e->method == 8) {
        memset(&zs, 0, sizeof zs);
        if (inflateInit2(&zs, -15) != Z_OK) { free(in); free(out); return SX_ERR_ARCHIVE; }
        zinit = 1;
    }
#else
    if (e->method == 8) { free(in); free(out); return SX_ERR_ARCHIVE; }
#endif
    while (rc == SX_OK && left > 0) {
        size_t want = left < CHUNK ? (size_t)left : CHUNK;
        if (fread(in, 1, want, z->f) != want) { rc = SX_ERR_ARCHIVE; break; }
        left -= want;
        if (e->method == 0) {
            if (produced + want > e->usize) { rc = SX_ERR_ARCHIVE; break; }
            crc = sx_crc32(crc, in, want); produced += want;
            if (sink && (rc = sink(ctx, in, want))) break;
            continue;
        }
#ifndef SX_NO_ZLIB
        zs.next_in = in; zs.avail_in = (uInt)want;
        do {
            zs.next_out = out; zs.avail_out = CHUNK;
            int zr = inflate(&zs, Z_NO_FLUSH);
            if (zr != Z_OK && zr != Z_STREAM_END) { rc = SX_ERR_ARCHIVE; break; }
            size_t have = CHUNK - zs.avail_out;
            if (produced + have > e->usize) { rc = SX_ERR_ARCHIVE; break; }  /* more than the header promised: a bomb */
            crc = sx_crc32(crc, out, have); produced += have;
            if (sink && have && (rc = sink(ctx, out, have))) break;
            if (zr == Z_STREAM_END) { zend = 1; break; }
        } while (zs.avail_out == 0);
        if (zend) break;
#endif
    }
#ifndef SX_NO_ZLIB
    if (zinit) inflateEnd(&zs);
    if (rc == SX_OK && e->method == 8 && !zend) rc = SX_ERR_ARCHIVE;   /* the data ended before the stream did */
#endif
    free(in); free(out);
    if (rc == SX_OK && (produced != e->usize || crc != e->crc)) rc = SX_ERR_ARCHIVE;
    return rc;
}

typedef struct { FILE *f; } file_sink;
static int sink_file(void *ctx, const uint8_t *d, size_t n) { return fwrite(d, 1, n, ((file_sink *)ctx)->f) == n ? SX_OK : SX_ERR_FS; }

typedef struct { uint8_t *buf; size_t cap, len; } buf_sink;
static int sink_buf(void *ctx, const uint8_t *d, size_t n)
{
    buf_sink *b = ctx;
    if (b->len + n > b->cap) return SX_ERR_LIMIT;
    memcpy(b->buf + b->len, d, n);
    b->len += n;
    return SX_OK;
}

int sx_zip_extract(const char *zip_path, const char *dest, uint64_t max_total, sx_zip_progress cb, void *user)
{
    zip_r z;
    int rc = r_open(&z, zip_path);
    if (rc) return rc;
    uint64_t total = 0, done = 0;
    for (size_t i = 0; i < z.n; i++) {                              /* check everything before writing anything */
        const rentry *e = &z.e[i];
        if (is_dir_entry(e)) continue;
        if (!sx_path_ok(e->name, strlen(e->name))) { r_close(&z); return SX_ERR_PATH; }
        total += e->usize;
        if (total > max_total) { r_close(&z); return SX_ERR_LIMIT; }
    }
    if (sx_mkdir_p(dest)) { r_close(&z); return SX_ERR_FS; }
    for (size_t i = 0; i < z.n && rc == SX_OK; i++) {
        const rentry *e = &z.e[i];
        char path[SX_PATH_MAX * 2];
        if (is_dir_entry(e)) continue;
        if (snprintf(path, sizeof path, "%s/%s", dest, e->name) >= (int)sizeof path) { rc = SX_ERR_PATH; break; }
        if (sx_mkdir_parent(path)) { rc = SX_ERR_FS; break; }
        file_sink fs = { fopen(path, "wb") };
        if (!fs.f) { rc = SX_ERR_FS; break; }
        rc = r_entry(&z, e, sink_file, &fs);
        if (fclose(fs.f) != 0 && rc == SX_OK) rc = SX_ERR_FS;
        done += e->usize;
        if (cb) cb(done, total, user);
    }
    r_close(&z);
    if (rc) sx_remove_tree(dest);
    return rc;
}

int sx_zip_read_entry(const char *zip_path, const char *name, void *buf, size_t cap, size_t *len)
{
    zip_r z;
    int rc = r_open(&z, zip_path);
    if (rc) return rc;
    rc = SX_ERR_NOTFOUND;
    for (size_t i = 0; i < z.n; i++) {
        if (strcmp(z.e[i].name, name) != 0) continue;
        buf_sink b = { buf, cap, 0 };
        rc = z.e[i].usize > cap ? SX_ERR_LIMIT : r_entry(&z, &z.e[i], sink_buf, &b);
        if (rc == SX_OK && len) *len = b.len;
        break;
    }
    r_close(&z);
    return rc;
}

int sx_zip_info(const char *zip_path, const char *skip_name, uint32_t *files, uint64_t *bytes)
{
    zip_r z;
    int rc = r_open(&z, zip_path);
    uint32_t f = 0;
    uint64_t b = 0;
    if (rc) return rc;
    for (size_t i = 0; i < z.n; i++) {
        if (is_dir_entry(&z.e[i]) || (skip_name && strcmp(z.e[i].name, skip_name) == 0)) continue;
        f++; b += z.e[i].usize;
    }
    r_close(&z);
    if (files) *files = f;
    if (bytes) *bytes = b;
    return SX_OK;
}
