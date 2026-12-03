// SPDX-License-Identifier: GPL-3.0-or-later
// Host test: the REAL src/vita/adhoc_ptp.c transport (send coalescing, poll via
// PtpRecv + pushback, recv) running the session tests, with a fake PTP that
// behaves like the hardware: TIMEOUT errors when idle, data in small segments.
#define _GNU_SOURCE
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "../../src/vita/adhoc_ptp.c"   /* statics visible on purpose */

static int g_fakefd[4096];
__attribute__((constructor)) static void init_fds(void) { for (int i = 0; i < 4096; i++) g_fakefd[i] = -1; }
static int g_nfd = 1;
static volatile unsigned g_fake_timeouts, g_fake_reads;

int sceNetAdhocPtpSend(int id, const void *data, int *len, unsigned int timeout, int flag)
{
    (void)timeout; (void)flag;
    const uint8_t *p = data; int left = *len;
    while (left > 0) {
        ssize_t n = send(g_fakefd[id], p, (size_t)left, MSG_NOSIGNAL);
        if (n <= 0) { if (n < 0 && errno == EINTR) continue; return (int)SCE_ERROR_NET_ADHOC_DISCONNECTED; }
        p += n; left -= (int)n;
    }
    return 0;
}

int sceNetAdhocPtpRecv(int id, void *buf, int *len, unsigned int timeout, int flag)
{
    (void)timeout;   /* like the hardware: a BLOCKING recv ignores the timeout and waits for data forever */
    struct pollfd pf = { g_fakefd[id], POLLIN, 0 };
    int r = poll(&pf, 1, (flag & SCE_NET_ADHOC_F_NONBLOCK) ? 0 : -1);
    if (r == 0) { g_fake_timeouts++; return (int)SCE_ERROR_NET_ADHOC_WOULD_BLOCK; }
    int seg = 1 + (int)(rand() % 1500);                 /* small segments, like a radio */
    int want = *len < seg ? *len : seg;
    ssize_t n = recv(g_fakefd[id], buf, (size_t)want, 0);
    if (n <= 0) return (int)SCE_ERROR_NET_ADHOC_DISCONNECTED;
    *len = (int)n;
    g_fake_reads++;
    return 0;
}

#include <sys/ioctl.h>
int sceNetAdhocGetPtpStat(int *buflen, void *buf)
{
    SceNetAdhocPtpStat *st = buf;
    int max = *buflen / (int)sizeof *st, n = 0;
    for (int id = 1; id < g_nfd && n < max; id++) {
        if (g_fakefd[id] < 0) continue;
        int avail = 0;
        ioctl(g_fakefd[id], FIONREAD, &avail);
        memset(&st[n], 0, sizeof st[n]);
        st[n].id = id; st[n].rcv_sb_cc = (unsigned)avail; st[n].state = SCE_NET_ADHOC_PTP_STATE_ESTABLISHED;
        n++;
    }
    *buflen = n * (int)sizeof *st;
    return 0;
}

int sceNetAdhocPtpFlush(int id, unsigned int t, int f) { (void)id; (void)t; (void)f; return 0; }
int sceNetAdhocPtpClose(int id, int f) { (void)f; if (g_fakefd[id] >= 0) { close(g_fakefd[id]); g_fakefd[id] = -1; } return 0; }

/* stubs: only referenced, never executed here */
int sceAppUtilInit(SceAppUtilInitParam *a, SceAppUtilBootParam *b) { (void)a; (void)b; return 0; }
int sceAppUtilSystemParamGetInt(int id, int *v) { (void)id; *v = 0; return 0; }
int sceCommonDialogSetConfigParam(const SceCommonDialogConfigParam *c) { (void)c; return 0; }
int sceSysmoduleLoadModule(int m) { (void)m; return 0; }
int sceNetInit(SceNetInitParam *p) { (void)p; return 0; }
int sceNetCtlInit(void) { return 0; }
int sceNetAdhocInit(void) { return 0; }
int sceNetAdhocTerm(void) { return 0; }
int sceNetAdhocctlInit(const struct SceNetAdhocctlAdhocId *i) { (void)i; return 0; }
int sceNetAdhocctlTerm(void) { return 0; }
int sceNetAdhocctlGetEtherAddr(struct SceNetEtherAddr *a) { (void)a; return 0; }
int sceNetAdhocctlGetPeerList(int *l, void *b) { (void)l; (void)b; return 0; }
int sceNetAdhocPtpListen(const SceNetEtherAddr *a, SceUShort16 p, unsigned int b, unsigned int r, int c, int bl, int f) { (void)a;(void)p;(void)b;(void)r;(void)c;(void)bl;(void)f; return 0; }
int sceNetAdhocPtpAccept(int i, SceNetEtherAddr *a, SceUShort16 *p, unsigned int t, int f) { (void)i;(void)a;(void)p;(void)t;(void)f; return 0; }
int sceNetAdhocPtpOpen(const SceNetEtherAddr *s, SceUShort16 sp, const SceNetEtherAddr *d, SceUShort16 dp, unsigned int b, unsigned int r, int c, int f) { (void)s;(void)sp;(void)d;(void)dp;(void)b;(void)r;(void)c;(void)f; return 0; }
int sceNetAdhocPtpConnect(int i, unsigned int t, int f) { (void)i;(void)t;(void)f; return 0; }
SceInt32 sceNetCheckDialogInit(SceNetCheckDialogParam *p) { (void)p; return 0; }
SceCommonDialogStatus sceNetCheckDialogGetStatus(void) { return SCE_COMMON_DIALOG_STATUS_FINISHED; }
SceInt32 sceNetCheckDialogGetResult(SceNetCheckDialogResult *r) { (void)r; return 0; }
SceInt32 sceNetCheckDialogTerm(void) { return 0; }
void *sceClibMemset(void *d, int c, unsigned long n) { return memset(d, c, n); }
#include <time.h>
int sceKernelDelayThread(unsigned us) { usleep(us > 2000 ? 2000 : us); return 0; }   /* real, but capped: ptp_close asks for 300 ms */
uint64_t sceKernelGetProcessTimeWide(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u; }

__attribute__((constructor)) static void pick_mode(void)
{
    const char *m = getenv("SXA_MODE");
    if (m) sxa_set_poll_mode(atoi(m));
}

static sx_transport *fake_ptp_new(int fd)
{
    ptp_ctx *c = calloc(1, sizeof *c);
    sx_transport *t = calloc(1, sizeof *t);
    int sid = g_nfd++;
    g_fakefd[sid] = fd;
    c->sid = sid; c->lid = -1; c->cancel = NULL;
    t->send = ptp_send; t->recv = ptp_recv; t->close = ptp_close; t->ctx = c; t->poll = ptp_poll; t->flush = ptp_flush_hook;
    return t;
}

#define NEW_TRANSPORT(fd) fake_ptp_new(fd)
#include "../test_session.c"
