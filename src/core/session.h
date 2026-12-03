// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Session: many transfers, in either direction, over one connection.
 *
 * Either console can, at any time: push a save, ask the other to send one
 * (pull), exchange manifests (list of games with content hashes, for
 * auto-sync) or end the session. One transfer at a time. The user decides the
 * direction; the "primary" flag (the PTP listener) only breaks ties when both
 * consoles offer at the same moment: the primary's offer wins, the other side
 * gets SX_ERR_BUSY for its own push and may simply retry.
 *
 * Threading: the session is driven by ONE worker thread calling
 * sx_session_step() in a loop. All callbacks run on that thread. on_offer may
 * block (e.g. while the user answers a dialog), but not for longer than the
 * transport's idle limit (~25 s on Ad-Hoc). next_command() is how the UI
 * hands work to the worker: the application keeps its own (locked) queue.
 *
 * A transfer that fails after the offer was accepted (corruption, cancel,
 * lost link) ends the session with an error; declined / busy / not-found
 * do not.
 */
#ifndef SX_SESSION_H
#define SX_SESSION_H
#include <stddef.h>
#include "transfer.h"

#define SX_MANIFEST_MAX 512

typedef struct {
    char title_id[SX_TITLE_LEN];
    uint8_t hash[32];       /* sx_tree_hash of the save */
    int64_t mtime;
    uint64_t bytes;
    uint32_t files;
} sx_manifest_entry;

enum { SX_CMD_PUSH = 1, SX_CMD_PULL, SX_CMD_MANIFEST, SX_CMD_BYE };

typedef struct {
    int type;
    char title_id[SX_TITLE_LEN];   /* PUSH, PULL */
    char dir[SX_PATH_MAX];         /* PUSH: folder to send */
    char member[SX_PATH_MAX];      /* PUSH, optional: send only this file or folder below `dir` (e.g. "PCSB00079/20260711-025241.zip") */
} sx_cmd;

typedef struct {
    /* Incoming offer. Return non-zero to accept and write a NON-EXISTING
     * staging path into `staging`. */
    int  (*on_offer)(const sx_offer *o, char *staging, size_t cap, void *user);
    /* The transfer ended; on rc == SX_OK `staging` holds the verified files and the app
     * commits it (sx_commit_dir or a restore routine) or removes it. */
    void (*on_received)(const sx_offer *o, const char *staging, int rc, void *user);
    /* The peer wants `title_id`: write the folder to send, return 0; non-zero = we do not have it. */
    int  (*resolve_title)(const char *title_id, char *dir, size_t cap, void *user);
    /* Our manifest (marked games) to send to the peer. Returns the entry count. */
    size_t (*get_manifest)(sx_manifest_entry *out, size_t max, void *user);
    /* The peer's manifest arrived. */
    void (*on_manifest)(const sx_manifest_entry *e, size_t n, void *user);
    /* Work for the worker: return 1 and fill *cmd, or 0. */
    int  (*next_command)(sx_cmd *cmd, void *user);
    /* A command of ours finished: SX_OK, SX_ERR_REJECTED, SX_ERR_BUSY, SX_ERR_NOTFOUND, or a fatal error. */
    void (*on_command_done)(const sx_cmd *cmd, int rc, void *user);
    sx_progress_cb on_progress;
    uint64_t max_total;     /* largest accepted offer; 0 = 64 MiB */
    void *user;
} sx_session_cb;

typedef struct sx_session sx_session;

sx_session *sx_session_new(sx_transport *t, int primary, const sx_session_cb *cb, volatile int *cancel);
void sx_session_free(sx_session *s);   /* does not close the transport */

/* Both sides call it first (it writes, then reads). */
int sx_session_hello(sx_session *s);

/* One unit of work: handle an incoming frame, else run one local command,
 * else wait up to timeout_ms for something. Returns 0 (keep going),
 * 1 (session closed cleanly) or a negative SX_ERR_* (fatal). */
int sx_session_step(sx_session *s, int timeout_ms);

#endif
