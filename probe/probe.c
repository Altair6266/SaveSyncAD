// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * SaveXfer hardware probe.
 *
 * Purpose: find out, on two real Vitas, what the Ad-Hoc stack really does
 * before the transfer app is built on top of it:
 *   - does the system Ad-Hoc dialog (create / join) work from homebrew;
 *   - does adhocctl need to be initialised before or after the dialog;
 *   - does PTP (reliable stream) open / listen / accept / connect;
 *   - how large a single PtpSend can be, and what throughput we get.
 *
 * Everything is logged on screen and to ux0:data/savexfer_probe/probe.log.
 * Only calls declared in the VitaSDK headers are used.
 *
 * Usage (both consoles run this app):
 *   Console A: Cross  -> dialog "create"      Console B: Circle -> dialog "join"
 *   (Square = PSP_ADHOC_CONN dialog; hold L = init adhocctl AFTER the dialog)
 *   After the dialog, the console with the lower MAC listens, the other opens.
 */
#include <psp2/apputil.h>
#include <psp2/common_dialog.h>
#include <psp2/ctrl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/netcheck_dialog.h>
#include <psp2/pspnet_adhoc.h>
#include <psp2/pspnet_adhocctl.h>
#include <psp2/system_param.h>
#include <psp2/sysmodule.h>
#include <vita2d.h>

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LOG_PATH   "ux0:data/savexfer_probe/probe.log"
#define LOG_LINES  27
#define LOG_WIDTH  120

/* Same as the app title id (see CMakeLists): VitaShell/vitaQuake/VitAdhoc pass
 * their 9-char title id both to adhocctl and to the dialog. */
#define ADHOC_ID       "SXPR00001"
#define PTP_PORT       0x1A2B
#define PTP_BUF        (64 * 1024)
#define REXMT_US       200000u
#define REXMT_CNT      10
#define IO_TIMEOUT_US  15000000u
#define PHASE_BYTES    (128 * 1024)

static const int k_sizes[] = { 512, 1444, 4096, 16384, 65536 };
#define N_SIZES ((int)(sizeof k_sizes / sizeof k_sizes[0]))

/* ------------------------------------------------------------ logging */

static char g_lines[LOG_LINES][LOG_WIDTH];
static unsigned g_nlines;
static FILE *g_logfile;
static SceUID g_logmtx;

static void plog(const char *fmt, ...)
{
    char buf[LOG_WIDTH];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    sceKernelLockMutex(g_logmtx, 1, NULL);
    snprintf(g_lines[g_nlines % LOG_LINES], LOG_WIDTH, "%s", buf);
    g_nlines++;
    if (g_logfile) { fprintf(g_logfile, "%s\n", buf); fflush(g_logfile); }
    sceKernelUnlockMutex(g_logmtx, 1);
}

/* ------------------------------------------------------------ helpers */

static uint8_t pat(uint64_t i) { return (uint8_t)(i * 131u + (i >> 8)); }

static void fmt_mac(const SceNetEtherAddr *a, char out[18])
{
    const unsigned char *b = (const unsigned char *)a;
    snprintf(out, 18, "%02x:%02x:%02x:%02x:%02x:%02x", b[0], b[1], b[2], b[3], b[4], b[5]);
}

static uint32_t now_ms(void) { return (uint32_t)(sceKernelGetProcessTimeWide() / 1000); }

/* ------------------------------------------------------------ network */

static char g_net_memory[1024 * 1024];
static int g_adhocctl_up;

static void adhocctl_init(void)
{
    SceNetAdhocctlAdhocId id;
    memset(&id, 0, sizeof id);
    id.type = SCE_NET_ADHOCCTL_ADHOCTYPE_RESERVED;
    memcpy(id.data, ADHOC_ID, SCE_NET_ADHOCCTL_ADHOCID_LEN);
    plog("calling sceNetAdhocctlInit");
    int rc = sceNetAdhocctlInit(&id);
    plog("sceNetAdhocctlInit -> 0x%08x", (unsigned)rc);
    if (rc >= 0 || (unsigned)rc == SCE_ERROR_NET_ADHOCCTL_ALREADY_INITIALIZED) g_adhocctl_up = 1;
}

/* A system dialog needs the application's language and enter-button config
 * once at start-up (VitaShell does exactly this). Without it the dialog ends
 * with an error. */
static void dialog_config_init(void)
{
    SceAppUtilInitParam ip;
    SceAppUtilBootParam bp;
    memset(&ip, 0, sizeof ip);
    memset(&bp, 0, sizeof bp);
    int rc = sceAppUtilInit(&ip, &bp);
    plog("sceAppUtilInit -> 0x%08x", (unsigned)rc);

    SceCommonDialogConfigParam cfg;
    sceCommonDialogConfigParamInit(&cfg);
    int v = 0;
    rc = sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_LANG, &v);
    plog("system LANG -> 0x%08x value=%d", (unsigned)rc, v);
    if (rc >= 0) cfg.language = (SceSystemParamLang)v;
    v = 0;
    rc = sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_ENTER_BUTTON, &v);
    plog("system ENTER_BUTTON -> 0x%08x value=%d", (unsigned)rc, v);
    if (rc >= 0) cfg.enterButtonAssign = (SceSystemParamEnterButtonAssign)v;
    rc = sceCommonDialogSetConfigParam(&cfg);
    plog("sceCommonDialogSetConfigParam -> 0x%08x", (unsigned)rc);
}

static void net_init(int skip_adhoc_init)
{
    plog("calling sysmodule NET");
    int rc = sceSysmoduleLoadModule(SCE_SYSMODULE_NET);
    plog("sysmodule NET -> 0x%08x", (unsigned)rc);
    plog("calling sysmodule PSPNET_ADHOC");
    rc = sceSysmoduleLoadModule(SCE_SYSMODULE_PSPNET_ADHOC);
    plog("sysmodule PSPNET_ADHOC -> 0x%08x", (unsigned)rc);
    SceNetInitParam p;
    p.memory = g_net_memory;
    p.size = sizeof g_net_memory;
    p.flags = 0;
    plog("calling sceNetInit");
    rc = sceNetInit(&p);
    plog("sceNetInit -> 0x%08x", (unsigned)rc);
    plog("calling sceNetCtlInit");
    rc = sceNetCtlInit();
    plog("sceNetCtlInit -> 0x%08x", (unsigned)rc);
    if (skip_adhoc_init) {
        plog("R held: SKIPPING sceNetAdhocInit");
        return;
    }
    plog("calling sceNetAdhocInit");
    rc = sceNetAdhocInit();
    plog("sceNetAdhocInit -> 0x%08x", (unsigned)rc);
}

static int dialog_start(int mode, int use_group, unsigned timeout_us)
{
    static SceNetCheckDialogParam p;
    static SceNetAdhocctlGroupName gn;
    sceNetCheckDialogParamInit(&p);
    p.mode = mode;
    memset(&gn, 0, sizeof gn); /* all zero = unnamed cell, what the references pass */
    if (use_group) memcpy(gn.data, "SXFER001", SCE_NET_ADHOCCTL_GROUPNAME_LEN);
    p.groupName = &gn;         /* never NULL */
    memcpy(p.npCommunicationId.data, ADHOC_ID, 9);
    p.npCommunicationId.term = '\0';
    p.npCommunicationId.num = 0;
    p.timeoutUs = timeout_us;
    int rc = sceNetCheckDialogInit(&p);
    plog("NetCheckDialogInit(mode=%d group=%d timeout=%us) -> 0x%08x", mode, use_group, timeout_us / 1000000u, (unsigned)rc);
    return rc;
}

/* Returns 1 when the dialog finished OK. Call after status == FINISHED. */
static int dialog_finish(void)
{
    SceNetCheckDialogResult r;
    memset(&r, 0, sizeof r);
    int rc = sceNetCheckDialogGetResult(&r);
    plog("NetCheckDialogGetResult -> 0x%08x result=0x%08x", (unsigned)rc, (unsigned)r.result);
    sceNetCheckDialogTerm();
    return rc >= 0 && r.result == SCE_COMMON_DIALOG_RESULT_OK;
}

static int find_peer(const SceNetEtherAddr *own, SceNetEtherAddr *peer)
{
    for (int t = 0; t < 120; t++) {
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
                            free(buf);
                            return 1;
                        }
                    }
                }
                free(buf);
            }
        }
        if (t % 10 == 0) plog("waiting for peer... (%ds) list rc=0x%08x len=%d", t, (unsigned)rc, buflen);
        sceKernelDelayThread(1000000);
    }
    return 0;
}

static void phases_send(int sid)
{
    uint8_t *buf = malloc(65536);
    if (!buf) { plog("out of memory"); return; }
    uint64_t off = 0;
    for (int s = 0; s < N_SIZES; s++) {
        int size = k_sizes[s];
        uint32_t t0 = now_ms();
        int sent = 0;
        while (sent < PHASE_BYTES) {
            int n = PHASE_BYTES - sent < size ? PHASE_BYTES - sent : size;
            for (int i = 0; i < n; i++) buf[i] = pat(off + (uint64_t)i);
            int len = n;
            int rc = sceNetAdhocPtpSend(sid, buf, &len, IO_TIMEOUT_US, 0);
            if (rc < 0) {
                plog("SEND chunk=%d at %d: rc=0x%08x len=%d -> stop", size, sent, (unsigned)rc, len);
                free(buf);
                return;
            }
            if (len != n) plog("SEND chunk=%d: short len=%d (asked %d)", size, len, n);
            if (len <= 0 || len > n) { plog("SEND: bad len, stop"); free(buf); return; }
            sent += len; off += (uint64_t)len;
        }
        uint32_t ms = now_ms() - t0;
        plog("SEND chunk=%-5d %d KiB in %u ms = %u KiB/s", size, PHASE_BYTES / 1024,
             (unsigned)ms, ms ? (unsigned)((uint64_t)PHASE_BYTES * 1000 / 1024 / ms) : 0u);
    }
    free(buf);
}

static void phases_recv(int sid)
{
    uint8_t *buf = malloc(65536);
    if (!buf) { plog("out of memory"); return; }
    uint64_t off = 0;
    for (int s = 0; s < N_SIZES; s++) {
        uint32_t t0 = now_ms();
        int got = 0, reads = 0, bad = 0, zero = 0;
        while (got < PHASE_BYTES) {
            int len = PHASE_BYTES - got < 65536 ? PHASE_BYTES - got : 65536;
            int rc = sceNetAdhocPtpRecv(sid, buf, &len, IO_TIMEOUT_US, 0);
            if (rc < 0) {
                plog("RECV phase %d at %d: rc=0x%08x -> stop", s, got, (unsigned)rc);
                free(buf);
                return;
            }
            if (len <= 0) { if (++zero > 3) { plog("RECV: zero reads, stop"); free(buf); return; } continue; }
            for (int i = 0; i < len; i++) if (buf[i] != pat(off + (uint64_t)i)) bad++;
            got += len; off += (uint64_t)len; reads++;
        }
        uint32_t ms = now_ms() - t0;
        plog("RECV phase %d (sender chunk=%d): %u ms = %u KiB/s, reads=%d, bad bytes=%d", s,
             k_sizes[s], (unsigned)ms, ms ? (unsigned)((uint64_t)PHASE_BYTES * 1000 / 1024 / ms) : 0u,
             reads, bad);
    }
    free(buf);
}

static void run_test(void)
{
    SceNetEtherAddr own, peer;
    memset(&own, 0, sizeof own);
    memset(&peer, 0, sizeof peer);
    int rc = sceNetAdhocctlGetEtherAddr(&own);
    char m1[18], m2[18];
    fmt_mac(&own, m1);
    plog("own MAC %s (rc=0x%08x)", m1, (unsigned)rc);

    if (!find_peer(&own, &peer)) { plog("no peer found: abort"); return; }
    fmt_mac(&peer, m2);
    int listener = memcmp(&own, &peer, sizeof own) < 0;
    plog("peer MAC %s -> I %s", m2, listener ? "LISTEN (receive)" : "OPEN (send)");

    int sid = -1, lid = -1;
    if (listener) {
        lid = sceNetAdhocPtpListen(&own, PTP_PORT, PTP_BUF, REXMT_US, REXMT_CNT, 1, 0);
        plog("PtpListen -> 0x%08x", (unsigned)lid);
        if (lid < 0) return;
        SceNetEtherAddr from;
        SceUShort16 fport = 0;
        sid = sceNetAdhocPtpAccept(lid, &from, &fport, 30000000u, 0);
        plog("PtpAccept -> 0x%08x (port %u)", (unsigned)sid, (unsigned)fport);
    } else {
        sceKernelDelayThread(2000000); /* let the listener come up first */
        for (int a = 0; a < 5 && sid < 0; a++) {
            int id = sceNetAdhocPtpOpen(&own, PTP_PORT + 1, &peer, PTP_PORT, PTP_BUF,
                                        REXMT_US, REXMT_CNT, 0);
            plog("PtpOpen #%d -> 0x%08x", a, (unsigned)id);
            if (id < 0) { sceKernelDelayThread(2000000); continue; }
            rc = sceNetAdhocPtpConnect(id, IO_TIMEOUT_US, 0);
            plog("PtpConnect -> 0x%08x", (unsigned)rc);
            if (rc >= 0) sid = id;
            else { sceNetAdhocPtpClose(id, 0); sceKernelDelayThread(2000000); }
        }
    }
    if (sid < 0) { plog("no PTP connection: abort"); if (lid >= 0) sceNetAdhocPtpClose(lid, 0); return; }

    plog("PTP established. Transfer test: %d KiB per chunk size", PHASE_BYTES / 1024);
    if (listener) phases_recv(sid);
    else {
        phases_send(sid);
        rc = sceNetAdhocPtpFlush(sid, IO_TIMEOUT_US, 0);
        plog("PtpFlush -> 0x%08x", (unsigned)rc);
    }
    sceKernelDelayThread(1000000);
    sceNetAdhocPtpClose(sid, 0);
    if (lid >= 0) sceNetAdhocPtpClose(lid, 0);
    plog("TEST COMPLETE. Send probe.log to the developer.");
}

/* ------------------------------------------------------------ thread / UI */

static volatile int g_test_done;

static int net_thread(SceSize args, void *argp)
{
    (void)args; (void)argp;
    run_test();
    g_test_done = 1;
    return sceKernelExitDeleteThread(0);
}

enum { S_MENU, S_DIALOG, S_RUN };

static void draw(vita2d_pgf *font, const char *header)
{
    vita2d_pgf_draw_text(font, 10, 24, RGBA8(255, 255, 0, 255), 1.0f, header);
    unsigned total = g_nlines;
    unsigned first = total > LOG_LINES ? total - LOG_LINES : 0;
    int y = 52;
    sceKernelLockMutex(g_logmtx, 1, NULL);
    for (unsigned i = first; i < total; i++, y += 18)
        vita2d_pgf_draw_text(font, 10, y, RGBA8(255, 255, 255, 255), 0.7f, g_lines[i % LOG_LINES]);
    sceKernelUnlockMutex(g_logmtx, 1);
}

int main(void)
{
    sceIoMkdir("ux0:data/savexfer_probe", 0777);
    g_logfile = fopen(LOG_PATH, "a");
    g_logmtx = sceKernelCreateMutex("log", 0, 0, NULL);

    vita2d_init();
    vita2d_set_clear_color(RGBA8(0, 0, 0, 255));
    vita2d_pgf *font = vita2d_load_default_pgf();

    plog("=== SaveXfer probe start (build 5) ===");
    SceCtrlData pad0;
    memset(&pad0, 0, sizeof pad0);
    sceCtrlPeekBufferPositive(0, &pad0, 1);
    dialog_config_init();
    net_init((pad0.buttons & SCE_CTRL_RTRIGGER) != 0);
    plog("Up: adhocctl before/after/never  Down: timeout 0/60s  Left/Right: group  Cross=create Circle=join Square=conn Start=exit");

    int state = S_MENU;
    int ctl_mode = 0;      /* 0: adhocctl before dialog, 1: after, 2: never */
    int use_group = 0;     /* 1: put a group name in the dialog (default: unnamed) */
    unsigned timeout_s = 0;/* dialog timeout, 0 = unset */
    static const char *ctl_names[] = { "before", "after", "never" };
    SceCtrlData pad, prev;
    memset(&prev, 0, sizeof prev);

    for (;;) {
        sceCtrlPeekBufferPositive(0, &pad, 1);
        unsigned pressed = pad.buttons & ~prev.buttons;
        prev = pad;
        if (pressed & SCE_CTRL_START) break;

        char header[160];
        snprintf(header, sizeof header, "adhocctl:%s group:%d timeout:%us | Up/Down/Left/Right change | X create O join []conn",
                 ctl_names[ctl_mode], use_group, timeout_s);
        if (state == S_MENU) {
            if (pressed & SCE_CTRL_UP)    ctl_mode = (ctl_mode + 1) % 3;
            if (pressed & SCE_CTRL_DOWN)  timeout_s = timeout_s ? 0 : 60;
            if (pressed & (SCE_CTRL_LEFT | SCE_CTRL_RIGHT)) use_group = !use_group;
            int mode = 0;
            if (pressed & SCE_CTRL_CROSS)  mode = SCE_NETCHECK_DIALOG_MODE_PSP_ADHOC_CREATE;
            if (pressed & SCE_CTRL_CIRCLE) mode = SCE_NETCHECK_DIALOG_MODE_PSP_ADHOC_JOIN;
            if (pressed & SCE_CTRL_SQUARE) mode = SCE_NETCHECK_DIALOG_MODE_PSP_ADHOC_CONN;
            if (mode) {
                unsigned t = timeout_s;
                if (mode == SCE_NETCHECK_DIALOG_MODE_PSP_ADHOC_JOIN && t == 0) t = 60; /* join rejects 0 */
                plog("config: adhocctl=%s group=%d timeout=%us", ctl_names[ctl_mode], use_group, t);
                if (ctl_mode == 0) adhocctl_init();
                if (dialog_start(mode, use_group, t * 1000000u) >= 0) state = S_DIALOG;
            }
        } else if (state == S_DIALOG) {
            snprintf(header, sizeof header, "Ad-Hoc dialog...");
            if (sceNetCheckDialogGetStatus() == SCE_COMMON_DIALOG_STATUS_FINISHED) {
                int ok = dialog_finish();
                if (ctl_mode == 1) adhocctl_init();
                if (ctl_mode == 2) g_adhocctl_up = 1; /* let the test report what fails */
                if (ok && g_adhocctl_up) {
                    SceUID th = sceKernelCreateThread("net", net_thread, 0x40, 0x10000, 0, 0, NULL);
                    if (th >= 0) { sceKernelStartThread(th, 0, NULL); state = S_RUN; }
                    else { plog("thread create failed 0x%08x", (unsigned)th); state = S_MENU; }
                } else {
                    plog("dialog not OK (or adhocctl down): back to menu");
                    state = S_MENU;
                }
            }
        } else {
            snprintf(header, sizeof header, "%s", g_test_done ? "Done. Start: exit" : "Running transfer test...");
        }

        vita2d_start_drawing();
        vita2d_clear_screen();
        draw(font, header);
        vita2d_end_drawing();
        vita2d_common_dialog_update();
        vita2d_swap_buffers();
    }

    sceNetAdhocctlTerm();
    sceNetAdhocTerm();
    if (g_logfile) fclose(g_logfile);
    vita2d_free_pgf(font);
    vita2d_fini();
    sceKernelExitProcess(0);
    return 0;
}
