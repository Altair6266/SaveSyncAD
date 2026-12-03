// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * SaveXfer end-to-end test (build on the hardware-verified probe).
 *
 * Session test. Both consoles: press Cross, pass the system Ad-Hoc dialog.
 * Then, on either console: Cross = push a generated test folder to the peer,
 * Triangle = pull it from the peer, Square = exchange manifests (list of
 * games with content hashes), Circle = disconnect. Incoming offers are
 * accepted automatically and committed to received/ (old copy -> .bak).
 * Nothing outside ux0:data/savexfer_e2e/ is touched.
 */
#include <psp2/ctrl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <vita2d.h>

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/core/transfer.h"
#include "../src/vita/adhoc_ptp.h"

#define BASE     "ux0:data/savexfer_e2e"
#define SRC_DIR  BASE "/testsrc"
#define STAGING  BASE "/incoming"
#define DEST_DIR BASE "/received"
#define LOG_PATH BASE "/e2e.log"
#define ADHOC_ID "SXFR00001"   /* = title id in CMakeLists */

#define LOG_LINES 27
#define LOG_WIDTH 120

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

static uint32_t now_ms(void) { return (uint32_t)(sceKernelGetProcessTimeWide() / 1000); }

/* ------------------------------------------------------------ test data */

static void mkdirs(const char *path)
{
    char tmp[256];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++)
        if (*p == '/') { *p = 0; sceIoMkdir(tmp, 0777); *p = '/'; }
    sceIoMkdir(tmp, 0777);
}

static uint64_t write_pattern(const char *rel, uint32_t size, uint32_t seed)
{
    char path[256];
    snprintf(path, sizeof path, "%s/%s", SRC_DIR, rel);
    char dir[256];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) { *slash = 0; mkdirs(dir); }
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    uint32_t x = seed | 1;
    for (uint32_t i = 0; i < size; i++) {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        fputc((int)(x & 0xFF), f);
    }
    fclose(f);
    return size;
}

static uint64_t make_testdata(void)
{
    sx_remove_tree(SRC_DIR);
    mkdirs(SRC_DIR);
    uint64_t total = 0;
    total += write_pattern("sce_sys/param.sfo", 2048, 11);
    total += write_pattern("sce_sys/icon0.png", 20000, 12);
    total += write_pattern("data/slot0.bin", 1536 * 1024, 13);
    total += write_pattern("data/slot1.bin", 300 * 1024, 14);
    total += write_pattern("empty.dat", 0, 15);
    return total;
}

/* ------------------------------------------------------------ session */

#include "../src/core/session.h"
#include <psp2/io/stat.h>

#define TEST_TITLE "SXTEST001"

static volatile int g_cancel;
static volatile int g_done;
static volatile int g_connected;
static volatile unsigned g_steps;
static unsigned g_last_report;
static SceUID g_qmtx;
static sx_cmd g_q[8];
static int g_qn;
static int g_stage_n;

static void enqueue(int type, const char *title, const char *dir)
{
    sx_cmd c;
    memset(&c, 0, sizeof c);
    c.type = type;
    if (title) snprintf(c.title_id, sizeof c.title_id, "%s", title);
    if (dir) snprintf(c.dir, sizeof c.dir, "%s", dir);
    sceKernelLockMutex(g_qmtx, 1, NULL);
    if (g_qn < 8) g_q[g_qn++] = c;
    sceKernelUnlockMutex(g_qmtx, 1);
}

static int exists(const char *p) { SceIoStat st; return sceIoGetstat(p, &st) >= 0; }

static void ensure_testdata(void)
{
    if (exists(SRC_DIR)) return;
    uint64_t total = make_testdata();
    plog("created test folder %u KiB", (unsigned)(total / 1024));
}

static void on_progress(const sx_progress *p, void *user)
{
    (void)user;
    unsigned step = (unsigned)(p->done / (256 * 1024));
    if (step != g_last_report) {
        g_last_report = step;
        plog("  %u/%u KiB  file %u/%u  %s", (unsigned)(p->done / 1024), (unsigned)(p->total / 1024),
             (unsigned)p->file_index + 1, (unsigned)p->file_count, p->file ? p->file : "");
    }
}

static int cb_on_offer(const sx_offer *o, char *staging, size_t cap, void *u)
{
    (void)u;
    snprintf(staging, cap, BASE "/incoming%d", g_stage_n++);
    sx_remove_tree(staging);
    plog("incoming offer: %s, %u files, %u KiB -> auto-accepted", o->title_id, (unsigned)o->file_count,
         (unsigned)(o->total_bytes / 1024));
    g_last_report = 0;
    return 1;
}

static void cb_on_received(const sx_offer *o, const char *staging, int rc, void *u)
{
    (void)u;
    plog("receive %s: %d (%s)", o->title_id, rc, sx_strerror(rc));
    if (rc == SX_OK) {
        char dest[128];
        snprintf(dest, sizeof dest, DEST_DIR "/%s", o->title_id);
        mkdirs(DEST_DIR);
        rc = sx_commit_dir(staging, dest);
        plog("commit to received/%s: %d (%s) (old copy -> .bak)", o->title_id, rc, sx_strerror(rc));
    }
}

static int cb_resolve(const char *title, char *dir, size_t cap, void *u)
{
    (void)u;
    if (strcmp(title, TEST_TITLE) != 0) return -1;
    ensure_testdata();
    snprintf(dir, cap, "%s", SRC_DIR);
    plog("peer asked for %s: sending", title);
    return 0;
}

static size_t cb_get_manifest(sx_manifest_entry *out, size_t max, void *u)
{
    (void)u;
    if (max < 1) return 0;
    ensure_testdata();
    memset(&out[0], 0, sizeof out[0]);
    snprintf(out[0].title_id, sizeof out[0].title_id, "%s", TEST_TITLE);
    if (sx_tree_hash(SRC_DIR, NULL, NULL, out[0].hash, &out[0].bytes, &out[0].files) != SX_OK) return 0;
    return 1;
}

static void cb_on_manifest(const sx_manifest_entry *e, size_t n, void *u)
{
    (void)u;
    plog("peer manifest: %u entries", (unsigned)n);
    for (size_t i = 0; i < n; i++)
        plog("  %s files=%u bytes=%u hash=%02x%02x%02x%02x...", e[i].title_id, (unsigned)e[i].files,
             (unsigned)e[i].bytes, e[i].hash[0], e[i].hash[1], e[i].hash[2], e[i].hash[3]);
}

static int cb_next_command(sx_cmd *c, void *u)
{
    (void)u;
    int got = 0;
    sceKernelLockMutex(g_qmtx, 1, NULL);
    if (g_qn > 0) { *c = g_q[0]; memmove(&g_q[0], &g_q[1], (size_t)(g_qn - 1) * sizeof g_q[0]); g_qn--; got = 1; }
    sceKernelUnlockMutex(g_qmtx, 1);
    if (got && c->type == SX_CMD_PUSH) { ensure_testdata(); g_last_report = 0; }
    return got;
}

static void cb_done(const sx_cmd *c, int rc, void *u)
{
    (void)u;
    const char *n = c->type == SX_CMD_PUSH ? "PUSH" : c->type == SX_CMD_PULL ? "PULL"
                  : c->type == SX_CMD_MANIFEST ? "MANIFEST" : "BYE";
    plog("command %s %s -> %d (%s)", n, c->title_id, rc, sx_strerror(rc));
}

static int worker(SceSize args, void *argp)
{
    (void)args; (void)argp;
    sx_transport *t = NULL;
    int listener = 0;
    int rc = sxa_connect(&t, &listener, &g_cancel);
    if (rc != SXA_OK) {
        plog("connect failed: %d", rc);
    } else {
        sx_session_cb cb;
        memset(&cb, 0, sizeof cb);
        cb.on_offer = cb_on_offer; cb.on_received = cb_on_received; cb.resolve_title = cb_resolve;
        cb.get_manifest = cb_get_manifest; cb.on_manifest = cb_on_manifest;
        cb.next_command = cb_next_command; cb.on_command_done = cb_done; cb.on_progress = on_progress;
        sx_session *s = sx_session_new(t, listener, &cb, &g_cancel);   /* primary = listener */
        plog("connected, I am the %s", listener ? "primary (listener)" : "secondary (opener)");
        rc = s ? sx_session_hello(s) : SX_ERR_NOMEM;
        plog("session hello -> %d (%s)", rc, sx_strerror(rc));
        if (rc == SX_OK) {
            g_connected = 1;
            plog("SESSION OPEN. X: push test folder | Triangle: pull it from the peer | Square: manifest | O: disconnect");
            while ((rc = sx_session_step(s, 50)) == 0) g_steps++;
            plog("session ended: %d (%s)", rc, rc == 1 ? "closed" : sx_strerror(rc));
        }
        sx_session_free(s);
        sx_transport_free(t);
    }
    g_connected = 0;
    g_done = 1;
    plog("Start = exit");
    return sceKernelExitDeleteThread(0);
}

/* ------------------------------------------------------------ UI */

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
    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir(BASE, 0777);
    g_logfile = fopen(LOG_PATH, "a");
    g_logmtx = sceKernelCreateMutex("log", 0, 0, NULL);
    g_qmtx = sceKernelCreateMutex("queue", 0, 0, NULL);

    vita2d_init();
    vita2d_set_clear_color(RGBA8(0, 0, 0, 255));
    vita2d_pgf *font = vita2d_load_default_pgf();

    plog("=== SaveXfer e2e start ===");
    int inited = (sxa_init(ADHOC_ID, plog) == SXA_OK);
    plog(inited ? "Ready. Press Cross on BOTH consoles to connect. Start = exit"
                : "INIT FAILED, see lines above. Start = exit");

    int state = S_MENU;
    SceCtrlData pad, prev;
    memset(&prev, 0, sizeof prev);
    for (;;) {
        sceCtrlPeekBufferPositive(0, &pad, 1);
        unsigned pressed = pad.buttons & ~prev.buttons;
        prev = pad;
        if (pressed & SCE_CTRL_START) { g_cancel = 1; break; }

        /* heartbeat: if "steps" stops growing, the worker is stuck in the call named by "where" */
        if (g_connected && !g_done) {
            static uint32_t last_beat;
            uint32_t now = (uint32_t)(sceKernelGetProcessTimeWide() / 1000);
            if (now - last_beat >= 3000) {
                unsigned polls, sends, recvs; int lrc;
                sxa_debug_counters(&polls, &sends, &recvs, &lrc);
                plog("[diag] steps=%u where=%s polls=%u sends=%u recvs=%u lastpoll=0x%08x", g_steps,
                     sxa_debug_where(), polls, sends, recvs, (unsigned)lrc);
                last_beat = now;
            }
        }
        const char *header = "SaveXfer e2e";
        if (state == S_MENU) {
            static char menu_header[96];
            if (pressed & SCE_CTRL_UP) sxa_set_poll_mode(!sxa_get_poll_mode());
            snprintf(menu_header, sizeof menu_header, "Cross: connect | Up: poll mode = %s (same on both!) | Start: exit",
                     sxa_get_poll_mode() ? "ptpstat" : "nonblock");
            header = menu_header;
            if (inited && (pressed & SCE_CTRL_CROSS) && sxa_dialog_begin() == SXA_OK) {
                plog("poll mode: %s", sxa_get_poll_mode() ? "ptpstat" : "nonblock");
                state = S_DIALOG;
            }
        } else if (state == S_DIALOG) {
            header = "Ad-Hoc dialog...";
            int d = sxa_dialog_poll();
            if (d == SXA_DLG_OK) {
                SceUID th = sceKernelCreateThread("xfer", worker, 0x40, 0x10000, 0, 0, NULL);
                if (th >= 0) { sceKernelStartThread(th, 0, NULL); state = S_RUN; }
                else { plog("thread create failed 0x%08x", (unsigned)th); state = S_MENU; }
            } else if (d == SXA_DLG_FAILED) {
                plog("dialog failed or cancelled");
                state = S_MENU;
            }
        } else {
            if (g_done) header = "Session ended. Start: exit";
            else if (!g_connected) header = "Connecting... (Start: cancel/exit)";
            else {
                header = "X push | Triangle pull | Square manifest | O disconnect | Start exit";
                if (pressed & SCE_CTRL_CROSS) enqueue(SX_CMD_PUSH, TEST_TITLE, SRC_DIR);
                if (pressed & SCE_CTRL_TRIANGLE) enqueue(SX_CMD_PULL, TEST_TITLE, NULL);
                if (pressed & SCE_CTRL_SQUARE) enqueue(SX_CMD_MANIFEST, NULL, NULL);
                if (pressed & SCE_CTRL_CIRCLE) enqueue(SX_CMD_BYE, NULL, NULL);
            }
        }

        vita2d_start_drawing();
        vita2d_clear_screen();
        draw(font, header);
        vita2d_end_drawing();
        vita2d_common_dialog_update();
        vita2d_swap_buffers();
    }

    sxa_shutdown();
    if (g_logfile) fclose(g_logfile);
    vita2d_free_pgf(font);
    vita2d_fini();
    sceKernelExitProcess(0);
    return 0;
}
