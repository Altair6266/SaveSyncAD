// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * The console's network stack (sceNet + sceNetCtl), started once and shared by Ad-Hoc and by the Dropbox
 * client. Calling it again is harmless.
 */
#ifndef SX_NETSTACK_H
#define SX_NETSTACK_H

typedef void (*sx_net_log_fn)(const char *fmt, ...);

int sx_netstack_init(sx_net_log_fn log);   /* 0 ok */
int sx_wifi_state(void);                   /* sceNetCtl state, 3 = connected to a router; -1 if unknown */

#endif
