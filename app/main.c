// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Save SyncAD, stage UI-3: browse saves, dated backups inside the panel, auto-sync marks.
 * Ad-Hoc transfers and Dropbox backups; marked games sync through Dropbox at connection time.
 *
 *   D-pad  move      L / R  tab      Square  mark for auto-sync      Select  menu      Start  exit
 *   Cross  go to the backup list of the game
 *   In the backup list:  Up / Down choose   Cross create / restore   Triangle delete   Circle back
 *
 * Settings: ux0:data/SaveSyncAD/config.ini   Backups: ux0:data/SaveSyncAD/backups/<ID>/
 * Log: ux0:data/SaveSyncAD/app.log
 */
#include <psp2/ctrl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/registrymgr.h>
#include <psp2/rtc.h>
#include <vita2d.h>
#include "button_hints.h"

#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/core/backup.h"
#include "../src/core/kvstore.h"
#include "../src/core/library.h"
#include "../src/core/transfer.h"
#include "net.h"
#include "../src/core/cloudrows.h"
#include "../src/core/dropbox.h"
#include "../src/core/autosync.h"
#include "../src/core/hbcatalog.h"
#include "../src/vita/netstack.h"
#include "../src/vita/vcurl.h"

#define BASE "ux0:data/SaveSyncAD"
#define CONFIG_PATH BASE "/config.ini"
#define LOG_PATH BASE "/app.log"
#define BACKUP_ROOT BASE "/backups"

static const char *const SAVE_ROOTS[] = { "ux0:user/00/savedata", "grw0:savedata" };
/* The system's own copy of the app info first: the files inside installed games can be protected and unreadable. */
static const sx_info_dir INFO_DIRS[] = {
    { "ur0:appmeta/%s", 0 }, { "ux0:appmeta/%s", 0 },
    { "ux0:app/%s", 1 }, { "gro0:app/%s", 1 }, { "uma0:app/%s", 1 }, { "imc0:app/%s", 1 }, { "xmc0:app/%s", 1 },
};
#define N_INFO ((int)(sizeof INFO_DIRS / sizeof INFO_DIRS[0]))
static const char *const APP_FOLDERS[] = { "ux0:app", "gro0:app", "uma0:app", "imc0:app", "xmc0:app" };
#define PSP_ROOT "ux0:pspemu/PSP/SAVEDATA"
#define RETROARCH_ROOT "ux0:data/retroarch"
#define DATA_ROOT "ux0:data"
#define BIG_FOLDER_BYTES (200ull * 1024 * 1024)
#define STATS_FILE_LIMIT 3000
#define MIN_SCAN_MS 900
#define DBX_INI BASE "/dropbox.ini"                 /* made by tools/dropbox_setup.html */
#define CA_EXTERNAL BASE "/cacert.pem"              /* optional: a newer certificate list put here by the user wins */
#define CA_BUNDLED "app0:cacert_small.pem"          /* the root certificates inside the VPK */

/* OpenSSL (inside libcurl) needs far more heap than the default: with the default, loading the certificates ran
 * out of memory (malloc failure) on the test console. */
int _newlib_heap_size_user = 48 * 1024 * 1024;
#define ADHOC_ID "SSAD00001"        /* the app's title id: both consoles must use the same */

/* ---- layout (960 x 544) ---- */
#define TOP_H 44
#define FOOT_H 36
#define COLS 5
#define ROWS 3
#define TILE 112
#define GAP 10
#define STEP (TILE + GAP)
#define GRID_X 16
#define GRID_Y (TOP_H + 14)
#define PANEL_X 642
#define PANEL_W (960 - PANEL_X)

#define C_BG    ((unsigned)RGBA8(18, 22, 27, 255))
#define C_PANEL ((unsigned)RGBA8(27, 33, 39, 255))
#define C_PANEL2 ((unsigned)RGBA8(35, 43, 51, 255))
#define C_LINE  ((unsigned)RGBA8(45, 54, 64, 255))
#define C_TXT   ((unsigned)RGBA8(232, 237, 242, 255))
#define C_MUT   ((unsigned)RGBA8(138, 151, 164, 255))
#define C_ACC   ((unsigned)RGBA8(43, 140, 255, 255))
#define C_OK    ((unsigned)RGBA8(61, 220, 132, 255))
#define C_WARN  ((unsigned)RGBA8(255, 176, 32, 255))
#define C_WHITE ((unsigned)RGBA8(255, 255, 255, 255))
#define PI_F 3.14159265f

/* ---- state ---- */
typedef struct {
    const char *label;
    const char *empty_hint;
    sx_game *g;
    size_t n;
    int rc;
    uint64_t *bytes;
    uint32_t *files;
    signed char *stat;               /* 0 not computed, 1 ok, 2 ok but only a lower bound (huge folder), -1 failed */
    vita2d_texture **tex;
    unsigned char *icon_state;       /* 0 not resolved yet, 1 resolved */
    uint32_t *shown_at;              /* when the tile first appeared (fade-in) */
    size_t sel;
    int top_row;
    float scroll;                    /* animated, in pixels */
} tab_t;

enum { TAB_VITA, TAB_HOMEBREW, TAB_PSP, TAB_RETRO, N_TABS };
static tab_t g_tabs[N_TABS] = {
    { "Vita", "No Vita games with saves found. Is the unsafe-homebrew option ON?", NULL, 0, 0, NULL, NULL, NULL, NULL, NULL, NULL, 0, 0, 0 },
    { "Homebrew", "No homebrew games found. Open Hidden apps from the menu.", NULL, 0, 0, NULL, NULL, NULL, NULL, NULL, NULL, 0, 0, 0 },
    { "PSP", "No PSP saves found (Adrenaline not installed, or no saves yet).", NULL, 0, 0, NULL, NULL, NULL, NULL, NULL, NULL, 0, 0, 0 },
    { "RetroArch", "No RetroArch saves found (ux0:data/retroarch).", NULL, 0, 0, NULL, NULL, NULL, NULL, NULL, NULL, 0, 0, 0 },
};
static int g_cur;

enum { M_BROWSE, M_CONFIRM, M_MENU, M_HIDDEN, M_BUSY, M_DIALOG, M_INCOMING, M_AUTOSYNC };
static int g_mode = M_BROWSE;
static int g_focus;                  /* 0 = the grid, 1 = the backup list in the panel */

static sx_backup *g_bk;              /* the local archives of the selected game */
static size_t g_nbk, g_bsel;
static sx_row *g_rows;               /* local + cloud archives of the selected game, newest first */
static size_t g_nrows;
static char g_conf_file[48];         /* the archive a confirmation dialog is about */

enum { A_RESTORE, A_DELETE, A_BACKUP_BIG, A_HIDE, A_DELETE_CLOUD, A_DL_RESTORE };
static int g_action, g_return_mode;
static char g_conf1[110], g_conf2[110];

static sx_hb_candidate *g_hid;       /* the "hidden apps" screen */
static size_t g_nhid, g_hsel;

static int g_menu_sel, g_menu_n;
static int g_menu_items[8];
enum { MI_RESCAN, MI_HIDE, MI_HIDDEN, MI_CLOSE, MI_CONNECT, MI_DISCONNECT, MI_DROPBOX };

static FILE *g_log;
static vita2d_pgf *g_font;
static sx_kv *g_kv;
static uint64_t g_my_account;
static char g_device[40] = "Vita";
static char g_toast[110];
static uint32_t g_toast_from, g_toast_until;

static int g_net_inited;
static int g_upload_after_backup;    /* "+ New backup" + Triangle: make the archive, then upload it to Dropbox */
static int g_send_after_backup;      /* "+ New backup" + Square: make the archive, then send it */
static int g_prev_mode;
static char g_in_id[SX_TITLE_LEN];   /* the incoming offer being shown */
static uint64_t g_in_bytes;
static uint32_t g_in_files;

/* animation state */
static float g_hx, g_hy;             /* the selection frame, eased */
static int g_hl_init;
static float g_ux, g_uw;             /* the tab underline, eased */
static int g_ul_init;

static const sx_game *find_game(const char *id);
static int is_marked(const sx_game *g);
static size_t count_marked(void);

static uint32_t now_ms(void) { return (uint32_t)(sceKernelGetProcessTimeWide() / 1000); }

static void logf_(const char *fmt, ...)
{
    if (!g_log) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);
}

static void toast(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_toast, sizeof g_toast, fmt, ap);
    va_end(ap);
    g_toast_from = now_ms();
    g_toast_until = g_toast_from + 3200;
}

static void now_dt(sx_datetime *t)
{
    SceDateTime d;
    sceRtcGetCurrentClockLocalTime(&d);
    t->year = d.year; t->month = d.month; t->day = d.day; t->hour = d.hour; t->min = d.minute; t->sec = d.second;
}

static float approach(float cur, float target, float k)
{
    float d = target - cur;
    if (d > -0.4f && d < 0.4f) return target;
    return cur + d * k;
}

/* ---- Dropbox: the connection and every operation run on ONE background thread at a time ---- */

static db_client *g_db;
static int g_dbx_vc_ready;
static volatile int g_dbx_busy, g_dbx_done, g_dbx_cancel;
static int g_dbx_started, g_dbx_manual;
static SceUID g_dbx_thread = -1, g_dbx_mtx = -1;
static int g_auto_pending;
static unsigned g_auto_counts[6];
static const sx_game **g_auto_games;
static size_t g_auto_n;
static db_state g_dbx_state = DB_NOT_SET_UP;          /* what the UI shows */
static char g_dbx_account[100], g_dbx_err[160];
static db_state g_dbx_new_state;                      /* written by the worker, copied by the UI when g_dbx_done is set */
static char g_dbx_new_account[100], g_dbx_new_err[160];

enum { OP_CONNECT, OP_LIST, OP_UPLOAD, OP_DOWNLOAD, OP_DELETE, OP_SYNC };
static struct { int op; char id[SX_TITLE_LEN]; char file[48]; int restore; } g_dreq;
static struct { int op, rc; char id[SX_TITLE_LEN]; char file[48]; int restore; db_entry *list; size_t nlist; char path[SX_PATH_MAX * 2]; char err[160]; } g_dres;
static net_xfer_t g_dxf;                              /* progress of an upload / download (dir 3 / 4) for the overlay */

static db_entry *g_cloud;                             /* the Dropbox folder listing of g_cloud_id */
static size_t g_ncloud;
static char g_cloud_id[SX_TITLE_LEN];
static int g_cloud_state;                             /* 0 none, 2 loaded, 3 failed */

static int dbx_tx(const vc_req *rq, vc_resp *out, void *u) { (void)u; return vc_perform(rq, out); }
static void dbx_publish_state(void);
static int dbx_cancelled(void *u) { (void)u; return __atomic_load_n(&g_dbx_cancel, __ATOMIC_RELAXED); }
static int dbx_progress(uint64_t done, uint64_t total, void *u) {
    (void)u;
    sceKernelLockMutex(g_dbx_mtx, 1, NULL);
    g_dxf.done = done; g_dxf.total = total;
    sceKernelUnlockMutex(g_dbx_mtx, 1);
    return __atomic_load_n(&g_dbx_cancel, __ATOMIC_RELAXED);
}

static void dbx_do_sync(void)
{
    memset(g_auto_counts, 0, sizeof g_auto_counts);
    sx_kv *state = sx_kv_new();
    if (!state || sx_kv_load(state, BASE "/sync.ini")) {
        g_auto_counts[SX_AUTO_FAILED] = (unsigned)g_auto_n;
        sx_kv_free(state); return;
    }
    sx_auto_ctx c = {0};
    c.db = g_db; c.state = state; c.state_path = BASE "/sync.ini";
    c.backup_root = BACKUP_ROOT; c.device = g_device;
    c.progress = dbx_progress; c.cancel_check = dbx_cancelled;
    for (size_t i = 0; i < g_auto_n; i++) {
        sceKernelLockMutex(g_dbx_mtx, 1, NULL);
        g_dxf.done = g_dxf.total = 0;
        snprintf(g_dxf.name, sizeof g_dxf.name, "%s", g_auto_games[i]->name);
        sceKernelUnlockMutex(g_dbx_mtx, 1);
        now_dt(&c.now);
        sx_auto_result result = sx_autosync_game(&c, g_auto_games[i]);
        g_auto_counts[result]++;
        static const char *const names[] = {"synced", "pushed", "pulled", "conflict", "cancelled", "failed"};
        logf_("autosync: %s result=%s %s", g_auto_games[i]->title_id, names[result], c.error);
        if (result == SX_AUTO_CANCELLED || dbx_cancelled(NULL) || db_get_state(g_db) != DB_CONNECTED) break;
    }
    sx_kv_free(state);
    dbx_publish_state();
}

static void dbx_publish_state(void)
{
    g_dbx_new_state = g_db ? db_get_state(g_db) : DB_ERROR;
    snprintf(g_dbx_new_account, sizeof g_dbx_new_account, "%s", g_db ? db_account(g_db) : "");
    snprintf(g_dbx_new_err, sizeof g_dbx_new_err, "%s", g_db ? db_error_text(g_db) : "");
}

static void dbx_do_connect(void)
{
    db_state st = DB_NOT_SET_UP;
    g_dbx_new_account[0] = 0;
    g_dbx_new_err[0] = 0;
    if (!g_db) g_db = db_new(dbx_tx, NULL);
    if (!g_db) { st = DB_ERROR; snprintf(g_dbx_new_err, sizeof g_dbx_new_err, "out of memory"); }
    else if (db_load_config(g_db, DBX_INI) != 0) { st = DB_NOT_SET_UP; snprintf(g_dbx_new_err, sizeof g_dbx_new_err, "%s", db_error_text(g_db)); }
    else if (net_state() != NET_OFF) { st = DB_OFFLINE; snprintf(g_dbx_new_err, sizeof g_dbx_new_err, "Dropbox waits while Ad-Hoc is on"); }
    else {
        sx_netstack_init(logf_);
        int wifi = sx_wifi_state();
        logf_("dropbox: Wi-Fi state %d", wifi);
        if (wifi != 3) { st = DB_OFFLINE; snprintf(g_dbx_new_err, sizeof g_dbx_new_err, "The console is not connected to a router"); }
        else {
            if (!g_dbx_vc_ready) {
                FILE *f = fopen(CA_EXTERNAL, "rb");
                const char *ca = f ? CA_EXTERNAL : CA_BUNDLED;
                if (f) fclose(f);
                if (vc_init(ca, logf_) == 0) g_dbx_vc_ready = 1;
                logf_("dropbox: certificates from %s, HTTPS %s", ca, g_dbx_vc_ready ? "ready" : "NOT ready");
            }
            if (!g_dbx_vc_ready) { st = DB_ERROR; snprintf(g_dbx_new_err, sizeof g_dbx_new_err, "HTTPS could not start"); }
            else {
                uint32_t t0 = now_ms();
                int rc = db_connect(g_db);
                logf_("dropbox: connect rc=%d state=%s in %u ms", rc, db_state_text(db_get_state(g_db)), (unsigned)(now_ms() - t0));
                dbx_publish_state();
                return;
            }
        }
    }
    g_dbx_new_state = st;
}

static void dbx_do_op(void)
{
    memset(&g_dres, 0, sizeof g_dres);
    g_dres.op = g_dreq.op; g_dres.restore = g_dreq.restore; g_dres.rc = DB_ERR_STATE;
    snprintf(g_dres.id, sizeof g_dres.id, "%s", g_dreq.id);
    snprintf(g_dres.file, sizeof g_dres.file, "%s", g_dreq.file);
    if (!g_db || db_get_state(g_db) != DB_CONNECTED) { snprintf(g_dres.err, sizeof g_dres.err, "Dropbox is not connected"); dbx_publish_state(); return; }
    char dpath[160], folder[48], local[SX_PATH_MAX * 2];
    snprintf(folder, sizeof folder, "/%s", g_dreq.id);
    snprintf(dpath, sizeof dpath, "/%s/%s", g_dreq.id, g_dreq.file);
    snprintf(local, sizeof local, "%s/%s/%s", BACKUP_ROOT, g_dreq.id, g_dreq.file);
    uint32_t t0 = now_ms();
    int rc;
    switch (g_dreq.op) {
    case OP_LIST: rc = db_list(g_db, folder, &g_dres.list, &g_dres.nlist); break;
    case OP_UPLOAD:
        rc = db_upload(g_db, local, dpath, dbx_progress, NULL);
        break;
    case OP_DOWNLOAD: {
        char staging[SX_PATH_MAX * 2], dir[SX_PATH_MAX * 2], dst[SX_PATH_MAX * 2];
        snprintf(staging, sizeof staging, "%s/.tmp/dl", BACKUP_ROOT);
        sx_remove_tree(staging);
        snprintf(dir, sizeof dir, "%s/%s", staging, g_dreq.id);
        sx_mkdir_p(dir);
        snprintf(dst, sizeof dst, "%s/%s", dir, g_dreq.file);
        rc = db_download(g_db, dpath, dst, dbx_progress, NULL);
        if (rc == DB_OK && sx_backup_store_received(staging, BACKUP_ROOT, g_dreq.id, g_dres.path, sizeof g_dres.path, NULL) != SX_OK) {
            rc = DB_ERR_IO;
            snprintf(g_dres.err, sizeof g_dres.err, "the downloaded file is not a valid backup");
        }
        sx_remove_tree(staging);
        break; }
    default: rc = db_delete(g_db, dpath); break;
    }
    g_dres.rc = rc;
    if (!g_dres.err[0]) snprintf(g_dres.err, sizeof g_dres.err, "%s", db_error_text(g_db));
    logf_("dropbox: op %d %s rc=%d in %u ms (%s)", g_dreq.op, dpath, rc, (unsigned)(now_ms() - t0), g_dres.err);
    dbx_publish_state();
}

static int dbx_worker(SceSize args, void *argp)
{
    (void)args; (void)argp;
    if (g_dreq.op == OP_CONNECT) dbx_do_connect();
    else if (g_dreq.op == OP_SYNC) dbx_do_sync();
    else dbx_do_op();
    g_dres.op = g_dreq.op;
    __atomic_store_n(&g_dbx_done, 1, __ATOMIC_RELEASE);      /* "busy" stays set until the UI has taken the result: no new
                                                              operation can start (and overwrite it) before that */
    return sceKernelExitThread(0);
}

static int dbx_run(int op, const char *id, const char *file, int restore)
{
    if (g_dbx_busy) return -1;
    memset(&g_dreq, 0, sizeof g_dreq);
    g_dreq.op = op; g_dreq.restore = restore;
    snprintf(g_dreq.id, sizeof g_dreq.id, "%s", id);
    snprintf(g_dreq.file, sizeof g_dreq.file, "%s", file);
    memset(&g_dxf, 0, sizeof g_dxf);
    if (op == OP_UPLOAD || op == OP_DOWNLOAD) { g_dxf.dir = op == OP_UPLOAD ? 3 : 4; g_dxf.since_ms = now_ms(); snprintf(g_dxf.name, sizeof g_dxf.name, "%s", file); }
    g_dbx_cancel = 0; g_dbx_done = 0; g_dbx_busy = 1;
    SceUID th = sceKernelCreateThread("dropbox", dbx_worker, 0x40, 0x80000, 0, 0, NULL);
    if (th < 0) { g_dbx_busy = 0; return -1; }
    if (sceKernelStartThread(th, 0, NULL) < 0) { sceKernelDeleteThread(th); g_dbx_busy = 0; return -1; }
    g_dbx_thread = th;
    return 0;
}

static void dbx_start(void) { dbx_run(OP_CONNECT, "", "", 0); }
static int dbx_ready(void) { return g_dbx_state == DB_CONNECTED && !g_dbx_busy && net_state() == NET_OFF; }

static void dbx_start_sync(void)
{
    if (!dbx_ready() || g_mode != M_BROWSE) return;
    g_auto_pending = 0;
    g_auto_n = count_marked();
    if (!g_auto_n) return;
    g_auto_games = calloc(g_auto_n, sizeof *g_auto_games);
    if (!g_auto_games) { toast("Auto-sync: out of memory"); return; }
    size_t n = 0;
    for (int t = 0; t < N_TABS; t++)
        for (size_t i = 0; i < g_tabs[t].n; i++) if (is_marked(&g_tabs[t].g[i]) && strcmp(g_tabs[t].g[i].title_id, ADHOC_ID)) g_auto_games[n++] = &g_tabs[t].g[i];
    g_auto_n = n;
    if (!n) { free(g_auto_games); g_auto_games = NULL; return; }
    if (dbx_run(OP_SYNC, "", "", 0) != 0) { free(g_auto_games); g_auto_games = NULL; toast("Could not start auto-sync"); return; }
    g_mode = M_AUTOSYNC; /* pins the library and settings until the worker is joined */
}

/* ---- text ---- */

static void text(float x, float y, unsigned color, float scale, const char *s)
{
    vita2d_pgf_draw_text(g_font, (int)x, (int)y, color, scale, s);
}

static void text_fit(float x, float y, unsigned color, float scale, const char *s, int maxw)
{
    char buf[128];
    snprintf(buf, sizeof buf, "%s", s);
    size_t n = strlen(buf);
    while (n > 3 && vita2d_pgf_text_width(g_font, scale, buf) > maxw) {
        n--;
        buf[n] = 0;
        if (n >= 3) { buf[n - 1] = '.'; buf[n - 2] = '.'; buf[n - 3] = '.'; }
    }
    text(x, y, color, scale, buf);
}

static unsigned color_for(const char *id)
{
    uint32_t h = 2166136261u;
    for (const char *c = id; *c; c++) h = (h ^ (uint8_t)*c) * 16777619u;
    return (unsigned)RGBA8(60 + (h & 0x7F), 60 + ((h >> 8) & 0x7F), 60 + ((h >> 16) & 0x7F), 255);
}

static unsigned with_alpha(unsigned rgb, int a)
{
    if (a < 0) a = 0;
    if (a > 255) a = 255;
    return (rgb & 0x00FFFFFFu) | ((unsigned)a << 24);
}

static void fmt_size(uint64_t b, char *out, size_t cap)
{
    if (b >= 10ull * 1024 * 1024) snprintf(out, cap, "%.1f MB", b / 1048576.0);
    else snprintf(out, cap, "%.1f KB", b / 1024.0);
}

static void fmt_when(const sx_datetime *w, char *out, size_t cap)
{
    snprintf(out, cap, "%04d-%02d-%02d %02d:%02d:%02d", w->year, w->month, w->day, w->hour, w->min, w->sec);
}

/* ---- icons: one cache for all tabs (rescans do not reload); every candidate file is tried in turn ---- */

#define ICON_CACHE 1024
static struct { char path[SX_PATH_MAX]; vita2d_texture *tex; } g_icons[ICON_CACHE];
static int g_nicons;

static vita2d_texture *get_icon(const char *path)
{
    if (!path[0]) return NULL;
    for (int i = 0; i < g_nicons; i++) if (!strcmp(g_icons[i].path, path)) return g_icons[i].tex;
    vita2d_texture *t = vita2d_load_PNG_file(path);
    if (!t) logf_("icon load FAILED: %s", path);
    if (g_nicons < ICON_CACHE) {
        snprintf(g_icons[g_nicons].path, sizeof g_icons[g_nicons].path, "%s", path);
        g_icons[g_nicons].tex = t;
        g_nicons++;
    }
    return t;
}

static void resolve_icon(tab_t *t, size_t i)
{
    if (t->icon_state[i]) return;
    t->icon_state[i] = 1;
    t->shown_at[i] = now_ms();
    const sx_game *g = &t->g[i];
    const char *cand[4];
    int nc = 0;
    if (g->icon_path[0]) cand[nc++] = g->icon_path;
    for (int k = 0; k < g->n_icon_alt && nc < 4; k++) cand[nc++] = g->icon_alt[k];
    for (int k = 0; k < nc; k++) {
        vita2d_texture *tx = get_icon(cand[k]);
        if (!tx) continue;
        t->tex[i] = tx;
        if (k > 0) logf_("icon %s: candidate #%d worked (%s)", g->title_id, k, cand[k]);
        return;
    }
    if (nc > 0) logf_("icon %s: none of %d candidates could be loaded", g->title_id, nc);
}

/* ---- marks ---- */

static int is_marked(const sx_game *g)
{
    char key[40];
    snprintf(key, sizeof key, "mark.%s", g->title_id);
    return sx_kv_get_int(g_kv, key, 0) != 0;
}

static size_t count_marked(void)
{
    size_t m = 0;
    for (int t = 0; t < N_TABS; t++)
        for (size_t i = 0; i < g_tabs[t].n; i++) if (is_marked(&g_tabs[t].g[i])) m++;
    return m;
}

static void save_config(void) { if (sx_kv_save(g_kv, CONFIG_PATH) != 0) toast("Could not save the settings!"); }

static void toggle_mark(const sx_game *g)
{
    if (!strcmp(g->title_id, ADHOC_ID)) { toast("Save SyncAD cannot sync its own data folder"); return; }
    char key[40];
    int now_marked = !is_marked(g);
    snprintf(key, sizeof key, "mark.%s", g->title_id);
    if (now_marked) sx_kv_set_int(g_kv, key, 1); else sx_kv_set(g_kv, key, NULL);
    save_config();
    toast(now_marked ? "Marked for auto-sync" : "Removed from auto-sync");
}

static uint64_t current_account_id(void)
{
    uint64_t aid = 0;
    if (sceRegMgrGetKeyBin("/CONFIG/NP", "account_id", &aid, sizeof aid) < 0) return 0;
    return aid;
}

/* ---- tabs ---- */

static void tab_reset(tab_t *t)
{
    sx_library_free(t->g, t->n);
    free(t->bytes); free(t->files); free(t->stat); free(t->tex); free(t->icon_state); free(t->shown_at);
    t->g = NULL; t->n = 0; t->bytes = NULL; t->files = NULL; t->stat = NULL; t->tex = NULL; t->icon_state = NULL; t->shown_at = NULL;
}

static void tab_fill_caches(tab_t *t)
{
    if (!t->n) return;
    t->bytes = calloc(t->n, sizeof *t->bytes);
    t->files = calloc(t->n, sizeof *t->files);
    t->stat = calloc(t->n, 1);
    t->tex = calloc(t->n, sizeof *t->tex);
    t->icon_state = calloc(t->n, 1);
    t->shown_at = calloc(t->n, sizeof *t->shown_at);
    if (t->sel >= t->n) t->sel = t->n - 1;
}

static void ensure_stats(tab_t *t, size_t i)
{
    if (t->stat[i]) return;
    int64_t mt;
    int complete = 1;
    int rc = sx_game_stats_limited(&t->g[i], STATS_FILE_LIMIT, &t->bytes[i], &t->files[i], &mt, &complete);
    t->stat[i] = (signed char)(rc != SX_OK ? -1 : complete ? 1 : 2);
}

/* ---- background jobs: scanning, creating and restoring backups (the UI keeps animating) ---- */

enum { J_NONE, J_SCAN, J_BACKUP, J_RESTORE };
typedef struct { int kind; const sx_game *g; char zip[SX_PATH_MAX * 2]; char base[SX_PATH_MAX]; int rc; char label[96]; } job_t;
static char g_next_job_base[SX_PATH_MAX];   /* where a restore goes when the game has no save here yet */
static job_t g_job;
static volatile int g_job_done;
static uint32_t g_job_start;
static volatile int g_scan_ready[N_TABS];
static volatile unsigned g_scan_count[N_TABS];
static float g_scan_disp[N_TABS];
static uint32_t g_scan_ready_at[N_TABS];

static void scan_tab_work(int i)
{
    tab_t *t = &g_tabs[i];
    tab_reset(t);
    switch (i) {
    case TAB_VITA: t->rc = sx_library_scan(SAVE_ROOTS, 2, INFO_DIRS, (size_t)N_INFO, 1, &t->g, &t->n); break;
    case TAB_HOMEBREW: t->rc = sx_library_scan_homebrew_logged(g_kv, INFO_DIRS, (size_t)N_INFO, APP_FOLDERS, 5, SAVE_ROOTS[0], DATA_ROOT, &t->g, &t->n, logf_); break;
    case TAB_PSP: t->rc = sx_library_scan_psp(PSP_ROOT, &t->g, &t->n); break;
    default: t->rc = sx_library_scan_retroarch(RETROARCH_ROOT, &t->g, &t->n); break;
    }
    tab_fill_caches(t);
    logf_("tab %s: scan rc=%d games=%u", t->label, t->rc, (unsigned)t->n);
}

static int job_main(SceSize args, void *argp)
{
    (void)args; (void)argp;
    if (g_job.kind == J_SCAN) {
        for (int i = 0; i < N_TABS; i++) {
            scan_tab_work(i);
            g_scan_count[i] = (unsigned)g_tabs[i].n;
            g_scan_ready[i] = 1;
        }
        g_job.rc = SX_OK;
    } else if (g_job.kind == J_BACKUP) {
        sx_datetime t;
        int created = 0;
        now_dt(&t);
        g_job.rc = sx_backup_create(BACKUP_ROOT, g_job.g, &t, 0, g_device, 0, &created, g_job.zip, sizeof g_job.zip);
        logf_("backup %s rc=%d (%s)", g_job.g->title_id, g_job.rc, sx_strerror(g_job.rc));
    } else if (g_job.kind == J_RESTORE) {
        sx_datetime t;
        now_dt(&t);
        g_job.rc = sx_backup_restore(BACKUP_ROOT, g_device, &t, g_job.zip, g_job.g, g_job.base[0] ? g_job.base : NULL);
        logf_("restore %s from %s rc=%d (%s)", g_job.label, g_job.zip, g_job.rc, sx_strerror(g_job.rc));
    }
    g_job_done = 1;
    return sceKernelExitDeleteThread(0);
}

static void job_start(int kind, const sx_game *g, const char *zip, const char *label)
{
    memset(&g_job, 0, sizeof g_job);
    g_job.kind = kind; g_job.g = g;
    snprintf(g_job.base, sizeof g_job.base, "%s", g_next_job_base);
    g_next_job_base[0] = 0;
    if (zip) snprintf(g_job.zip, sizeof g_job.zip, "%s", zip);
    snprintf(g_job.label, sizeof g_job.label, "%s", label);
    g_job_done = 0;
    g_job_start = now_ms();
    if (kind == J_SCAN) {
        for (int i = 0; i < N_TABS; i++) { g_scan_ready[i] = 0; g_scan_count[i] = 0; g_scan_disp[i] = 0; g_scan_ready_at[i] = 0; }
    }
    SceUID th = sceKernelCreateThread("job", job_main, 0x40, 0x20000, 0, 0, NULL);
    if (th < 0) { g_job.rc = SX_ERR_NOMEM; g_job_done = 1; return; }
    sceKernelStartThread(th, 0, NULL);
    g_mode = M_BUSY;
}

/* the archives of the selected game: local ones from disk, plus the cloud ones if that listing belongs to this game */
static void rebuild_rows(void)
{
    free(g_rows);
    g_rows = NULL; g_nrows = 0;
    const tab_t *t = &g_tabs[g_cur];
    int use_cloud = t->n && g_cloud_state == 2 && !strcmp(g_cloud_id, t->g[t->sel].title_id);
    if (sx_rows_build(g_bk, g_nbk, use_cloud ? g_cloud : NULL, use_cloud ? g_ncloud : 0, &g_rows, &g_nrows) != SX_OK) { g_rows = NULL; g_nrows = 0; }
    if (g_bsel > g_nrows) g_bsel = g_nrows;
}

static void refresh_backups(const sx_game *g)
{
    free(g_bk);
    g_bk = NULL; g_nbk = 0;
    if (sx_backup_list(BACKUP_ROOT, g->title_id, &g_bk, &g_nbk) != SX_OK) toast("Could not read the backups folder");
    rebuild_rows();
}

static const sx_row *find_row(const char *file)
{
    for (size_t i = 0; i < g_nrows; i++) if (!strcmp(g_rows[i].file, file)) return &g_rows[i];
    return NULL;
}

static void log_missing_icons(const tab_t *t)
{
    for (size_t i = 0; i < t->n; i++) {
        const sx_game *g = &t->g[i];
        if (!g->icon_path[0]) logf_("no icon file found: %s \"%s\" (installed=%d, root=%d)", g->title_id, g->name, g->installed, g->root_index);
    }
}

static void job_finish(void)
{
    tab_t *t = &g_tabs[g_cur];
    if (g_job.kind == J_SCAN) {
        size_t total = 0;
        for (int i = 0; i < N_TABS; i++) { total += g_tabs[i].n; log_missing_icons(&g_tabs[i]); }
        if (g_tabs[g_cur].n == 0) for (int i = 0; i < N_TABS; i++) if (g_tabs[i].n) { g_cur = i; break; }
        g_hl_init = 0; g_ul_init = 0;
        for (int i = 0; i < N_TABS; i++) g_tabs[i].scroll = (float)g_tabs[i].top_row * STEP;
        g_focus = 0;
        g_bsel = 0;
        if (g_tabs[g_cur].n) refresh_backups(&g_tabs[g_cur].g[g_tabs[g_cur].sel]);
        toast("Found %u saves", (unsigned)total);
    } else {
        int again_scan = 0;
        if (g_job.kind == J_BACKUP) {
            if (g_job.rc == SX_OK) {
                toast("Backup created");
                if (g_send_after_backup && g_job.g && net_state() == NET_CONNECTED) {      /* "+ New backup" with Square */
                    size_t pl = strlen(BACKUP_ROOT);
                    if (strncmp(g_job.zip, BACKUP_ROOT "/", pl + 1) == 0 && net_send(g_job.zip + pl + 1, g_job.g->title_id) == 0)
                        toast("Backup created, sending to %s...", net_peer()[0] ? net_peer() : "the other console");
                }
            } else toast("Backup failed: %s", sx_strerror(g_job.rc));
            if (g_upload_after_backup && g_job.rc == SX_OK && g_job.g && dbx_ready()) {      /* "+ New backup" with Triangle */
                const char *slash = strrchr(g_job.zip, '/');
                if (slash && dbx_run(OP_UPLOAD, g_job.g->title_id, slash + 1, 0) == 0) toast("Backup created, uploading to Dropbox...");
            }
            g_upload_after_backup = 0;
            g_send_after_backup = 0;
        } else {
            if (g_job.rc == SX_OK) toast("Restored. The previous state was backed up (auto)");
            else toast("Restore failed: %s", sx_strerror(g_job.rc));
            if (g_job.rc == SX_OK && !g_job.g) again_scan = 1;                       /* a game that had no save here: it appears now */
        }
        if (t->n && t->stat) t->stat[t->sel] = 0;
        if (t->n) refresh_backups(&t->g[t->sel]);
        g_mode = M_BROWSE;
        if (again_scan) job_start(J_SCAN, NULL, NULL, "");
        return;
    }
    g_mode = M_BROWSE;
}

/* ---- drawing helpers ---- */

static void draw_spinner(float cx, float cy, float r, uint32_t t, unsigned color)
{
    const int dots = 12;
    int head = (int)((t / 70) % dots);
    for (int i = 0; i < dots; i++) {
        float a = (float)i * (2.0f * PI_F / dots);
        int age = (head - i + dots) % dots;
        int alpha = 255 - age * 20;
        vita2d_draw_rectangle(cx + cosf(a) * r - 3, cy + sinf(a) * r - 3, 6, 6, with_alpha(color, alpha));
    }
}

static void draw_card(float x, float y, float w, float h, unsigned color)
{
    vita2d_draw_rectangle(x + 2, y + 3, w, h, RGBA8(0, 0, 0, 90));        /* soft shadow */
    vita2d_draw_rectangle(x, y, w, h, color);
}

static void draw_busy_message(const char *a)
{
    vita2d_start_drawing();
    vita2d_clear_screen();
    text(40, 240, C_TXT, 1.1f, a);
    vita2d_end_drawing();
    vita2d_swap_buffers();
}

static void draw_scan_screen(void)
{
    uint32_t t = now_ms();
    uint32_t el = t - g_job_start;
    vita2d_clear_screen();
    int a = el > 400 ? 255 : (int)(el * 255 / 400);
    text(60, 90, with_alpha(C_TXT, a), 1.6f, "Save SyncAD");
    text(62, 120, with_alpha(C_MUT, a), 0.85f, "Looking for saves on this console...");
    draw_spinner(840, 110, 26, t, C_ACC);
    float y = 190;
    for (int i = 0; i < N_TABS; i++, y += 62) {
        int ready = g_scan_ready[i];
        if (ready && !g_scan_ready_at[i]) g_scan_ready_at[i] = t;
        draw_card(60, y, 840, 50, C_PANEL);
        text(80, y + 32, ready ? C_TXT : C_MUT, 1.0f, g_tabs[i].label);
        if (ready) {
            g_scan_disp[i] = approach(g_scan_disp[i], (float)g_scan_count[i], 0.22f);
            char b[40];
            snprintf(b, sizeof b, "%u", (unsigned)(g_scan_disp[i] + 0.5f));
            text(760, y + 32, C_OK, 1.0f, b);
            text(800, y + 32, C_MUT, 0.8f, "saves");
            float k = (float)(t - g_scan_ready_at[i]) / 300.0f;
            vita2d_draw_rectangle(60, y + 46, 840 * (k > 1 ? 1 : k), 4, C_OK);        /* the bar fills when the tab is done */
        } else {
            int scanning = (i == 0 || g_scan_ready[i - 1]);
            if (scanning) draw_spinner(878, y + 25, 10, t, C_ACC);
            vita2d_draw_rectangle(60, y + 46, 840, 4, C_LINE);
            if (scanning) {
                float p = (float)((t / 6) % 840);                                          /* an indeterminate sweep */
                float w = 160;
                float x0 = 60 + p - w; if (x0 < 60) { w -= 60 - x0; x0 = 60; }
                if (x0 + w > 900) w = 900 - x0;
                if (w > 0) vita2d_draw_rectangle(x0, y + 46, w, 4, C_ACC);
            }
        }
    }
}

static void draw_busy_overlay(void)
{
    uint32_t t = now_ms();
    vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(0, 0, 0, 170));
    draw_card(300, 200, 360, 130, C_PANEL2);
    draw_spinner(350, 265, 22, t, C_ACC);
    text(395, 252, C_TXT, 1.0f, g_job.kind == J_BACKUP ? "Creating backup" : "Restoring");
    text_fit(395, 282, C_MUT, 0.8f, g_job.label, 250);
    char b[32];
    snprintf(b, sizeof b, "%u.%u s", (unsigned)((t - g_job_start) / 1000), (unsigned)((t - g_job_start) / 100 % 10));
    text(395, 308, C_MUT, 0.75f, b);
}

static void draw_top(void)
{
    vita2d_draw_rectangle(0, 0, 960, TOP_H, C_PANEL);
    vita2d_draw_rectangle(0, TOP_H - 1, 960, 1, C_LINE);
    text(16, 29, C_TXT, 1.05f, "Save SyncAD");
    float x = 170, tx = 0, tw = 0;
    for (int i = 0; i < N_TABS; i++) {
        char b[48];
        snprintf(b, sizeof b, "%s %u", g_tabs[i].label, (unsigned)g_tabs[i].n);
        int w = vita2d_pgf_text_width(g_font, 0.9f, b);
        text(x, 29, i == g_cur ? C_TXT : C_MUT, 0.9f, b);
        if (i == g_cur) { tx = x; tw = (float)w; }
        x += w + 20;
    }
    if (!g_ul_init) { g_ux = tx; g_uw = tw; g_ul_init = 1; }
    g_ux = approach(g_ux, tx, 0.3f);
    g_uw = approach(g_uw, tw, 0.3f);
    vita2d_draw_rectangle(g_ux, TOP_H - 4, g_uw, 3, C_ACC);                             /* the underline slides between tabs */
    /* connection status: Ad-Hoc is real; Dropbox is shown honestly as not available yet */
    uint32_t t = now_ms();
    int st = net_state();
    int pulse = 150 + (int)(100.0f * sinf((float)t / 250.0f));
    vita2d_draw_rectangle(600, 8, 190, 28, C_PANEL2);
    if (st == NET_CONNECTED) {
        char b[96];
        vita2d_draw_rectangle(608, 18, 8, 8, with_alpha(C_OK, pulse));
        snprintf(b, sizeof b, "Ad-Hoc: %s", net_peer()[0] ? net_peer() : "connected");
        text_fit(624, 27, C_TXT, 0.75f, b, 160);
    } else if (st == NET_CONNECTING || st == NET_DIALOG) {
        vita2d_draw_rectangle(608, 18, 8, 8, with_alpha(C_WARN, pulse));
        text(624, 27, C_WARN, 0.75f, st == NET_DIALOG ? "Ad-Hoc: connecting" : "Ad-Hoc: searching...");
    } else {
        vita2d_draw_rectangle(608, 18, 8, 8, C_LINE);
        text(624, 27, C_MUT, 0.75f, "Ad-Hoc: off");
    }
    vita2d_draw_rectangle(798, 8, 154, 28, C_PANEL2);
    if (g_dbx_busy) {
        vita2d_draw_rectangle(806, 18, 8, 8, with_alpha(C_WARN, pulse));
        text(822, 27, C_WARN, 0.72f, g_dreq.op == OP_CONNECT ? "Dropbox: connecting" : "Dropbox: working");
    } else if (g_dbx_state == DB_CONNECTED) {
        char b[130];
        vita2d_draw_rectangle(806, 18, 8, 8, with_alpha(C_OK, pulse));
        snprintf(b, sizeof b, "Dropbox: %s", g_dbx_account[0] ? g_dbx_account : "connected");
        text_fit(822, 27, C_TXT, 0.72f, b, 124);
    } else {
        unsigned col = g_dbx_state == DB_AUTH_ERROR || g_dbx_state == DB_ERROR ? C_WARN : C_MUT;
        vita2d_draw_rectangle(806, 18, 8, 8, col == C_WARN ? col : C_LINE);
        text_fit(822, 27, col, 0.72f, g_dbx_state == DB_AUTH_ERROR ? "Dropbox: sign in again" : g_dbx_state == DB_ERROR ? "Dropbox: error" :
                 g_dbx_state == DB_OFFLINE ? "Dropbox: offline" : "Dropbox: not set up", 124);
    }
}

static void draw_tile(tab_t *t, size_t i, float x, float y)
{
    const sx_game *g = &t->g[i];
    resolve_icon(t, i);
    vita2d_draw_rectangle(x + 2, y + 3, TILE, TILE, RGBA8(0, 0, 0, 80));
    vita2d_draw_rectangle(x, y, TILE, TILE, color_for(g->title_id));
    vita2d_texture *tex = t->tex[i];
    if (tex) {                            /* fit inside the tile, centred (PSP icons are wide) */
        float w = (float)vita2d_texture_get_width(tex), h = (float)vita2d_texture_get_height(tex);
        float sc = (float)TILE / (w > h ? w : h);
        vita2d_draw_texture_scale(tex, x + (TILE - w * sc) / 2, y + (TILE - h * sc) / 2, sc, sc);
    } else {
        char ini[3] = { g->name[0], g->name[1] ? g->name[1] : 0, 0 };
        text(x + 10, y + 52, C_TXT, 1.6f, ini);
    }
    vita2d_draw_rectangle(x, y + TILE - 22, TILE, 22, RGBA8(0, 0, 0, 175));
    text_fit(x + 5, y + TILE - 6, C_TXT, 0.6f, g->name, TILE - 10);
    if (is_marked(g)) {
        vita2d_draw_rectangle(x + TILE - 40, y + 4, 36, 18, C_OK);
        text(x + TILE - 35, y + 18, RGBA8(10, 30, 20, 255), 0.6f, "AUTO");
    }
    uint32_t age = now_ms() - t->shown_at[i];                                          /* fade in when a tile first appears */
    if (age < 260) vita2d_draw_rectangle(x - 1, y - 1, TILE + 3, TILE + 4, with_alpha(C_BG, 255 - (int)(age * 255 / 260)));
}

static void draw_grid(tab_t *t)
{
    float target = (float)t->top_row * STEP;
    t->scroll = approach(t->scroll, target, 0.28f);
    int first = (int)floorf(t->scroll / STEP) - 1;
    if (first < 0) first = 0;
    float sel_x = 0, sel_y = 0;
    for (int r = first; r < first + ROWS + 3; r++) {
        float y = GRID_Y + (float)r * STEP - t->scroll;
        if (y > 544 - FOOT_H || y + TILE < TOP_H) continue;
        for (int c = 0; c < COLS; c++) {
            size_t i = (size_t)r * COLS + (size_t)c;
            if (i >= t->n) break;
            float x = GRID_X + (float)c * STEP;
            draw_tile(t, i, x, y);
            if (i == t->sel) { sel_x = x; sel_y = y; }
        }
    }
    float tx = GRID_X + (float)(t->sel % COLS) * STEP;
    float ty = GRID_Y + (float)(t->sel / COLS) * STEP - t->scroll;
    (void)sel_x; (void)sel_y;
    if (!g_hl_init) { g_hx = tx; g_hy = ty; g_hl_init = 1; }
    g_hx = approach(g_hx, tx, 0.4f);
    g_hy = approach(g_hy, ty, 0.4f);
    int pulse = 215 + (int)(40.0f * sinf((float)now_ms() / 180.0f));                   /* the frame breathes */
    unsigned col = g_focus ? with_alpha(C_MUT, 200) : with_alpha(C_ACC, pulse);
    vita2d_draw_rectangle(g_hx - 3, g_hy - 3, TILE + 6, 3, col);
    vita2d_draw_rectangle(g_hx - 3, g_hy + TILE, TILE + 6, 3, col);
    vita2d_draw_rectangle(g_hx - 3, g_hy, 3, TILE, col);
    vita2d_draw_rectangle(g_hx + TILE, g_hy, 3, TILE, col);
}

static void draw_scrollbar(const tab_t *t)
{
    int total_rows = (int)((t->n + COLS - 1) / COLS);
    if (total_rows <= ROWS) return;
    float track = ROWS * STEP - GAP;
    float h = track * ROWS / total_rows;
    float y = GRID_Y + (track - h) * t->scroll / (STEP * (total_rows - ROWS));
    vita2d_draw_rectangle(PANEL_X - 10, GRID_Y, 4, track, C_PANEL2);
    vita2d_draw_rectangle(PANEL_X - 10, y, 4, h, C_ACC);
}

/* the right panel: details on top, the backup list below */
static void draw_panel(tab_t *t)
{
    vita2d_draw_rectangle(PANEL_X, TOP_H, PANEL_W, 544 - TOP_H - FOOT_H, C_PANEL);
    vita2d_draw_rectangle(PANEL_X, TOP_H, 1, 544 - TOP_H - FOOT_H, C_LINE);
    const sx_game *g = &t->g[t->sel];
    char b[110], sz[32];
    float x = PANEL_X + 14;
    text_fit(x, TOP_H + 28, C_TXT, 1.0f, g->name, PANEL_W - 28);
    if (g->kind == SX_KIND_VITA) snprintf(b, sizeof b, "%s%s", g->title_id, g->root_index > 0 ? "   (game card)" : "");
    else if (g->kind == SX_KIND_PSP) snprintf(b, sizeof b, "%s   (PSP / Adrenaline)", g->title_id + 4);
    else if (g->kind == SX_KIND_HOMEBREW) snprintf(b, sizeof b, "%s   (homebrew)", g->title_id);
    else snprintf(b, sizeof b, "RetroArch");
    text(x, TOP_H + 48, C_MUT, 0.75f, b);

    ensure_stats(t, t->sel);
    if (t->stat[t->sel] > 0) {
        int partial = t->stat[t->sel] == 2;                    /* a huge folder: only a lower bound was counted */
        fmt_size(t->bytes[t->sel], sz, sizeof sz);
        if (partial) snprintf(b, sizeof b, "%u+ files, %s+ (large folder)", (unsigned)t->files[t->sel], sz);
        else snprintf(b, sizeof b, "%u file%s, %s", (unsigned)t->files[t->sel], t->files[t->sel] == 1 ? "" : "s", sz);
        text(x, TOP_H + 72, partial ? C_WARN : C_TXT, 0.8f, b);
    } else {
        text(x, TOP_H + 72, C_WARN, 0.8f, "Cannot read the save");
    }
    float y = TOP_H + 92;
    if (g->kind == SX_KIND_VITA) {
        if (g->account_id == 0) text(x, y, C_MUT, 0.78f, "Account: unknown");
        else if (g_my_account == 0) { snprintf(b, sizeof b, "Account: %08x%08x", (unsigned)(g->account_id >> 32), (unsigned)g->account_id); text(x, y, C_MUT, 0.78f, b); }
        else if (g->account_id == g_my_account) text(x, y, C_OK, 0.78f, "Account: same as this console");
        else text(x, y, C_WARN, 0.78f, "Account: DIFFERENT from this console");
    } else if (g->kind == SX_KIND_HOMEBREW) {
        text_fit(x, y, C_MUT, 0.72f, g->base, PANEL_W - 28);
    } else {
        snprintf(b, sizeof b, g->kind == SX_KIND_PSP ? "Save slots: %u" : "Save items: %u", (unsigned)g->n_members);
        text(x, y, C_MUT, 0.78f, b);
    }
    sx_draw_hint(g_font, x, y + 22, is_marked(g) ? C_OK : C_MUT, 0.78f, PANEL_W - 32,
                 is_marked(g) ? "Auto-sync: ON  {square}" : "Auto-sync: off  {square}");

    /* ---- the backup list ---- */
    float wy = TOP_H + 140, wh = 544 - FOOT_H - 8 - wy;
    draw_card(x - 6, wy, PANEL_W - 16, wh, C_PANEL2);
    vita2d_draw_rectangle(x - 6, wy, PANEL_W - 16, 2, g_focus ? C_ACC : C_LINE);
    text(x + 4, wy + 22, g_focus ? C_TXT : C_MUT, 0.82f, "Backups");
    snprintf(b, sizeof b, "%u", (unsigned)g_nrows);
    text(PANEL_X + PANEL_W - 50, wy + 22, C_MUT, 0.78f, b);
    if (g_focus && g_dbx_state == DB_CONNECTED) {                                       /* the cloud side of the list */
        const char *cs = (g_dbx_busy && g_dreq.op == OP_LIST) ? "Dropbox: loading..." : g_cloud_state == 3 ? "Dropbox: list failed" : "";
        if (cs[0]) text(PANEL_X + 96, wy + 22, g_cloud_state == 3 && !g_dbx_busy ? C_WARN : C_MUT, 0.7f, cs);
    }
    const int rowh = 27;
    int visible = (int)((wh - 34) / rowh);
    int first = 0;
    if (g_focus) {
        first = (int)g_bsel - visible / 2;
        if (first > (int)g_nrows + 1 - visible) first = (int)g_nrows + 1 - visible;
        if (first < 0) first = 0;
    }
    float ry = wy + 32;
    for (int r = first; r < first + visible && r <= (int)g_nrows; r++, ry += rowh) {
        int sel = g_focus && (size_t)r == g_bsel;
        if (sel) vita2d_draw_rectangle(x - 2, ry, PANEL_W - 24, rowh - 2, C_ACC);
        unsigned col = sel ? C_WHITE : C_TXT;
        if (r == 0) { text(x + 6, ry + 19, sel ? C_WHITE : C_ACC, 0.82f, "+  New backup"); continue; }
        const sx_row *k = &g_rows[r - 1];
        char w[40], s[32];
        fmt_when(&k->when, w, sizeof w);
        fmt_size(k->size, s, sizeof s);
        if (k->cloud) {                                                                 /* "DB": it is in Dropbox (green: also here) */
            vita2d_draw_rectangle(x + 4, ry + 5, 24, 16, sel ? C_WHITE : (k->local ? C_OK : C_ACC));
            text(x + 7, ry + 18, sel ? C_ACC : (unsigned)RGBA8(10, 30, 20, 255), 0.55f, "DB");
        }
        text(x + 34, ry + 19, k->local ? col : (sel ? C_WHITE : C_ACC), 0.68f, w);
        if (k->is_auto) text(x + 168, ry + 19, sel ? C_WHITE : C_WARN, 0.6f, "AUTO");
        text(PANEL_X + PANEL_W - 82, ry + 19, sel ? col : C_MUT, 0.66f, s);
    }
    if (g_nrows == 0) text(x + 6, ry + 14, C_MUT, 0.72f, "No backups yet");
    if ((int)g_nrows + 1 > visible && g_focus) {                                        /* a small scroll indicator */
        float th = (wh - 40) * visible / (float)(g_nrows + 1);
        float ty = wy + 34 + (wh - 40 - th) * first / (float)(g_nrows + 1 - visible);
        vita2d_draw_rectangle(PANEL_X + PANEL_W - 14, ty, 3, th, C_ACC);
    }
}

static void draw_hidden_screen(void)
{
    vita2d_draw_rectangle(0, TOP_H, 960, 544 - TOP_H - FOOT_H, C_PANEL);
    text(20, TOP_H + 30, C_TXT, 1.0f, "Hidden apps");
    sx_draw_hint(g_font,20,TOP_H+54,C_MUT,0.8f,920,"{cross} show an app in the Homebrew tab again");
    if (g_nhid == 0) { text(20, TOP_H + 100, C_MUT, 0.9f, "Nothing is hidden."); return; }
    const int visible = 10;
    int first = (int)g_hsel - visible / 2;
    if (first > (int)g_nhid - visible) first = (int)g_nhid - visible;
    if (first < 0) first = 0;
    float y = TOP_H + 72;
    for (int r = first; r < first + visible && r < (int)g_nhid; r++, y += 38) {
        const sx_hb_candidate *c = &g_hid[r];
        int sel = (size_t)r == g_hsel;
        vita2d_draw_rectangle(20, y, 920, 34, sel ? C_ACC : C_PANEL2);
        unsigned col = sel ? C_WHITE : C_TXT;
        text_fit(30, y + 15, col, 0.85f, c->name, 600);
        char loc[160];
        snprintf(loc, sizeof loc, "%s/%s", c->base, c->member);
        text_fit(30, y + 30, sel ? col : C_MUT, 0.62f, loc, 680);
        const char *reason = sx_hb_hide_reason(g_kv, c->id, c->name);
        text_fit(760, y + 24, sel ? col : C_MUT, 0.62f, reason ? reason : "", 160);
    }
}

static void draw_confirm(void)
{
    vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(0, 0, 0, 175));
    draw_card(180, 170, 600, 190, C_PANEL2);
    vita2d_draw_rectangle(180, 170, 600, 3, C_ACC);
    text_fit(204, 214, C_TXT, 1.0f, g_conf1, 552);
    text_fit(204, 246, C_MUT, 0.82f, g_conf2, 552);
    sx_draw_hint(g_font,204,330,C_OK,0.9f,170,"{cross} yes");
    sx_draw_hint(g_font,380,330,C_MUT,0.9f,190,"{circle} cancel");
}

static void draw_menu(void)
{
    static const char *const names[] = { "Rescan saves", "Hide this app", "Hidden apps...", "Close", "Connect Ad-Hoc", "Disconnect Ad-Hoc", "Reconnect Dropbox" };
    vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(0, 0, 0, 120));
    float h = 24 + g_menu_n * 40;
    draw_card(640, 544 - FOOT_H - 12 - h, 300, h, C_PANEL2);
    float y = 544 - FOOT_H - 12 - h + 12;
    for (int i = 0; i < g_menu_n; i++, y += 40) {
        int sel = i == g_menu_sel;
        if (sel) vita2d_draw_rectangle(648, y, 284, 34, C_ACC);
        const char *label = names[g_menu_items[i]];
        if (g_menu_items[i] == MI_DISCONNECT && net_state() != NET_CONNECTED) label = "Stop connecting";
        text(662, y + 24, sel ? C_WHITE : C_TXT, 0.9f, label);
    }
}

static void draw_incoming(void)
{
    const sx_game *g = find_game(g_in_id);
    char b[120], sz[32];
    vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(0, 0, 0, 175));
    draw_card(150, 140, 660, 250, C_PANEL2);
    vita2d_draw_rectangle(150, 140, 660, 3, C_OK);
    text(176, 184, C_TXT, 1.05f, "Incoming backup");
    snprintf(b, sizeof b, "From %s", net_peer()[0] ? net_peer() : "the other console");
    text(176, 212, C_MUT, 0.82f, b);
    text_fit(176, 252, C_TXT, 1.0f, g ? g->name : g_in_id, 600);
    fmt_size(g_in_bytes, sz, sizeof sz);
    snprintf(b, sizeof b, "%s   %u file%s   %s", g_in_id, (unsigned)g_in_files, g_in_files == 1 ? "" : "s", sz);
    text(176, 278, C_MUT, 0.8f, b);
    text(176, 314, g ? C_MUT : C_WARN, 0.78f, g ? "Your current save of this game is backed up first (auto)." : "You have no save of this game yet: it will be created.");
    sx_draw_hint(g_font,176,360,C_OK,0.9f,216,"{cross} receive and restore");
    sx_draw_hint(g_font,400,360,C_ACC,0.9f,212,"{square} receive only");
    sx_draw_hint(g_font,620,360,C_MUT,0.9f,160,"{circle} decline");
}

static void draw_xfer(const net_xfer_t *x)
{
    uint32_t t = now_ms();
    char b[120], d[32], tt[32];
    draw_card(150, 392, 660, 104, C_PANEL2);
    draw_spinner(184, 428, 14, t, C_ACC);
    snprintf(b, sizeof b, "%s %s", x->dir == 1 ? "Sending" : x->dir == 2 ? "Receiving" : x->dir == 3 ? "Uploading to Dropbox:" : "Downloading from Dropbox:", x->name);
    text_fit(214, 424, C_TXT, 0.95f, b, 560);
    float k = x->total ? (float)x->done / (float)x->total : 0.0f;
    if (k > 1) k = 1;
    vita2d_draw_rectangle(176, 446, 608, 8, C_LINE);
    vita2d_draw_rectangle(176, 446, 608 * k, 8, C_OK);
    fmt_size(x->done, d, sizeof d);
    fmt_size(x->total, tt, sizeof tt);
    uint32_t el = t - x->since_ms;
    snprintf(b, sizeof b, "%d%%   %s of %s   %u KB/s", (int)(k * 100), d, tt, el > 300 ? (unsigned)(x->done / 1024 * 1000 / el) : 0u);
    text(176, 480, C_MUT, 0.78f, b);
    sx_draw_hint(g_font,700,480,C_MUT,0.78f,90,"{circle} cancel");
}

static const char *focus_hint(void)
{
    if (g_bsel == 0 || g_bsel > g_nrows) return "{cross} create    {square} create + send (Ad-Hoc)    {triangle} create + upload (Dropbox)    {circle} back";
    const sx_row *r = &g_rows[g_bsel - 1];
    if (!r->local) return "{cross} download + restore    {square} download    {R} delete from Dropbox    {circle} back";
    if (!r->cloud) return "{cross} restore    {square} send (Ad-Hoc)    {L} to Dropbox    {triangle} delete    {circle} back";
    return "{cross} restore    {square} send (Ad-Hoc)    {triangle} delete    {R} delete from Dropbox    {circle} back";
}

static void draw_footer(void)
{
    vita2d_draw_rectangle(0, 544 - FOOT_H, 960, FOOT_H, C_PANEL);
    vita2d_draw_rectangle(0, 544 - FOOT_H, 960, 1, C_LINE);
    const char *hint = "{dpad} move    {L} / {R} tabs    {cross} backups    {square} auto-sync    {select} menu    {start} exit";
    if (g_mode == M_AUTOSYNC) hint = "{circle} stop after the current safe step";
    else if (g_mode == M_BUSY || g_mode == M_DIALOG) hint = "Please wait...";
    else if (g_mode == M_MENU) hint = "{dpad} choose    {cross} select    {circle} back";
    else if (g_mode == M_CONFIRM) hint = "{cross} yes    {circle} cancel";
    else if (g_mode == M_INCOMING) hint = "{cross} receive + restore    {square} receive only    {circle} decline";
    else if (g_mode == M_HIDDEN) hint = "{dpad} choose    {cross} show again    {circle} back";
    else if (g_focus) hint = focus_hint();
    sx_draw_hint(g_font,16,544-12,C_MUT,0.78f,930,hint);
    uint32_t t = now_ms();
    if (t < g_toast_until) {                                   /* the message slides up from the footer and fades out */
        uint32_t in = t - g_toast_from, out = g_toast_until - t;
        float k = in < 180 ? (float)in / 180.0f : 1.0f;
        int a = out < 500 ? (int)(out * 255 / 500) : 255;
        float y = 544 - FOOT_H - 34.0f * k;
        vita2d_draw_rectangle(0, y, 960, 34, with_alpha(C_PANEL2, a));
        vita2d_draw_rectangle(0, y, 4, 34, with_alpha(C_WARN, a));
        text_fit(16, y + 23, with_alpha(C_WARN, a), 0.85f, g_toast, 920);
    }
}

/* ---- input with key repeat ---- */

static int repeat(unsigned buttons, unsigned bit, uint32_t now, uint32_t *next)
{
    if (!(buttons & bit)) { *next = 0; return 0; }
    if (*next == 0) { *next = now + 350; return 1; }
    if (now >= *next) { *next = now + 80; return 1; }
    return 0;
}

static void ask(int action, int return_mode, const char *l1, const char *l2)
{
    g_action = action; g_return_mode = return_mode;
    snprintf(g_conf1, sizeof g_conf1, "%s", l1);
    snprintf(g_conf2, sizeof g_conf2, "%s", l2);
    g_mode = M_CONFIRM;
}

static void load_hidden(void)
{
    sx_hb_candidate *all = NULL;
    size_t n = 0, k = 0;
    free(g_hid);
    g_hid = NULL; g_nhid = 0; g_hsel = 0;
    if (sx_hb_candidates(APP_FOLDERS, 5, SAVE_ROOTS[0], DATA_ROOT, &all, &n) != SX_OK) return;
    for (size_t i = 0; i < n; i++) if (sx_hb_is_hidden(g_kv, all[i].id, all[i].name)) all[k++] = all[i];
    g_hid = all; g_nhid = k;
}

static void start_backup(tab_t *t)
{
    const sx_game *g = &t->g[t->sel];
    int complete = 1;
    uint64_t bytes = 0;
    uint32_t files = 0;
    int64_t mt;
    /* homebrew folders can be huge (game files next to the saves): ask before packing gigabytes */
    if (g->kind == SX_KIND_HOMEBREW && sx_game_stats_limited(g, STATS_FILE_LIMIT, &bytes, &files, &mt, &complete) == SX_OK &&
        (!complete || bytes > BIG_FOLDER_BYTES)) {
        char sz[32], l2[110];
        fmt_size(bytes, sz, sizeof sz);
        snprintf(l2, sizeof l2, "This folder is large (%s%s): it may hold game files, not only saves.", sz, complete ? "" : "+");
        ask(A_BACKUP_BIG, M_BROWSE, "Back it up anyway?", l2);
        return;
    }
    job_start(J_BACKUP, g, NULL, g->name);
}

static void cloud_refresh(void);
static void start_restore_of(const char *zip, const char *id, const char *label);

static void confirmed(void)
{
    tab_t *t = &g_tabs[g_cur];
    g_mode = g_return_mode;
    const sx_row *row = g_conf_file[0] ? find_row(g_conf_file) : NULL;          /* by name: the list may have changed meanwhile */
    if (g_action == A_RESTORE && t->n && row && row->local) {
        job_start(J_RESTORE, &t->g[t->sel], row->path, t->g[t->sel].name);
    } else if (g_action == A_DELETE && row && row->local) {
        if (remove(row->path) == 0) toast("Backup deleted"); else toast("Could not delete the backup");
        refresh_backups(&t->g[t->sel]);
    } else if (g_action == A_DELETE_CLOUD && t->n && row && row->cloud) {
        if (dbx_run(OP_DELETE, t->g[t->sel].title_id, row->file, 0) == 0) toast("Deleting from Dropbox...");
        else toast("Dropbox is busy, try again in a moment");
    } else if (g_action == A_DL_RESTORE && t->n && row && row->cloud) {
        if (dbx_run(OP_DOWNLOAD, t->g[t->sel].title_id, row->file, 1) != 0) toast("Dropbox is busy, try again in a moment");
    } else if (g_action == A_BACKUP_BIG && t->n) {
        job_start(J_BACKUP, &t->g[t->sel], NULL, t->g[t->sel].name);
    } else if (g_action == A_HIDE && t->n) {
        sx_hb_set_hidden(g_kv, t->g[t->sel].title_id, 1);
        save_config();
        job_start(J_SCAN, NULL, NULL, "");
        toast("Hidden. Open Hidden apps from the menu to show it again");
    }
}

static void open_menu(void)
{
    g_menu_n = 0;
    g_menu_items[g_menu_n++] = MI_RESCAN;
    if (!g_dbx_busy) g_menu_items[g_menu_n++] = MI_DROPBOX;
    if (net_state() == NET_OFF) g_menu_items[g_menu_n++] = MI_CONNECT;
    else if (net_state() != NET_DIALOG) g_menu_items[g_menu_n++] = MI_DISCONNECT;
    if (g_cur == TAB_HOMEBREW) {
        if (g_tabs[g_cur].n) g_menu_items[g_menu_n++] = MI_HIDE;
        g_menu_items[g_menu_n++] = MI_HIDDEN;
    }
    g_menu_items[g_menu_n++] = MI_CLOSE;
    g_menu_sel = 0;
    g_mode = M_MENU;
}

static const sx_game *find_game(const char *id)
{
    for (int i = 0; i < N_TABS; i++)
        for (size_t k = 0; k < g_tabs[i].n; k++) if (!strcmp(g_tabs[i].g[k].title_id, id)) return &g_tabs[i].g[k];
    return NULL;
}

static void start_connect(void)
{
    if (g_dbx_busy) { toast("Wait for Dropbox before starting Ad-Hoc"); return; }
    vc_disconnect(); /* cached sockets belong to the router network */
    if (!g_net_inited) {
        draw_busy_message("Starting Ad-Hoc...");
        if (net_init(ADHOC_ID, logf_) != 0) { toast("Could not start Ad-Hoc"); return; }
        g_net_inited = 1;
    }
    if (net_dialog_begin() != 0) { toast("Could not open the Ad-Hoc dialog"); return; }
    g_mode = M_DIALOG;
}

static void send_selected(tab_t *t)
{
    if (net_state() != NET_CONNECTED) { toast("Open the menu > Connect Ad-Hoc on both consoles"); return; }
    const sx_game *g = &t->g[t->sel];
    if (g_bsel == 0) { g_send_after_backup = 1; start_backup(t); return; }       /* a fresh backup, then send it */
    const sx_row *row = g_bsel <= g_nrows ? &g_rows[g_bsel - 1] : NULL;
    if (!row || !row->local) { toast("Only an archive on this console can be sent: download it first"); return; }
    char rel[SX_PATH_MAX];
    snprintf(rel, sizeof rel, "%s/%s", g->title_id, row->file);
    if (net_send(rel, g->title_id) == 0) toast("Sending to %s...", net_peer()[0] ? net_peer() : "the other console");
    else toast("Could not queue the transfer");
}

/* ---- Dropbox actions of the backup list ---- */

static int cloud_allowed(void)
{
    if (g_dbx_state != DB_CONNECTED) { toast("Dropbox is not connected (see the top bar)"); return 0; }
    if (net_state() != NET_OFF) { toast("Disconnect Ad-Hoc first: Dropbox needs the Wi-Fi"); return 0; }
    if (g_dbx_busy) { toast("Dropbox is busy, try again in a moment"); return 0; }
    return 1;
}

static void cloud_refresh(void)                 /* list the Dropbox folder of the selected game */
{
    tab_t *t = &g_tabs[g_cur];
    if (!t->n || !dbx_ready()) return;
    dbx_run(OP_LIST, t->g[t->sel].title_id, "", 0);
}

/* put a downloaded archive's save back: on this console's own entry of the game, or where its kind usually lives */
static void start_restore_of(const char *zip, const char *id, const char *label)
{
    const sx_game *cur = find_game(id);
    if (cur) { job_start(J_RESTORE, cur, zip, cur->name); return; }
    sx_backup_meta m;
    if (sx_backup_read_meta(zip, &m) != SX_OK) { toast("Downloaded %s, but could not read it", label); return; }
    if (!strcmp(m.kind,"homebrew")) { toast("Create a local save or configure its Homebrew profile before restoring"); return; }
    const char *base = !strcmp(m.kind, "vita") ? SAVE_ROOTS[0] : !strcmp(m.kind, "psp") ? PSP_ROOT :
                       !strcmp(m.kind, "retroarch") ? RETROARCH_ROOT : m.base_hint;
    snprintf(g_next_job_base, sizeof g_next_job_base, "%s", base);
    job_start(J_RESTORE, NULL, zip, m.name[0] ? m.name : label);
}

static void handle_dbx_result(void)
{
    tab_t *t = &g_tabs[g_cur];
    const char *cur = t->n ? t->g[t->sel].title_id : "";
    int ok = g_dres.rc == DB_OK, cancelled = g_dres.rc == DB_ERR_CANCELLED;
    switch (g_dres.op) {
    case OP_LIST:
        if (ok) {
            free(g_cloud);
            g_cloud = g_dres.list; g_ncloud = g_dres.nlist; g_dres.list = NULL;
            snprintf(g_cloud_id, sizeof g_cloud_id, "%s", g_dres.id);
            g_cloud_state = 2;
            if (!strcmp(cur, g_dres.id)) rebuild_rows();
        } else {
            free(g_dres.list);
            g_dres.list = NULL;
            g_cloud_state = 3;
            toast("Dropbox: %s", g_dres.err[0] ? g_dres.err : "could not read the folder");
        }
        break;
    case OP_UPLOAD:
        if (ok) toast("Uploaded to Dropbox");
        else if (cancelled) toast("Upload cancelled");
        else toast("Upload failed: %s", g_dres.err);
        break;
    case OP_DOWNLOAD:
        if (ok) {
            if (t->n && !strcmp(cur, g_dres.id)) refresh_backups(&t->g[t->sel]);
            toast("Downloaded from Dropbox");
            if (g_dres.restore) start_restore_of(g_dres.path, g_dres.id, g_dres.file);
        } else if (cancelled) toast("Download cancelled");
        else toast("Download failed: %s", g_dres.err);
        break;
    case OP_DELETE:
        if (ok) toast("Deleted from Dropbox"); else toast("Delete failed: %s", g_dres.err);
        break;
    }
    /* the Dropbox side of the list has changed: read it again */
    if ((g_dres.op == OP_UPLOAD || g_dres.op == OP_DELETE || g_dres.op == OP_DOWNLOAD) && g_focus && !strcmp(cur, g_dres.id)) cloud_refresh();
}

static void handle_net_event(const net_event_t *ev)
{
    switch (ev->kind) {
    case NE_CONNECTED: toast("Connected to %s", ev->text[0] ? ev->text : "the other console"); break;
    case NE_DISCONNECTED:
        if (ev->rc == SX_OK) toast("Ad-Hoc disconnected"); else toast("Ad-Hoc connection ended: %s", ev->text);
        break;
    case NE_ERROR: toast("%s", ev->text); break;
    case NE_SENT:
        if (ev->rc == SX_OK) toast("Sent");
        else if (ev->rc == SX_ERR_BUSY) toast("The other console is busy, try again");
        else if (ev->rc == SX_ERR_REJECTED) toast("The other console declined it");
        else toast("Sending failed: %s", ev->text);
        break;
    case NE_RECEIVED: {
        const sx_game *cur = find_game(ev->id);
        const char *label = ev->text[0] ? ev->text : ev->id;
        tab_t *t = &g_tabs[g_cur];
        if (t->n && !strcmp(t->g[t->sel].title_id, ev->id)) refresh_backups(&t->g[t->sel]);
        if (!ev->restore) { toast("Received %s: saved as a backup", label); break; }
        if (g_mode == M_BUSY) { toast("Received %s: restore it from its backup list", label); break; }
        if (cur) { job_start(J_RESTORE, cur, ev->path, cur->name); break; }
        sx_backup_meta m;                               /* no save of this game here yet: use the usual place for its kind */
        if (sx_backup_read_meta(ev->path, &m) == SX_OK) {
            if (!strcmp(m.kind,"homebrew")) { toast("Create a local save or configure its Homebrew profile before restoring"); break; }
            const char *base = !strcmp(m.kind, "vita") ? SAVE_ROOTS[0] : !strcmp(m.kind, "psp") ? PSP_ROOT :
                               !strcmp(m.kind, "retroarch") ? RETROARCH_ROOT : m.base_hint;
            snprintf(g_next_job_base, sizeof g_next_job_base, "%s", base);
            job_start(J_RESTORE, NULL, ev->path, label);
        } else toast("Received %s, but could not read it", label);
        break;
    }
    }
}

static void sync_selection_view(tab_t *t)
{
    int row = (int)(t->sel / COLS);
    if (row < t->top_row) t->top_row = row;
    if (row >= t->top_row + ROWS) t->top_row = row - ROWS + 1;
}

int main(void)
{
    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir(BASE, 0777);
    g_log = fopen(LOG_PATH, "a");
    g_dbx_mtx = sceKernelCreateMutex("dropbox-progress", 0, 0, NULL);
    if (g_dbx_mtx < 0) { if (g_log) fclose(g_log); sceKernelExitProcess(1); return 1; }
    logf_("=== Save SyncAD UI-3 start ===");
    int catalog_rc=sx_hb_catalog_load("app0:homebrew-catalog.txt");
    logf_("homebrew: offline catalog rc=%d entries=%u%s",catalog_rc,(unsigned)sx_hb_catalog_count(),catalog_rc?" (using fallback rules)":"");

    vita2d_init();
    vita2d_set_clear_color(C_BG);
    g_font = vita2d_load_default_pgf();

    g_kv = sx_kv_new();
    sx_kv_load(g_kv, CONFIG_PATH);
    const char *dn = sx_kv_get(g_kv, "device.name");
    if (dn && dn[0]) snprintf(g_device, sizeof g_device, "%s", dn);
    g_my_account = current_account_id();
    logf_("device=%s my_account=%08x%08x", g_device, (unsigned)(g_my_account >> 32), (unsigned)g_my_account);

    job_start(J_SCAN, NULL, NULL, "");                  /* every start scans, with an animated progress screen */
    int first_scan = 1;

    SceCtrlData pad, prev;
    memset(&prev, 0, sizeof prev);
    uint32_t t_l = 0, t_r = 0, t_u = 0, t_d = 0;

    for (;;) {
        sceCtrlPeekBufferPositive(0, &pad, 1);
        uint32_t now = now_ms();
        unsigned pressed = pad.buttons & ~prev.buttons;
        tab_t *t = &g_tabs[g_cur];

        if (!g_dbx_started && g_mode == M_BROWSE) { g_dbx_started = 1; dbx_start(); }      /* once the saves are listed */
        if (__atomic_load_n(&g_dbx_done, __ATOMIC_ACQUIRE)) {
            sceKernelWaitThreadEnd(g_dbx_thread, NULL, NULL);
            sceKernelDeleteThread(g_dbx_thread); g_dbx_thread = -1;
            g_dbx_done = 0;
            g_dbx_busy = 0;                                 /* the result is ours now; a follow-up operation may start below */
            g_dbx_state = g_dbx_new_state;
            snprintf(g_dbx_account, sizeof g_dbx_account, "%s", g_dbx_new_account);
            snprintf(g_dbx_err, sizeof g_dbx_err, "%s", g_dbx_new_err);
            if (g_dreq.op == OP_CONNECT) {
                if (g_dbx_state == DB_CONNECTED) g_auto_pending = 1;
                if (g_dbx_state == DB_CONNECTED) { if (g_dbx_manual) toast("Dropbox connected: %s", g_dbx_account); if (g_focus) cloud_refresh(); }
                else if (g_dbx_manual || g_dbx_state == DB_AUTH_ERROR) toast("Dropbox: %s", g_dbx_err[0] ? g_dbx_err : db_state_text(g_dbx_state));
                g_dbx_manual = 0;
            } else if (g_dreq.op == OP_SYNC) {
                free(g_auto_games); g_auto_games = NULL;
                g_mode = M_BROWSE;
                toast("Sync: %u up, %u down, %u conflicts, %u failed%s", g_auto_counts[SX_AUTO_PUSHED], g_auto_counts[SX_AUTO_PULLED],
                      g_auto_counts[SX_AUTO_CONFLICT], g_auto_counts[SX_AUTO_FAILED], g_dbx_cancel ? " (cancelled)" : "");
                for (int k = 0; k < N_TABS; k++) if (g_tabs[k].stat) memset(g_tabs[k].stat, 0, g_tabs[k].n);
                if (g_auto_counts[SX_AUTO_PULLED]) job_start(J_SCAN, NULL, NULL, "");
                else if (t->n) { refresh_backups(&t->g[t->sel]); if (g_focus) cloud_refresh(); }
            } else handle_dbx_result();
        }
        if (g_auto_pending) dbx_start_sync();
        int dbx_xfer_active = g_dbx_busy && (g_dreq.op == OP_UPLOAD || g_dreq.op == OP_DOWNLOAD);
        sceKernelLockMutex(g_dbx_mtx, 1, NULL);
        net_xfer_t dxf = g_dxf;
        sceKernelUnlockMutex(g_dbx_mtx, 1);

        net_xfer_t xf;
        net_get_xfer(&xf);
        int xfer_active = xf.dir != 0;
        if (g_mode != M_BUSY && g_mode != M_AUTOSYNC) { net_event_t ev; while (net_next_event(&ev)) handle_net_event(&ev); }
        if (g_mode != M_BUSY && g_mode != M_AUTOSYNC && g_mode != M_DIALOG && g_mode != M_INCOMING &&
            net_offer_pending(g_in_id, sizeof g_in_id, &g_in_bytes, &g_in_files)) { g_prev_mode = g_mode; g_mode = M_INCOMING; }

        if (g_mode == M_BUSY) {
            uint32_t min_ms = g_job.kind == J_SCAN ? (first_scan ? MIN_SCAN_MS + 400 : MIN_SCAN_MS) : 0;
            if (g_job_done && now - g_job_start >= min_ms) { job_finish(); first_scan = 0; }
        } else if (g_mode == M_AUTOSYNC) {
            if (pressed & SCE_CTRL_CIRCLE) { __atomic_store_n(&g_dbx_cancel, 1, __ATOMIC_RELAXED); toast("Stopping auto-sync after the current safe step..."); }
        } else if (g_mode == M_DIALOG) {                                /* the system Ad-Hoc dialog is open */
            int d = net_dialog_poll();
            if (d == NET_DLG_OK) {
                g_mode = M_BROWSE;
                if (net_session_start(BACKUP_ROOT, g_device) == 0) toast("Looking for the other console...");
                else toast("Could not start the connection");
            } else if (d == NET_DLG_FAILED) { g_mode = M_BROWSE; toast("Ad-Hoc connection cancelled"); }
        } else if (g_mode == M_INCOMING) {                              /* the other console offers a backup */
            char id[SX_TITLE_LEN];
            uint64_t by;
            uint32_t fl;
            if (!net_offer_pending(id, sizeof id, &by, &fl)) { g_mode = g_prev_mode; toast("The offer expired"); }
            else if (pressed & SCE_CTRL_CROSS) { net_offer_answer(1); g_mode = g_prev_mode; }
            else if (pressed & SCE_CTRL_SQUARE) { net_offer_answer(2); g_mode = g_prev_mode; }
            else if (pressed & SCE_CTRL_CIRCLE) { net_offer_answer(3); g_mode = g_prev_mode; }
        } else if (g_mode == M_CONFIRM) {
            if (pressed & SCE_CTRL_CROSS) confirmed();
            else if (pressed & SCE_CTRL_CIRCLE) { g_send_after_backup = 0; g_upload_after_backup = 0; g_mode = g_return_mode; }
        } else if (g_mode == M_MENU) {
            if ((pressed & SCE_CTRL_UP) && g_menu_sel > 0) g_menu_sel--;
            if ((pressed & SCE_CTRL_DOWN) && g_menu_sel + 1 < g_menu_n) g_menu_sel++;
            if (pressed & SCE_CTRL_CIRCLE) g_mode = M_BROWSE;
            if (pressed & SCE_CTRL_CROSS) {
                int item = g_menu_items[g_menu_sel];
                g_mode = M_BROWSE;
                if (item == MI_RESCAN) job_start(J_SCAN, NULL, NULL, "");
                else if (item == MI_HIDE && t->n) {
                    char l1[110];
                    snprintf(l1, sizeof l1, "Hide \"%s\"?", t->g[t->sel].name);
                    ask(A_HIDE, M_BROWSE, l1, "It is not a game? It disappears from this tab (files and backups are kept).");
                } else if (item == MI_HIDDEN) { load_hidden(); g_mode = M_HIDDEN; }
                else if (item == MI_CONNECT) start_connect();
                else if (item == MI_DROPBOX) { g_dbx_manual = 1; dbx_start(); toast("Connecting to Dropbox..."); }
                else if (item == MI_DISCONNECT) { int was = net_state(); net_disconnect(); toast(was == NET_CONNECTED ? "Disconnecting..." : "Stopped looking for the other console"); }
            }
        } else if (g_mode == M_HIDDEN) {
            if (repeat(pad.buttons, SCE_CTRL_UP, now, &t_u) && g_hsel > 0) g_hsel--;
            if (repeat(pad.buttons, SCE_CTRL_DOWN, now, &t_d) && g_hsel + 1 < g_nhid) g_hsel++;
            if (pressed & SCE_CTRL_CIRCLE) g_mode = M_BROWSE;
            if ((pressed & SCE_CTRL_CROSS) && g_hsel < g_nhid) {
                sx_hb_set_hidden(g_kv, g_hid[g_hsel].id, 0);
                save_config();
                g_mode = M_BROWSE;
                job_start(J_SCAN, NULL, NULL, "");
                toast("Shown again");
            }
        } else if (xfer_active) {                                       /* a transfer is running */
            if (pressed & SCE_CTRL_CIRCLE) { net_cancel(); toast("Cancelling the transfer..."); }
            if (pressed & SCE_CTRL_START) break;
        } else if (dbx_xfer_active) {                                   /* a Dropbox upload / download is running */
            if (pressed & SCE_CTRL_CIRCLE) { __atomic_store_n(&g_dbx_cancel, 1, __ATOMIC_RELAXED); toast("Cancelling..."); }
            if (pressed & SCE_CTRL_START) break;
        } else if (g_focus && t->n) {                                   /* the backup list in the panel */
            if (pressed & SCE_CTRL_START) break;
            if (repeat(pad.buttons, SCE_CTRL_UP, now, &t_u) && g_bsel > 0) g_bsel--;
            if (repeat(pad.buttons, SCE_CTRL_DOWN, now, &t_d) && g_bsel < g_nrows) g_bsel++;
            if (pressed & SCE_CTRL_CIRCLE) g_focus = 0;
            const sx_row *row = (g_bsel >= 1 && g_bsel <= g_nrows) ? &g_rows[g_bsel - 1] : NULL;
            if (g_bsel == 0) {                                          /* "+ New backup" */
                if (pressed & SCE_CTRL_CROSS) start_backup(t);
                if (pressed & SCE_CTRL_SQUARE) send_selected(t);
                if ((pressed & SCE_CTRL_TRIANGLE) && cloud_allowed()) { g_upload_after_backup = 1; start_backup(t); }
            } else if (row) {
                char w[40], l1[110];
                fmt_when(&row->when, w, sizeof w);
                if (row->local) {                                       /* an archive on this console (maybe also in Dropbox) */
                    if (pressed & SCE_CTRL_CROSS) {
                        snprintf(g_conf_file, sizeof g_conf_file, "%s", row->file);
                        snprintf(l1, sizeof l1, "Restore the backup from %s?", w);
                        ask(A_RESTORE, M_BROWSE, l1, "The current save is backed up first (auto), so you can undo this.");
                    }
                    if (pressed & SCE_CTRL_SQUARE) send_selected(t);
                    if (pressed & SCE_CTRL_TRIANGLE) {
                        snprintf(g_conf_file, sizeof g_conf_file, "%s", row->file);
                        snprintf(l1, sizeof l1, "Delete the backup from %s?", w);
                        ask(A_DELETE, M_BROWSE, l1, row->cloud ? "Only the copy on this console: the one in Dropbox stays." : "This cannot be undone.");
                    }
                    if ((pressed & SCE_CTRL_LTRIGGER) && !row->cloud && cloud_allowed()) {
                        if (dbx_run(OP_UPLOAD, t->g[t->sel].title_id, row->file, 0) == 0) toast("Uploading to Dropbox...");
                    }
                } else {                                                // only in Dropbox
                    if (pressed & SCE_CTRL_CROSS) {
                        if (cloud_allowed()) {
                            snprintf(g_conf_file, sizeof g_conf_file, "%s", row->file);
                            snprintf(l1, sizeof l1, "Download and restore the backup from %s?", w);
                            ask(A_DL_RESTORE, M_BROWSE, l1, "The current save is backed up first (auto), so you can undo this.");
                        }
                    }
                    if ((pressed & SCE_CTRL_SQUARE) && cloud_allowed()) {
                        if (dbx_run(OP_DOWNLOAD, t->g[t->sel].title_id, row->file, 0) == 0) toast("Downloading from Dropbox...");
                    }
                }
                if ((pressed & SCE_CTRL_RTRIGGER) && row->cloud && cloud_allowed()) {
                    snprintf(g_conf_file, sizeof g_conf_file, "%s", row->file);
                    snprintf(l1, sizeof l1, "Delete the backup from %s from Dropbox?", w);
                    ask(A_DELETE_CLOUD, M_BROWSE, l1, row->local ? "Only the Dropbox copy: the one on this console stays." : "This cannot be undone.");
                }
            }
        } else {
            if (pressed & SCE_CTRL_START) break;
            if (pressed & SCE_CTRL_SELECT) open_menu();
            int old_cur = g_cur;
            if (pressed & SCE_CTRL_LTRIGGER) g_cur = (g_cur + N_TABS - 1) % N_TABS;
            if (pressed & SCE_CTRL_RTRIGGER) g_cur = (g_cur + 1) % N_TABS;
            t = &g_tabs[g_cur];
            if (g_cur != old_cur) g_hl_init = 0;
            if (t->n) {
                size_t old_sel = t->sel;
                if (repeat(pad.buttons, SCE_CTRL_LEFT, now, &t_l) && t->sel > 0) t->sel--;
                if (repeat(pad.buttons, SCE_CTRL_RIGHT, now, &t_r) && t->sel + 1 < t->n) t->sel++;
                if (repeat(pad.buttons, SCE_CTRL_UP, now, &t_u) && t->sel >= COLS) t->sel -= COLS;
                if (repeat(pad.buttons, SCE_CTRL_DOWN, now, &t_d)) {
                    if (t->sel + COLS < t->n) t->sel += COLS;
                    else if (t->sel / COLS < (t->n - 1) / COLS) t->sel = t->n - 1;
                }
                if (pressed & SCE_CTRL_SQUARE) toggle_mark(&t->g[t->sel]);
                if (pressed & SCE_CTRL_CROSS) { g_focus = 1; g_bsel = 0; cloud_refresh(); }
                sync_selection_view(t);
                if (t->sel != old_sel || (g_cur != old_cur)) refresh_backups(&t->g[t->sel]);
            }
        }
        prev = pad;

        t = &g_tabs[g_cur];
        vita2d_start_drawing();
        vita2d_clear_screen();
        if (g_mode == M_BUSY && g_job.kind == J_SCAN) {
            draw_scan_screen();
        } else {
            if (g_mode == M_HIDDEN) {
                draw_top();
                draw_hidden_screen();
            } else if (t->n) {
                draw_grid(t);
                draw_top();
                draw_panel(t);
                draw_scrollbar(t);
            } else {
                draw_top();
                text(40, 150, C_WARN, 1.0f, t->rc != SX_OK ? "Cannot read this save location" : "Nothing here");
                text(40, 184, C_MUT, 0.85f, t->empty_hint);
            }
            draw_footer();
            if (g_mode == M_BUSY) draw_busy_overlay();
            if (g_mode == M_AUTOSYNC) {
                vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(0, 0, 0, 175));
                draw_card(180, 190, 600, 160, C_PANEL2);
                text(204, 228, C_TXT, 1.0f, "Auto-sync marked games (Dropbox)");
                text_fit(204, 270, C_MUT, 0.85f, dxf.name, 550);
                sx_draw_hint(g_font,204,325,C_MUT,0.8f,550,"{circle} stop after the current safe step");
            }
            if (g_mode == M_CONFIRM) draw_confirm();
            if (g_mode == M_MENU) draw_menu();
            if (g_mode == M_INCOMING) draw_incoming();
            if (xfer_active && g_mode != M_INCOMING && g_mode != M_BUSY) draw_xfer(&xf);
            else if (dbx_xfer_active && g_mode != M_INCOMING && g_mode != M_BUSY) draw_xfer(&dxf);
        }
        vita2d_end_drawing();
        vita2d_common_dialog_update();                      /* lets the system draw its Ad-Hoc dialog over our frame */
        vita2d_swap_buffers();
    }

    net_shutdown();
    if (g_dbx_thread >= 0) {
        __atomic_store_n(&g_dbx_cancel, 1, __ATOMIC_RELAXED);
        sceKernelWaitThreadEnd(g_dbx_thread, NULL, NULL);
        sceKernelDeleteThread(g_dbx_thread);
    }
    db_free(g_db); vc_term();
    sceKernelDeleteMutex(g_dbx_mtx);
    sx_kv_free(g_kv);
    sx_hb_catalog_free();
    for (int i = 0; i < N_TABS; i++) tab_reset(&g_tabs[i]);
    free(g_bk); free(g_hid);
    if (g_log) fclose(g_log);
    vita2d_fini();
    sceKernelExitProcess(0);
    return 0;
}
