// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * One list of a game's backups, local and cloud together: each archive appears once, newest first, with
 * flags telling where it exists. Only archives with our own names (YYYYMMDD-HHMMSS[-auto].zip) are listed:
 * anything else in the Dropbox folder (other files, sub-folders) is not ours and is ignored.
 */
#ifndef SX_CLOUDROWS_H
#define SX_CLOUDROWS_H
#include "backup.h"
#include "dropbox.h"

typedef struct {
    char file[48];               /* "20260711-025241.zip" or "...-auto.zip" */
    sx_datetime when;
    int is_auto;
    uint64_t size;               /* the local size if there is a local copy, else the cloud size */
    int local, cloud;            /* where the archive exists */
    char path[SX_PATH_MAX * 2];  /* the local file (empty if there is none) */
} sx_row;

/* Free *out with free(). Returns 0, or SX_ERR_NOMEM. Either input may be NULL with a count of 0. */
int sx_rows_build(const sx_backup *local, size_t n_local, const db_entry *cloud, size_t n_cloud, sx_row **out, size_t *count);

#endif
