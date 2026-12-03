// SPDX-License-Identifier: GPL-3.0-or-later
#include "net.h"

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/core/backup.h"
#include "../src/core/session.h"
#include "../src/core/transfer.h"
#include "../src/vita/adhoc_ptp.h"

#define LOCK() sceKernelLockMutex(g_mtx, 1, NULL)
#define UNLOCK() sceKernelUnlockMutex(g_mtx, 1)
#define OFFER_WAIT_MS 25000
#define MAX_ARCHIVE (512ull * 1024 * 1024)

static SceUID g_mtx = -1;
static net_log_fn g_log;
static int g_inited;
static volatile int g_state;
static volatile int g_cancel;
static char g_root[SX_PATH_MAX], g_device[40], g_peer[64];

typedef struct { char zip_rel[SX_PATH_MAX]; char id[SX_TITLE_LEN]; } sendreq;
static sendreq g_q[8];
static int g_qn;
static int g_bye;

static net_xfer_t g_xfer;
static struct { int pending; char id[SX_TITLE_LEN]; uint64_t bytes; uint32_t files; int answer; } g_offer;
static int g_recv_restore;
static int g_stage_n;
static net_event_t g_ev[16];
static int g_evn;

#define LOG(...) do { if (g_log) g_log(__VA_ARGS__); } while (0)

static uint32_t now_ms(void) { return (uint32_t)(sceKernelGetProcessTimeWide() / 1000); }

static void post(int kind, int rc, const char *id, const char *text, const char *path, int restore)
{
    LOCK();
    if (g_evn < 16) {
        net_event_t *e = &g_ev[g_evn++];
        memset(e, 0, sizeof *e);
        e->kind = kind; e->rc = rc; e->restore = restore;
        if (id) snprintf(e->id, sizeof e->id, "%s", id);
        if (text) snprintf(e->text, sizeof e->text, "%s", text);
        if (path) snprintf(e->path, sizeof e->path, "%s", path);
    }
    UNLOCK();
}

int net_next_event(net_event_t *e)
{
    int got = 0;
    LOCK();
    if (g_evn > 0) { *e = g_ev[0]; memmove(&g_ev[0], &g_ev[1], (size_t)(g_evn - 1) * sizeof g_ev[0]); g_evn--; got = 1; }
    UNLOCK();
    return got;
}

/* ---- the session's callbacks (they run on the worker thread) ---- */

static int cb_on_offer(const sx_offer *o, char *staging, size_t cap, void *u)
{
    (void)u;
    LOCK();
    g_offer.pending = 1; g_offer.bytes = o->total_bytes; g_offer.files = o->file_count; g_offer.answer = 0;
    snprintf(g_offer.id, sizeof g_offer.id, "%s", o->title_id);
    UNLOCK();
    uint32_t t0 = now_ms();
    int ans = 0;
    while (!g_cancel && now_ms() - t0 < OFFER_WAIT_MS) {          /* the user decides */
        LOCK(); ans = g_offer.answer; UNLOCK();
        if (ans) break;
        sceKernelDelayThread(30000);
    }
    LOCK(); g_offer.pending = 0; g_offer.answer = 0; UNLOCK();
    if (ans != 1 && ans != 2) { LOG("incoming %s declined (answer %d)", o->title_id, ans); return 0; }
    snprintf(staging, cap, "%s/.tmp/recv%d", g_root, g_stage_n++);
    sx_remove_tree(staging);
    LOCK();
    g_recv_restore = (ans == 1);
    memset(&g_xfer, 0, sizeof g_xfer);
    g_xfer.dir = 2; g_xfer.total = o->total_bytes; g_xfer.since_ms = now_ms();
    snprintf(g_xfer.name, sizeof g_xfer.name, "%s", o->title_id);
    UNLOCK();
    return 1;
}

static void cb_on_progress(const sx_progress *p, void *u)
{
    (void)u;
    LOCK(); g_xfer.done = p->done; g_xfer.total = p->total; UNLOCK();
}

static void cb_on_received(const sx_offer *o, const char *staging, int rc, void *u)
{
    (void)u;
    int restore;
    LOCK(); g_xfer.dir = 0; restore = g_recv_restore; UNLOCK();
    if (rc != SX_OK) { post(NE_ERROR, rc, o->title_id, sx_strerror(rc), NULL, 0); return; }

    /* the staging folder holds <ID>/<date>.zip: take the archive, put it in the backups folder, check it */
    char final_path[SX_PATH_MAX * 2];
    sx_backup_meta m;
    int r = sx_backup_store_received(staging, g_root, o->title_id, final_path, sizeof final_path, &m);
    if (r != SX_OK) { post(NE_ERROR, r, o->title_id, "The received file is not a valid backup", NULL, 0); return; }
    LOG("received %s -> %s, restore=%d", o->title_id, final_path, restore);
    post(NE_RECEIVED, SX_OK, o->title_id, m.name, final_path, restore);
}

static int cb_resolve(const char *title, char *dir, size_t cap, void *u) { (void)title; (void)dir; (void)cap; (void)u; return -1; }
static size_t cb_get_manifest(sx_manifest_entry *out, size_t max, void *u) { (void)out; (void)max; (void)u; return 0; }
static void cb_on_manifest(const sx_manifest_entry *e, size_t n, void *u) { (void)e; (void)n; (void)u; }

static int cb_next_command(sx_cmd *c, void *u)
{
    (void)u;
    int got = 0;
    LOCK();
    if (g_bye) {
        g_bye = 0;
        memset(c, 0, sizeof *c);
        c->type = SX_CMD_BYE;
        got = 1;
    } else if (g_qn > 0) {
        sendreq r = g_q[0];
        memmove(&g_q[0], &g_q[1], (size_t)(g_qn - 1) * sizeof g_q[0]);
        g_qn--;
        memset(c, 0, sizeof *c);
        c->type = SX_CMD_PUSH;
        snprintf(c->title_id, sizeof c->title_id, "%s", r.id);
        snprintf(c->dir, sizeof c->dir, "%s", g_root);
        snprintf(c->member, sizeof c->member, "%s", r.zip_rel);
        memset(&g_xfer, 0, sizeof g_xfer);
        g_xfer.dir = 1; g_xfer.since_ms = now_ms();
        snprintf(g_xfer.name, sizeof g_xfer.name, "%s", r.id);
        got = 1;
    }
    UNLOCK();
    return got;
}

static void cb_done(const sx_cmd *c, int rc, void *u)
{
    (void)u;
    LOCK(); g_xfer.dir = 0; UNLOCK();
    if (c->type == SX_CMD_PUSH) post(NE_SENT, rc, c->title_id, sx_strerror(rc), NULL, 0);
}

static int worker(SceSize args, void *argp)
{
    (void)args; (void)argp;
    sx_transport *t = NULL;
    int listener = 0;
    int rc = sxa_connect(&t, &listener, &g_cancel);
    if (rc != SXA_OK) {
        const char *why = rc == SXA_ERR_NOPEER ? "The other console was not found" : rc == SXA_ERR_CANCEL ? "Cancelled" : "Could not connect";
        post(NE_ERROR, rc, "", why, NULL, 0);
    } else {
        sx_session_cb cb;
        memset(&cb, 0, sizeof cb);
        cb.on_offer = cb_on_offer; cb.on_received = cb_on_received; cb.resolve_title = cb_resolve;
        cb.get_manifest = cb_get_manifest; cb.on_manifest = cb_on_manifest;
        cb.next_command = cb_next_command; cb.on_command_done = cb_done; cb.on_progress = cb_on_progress;
        cb.max_total = MAX_ARCHIVE;
        sx_session *s = sx_session_new(t, listener, &cb, &g_cancel);
        rc = s ? sx_session_hello(s) : SX_ERR_NOMEM;
        if (rc == SX_OK) {
            snprintf(g_peer, sizeof g_peer, "%s", sxa_peer_name());
            g_state = NET_CONNECTED;
            post(NE_CONNECTED, SX_OK, "", g_peer, NULL, 0);
            while ((rc = sx_session_step(s, 40)) == 0) {}
            LOG("session ended: %d (%s)", rc, rc == 1 ? "closed" : sx_strerror(rc));
            post(NE_DISCONNECTED, rc == 1 ? SX_OK : rc, "", rc == 1 ? "" : sx_strerror(rc), NULL, 0);
        } else {
            post(NE_ERROR, rc, "", "The other console did not answer", NULL, 0);
        }
        sx_session_free(s);
        sx_transport_free(t);
    }
    LOCK(); g_xfer.dir = 0; g_qn = 0; g_offer.pending = 0; UNLOCK();
    sxa_leave();
    g_peer[0] = 0;
    g_state = NET_OFF;
    return sceKernelExitDeleteThread(0);
}

/* ---- the UI's side ---- */

int net_init(const char *adhoc_id, net_log_fn log)
{
    g_log = log;
    if (g_inited) return 0;
    g_mtx = sceKernelCreateMutex("net", 0, 0, NULL);
    if (g_mtx < 0) return -1;
    if (sxa_init(adhoc_id, (sxa_log_fn)log) != SXA_OK) return -1;
    g_inited = 1;
    return 0;
}

int net_dialog_begin(void)
{
    if (!g_inited || g_state != NET_OFF) return -1;
    if (sxa_dialog_begin() != SXA_OK) return -1;
    g_state = NET_DIALOG;
    return 0;
}

int net_dialog_poll(void)
{
    int d = sxa_dialog_poll();
    if (d == SXA_DLG_FAILED) g_state = NET_OFF;
    return d;
}

int net_session_start(const char *backup_root, const char *device)
{
    snprintf(g_root, sizeof g_root, "%s", backup_root);
    snprintf(g_device, sizeof g_device, "%s", device);
    g_cancel = 0; g_bye = 0;
    g_state = NET_CONNECTING;
    SceUID th = sceKernelCreateThread("adhoc", worker, 0x40, 0x20000, 0, 0, NULL);
    if (th < 0) { g_state = NET_OFF; return -1; }
    sceKernelStartThread(th, 0, NULL);
    return 0;
}

void net_disconnect(void)
{
    if (g_state == NET_CONNECTED) { LOCK(); g_bye = 1; UNLOCK(); }
    else if (g_state == NET_CONNECTING) g_cancel = 1;
}

void net_cancel(void) { g_cancel = 1; }
int net_state(void) { return g_state; }
const char *net_peer(void) { return g_peer; }

void net_get_xfer(net_xfer_t *x)
{
    if (g_mtx < 0) { memset(x, 0, sizeof *x); return; }
    LOCK(); *x = g_xfer; UNLOCK();
}

int net_send(const char *zip_rel, const char *title_id)
{
    int rc = -1;
    if (g_state != NET_CONNECTED || !sx_title_ok(title_id)) return -1;
    LOCK();
    if (g_qn < 8) {
        snprintf(g_q[g_qn].zip_rel, sizeof g_q[g_qn].zip_rel, "%s", zip_rel);
        snprintf(g_q[g_qn].id, sizeof g_q[g_qn].id, "%s", title_id);
        g_qn++;
        rc = 0;
    }
    UNLOCK();
    return rc;
}

int net_offer_pending(char *id, size_t cap, uint64_t *bytes, uint32_t *files)
{
    int p;
    if (g_mtx < 0) return 0;
    LOCK();
    p = g_offer.pending && g_offer.answer == 0;
    if (p) { snprintf(id, cap, "%s", g_offer.id); if (bytes) *bytes = g_offer.bytes; if (files) *files = g_offer.files; }
    UNLOCK();
    return p;
}

void net_offer_answer(int answer)
{
    LOCK();
    if (g_offer.pending) g_offer.answer = answer;
    UNLOCK();
}

void net_shutdown(void)
{
    if (g_state == NET_CONNECTED || g_state == NET_CONNECTING) { net_disconnect(); g_cancel = 1; }
    for (int i = 0; i < 60 && g_state != NET_OFF && g_state != NET_DIALOG; i++) sceKernelDelayThread(50000);
    if (g_inited) sxa_shutdown();
}
