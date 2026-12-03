// SPDX-License-Identifier: GPL-3.0-or-later
#include "session.h"
#include <stdlib.h>
#include <string.h>

#define CANCELLED(s) ((s)->cancel && *(s)->cancel)
#define DEFAULT_MAX_TOTAL (64u * 1024 * 1024)
#define ENTRY_SIZE 68

struct sx_session {
    sx_transport *t;
    int primary;
    sx_session_cb cb;
    volatile int *cancel;
    uint8_t *buf;                   /* SX_MAX_PAYLOAD */
    int closed;
    int pending_pull;               /* a PULL_REQ that arrived while we were busy */
    char pending_title[SX_TITLE_LEN];
    int pulling;                    /* our own PULL is waiting for the peer's offer */
    sx_cmd pull_cmd;
};

sx_session *sx_session_new(sx_transport *t, int primary, const sx_session_cb *cb, volatile int *cancel)
{
    sx_session *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->buf = malloc(SX_MAX_PAYLOAD);
    if (!s->buf) { free(s); return NULL; }
    s->t = t; s->primary = primary ? 1 : 0; s->cb = *cb; s->cancel = cancel;
    return s;
}

void sx_session_free(sx_session *s) { if (s) { free(s->buf); free(s); } }

static void done(sx_session *s, const sx_cmd *c, int rc)
{
    if (s->cb.on_command_done) s->cb.on_command_done(c, rc, s->cb.user);
}

static void send_busy(sx_session *s, uint8_t reason) { sx_write_frame(s->t, SX_T_BUSY, &reason, 1); }

/* Errors that leave the stream in an unknown state end the session. */
static int is_fatal(int rc)
{
    return !(rc == SX_OK || rc == SX_ERR_REJECTED || rc == SX_ERR_BUSY || rc == SX_ERR_NOTFOUND);
}

int sx_session_hello(sx_session *s)
{
    uint8_t h[3], type;
    uint32_t len;
    sx_put16(h, SX_VERSION);
    h[2] = (uint8_t)s->primary;
    int rc = sx_write_frame(s->t, SX_T_HELLO, h, 3);
    if (rc) return rc;
    rc = sx_read_frame(s->t, &type, s->buf, &len);
    if (rc) return rc;
    if (type != SX_T_HELLO || len != 3 || sx_get16(s->buf) != SX_VERSION) return SX_ERR_PROTO;
    if ((s->buf[2] != 0) == s->primary) return SX_ERR_PROTO; /* exactly one side must be primary */
    return SX_OK;
}

/* ---------- manifests ---------- */

static int send_manifest(sx_session *s, int want_reply)
{
    sx_manifest_entry *e = calloc(SX_MANIFEST_MAX, sizeof *e);
    size_t n = 0;
    if (!e) return SX_ERR_NOMEM;
    if (s->cb.get_manifest) n = s->cb.get_manifest(e, SX_MANIFEST_MAX, s->cb.user);
    if (n > SX_MANIFEST_MAX) n = SX_MANIFEST_MAX;
    uint8_t *p = malloc(5 + n * ENTRY_SIZE);
    if (!p) { free(e); return SX_ERR_NOMEM; }
    p[0] = (uint8_t)(want_reply ? 1 : 0);
    sx_put32(p + 1, (uint32_t)n);
    for (size_t i = 0; i < n; i++) {
        uint8_t *q = p + 5 + i * ENTRY_SIZE;
        memset(q, 0, SX_TITLE_LEN);
        memcpy(q, e[i].title_id, strnlen(e[i].title_id, SX_TITLE_LEN - 1));
        memcpy(q + 16, e[i].hash, 32);
        sx_put64(q + 48, (uint64_t)e[i].mtime);
        sx_put64(q + 56, e[i].bytes);
        sx_put32(q + 64, e[i].files);
    }
    int rc = sx_write_frame(s->t, SX_T_MANIFEST, p, (uint32_t)(5 + n * ENTRY_SIZE));
    free(p); free(e);
    return rc;
}

static int handle_manifest(sx_session *s, const uint8_t *p, uint32_t len)
{
    if (len < 5) return SX_ERR_PROTO;
    uint32_t n = sx_get32(p + 1);
    if (n > SX_MANIFEST_MAX || len != 5 + n * ENTRY_SIZE) return SX_ERR_PROTO;
    sx_manifest_entry *e = calloc(n ? n : 1, sizeof *e);
    if (!e) return SX_ERR_NOMEM;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *q = p + 5 + (size_t)i * ENTRY_SIZE;
        memcpy(e[i].title_id, q, SX_TITLE_LEN);
        e[i].title_id[SX_TITLE_LEN - 1] = 0;
        memcpy(e[i].hash, q + 16, 32);
        e[i].mtime = (int64_t)sx_get64(q + 48);
        e[i].bytes = sx_get64(q + 56);
        e[i].files = sx_get32(q + 64);
    }
    if (s->cb.on_manifest) s->cb.on_manifest(e, n, s->cb.user);
    free(e);
    return p[0] ? send_manifest(s, 0) : SX_OK;
}

/* ---------- receiving a transfer ---------- */

static int process_offer(sx_session *s, const uint8_t *payload, uint32_t len)
{
    sx_offer o;
    char staging[SX_PATH_MAX * 2];
    uint8_t yes = 0;
    staging[0] = 0;
    uint64_t max = s->cb.max_total ? s->cb.max_total : DEFAULT_MAX_TOTAL;
    int rc = sx_offer_parse(payload, len, max, &o);
    if (rc == SX_ERR_PROTO) return rc;
    if (rc == SX_OK && s->cb.on_offer && s->cb.on_offer(&o, staging, sizeof staging, s->cb.user) && staging[0])
        yes = 1;
    if ((rc = sx_write_frame(s->t, SX_T_ACCEPT, &yes, 1))) return rc;
    if (!yes) return SX_OK; /* declined (or too large): the session goes on */

    rc = sx_recv_stream(s->t, staging, &o, s->cb.on_progress, s->cb.user, s->cancel);
    if (s->cb.on_received) s->cb.on_received(&o, staging, rc, s->cb.user);
    if (s->pulling && strcmp(s->pull_cmd.title_id, o.title_id) == 0) {
        s->pulling = 0;
        done(s, &s->pull_cmd, rc);
    }
    return is_fatal(rc) ? rc : SX_OK;
}

/* ---------- sending a transfer ---------- */

/* *fatal is set when the stream can no longer be trusted. */
static int do_push(sx_session *s, const char *title, const char *dir, const char *member, int *fatal)
{
    int rc;
    *fatal = 0;
    const char *mem[1] = { member };
    sx_plan *plan = (member && member[0]) ? sx_plan_new_members(dir, mem, 1, &rc) : sx_plan_new(dir, &rc);
    if (!plan) return rc;                       /* nothing was sent */
    if ((rc = sx_plan_send_offer(s->t, plan, title))) { *fatal = 1; sx_plan_free(plan); return rc; }

    for (;;) {                                  /* wait for the answer */
        uint8_t type;
        uint32_t len;
        if (CANCELLED(s)) { rc = SX_ERR_CANCEL; *fatal = 1; break; }
        if ((rc = sx_read_frame(s->t, &type, s->buf, &len))) { *fatal = 1; break; }
        if (type == SX_T_ACCEPT) {
            if (len != 1) { rc = SX_ERR_PROTO; *fatal = 1; break; }
            if (!s->buf[0]) { rc = SX_ERR_REJECTED; break; }
            rc = sx_plan_stream(s->t, dir, plan, s->cb.on_progress, s->cb.user, s->cancel);
            *fatal = is_fatal(rc);
            break;
        } else if (type == SX_T_BUSY) {
            rc = SX_ERR_BUSY;
            break;
        } else if (type == SX_T_OFFER) {
            if (s->primary) continue;           /* the primary's offer wins: ignore theirs */
            /* we lost the tie: drop our offer, serve theirs */
            int r2 = process_offer(s, s->buf, len);
            rc = SX_ERR_BUSY;
            if (r2 != SX_OK) { rc = r2; *fatal = 1; }
            break;
        } else if (type == SX_T_PULL_REQ) {
            if (len != SX_TITLE_LEN || !sx_title_ok((const char *)s->buf)) { rc = SX_ERR_PROTO; *fatal = 1; break; }
            if (s->pending_pull) send_busy(s, 1);
            else { s->pending_pull = 1; memcpy(s->pending_title, s->buf, SX_TITLE_LEN); }
        } else if (type == SX_T_MANIFEST) {
            if ((rc = handle_manifest(s, s->buf, len))) { *fatal = 1; break; }
        } else if (type == SX_T_BYE) {
            s->closed = 1; rc = SX_ERR_IO; *fatal = 1; break;
        } else if (type == SX_T_ERROR) {
            rc = SX_ERR_PEER; *fatal = 1; break;
        } else { rc = SX_ERR_PROTO; *fatal = 1; break; }
    }
    sx_plan_free(plan);
    return rc;
}

static int serve_pull(sx_session *s, const char *title)
{
    char dir[SX_PATH_MAX * 2];
    int fatal;
    if (!s->cb.resolve_title || s->cb.resolve_title(title, dir, sizeof dir, s->cb.user) != 0) {
        send_busy(s, 2);
        return SX_OK;
    }
    int rc = do_push(s, title, dir, NULL, &fatal);
    return fatal ? rc : SX_OK;
}

/* ---------- the loop ---------- */

static int handle_incoming(sx_session *s)
{
    uint8_t type;
    uint32_t len;
    int rc = sx_read_frame(s->t, &type, s->buf, &len);
    if (rc) return rc;
    switch (type) {
    case SX_T_OFFER: return process_offer(s, s->buf, len);
    case SX_T_PULL_REQ:
        if (len != SX_TITLE_LEN || !sx_title_ok((const char *)s->buf)) return SX_ERR_PROTO;
        { char title[SX_TITLE_LEN]; memcpy(title, s->buf, SX_TITLE_LEN); return serve_pull(s, title); }
    case SX_T_MANIFEST: return handle_manifest(s, s->buf, len);
    case SX_T_BUSY:
        if (s->pulling) {
            s->pulling = 0;
            done(s, &s->pull_cmd, (len == 1 && s->buf[0] == 2) ? SX_ERR_NOTFOUND : SX_ERR_BUSY);
        }
        return SX_OK;
    case SX_T_BYE: s->closed = 1; return 1;
    case SX_T_ERROR: return SX_OK; /* stale note about an abandoned transfer */
    default: return SX_ERR_PROTO;
    }
}

static int run_command(sx_session *s, const sx_cmd *c)
{
    int rc, fatal = 0;
    switch (c->type) {
    case SX_CMD_PUSH:
        rc = do_push(s, c->title_id, c->dir, c->member, &fatal);
        done(s, c, rc);
        return fatal ? rc : SX_OK;
    case SX_CMD_PULL:
        if (s->pulling || !sx_title_ok(c->title_id)) { done(s, c, s->pulling ? SX_ERR_BUSY : SX_ERR_PROTO); return SX_OK; }
        {
            uint8_t t16[SX_TITLE_LEN] = {0};
            memcpy(t16, c->title_id, strnlen(c->title_id, SX_TITLE_LEN - 1));
            rc = sx_write_frame(s->t, SX_T_PULL_REQ, t16, SX_TITLE_LEN);
            if (rc) { done(s, c, rc); return rc; }
            s->pulling = 1;
            s->pull_cmd = *c;                  /* reported when the offer arrives or a BUSY comes back */
        }
        return SX_OK;
    case SX_CMD_MANIFEST:
        rc = send_manifest(s, 1);
        done(s, c, rc);
        return rc;
    case SX_CMD_BYE:
        sx_write_frame(s->t, SX_T_BYE, NULL, 0);
        if (s->t->flush) s->t->flush(s->t);   /* the session ends here: nothing else would send it */
        s->closed = 1;
        done(s, c, SX_OK);
        return 1;
    }
    return SX_ERR_PROTO;
}

int sx_session_step(sx_session *s, int timeout_ms)
{
    if (s->closed) return 1;
    if (CANCELLED(s)) return SX_ERR_CANCEL;
    if (!s->t->poll) return SX_ERR_PROTO;

    if (s->pending_pull) {
        char title[SX_TITLE_LEN];
        memcpy(title, s->pending_title, SX_TITLE_LEN);
        s->pending_pull = 0;
        return serve_pull(s, title);
    }
    int pr = s->t->poll(s->t, 0);
    if (pr < 0) return SX_ERR_IO;
    if (pr > 0) return handle_incoming(s);

    sx_cmd c;
    if (s->cb.next_command && s->cb.next_command(&c, s->cb.user)) return run_command(s, &c);

    if (timeout_ms > 0) {
        pr = s->t->poll(s->t, timeout_ms);
        if (pr < 0) return SX_ERR_IO;
        if (pr > 0) return handle_incoming(s);
    }
    return SX_OK;
}
