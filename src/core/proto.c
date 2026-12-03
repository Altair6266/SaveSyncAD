// SPDX-License-Identifier: GPL-3.0-or-later
#include "proto.h"
#include "crc32.h"
#include <string.h>

int sx_write_frame(sx_transport *t, uint8_t type, const void *payload, uint32_t len)
{
    uint8_t hdr[9], tail[4];
    if (len > SX_MAX_PAYLOAD) return SX_ERR_LIMIT;
    sx_put32(hdr, SX_MAGIC);
    hdr[4] = type;
    sx_put32(hdr + 5, len);
    sx_put32(tail, len ? sx_crc32(0, payload, len) : 0);
    if (t->send(t, hdr, sizeof hdr)) return SX_ERR_IO;
    if (len && t->send(t, payload, len)) return SX_ERR_IO;
    if (t->send(t, tail, sizeof tail)) return SX_ERR_IO;
    return SX_OK;
}

int sx_read_frame(sx_transport *t, uint8_t *type, void *buf, uint32_t *len)
{
    uint8_t hdr[9], tail[4];
    if (t->recv(t, hdr, sizeof hdr)) return SX_ERR_IO;
    if (sx_get32(hdr) != SX_MAGIC) return SX_ERR_PROTO;
    uint32_t n = sx_get32(hdr + 5);
    if (n > SX_MAX_PAYLOAD) return SX_ERR_PROTO;
    if (n && t->recv(t, buf, n)) return SX_ERR_IO;
    if (t->recv(t, tail, sizeof tail)) return SX_ERR_IO;
    if (sx_get32(tail) != (n ? sx_crc32(0, buf, n) : 0)) return SX_ERR_CRC;
    *type = hdr[4];
    *len = n;
    return SX_OK;
}

/*
 * Peer-supplied paths are untrusted. Accept only plain relative paths made
 * of non-empty components, using '/' as separator. Reject absolute paths,
 * "." and "..", backslashes, and ':' (so "ux0:/..." style device prefixes
 * cannot escape the staging directory on the Vita).
 */
int sx_path_ok(const char *p, size_t len)
{
    if (len == 0 || len >= SX_PATH_MAX) return 0;
    if (strlen(p) != len) return 0; /* embedded NUL */
    if (p[0] == '/') return 0;
    size_t start = 0;
    for (size_t i = 0; i <= len; i++) {
        if (i < len) {
            unsigned char c = (unsigned char)p[i];
            if (c < 0x20 || c == '\\' || c == ':') return 0;
        }
        if (i == len || p[i] == '/') {
            size_t clen = i - start;
            if (clen == 0) return 0;
            if (clen == 1 && p[start] == '.') return 0;
            if (clen == 2 && p[start] == '.' && p[start + 1] == '.') return 0;
            start = i + 1;
        }
    }
    return 1;
}
