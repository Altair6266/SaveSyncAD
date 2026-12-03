// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Sync decisions, independent of the transport (Ad-Hoc, Dropbox, ...).
 *
 * For one game we compare three versions of its save:
 *   local  - what is on this console now
 *   remote - what the other side (peer or cloud) has
 *   base   - what both had at the last successful sync (stored locally)
 * A version is identified by its content hash (sx_tree_hash). Timestamps are
 * only a hint for the user: they are not reliable on encrypted saves.
 */
#ifndef SX_SYNCSTATE_H
#define SX_SYNCSTATE_H
#include <stdint.h>
#include "kvstore.h"

typedef struct {
    int present;        /* 0: this version does not exist */
    uint8_t hash[32];
    int64_t mtime;      /* informational only */
} sx_ver;

typedef enum {
    SX_ST_NONE = 0,     /* nothing anywhere */
    SX_ST_SYNCED,       /* local == remote */
    SX_ST_UPLOAD,       /* only local changed since the last sync */
    SX_ST_DOWNLOAD,     /* only remote changed since the last sync */
    SX_ST_CONFLICT,     /* both changed, or never synced and they differ */
    SX_ST_LOCAL_ONLY,   /* "not uploaded" */
    SX_ST_CLOUD_ONLY    /* exists remotely, not on this console */
} sx_status;

typedef enum { SX_ACT_NONE = 0, SX_ACT_PUSH, SX_ACT_PULL } sx_action;

sx_status sx_sync_status(const sx_ver *local, const sx_ver *remote, const sx_ver *base);
const char *sx_status_name(sx_status st);

/* What an unattended ("auto-sync at start-up") run may do. Conflicts are never
 * resolved automatically. A save that exists only remotely is pulled only if
 * the caller allows it (it may need an existing save slot on this console). */
sx_action sx_auto_action(sx_status st, int pull_cloud_only);

/* Persist the base version (see kvstore.h for the key layout). `remote` is a
 * name made of [A-Za-z0-9_.:-], e.g. "dropbox" or a console name. */
int sx_base_get(const sx_kv *kv, const char *remote, const char *title, sx_ver *out); /* out->present = 0 if none */
int sx_base_set(sx_kv *kv, const char *remote, const char *title, const sx_ver *v);   /* v absent: removes */

#endif
