// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Backups, in the style of Checkpoint: every save can have any number of
 * dated archives under <backup_root>/<ID>/YYYYMMDD-HHMMSS.zip. A restore always
 * makes an "-auto" backup of the current save first. Transfers send these
 * archives; the receiver keeps the archive and unpacks it.
 *
 * Inside an archive: the save's files with paths relative to the save's base
 * folder (so the receiver puts them back in the same place), plus SSAD.META,
 * a small text file describing the save.
 */
#ifndef SX_BACKUP_H
#define SX_BACKUP_H
#include "library.h"
#include "zip.h"

#define SX_BACKUP_META "SSAD.META"

typedef struct {
    char file[48];            /* "20260711-025241.zip" or "20260711-025241-auto.zip" */
    char path[SX_PATH_MAX * 2];
    sx_datetime when;
    int is_auto;
    uint64_t size;            /* bytes on disk */
} sx_backup;

typedef struct {
    char kind[16], id[SX_TITLE_LEN], name[96], device[40], created[16];
    char base_hint[SX_PATH_MAX];  /* base folder on the console that made it */
    int depth;                    /* for sx_commit_members */
    int is_auto;
    int has_hash;
    uint8_t hash[32];             /* sx_tree_hash_members of the files inside */
    uint32_t files;
    uint64_t bytes;
} sx_backup_meta;

/* "YYYYMMDD-HHMMSS[-auto].zip" */
void sx_backup_file_name(const sx_datetime *t, int is_auto, char out[48]);
int sx_backup_parse_name(const char *file, sx_datetime *t, int *is_auto);   /* 0 if it is one of ours */

/* Make a backup of `g` (its files as they are now). If skip_if_unchanged and a backup with the
 * same content hash already exists among the newest few, nothing is written and *created = 0.
 * out_path (optional) receives the archive's path (or the existing identical one). */
int sx_backup_create(const char *backup_root, const sx_game *g, const sx_datetime *now, int is_auto,
                     const char *device, int skip_if_unchanged, int *created, char *out_path, size_t out_cap);

/* Newest first. Free with free(). */
int sx_backup_list(const char *backup_root, const char *id, sx_backup **out, size_t *count);
int sx_backup_read_meta(const char *zip_path, sx_backup_meta *m);          /* SX_ERR_ARCHIVE if it is not one of ours */
/* Verify and unpack an archive for an EXISTING local game. Rejects unrelated
 * paths, kind/id/depth mismatches and missing hashes. stage must be disposable. */
int sx_backup_unpack_checked(const char *zip_path, const sx_game *game, const char *stage, sx_backup_meta *meta);
/* Keep the `keep` newest archives of this id (manual ones are never removed before auto ones). */
int sx_backup_prune(const char *backup_root, const char *id, size_t keep);

/* Put an archive's save back. `current` = this console's entry for the game (may be NULL if the game has no save
 * here); its files are backed up ("-auto") first, and the restore is cancelled if that backup fails. The files go
 * to current->base, or default_base if there is no current entry. Verifies the content hash before installing
 * and rolls back if the install fails. */
int sx_backup_restore(const char *backup_root, const char *device, const sx_datetime *now,
                      const char *zip_path, const sx_game *current, const char *default_base);

/* After receiving an archive over the session: `staging` holds <id>/<date>.zip. Only that archive is taken
 * (anything else the peer may have sent is discarded), moved into <backup_root>/<id>/, and checked: it must be a
 * valid backup archive of this very id. The staging folder is removed. On failure nothing stays in the backups
 * folder. out_path (optional) receives the final path. */
int sx_backup_store_received(const char *staging, const char *backup_root, const char *id,
                             char *out_path, size_t out_cap, sx_backup_meta *meta_out);

#endif
