// SPDX-License-Identifier: GPL-3.0-or-later
#include "adhoc_ptp.h"
#include "netstack.h"

#include <psp2/apputil.h>
#include <psp2/common_dialog.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/netcheck_dialog.h>
#include <psp2/pspnet_adhoc.h>
#include <psp2/pspnet_adhocctl.h>
#include <psp2/system_param.h>
#include <psp2/sysmodule.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LOG(...) do { if (g_log) g_log(__VA_ARGS__); } while (0)

#define PTP_PORT        0x1A2B
#define PTP_BUF         (64 * 1024)
#define REXMT_US        200000u
#define REXMT_CNT       10
#define SEND_TIMEOUT_US 20000000u
#define RECV_SLICE_US   1000000u
#define RECV_IDLE_SLICES 30
#define SEND_CHUNK      16384
#define WBUF_SIZE       65536

/* Diagnostics: where the worker is, and how many calls it made. */
static volatile const char *g_where = "idle";
static volatile unsigned g_polls, g_sends, g_recvs;
static volatile int g_last_poll_rc;
static unsigned g_poll_logged;

const char *sxa_debug_where(void) { return (const char *)g_where; }
void sxa_debug_counters(unsigned *polls, unsigned *sends, unsigned *recvs, int *last_poll_rc)
{
    if (polls) *polls = g_polls;
    if (sends) *sends = g_sends;
    if (recvs) *recvs = g_recvs;
    if (last_poll_rc) *last_poll_rc = g_last_poll_rc;
}

static char g_peer_name[64];
const char *sxa_peer_name(void) { return g_peer_name; }

static sxa_log_fn g_log;
static char g_id[SCE_NET_ADHOCCTL_ADHOCID_LEN + 1];
static int g_ctl_up;

/* ------------------------------------------------------------ bring-up */

int sxa_init(const char *adhoc_id, sxa_log_fn log)
{
    g_log = log;
    if (!adhoc_id || strlen(adhoc_id) != SCE_NET_ADHOCCTL_ADHOCID_LEN) return SXA_ERR_INIT;
    memcpy(g_id, adhoc_id, SCE_NET_ADHOCCTL_ADHOCID_LEN);
    g_id[SCE_NET_ADHOCCTL_ADHOCID_LEN] = 0;

    /* System dialogs need the app's language / enter-button config. */
    SceAppUtilInitParam ip;
    SceAppUtilBootParam bp;
    memset(&ip, 0, sizeof ip);
    memset(&bp, 0, sizeof bp);
    int rc = sceAppUtilInit(&ip, &bp);
    LOG("sceAppUtilInit -> 0x%08x", (unsigned)rc);
    SceCommonDialogConfigParam cfg;
    sceCommonDialogConfigParamInit(&cfg);
    int v = 0;
    if (sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_LANG, &v) >= 0)
        cfg.language = (SceSystemParamLang)v;
    v = 0;
    if (sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_ENTER_BUTTON, &v) >= 0)
        cfg.enterButtonAssign = (SceSystemParamEnterButtonAssign)v;
    rc = sceCommonDialogSetConfigParam(&cfg);
    LOG("sceCommonDialogSetConfigParam -> 0x%08x", (unsigned)rc);

    /* the same order as the version verified on hardware: both system modules first ... */
    rc = sceSysmoduleLoadModule(SCE_SYSMODULE_NET);
    LOG("sysmodule NET -> 0x%08x", (unsigned)rc);
    if (rc < 0) return SXA_ERR_INIT;
    rc = sceSysmoduleLoadModule(SCE_SYSMODULE_PSPNET_ADHOC); /* without it sceNetAdhocInit crashes */
    LOG("sysmodule PSPNET_ADHOC -> 0x%08x", (unsigned)rc);
    if (rc < 0) return SXA_ERR_INIT;
    /* ... then the network stack, which is shared with the Dropbox client (started once, in netstack.c) */
    if (sx_netstack_init((sx_net_log_fn)log) != 0) return SXA_ERR_INIT;
    rc = sceNetAdhocInit();
    LOG("sceNetAdhocInit -> 0x%08x", (unsigned)rc);
    return rc < 0 ? SXA_ERR_INIT : SXA_OK;
}

static void adhocctl_up(void)
{
    if (g_ctl_up) return;
    SceNetAdhocctlAdhocId id;
    memset(&id, 0, sizeof id);
    id.type = SCE_NET_ADHOCCTL_ADHOCTYPE_RESERVED;
    memcpy(id.data, g_id, SCE_NET_ADHOCCTL_ADHOCID_LEN);
    int rc = sceNetAdhocctlInit(&id);
    LOG("sceNetAdhocctlInit -> 0x%08x", (unsigned)rc);
    if (rc >= 0 || (unsigned)rc == SCE_ERROR_NET_ADHOCCTL_ALREADY_INITIALIZED) g_ctl_up = 1;
}

int sxa_dialog_begin(void)
{
    static SceNetCheckDialogParam p;
    static SceNetAdhocctlGroupName gn;
    adhocctl_up();
    if (!g_ctl_up) return SXA_ERR_INIT;
    sceNetCheckDialogParamInit(&p);
    p.mode = SCE_NETCHECK_DIALOG_MODE_PSP_ADHOC_CONN;
    memset(&gn, 0, sizeof gn);          /* unnamed cell */
    p.groupName = &gn;                  /* never NULL */
    memcpy(p.npCommunicationId.data, g_id, 9);
    p.npCommunicationId.term = '\0';
    p.npCommunicationId.num = 0;
    p.timeoutUs = 0;
    int rc = sceNetCheckDialogInit(&p);
    LOG("NetCheckDialogInit(CONN) -> 0x%08x", (unsigned)rc);
    return rc < 0 ? SXA_ERR_DIALOG : SXA_OK;
}

int sxa_dialog_poll(void)
{
    if (sceNetCheckDialogGetStatus() != SCE_COMMON_DIALOG_STATUS_FINISHED) return SXA_DLG_RUNNING;
    SceNetCheckDialogResult r;
    memset(&r, 0, sizeof r);
    int rc = sceNetCheckDialogGetResult(&r);
    LOG("NetCheckDialogGetResult -> 0x%08x result=0x%08x", (unsigned)rc, (unsigned)r.result);
    sceNetCheckDialogTerm();
    return (rc >= 0 && r.result == SCE_COMMON_DIALOG_RESULT_OK) ? SXA_DLG_OK : SXA_DLG_FAILED;
}

/* ------------------------------------------------------------ PTP stream */

typedef struct {
    int sid, lid;
    volatile int *cancel;
    size_t wlen;
    uint8_t wbuf[WBUF_SIZE]; /* small writes (frame headers) are coalesced */
    uint8_t pb[4096];        /* bytes read by poll(), handed out by recv() first */
    size_t pb_len, pb_off;
} ptp_ctx;

#define CANCELLED(c) ((c)->cancel && *(c)->cancel)

static int ptp_flush(ptp_ctx *c)
{
    size_t off = 0;
    if (c->wlen) { g_where = "send"; g_sends++; }
    while (off < c->wlen) {
        if (CANCELLED(c)) return -1;
        int len = (int)(c->wlen - off);
        if (len > SEND_CHUNK) len = SEND_CHUNK;
        int want = len;
        int rc = sceNetAdhocPtpSend(c->sid, c->wbuf + off, &len, SEND_TIMEOUT_US, 0);
        if (rc < 0 || len <= 0 || len > want) return -1;
        off += (size_t)len;
    }
    c->wlen = 0;
    g_where = "idle";
    return 0;
}

static int ptp_send(sx_transport *t, const void *buf, size_t n)
{
    ptp_ctx *c = t->ctx;
    const uint8_t *p = buf;
    while (n) {
        size_t take = WBUF_SIZE - c->wlen;
        if (take > n) take = n;
        memcpy(c->wbuf + c->wlen, p, take);
        c->wlen += take; p += take; n -= take;
        if (c->wlen == WBUF_SIZE && ptp_flush(c)) return -1;
    }
    return 0;
}

/*
 * Waiting for data WITHOUT relying on receive timeouts.
 *
 * Hardware finding (e2e run 2): a blocking sceNetAdhocPtpRecv with a 1 ms
 * timeout never returned, so blocking-call timeouts cannot be trusted.
 * Two independent ways to ask "is there data?" are offered; the choice can be
 * switched at run time (sxa_set_poll_mode) to see which one the firmware honours:
 *   0  non-blocking PtpRecv (SCE_NET_ADHOC_F_NONBLOCK): returns WOULD_BLOCK when
 *      empty; whatever it receives is kept in a pushback buffer.
 *   1  sceNetAdhocGetPtpStat: the socket's receive-buffer byte count; a
 *      blocking PtpRecv is only issued once data is known to be there.
 */
static volatile int g_poll_mode;
void sxa_set_poll_mode(int mode) { g_poll_mode = mode ? 1 : 0; }
int sxa_get_poll_mode(void) { return g_poll_mode; }

static uint64_t now_us(void) { return sceKernelGetProcessTimeWide(); }

static int fill_nonblock(ptp_ctx *c)                 /* 1 data, 0 nothing, -1 error */
{
    int len = (int)sizeof c->pb;
    uint64_t t0 = now_us();
    g_where = "nbrecv"; g_polls++;
    int rc = sceNetAdhocPtpRecv(c->sid, c->pb, &len, 0, SCE_NET_ADHOC_F_NONBLOCK);
    g_where = "idle";
    g_last_poll_rc = rc;
    if (g_poll_logged < 6) {
        g_poll_logged++;
        LOG("nonblock recv #%u: rc=0x%08x len=%d, took %u us", g_poll_logged, (unsigned)rc, len, (unsigned)(now_us() - t0));
    }
    if ((unsigned)rc == SCE_ERROR_NET_ADHOC_WOULD_BLOCK || (unsigned)rc == SCE_ERROR_NET_ADHOC_TIMEOUT) return 0;
    if (rc < 0) return -1;
    if (len <= 0) return 0;
    c->pb_off = 0;
    c->pb_len = (size_t)len;
    return 1;
}

static int stat_readable(ptp_ctx *c)                 /* 1 readable, 0 not, -1 closed/error */
{
    SceNetAdhocPtpStat st[16];
    int buflen = (int)sizeof st;
    uint64_t t0 = now_us();
    g_where = "stat"; g_polls++;
    int rc = sceNetAdhocGetPtpStat(&buflen, st);
    g_where = "idle";
    g_last_poll_rc = rc;
    if (rc < 0) { LOG("GetPtpStat -> 0x%08x", (unsigned)rc); return -1; }
    int n = buflen / (int)sizeof st[0];
    if (n > 16) n = 16;
    for (int i = 0; i < n; i++) {
        if (st[i].id != c->sid) continue;
        if (g_poll_logged < 6) {
            g_poll_logged++;
            LOG("ptp stat #%u: id=%d state=%d rcv=%u snd=%u, took %u us", g_poll_logged, st[i].id, st[i].state,
                (unsigned)st[i].rcv_sb_cc, (unsigned)st[i].snd_sb_cc, (unsigned)(now_us() - t0));
        }
        if (st[i].state != SCE_NET_ADHOC_PTP_STATE_ESTABLISHED) return -1;
        return st[i].rcv_sb_cc > 0 ? 1 : 0;
    }
    LOG("GetPtpStat: socket %d not listed (%d entries)", c->sid, n);
    return -1;
}

/* 1: data is available (in the pushback buffer, or confirmed by the stat);
 * 0: nothing within timeout_ms; -1: closed / error / cancelled. */
static int wait_readable(ptp_ctx *c, int timeout_ms)
{
    if (c->pb_off < c->pb_len) return 1;
    uint64_t start = now_us();
    for (;;) {
        int r = g_poll_mode ? stat_readable(c) : fill_nonblock(c);
        if (r != 0) return r;
        if (CANCELLED(c)) return -1;
        if (timeout_ms <= 0 || (int64_t)(now_us() - start) >= (int64_t)timeout_ms * 1000) return 0;
        sceKernelDelayThread(2000);
    }
}

#define RECV_IDLE_LIMIT_MS 30000

/* Everything we sent must be on the wire before we wait for the peer. */
static int ptp_recv(sx_transport *t, void *buf, size_t n)
{
    ptp_ctx *c = t->ctx;
    uint8_t *p = buf;
    int idle_ms = 0;
    if (ptp_flush(c)) return -1;
    while (n) {
        while (n && c->pb_off < c->pb_len) {          /* bytes already fetched */
            size_t take = c->pb_len - c->pb_off;
            if (take > n) take = n;
            memcpy(p, c->pb + c->pb_off, take);
            c->pb_off += take; p += take; n -= take;
        }
        if (!n) break;
        if (CANCELLED(c)) return -1;
        int r = wait_readable(c, 100);
        if (r < 0) return -1;
        if (r == 0) { idle_ms += 100; if (idle_ms >= RECV_IDLE_LIMIT_MS) return -1; continue; }
        idle_ms = 0;
        if (c->pb_off < c->pb_len) continue;          /* mode 0: the data is in the pushback buffer */
        /* mode 1: the stat says data is there, so a blocking read returns at once */
        int len = n > 65536 ? 65536 : (int)n;
        g_where = "recv"; g_recvs++;
        int rc = sceNetAdhocPtpRecv(c->sid, p, &len, RECV_SLICE_US, 0);
        g_where = "idle";
        if (rc < 0) {
            if ((unsigned)rc == SCE_ERROR_NET_ADHOC_TIMEOUT) continue;
            return -1;
        }
        if (len > 0) { p += len; n -= (size_t)len; }
    }
    return 0;
}

static int ptp_poll(sx_transport *t, int timeout_ms)
{
    ptp_ctx *c = t->ctx;
    if (ptp_flush(c)) return -1;
    return wait_readable(c, timeout_ms);
}

static int ptp_flush_hook(sx_transport *t) { return ptp_flush(t->ctx); }

static void ptp_close(sx_transport *t)
{
    ptp_ctx *c = t->ctx;
    if (c->sid >= 0) {
        ptp_flush(c);
        sceNetAdhocPtpFlush(c->sid, 5000000u, 0);
        sceKernelDelayThread(300000);
        sceNetAdhocPtpClose(c->sid, 0);
        c->sid = -1;
    }
    if (c->lid >= 0) { sceNetAdhocPtpClose(c->lid, 0); c->lid = -1; }
}

/* ------------------------------------------------------------ connect */

static int find_peer(const SceNetEtherAddr *own, SceNetEtherAddr *peer, volatile int *cancel)
{
    for (int t = 0; t < 120; t++) {
        if (cancel && *cancel) return SXA_ERR_CANCEL;
        int buflen = 0;
        int rc = sceNetAdhocctlGetPeerList(&buflen, NULL);
        if (rc >= 0 && buflen >= (int)sizeof(SceNetAdhocctlPeerInfo)) {
            void *buf = malloc((size_t)buflen);
            if (buf) {
                int bl = buflen;
                rc = sceNetAdhocctlGetPeerList(&bl, buf);
                if (rc >= 0) {
                    int n = bl / (int)sizeof(SceNetAdhocctlPeerInfo);
                    SceNetAdhocctlPeerInfo *pi = buf;
                    for (int i = 0; i < n; i++) {
                        if (memcmp(&pi[i].macAddr, own, sizeof *own) != 0) {
                            memcpy(peer, &pi[i].macAddr, sizeof *peer);
                            snprintf(g_peer_name, sizeof g_peer_name, "%s", (const char *)pi[i].nickname.data);
                            free(buf);
                            return SXA_OK;
                        }
                    }
                }
                free(buf);
            }
        }
        if (t % 10 == 0) LOG("waiting for peer... %ds", t);
        sceKernelDelayThread(1000000);
    }
    return SXA_ERR_NOPEER;
}

int sxa_connect(sx_transport **out, int *listener, volatile int *cancel)
{
    SceNetEtherAddr own, peer;
    g_peer_name[0] = 0;
    memset(&own, 0, sizeof own);
    memset(&peer, 0, sizeof peer);
    if (sceNetAdhocctlGetEtherAddr(&own) < 0) return SXA_ERR_PTP;
    int rc = find_peer(&own, &peer, cancel);
    if (rc) return rc;

    ptp_ctx *c = calloc(1, sizeof *c);
    sx_transport *t = calloc(1, sizeof *t);
    if (!c || !t) { free(c); free(t); return SXA_ERR_NOMEM; }
    c->sid = c->lid = -1;
    c->cancel = cancel;

    int lis = memcmp(&own, &peer, sizeof own) < 0;
    if (lis) {
        c->lid = sceNetAdhocPtpListen(&own, PTP_PORT, PTP_BUF, REXMT_US, REXMT_CNT, 1, 0);
        LOG("PtpListen -> 0x%08x", (unsigned)c->lid);
        if (c->lid >= 0) {
            SceNetEtherAddr from;
            SceUShort16 fport = 0;
            c->sid = sceNetAdhocPtpAccept(c->lid, &from, &fport, 30000000u, 0);
            LOG("PtpAccept -> 0x%08x", (unsigned)c->sid);
        }
    } else {
        sceKernelDelayThread(2000000); /* let the listener come up first */
        for (int a = 0; a < 5 && c->sid < 0; a++) {
            if (cancel && *cancel) break;
            int id = sceNetAdhocPtpOpen(&own, PTP_PORT + 1, &peer, PTP_PORT, PTP_BUF, REXMT_US, REXMT_CNT, 0);
            LOG("PtpOpen #%d -> 0x%08x", a, (unsigned)id);
            if (id < 0) { sceKernelDelayThread(2000000); continue; }
            rc = sceNetAdhocPtpConnect(id, 15000000u, 0);
            LOG("PtpConnect -> 0x%08x", (unsigned)rc);
            if (rc >= 0) c->sid = id;
            else { sceNetAdhocPtpClose(id, 0); sceKernelDelayThread(2000000); }
        }
    }
    if (c->sid < 0) {
        if (c->lid >= 0) sceNetAdhocPtpClose(c->lid, 0);
        free(c); free(t);
        return (cancel && *cancel) ? SXA_ERR_CANCEL : SXA_ERR_PTP;
    }
    t->send = ptp_send; t->recv = ptp_recv; t->close = ptp_close; t->ctx = c; t->poll = ptp_poll; t->flush = ptp_flush_hook;
    *out = t;
    if (listener) *listener = lis;
    return SXA_OK;
}

void sxa_leave(void)
{
    if (g_ctl_up) { sceNetAdhocctlTerm(); g_ctl_up = 0; }
    int rc = sceNetAdhocTerm();
    LOG("leave: sceNetAdhocTerm -> 0x%08x", (unsigned)rc);
    rc = sceNetAdhocInit();
    LOG("leave: sceNetAdhocInit -> 0x%08x", (unsigned)rc);
}

void sxa_shutdown(void)
{
    if (g_ctl_up) { sceNetAdhocctlTerm(); g_ctl_up = 0; }
    sceNetAdhocTerm();
}
