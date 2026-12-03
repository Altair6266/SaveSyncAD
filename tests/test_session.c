// SPDX-License-Identifier: GPL-3.0-or-later
#define _GNU_SOURCE
#include "../src/core/session.h"
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("  FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

/* A host test of the Vita Ad-Hoc transport swaps the transport factory. */
#ifndef NEW_TRANSPORT
#define NEW_TRANSPORT(fd) sx_transport_fd_new(fd)
#endif

static const char *T = "/tmp/sx_sess_test";

static void sh(const char *fmt, ...)
{
    char cmd[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(cmd, sizeof cmd, fmt, ap);
    va_end(ap);
    if (system(cmd)) { printf("  cmd failed: %s\n", cmd); failures++; }
}

typedef struct side {
    sx_session *s;
    sx_transport *t;
    int primary;
    char root[200];
    volatile int accept;
    pthread_mutex_t mu;
    sx_cmd q[8]; int qn;
    int done_rc[8]; int ndone;
    char got_title[8][16]; int got_rc[8]; int ngot;
    int stage_n;
    sx_manifest_entry man[4]; size_t nman;
    sx_manifest_entry peer_man[8]; size_t npeer; int man_events;
    int end_rc;
    pthread_t th;
    pthread_barrier_t *barrier;   /* test hook: both sides start their command at the same instant */
} side;

/* ---- callbacks (all run on the side's worker thread) ---- */

static int cb_on_offer(const sx_offer *o, char *staging, size_t cap, void *u)
{
    side *sd = u;
    (void)o;
    if (!sd->accept) return 0;
    snprintf(staging, cap, "%s/stage%d", sd->root, sd->stage_n++);
    return 1;
}

static void cb_on_received(const sx_offer *o, const char *staging, int rc, void *u)
{
    side *sd = u;
    if (rc == SX_OK) {
        char dest[300];
        sh("mkdir -p %s/recv", sd->root);
        snprintf(dest, sizeof dest, "%s/recv/%s", sd->root, o->title_id);
        if (sx_commit_dir(staging, dest) != SX_OK) { printf("  commit failed\n"); failures++; }
    }
    pthread_mutex_lock(&sd->mu);
    snprintf(sd->got_title[sd->ngot], 16, "%s", o->title_id);
    sd->got_rc[sd->ngot++] = rc;
    pthread_mutex_unlock(&sd->mu);
}

static int cb_resolve(const char *title, char *dir, size_t cap, void *u)
{
    side *sd = u;
    struct stat st;
    snprintf(dir, cap, "%s/src/%s", sd->root, title);
    return (stat(dir, &st) == 0 && S_ISDIR(st.st_mode)) ? 0 : -1;
}

static size_t cb_get_manifest(sx_manifest_entry *out, size_t max, void *u)
{
    side *sd = u;
    size_t n = sd->nman < max ? sd->nman : max;
    memcpy(out, sd->man, n * sizeof *out);
    return n;
}

static void cb_on_manifest(const sx_manifest_entry *e, size_t n, void *u)
{
    side *sd = u;
    pthread_mutex_lock(&sd->mu);
    sd->npeer = n < 8 ? n : 8;
    memcpy(sd->peer_man, e, sd->npeer * sizeof *e);
    sd->man_events++;
    pthread_mutex_unlock(&sd->mu);
}

static int cb_next_command(sx_cmd *c, void *u)
{
    side *sd = u;
    int got = 0;
    pthread_mutex_lock(&sd->mu);
    if (sd->qn > 0) {
        *c = sd->q[0];
        memmove(&sd->q[0], &sd->q[1], (size_t)(sd->qn - 1) * sizeof sd->q[0]);
        sd->qn--;
        got = 1;
    }
    pthread_mutex_unlock(&sd->mu);
    if (got && sd->barrier) { pthread_barrier_t *b = sd->barrier; sd->barrier = NULL; pthread_barrier_wait(b); }
    return got;
}

static void cb_done(const sx_cmd *c, int rc, void *u)
{
    side *sd = u;
    (void)c;
    pthread_mutex_lock(&sd->mu);
    sd->done_rc[sd->ndone++] = rc;
    pthread_mutex_unlock(&sd->mu);
}

static void *worker(void *a)
{
    side *sd = a;
    int rc = sx_session_hello(sd->s);
    if (rc == SX_OK)
        for (;;) { rc = sx_session_step(sd->s, 20); if (rc != 0) break; }
    sd->end_rc = rc;
    return NULL;
}

/* ---- harness ---- */

static void enqueue(side *sd, int type, const char *title, const char *dir)
{
    sx_cmd c;
    memset(&c, 0, sizeof c);
    c.type = type;
    if (title) snprintf(c.title_id, sizeof c.title_id, "%s", title);
    if (dir) snprintf(c.dir, sizeof c.dir, "%s", dir);
    pthread_mutex_lock(&sd->mu);
    sd->q[sd->qn++] = c;
    pthread_mutex_unlock(&sd->mu);
}

static int get(side *sd, volatile int *field)
{
    pthread_mutex_lock(&sd->mu);
    int v = *field;
    pthread_mutex_unlock(&sd->mu);
    return v;
}

static int wait_ge(side *sd, volatile int *field, int target)
{
    for (int i = 0; i < 2000; i++) {          /* up to 10 s */
        if (get(sd, field) >= target) return 1;
        usleep(5000);
    }
    printf("  TIMEOUT waiting for counter >= %d\n", target);
    failures++;
    return 0;
}

static void make_title(const char *root, const char *title, uint32_t salt)
{
    sh("mkdir -p %s/src/%s/sce_sys %s/src/%s/data", root, title, root, title);
    sh("dd if=/dev/urandom of=%s/src/%s/data/slot0.bin bs=1k count=%u 2>/dev/null", root, title, 150 + salt);
    sh("dd if=/dev/urandom of=%s/src/%s/sce_sys/param.sfo bs=1k count=2 2>/dev/null", root, title);
    sh("echo hello-%s > %s/src/%s/note.txt", title, root, title);
}

static void side_init(side *sd, sx_transport *t, const char *name, int primary, const sx_session_cb *cb, volatile int *cancel)
{
    memset(sd, 0, sizeof *sd);
    sd->t = t;
    pthread_mutex_init(&sd->mu, NULL);
    snprintf(sd->root, sizeof sd->root, "%s/%s", T, name);
    sd->primary = primary;
    sd->accept = 1;
    sx_session_cb c = *cb;
    c.user = sd;
    sd->s = sx_session_new(sd->t, primary, &c, cancel);
}

static const sx_session_cb CB = {
    cb_on_offer, cb_on_received, cb_resolve, cb_get_manifest, cb_on_manifest,
    cb_next_command, cb_done, NULL, 0, NULL
};

typedef struct { side A, B; } pair_t;

/* A is the primary. Trees are created before the workers start. */
static void pair_open(pair_t *p, const char *name, int make_trees)
{
    int sv[2];
    char base[200];
    snprintf(base, sizeof base, "%s/%s", T, name);
    sh("rm -rf %s && mkdir -p %s/A %s/B", base, base, base);
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv)) { perror("socketpair"); exit(2); }
    memset(p, 0, sizeof *p);
    sx_transport *ta = NEW_TRANSPORT(sv[0]);
    sx_transport *tb = NEW_TRANSPORT(sv[1]);
    char na[220], nb[220];
    snprintf(na, sizeof na, "%s/A", name);
    snprintf(nb, sizeof nb, "%s/B", name);
    side_init(&p->A, ta, na, 1, &CB, NULL);
    side_init(&p->B, tb, nb, 0, &CB, NULL);
    if (make_trees) {
        make_title(p->A.root, "PCSA00001", 0);
        make_title(p->A.root, "PCSA00002", 40);
        make_title(p->B.root, "PCSB00002", 7);
    }
}

static void pair_start(pair_t *p)
{
    pthread_create(&p->A.th, NULL, worker, &p->A);
    pthread_create(&p->B.th, NULL, worker, &p->B);
}

static void pair_close(pair_t *p)
{
    enqueue(&p->A, SX_CMD_BYE, NULL, NULL);
    pthread_join(p->A.th, NULL);
    pthread_join(p->B.th, NULL);
    CHECK(p->A.end_rc == 1);
    CHECK(p->B.end_rc == 1);
    sx_session_free(p->A.s); sx_session_free(p->B.s);
    sx_transport_free(p->A.t); sx_transport_free(p->B.t);
}

static void dirs_equal(const char *a, const char *b) { sh("diff -r %s %s", a, b); }

/* ---- tests ---- */

static void test_push_both_ways(void)
{
    printf("push in both directions over one session\n");
    pair_t p; pair_open(&p, "push", 1); pair_start(&p);
    char d1[300], d2[300], r1[300], r2[300];
    snprintf(d1, sizeof d1, "%s/src/PCSA00001", p.A.root);
    snprintf(r1, sizeof r1, "%s/recv/PCSA00001", p.B.root);
    snprintf(d2, sizeof d2, "%s/src/PCSB00002", p.B.root);
    snprintf(r2, sizeof r2, "%s/recv/PCSB00002", p.A.root);
    enqueue(&p.A, SX_CMD_PUSH, "PCSA00001", d1);
    wait_ge(&p.A, &p.A.ndone, 1); wait_ge(&p.B, &p.B.ngot, 1);
    CHECK(p.A.done_rc[0] == SX_OK && p.B.got_rc[0] == SX_OK && !strcmp(p.B.got_title[0], "PCSA00001"));
    dirs_equal(d1, r1);
    enqueue(&p.B, SX_CMD_PUSH, "PCSB00002", d2);
    wait_ge(&p.B, &p.B.ndone, 1); wait_ge(&p.A, &p.A.ngot, 1);
    CHECK(p.B.done_rc[0] == SX_OK && p.A.got_rc[0] == SX_OK);
    dirs_equal(d2, r2);
    pair_close(&p);
}

static void test_push_member(void)
{
    printf("push one file of a folder (a backup archive)\n");
    pair_t p; pair_open(&p, "member", 1); pair_start(&p);
    char base[300], r[300], dir[300];
    snprintf(base, sizeof base, "%s/src", p.A.root);
    snprintf(dir, sizeof dir, "%s", base);
    /* the file is sent with its path below `dir`, so the receiver can put it back in the same place */
    sx_cmd c;
    memset(&c, 0, sizeof c);
    c.type = SX_CMD_PUSH;
    snprintf(c.title_id, sizeof c.title_id, "PCSA00001");
    snprintf(c.dir, sizeof c.dir, "%s", dir);
    snprintf(c.member, sizeof c.member, "PCSA00001/data/slot0.bin");
    pthread_mutex_lock(&p.A.mu); p.A.q[p.A.qn++] = c; pthread_mutex_unlock(&p.A.mu);
    wait_ge(&p.A, &p.A.ndone, 1); wait_ge(&p.B, &p.B.ngot, 1);
    CHECK(p.A.done_rc[0] == SX_OK && p.B.got_rc[0] == SX_OK);
    snprintf(r, sizeof r, "%s/recv/PCSA00001/PCSA00001/data/slot0.bin", p.B.root);
    struct stat st;
    CHECK(stat(r, &st) == 0);
    snprintf(r, sizeof r, "%s/recv/PCSA00001/PCSA00001/note.txt", p.B.root);
    CHECK(stat(r, &st) != 0);                                            /* nothing else travelled */
    snprintf(r, sizeof r, "%s/recv/PCSA00001/PCSA00001/sce_sys", p.B.root);
    CHECK(stat(r, &st) != 0);
    /* an unsafe or missing member is refused locally and the session goes on */
    snprintf(c.member, sizeof c.member, "../evil");
    pthread_mutex_lock(&p.A.mu); p.A.q[p.A.qn++] = c; pthread_mutex_unlock(&p.A.mu);
    wait_ge(&p.A, &p.A.ndone, 2);
    CHECK(p.A.done_rc[1] != SX_OK);
    snprintf(c.member, sizeof c.member, "PCSA00001/nope.bin");
    pthread_mutex_lock(&p.A.mu); p.A.q[p.A.qn++] = c; pthread_mutex_unlock(&p.A.mu);
    wait_ge(&p.A, &p.A.ndone, 3);
    CHECK(p.A.done_rc[2] != SX_OK);
    pair_close(&p);
}

static void test_pull(void)
{
    printf("pull: ask the peer to send a title\n");
    pair_t p; pair_open(&p, "pull", 1); pair_start(&p);
    char d[300], r[300];
    snprintf(d, sizeof d, "%s/src/PCSB00002", p.B.root);
    snprintf(r, sizeof r, "%s/recv/PCSB00002", p.A.root);
    enqueue(&p.A, SX_CMD_PULL, "PCSB00002", NULL);
    wait_ge(&p.A, &p.A.ndone, 1);
    CHECK(p.A.done_rc[0] == SX_OK && p.A.ngot == 1);
    dirs_equal(d, r);
    enqueue(&p.A, SX_CMD_PULL, "NOPE0001", NULL);
    wait_ge(&p.A, &p.A.ndone, 2);
    CHECK(p.A.done_rc[1] == SX_ERR_NOTFOUND);
    pair_close(&p);
}

static void test_decline_then_retry(void)
{
    printf("decline keeps the session alive\n");
    pair_t p; pair_open(&p, "decl", 1); pair_start(&p);
    char d[300];
    snprintf(d, sizeof d, "%s/src/PCSA00001", p.A.root);
    p.B.accept = 0;
    enqueue(&p.A, SX_CMD_PUSH, "PCSA00001", d);
    wait_ge(&p.A, &p.A.ndone, 1);
    CHECK(p.A.done_rc[0] == SX_ERR_REJECTED && p.B.ngot == 0);
    p.B.accept = 1;
    enqueue(&p.A, SX_CMD_PUSH, "PCSA00001", d);
    wait_ge(&p.A, &p.A.ndone, 2); wait_ge(&p.B, &p.B.ngot, 1);
    CHECK(p.A.done_rc[1] == SX_OK && p.B.got_rc[0] == SX_OK);
    pair_close(&p);
}

static void test_manifest(void)
{
    printf("manifest exchange\n");
    pair_t p; pair_open(&p, "man", 0); pair_start(&p);
    memset(p.A.man, 0, sizeof p.A.man);
    snprintf(p.A.man[0].title_id, 16, "PCSA00001"); memset(p.A.man[0].hash, 0x11, 32); p.A.man[0].mtime = 1000; p.A.man[0].bytes = 123; p.A.man[0].files = 3;
    snprintf(p.A.man[1].title_id, 16, "PCSA00002"); memset(p.A.man[1].hash, 0x22, 32); p.A.man[1].mtime = -5;
    p.A.nman = 2;
    snprintf(p.B.man[0].title_id, 16, "PCSB00002"); memset(p.B.man[0].hash, 0x33, 32); p.B.man[0].mtime = 77; p.B.nman = 1;
    enqueue(&p.A, SX_CMD_MANIFEST, NULL, NULL);
    wait_ge(&p.A, &p.A.ndone, 1); wait_ge(&p.B, &p.B.man_events, 1); wait_ge(&p.A, &p.A.man_events, 1);
    CHECK(p.B.npeer == 2 && !strcmp(p.B.peer_man[0].title_id, "PCSA00001") && p.B.peer_man[0].hash[5] == 0x11);
    CHECK(p.B.peer_man[0].mtime == 1000 && p.B.peer_man[0].bytes == 123 && p.B.peer_man[0].files == 3);
    CHECK(!strcmp(p.B.peer_man[1].title_id, "PCSA00002") && p.B.peer_man[1].mtime == -5);
    CHECK(p.A.npeer == 1 && !strcmp(p.A.peer_man[0].title_id, "PCSB00002") && p.A.peer_man[0].hash[31] == 0x33);
    pair_close(&p);
}

static void test_collision(void)
{
    printf("simultaneous pushes: the primary wins, the other retries\n");
    int collisions = 0, forced = 10;
    for (int it = 0; it < 25; it++) {
        pair_t p; pair_open(&p, "coll", 1);
        pthread_barrier_t bar;
        int use_barrier = it < forced;   /* forced rounds: both start after the barrier = guaranteed collision */
        if (use_barrier) { pthread_barrier_init(&bar, NULL, 2); p.A.barrier = &bar; p.B.barrier = &bar; }
        char da[300], db[300];
        snprintf(da, sizeof da, "%s/src/PCSA00001", p.A.root);
        snprintf(db, sizeof db, "%s/src/PCSB00002", p.B.root);
        enqueue(&p.A, SX_CMD_PUSH, "PCSA00001", da);   /* both commands are queued before the workers start */
        enqueue(&p.B, SX_CMD_PUSH, "PCSB00002", db);
        pair_start(&p);
        wait_ge(&p.A, &p.A.ndone, 1); wait_ge(&p.B, &p.B.ndone, 1);
        CHECK(p.A.done_rc[0] == SX_OK);                                    /* primary never loses */
        CHECK(p.B.done_rc[0] == SX_OK || p.B.done_rc[0] == SX_ERR_BUSY);
        if (use_barrier) CHECK(p.B.done_rc[0] == SX_ERR_BUSY);             /* forced: must collide */
        if (p.B.done_rc[0] == SX_ERR_BUSY) {
            collisions++;
            enqueue(&p.B, SX_CMD_PUSH, "PCSB00002", db);               /* retry */
            wait_ge(&p.B, &p.B.ndone, 2);
            CHECK(p.B.done_rc[1] == SX_OK);
        }
        wait_ge(&p.A, &p.A.ngot, 1); wait_ge(&p.B, &p.B.ngot, 1);
        CHECK(p.A.got_rc[0] == SX_OK && p.B.got_rc[0] == SX_OK);
        char r1[300], r2[300];
        snprintf(r1, sizeof r1, "%s/recv/PCSA00001", p.B.root);
        snprintf(r2, sizeof r2, "%s/recv/PCSB00002", p.A.root);
        dirs_equal(da, r1); dirs_equal(db, r2);
        pair_close(&p);
        if (use_barrier) pthread_barrier_destroy(&bar);
        if (failures) break;
    }
    printf("  (collisions hit: %d of 25 rounds, %d of them forced)\n", collisions, forced);
}

static void test_push_and_pull_crossing(void)
{
    printf("a push and a pull crossing on the wire\n");
    for (int it = 0; it < 15; it++) {
        pair_t p; pair_open(&p, "cross", 1);
        char da[300];
        snprintf(da, sizeof da, "%s/src/PCSA00001", p.A.root);
        enqueue(&p.A, SX_CMD_PUSH, "PCSA00001", da);
        enqueue(&p.B, SX_CMD_PULL, "PCSA00002", NULL);   /* B asks A for a different title meanwhile */
        pair_start(&p);
        wait_ge(&p.A, &p.A.ndone, 1);
        wait_ge(&p.B, &p.B.ndone, 1);
        wait_ge(&p.B, &p.B.ngot, 2);
        CHECK(p.A.done_rc[0] == SX_OK && p.B.done_rc[0] == SX_OK);
        char r1[300], r2[300], s2[300];
        snprintf(r1, sizeof r1, "%s/recv/PCSA00001", p.B.root);
        snprintf(r2, sizeof r2, "%s/recv/PCSA00002", p.B.root);
        snprintf(s2, sizeof s2, "%s/src/PCSA00002", p.A.root);
        dirs_equal(da, r1); dirs_equal(s2, r2);
        pair_close(&p);
        if (failures) break;
    }
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);   /* progress stays visible if a test hangs */
    sh("rm -rf %s && mkdir -p %s", T, T);
    test_push_both_ways();
    test_push_member();
    test_pull();
    test_decline_then_retry();
    test_manifest();
    test_collision();
    test_push_and_pull_crossing();
    printf(failures ? "\n%d FAILURE(S)\n" : "\nALL PASSED\n", failures);
    return failures != 0;
}
