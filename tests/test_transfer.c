// SPDX-License-Identifier: GPL-3.0-or-later
#define _GNU_SOURCE
#include "../src/core/transfer.h"
#include "../src/core/sha256.h"
#include <assert.h>
#include <stdarg.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("  FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

static const char *T = "/tmp/sx_test";

static void sh(const char *fmt, ...)
{
    char cmd[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(cmd, sizeof cmd, fmt, ap);
    va_end(ap);
    if (system(cmd)) { printf("  cmd failed: %s\n", cmd); failures++; }
}

static void write_file(const char *path, size_t n, uint32_t seed)
{
    FILE *f = fopen(path, "wb");
    uint32_t x = seed | 1;
    for (size_t i = 0; i < n; i++) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; fputc(x & 0xFF, f); }
    fclose(f);
}

static void make_tree(const char *root)
{
    char p[512];
    sh("rm -rf %s && mkdir -p %s/sce_sys %s/deep/er", root, root, root, root);
    snprintf(p, sizeof p, "%s/empty.bin", root);          write_file(p, 0, 1);
    snprintf(p, sizeof p, "%s/exact_chunk.bin", root);    write_file(p, SX_CHUNK, 2);
    snprintf(p, sizeof p, "%s/big.bin", root);            write_file(p, 300000, 3);
    snprintf(p, sizeof p, "%s/sce_sys/param.sfo", root);  write_file(p, 1337, 4);
    snprintf(p, sizeof p, "%s/deep/er/x.dat", root);      write_file(p, 77, 5);
}

/* ---- tampering transport: flips one bit at a given outgoing byte offset ---- */
typedef struct { sx_transport *inner; size_t pos, flip_at; } tamper;
static int tamper_send(sx_transport *t, const void *buf, size_t len)
{
    tamper *c = t->ctx;
    uint8_t *copy = malloc(len);
    memcpy(copy, buf, len);
    if (c->flip_at >= c->pos && c->flip_at < c->pos + len) copy[c->flip_at - c->pos] ^= 0x10;
    c->pos += len;
    int rc = c->inner->send(c->inner, copy, len);
    free(copy);
    return rc;
}
static int tamper_recv(sx_transport *t, void *b, size_t n) { tamper *c = t->ctx; return c->inner->recv(c->inner, b, n); }
static void tamper_close(sx_transport *t) { tamper *c = t->ctx; c->inner->close(c->inner); }

/* ---- receiver thread ---- */
typedef struct {
    sx_transport *t;
    const char *staging;
    int accept;
    int rc;
    sx_offer offer;
    int progress_calls;
} rx_args;

static int on_offer(const sx_offer *o, void *u) { (void)o; return ((rx_args *)u)->accept; }
static void on_prog(const sx_progress *p, void *u) { (void)p; ((rx_args *)u)->progress_calls++; }

static void *rx_thread(void *a)
{
    rx_args *r = a;
    r->rc = sx_recv_dir(r->t, r->staging, 1 << 30, on_offer, on_prog, r, NULL, &r->offer);
    r->t->close(r->t); /* unblock the sender if we bailed out early */
    return NULL;
}

static void pair(sx_transport **a, sx_transport **b)
{
    int sv[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    *a = sx_transport_fd_new(sv[0]);
    *b = sx_transport_fd_new(sv[1]);
}

static int exists(const char *p) { struct stat st; return lstat(p, &st) == 0; }

/* ---- tests ---- */

static void test_sha256(void)
{
    printf("sha256 known vectors\n");
    uint8_t d[32];
    char hex[65];
    sx_sha256 c;
    sx_sha256_init(&c); sx_sha256_update(&c, "abc", 3); sx_sha256_final(&c, d);
    for (int i = 0; i < 32; i++) sprintf(hex + i * 2, "%02x", d[i]);
    CHECK(!strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    sx_sha256_init(&c); sx_sha256_final(&c, d);
    for (int i = 0; i < 32; i++) sprintf(hex + i * 2, "%02x", d[i]);
    CHECK(!strcmp(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
}

static void test_paths(void)
{
    printf("path validation\n");
    CHECK(sx_path_ok("a/b.sfo", 7));
    CHECK(!sx_path_ok("../evil", 7));
    CHECK(!sx_path_ok("a/../b", 6));
    CHECK(!sx_path_ok("/etc/passwd", 11));
    CHECK(!sx_path_ok("ux0:/x", 6));
    CHECK(!sx_path_ok("a//b", 4));
    CHECK(!sx_path_ok("a\\b", 3));
    CHECK(!sx_path_ok("./a", 3));
    CHECK(!sx_path_ok("", 0));
}

static void test_roundtrip(void)
{
    printf("roundtrip\n");
    char src[256], stage[256], dest[256];
    snprintf(src, sizeof src, "%s/src", T);
    snprintf(stage, sizeof stage, "%s/stage", T);
    snprintf(dest, sizeof dest, "%s/dest", T);
    make_tree(src);
    sx_transport *a, *b;
    pair(&a, &b);
    rx_args r = { b, stage, 1, -99, {{0}, 0, 0}, 0 };
    pthread_t th;
    pthread_create(&th, NULL, rx_thread, &r);
    int rc = sx_send_dir(a, src, "PCSE00120", NULL, NULL, NULL);
    pthread_join(th, NULL);
    CHECK(rc == SX_OK);
    CHECK(r.rc == SX_OK);
    CHECK(!strcmp(r.offer.title_id, "PCSE00120"));
    CHECK(r.offer.file_count == 5);
    CHECK(r.progress_calls > 0);
    sh("diff -r %s %s", src, stage);
    CHECK(sx_commit_dir(stage, dest) == SX_OK);
    sh("diff -r %s %s", src, dest);
    sx_transport_free(a); sx_transport_free(b);
}

static void test_corruption(void)
{
    printf("corruption in transit is detected, nothing is committed\n");
    char src[256], stage[256];
    snprintf(src, sizeof src, "%s/src", T);
    snprintf(stage, sizeof stage, "%s/stage_bad", T);
    make_tree(src);
    sx_transport *a, *b;
    pair(&a, &b);
    tamper tc = { a, 0, 5000 };
    sx_transport ta = { tamper_send, tamper_recv, tamper_close, &tc, NULL, NULL };
    rx_args r = { b, stage, 1, -99, {{0}, 0, 0}, 0 };
    pthread_t th;
    pthread_create(&th, NULL, rx_thread, &r);
    int rc = sx_send_dir(&ta, src, "PCSE00120", NULL, NULL, NULL);
    pthread_join(th, NULL);
    CHECK(r.rc == SX_ERR_CRC);
    CHECK(rc != SX_OK);
    CHECK(!exists(stage));
    sx_transport_free(a); sx_transport_free(b);
}

static void test_traversal(void)
{
    printf("malicious '../' path is refused\n");
    char stage[256], evil[256];
    snprintf(stage, sizeof stage, "%s/stage_evil/inner", T);
    snprintf(evil, sizeof evil, "%s/stage_evil/evil", T);
    sh("rm -rf %s/stage_evil && mkdir -p %s/stage_evil", T, T);
    sx_transport *a, *b;
    pair(&a, &b);
    rx_args r = { b, stage, 1, -99, {{0}, 0, 0}, 0 };
    pthread_t th;
    pthread_create(&th, NULL, rx_thread, &r);

    uint8_t buf[SX_MAX_PAYLOAD], type;
    uint32_t len;
    uint8_t hello[2]; sx_put16(hello, SX_VERSION);
    sx_write_frame(a, SX_T_HELLO, hello, 2);
    sx_read_frame(a, &type, buf, &len);
    uint8_t offer[SX_TITLE_LEN + 12] = {0};
    memcpy(offer, "EVIL", 4);
    sx_put32(offer + SX_TITLE_LEN, 1);
    sx_put64(offer + SX_TITLE_LEN + 4, 4);
    sx_write_frame(a, SX_T_OFFER, offer, sizeof offer);
    sx_read_frame(a, &type, buf, &len); /* ACCEPT */
    const char *path = "../evil";
    uint8_t fr[2 + 7 + 8 + 32] = {0};
    sx_put16(fr, 7); memcpy(fr + 2, path, 7); sx_put64(fr + 9, 4);
    sx_write_frame(a, SX_T_FILE, fr, sizeof fr);
    sx_write_frame(a, SX_T_DATA, "evil", 4);
    sx_write_frame(a, SX_T_FILE_END, NULL, 0);
    pthread_join(th, NULL);
    CHECK(r.rc == SX_ERR_PATH);
    CHECK(!exists(evil));
    CHECK(!exists(stage));
    sx_transport_free(a); sx_transport_free(b);
}

static void test_reject(void)
{
    printf("receiver can decline\n");
    char src[256], stage[256];
    snprintf(src, sizeof src, "%s/src", T);
    snprintf(stage, sizeof stage, "%s/stage_rej", T);
    make_tree(src);
    sx_transport *a, *b;
    pair(&a, &b);
    rx_args r = { b, stage, 0, -99, {{0}, 0, 0}, 0 };
    pthread_t th;
    pthread_create(&th, NULL, rx_thread, &r);
    int rc = sx_send_dir(a, src, "PCSE00120", NULL, NULL, NULL);
    pthread_join(th, NULL);
    CHECK(rc == SX_ERR_REJECTED);
    CHECK(r.rc == SX_ERR_REJECTED);
    CHECK(!exists(stage));
    sx_transport_free(a); sx_transport_free(b);
}

static void test_cancel(void)
{
    printf("sender cancel aborts cleanly\n");
    char src[256], stage[256];
    snprintf(src, sizeof src, "%s/src", T);
    snprintf(stage, sizeof stage, "%s/stage_cancel", T);
    make_tree(src);
    sx_transport *a, *b;
    pair(&a, &b);
    rx_args r = { b, stage, 1, -99, {{0}, 0, 0}, 0 };
    pthread_t th;
    pthread_create(&th, NULL, rx_thread, &r);
    volatile int cancel = 1;
    int rc = sx_send_dir(a, src, "PCSE00120", NULL, NULL, &cancel);
    pthread_join(th, NULL);
    CHECK(rc == SX_ERR_CANCEL);
    CHECK(r.rc != SX_OK);
    CHECK(!exists(stage));
    sx_transport_free(a); sx_transport_free(b);
}

static void test_commit_backup(void)
{
    printf("commit keeps previous save as .bak\n");
    sh("rm -rf %s/c && mkdir -p %s/c/old %s/c/new", T, T, T, T);
    sh("echo old > %s/c/old/f && echo new > %s/c/new/f", T, T);
    char o[256], n[256], b[256];
    snprintf(o, sizeof o, "%s/c/old", T);
    snprintf(n, sizeof n, "%s/c/new", T);
    snprintf(b, sizeof b, "%s/c/old.bak/f", T);
    CHECK(sx_commit_dir(n, o) == SX_OK);
    sh("grep -q new %s/c/old/f && grep -q old %s", T, b);
    CHECK(!exists(n));
}

int main(void)
{
    sh("rm -rf %s && mkdir -p %s", T, T);
    test_sha256();
    test_paths();
    test_roundtrip();
    test_corruption();
    test_traversal();
    test_reject();
    test_cancel();
    test_commit_backup();
    printf(failures ? "\n%d FAILURE(S)\n" : "\nALL PASSED\n", failures);
    return failures != 0;
}
