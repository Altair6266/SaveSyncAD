// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SX_TRANSFER_H
#define SX_TRANSFER_H
#include <stdint.h>
#include "proto.h"
#include "transport.h"

typedef struct {
    char title_id[SX_TITLE_LEN]; /* NUL-terminated, e.g. "PCSE00120" */
    uint32_t file_count;
    uint64_t total_bytes;
} sx_offer;

typedef struct {
    uint64_t done, total;   /* bytes */
    uint32_t file_index, file_count;
    const char *file;       /* current file (relative path) */
} sx_progress;

typedef void (*sx_progress_cb)(const sx_progress *p, void *user);
/* Return non-zero to accept the incoming offer. */
typedef int (*sx_offer_cb)(const sx_offer *offer, void *user);

/* `cancel` may be NULL; when it becomes non-zero the transfer aborts. */

/* Send every regular file under `dir` (recursively). */
int sx_send_dir(sx_transport *t, const char *dir, const char *title_id,
                sx_progress_cb on_progress, void *user, volatile int *cancel);

/* Receive into `staging` (must NOT exist yet; created here). Everything is
 * verified (per-frame CRC + per-file SHA-256) before returning SX_OK.
 * On any failure the staging directory is removed. The caller decides how
 * to commit it (sx_commit_dir for plain folders, or a save-restore routine
 * for native Vita saves). */
int sx_recv_dir(sx_transport *t, const char *staging, uint64_t max_total,
                sx_offer_cb on_offer, sx_progress_cb on_progress, void *user,
                volatile int *cancel, sx_offer *offer_out);

typedef struct sx_plan sx_plan;

/* ---- Staged API (used by sessions; sx_send_dir / sx_recv_dir are built on it) ----
 * Sender:   plan = sx_plan_new(dir); sx_plan_send_offer(); <wait for ACCEPT>;
 *           sx_plan_stream().
 * Receiver: sx_offer_parse(); <send ACCEPT>; sx_recv_stream(). */
sx_plan *sx_plan_new(const char *dir, int *err);
void sx_plan_free(sx_plan *p);
void sx_plan_totals(const sx_plan *p, uint64_t *bytes, uint32_t *files);
int sx_plan_send_offer(sx_transport *t, const sx_plan *p, const char *title_id);
int sx_plan_stream(sx_transport *t, const char *dir, const sx_plan *p, sx_progress_cb on_progress,
                   void *user, volatile int *cancel);

int sx_title_ok(const char title[SX_TITLE_LEN]);   /* 1..15 characters of [A-Za-z0-9_-], any NUL-terminated string */
int sx_offer_parse(const uint8_t *payload, uint32_t len, uint64_t max_total, sx_offer *out);
/* ACCEPT(1) must already be sent. `staging` must not exist; it is removed on failure. */
int sx_recv_stream(sx_transport *t, const char *staging, const sx_offer *offer,
                   sx_progress_cb on_progress, void *user, volatile int *cancel);

/* Replace `dest` with `staging`, keeping the previous `dest` as `dest.bak`
 * (an older .bak is discarded). Restores the old state if the swap fails. */
int sx_commit_dir(const char *staging, const char *dest);

/* Canonical content hash of a folder: SHA-256 over the sorted list of
 * (relative path, size, SHA-256 of contents). Independent of file order,
 * timestamps and directory entries. `keep` (may be NULL) returns non-zero for
 * the files to include (e.g. to skip system files). Used to tell whether a
 * save changed, see syncstate.h. */
typedef int (*sx_keep_fn)(const char *rel, void *user);
int sx_tree_hash(const char *dir, sx_keep_fn keep, void *user, uint8_t out[32],
                 uint64_t *total_bytes, uint32_t *file_count);

/* ---- Member sets ----
 * A game's save is a set of "members" (files or folders) below a base folder:
 *   Vita game     base = the save root,           members = { "PCSB00079" }
 *   PSP game      base = ux0:pspemu/PSP/SAVEDATA, members = its slot folders
 *   RetroArch     base = ux0:data/retroarch,      members = { "savefiles/Mario.srm", ... }
 * Paths sent over the wire are relative to the base, so the receiver puts
 * everything back in the same place. */
/* Visit every file of a member set in a stable order (folders are expanded). cb returns 0 to go on. */
int sx_members_enum(const char *base, const char *const *members, size_t n,
                    int (*cb)(const char *rel, uint64_t size, void *user), void *user);
int sx_tree_hash_members(const char *base, const char *const *members, size_t n, sx_keep_fn keep, void *user,
                         uint8_t out[32], uint64_t *total_bytes, uint32_t *file_count);
sx_plan *sx_plan_new_members(const char *base, const char *const *members, size_t n, int *err);
/* One-shot send of a member set (hello + offer + stream), like sx_send_dir. */
int sx_send_members(sx_transport *t, const char *base, const char *const *members, size_t n,
                    const char *title_id, sx_progress_cb on_progress, void *user, volatile int *cancel);

/* Install a received staging folder into `base`. What counts as one member is set by `depth`:
 *   depth >= 1: the entries at that level of the staging tree (1 = its top-level
 *               entries: a Vita save folder or PSP slot folders); files that sit
 *               shallower are members themselves;
 *   depth == 0: every regular file is a member (RetroArch: never replace a whole
 *               savefiles/ folder, other games live there).
 * Each member that already exists is first moved to backup_dir/<member>
 * (an older backup of it is discarded), then replaced. If anything fails,
 * every member installed so far is rolled back and its received data goes back to
 * the staging folder (kept, so the install can be retried). On success the staging
 * folder is removed. */
int sx_commit_members(const char *staging, const char *base, const char *backup_dir, int depth);

int sx_remove_tree(const char *path);
int sx_mkdir_p(const char *path);           /* creates every missing folder; 0 ok */
int sx_mkdir_parent(const char *file);      /* ... for the folder that contains `file` */
const char *sx_strerror(int err);

#endif
