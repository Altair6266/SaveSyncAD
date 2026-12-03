// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Ad-Hoc session for the app: connecting through the system dialog, one worker
 * thread that runs the session (core/session.h), a queue of archives to send,
 * incoming offers that wait for the user's answer, and events for the UI.
 *
 * The UI thread only calls the functions below; everything shared is locked.
 * What travels is a backup archive: <backup_root>/<ID>/<date>.zip. The
 * receiver keeps it in its own backups folder and (if asked) restores it.
 */
#ifndef APP_NET_H
#define APP_NET_H
#include <stddef.h>
#include <stdint.h>
#include "../src/core/proto.h"

enum { NET_OFF = 0, NET_DIALOG, NET_CONNECTING, NET_CONNECTED };
enum { NET_DLG_RUNNING = 1, NET_DLG_OK = 2, NET_DLG_FAILED = 3 };   /* the same values as SXA_DLG_* */

typedef struct {
    int dir;                       /* 0 nothing, 1 sending, 2 receiving */
    char name[96];
    uint64_t done, total;
    uint32_t since_ms;
} net_xfer_t;

enum { NE_NONE = 0, NE_CONNECTED, NE_DISCONNECTED, NE_SENT, NE_RECEIVED, NE_ERROR };
typedef struct {
    int kind;
    int rc;                        /* SX_OK or an SX_ERR_* */
    int restore;                   /* NE_RECEIVED: the user asked to restore it */
    char id[SX_TITLE_LEN];
    char path[SX_PATH_MAX * 2];    /* NE_RECEIVED: where the archive was stored */
    char text[120];
} net_event_t;

typedef void (*net_log_fn)(const char *fmt, ...);

int net_init(const char *adhoc_id, net_log_fn log);     /* once: modules, network stack. 0 ok */
int net_dialog_begin(void);                              /* the system Ad-Hoc dialog; 0 ok */
int net_dialog_poll(void);                               /* NET_DLG_*; call once per rendered frame */
int net_session_start(const char *backup_root, const char *device);   /* after the dialog said OK */
void net_disconnect(void);                               /* ends the session (or stops looking for the peer) */
void net_cancel(void);                                   /* aborts the running transfer; this ends the session */
int net_state(void);
const char *net_peer(void);
void net_get_xfer(net_xfer_t *x);

/* Queue the archive <backup_root>/<zip_rel> ("PCSB00079/20260711-025241.zip") for sending. 0 ok, -1 not connected / queue full. */
int net_send(const char *zip_rel, const char *title_id);

/* An incoming archive waits for an answer (about 25 s, then it is declined). */
int net_offer_pending(char *id, size_t cap, uint64_t *bytes, uint32_t *files);
void net_offer_answer(int answer);                       /* 1 receive and restore, 2 receive only, 3 decline */

int net_next_event(net_event_t *e);                      /* 1 if an event was returned */
void net_shutdown(void);
#endif
