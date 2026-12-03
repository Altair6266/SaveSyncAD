// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Wire protocol (all integers little-endian).
 *
 * Frame:  u32 magic "SXF1" | u8 type | u32 len | payload[len] | u32 crc32(payload)
 *
 * Session:
 *   sender  -> HELLO{u16 ver}          receiver -> HELLO{u16 ver}
 *   sender  -> OFFER{title[16], u32 files, u64 bytes}
 *   receiver-> ACCEPT{u8 yes}
 *   per file: FILE{u16 plen, path, u64 size, sha256[32]}, DATA*, FILE_END
 *   sender  -> DONE
 *   receiver-> RESULT{u8 ok}      (or ERROR{i32 code, text} at any time)
 */
#ifndef SX_PROTO_H
#define SX_PROTO_H
#include <stdint.h>
#include "transport.h"

#define SX_MAGIC        0x31465853u /* "SXF1" little-endian */
#define SX_VERSION      1
#define SX_MAX_PAYLOAD  65536u
#define SX_CHUNK        32768u
#define SX_TITLE_LEN    16
#define SX_PATH_MAX     512
#define SX_MAX_FILES    4096
#define SX_MAX_DEPTH    16

enum {
    SX_OK = 0,
    SX_ERR_IO = -1,       /* transport failure / peer vanished */
    SX_ERR_PROTO = -2,    /* malformed or unexpected frame */
    SX_ERR_CRC = -3,      /* frame checksum mismatch */
    SX_ERR_PEER = -4,     /* peer reported an error */
    SX_ERR_REJECTED = -5, /* receiver declined the offer */
    SX_ERR_CANCEL = -6,   /* cancelled locally */
    SX_ERR_FS = -7,       /* local filesystem error */
    SX_ERR_HASH = -8,     /* file hash mismatch */
    SX_ERR_LIMIT = -9,    /* size / count limit exceeded */
    SX_ERR_PATH = -10,    /* unsafe path from peer */
    SX_ERR_NOMEM = -11,
    SX_ERR_BUSY = -12,    /* peer is busy / simultaneous offer lost */
    SX_ERR_NOTFOUND = -13,/* peer does not have that title */
    SX_ERR_ARCHIVE = -14  /* damaged / unsupported / hostile archive */
};

enum {
    SX_T_HELLO = 1, SX_T_OFFER, SX_T_ACCEPT, SX_T_FILE,
    SX_T_DATA, SX_T_FILE_END, SX_T_DONE, SX_T_ERROR, SX_T_RESULT,
    SX_T_PULL_REQ,   /* 10: ask the peer to send a title (payload: title[16]) */
    SX_T_MANIFEST,   /* 11: u8 want_reply, u32 n, n * entry(68 bytes) */
    SX_T_BUSY,       /* 12: u8 reason (1 busy, 2 not found) */
    SX_T_BYE         /* 13: end of session */
};

static inline void sx_put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void sx_put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static inline void sx_put64(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static inline uint16_t sx_get16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static inline uint32_t sx_get32(const uint8_t *p) { uint32_t v = 0; for (int i = 3; i >= 0; i--) v = v << 8 | p[i]; return v; }
static inline uint64_t sx_get64(const uint8_t *p) { uint64_t v = 0; for (int i = 7; i >= 0; i--) v = v << 8 | p[i]; return v; }

int sx_write_frame(sx_transport *t, uint8_t type, const void *payload, uint32_t len);
/* buf must hold SX_MAX_PAYLOAD bytes. */
int sx_read_frame(sx_transport *t, uint8_t *type, void *buf, uint32_t *len);

/* Validates a relative path received from a peer (see proto.c). */
int sx_path_ok(const char *p, size_t len);

#endif
