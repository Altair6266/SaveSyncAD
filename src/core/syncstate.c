// SPDX-License-Identifier: GPL-3.0-or-later
#include "syncstate.h"
#include <string.h>

static int same(const sx_ver *a, const sx_ver *b)
{
    return a && b && a->present && b->present && memcmp(a->hash, b->hash, 32) == 0;
}

sx_status sx_sync_status(const sx_ver *local, const sx_ver *remote, const sx_ver *base)
{
    int l = local && local->present, r = remote && remote->present;
    if (!l && !r) return SX_ST_NONE;
    if (l && !r) return SX_ST_LOCAL_ONLY;
    if (!l && r) return SX_ST_CLOUD_ONLY;
    if (same(local, remote)) return SX_ST_SYNCED;
    if (same(local, base)) return SX_ST_DOWNLOAD;  /* we did not change, they did */
    if (same(remote, base)) return SX_ST_UPLOAD;   /* they did not change, we did */
    return SX_ST_CONFLICT;                          /* both changed, or no base */
}

const char *sx_status_name(sx_status st)
{
    switch (st) {
    case SX_ST_NONE: return "None";
    case SX_ST_SYNCED: return "Synced";
    case SX_ST_UPLOAD: return "Upload";
    case SX_ST_DOWNLOAD: return "Download";
    case SX_ST_CONFLICT: return "Conflict";
    case SX_ST_LOCAL_ONLY: return "Not uploaded";
    case SX_ST_CLOUD_ONLY: return "Cloud only";
    }
    return "?";
}

sx_action sx_auto_action(sx_status st, int pull_cloud_only)
{
    switch (st) {
    case SX_ST_UPLOAD:
    case SX_ST_LOCAL_ONLY: return SX_ACT_PUSH;
    case SX_ST_DOWNLOAD: return SX_ACT_PULL;
    case SX_ST_CLOUD_ONLY: return pull_cloud_only ? SX_ACT_PULL : SX_ACT_NONE;
    default: return SX_ACT_NONE;
    }
}
