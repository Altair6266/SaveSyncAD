// SPDX-License-Identifier: GPL-3.0-or-later
#define _GNU_SOURCE
#include "../src/core/kvstore.h"
#include "../src/core/library.h"
#include "../src/core/proto.h"
#include "../src/core/sfo.h"
#include "../src/core/syncstate.h"
#include "../src/core/transfer.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("  FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)
static const char *T = "/tmp/sx_lib_test";

static void sh(const char *fmt, ...)
{
    char cmd[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(cmd, sizeof cmd, fmt, ap);
    va_end(ap);
    if (system(cmd)) { printf("  cmd failed: %s\n", cmd); failures++; }
}

/* Build a PSF with TITLE_ID, TITLE and (optionally) ACCOUNT_ID, like the console does. */
static void write_sfo(const char *path, const char *title_id, const char *title, int with_aid, uint64_t aid)
{
    uint8_t buf[2048];
    memset(buf, 0, sizeof buf);
    int n = 0;
    const char *keys[3]; uint16_t fmt[3]; uint32_t len[3], maxl[3];
    const void *data[3];
    char tid[16] = {0}, tt[128] = {0};
    uint8_t aidb[8];
    snprintf(tid, sizeof tid, "%s", title_id);
    snprintf(tt, sizeof tt, "%s", title);
    if (with_aid) { sx_put64(aidb, aid); keys[n] = "ACCOUNT_ID"; fmt[n] = 0x0004; len[n] = 8; maxl[n] = 8; data[n] = aidb; n++; }
    keys[n] = "TITLE"; fmt[n] = 0x0204; len[n] = (uint32_t)strlen(tt) + 1; maxl[n] = 128; data[n] = tt; n++;
    keys[n] = "TITLE_ID"; fmt[n] = 0x0204; len[n] = (uint32_t)strlen(tid) + 1; maxl[n] = 16; data[n] = tid; n++;

    uint32_t kt = 20 + 16u * (uint32_t)n, koff = 0;
    uint16_t koffs[3];
    for (int i = 0; i < n; i++) { koffs[i] = (uint16_t)koff; koff += (uint32_t)strlen(keys[i]) + 1; }
    uint32_t dt = (kt + koff + 3) & ~3u, doff = 0;
    sx_put32(buf, 0x46535000u); sx_put32(buf + 4, 0x101); sx_put32(buf + 8, kt); sx_put32(buf + 12, dt); sx_put32(buf + 16, (uint32_t)n);
    for (int i = 0; i < n; i++) {
        uint8_t *e = buf + 20 + 16 * i;
        sx_put16(e, koffs[i]); sx_put16(e + 2, fmt[i]); sx_put32(e + 4, len[i]); sx_put32(e + 8, maxl[i]); sx_put32(e + 12, doff);
        memcpy(buf + kt + koffs[i], keys[i], strlen(keys[i]) + 1);
        memcpy(buf + dt + doff, data[i], len[i]);
        doff += maxl[i];
    }
    FILE *f = fopen(path, "wb");
    if (!f) { printf("  FAIL: cannot create %s\n", path); failures++; return; }
    fwrite(buf, 1, dt + doff, f);
    fclose(f);
}

static void test_sfo(void)
{
    printf("sfo reader\n");
    char p[256], s[128];
    uint64_t aid = 0;
    snprintf(p, sizeof p, "%s/a.sfo", T);
    write_sfo(p, "PCSB00079", "Rayman\nOrigins", 1, 0x1122334455667788ull);
    sx_sfo *f = sx_sfo_load(p);
    CHECK(f != NULL);
    CHECK(sx_sfo_get_string(f, "TITLE_ID", s, sizeof s) == 0 && !strcmp(s, "PCSB00079"));
    CHECK(sx_sfo_get_string(f, "TITLE", s, sizeof s) == 0 && !strcmp(s, "Rayman\nOrigins"));
    CHECK(sx_sfo_get_string(f, "NOPE", s, sizeof s) != 0);
    CHECK(sx_sfo_get_string(f, "ACCOUNT_ID", s, sizeof s) != 0);         /* not a string */
    CHECK(sx_sfo_get_u64(f, "ACCOUNT_ID", &aid) == 0 && aid == 0x1122334455667788ull);
    CHECK(sx_sfo_get_string(f, "TITLE", s, 4) == 0 && !strcmp(s, "Ray")); /* truncates, stays terminated */
    sx_sfo_free(f);

    CHECK(sx_sfo_set_u64_file(p, "ACCOUNT_ID", 0xAABBCCDDEEFF0011ull) == 0);
    CHECK(sx_sfo_set_u64_file(p, "ACCOUNT_ID", 0xAABBCCDDEEFF0011ull) == 1);   /* already equal */
    CHECK(sx_sfo_set_u64_file(p, "TITLE", 1) == -1);                          /* a text field must never be patched */
    CHECK(sx_sfo_set_u64_file(p, "TITLE_ID", 1) == -1);
    f = sx_sfo_load(p);
    CHECK(f && sx_sfo_get_u64(f, "ACCOUNT_ID", &aid) == 0 && aid == 0xAABBCCDDEEFF0011ull);
    CHECK(f && sx_sfo_get_string(f, "TITLE", s, sizeof s) == 0 && !strcmp(s, "Rayman\nOrigins")); /* rest untouched */
    sx_sfo_free(f);
    CHECK(sx_sfo_set_u64_file(p, "MISSING", 1) == -1);
}

static void test_sfo_hostile(void)
{
    printf("sfo reader: damaged and hostile files\n");
    char p[256], q[256], s[64];
    snprintf(p, sizeof p, "%s/ok.sfo", T);
    write_sfo(p, "PCSB00079", "Game", 1, 7);
    FILE *f = fopen(p, "rb");
    uint8_t good[2048];
    size_t n = fread(good, 1, sizeof good, f);
    fclose(f);

    snprintf(q, sizeof q, "%s/bad.sfo", T);
    CHECK(sx_sfo_load("/tmp/sx_lib_test/does_not_exist") == NULL);
    /* truncated at several points: header, index, tables */
    size_t cuts[] = { 0, 10, 19, 20, 40, 60, n - 1 };
    for (size_t c = 0; c < sizeof cuts / sizeof cuts[0]; c++) {
        f = fopen(q, "wb"); fwrite(good, 1, cuts[c], f); fclose(f);
        sx_sfo *x = sx_sfo_load(q);
        if (x) { uint64_t a; sx_sfo_get_string(x, "TITLE", s, sizeof s); sx_sfo_get_u64(x, "ACCOUNT_ID", &a); sx_sfo_free(x); }
    }
    /* wrong magic */
    uint8_t bad[2048]; memcpy(bad, good, n); bad[1] = 'X';
    f = fopen(q, "wb"); fwrite(bad, 1, n, f); fclose(f);
    CHECK(sx_sfo_load(q) == NULL);
    /* entry 0 (ACCOUNT_ID) has its key offset outside the file: that key is not found, the others still work */
    memcpy(bad, good, n); sx_put16(bad + 20, 0xFFF0);
    f = fopen(q, "wb"); fwrite(bad, 1, n, f); fclose(f);
    sx_sfo *x = sx_sfo_load(q);
    CHECK(x != NULL);
    if (x) {
        uint64_t a;
        CHECK(sx_sfo_get_u64(x, "ACCOUNT_ID", &a) != 0);
        CHECK(sx_sfo_get_string(x, "TITLE", s, sizeof s) == 0 && !strcmp(s, "Game"));
        sx_sfo_free(x);
    }
    /* every data offset far outside the file: nothing is readable, nothing crashes */
    memcpy(bad, good, n); sx_put32(bad + 20 + 12, 0x7FFFFFF0u); sx_put32(bad + 36 + 12, 0x7FFFFFF0u); sx_put32(bad + 52 + 12, 0x7FFFFFF0u);
    f = fopen(q, "wb"); fwrite(bad, 1, n, f); fclose(f);
    x = sx_sfo_load(q);
    if (x) { uint64_t a; CHECK(sx_sfo_get_string(x, "TITLE", s, sizeof s) != 0); CHECK(sx_sfo_get_u64(x, "ACCOUNT_ID", &a) != 0); sx_sfo_free(x); }
    /* absurd entry count */
    memcpy(bad, good, n); sx_put32(bad + 16, 0xFFFFFFFFu);
    f = fopen(q, "wb"); fwrite(bad, 1, n, f); fclose(f);
    x = sx_sfo_load(q);
    if (x) { CHECK(sx_sfo_get_string(x, "TITLE", s, sizeof s) != 0); sx_sfo_free(x); }
    /* unterminated key table */
    memcpy(bad, good, n); memset(bad + 20 + 16 * 3, 'K', n - (20 + 16 * 3));
    f = fopen(q, "wb"); fwrite(bad, 1, n, f); fclose(f);
    x = sx_sfo_load(q);
    if (x) { sx_sfo_get_string(x, "TITLE", s, sizeof s); sx_sfo_free(x); }
}

static void test_library(void)
{
    printf("library scan\n");
    char c[512];
    snprintf(c, sizeof c, "rm -rf %s/lib && mkdir -p %s/lib/save %s/lib/app1 %s/lib/app2", T, T, T, T);
    sh("%s", c);
    sh("cd %s/lib && mkdir -p save/PCSB00079/sce_sys save/PCSE00120/sce_sys save/PCSG00352 save/BAD!NAME save/.hidden save/TOOLONGTITLEIDSTRING1", T);
    sh("cd %s/lib && echo x > save/notadir.txt && echo x > save/PCSB00079/slot0.bin && echo yy > save/PCSG00352/data.bin", T);
    sh("cd %s/lib && mkdir -p app1/PCSB00079/sce_sys app2/PCSE00120/sce_sys && echo png > app1/PCSB00079/sce_sys/icon0.png", T);
    char p[300];
    snprintf(p, sizeof p, "%s/lib/app1/PCSB00079/sce_sys/param.sfo", T); write_sfo(p, "PCSB00079", "Rayman Origins", 0, 0);
    snprintf(p, sizeof p, "%s/lib/app2/PCSE00120/sce_sys/param.sfo", T); write_sfo(p, "PCSE00120", "Persona 4\nGolden", 0, 0);
    snprintf(p, sizeof p, "%s/lib/save/PCSB00079/sce_sys/param.sfo", T); write_sfo(p, "PCSB00079", "x", 1, 0x1234);

    char save[300], a1[300], a2[300], missing[300];
    snprintf(save, sizeof save, "%s/lib/save", T);
    snprintf(a1, sizeof a1, "%s/lib/app1", T);
    snprintf(a2, sizeof a2, "%s/lib/app2", T);
    snprintf(missing, sizeof missing, "%s/lib/no_such_root", T);
    char pm[320], p1[320], p2[320];                   /* info patterns: a missing folder must not matter */
    snprintf(pm, sizeof pm, "%s/%%s", missing); snprintf(p1, sizeof p1, "%s/%%s", a1); snprintf(p2, sizeof p2, "%s/%%s", a2);
    sx_info_dir info[] = { { pm, 1 }, { p1, 1 }, { p2, 1 } };
    /* a second save root (game card): one new game and a duplicate of PCSB00079 (the first root wins) */
    sh("cd %s/lib && mkdir -p card/PCSZ00001 card/PCSB00079 && echo x > card/PCSZ00001/d.bin", T);
    char card[300]; snprintf(card, sizeof card, "%s/lib/card", T);
    const char *saves[] = { save, missing, card };    /* the middle root does not exist */
    sx_game *g = NULL; size_t n = 0;
    CHECK(sx_library_scan(saves, 3, info, 3, 0, &g, &n) == SX_OK);
    CHECK(n == 4);                                     /* 3 valid internal saves + 1 card save, no duplicate */
    if (n == 4) {
        CHECK(!strcmp(g[0].name, "Persona 4 Golden") && g[0].installed && g[0].icon_path[0] == 0);  /* newline -> space */
        CHECK(!strcmp(g[1].name, "Rayman Origins") && g[1].installed && strstr(g[1].icon_path, "icon0.png"));
        CHECK(g[1].account_id == 0x1234);
        CHECK(!strcmp(g[2].name, "PCSG00352") && !g[2].installed && g[2].icon_path[0] == 0);       /* orphan last, named by folder */
        CHECK(strstr(g[2].save_path, "PCSG00352") != NULL && g[2].root_index == 0);
        CHECK(!strcmp(g[3].title_id, "PCSZ00001") && g[3].root_index == 2 && strstr(g[3].save_path, "/card/"));
        CHECK(strstr(g[1].save_path, "/save/") != NULL);                                           /* duplicate: first root kept */
    }
    /* every Vita entry is a one-member set: <save root> + "<TITLEID>" */
    sx_library_free(g, n);                      /* the result of the scan above is no longer needed */
    g = NULL; n = 0;
    CHECK(sx_library_scan(saves, 3, info, 3, 0, &g, &n) == SX_OK && n == 4);
    for (size_t i = 0; i < n; i++) {
        CHECK(g[i].kind == SX_KIND_VITA && g[i].n_members == 1 && !strcmp(g[i].members[0], g[i].title_id));
        CHECK(!strcmp(g[i].base, g[i].root_index == 0 ? save : card));
    }
    uint64_t sb = 0; uint32_t sf = 0;
    CHECK(sx_game_stats(&g[1], &sb, &sf, NULL) == SX_OK && sf == 2 && sb > 0);   /* PCSB00079: slot0.bin + param.sfo */
    sx_library_free(g, n);

    char none[300];
    snprintf(none, sizeof none, "%s/lib/nope", T);
    const char *only_missing[] = { none, missing };
    CHECK(sx_library_scan(only_missing, 2, info, 3, 0, &g, &n) != SX_OK && g == NULL && n == 0);   /* no root could be opened */

    printf("dir stats\n");
    uint64_t bytes = 0; uint32_t files = 0; int64_t mt = 0;
    char d[300];
    snprintf(d, sizeof d, "%s/lib/save/PCSB00079", T);
    CHECK(sx_dir_stats(d, &bytes, &files, &mt) == SX_OK && files == 2 && bytes > 0 && mt > 0);
    CHECK(sx_dir_stats(none, &bytes, &files, &mt) != SX_OK);
}

static void test_official_and_icons(void)
{
    printf("official games only, icons from several places\n");
    CHECK(sx_is_official_id("PCSA00001") && sx_is_official_id("PCSB00079") && sx_is_official_id("PCSI99999"));
    CHECK(!sx_is_official_id("PCSJ00001") && !sx_is_official_id("PCS000001") && !sx_is_official_id("PCSB0007") &&
          !sx_is_official_id("PCSB000790") && !sx_is_official_id("MGBA00001") && !sx_is_official_id("VITASHELL") && !sx_is_official_id(""));

    char root[300], meta[300], app[300], card[300];
    snprintf(root, sizeof root, "%s/oi", T);
    sh("rm -rf %s && mkdir -p %s/save %s/meta %s/app %s/card", root, root, root, root, root);
    snprintf(meta, sizeof meta, "%s/oi/meta", T); snprintf(app, sizeof app, "%s/oi/app", T); snprintf(card, sizeof card, "%s/oi/card", T);
    /* saves: an installed game, a game card save (app not installed, icon only in the system metadata),
     * an orphan whose only icon is in its own save, an orphan with no icon at all, and homebrew apps */
    sh("cd %s/oi/save && mkdir -p PCSB00079 PCSE00120/sce_sys PCSG00352/sce_sys PCSH00001 MGBA00001 EZRC00001 VITASHELL", T);
    sh("echo ic > %s/oi/save/PCSG00352/sce_sys/icon0.png", T);
    sh("mkdir -p %s/PCSB00079/sce_sys && echo appicon > %s/PCSB00079/sce_sys/icon0.png", app, app);
    char p[400];
    snprintf(p, sizeof p, "%s/PCSB00079/sce_sys/param.sfo", app); write_sfo(p, "PCSB00079", "Rayman Origins", 0, 0);
    sh("mkdir -p %s/PCSE00120 && echo metaicon > %s/PCSE00120/icon0.png", meta, meta);
    snprintf(p, sizeof p, "%s/PCSE00120/param.sfo", meta); write_sfo(p, "PCSE00120", "Persona 4 Golden", 0, 0);
    char pa[400], pm2[400];
    snprintf(pa, sizeof pa, "%s/%%s", app); snprintf(pm2, sizeof pm2, "%s/%%s", meta);
    sx_info_dir info[] = { { pa, 1 }, { pm2, 0 } };                     /* an app folder, then the system metadata */
    char save[300]; snprintf(save, sizeof save, "%s/oi/save", T);
    const char *saves[] = { save };

    sx_game *g = NULL; size_t n = 0;
    CHECK(sx_library_scan(saves, 1, info, 2, 1, &g, &n) == SX_OK);
    CHECK(n == 4);                                                       /* PCSB00079 PCSE00120 PCSG00352 PCSH00001: no homebrew */
    for (size_t i = 0; i < n; i++) CHECK(sx_is_official_id(g[i].title_id));
    if (n == 4) {
        CHECK(!strcmp(g[0].title_id, "PCSE00120") && !strcmp(g[0].name, "Persona 4 Golden"));
        CHECK(g[0].icon_source == 2 && strstr(g[0].icon_path, "meta/PCSE00120/icon0.png") && !g[0].installed);   /* icon from system metadata */
        CHECK(!strcmp(g[1].title_id, "PCSB00079") && g[1].installed && g[1].icon_source == 1);                 /* installed: the app's icon */
        CHECK(!strcmp(g[2].title_id, "PCSG00352") && g[2].icon_source == 3 && strstr(g[2].icon_path, "PCSG00352/sce_sys/icon0.png"));
        CHECK(!strcmp(g[3].title_id, "PCSH00001") && g[3].icon_source == 0 && g[3].icon_path[0] == 0);
    }
    sx_library_free(g, n);
    CHECK(sx_library_scan(saves, 1, info, 2, 0, &g, &n) == SX_OK && n == 7);                                   /* without the filter: everything */
    sx_library_free(g, n);

    /* several icon files for one game: the preferred one first, the others kept as alternatives, in the order of the
     * info dirs (system metadata first: files inside installed apps can be protected and unreadable) */
    sh("mkdir -p %s/PCSB00079 && echo metaicon2 > %s/PCSB00079/icon0.png && mkdir -p %s/oi/save/PCSB00079/sce_sys && echo own > %s/oi/save/PCSB00079/sce_sys/icon0.png",
       meta, meta, T, T);
    sx_info_dir meta_first[] = { { pm2, 0 }, { pa, 1 } };
    CHECK(sx_library_scan(saves, 1, meta_first, 2, 1, &g, &n) == SX_OK);
    int found = 0;
    for (size_t i = 0; i < n; i++) if (!strcmp(g[i].title_id, "PCSB00079")) {
        found = 1;
        CHECK(strstr(g[i].icon_path, "/meta/PCSB00079/icon0.png") != NULL && g[i].icon_source == 2);
        CHECK(g[i].n_icon_alt == 2 && strstr(g[i].icon_alt[0], "/app/PCSB00079/sce_sys/icon0.png") != NULL);
        CHECK(strstr(g[i].icon_alt[1], "/save/PCSB00079/sce_sys/icon0.png") != NULL);                        /* the save's own icon is last */
        CHECK(g[i].installed);                                                                              /* "installed" does not depend on the order */
    }
    CHECK(found);
    sx_library_free(g, n);
}

static void test_homebrew(void)
{
    printf("homebrew: automatic detection, hiding, profiles\n");
    char root[300], app[300], data[300], save[300], p[500];
    snprintf(root, sizeof root, "%s/hb", T);
    snprintf(app, sizeof app, "%s/hb/app", T); snprintf(data, sizeof data, "%s/hb/data", T); snprintf(save, sizeof save, "%s/hb/save", T);
    sh("rm -rf %s && mkdir -p %s/HKVT12222/sce_sys %s/MGBA00001/sce_sys %s/SOMO00001/sce_sys %s/NODATA0001/sce_sys %s/PCSB00079/sce_sys %s/VITASHELL/sce_sys %s/EZRC00001/sce_sys",
       root, app, app, app, app, app, app, app);
    sh("mkdir -p %s/HollowKnight/saves %s/SOMO00001 %s/mGBA %s/BIGGAME01 %s/EZRC00001", data, data, data, data, save);
    sh("echo x > %s/HollowKnight/saves/user1.dat && echo png > %s/HKVT12222/sce_sys/icon0.png", data, app);
    snprintf(p, sizeof p, "%s/HKVT12222/sce_sys/param.sfo", app); write_sfo(p, "HKVT12222", "Hollow Knight", 0, 0);   /* folder name != title */
    snprintf(p, sizeof p, "%s/MGBA00001/sce_sys/param.sfo", app); write_sfo(p, "MGBA00001", "mGBA", 0, 0);           /* its data folder is "mGBA" */
    snprintf(p, sizeof p, "%s/SOMO00001/sce_sys/param.sfo", app); write_sfo(p, "SOMO00001", "REminiscence", 0, 0);   /* folder named like the id */
    snprintf(p, sizeof p, "%s/NODATA0001/sce_sys/param.sfo", app); write_sfo(p, "NODATA0001", "No Saves Anywhere", 0, 0);
    snprintf(p, sizeof p, "%s/EZRC00001/sce_sys/param.sfo", app); write_sfo(p, "EZRC00001", "ezRemoteClient", 0, 0);   /* its save-folder guess */

    const char *roots[] = { app };
    sx_hb_candidate *c = NULL; size_t n = 0;
    CHECK(sx_hb_candidates(roots, 1, save, data, &c, &n) == SX_OK);
    CHECK(n == 3);                       /* HKVT12222, MGBA00001, SOMO00001; savedata-only EZRC00001 is not a Homebrew data candidate */
    for (size_t i = 0; i < n; i++) CHECK(!sx_is_official_id(c[i].id) && strcmp(c[i].id, "NODATA0001") != 0);
    int hk = -1;
    for (size_t i = 0; i < n; i++) if (!strcmp(c[i].id, "HKVT12222")) hk = (int)i;
    CHECK(hk >= 0);
    if (hk >= 0) {
        CHECK(!strcmp(c[hk].name, "Hollow Knight") && !strcmp(c[hk].base, data) && !strcmp(c[hk].member, "HollowKnight"));
        CHECK(strstr(c[hk].icon_path, "HKVT12222/sce_sys/icon0.png") != NULL);
    }
    free(c);

    char pa[400]; snprintf(pa, sizeof pa, "%s/%%s", app);
    sx_info_dir info[] = { { pa, 1 } };
    sx_kv *kv = sx_kv_new();
    sx_game *g = NULL; size_t gn = 0;
    /* the Homebrew tab fills itself: games yes, known non-game apps (mGBA, ezRemoteClient) no */
    CHECK(sx_library_scan_homebrew(kv, info, 1, roots, 1, save, data, &g, &gn) == SX_OK && gn == 2);
    if (gn == 2) {
        CHECK(!strcmp(g[0].title_id, "HKVT12222") && !strcmp(g[0].name, "Hollow Knight") && g[0].kind == SX_KIND_HOMEBREW);
        CHECK(!strcmp(g[1].title_id, "SOMO00001") && !strcmp(g[1].name, "REminiscence"));
        CHECK(!strcmp(g[0].base, data) && g[0].n_members == 1 && !strcmp(g[0].members[0], "HollowKnight/saves"));
        CHECK(g[0].installed && strstr(g[0].icon_path, "HKVT12222/sce_sys/icon0.png") && sx_game_install_depth(&g[0]) == 0);
        uint64_t b = 0; uint32_t f = 0;
        CHECK(sx_game_stats(&g[0], &b, &f, NULL) == SX_OK && f == 1);
    }
    sx_library_free(g, gn);

    printf("hiding and showing\n");
    CHECK(sx_hb_is_hidden(kv, "MGBA00001", "mGBA") && sx_hb_is_hidden(kv, "X", "Media Importer") && sx_hb_is_hidden(kv, "VITASHELL", "VitaShell"));
    CHECK(!sx_hb_is_hidden(kv, "HKVT12222", "Hollow Knight") && !sx_hb_is_hidden(kv, "SOMO00001", "REminiscence"));
    CHECK(sx_hb_set_hidden(kv, "HKVT12222", 1) == 0);
    CHECK(sx_hb_set_hidden(kv, "MGBA00001", 0) == 0);                              /* shown although the name says "not a game" */
    CHECK(sx_hb_set_hidden(kv, "bad id!", 1) != 0);
    CHECK(sx_library_scan_homebrew(kv, info, 1, roots, 1, save, data, &g, &gn) == SX_OK && gn == 2);
    if (gn == 2) CHECK((!strcmp(g[0].title_id, "MGBA00001") || !strcmp(g[1].title_id, "MGBA00001")) &&
                       (!strcmp(g[0].title_id, "SOMO00001") || !strcmp(g[1].title_id, "SOMO00001")));
    sx_library_free(g, gn);
    CHECK(sx_hb_set_hidden(kv, "HKVT12222", 0) == 0 && sx_hb_set_hidden(kv, "MGBA00001", 1) == 0);
    char cfg[400]; snprintf(cfg, sizeof cfg, "%s/hb.ini", T);
    CHECK(sx_kv_save(kv, cfg) == 0);
    sx_kv_free(kv);
    kv = sx_kv_new(); sx_kv_load(kv, cfg);                                       /* the choice survives a restart */
    CHECK(!sx_hb_is_hidden(kv, "HKVT12222", "Hollow Knight") && sx_hb_is_hidden(kv, "MGBA00001", "mGBA"));

    printf("a profile replaces the automatic entry\n");
    const char *members[] = { "HollowKnight/saves", "HollowKnight/settings.cfg" };
    CHECK(sx_hb_profile_set(kv, "HKVT12222", "Hollow Knight", data, members, 2) == 0);
    CHECK(sx_hb_profile_set(kv, "bad id!", "x", data, members, 2) != 0);
    const char *evil[] = { "../etc" };
    CHECK(sx_hb_profile_set(kv, "EVIL00001", "x", data, evil, 1) != 0);
    CHECK(sx_hb_profile_set(kv, "NOBASE001", "x", "", members, 2) != 0 && sx_hb_profile_set(kv, "NOMEM0001", "x", data, members, 0) != 0);
    CHECK(sx_library_scan_homebrew(kv, info, 1, roots, 1, save, data, &g, &gn) == SX_OK && gn == 2);   /* HK once (the profile) + SOMO */
    int found = 0;
    for (size_t i = 0; i < gn; i++) if (!strcmp(g[i].title_id, "HKVT12222")) { found++; CHECK(g[i].n_members == 2); }
    CHECK(found == 1);
    sx_library_free(g, gn);
    CHECK(sx_hb_profile_remove(kv, "HKVT12222") == 0);
    CHECK(sx_kv_get(kv, "hb.HKVT12222.base") == NULL && sx_kv_get(kv, "hb.HKVT12222.m0") == NULL);
    sx_hb_profile_set(kv, "SOMO00001", "REminiscence", data, (const char *[]){ "a", "b", "c" }, 3);
    sx_hb_profile_set(kv, "SOMO00001", "REminiscence", data, (const char *[]){ "z" }, 1);
    CHECK(sx_kv_get(kv, "hb.SOMO00001.m1") == NULL && !strcmp(sx_kv_get(kv, "hb.SOMO00001.m0"), "z"));   /* no stale member keys */
    sx_kv_free(kv);
}

static void test_limited_stats(void)
{
    printf("limited stats (big folders)\n");
    char d[300];
    snprintf(d, sizeof d, "%s/big", T);
    sh("rm -rf %s && mkdir -p %s/a/b %s/c && for i in $(seq 1 60); do echo $i > %s/a/f$i; done && for i in $(seq 1 30); do echo $i > %s/c/g$i; done", d, d, d, d, d);
    uint64_t b = 0; uint32_t f = 0; int64_t m = 0; int complete = 0;
    CHECK(sx_dir_stats_limited(d, 10, &b, &f, &m, &complete) == SX_OK && complete == 0 && f == 10);       /* stopped early */
    CHECK(sx_dir_stats_limited(d, 1000, &b, &f, &m, &complete) == SX_OK && complete == 1 && f == 90);
    CHECK(sx_dir_stats_limited(d, 0, &b, &f, &m, &complete) == SX_OK && complete == 1 && f == 90);
    CHECK(sx_dir_stats_limited(d, 90, &b, &f, &m, &complete) == SX_OK && f == 90);
}

static void test_psp(void)
{
    printf("PSP (Adrenaline) saves\n");
    char root[300], p[400];
    snprintf(root, sizeof root, "%s/psp/SAVEDATA", T);
    sh("rm -rf %s/psp && mkdir -p %s/ULUS10041DATA00 %s/ULUS10041PROFILE %s/UCES00001DATA00 %s/ULUS1004 %s/BADNAME %s/.hidden",
       T, root, root, root, root, root, root);
    sh("echo x > %s/ULUS10041DATA00/DATA.BIN && echo png > %s/ULUS10041PROFILE/ICON0.PNG && echo y > %s/UCES00001DATA00/D.BIN && echo z > %s/readme.txt",
       root, root, root, root);
    snprintf(p, sizeof p, "%s/ULUS10041DATA00/PARAM.SFO", root); write_sfo(p, "x", "Crazy\nTaxi", 0, 0);
    sx_game *g = NULL; size_t n = 0;
    CHECK(sx_library_scan_psp(root, &g, &n) == SX_OK);
    CHECK(n == 2);                                       /* two games; ULUS1004 (8 chars) and BADNAME are not saves */
    if (n == 2) {
        CHECK(g[0].kind == SX_KIND_PSP && !strcmp(g[0].title_id, "PSP_ULUS10041") && !strcmp(g[0].name, "Crazy Taxi"));
        CHECK(g[0].n_members == 2 && !strcmp(g[0].members[0], "ULUS10041DATA00") && !strcmp(g[0].members[1], "ULUS10041PROFILE"));
        CHECK(strstr(g[0].icon_path, "ULUS10041PROFILE/ICON0.PNG") != NULL);                 /* icon from the PROFILE slot */
        CHECK(strstr(g[0].save_path, "ULUS10041PROFILE") != NULL && !strcmp(g[0].base, root));
        CHECK(!strcmp(g[1].title_id, "PSP_UCES00001") && !strcmp(g[1].name, "UCES00001") && g[1].n_members == 1);
        uint64_t b = 0; uint32_t f = 0;
        CHECK(sx_game_stats(&g[0], &b, &f, NULL) == SX_OK && f == 3);                        /* DATA.BIN, PARAM.SFO, ICON0.PNG */
    }
    sx_library_free(g, n);
    char none[300]; snprintf(none, sizeof none, "%s/psp/NOPE", T);
    CHECK(sx_library_scan_psp(none, &g, &n) != SX_OK && g == NULL && n == 0);
}

static int has_member(const sx_game *g, const char *m)
{
    for (size_t i = 0; i < g->n_members; i++) if (!strcmp(g->members[i], m)) return 1;
    return 0;
}

static void test_retroarch(void)
{
    printf("RetroArch saves\n");
    char root[300];
    snprintf(root, sizeof root, "%s/ra", T);
    sh("rm -rf %s && mkdir -p %s/savefiles/gba %s/savefiles/deep/deeper %s/savestates %s/cores", root, root, root, root, root);
    sh("cd %s && echo a > savefiles/Mario.srm && echo b > savefiles/gba/Mario.rtc && echo c > savefiles/Zelda.SRM"
       " && echo d > savefiles/readme.txt && echo e > savefiles/deep/deeper/X.srm && echo f > savefiles/Mario.srm.bak"
       " && echo g > savestates/Mario.state1 && echo h > savestates/Mario.state.auto && echo i > savestates/Mario.state1.png"
       " && echo j > savestates/Zelda.state && echo k > savestates/Dots.v1.2.state10 && echo l > cores/core.so", root);
    sx_game *g = NULL; size_t n = 0;
    CHECK(sx_library_scan_retroarch(root, &g, &n) == SX_OK);
    CHECK(n == 3);                                     /* Dots.v1.2, Mario, Zelda */
    if (n == 3) {
        CHECK(!strcmp(g[0].name, "Dots.v1.2") && g[0].n_members == 1 && has_member(&g[0], "savestates/Dots.v1.2.state10"));
        CHECK(!strcmp(g[1].name, "Mario") && g[1].n_members == 4);
        CHECK(has_member(&g[1], "savefiles/Mario.srm") && has_member(&g[1], "savefiles/gba/Mario.rtc"));
        CHECK(has_member(&g[1], "savestates/Mario.state1") && has_member(&g[1], "savestates/Mario.state.auto"));
        CHECK(!has_member(&g[1], "savestates/Mario.state1.png") && !has_member(&g[1], "savefiles/Mario.srm.bak"));
        CHECK(!strcmp(g[2].name, "Zelda") && g[2].n_members == 2 && has_member(&g[2], "savefiles/Zelda.SRM"));
        CHECK(!strcmp(g[1].base, root) && g[1].kind == SX_KIND_RETROARCH);
        for (size_t i = 0; i < n; i++) {                                                   /* ids: valid, unique, stable */
            char id[16]; snprintf(id, sizeof id, "%s", g[i].title_id);
            CHECK(sx_title_ok(id) && strncmp(id, "RA_", 3) == 0 && strlen(id) == 11);
            for (size_t j = 0; j < i; j++) CHECK(strcmp(g[i].title_id, g[j].title_id) != 0);
        }
        uint64_t b = 0; uint32_t f = 0;
        CHECK(sx_game_stats(&g[1], &b, &f, NULL) == SX_OK && f == 4 && b == 8);
        sx_game *g2 = NULL; size_t n2 = 0;
        CHECK(sx_library_scan_retroarch(root, &g2, &n2) == SX_OK && n2 == 3 && !strcmp(g2[1].title_id, g[1].title_id));
        sx_library_free(g2, n2);
    }
    sx_library_free(g, n);
    char none[300]; snprintf(none, sizeof none, "%s/nope", T);
    CHECK(sx_library_scan_retroarch(none, &g, &n) != SX_OK);                              /* RetroArch not installed */
    sh("mkdir -p %s/empty/savefiles", T);
    snprintf(none, sizeof none, "%s/empty", T);
    CHECK(sx_library_scan_retroarch(none, &g, &n) == SX_OK && n == 0);                    /* installed, no saves */
}

static void test_kv(void)
{
    printf("key-value store\n");
    char p[256];
    snprintf(p, sizeof p, "%s/cfg.ini", T);
    remove(p);
    sx_kv *kv = sx_kv_new();
    CHECK(sx_kv_load(kv, p) == 0);                           /* missing file = empty */
    CHECK(sx_kv_get(kv, "mark.PCSB00079") == NULL);
    CHECK(sx_kv_set_int(kv, "mark.PCSB00079", 1) == 0);
    CHECK(sx_kv_set(kv, "mode.PCSB00079", "decrypted") == 0);
    CHECK(sx_kv_set(kv, "device.name", "Vita A") == 0);       /* spaces in VALUES are fine */
    CHECK(sx_kv_set(kv, "bad key", "x") != 0);                /* spaces in KEYS are not */
    CHECK(sx_kv_set(kv, "k", "line1\nline2") != 0);           /* no newlines in values */
    CHECK(sx_kv_set(kv, "mode.PCSB00079", "raw") == 0);       /* overwrite */
    CHECK(sx_kv_save(kv, p) == 0);
    sx_kv_free(kv);

    FILE *f = fopen(p, "a"); fputs("# comment\n\ngarbage without equals\nbad key=1\nextra.key=\n", f); fclose(f);
    kv = sx_kv_new();
    CHECK(sx_kv_load(kv, p) == 0);
    CHECK(sx_kv_get_int(kv, "mark.PCSB00079", 0) == 1);
    CHECK(!strcmp(sx_kv_get(kv, "mode.PCSB00079"), "raw"));
    CHECK(!strcmp(sx_kv_get(kv, "device.name"), "Vita A"));
    CHECK(sx_kv_get(kv, "bad key") == NULL && sx_kv_get(kv, "extra.key") != NULL);
    CHECK(sx_kv_get_int(kv, "device.name", 42) == 42);        /* not a number: default */
    CHECK(sx_kv_set(kv, "mark.PCSB00079", NULL) == 0 && sx_kv_get(kv, "mark.PCSB00079") == NULL);
    sx_kv_free(kv);
    char tmp[300]; snprintf(tmp, sizeof tmp, "%s.tmp", p);
    struct stat st; CHECK(stat(tmp, &st) != 0);               /* no temp file left behind */

    uint8_t h[32], h2[32]; char hex[65];
    for (int i = 0; i < 32; i++) h[i] = (uint8_t)(i * 7 + 1);
    sx_hex_encode(h, 32, hex);
    CHECK(strlen(hex) == 64 && sx_hex_decode(hex, h2, 32) == 0 && !memcmp(h, h2, 32));
    CHECK(sx_hex_decode("zz", h2, 1) != 0 && sx_hex_decode("abc", h2, 2) != 0);
}

static void test_base(void)
{
    printf("sync base persistence\n");
    sx_kv *kv = sx_kv_new();
    sx_ver v, o;
    memset(&v, 0, sizeof v); v.present = 1; memset(v.hash, 0xAB, 32);
    CHECK(sx_base_get(kv, "dropbox", "PCSB00079", &o) == 0 && !o.present);
    CHECK(sx_base_set(kv, "dropbox", "PCSB00079", &v) == 0);
    CHECK(sx_base_get(kv, "dropbox", "PCSB00079", &o) == 0 && o.present && !memcmp(o.hash, v.hash, 32));
    CHECK(sx_base_get(kv, "Vita-B", "PCSB00079", &o) == 0 && !o.present);   /* per remote */
    CHECK(sx_base_set(kv, "bad remote", "PCSB00079", &v) != 0);
    char p[256]; snprintf(p, sizeof p, "%s/base.ini", T);
    CHECK(sx_kv_save(kv, p) == 0);
    sx_kv_free(kv);
    kv = sx_kv_new(); sx_kv_load(kv, p);
    CHECK(sx_base_get(kv, "dropbox", "PCSB00079", &o) == 0 && o.present && o.hash[10] == 0xAB);
    sx_ver none; memset(&none, 0, sizeof none);
    CHECK(sx_base_set(kv, "dropbox", "PCSB00079", &none) == 0);
    CHECK(sx_base_get(kv, "dropbox", "PCSB00079", &o) == 0 && !o.present);   /* absent version removes it */
    sx_kv_free(kv);
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    sh("rm -rf %s && mkdir -p %s", T, T);
    test_sfo();
    test_sfo_hostile();
    test_library();
    test_official_and_icons();
    test_homebrew();
    test_limited_stats();
    test_psp();
    test_retroarch();
    test_kv();
    test_base();
    printf(failures ? "\n%d FAILURE(S)\n" : "\nALL PASSED\n", failures);
    return failures != 0;
}
