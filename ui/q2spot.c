/* Q2SPOT/1, the card apps' page protocol (docs/librespot.md, Transport and Framing; docs/ui-rewrite.md#card-app-pages),
 * as q2ui speaks it to an app's browse socket, /tmp/q2-<id>.browse.sock (--app-socks, the folder). The app is the
 * server: one request a connection, written whole, the write side shut, the reply read to EOF.
 *
 * Nothing waits on the app. The connection is made non-blocking (a Unix connect is done at once or refused), the
 * request sent, and the fd handed to the loop (ui_watch); its bytes are read as they come, in the readable callback,
 * and parsed there once the app closes, never in a draw. No thread. A reply is given Q2SPOT_WAIT_MS on the frame's
 * clock (ui_time): the loop calls q2spot_step each frame (ui/ui.c), which ends one past it and asks for a step by then.
 *
 * q2ui runs as root on Vamp OS and an app need not (an API 1 app has its own user), so a reply is hostile input:
 * every bound is checked before a byte is trusted. A reply is malformed, and none of it shown, when it is over
 * Q2SPOT_REPLY_MAX bytes, holds a raw NUL or a % not followed by two hex digits or one that decodes to NUL, lacks
 * the Q2SPOT/1 line, has a line of the wrong number of fields, more than Q2SPOT_ROWS rows, a field past its bound
 * (Q2SPOT_*_MAX: librespot.md's for message, title, subtitle and cursor, the rest this file's), or another id than
 * the request's. The request is built in a buffer of its own and wiped once sent, so a typed text is kept nowhere
 * (a field row's, later). A card path an app names (a `local` row) is opened only when q2spot_card_path says it is
 * one. q2spot_parse cuts the reply in place and writes one NUL at buf[len], so its buffer holds len + 1 bytes.
 * ponytail: one reply buffer of Q2SPOT_REPLY_MAX + 1 bytes an ask, on the heap; a reply is kept at its own
 * size (realloc) once whole. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "q2ui.h"

const char *q2spot_dir = "/tmp";

static int hex(int c) {
    return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
}

/* The reply's fields, each line's in order, with each one's most bytes after its escapes are undone */
static const size_t head_max[4] = { Q2SPOT_ID_MAX, Q2SPOT_STATUS_MAX, Q2SPOT_MESSAGE_MAX, Q2SPOT_CURSOR_MAX };
static const size_t row_max[6] = { Q2SPOT_KIND_MAX, Q2SPOT_URI_MAX, Q2SPOT_TITLE_MAX, Q2SPOT_TITLE_MAX, Q2SPOT_URI_MAX,
                                   Q2SPOT_KIND_MAX };

int q2spot_parse(char *buf, size_t len, q2spot_reply *out) {
    static const char magic[] = "Q2SPOT/1\n";
    const size_t m = sizeof magic - 1;
    memset(out, 0, sizeof *out);
    if (len < m || len > Q2SPOT_REPLY_MAX || memcmp(buf, magic, m)) return -1;
    char *s = buf + m, *end = buf + len, *f[6];
    int line = 0;
    while (s < end) {
        int width = line ? 6 : 4, got = 0;
        const size_t *max = line ? row_max : head_max;
        if (line > Q2SPOT_ROWS) return -1;
        for (int last = 0; !last;) {
            if (got == width) return -1; /* a field past the line's width */
            char *o = s;
            f[got] = s;
            while (s < end && *s != '\t' && *s != '\n') {
                int v = (unsigned char)*s;
                if (v == '%') {
                    if (end - s < 3 || hex(s[1]) < 0 || hex(s[2]) < 0) return -1;
                    v = hex(s[1]) << 4 | hex(s[2]);
                    s += 3;
                } else
                    ++s;
                if (!v) return -1; /* a NUL, raw or escaped, would cut the field */
                if ((size_t)(o - f[got]) == max[got]) return -1;
                *o++ = (char)v; /* o never passes s: an escape's three bytes become one */
            }
            last = s == end || *s == '\n';
            if (s < end) ++s;
            *o = 0; /* at most where the separator was, or buf[len], the byte the caller keeps past the reply */
            ++got;
        }
        if (got != width) return -1;
        if (!line) {
            out->id = f[0], out->status = f[1], out->message = f[2], out->cursor = f[3];
        } else {
            q2spot_row *r = &out->row[line - 1];
            r->kind = f[0], r->uri = f[1], r->title = f[2], r->sub = f[3], r->context = f[4], r->position = f[5];
        }
        ++line;
    }
    if (!line) return -1;
    out->n = line - 1;
    return 0;
}

/* n bytes at p cleared in a way the compiler keeps (a store it could prove dead is still made) */
static void wipe(void *p, size_t n) {
    volatile unsigned char *v = p;
    while (n--) *v++ = 0;
}

int q2spot_put(char *tail, size_t room, const char *arg) {
    size_t n0 = strlen(tail), n = n0;
    if (n + 1 >= room) return 0;
    tail[n++] = '\t';
    for (const unsigned char *a = (const unsigned char *)arg; *a; ++a) {
        int esc = *a == '%' || *a == '\t' || *a == '\n' || *a == '\r';
        if (n + (esc ? 3 : 1) >= room) { /* nothing of a cut argument is kept */
            wipe(tail + n0, room - n0);
            return 0;
        }
        if (esc)
            snprintf(tail + n, 4, "%%%02X", *a), n += 3;
        else
            tail[n++] = (char)*a;
    }
    tail[n] = 0;
    return 1;
}

int q2spot_card_path(const char *path) {
    static const char card[] = "/mnt/mmc/";
    if (strncmp(path, card, sizeof card - 1)) return 0;
    for (const char *s = path + sizeof card - 2; *s; ++s) /* each segment after a slash: never . or .. */
        if (*s == '/' && s[1] == '.' && (!s[2] || s[2] == '/' || (s[2] == '.' && (!s[3] || s[3] == '/')))) return 0;
    return 1;
}

uint32_t q2spot_hash(const char *s, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i) h = (h ^ (unsigned char)s[i]) * 16777619u;
    return h;
}

/* ---- the asks: a request on a connection of its own, its reply read as it comes ---- */
#define ASKS 2
struct q2spot_ask {
    int on, fd;
    unsigned id;
    uint64_t until; /* its deadline, ui_time() */
    char *buf;      /* the reply as read; Q2SPOT_REPLY_MAX + 1 bytes and a NUL after them */
    size_t len;
    q2spot_done done;
    void *ctx;
};
static struct q2spot_ask asks[ASKS];
static unsigned last_id;

static void ask_close(struct q2spot_ask *a) {
    if (a->fd >= 0) ui_unwatch(a->fd), close(a->fd);
    free(a->buf);
    a->on = 0, a->fd = -1, a->buf = 0, a->len = 0;
}
/* the ask over: its reply parsed when it came whole, then its done told (which may ask again) */
static void finish(struct q2spot_ask *a, int how) {
    q2spot_done done = a->done;
    void *ctx = a->ctx;
    q2spot_reply r;
    char id[16];
    memset(&r, 0, sizeof r);
    if (how == Q2SPOT_OK) {
        char *fit = realloc(a->buf, a->len + 1); /* kept at its own size, before the parse points into it */
        if (fit) a->buf = fit;
        a->buf[a->len] = 0;
        snprintf(id, sizeof id, "%u", a->id);
        if (q2spot_parse(a->buf, a->len, &r) || strcmp(r.id, id))
            how = Q2SPOT_FAIL, memset(&r, 0, sizeof r);
        else
            r.buf = a->buf, a->buf = 0;
    }
    ask_close(a);
    done(ctx, how, how == Q2SPOT_OK ? &r : 0);
}

static void readable(void) {
    for (int i = 0; i < ASKS; ++i) {
        struct q2spot_ask *a = &asks[i];
        while (a->on) {
            ssize_t n = recv(a->fd, a->buf + a->len, Q2SPOT_REPLY_MAX + 1 - a->len, MSG_DONTWAIT);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            if (n < 0) {
                finish(a, Q2SPOT_FAIL);
                break;
            }
            if (!n) {
                finish(a, Q2SPOT_OK);
                break;
            }
            a->len += (size_t)n;
            if (a->len > Q2SPOT_REPLY_MAX) { /* past the bound: none of it is read on */
                finish(a, Q2SPOT_FAIL);
                break;
            }
        }
    }
}

q2spot_ask *q2spot_send(const char *app, const char *op, const char *tail, q2spot_done done, void *ctx) {
    struct q2spot_ask *a = 0;
    for (int i = 0; i < ASKS && !a; ++i)
        if (!asks[i].on) a = &asks[i];
    if (!a) {
        done(ctx, Q2SPOT_FAIL, 0);
        return 0;
    }
    char *req = calloc(1, Q2SPOT_REQ_MAX), opq[Q2SPOT_URI_MAX * 3 + 2] = "";
    struct sockaddr_un to = { .sun_family = AF_UNIX };
    int fd = -1, how = Q2SPOT_FAIL, len = -1;
    unsigned id = ++last_id;
    if (snprintf(to.sun_path, sizeof to.sun_path, "%s/q2-%s.browse.sock", q2spot_dir, app) >= (int)sizeof to.sun_path) goto failed;
    if (!req || !q2spot_put(opq, sizeof opq, op)) goto failed;
    len = snprintf(req, Q2SPOT_REQ_MAX, "Q2SPOT/1\n%u%s%s\n", id, opq, tail ? tail : "");
    if (len <= 0 || len >= (int)Q2SPOT_REQ_MAX) goto failed;
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) goto failed;
    if (connect(fd, (struct sockaddr *)&to, sizeof to)) {
        how = errno == ENOENT || errno == ECONNREFUSED ? Q2SPOT_NOSOCK : Q2SPOT_FAIL;
        goto failed;
    }
    /* the socket's buffer takes a request of REQ_MAX whole (a Unix stream's is far larger): a short send fails it */
    if (send(fd, req, (size_t)len, MSG_NOSIGNAL) != len || shutdown(fd, SHUT_WR)) goto failed;
    wipe(req, Q2SPOT_REQ_MAX), wipe(opq, sizeof opq);
    free(req);
    *a = (struct q2spot_ask){ .on = 1, .fd = fd, .id = id, .until = ui_time() + Q2SPOT_WAIT_MS * 1000ull,
                              .buf = malloc(Q2SPOT_REPLY_MAX + 2), .done = done, .ctx = ctx };
    if (!a->buf) {
        ask_close(a);
        done(ctx, Q2SPOT_FAIL, 0);
        return 0;
    }
    ui_watch(fd, readable);
    return a;
failed:
    if (req) wipe(req, Q2SPOT_REQ_MAX), free(req);
    wipe(opq, sizeof opq);
    if (fd >= 0) close(fd);
    /* told at once, as the reply would be: the caller's done runs before q2spot_send returns 0 */
    *a = (struct q2spot_ask){ .on = 1, .fd = -1, .done = done, .ctx = ctx };
    finish(a, how);
    return 0;
}

void q2spot_cancel(q2spot_ask *a) {
    if (a && a->on) ask_close(a);
}

int q2spot_asking(void) {
    int n = 0;
    for (int i = 0; i < ASKS; ++i) n += asks[i].on;
    return n;
}

void q2spot_step(void) {
    uint64_t now = ui_time(), next = 0;
    for (int i = 0; i < ASKS; ++i) {
        if (!asks[i].on) continue;
        if (now >= asks[i].until)
            finish(&asks[i], Q2SPOT_FAIL);
        else if (!next || asks[i].until < next)
            next = asks[i].until;
    }
    /* a second at most: an answer usually comes first, and a pending wake keeps a script's `rest` turning */
    if (next) ui_wake_ms((unsigned)((next - now) / 1000u < 1000u ? (next - now) / 1000u + 1 : 1000u));
}

void q2spot_wait(unsigned ms) {
    for (uint64_t end_us = mono_us() + (uint64_t)ms * 1000u; q2spot_asking() && mono_us() < end_us;) {
        struct pollfd p[ASKS];
        int n = 0;
        for (int i = 0; i < ASKS; ++i)
            if (asks[i].on) p[n++] = (struct pollfd){ asks[i].fd, POLLIN, 0 };
        if (poll(p, (nfds_t)n, 5) > 0) readable();
    }
}
