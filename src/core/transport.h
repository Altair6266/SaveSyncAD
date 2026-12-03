// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Transport abstraction: a reliable, ordered byte stream.
 *
 * Backends: Wi-Fi (TCP sockets) and Ad-Hoc (PTP). The protocol layer only
 * sees this interface, so the user can pick the medium without any other
 * code changing.
 */
#ifndef SX_TRANSPORT_H
#define SX_TRANSPORT_H
#include <stddef.h>

typedef struct sx_transport sx_transport;

struct sx_transport {
    /* Both return 0 on success (ALL bytes transferred), -1 on error/EOF. */
    int (*send)(sx_transport *t, const void *buf, size_t len);
    int (*recv)(sx_transport *t, void *buf, size_t len);
    void (*close)(sx_transport *t);
    void *ctx;
    /* Optional but required by sessions: 1 = data can be read now, 0 = timeout,
     * -1 = error/closed. Must first flush anything buffered for sending. */
    int (*poll)(sx_transport *t, int timeout_ms);
    /* Optional: push out anything buffered for sending. */
    int (*flush)(sx_transport *t);
};

/* Stream transport over a connected POSIX socket fd (TCP, socketpair...).
 * Takes ownership of fd; close() closes it. Returns NULL on OOM. */
sx_transport *sx_transport_fd_new(int fd);
void sx_transport_free(sx_transport *t); /* closes (if open) and frees */

#endif
