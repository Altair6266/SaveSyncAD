// SPDX-License-Identifier: GPL-3.0-or-later
#define _GNU_SOURCE
#include "../src/core/backup.h"
#include "../src/core/transfer.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("  FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)
static const char *T = "/tmp/sx_backup_test";
#define T_SENDER_ROOT "/tmp/sx_backup_test/sr_sender_backups"

static int sh(const char *fmt, ...)
{
    char cmd[1500];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(cmd, sizeof cmd, fmt, ap);
    va_end(ap);
    return system(cmd);
}
#define SH_OK(...) do { if (sh(__VA_ARGS__)) { printf("  FAIL line %d: command failed\n", __LINE__); failures++; } } while (0)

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

/* A Vita-like game: base = save root, one member "PCSB00079" */
static sx_game vita_game(const char *base)
{
    static char *members[1];
    sx_game g;
    memset(&g, 0, sizeof g);
    g.kind = SX_KIND_VITA;
    snprintf(g.title_id, sizeof g.title_id, "PCSB00079");
    snprintf(g.name, sizeof g.name, "Rayman\nOrigins");           /* a newline in the name must not break the metadata */
    snprintf(g.base, sizeof g.base, "%s", base);
    members[0] = (char *)"PCSB00079";
    g.members = members; g.n_members = 1;
    return g;
}

static void make_save(const char *base, const char *slot0, const char *extra)
{
    SH_OK("rm -rf %s && mkdir -p %s/PCSB00079/sce_sys", base, base);
    SH_OK("printf '%s' > %s/PCSB00079/slot0.bin && printf 'sfo' > %s/PCSB00079/sce_sys/param.sfo", slot0, base, base);
    if (extra) SH_OK("printf '%s' > %s/PCSB00079/%s", "extra-data", base, extra);
}

static void test_names(void)
{
    printf("backup file names\n");
    sx_datetime t = { 2026, 7, 11, 2, 52, 41 }, p;
    char n[48];
    int au;
    sx_backup_file_name(&t, 0, n); CHECK(!strcmp(n, "20260711-025241.zip"));
    sx_backup_file_name(&t, 1, n); CHECK(!strcmp(n, "20260711-025241-auto.zip"));
    CHECK(sx_backup_parse_name("20260711-025241.zip", &p, &au) == 0 && p.year == 2026 && p.month == 7 && p.day == 11 && p.hour == 2 && p.min == 52 && p.sec == 41 && !au);
    CHECK(sx_backup_parse_name("20260711-025241-auto.zip", &p, &au) == 0 && au);
    const char *bad[] = { "x.zip", "20260711-025241.zip.part", "20261311-025241.zip", "20260711-256241.zip", "2026071-1025241.zip",
                          "20260711-025241-AUTO.zip", "20260711_025241.zip", "../20260711-025241.zip", "" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) CHECK(sx_backup_parse_name(bad[i], &p, &au) != 0);
}

static void test_create_list(void)
{
    printf("create, list, metadata\n");
    char base[200], root[200], path[400];
    snprintf(base, sizeof base, "%s/saves", T); snprintf(root, sizeof root, "%s/backups", T);
    make_save(base, "level-5", NULL);
    sx_game g = vita_game(base);
    sx_datetime t1 = { 2026, 7, 7, 11, 13, 19 }, t2 = { 2026, 7, 8, 2, 52, 41 }, t3 = { 2026, 7, 8, 2, 52, 41 };
    int created = 0;
    CHECK(sx_backup_create(root, &g, &t1, 0, "Vita-A", 0, &created, path, sizeof path) == SX_OK && created == 1);
    CHECK(strstr(path, "/PCSB00079/20260707-111319.zip") != NULL && exists(path));
    CHECK(!exists("/tmp/sx_backup_test/backups/PCSB00079/20260707-111319.zip.part"));          /* no partial file left */

    sx_backup_meta m;
    CHECK(sx_backup_read_meta(path, &m) == SX_OK && !strcmp(m.id, "PCSB00079") && !strcmp(m.kind, "vita") && !strcmp(m.device, "Vita-A"));
    CHECK(!strcmp(m.name, "Rayman Origins") && m.depth == 1 && m.has_hash && m.files == 2 && m.bytes == strlen("level-5") + 3 && !m.is_auto);
    CHECK(!strcmp(m.created, "20260707-111319") && !strcmp(m.base_hint, base));

    SH_OK("printf 'level-9' > %s/PCSB00079/slot0.bin", base);
    CHECK(sx_backup_create(root, &g, &t2, 0, "Vita-A", 0, &created, NULL, 0) == SX_OK && created == 1);
    CHECK(sx_backup_create(root, &g, &t3, 1, "Vita-A", 0, &created, NULL, 0) == SX_OK && created == 1);   /* same second, but an "-auto" name */

    sx_backup *v; size_t n;
    CHECK(sx_backup_list(root, "PCSB00079", &v, &n) == SX_OK && n == 3);
    if (n == 3) {                                         /* newest first */
        CHECK(!strcmp(v[0].file, "20260708-025241.zip") || !strcmp(v[0].file, "20260708-025241-auto.zip"));
        CHECK(!strcmp(v[2].file, "20260707-111319.zip") && v[2].size > 0 && v[2].when.month == 7 && v[2].when.day == 7);
        CHECK(v[0].is_auto != v[1].is_auto);
    }
    free(v);
    SH_OK("echo junk > %s/PCSB00079/notes.txt && : > %s/PCSB00079/20260101-000000.zip.part", root, root);
    CHECK(sx_backup_list(root, "PCSB00079", &v, &n) == SX_OK && n == 3);                                  /* foreign files are ignored */
    free(v);
    CHECK(sx_backup_list(root, "PCSZ99999", &v, &n) == SX_OK && n == 0 && v == NULL);                      /* no backups: empty list */

    printf("two backups in the same second get distinct names\n");
    SH_OK("rm -rf %s", root);
    char p1[400], p2[400];
    CHECK(sx_backup_create(root, &g, &t1, 0, "A", 0, &created, p1, sizeof p1) == SX_OK);
    SH_OK("printf 'changed' > %s/PCSB00079/slot0.bin", base);
    CHECK(sx_backup_create(root, &g, &t1, 0, "A", 0, &created, p2, sizeof p2) == SX_OK && strcmp(p1, p2) != 0);
}

static void test_dedupe(void)
{
    printf("an unchanged save is not backed up twice\n");
    char base[200], root[200], p1[400], p2[400];
    snprintf(base, sizeof base, "%s/saves", T); snprintf(root, sizeof root, "%s/backups2", T);
    make_save(base, "same", NULL);
    sx_game g = vita_game(base);
    sx_datetime a = { 2026, 1, 1, 1, 1, 1 }, b = { 2026, 1, 1, 1, 1, 9 };
    int created;
    SH_OK("rm -rf %s", root);
    CHECK(sx_backup_create(root, &g, &a, 0, "A", 1, &created, p1, sizeof p1) == SX_OK && created == 1);
    CHECK(sx_backup_create(root, &g, &b, 1, "A", 1, &created, p2, sizeof p2) == SX_OK && created == 0 && !strcmp(p1, p2));
    SH_OK("printf 'different' > %s/PCSB00079/slot0.bin", base);
    CHECK(sx_backup_create(root, &g, &b, 1, "A", 1, &created, p2, sizeof p2) == SX_OK && created == 1 && strcmp(p1, p2) != 0);
    /* nothing to back up */
    sx_game none = vita_game("/tmp/sx_backup_test/no_such_base");
    CHECK(sx_backup_create(root, &none, &b, 0, "A", 0, &created, NULL, 0) != SX_OK);
}

static void test_prune(void)
{
    printf("pruning keeps the newest, removes automatic ones first\n");
    char root[200], p[400];
    snprintf(root, sizeof root, "%s/backups3/PCSB00079", T);
    SH_OK("rm -rf %s/backups3 && mkdir -p %s", T, root);
    const char *files[] = { "20260101-000001.zip", "20260102-000001-auto.zip", "20260103-000001.zip", "20260104-000001-auto.zip", "20260105-000001.zip" };
    for (size_t i = 0; i < 5; i++) SH_OK(": > %s/%s", root, files[i]);
    char rootb[200]; snprintf(rootb, sizeof rootb, "%s/backups3", T);
    CHECK(sx_backup_prune(rootb, "PCSB00079", 3) == SX_OK);
    snprintf(p, sizeof p, "%s/20260102-000001-auto.zip", root); CHECK(!exists(p));               /* oldest auto gone */
    snprintf(p, sizeof p, "%s/20260104-000001-auto.zip", root); CHECK(!exists(p));               /* second auto gone */
    snprintf(p, sizeof p, "%s/20260101-000001.zip", root); CHECK(exists(p));                     /* manual ones kept */
    CHECK(sx_backup_prune(rootb, "PCSB00079", 2) == SX_OK);
    snprintf(p, sizeof p, "%s/20260101-000001.zip", root); CHECK(!exists(p));                    /* now the oldest manual one */
    snprintf(p, sizeof p, "%s/20260105-000001.zip", root); CHECK(exists(p));
}

static void test_restore(void)
{
    printf("restore\n");
    char base[200], root[200], arch[400], p[400];
    snprintf(base, sizeof base, "%s/rs_saves", T); snprintf(root, sizeof root, "%s/rs_backups", T);
    SH_OK("rm -rf %s", root);
    make_save(base, "old-progress", "stale.dat");
    sx_game g = vita_game(base);
    sx_datetime t1 = { 2026, 3, 3, 3, 3, 3 }, t2 = { 2026, 3, 4, 4, 4, 4 };
    int created;
    SH_OK("printf 'good-progress' > %s/PCSB00079/slot0.bin && rm %s/PCSB00079/stale.dat", base, base);
    CHECK(sx_backup_create(root, &g, &t1, 0, "A", 0, &created, arch, sizeof arch) == SX_OK);     /* the archive to restore */
    SH_OK("printf 'bad-new-state' > %s/PCSB00079/slot0.bin && printf 'x' > %s/PCSB00079/stale.dat", base, base);

    CHECK(sx_backup_restore(root, "A", &t2, arch, &g, NULL) == SX_OK);
    snprintf(p, sizeof p, "%s/PCSB00079/slot0.bin", base); CHECK(content_is(p, "good-progress"));
    snprintf(p, sizeof p, "%s/PCSB00079/stale.dat", base); CHECK(!exists(p));                    /* the save folder was replaced as a whole */
    snprintf(p, sizeof p, "%s/PCSB00079/%s", base, SX_BACKUP_META); CHECK(!exists(p));           /* the metadata file is not a save file */
    snprintf(p, sizeof p, "%s/.tmp/restore", root); CHECK(!exists(p));                            /* temp folders cleaned up */
    sx_backup *v; size_t n;
    CHECK(sx_backup_list(root, "PCSB00079", &v, &n) == SX_OK && n == 2);                          /* the archive + an -auto backup */
    int autos = 0; for (size_t i = 0; i < n; i++) autos += v[i].is_auto;
    CHECK(autos == 1);
    char autop[SX_PATH_MAX * 2 + 8] = "";
    for (size_t i = 0; i < n; i++) if (v[i].is_auto) snprintf(autop, sizeof autop, "%s", v[i].path);
    free(v);
    sx_backup_meta m;
    CHECK(sx_backup_read_meta(autop, &m) == SX_OK && m.is_auto == 1);

    printf("restoring the auto backup brings the pre-restore state back\n");
    CHECK(sx_backup_restore(root, "A", &t2, autop, &g, NULL) == SX_OK);
    snprintf(p, sizeof p, "%s/PCSB00079/slot0.bin", base); CHECK(content_is(p, "bad-new-state"));
    snprintf(p, sizeof p, "%s/PCSB00079/stale.dat", base); CHECK(content_is(p, "x"));

    printf("restore into a console that has no save of this game\n");
    char base2[200]; snprintf(base2, sizeof base2, "%s/rs_other_saves", T);
    SH_OK("rm -rf %s && mkdir -p %s", base2, base2);
    CHECK(sx_backup_restore(root, "B", &t2, arch, NULL, base2) == SX_OK);
    snprintf(p, sizeof p, "%s/PCSB00079/slot0.bin", base2); CHECK(content_is(p, "good-progress"));
    snprintf(p, sizeof p, "%s/PCSB00079/sce_sys/param.sfo", base2); CHECK(content_is(p, "sfo"));
    CHECK(sx_backup_restore(root, "B", &t2, arch, NULL, NULL) != SX_OK);                          /* nowhere to put it */
}

static void test_restore_failures(void)
{
    printf("a failed restore leaves the current save untouched\n");
    char base[200], root[200], arch[500], bad[600], p[600];
    snprintf(base, sizeof base, "%s/rf_saves", T); snprintf(root, sizeof root, "%s/rf_backups", T);
    SH_OK("rm -rf %s", root);
    make_save(base, "archived", NULL);
    sx_game g = vita_game(base);
    sx_datetime t1 = { 2026, 5, 5, 5, 5, 5 }, t2 = { 2026, 5, 6, 6, 6, 6 };
    int created;
    CHECK(sx_backup_create(root, &g, &t1, 0, "A", 0, &created, arch, sizeof arch) == SX_OK);
    SH_OK("printf 'current-state' > %s/PCSB00079/slot0.bin", base);
    snprintf(p, sizeof p, "%s/PCSB00079/slot0.bin", base);

    /* 1. a damaged archive */
    snprintf(bad, sizeof bad, "%s/PCSB00079/20260505-050506.zip", root);
    SH_OK("cp %s %s && printf 'Z' | dd of=%s bs=1 seek=60 conv=notrunc 2>/dev/null", arch, bad, bad);
    int rc = sx_backup_restore(root, "A", &t2, bad, &g, NULL);
    CHECK(rc != SX_OK);
    CHECK(content_is(p, "current-state"));

    /* 2. valid zip, intact CRCs, but the content does not match the hash in the metadata */
    snprintf(bad, sizeof bad, "%s/tampered.zip", T);
    SH_OK("python3 - %s %s <<'PY'\n"
          "import zipfile,sys\n"
          "src=zipfile.ZipFile(sys.argv[1]); dst=zipfile.ZipFile(sys.argv[2],'w',zipfile.ZIP_DEFLATED)\n"
          "for i in src.infolist():\n"
          "    data=src.read(i.filename)\n"
          "    if i.filename.endswith('slot0.bin'): data=b'TAMPERED'\n"
          "    dst.writestr(i.filename,data)\n"
          "dst.close()\nPY", arch, bad);
    rc = sx_backup_restore(root, "A", &t2, bad, &g, NULL);
    CHECK(rc == SX_ERR_HASH);
    CHECK(content_is(p, "current-state"));

    /* 3. not our archive at all */
    SH_OK("python3 -c \"import zipfile,sys; z=zipfile.ZipFile(sys.argv[1],'w'); z.writestr('a.txt','x'); z.close()\" %s", bad);
    CHECK(sx_backup_restore(root, "A", &t2, bad, &g, NULL) == SX_ERR_ARCHIVE);
    CHECK(content_is(p, "current-state"));

    /* 4. the install itself fails halfway (RetroArch-like: one file per member): the first file is rolled back,
     *    the verified data stays in staging for a retry, the blocker is untouched */
    char rbase[200], rroot[200], rarch[500];
    snprintf(rbase, sizeof rbase, "%s/ra_saves", T); snprintf(rroot, sizeof rroot, "%s/ra_backups", T);
    SH_OK("rm -rf %s %s && mkdir -p %s/savefiles/sub", rbase, rroot, rbase);
    SH_OK("printf 'A-from-archive' > %s/savefiles/a.srm && printf 'B-from-archive' > %s/savefiles/sub/b.srm", rbase, rbase);
    static char *both[] = { (char *)"savefiles/a.srm", (char *)"savefiles/sub/b.srm" };
    sx_game ra;
    memset(&ra, 0, sizeof ra);
    ra.kind = SX_KIND_RETROARCH;
    snprintf(ra.title_id, sizeof ra.title_id, "RA_0000abcd");
    snprintf(ra.name, sizeof ra.name, "Game");
    snprintf(ra.base, sizeof ra.base, "%s", rbase);
    ra.members = both; ra.n_members = 2;
    CHECK(sx_backup_create(rroot, &ra, &t1, 0, "A", 0, &created, rarch, sizeof rarch) == SX_OK);
    /* the console's current state: only a.srm exists; savefiles/sub is a FILE, so b.srm cannot be installed */
    SH_OK("rm -rf %s/savefiles && mkdir -p %s/savefiles && printf 'A-current' > %s/savefiles/a.srm && printf blocker > %s/savefiles/sub", rbase, rbase, rbase, rbase);
    static char *only_a[] = { (char *)"savefiles/a.srm" };
    sx_game cur = ra;
    cur.members = only_a; cur.n_members = 1;
    rc = sx_backup_restore(rroot, "A", &t2, rarch, &cur, NULL);
    CHECK(rc == SX_ERR_FS);
    snprintf(p, sizeof p, "%s/savefiles/a.srm", rbase); CHECK(content_is(p, "A-current"));          /* rolled back */
    snprintf(p, sizeof p, "%s/savefiles/sub", rbase); CHECK(content_is(p, "blocker"));
    snprintf(p, sizeof p, "%s/.tmp/restore/savefiles/a.srm", rroot); CHECK(content_is(p, "A-from-archive"));   /* kept for a retry */
    snprintf(p, sizeof p, "%s/.tmp/restore/savefiles/sub/b.srm", rroot); CHECK(content_is(p, "B-from-archive"));
    sx_backup *v; size_t n;
    CHECK(sx_backup_list(rroot, "RA_0000abcd", &v, &n) == SX_OK && n == 2);                          /* the archive + the auto backup */
    free(v);
    /* after the obstacle is removed, the same restore works */
    SH_OK("rm %s/savefiles/sub", rbase);
    rc = sx_backup_restore(rroot, "A", &t2, rarch, &cur, NULL);
    CHECK(rc == SX_OK);
    snprintf(p, sizeof p, "%s/savefiles/a.srm", rbase); CHECK(content_is(p, "A-from-archive"));
    snprintf(p, sizeof p, "%s/savefiles/sub/b.srm", rbase); CHECK(content_is(p, "B-from-archive"));
}

static void test_store_received(void)
{
    printf("storing a received archive\n");
    char base[200], root[200], arch[500], stage[300], p[600], out[600];
    snprintf(base, sizeof base, "%s/sr_saves", T); snprintf(root, sizeof root, "%s/sr_backups", T);
    SH_OK("rm -rf %s %s", root, base);
    make_save(base, "sent-progress", NULL);
    sx_game g = vita_game(base);
    sx_datetime t1 = { 2026, 7, 11, 2, 52, 41 };
    int created;
    CHECK(sx_backup_create(T_SENDER_ROOT, &g, &t1, 0, "Vita-A", 0, &created, arch, sizeof arch) == SX_OK);
    SH_OK("mkdir -p %s/PCSB00079", root);
    SH_OK("printf mine > %s/PCSB00079/20250101-000000.zip", root);                    /* an older backup of this console */

    /* 1. the normal case */
    snprintf(stage, sizeof stage, "%s/.tmp/recv0", root);
    SH_OK("mkdir -p %s/PCSB00079 && cp %s %s/PCSB00079/", stage, arch, stage);
    sx_backup_meta m;
    CHECK(sx_backup_store_received(stage, root, "PCSB00079", out, sizeof out, &m) == SX_OK);
    CHECK(strstr(out, "/sr_backups/PCSB00079/20260711-025241.zip") != NULL && exists(out));
    CHECK(!strcmp(m.id, "PCSB00079") && !strcmp(m.device, "Vita-A") && !strcmp(m.name, "Rayman Origins"));
    CHECK(!exists(stage));                                                              /* staging removed */
    snprintf(p, sizeof p, "%s/PCSB00079/20250101-000000.zip", root); CHECK(content_is(p, "mine"));   /* other backups untouched */

    /* 2. extra files the peer sent are dropped; the same archive again replaces the stored one */
    SH_OK("mkdir -p %s/PCSB00079 %s/OTHER && cp %s %s/PCSB00079/ && echo evil > %s/PCSB00079/evil.txt && echo x > %s/OTHER/y.zip",
          stage, stage, arch, stage, stage, stage);
    CHECK(sx_backup_store_received(stage, root, "PCSB00079", out, sizeof out, NULL) == SX_OK);
    snprintf(p, sizeof p, "%s/PCSB00079/evil.txt", root); CHECK(!exists(p));
    snprintf(p, sizeof p, "%s/OTHER", root); CHECK(!exists(p));
    CHECK(!exists(stage));

    /* 3. an archive of another game under the offered id is refused and removed */
    SH_OK("mkdir -p %s/PCSE00120 && cp %s %s/PCSE00120/20260711-025241.zip", stage, arch, stage);
    CHECK(sx_backup_store_received(stage, root, "PCSE00120", out, sizeof out, NULL) == SX_ERR_ARCHIVE);
    snprintf(p, sizeof p, "%s/PCSE00120/20260711-025241.zip", root); CHECK(!exists(p));
    CHECK(!exists(stage));

    /* 4. not a zip at all, 5. no archive in what arrived, 6. a name that is not a backup name, 7. unsafe id */
    SH_OK("mkdir -p %s/PCSB00079 && echo notazip > %s/PCSB00079/20260712-000000.zip", stage, stage);
    CHECK(sx_backup_store_received(stage, root, "PCSB00079", out, sizeof out, NULL) != SX_OK);
    snprintf(p, sizeof p, "%s/PCSB00079/20260712-000000.zip", root); CHECK(!exists(p));
    SH_OK("mkdir -p %s/PCSB00079 && echo x > %s/PCSB00079/readme.txt", stage, stage);
    CHECK(sx_backup_store_received(stage, root, "PCSB00079", out, sizeof out, NULL) == SX_ERR_ARCHIVE);
    SH_OK("mkdir -p %s/PCSB00079 && cp %s %s/PCSB00079/evil-name.zip", stage, arch, stage);
    CHECK(sx_backup_store_received(stage, root, "PCSB00079", out, sizeof out, NULL) == SX_ERR_ARCHIVE);
    SH_OK("mkdir -p %s", stage);
    CHECK(sx_backup_store_received(stage, root, "../evil", out, sizeof out, NULL) != SX_OK);
    CHECK(!exists(stage));

    /* and the stored archive can be restored on the receiving console */
    char base2[200]; snprintf(base2, sizeof base2, "%s/sr_other", T);
    SH_OK("rm -rf %s && mkdir -p %s", base2, base2);
    CHECK(sx_backup_restore(root, "Vita-B", &t1, out, NULL, base2) == SX_OK);
    snprintf(p, sizeof p, "%s/PCSB00079/slot0.bin", base2); CHECK(content_is(p, "sent-progress"));
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    SH_OK("rm -rf %s && mkdir -p %s", T, T);
    test_names();
    test_create_list();
    test_dedupe();
    test_prune();
    test_restore();
    test_restore_failures();
    test_store_received();
    printf(failures ? "\n%d FAILURE(S)\n" : "\nALL PASSED\n", failures);
    return failures != 0;
}
