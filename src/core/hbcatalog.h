// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SX_HBCATALOG_H
#define SX_HBCATALOG_H
#include <stddef.h>
/* A local release asset, never a URL. Load once before starting scan threads.
 * Invalid/missing files leave the previous valid catalog (or empty fallback) intact. */
int sx_hb_catalog_load(const char *path);
int sx_hb_catalog_type(const char *id); /* 0 unknown, 1 game, 2 port, 4 utility, 5 emulator */
size_t sx_hb_catalog_count(void);
void sx_hb_catalog_free(void);
#endif
