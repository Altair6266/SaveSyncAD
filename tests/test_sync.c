// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/core/syncstate.h"
#include "../src/core/transfer.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("  FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

static sx_ver V(int present, uint8_t tag) { sx_ver v; memset(&v, 0, sizeof v); v.present = present; memset(v.hash, tag, 32); return v; }

static void test_status(void)
{
    printf("status table\n");
    sx_ver none = V(0, 0), a = V(1, 0xA1), b = V(1, 0xB2), c = V(1, 0xC3);
    CHECK(sx_sync_status(&none, &none, &none) == SX_ST_NONE);
    CHECK(sx_sync_status(NULL, NULL, NULL) == SX_ST_NONE);
    CHECK(sx_sync_status(&a, &none, &none) == SX_ST_LOCAL_ONLY);
    CHECK(sx_sync_status(&none, &a, &none) == SX_ST_CLOUD_ONLY);
    CHECK(sx_sync_status(&a, &a, &none) == SX_ST_SYNCED);
    CHECK(sx_sync_status(&a, &a, &b) == SX_ST_SYNCED);
    CHECK(sx_sync_status(&a, &b, &a) == SX_ST_DOWNLOAD); /* remote changed */
    CHECK(sx_sync_status(&b, &a, &a) == SX_ST_UPLOAD);   /* local changed */
    CHECK(sx_sync_status(&a, &b, &c) == SX_ST_CONFLICT); /* both changed */
    CHECK(sx_sync_status(&a, &b, &none) == SX_ST_CONFLICT); /* never synced */
    CHECK(sx_sync_status(&a, &b, NULL) == SX_ST_CONFLICT);
}

static void test_actions(void)
{
    printf("auto actions\n");
    CHECK(sx_auto_action(SX_ST_UPLOAD, 0) == SX_ACT_PUSH);
    CHECK(sx_auto_action(SX_ST_LOCAL_ONLY, 0) == SX_ACT_PUSH);
    CHECK(sx_auto_action(SX_ST_DOWNLOAD, 0) == SX_ACT_PULL);
    CHECK(sx_auto_action(SX_ST_CLOUD_ONLY, 0) == SX_ACT_NONE);
    CHECK(sx_auto_action(SX_ST_CLOUD_ONLY, 1) == SX_ACT_PULL);
    CHECK(sx_auto_action(SX_ST_CONFLICT, 1) == SX_ACT_NONE);  /* never automatic */
    CHECK(sx_auto_action(SX_ST_SYNCED, 1) == SX_ACT_NONE);
    CHECK(sx_auto_action(SX_ST_NONE, 1) == SX_ACT_NONE);
}

static void sh(const char *cmd) { if (system(cmd)) { printf("  cmd failed: %s\n", cmd); failures++; } }

static int skip_sys(const char *rel, void *u) { (void)u; return strncmp(rel, "sce_pfs/", 8) != 0 && strcmp(rel, "sce_sys/keystone") != 0; }

static int hash_of(const char *dir, uint8_t out[32]) { return sx_tree_hash(dir, NULL, NULL, out, NULL, NULL); }

static void test_tree_hash(void)
{
    printf("tree hash\n");
    const char *T = "/tmp/sx_sync_test";
    char cmd[512];
    snprintf(cmd, sizeof cmd, "rm -rf %s && mkdir -p %s/a/sub %s/b/sub %s/c/sub", T, T, T, T);
    sh(cmd);
    /* A and B: same content, files created in a different order; empty dir in A only */
    snprintf(cmd, sizeof cmd, "cd %s && echo one > a/f1 && echo two > a/sub/f2 && mkdir a/emptydir"
                              " && echo two > b/sub/f2 && echo one > b/f1", T);
    sh(cmd);
    /* C: one byte different */
    snprintf(cmd, sizeof cmd, "cd %s && echo one > c/f1 && echo twO > c/sub/f2", T);
    sh(cmd);
    uint8_t ha[32], hb[32], hc[32], h2[32];
    char da[128], db[128], dc[128];
    snprintf(da, sizeof da, "%s/a", T); snprintf(db, sizeof db, "%s/b", T); snprintf(dc, sizeof dc, "%s/c", T);
    CHECK(hash_of(da, ha) == SX_OK);
    CHECK(hash_of(db, hb) == SX_OK);
    CHECK(hash_of(dc, hc) == SX_OK);
    CHECK(memcmp(ha, hb, 32) == 0);   /* order and empty dirs do not matter */
    CHECK(memcmp(ha, hc, 32) != 0);   /* content does */
    CHECK(hash_of(da, h2) == SX_OK && memcmp(ha, h2, 32) == 0); /* stable */

    /* rename changes the hash */
    snprintf(cmd, sizeof cmd, "mv %s/b/f1 %s/b/f1x", T, T); sh(cmd);
    CHECK(hash_of(db, hb) == SX_OK && memcmp(ha, hb, 32) != 0);

    /* filter: system files can be excluded from the hash. D is A plus the
     * files skip_sys() rejects; filtered hash(D) must equal hash(A). */
    snprintf(cmd, sizeof cmd, "cd %s && cp -r a d && mkdir -p d/sce_pfs d/sce_sys && echo x > d/sce_pfs/files.db"
                              " && echo k > d/sce_sys/keystone", T);
    sh(cmd);
    char dd[128];
    snprintf(dd, sizeof dd, "%s/d", T);
    uint8_t hd[32], hdf[32];
    uint64_t total = 0, total_a = 0;
    uint32_t cnt = 0, cnt_a = 0;
    CHECK(hash_of(dd, hd) == SX_OK && memcmp(ha, hd, 32) != 0);             /* unfiltered sees them */
    CHECK(sx_tree_hash(dd, skip_sys, NULL, hdf, &total, &cnt) == SX_OK);
    CHECK(sx_tree_hash(da, NULL, NULL, h2, &total_a, &cnt_a) == SX_OK);
    CHECK(memcmp(ha, hdf, 32) == 0);                                       /* filtered == A */
    CHECK(cnt == cnt_a && total == total_a && cnt == 2);

    CHECK(sx_tree_hash("/tmp/sx_sync_test/does_not_exist", NULL, NULL, h2, NULL, NULL) != SX_OK);
}

int main(void)
{
    test_status();
    test_actions();
    test_tree_hash();
    printf(failures ? "\n%d FAILURE(S)\n" : "\nALL PASSED\n", failures);
    return failures != 0;
}
