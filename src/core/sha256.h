// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SX_SHA256_H
#define SX_SHA256_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t h[8];
    uint64_t len;
    uint8_t buf[64];
    size_t n;
} sx_sha256;

void sx_sha256_init(sx_sha256 *c);
void sx_sha256_update(sx_sha256 *c, const void *data, size_t len);
void sx_sha256_final(sx_sha256 *c, uint8_t out[32]);

#endif
