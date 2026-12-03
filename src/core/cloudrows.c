// SPDX-License-Identifier: GPL-3.0-or-later
#include "cloudrows.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int cmp_newest(const void *a, const void *b) { return strcmp(((const sx_row *)b)->file, ((const sx_row *)a)->file); }

int sx_rows_build(const sx_backup *local, size_t n_local, const db_entry *cloud, size_t n_cloud, sx_row **out, size_t *count)
{
    *out = NULL; *count = 0;
    sx_row *v = calloc(n_local + n_cloud + 1, sizeof *v);
    size_t n = 0;
    if (!v) return SX_ERR_NOMEM;
    for (size_t i = 0; i < n_local; i++) {
        sx_row *r = &v[n++];
        snprintf(r->file, sizeof r->file, "%s", local[i].file);
        r->when = local[i].when; r->is_auto = local[i].is_auto; r->size = local[i].size; r->local = 1;
        snprintf(r->path, sizeof r->path, "%s", local[i].path);
    }
    for (size_t i = 0; i < n_cloud; i++) {
        sx_datetime when;
        int au;
        if (cloud[i].is_folder || strlen(cloud[i].name) >= sizeof v[0].file || sx_backup_parse_name(cloud[i].name, &when, &au) != 0) continue;
        sx_row *same = NULL;
        for (size_t k = 0; k < n; k++) if (!strcmp(v[k].file, cloud[i].name)) { same = &v[k]; break; }
        if (same) { same->cloud = 1; continue; }                          /* local and cloud (or listed twice) */
        sx_row *r = &v[n++];
        memcpy(r->file, cloud[i].name, strlen(cloud[i].name) + 1);       /* the length was checked above */
        r->when = when; r->is_auto = au; r->size = cloud[i].size; r->cloud = 1;
    }
    if (n > 1) qsort(v, n, sizeof *v, cmp_newest);
    *out = v; *count = n;
    return SX_OK;
}
