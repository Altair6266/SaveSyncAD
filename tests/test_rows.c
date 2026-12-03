// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/core/cloudrows.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("  FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

static sx_backup mk_local(const char *name, uint64_t size)
{
    sx_backup b;
    memset(&b, 0, sizeof b);
    snprintf(b.file, sizeof b.file, "%s", name);
    snprintf(b.path, sizeof b.path, "/b/PCSB00079/%s", name);
    sx_backup_parse_name(name, &b.when, &b.is_auto);
    b.size = size;
    return b;
}
static db_entry mk_cloud(const char *name, uint64_t size, int folder)
{
    db_entry e;
    memset(&e, 0, sizeof e);
    snprintf(e.name, sizeof e.name, "%s", name);
    e.size = size; e.is_folder = folder;
    return e;
}

int main(void)
{
    printf("merging local and cloud archives\n");
    sx_backup loc[] = { mk_local("20260711-025241.zip", 1000), mk_local("20260709-120000-auto.zip", 900), mk_local("20260701-000000.zip", 800) };
    db_entry cl[] = { mk_cloud("20260711-025241.zip", 1001, 0),      /* in both */
                      mk_cloud("20260715-101010.zip", 2000, 0),      /* cloud only, the newest */
                      mk_cloud("20260705-050505-auto.zip", 700, 0),  /* cloud only, an automatic one */
                      mk_cloud("notes.txt", 5, 0),                   /* not ours */
                      mk_cloud("20260101-000000.zip", 5, 1),         /* a FOLDER with an archive-like name */
                      mk_cloud("20260711-025241.zip", 1001, 0),      /* listed twice */
                      mk_cloud("20261301-000000.zip", 5, 0),         /* looks like one but is not a valid date */
                      mk_cloud("", 0, 0) };
    sx_row *r; size_t n;
    CHECK(sx_rows_build(loc, 3, cl, 8, &r, &n) == SX_OK && n == 5);
    if (n == 5) {
        CHECK(!strcmp(r[0].file, "20260715-101010.zip") && !r[0].local && r[0].cloud && r[0].size == 2000 && r[0].path[0] == 0);
        CHECK(!strcmp(r[1].file, "20260711-025241.zip") && r[1].local && r[1].cloud && r[1].size == 1000);               /* the local size wins */
        CHECK(!strcmp(r[1].path, "/b/PCSB00079/20260711-025241.zip"));
        CHECK(!strcmp(r[2].file, "20260709-120000-auto.zip") && r[2].local && !r[2].cloud && r[2].is_auto);
        CHECK(!strcmp(r[3].file, "20260705-050505-auto.zip") && !r[3].local && r[3].cloud && r[3].is_auto && r[3].when.month == 7 && r[3].when.day == 5);
        CHECK(!strcmp(r[4].file, "20260701-000000.zip") && r[4].local && !r[4].cloud && !r[4].is_auto);
        for (size_t i = 1; i < n; i++) CHECK(strcmp(r[i - 1].file, r[i].file) > 0);                                        /* strictly newest first */
    }
    free(r);

    printf("empty and one-sided lists\n");
    CHECK(sx_rows_build(NULL, 0, NULL, 0, &r, &n) == SX_OK && n == 0); free(r);
    CHECK(sx_rows_build(loc, 3, NULL, 0, &r, &n) == SX_OK && n == 3 && r[0].local && !r[0].cloud); free(r);
    CHECK(sx_rows_build(NULL, 0, cl, 8, &r, &n) == SX_OK && n == 3 && !r[0].local && r[0].cloud); free(r);

    printf("500 archives\n");
    sx_backup *big = calloc(500, sizeof *big);
    db_entry *bc = calloc(500, sizeof *bc);
    for (int i = 0; i < 500; i++) {
        char nm[48];
        snprintf(nm, sizeof nm, "2026%02d%02d-%02d0000.zip", 1 + i % 12, 1 + (i / 12) % 28, (i / 336) % 24);
        big[i] = mk_local(nm, (uint64_t)i);
        bc[i] = mk_cloud(nm, (uint64_t)i, 0);
    }
    CHECK(sx_rows_build(big, 500, bc, 500, &r, &n) == SX_OK);
    for (size_t i = 0; i < n; i++) CHECK(r[i].local && r[i].cloud);                                                          /* the same names: merged */
    for (size_t i = 1; i < n; i++) CHECK(strcmp(r[i - 1].file, r[i].file) >= 0);
    free(r); free(big); free(bc);
    printf(failures ? "\n%d FAILURE(S)\n" : "\nALL PASSED\n", failures);
    return failures != 0;
}
