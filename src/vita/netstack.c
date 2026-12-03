// SPDX-License-Identifier: GPL-3.0-or-later
#include "netstack.h"

#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/sysmodule.h>

static char g_net_memory[1024 * 1024];
static int g_up;
#define LOG(...) do { if (log) log(__VA_ARGS__); } while (0)

int sx_netstack_init(sx_net_log_fn log)
{
    if (g_up) return 0;
    int rc = sceSysmoduleLoadModule(SCE_SYSMODULE_NET);
    LOG("sysmodule NET -> 0x%08x", (unsigned)rc);
    if (rc < 0) return -1;
    SceNetInitParam p;
    p.memory = g_net_memory;
    p.size = sizeof g_net_memory;
    p.flags = 0;
    rc = sceNetInit(&p);
    LOG("sceNetInit -> 0x%08x", (unsigned)rc);
    if (rc < 0) return -1;
    rc = sceNetCtlInit();
    LOG("sceNetCtlInit -> 0x%08x", (unsigned)rc);
    g_up = 1;
    return 0;
}

int sx_wifi_state(void)
{
    int st = -1;
    if (sceNetCtlInetGetState(&st) < 0) return -1;
    return st;
}
