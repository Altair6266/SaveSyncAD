// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Vita Ad-Hoc backend: system NetCheck dialog + PTP stream, exposed as an
 * sx_transport. Every call and sequence here was exercised on two real
 * consoles by probe/ (build 5): dialog CONN -> peer list -> PtpListen/Accept
 * on the console with the lower MAC, PtpOpen/Connect on the other.
 */
#ifndef SXA_ADHOC_PTP_H
#define SXA_ADHOC_PTP_H
#include "../core/transport.h"

typedef void (*sxa_log_fn)(const char *fmt, ...);

enum { SXA_DLG_RUNNING = 1, SXA_DLG_OK = 2, SXA_DLG_FAILED = 3 };
enum { SXA_OK = 0, SXA_ERR_INIT = -1, SXA_ERR_DIALOG = -2, SXA_ERR_NOPEER = -3,
       SXA_ERR_PTP = -4, SXA_ERR_CANCEL = -5, SXA_ERR_NOMEM = -6 };

/* Once at start. adhoc_id: exactly 9 chars, same on both consoles (use the
 * app's title id). Loads modules, inits the net stack and the Ad-Hoc library,
 * and configures the system dialogs. log may be NULL. */
int  sxa_init(const char *adhoc_id, sxa_log_fn log);

/* Open the system "connect" dialog. The caller must keep rendering frames
 * (vita2d_common_dialog_update each frame) and call sxa_dialog_poll once per
 * frame until it stops returning SXA_DLG_RUNNING. */
int  sxa_dialog_begin(void);
int  sxa_dialog_poll(void);

/* After the dialog said OK. BLOCKS (call from a worker thread): finds the
 * other console, opens the PTP stream. *listener = 1 if this console is the
 * lower-MAC one (the roles are only for connection set-up; any side may
 * send or receive). Free the result with sx_transport_free(). */
int  sxa_connect(sx_transport **out, int *listener, volatile int *cancel);

void sxa_shutdown(void);
/* After a session: leave the Ad-Hoc network and get ready for a new sxa_dialog_begin() without restarting
 * the app (adhocctl is terminated, the Ad-Hoc library re-initialised). UNVERIFIED on hardware. */
void sxa_leave(void);

/* The other console's user name (its Ad-Hoc nickname), valid after sxa_connect(); "" if unknown. */
const char *sxa_peer_name(void);

/* How the transport asks "is there data?": 0 = non-blocking PtpRecv (default),
 * 1 = sceNetAdhocGetPtpStat. Call before sxa_connect(). See adhoc_ptp.c. */
void sxa_set_poll_mode(int mode);
int sxa_get_poll_mode(void);

/* Diagnostics for hardware tests: what the transport is doing right now
 * ("idle", "poll", "recv", "send") and how many calls it has made. */
const char *sxa_debug_where(void);
void sxa_debug_counters(unsigned *polls, unsigned *sends, unsigned *recvs, int *last_poll_rc);

#endif
