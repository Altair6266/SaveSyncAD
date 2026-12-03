// SPDX-License-Identifier: GPL-3.0-or-later
#include "transport.h"
#include <errno.h>
#include <stdint.h>
#include <poll.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

typedef struct { int fd; } fd_ctx;

static int fd_send(sx_transport *t, const void *buf, size_t len)
{
    fd_ctx *c = t->ctx;
    const uint8_t *p = buf;
    if (c->fd < 0) return -1;
    while (len) {
        ssize_t n = send(c->fd, p, len, MSG_NOSIGNAL);
        if (n < 0) { if (errno == EINTR) continue; return -1; }
        if (n == 0) return -1;
        p += n; len -= (size_t)n;
    }
    return 0;
}

static int fd_recv(sx_transport *t, void *buf, size_t len)
{
    fd_ctx *c = t->ctx;
    uint8_t *p = buf;
    if (c->fd < 0) return -1;
    while (len) {
        ssize_t n = recv(c->fd, p, len, 0);
        if (n < 0) { if (errno == EINTR) continue; return -1; }
        if (n == 0) return -1; /* peer closed */
        p += n; len -= (size_t)n;
    }
    return 0;
}

static int fd_poll(sx_transport *t, int timeout_ms)
{
    fd_ctx *c = t->ctx;
    struct pollfd p = { c->fd, POLLIN, 0 };
    if (c->fd < 0) return -1;
    for (;;) {
        int rc = poll(&p, 1, timeout_ms);
        if (rc < 0) { if (errno == EINTR) continue; return -1; }
        return rc > 0 ? 1 : 0; /* closed/error also reports readable: the next recv() fails */
    }
}

static void fd_close(sx_transport *t)
{
    fd_ctx *c = t->ctx;
    if (c->fd >= 0) { close(c->fd); c->fd = -1; }
}

sx_transport *sx_transport_fd_new(int fd)
{
    sx_transport *t = calloc(1, sizeof *t);
    fd_ctx *c = calloc(1, sizeof *c);
    if (!t || !c) { free(t); free(c); return NULL; }
    c->fd = fd;
    t->send = fd_send; t->recv = fd_recv; t->close = fd_close; t->ctx = c; t->poll = fd_poll;
    return t;
}
