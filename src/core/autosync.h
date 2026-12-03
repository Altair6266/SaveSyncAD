// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SX_AUTOSYNC_H
#define SX_AUTOSYNC_H
#include "backup.h"
#include "dropbox.h"
#include "syncstate.h"

typedef enum { SX_AUTO_SYNCED, SX_AUTO_PUSHED, SX_AUTO_PULLED, SX_AUTO_CONFLICT, SX_AUTO_CANCELLED, SX_AUTO_FAILED } sx_auto_result;
typedef struct {
    db_client *db;
    sx_kv *state;                  /* exclusively owned by the caller during the run */
    const char *state_path, *backup_root, *device;
    sx_datetime now;
    vc_progress_fn progress;
    void *user;
    volatile int *cancel;
    int (*cancel_check)(void *user); /* optional synchronized cancellation source */
    char error[160];
} sx_auto_ctx;

/* Blocking, one locally known game. Conflicts never replace saves or the cloud
 * pointer. Local base advances only after transfer/restore AND pointer commit. */
sx_auto_result sx_autosync_game(sx_auto_ctx *ctx, const sx_game *game);
#endif
