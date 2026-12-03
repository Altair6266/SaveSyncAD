// SPDX-License-Identifier: GPL-3.0-or-later
#include "autosync.h"
#include "transfer.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int cancelled(sx_auto_ctx *c) { return (c->cancel_check && c->cancel_check(c->user)) || (c->cancel && *c->cancel); }
static int progress(uint64_t done, uint64_t total, void *u)
{
    sx_auto_ctx *c = u;
    return cancelled(c) || (c->progress && c->progress(done, total, c->user));
}
static sx_auto_result fail(sx_auto_ctx *c, const char *text)
{
    snprintf(c->error, sizeof c->error, "%s", text);
    return cancelled(c) ? SX_AUTO_CANCELLED : SX_AUTO_FAILED;
}
static int save_base(sx_auto_ctx *c, const sx_game *g, const sx_ver *v)
{
    sx_ver old;
    if (sx_base_get(c->state, "dropbox", g->title_id, &old) || sx_base_set(c->state, "dropbox", g->title_id, v)) return -1;
    if (sx_kv_save(c->state, c->state_path)) { sx_base_set(c->state, "dropbox", g->title_id, &old); return -1; }
    return 0;
}

sx_auto_result sx_autosync_game(sx_auto_ctx *c, const sx_game *g)
{
    char tmp[SX_PATH_MAX * 2], zip[SX_PATH_MAX * 2], stage[SX_PATH_MAX * 2], path[160];
    sx_ver local = {0}, remote = {0}, base = {0};
    db_head head = {0};
    int rc, legacy = 0;
    c->error[0] = 0;
    if (cancelled(c)) return SX_AUTO_CANCELLED;
    if (snprintf(tmp, sizeof tmp, "%s/.tmp/autosync", c->backup_root) >= (int)sizeof tmp ||
        snprintf(zip, sizeof zip, "%s/remote.zip", tmp) >= (int)sizeof zip ||
        snprintf(stage, sizeof stage, "%s/verify", tmp) >= (int)sizeof stage) return fail(c, "temporary path too long");
    if (sx_remove_tree(tmp) || sx_mkdir_p(tmp)) return fail(c, "cannot create sync staging");
    uint32_t files = 0;
    rc = sx_tree_hash_members(g->base, (const char *const *)g->members, g->n_members, NULL, NULL, local.hash, NULL, &files);
    if (rc || !files) return fail(c, "cannot hash local save");
    local.present = 1;
    if (sx_base_get(c->state, "dropbox", g->title_id, &base)) return fail(c, "cannot read sync base");
    rc = db_head_get(c->db, g->title_id, &head);
    if (rc == DB_ERR_NOTFOUND) {
        /* Older versions uploaded dated archives without a pointer. Bootstrap
         * from the newest MANUAL archive, comparing content before any write. */
        db_entry *v = NULL; size_t n = 0;
        snprintf(path, sizeof path, "/%s", g->title_id);
        rc = db_list(c->db, path, &v, &n);
        if (rc != DB_OK) { free(v); return fail(c, db_error_text(c->db)); }
        for (size_t i = 0; i < n; i++) {
            int au;
            if (!v[i].is_folder && !sx_backup_parse_name(v[i].name, NULL, &au) && !au && strcmp(v[i].name, head.file) > 0)
                snprintf(head.file, sizeof head.file, "%s", v[i].name);
        }
        free(v); legacy = 1;
    } else if (rc != DB_OK) return fail(c, db_error_text(c->db));
    if (cancelled(c)) return SX_AUTO_CANCELLED;
    if (head.file[0] && legacy) {
        snprintf(path, sizeof path, "/%s/%s", g->title_id, head.file);
        if (db_download(c->db, path, zip, progress, c) != DB_OK) return fail(c, db_error_text(c->db));
        sx_backup_meta m;
        rc = sx_backup_unpack_checked(zip, g, stage, &m);
        sx_remove_tree(stage);
        if (rc) return fail(c, "cloud backup failed validation");
        remote.present = 1; memcpy(remote.hash, m.hash, 32);
        sx_hex_encode(remote.hash, 32, head.hash);
    } else if (head.file[0]) {
        if (sx_hex_decode(head.hash, remote.hash, 32)) return fail(c, "invalid cloud hash");
        remote.present = 1;
    }
    if (cancelled(c)) return SX_AUTO_CANCELLED;
    /* An absent pointer is never enough evidence to restore a legacy archive
     * selected by its timestamp, even if a base from an earlier run exists. */
    if (legacy && remote.present && memcmp(local.hash, remote.hash, 32)) { sx_remove_tree(tmp); return SX_AUTO_CONFLICT; }
    sx_status status = sx_sync_status(&local, &remote, &base);
    if (status == SX_ST_CONFLICT) { sx_remove_tree(tmp); return SX_AUTO_CONFLICT; }
    sx_action action = sx_auto_action(status, 0);
    if (action == SX_ACT_PUSH) {
        char archive[SX_PATH_MAX * 2];
        int made = 0;
        rc = sx_backup_create(c->backup_root, g, &c->now, 0, c->device, 1, &made, archive, sizeof archive);
        if (rc) return fail(c, "cannot create upload backup");
        sx_backup_meta m;
        if (sx_backup_unpack_checked(archive, g, stage, &m) != SX_OK || memcmp(m.hash, local.hash, 32))
            return fail(c, "local save changed during sync; retry next run");
        sx_remove_tree(stage);
        const char *name = strrchr(archive, '/');
        if (!name) return fail(c, "invalid archive path");
        snprintf(path, sizeof path, "/%s/%s", g->title_id, name + 1);
        rc = db_upload(c->db, archive, path, progress, c);
        if (rc == DB_ERR_CONFLICT) {
            /* Same timestamp is not proof of the same save. Verify the cloud copy. */
            sx_backup_meta existing;
            if (db_download(c->db, path, zip, progress, c) != DB_OK ||
                sx_backup_unpack_checked(zip, g, stage, &existing) != SX_OK || memcmp(existing.hash, local.hash, 32)) {
                sx_remove_tree(tmp); return SX_AUTO_CONFLICT;
            }
        } else if (rc != DB_OK) return fail(c, db_error_text(c->db));
        if (cancelled(c)) return SX_AUTO_CANCELLED;
        snprintf(head.file, sizeof head.file, "%s", name + 1);
        sx_hex_encode(local.hash, 32, head.hash);
        rc = db_head_put(c->db, g->title_id, &head, head.rev);
        if (rc == DB_ERR_CONFLICT) { sx_remove_tree(tmp); return SX_AUTO_CONFLICT; }
        if (rc != DB_OK) return fail(c, db_error_text(c->db));
        if (save_base(c, g, &local)) return fail(c, "uploaded, but cannot save sync base");
        sx_remove_tree(tmp); return SX_AUTO_PUSHED;
    }
    if (action == SX_ACT_PULL) {
        if (!legacy) {
            sx_backup_meta m;
            snprintf(path, sizeof path, "/%s/%s", g->title_id, head.file);
            if (db_download(c->db, path, zip, progress, c) != DB_OK) return fail(c, db_error_text(c->db));
            if (sx_backup_unpack_checked(zip, g, stage, &m) != SX_OK || memcmp(m.hash, remote.hash, 32))
                return fail(c, "cloud backup does not match sync pointer");
            sx_remove_tree(stage);
        }
        if (cancelled(c)) return SX_AUTO_CANCELLED;
        /* Recheck immediately before replacing a save, then use the normal
         * backup-before-restore path. No remote path/base hint is trusted. */
        uint8_t current[32];
        if (sx_tree_hash_members(g->base, (const char *const *)g->members, g->n_members, NULL, NULL, current, NULL, NULL) ||
            memcmp(current, local.hash, 32)) return fail(c, "local save changed during sync");
        if (sx_backup_restore(c->backup_root, c->device, &c->now, zip, g, NULL) != SX_OK)
            return fail(c, "restore failed; previous save backup was retained");
        if (legacy && db_head_put(c->db, g->title_id, &head, "") != DB_OK)
            return fail(c, "restored, but cloud pointer changed; retry next run");
        if (save_base(c, g, &remote)) return fail(c, "restored, but cannot save sync base");
        sx_remove_tree(tmp); return SX_AUTO_PULLED;
    }
    if (legacy && remote.present) {
        rc = db_head_put(c->db, g->title_id, &head, "");
        if (rc == DB_ERR_CONFLICT) { sx_remove_tree(tmp); return SX_AUTO_CONFLICT; }
        if (rc != DB_OK) return fail(c, db_error_text(c->db));
    }
    if (save_base(c, g, &local)) return fail(c, "cannot save sync base");
    sx_remove_tree(tmp); return SX_AUTO_SYNCED;
}
