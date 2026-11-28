/* Short asks of Q2LIB/1 on lib.sock (docs/platform/library.md#q2lib1-the-library-socket on feat/vamp-os-base) that a
 * page's action waits on: Now Playing More's Add to Playlist (`playlists`, `playlist add`) and About (`song`,
 * `about`), the Library's playlists of the Q2's own, Folder view's folders and playlists and Home's Folders' Folder Root (`folder`, `m3u`, `media`, page_folder.c), Years' decades, albums and Play All (`decades`, `albums decade=D`, `songs decade=D`, page_years.c), Most Played's and Ratings' away rows (`song`, page_mostplayed.c, page_ratings.c); and play_ask's of
 * Q2PLAY/1 on play.sock, a connection of its own beside api.c's: Most Played's `plays` and Ratings' `rated` (page_ratings.c). Each ask is a connection of its own, as ui/lyrics.c's and
 * page_search.c's are, read as its lines come (ui_watch), so nothing waits on the service: each line after the hello's
 * answer goes to the asker's reader, which says when the answer is whole, and the connection is closed. A connection
 * that fails or ends before that tells the reader a null line once. Caps are asked once, the first time a word is
 * looked up (lib_has), on a connection that is closed again; it waits LIB_CAPS_MS at most. */
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "q2ui.h"

#define ASKS 4
#define LIB_CAPS_MS 300
static struct ask {
    int on, fd, hello; /* hello: the hello's answer has come */
    const char *proto; /* Q2LIB/1, or Q2PLAY/1 for play_ask's */
    lib_reader read;
    void *ctx;
    char buf[8192]; /* a line: a folder's row holds a card path of up to 1 KB, percent-encoded twice over */
    size_t len;
} asks[ASKS];

static int dial(const char *sock) {
    char path[300];
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(path, sizeof path, "%s/%s", api_dir, sock);
    if (strlen(path) >= sizeof a.sun_path) return -1;
    strcpy(a.sun_path, path);
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s >= 0 && connect(s, (struct sockaddr *)&a, sizeof a)) close(s), s = -1;
    return s;
}

static void end(struct ask *k, int told) {
    ui_unwatch(k->fd), close(k->fd);
    k->on = 0, k->fd = -1, k->len = 0;
    if (!told) k->read(k->ctx, 0);
}

static void readable(void) {
    for (int i = 0; i < ASKS; ++i) {
        struct ask *k = &asks[i];
        while (k->on) {
            if (k->len == sizeof k->buf) k->len = 0; /* a line past 8 KB: none of these answers' is, so it is dropped */
            ssize_t r = recv(k->fd, k->buf + k->len, sizeof k->buf - k->len, MSG_DONTWAIT);
            if (r < 0 && errno == EINTR) continue;
            if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            if (r <= 0) {
                end(k, 0);
                break;
            }
            k->len += (size_t)r;
            char *nl;
            while (k->on && (nl = memchr(k->buf, '\n', k->len))) {
                *nl = 0;
                if (!k->hello) { /* the hello's answer: anything but its ok (err permission, err version) fails the ask */
                    k->hello = 1;
                    if (strncmp(k->buf, k->proto, strlen(k->proto)) || strcmp(k->buf + strlen(k->proto), " ok")) {
                        end(k, 0);
                        break;
                    }
                } else if (k->read(k->ctx, k->buf)) {
                    end(k, 1);
                    break;
                }
                k->len -= (size_t)(nl + 1 - k->buf);
                memmove(k->buf, nl + 1, k->len);
            }
        }
    }
}

static int ask(const char *sock, const char *proto, const char *cmd, lib_reader read, void *ctx) {
    struct ask *k = 0;
    for (int i = 0; i < ASKS && !k; ++i)
        if (!asks[i].on) k = &asks[i];
    char text[3400]; /* a folder's path, percent-encoded, is the longest word asked */
    int n = snprintf(text, sizeof text, "%s\n%s\n", proto, cmd);
    int s = k && api_vamp && n > 0 && (size_t)n < sizeof text ? dial(sock) : -1;
    if (s < 0 || send(s, text, (size_t)n, MSG_NOSIGNAL) != n) {
        if (s >= 0) close(s);
        return -1;
    }
    *k = (struct ask){ .on = 1, .fd = s, .proto = proto, .read = read, .ctx = ctx };
    ui_watch(s, readable);
    return 0;
}

int lib_ask(const char *cmd, lib_reader read, void *ctx) { return ask("lib.sock", "Q2LIB/1", cmd, read, ctx); }
int play_ask(const char *cmd, lib_reader read, void *ctx) { return ask("play.sock", "Q2PLAY/1", cmd, read, ctx); }

int lib_asking(void) {
    int n = 0;
    for (int i = 0; i < ASKS; ++i) n += asks[i].on;
    return n;
}

void lib_ask_wait(unsigned ms) {
    for (uint64_t end_us = mono_us() + (uint64_t)ms * 1000u; lib_asking() && mono_us() < end_us;) {
        struct pollfd p[ASKS];
        int n = 0;
        for (int i = 0; i < ASKS; ++i)
            if (asks[i].on) p[n++] = (struct pollfd){ asks[i].fd, POLLIN, 0 };
        if (poll(p, (nfds_t)n, 5) > 0) readable();
    }
}

/* the caps line's words, each between spaces (" songs song ... "), "" until asked and while unanswered */
static char caps[512];
static uint64_t caps_tried;
int lib_has(const char *w) {
    if (!api_vamp) return 0;
    if (!*caps && (!caps_tried || mono_us() - caps_tried >= 1000000u)) { /* again after a second, as api.c's */
        caps_tried = mono_us();
        int s = dial("lib.sock");
        static const char hello[] = "Q2LIB/1\ncaps\n";
        if (s >= 0 && send(s, hello, sizeof hello - 1, MSG_NOSIGNAL) == (ssize_t)(sizeof hello - 1)) {
            char buf[1024];
            size_t len = 0;
            for (uint64_t end_us = mono_us() + LIB_CAPS_MS * 1000u; mono_us() < end_us && len < sizeof buf - 1;) {
                struct pollfd p = { s, POLLIN, 0 };
                if (poll(&p, 1, 5) <= 0) continue;
                ssize_t r = recv(s, buf + len, sizeof buf - 1 - len, 0);
                if (r <= 0) break;
                len += (size_t)r, buf[len] = 0;
                char *at = strstr(buf, "\ncaps ");
                if (at && strchr(at + 1, '\n')) {
                    *strchr(at + 1, '\n') = 0;
                    snprintf(caps, sizeof caps, "%s ", at + 5); /* " songs song ... " */
                    break;
                }
            }
        }
        if (s >= 0) close(s);
    }
    char word[40];
    snprintf(word, sizeof word, " %s ", w);
    return strstr(caps, word) != 0;
}
