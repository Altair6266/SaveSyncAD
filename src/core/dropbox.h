// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Dropbox client: sign-in from ux0:data/SaveSyncAD/dropbox.ini (made by tools/dropbox_setup.html), short-lived
 * access tokens renewed by itself, folder listing, upload and download of backup archives.
 *
 * The network is reached through a transport function (on the Vita: vc_perform from vita/vcurl.c), so the
 * whole client is tested on a PC against a fake Dropbox server. Layout in the app folder:
 *     /<ID of the game>/<YYYYMMDD-HHMMSS>.zip
 * Everything blocks: call it from a worker thread.
 */
#ifndef SX_DROPBOX_H
#define SX_DROPBOX_H
#include "../vita/vcurl.h"
#include <stddef.h>
#include <stdint.h>

typedef enum {
    DB_NOT_SET_UP,     /* no usable dropbox.ini */
    DB_OFFLINE,        /* configured, but not connected (yet) or the network does not answer */
    DB_AUTH_ERROR,     /* Dropbox refused the key: sign in again with tools/dropbox_setup.html */
    DB_CONNECTED,
    DB_ERROR           /* some other failure; see db_error_text */
} db_state;

enum {
    DB_OK = 0, DB_ERR_NET = -1, DB_ERR_AUTH = -2, DB_ERR_SERVER = -3, DB_ERR_LIMIT = -4, DB_ERR_NOTFOUND = -5,
    DB_ERR_IO = -6, DB_ERR_CONFLICT = -7, DB_ERR_ARG = -8, DB_ERR_STATE = -9,
    DB_ERR_CANCELLED = -10     /* the progress callback stopped the transfer: the connection state is NOT changed */
};

typedef int (*db_transport_fn)(const vc_req *rq, vc_resp *out, void *user);   /* like vc_perform */
typedef long (*db_clock_fn)(void *user);                                        /* seconds, any epoch */

typedef struct db_client db_client;

db_client *db_new(db_transport_fn tx, void *tx_user);
void db_free(db_client *c);
void db_set_clock(db_client *c, db_clock_fn fn, void *user);   /* default: time() */
void db_set_max_upload(db_client *c, uint64_t bytes);          /* default 140 MiB (the limit of a single upload is 150 MiB) */

/* 0 if the file has a usable app_key and refresh_token (state becomes DB_OFFLINE), else -1 (DB_NOT_SET_UP). */
int db_load_config(db_client *c, const char *ini_path);
/* Get an access token and the account name. 0 on DB_CONNECTED, else a DB_ERR_*; the state tells why. */
int db_connect(db_client *c);

db_state db_get_state(const db_client *c);
const char *db_state_text(db_state s);
const char *db_account(const db_client *c);       /* display name, "" until connected */
const char *db_error_text(const db_client *c);    /* the last failure in words */

typedef struct { char name[96]; uint64_t size; int is_folder; } db_entry;
/* List a folder ("" = the app folder's root, "/PCSB00079" = one game). A folder that does not exist is an empty
 * list, not an error. Free the result with free(). */
int db_list(db_client *c, const char *folder, db_entry **out, size_t *count);
/* Streamed from / to files; progress as in vcurl.h. An existing file of that name is not overwritten:
 * DB_ERR_CONFLICT. Download removes the local file if it fails. */
int db_upload(db_client *c, const char *local_path, const char *dbx_path, vc_progress_fn cb, void *user);
int db_download(db_client *c, const char *dbx_path, const char *local_path, vc_progress_fn cb, void *user);
int db_delete(db_client *c, const char *dbx_path);

/* Small sync pointer. The revision is used for an atomic compare-and-swap:
 * an empty revision creates a new file; an existing revision updates only that version. */
typedef struct { char file[48], hash[65], rev[128]; } db_head;
int db_head_get(db_client *c, const char *id, db_head *head);
int db_head_put(db_client *c, const char *id, const db_head *head, const char *expected_rev);

#endif
