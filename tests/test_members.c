// SPDX-License-Identifier: GPL-3.0-or-later
#define _GNU_SOURCE
#include "../src/core/transfer.h"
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
static const char *T = "/tmp/sx_members_test";

static void sh(const char *fmt, ...)
{
    char cmd[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(cmd, sizeof cmd, fmt, ap);
    va_end(ap);
    if (system(cmd)) { printf("  cmd failed: %s\n", cmd); failures++; }
}

static int exists(const char *p) { struct stat st; return lstat(p, &st) == 0; }

static int content_is(const char *path, const char *want)
{
    char buf[256] = {0};
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    return strcmp(buf, want) == 0;
}

/* RetroArch-like layout: saves of several games share savefiles/ and savestates/ */
static void make_ra(const char *base)
{
    sh("rm -rf %s && mkdir -p %s/savefiles/gba %s/savestates %s/cores", base, base, base, base);
    sh("printf 'mario-sram' > %s/savefiles/Mario.srm", base);
    sh("printf 'zelda-sram' > %s/savefiles/Zelda.srm", base);
    sh("printf 'mario-core-sorted' > %s/savefiles/gba/Mario.rtc", base);
    sh("printf 'mario-state' > %s/savestates/Mario.state1", base);
    sh("printf 'zelda-state' > %s/savestates/Zelda.state1", base);
    sh("printf 'binary core' > %s/cores/core.so", base);
}

static void test_hash_members(void)
{
    printf("member hash\n");
    char base[200];
    snprintf(base, sizeof base, "%s/h", T);
    make_ra(base);
    const char *m1[] = { "savefiles/Mario.srm", "savestates/Mario.state1" };
    const char *m1r[] = { "savestates/Mario.state1", "savefiles/Mario.srm" };   /* other order */
    uint8_t a[32], b[32], c[32];
    uint64_t bytes = 0; uint32_t files = 0;
    CHECK(sx_tree_hash_members(base, m1, 2, NULL, NULL, a, &bytes, &files) == SX_OK);
    CHECK(files == 2 && bytes == strlen("mario-sram") + strlen("mario-state"));
    CHECK(sx_tree_hash_members(base, m1r, 2, NULL, NULL, b, NULL, NULL) == SX_OK && memcmp(a, b, 32) == 0);
    sh("printf 'zelda-changed' > %s/savefiles/Zelda.srm", base);                  /* not a member: no effect */
    CHECK(sx_tree_hash_members(base, m1, 2, NULL, NULL, c, NULL, NULL) == SX_OK && memcmp(a, c, 32) == 0);
    sh("printf 'mario-sram2' > %s/savefiles/Mario.srm", base);                    /* a member: changes it */
    CHECK(sx_tree_hash_members(base, m1, 2, NULL, NULL, c, NULL, NULL) == SX_OK && memcmp(a, c, 32) != 0);
    /* a folder member contributes everything below it */
    const char *dm[] = { "savefiles" };
    CHECK(sx_tree_hash_members(base, dm, 1, NULL, NULL, a, NULL, &files) == SX_OK && files == 3);
    /* unsafe or missing members are refused */
    const char *bad1[] = { "../etc" }, *bad2[] = { "/abs" }, *bad3[] = { "savefiles/nope.srm" };
    CHECK(sx_tree_hash_members(base, bad1, 1, NULL, NULL, a, NULL, NULL) == SX_ERR_PATH);
    CHECK(sx_tree_hash_members(base, bad2, 1, NULL, NULL, a, NULL, NULL) == SX_ERR_PATH);
    CHECK(sx_tree_hash_members(base, bad3, 1, NULL, NULL, a, NULL, NULL) != SX_OK);
}

typedef struct { sx_transport *t; const char *staging; int rc; } rx_args;
static void *rx_thread(void *a)
{
    rx_args *r = a;
    r->rc = sx_recv_dir(r->t, r->staging, 1 << 30, NULL, NULL, NULL, NULL, NULL);
    r->t->close(r->t);
    return NULL;
}

static void test_send_members(void)
{
    printf("send a member set: only the members travel\n");
    char base[200], stage[200];
    snprintf(base, sizeof base, "%s/s", T);
    snprintf(stage, sizeof stage, "%s/s_stage", T);
    make_ra(base);
    sh("rm -rf %s", stage);
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    sx_transport *a = sx_transport_fd_new(sv[0]), *b = sx_transport_fd_new(sv[1]);
    rx_args r = { b, stage, -99 };
    pthread_t th;
    pthread_create(&th, NULL, rx_thread, &r);
    const char *m[] = { "savefiles/Mario.srm", "savefiles/gba/Mario.rtc", "savestates/Mario.state1" };
    int rc = sx_send_members(a, base, m, 3, "RA_00000001", NULL, NULL, NULL);
    pthread_join(th, NULL);
    CHECK(rc == SX_OK && r.rc == SX_OK);
    char p[300];
    snprintf(p, sizeof p, "%s/savefiles/Mario.srm", stage); CHECK(content_is(p, "mario-sram"));
    snprintf(p, sizeof p, "%s/savefiles/gba/Mario.rtc", stage); CHECK(content_is(p, "mario-core-sorted"));
    snprintf(p, sizeof p, "%s/savestates/Mario.state1", stage); CHECK(content_is(p, "mario-state"));
    snprintf(p, sizeof p, "%s/savefiles/Zelda.srm", stage); CHECK(!exists(p));          /* not a member */
    snprintf(p, sizeof p, "%s/cores", stage); CHECK(!exists(p));
    sx_transport_free(a); sx_transport_free(b);
}

static void test_commit_files(void)
{
    printf("commit, one file per member (RetroArch)\n");
    char stage[200], base[200], bak[200], p[300];
    snprintf(stage, sizeof stage, "%s/c1_stage", T);
    snprintf(base, sizeof base, "%s/c1", T);
    snprintf(bak, sizeof bak, "%s/c1_backup", T);
    make_ra(base);
    sh("rm -rf %s %s && mkdir -p %s/savefiles/gba %s/savestates", bak, stage, stage, stage);
    sh("printf 'mario-NEW' > %s/savefiles/Mario.srm && printf 'rtc-NEW' > %s/savefiles/gba/Mario.rtc"
       " && printf 'state-NEW' > %s/savestates/Mario.state2", stage, stage, stage);
    CHECK(sx_commit_members(stage, base, bak, 0) == SX_OK);
    snprintf(p, sizeof p, "%s/savefiles/Mario.srm", base); CHECK(content_is(p, "mario-NEW"));
    snprintf(p, sizeof p, "%s/savefiles/gba/Mario.rtc", base); CHECK(content_is(p, "rtc-NEW"));
    snprintf(p, sizeof p, "%s/savestates/Mario.state2", base); CHECK(content_is(p, "state-NEW"));       /* new file */
    snprintf(p, sizeof p, "%s/savefiles/Zelda.srm", base); CHECK(content_is(p, "zelda-sram"));         /* other games untouched */
    snprintf(p, sizeof p, "%s/savestates/Zelda.state1", base); CHECK(content_is(p, "zelda-state"));
    snprintf(p, sizeof p, "%s/savestates/Mario.state1", base); CHECK(content_is(p, "mario-state"));    /* not in the update: kept */
    snprintf(p, sizeof p, "%s/cores/core.so", base); CHECK(content_is(p, "binary core"));
    snprintf(p, sizeof p, "%s/savefiles/Mario.srm", bak); CHECK(content_is(p, "mario-sram"));          /* old copy saved */
    snprintf(p, sizeof p, "%s/savefiles/gba/Mario.rtc", bak); CHECK(content_is(p, "mario-core-sorted"));
    snprintf(p, sizeof p, "%s/savestates/Mario.state2", bak); CHECK(!exists(p));                       /* nothing to back up */
    CHECK(!exists(stage));                                                                              /* staging removed */

    /* a second update replaces the older backup with the copy that was just replaced */
    sh("mkdir -p %s/savefiles && printf 'mario-NEWER' > %s/savefiles/Mario.srm", stage, stage);
    CHECK(sx_commit_members(stage, base, bak, 0) == SX_OK);
    snprintf(p, sizeof p, "%s/savefiles/Mario.srm", base); CHECK(content_is(p, "mario-NEWER"));
    snprintf(p, sizeof p, "%s/savefiles/Mario.srm", bak); CHECK(content_is(p, "mario-NEW"));
}

static void test_commit_folders(void)
{
    printf("commit, one folder per member (PSP slots, Vita saves)\n");
    char stage[200], base[200], bak[200], p[300];
    snprintf(stage, sizeof stage, "%s/c2_stage", T);
    snprintf(base, sizeof base, "%s/c2", T);
    snprintf(bak, sizeof bak, "%s/c2_backup", T);
    sh("rm -rf %s %s %s && mkdir -p %s/ULUS10041DATA00 %s/ULUS10041PROFILE %s/UCES00001DATA00", base, bak, stage, base, base, base);
    sh("printf old-a > %s/ULUS10041DATA00/a.bin && printf old-stale > %s/ULUS10041DATA00/stale.bin"
       " && printf old-p > %s/ULUS10041PROFILE/p.bin && printf other > %s/UCES00001DATA00/o.bin", base, base, base, base);
    sh("mkdir -p %s/ULUS10041DATA00 && printf new-a > %s/ULUS10041DATA00/a.bin", stage, stage);
    CHECK(sx_commit_members(stage, base, bak, 1) == SX_OK);
    snprintf(p, sizeof p, "%s/ULUS10041DATA00/a.bin", base); CHECK(content_is(p, "new-a"));
    snprintf(p, sizeof p, "%s/ULUS10041DATA00/stale.bin", base); CHECK(!exists(p));          /* the whole folder was replaced */
    snprintf(p, sizeof p, "%s/ULUS10041PROFILE/p.bin", base); CHECK(content_is(p, "old-p"));   /* other slot of the game: kept */
    snprintf(p, sizeof p, "%s/UCES00001DATA00/o.bin", base); CHECK(content_is(p, "other"));    /* other game: kept */
    snprintf(p, sizeof p, "%s/ULUS10041DATA00/stale.bin", bak); CHECK(content_is(p, "old-stale"));
    snprintf(p, sizeof p, "%s/ULUS10041DATA00/a.bin", bak); CHECK(content_is(p, "old-a"));
}

static void test_commit_rollback(void)
{
    printf("commit failure rolls everything back\n");
    char stage[200], base[200], bak[200], p[300];
    snprintf(stage, sizeof stage, "%s/c3_stage", T);
    snprintf(base, sizeof base, "%s/c3", T);
    snprintf(bak, sizeof bak, "%s/c3_backup", T);
    sh("rm -rf %s %s %s && mkdir -p %s %s/aaa %s/zzz", base, bak, stage, base, stage, stage);
    sh("printf OLD-ok > %s/ok.txt", base);
    sh("printf NEW-ok > %s/ok.txt", stage);
    /* members are installed in sorted order: "ok.txt" first, then "zzz/f.txt"; there "zzz" is a FILE
     * in base, so its parent folder cannot be created and the second member fails */
    sh("printf blocker > %s/zzz && printf NEW-z > %s/zzz/f.txt", base, stage);
    CHECK(sx_commit_members(stage, base, bak, 0) != SX_OK);
    snprintf(p, sizeof p, "%s/ok.txt", base); CHECK(content_is(p, "OLD-ok"));    /* first member restored */
    snprintf(p, sizeof p, "%s/zzz", base); CHECK(content_is(p, "blocker"));       /* untouched */
    snprintf(p, sizeof p, "%s/ok.txt", stage); CHECK(content_is(p, "NEW-ok"));      /* received data kept for a retry */
    snprintf(p, sizeof p, "%s/zzz/f.txt", stage); CHECK(content_is(p, "NEW-z"));
    snprintf(p, sizeof p, "%s/ok.txt", bak); CHECK(!exists(p));                    /* no stray backup left behind */
    /* after the blocker is removed the same staging folder installs fine */
    sh("rm -f %s/zzz", base);
    CHECK(sx_commit_members(stage, base, bak, 0) == SX_OK);
    snprintf(p, sizeof p, "%s/ok.txt", base); CHECK(content_is(p, "NEW-ok"));
    snprintf(p, sizeof p, "%s/zzz/f.txt", base); CHECK(content_is(p, "NEW-z"));
    snprintf(p, sizeof p, "%s/ok.txt", bak); CHECK(content_is(p, "OLD-ok"));
}

static void test_commit_new_member(void)
{
    printf("commit into an empty destination, nothing to back up\n");
    char stage[200], base[200], bak[200], p[300];
    snprintf(stage, sizeof stage, "%s/c4_stage", T);
    snprintf(base, sizeof base, "%s/c4/deep/er", T);       /* the base does not exist yet */
    snprintf(bak, sizeof bak, "%s/c4_backup", T);
    sh("rm -rf %s/c4 %s %s && mkdir -p %s/PCSB00079/sce_sys && printf x > %s/PCSB00079/sce_sys/param.sfo", T, bak, stage, stage, stage);
    CHECK(sx_commit_members(stage, base, bak, 1) == SX_OK);
    snprintf(p, sizeof p, "%s/PCSB00079/sce_sys/param.sfo", base); CHECK(content_is(p, "x"));
    CHECK(!exists(bak));                                  /* no backup folder is created when there is nothing to back up */
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    sh("rm -rf %s && mkdir -p %s", T, T);
    test_hash_members();
    test_send_members();
    test_commit_files();
    test_commit_folders();
    test_commit_rollback();
    test_commit_new_member();
    printf(failures ? "\n%d FAILURE(S)\n" : "\nALL PASSED\n", failures);
    return failures != 0;
}
