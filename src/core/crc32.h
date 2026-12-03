// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SX_CRC32_H
#define SX_CRC32_H
#include <stddef.h>
#include <stdint.h>
uint32_t sx_crc32(uint32_t crc, const void *data, size_t len);
#endif
