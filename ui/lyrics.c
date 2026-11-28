/* A song's lyrics from the library, Q2LIB/1's `lyrics ID` on lib.sock (docs/platform/library.md#q2lib1-the-library-socket
 * on feat/vamp-os-base): a header `lyrics id=ID kind=word|line|plain source=file|tag|server lines=N`, a `line at=MS
 * text=T words=MS:BYTE,...` each in time order, then `ok`; `err none` for a song with none (`err offline` for a server
 * song whose server never answered). Asked on a connection of its own when a page wants another song's, read as it
 * comes (ui_watch), so the loop never waits on q2libd, nor on a server q2libd asks for a server song's.
 *
 * The text is taken as strict UTF-8: each ill-formed sequence (a GB18030 file q2libd could not convert arrives as its
 * raw bytes) becomes one U+FFFD, the maximal subpart rule of Unicode's chapter 3 (as browsers decode), never bytes read
 * as Latin-1 or dropped; a word mark's byte offset follows its byte into the cleaned text. */
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "q2ui.h"

static lyrics_t cur = { .kind = LYR_NONE, .id = -1 };
static unsigned seq;
static int fd = -1;
static char *buf;
static size_t len, cap;
static int lines_room, marks_room;
static size_t text_room;

/* Bytes in[0..n) as well-formed UTF-8 appended to cur.text; map[i] (when map) the cleaned offset of in[i]. */
static int clean(const unsigned char *in, size_t n, size_t *map) {
    for (size_t i = 0; i < n;) {
        unsigned c = in[i];
        size_t need = c < 0x80 ? 0 : c >= 0xc2 && c <= 0xdf ? 1 : c >= 0xe0 && c <= 0xef ? 2 : c >= 0xf0 && c <= 0xf4 ? 3 : 4;
        size_t k = 1;
        if (need && need < 4) {
            /* the second byte's range narrows for E0, ED, F0 and F4 (no overlongs, surrogates or past U+10FFFF) */
            unsigned lo = c == 0xe0 ? 0xa0 : c == 0xf0 ? 0x90 : 0x80, hi = c == 0xed ? 0x9f : c == 0xf4 ? 0x8f : 0xbf;
            while (k <= need && i + k < n && in[i + k] >= (k == 1 ? lo : 0x80) && in[i + k] <= (k == 1 ? hi : 0xbf)) ++k;
        }
        int good = need < 4 && k == need + 1;
        size_t out = good ? k : 3;
        if (cur.text_len + out + 1 > text_room) {
            size_t room = text_room ? text_room * 2 : 4096;
            while (room < cur.text_len + out + 1) room *= 2;
            char *t = realloc(cur.text, room);
            if (!t) return -1;
            cur.text = t, text_room = room;
        }
        for (size_t j = 0; map && j < k; ++j) map[i + j] = cur.text_len;
        if (good)
            memcpy(cur.text + cur.text_len, in + i, k);
        else
            memcpy(cur.text + cur.text_len, "\xef\xbf\xbd", 3);
        cur.text_len += out, i += k;
    }
    cur.text[cur.text_len] = 0;
    return 0;
}

static void reset(int id, int kind) {
    free(cur.line), free(cur.mark), free(cur.text);
    cur = (lyrics_t){ .kind = kind, .id = id };
    lines_room = marks_room = 0, text_room = 0;
}
static void finish(int kind) {
    if (fd >= 0) ui_unwatch(fd), close(fd);
    fd = -1, len = 0;
    if (kind == LYR_NONE) reset(cur.id, LYR_NONE);
    else cur.kind = kind;
    ++seq;
    ui_mark_all();
}

/* one `line at=MS text=T words=MS:BYTE,...` */
static int add_line(const char *l, int kind) {
    char at[16];
    size_t tn = strlen(l);
    char *raw = malloc(tn + 1);
    size_t *map = malloc((tn + 1) * sizeof *map);
    if (!raw || !map || !api_field(l, "at", at, sizeof at) || !api_field(l, "text", raw, tn + 1))
        return free(raw), free(map), -1;
    if (cur.n == lines_room) {
        int room = lines_room ? lines_room * 2 : 64;
        lyr_line *g = realloc(cur.line, (size_t)room * sizeof *g);
        if (!g) return free(raw), free(map), -1;
        cur.line = g, lines_room = room;
    }
    lyr_line *o = &cur.line[cur.n];
    size_t rn = strlen(raw); /* a NUL the text cannot hold: percent-encoding never sends one */
    *o = (lyr_line){ .at = atoi(at), .text = (unsigned)cur.text_len, .mark = (unsigned)cur.marks };
    int bad = clean((const unsigned char *)raw, rn, map);
    map[rn] = cur.text_len;
    o->len = (unsigned)(cur.text_len - o->text);
    /* word marks, kept only where the header said the song is word-timed */
    const char *w = strstr(l, " words=");
    for (w = w ? w + 7 : 0; !bad && kind == LYR_WORD && w && *w && *w != ' ';) {
        char *end;
        long ms = strtol(w, &end, 10);
        if (*end != ':') break;
        long at_byte = strtol(end + 1, &end, 10);
        if (at_byte >= 0 && (size_t)at_byte <= rn) {
            if (cur.marks == marks_room) {
                int room = marks_room ? marks_room * 2 : 128;
                lyr_mark *g = realloc(cur.mark, (size_t)room * sizeof *g);
                if (!g) break;
                cur.mark = g, marks_room = room;
            }
            cur.mark[cur.marks++] = (lyr_mark){ (int)ms, (unsigned)(map[at_byte] - o->text) };
            ++o->marks;
        }
        w = *end == ',' ? end + 1 : end;
    }
    free(raw), free(map);
    if (bad) return -1;
    ++cur.n;
    return 0;
}

static int pending_kind;
static void take_line(char *l) {
    char v[16];
    if (!strcmp(l, "Q2LIB/1 ok")) return;
    if (!strncmp(l, "err", 3)) {
        finish(LYR_NONE);
        return;
    }
    if (!strncmp(l, "lyrics ", 7)) {
        api_field(l, "kind", v, sizeof v) || (*v = 0);
        pending_kind = !strcmp(v, "word") ? LYR_WORD : !strcmp(v, "line") ? LYR_LINE : LYR_PLAIN;
        return;
    }
    if (!strncmp(l, "line ", 5)) {
        if (add_line(l, pending_kind)) finish(LYR_NONE);
        return;
    }
    if (!strcmp(l, "ok")) finish(cur.n ? pending_kind : LYR_NONE);
}

static void readable(void) {
    for (;;) {
        if (len + 4096 > cap) {
            size_t room = cap ? cap * 2 : 16384;
            char *b = room <= LYRICS_ANSWER_MAX ? realloc(buf, room + 1) : 0;
            if (!b) { /* past any answer of 64 KB of text */
                finish(LYR_NONE);
                return;
            }
            buf = b, cap = room;
        }
        ssize_t r = recv(fd, buf + len, cap - len, MSG_DONTWAIT);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
        if (r <= 0) { /* q2libd went away mid-answer */
            finish(LYR_NONE);
            return;
        }
        len += (size_t)r;
        char *nl;
        while (fd >= 0 && (nl = memchr(buf, '\n', len))) {
            *nl = 0;
            take_line(buf);
            if (fd < 0) return;
            len -= (size_t)(nl + 1 - buf);
            memmove(buf, nl + 1, len);
        }
    }
}

const lyrics_t *lyrics_for(int id) {
    if (id == cur.id) return &cur;
    if (fd >= 0) ui_unwatch(fd), close(fd), fd = -1, len = 0;
    reset(id, LYR_NONE);
    ++seq;
    /* A server song's are not asked: Q2LIB/1 answers `err none` for one, so the page says No Lyrics, as today's
     * does while the song's app has not answered. ponytail: today's payload reads the .lrc a card app leaves for
     * its streamed track and asks the app for a song's (patch/lyrics.c ringnav_lyric and lyrics_ask_poll, a q2app's
     * lyrics=1, docs/internals.md#server-lyrics); Q2LIB/1 has no word for either (library.md: "Not served: ... a
     * card app's lyrics=1"), and a `lyrics ID` that answered for a server song would lift it. */
    if (!api_vamp || id <= 0 || id >= LIB_SERVER_ID) return &cur;
    char path[300], ask[64];
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(path, sizeof path, "%s/lib.sock", api_dir);
    if (strlen(path) >= sizeof a.sun_path) return &cur;
    strcpy(a.sun_path, path);
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return &cur;
    int n = snprintf(ask, sizeof ask, "Q2LIB/1\nlyrics %d\n", id);
    if (connect(fd, (struct sockaddr *)&a, sizeof a) || send(fd, ask, (size_t)n, MSG_NOSIGNAL) != n) {
        close(fd), fd = -1;
        return &cur;
    }
    cur.kind = LYR_ASKING, pending_kind = LYR_PLAIN;
    ui_watch(fd, readable);
    return &cur;
}

/* ---- Lyrics from the network: Q2LIB/1's `lyrics fetch` (docs/platform/library.md#lyrics-from-the-network) ----
 * Get Lyrics and Get Album Lyrics, on a card song's hold menu (page_library.c), ask q2libd to save LRCLIB's lyrics
 * beside the song, or beside each card song of its album, as today's Get Cover & Lyrics and Get Album Lyrics do
 * (patch/onlinematch.c). Each asks on a connection of its own that sends `watch` before the fetch, so the outcome's
 * watch line cannot come before it is watched; the outcome is said in a toast in onlinematch.c's words (album_note's
 * for an album) and the connection closed. A song saved whose lyrics are held here is asked again at the next
 * lyrics_for, so a lyrics page showing No Lyrics for it shows what was saved. */
#define FETCHES 4
static struct fetch {
    int on, fd, id; /* id: the song's, 0 for an album */
    int answered;   /* of the hello's answer, then watch's ok, then the fetch's ok */
    char album[160];
    char buf[1024];
    size_t len;
} fetches[FETCHES];

static void fetch_end(struct fetch *f, const char *say) {
    ui_unwatch(f->fd), close(f->fd);
    f->on = 0, f->fd = -1, f->len = 0;
    if (say) notice_toast(say);
}

/* song id's lyrics saved: the ones held asked again */
static void stale(int id) {
    if (id != cur.id) return;
    if (fd >= 0) ui_unwatch(fd), close(fd), fd = -1, len = 0;
    reset(-1, LYR_NONE);
    ++seq;
    ui_mark_all();
}

/* a song's outcome, as onlinematch.c's words say it */
static const char *song_note(const char *state) {
    static const char *const word[][2] = { { "saved", "Lyrics saved" },          { "none", "Lyrics not found" },
                                           { "had", "Already had lyrics" },      { "offline", "Can't reach LRCLIB" },
                                           { "busy", "LRCLIB stopped answering" }, { "unwritable", "Can't write to the card" } };
    for (unsigned i = 0; i < sizeof word / sizeof *word; ++i)
        if (!strcmp(state, word[i][0])) return word[i][1];
    return "Lyrics not found";
}

/* the album's end line `lyrics album=AL artist=AA state=S saved=N none=N had=N failed=N` summed up, as
 * patch/onlinematch.c album_note sums up Get Album Lyrics' job */
static void album_note(char *out, size_t n, const char *l) {
    static const char *const what[] = { "saved", "not found", "already had lyrics", "failed" };
    static const char *const key[] = { "saved", "none", "had", "failed" };
    char v[16];
    int count[4];
    for (int i = 0; i < 4; ++i) count[i] = api_field(l, key[i], v, sizeof v) ? atoi(v) : 0;
    api_field(l, "state", v, sizeof v) || (*v = 0);
    int offline = !strcmp(v, "offline"), done = !strcmp(v, "done");
    int answered = count[0] || count[1], any = answered || count[2] || count[3];
    size_t at = (size_t)snprintf(out, n, "%s", offline && !answered ? "Can't reach LRCLIB" : offline ? "LRCLIB stopped answering"
                                                : done ? "Album lyrics" : "Can't write to the card");
    for (int i = 0, first = 1; i < 4 && at < n && (!offline || answered); ++i)
        if (count[i]) at += (size_t)snprintf(out + at, n - at, "%s%d %s", first ? ": " : ", ", count[i], what[i]), first = 0;
    if (!any && done && at < n) snprintf(out + at, n - at, ": no songs on the card");
}

static void fetch_line(struct fetch *f, char *l) {
    char v[160];
    if (!f->answered) { /* the hello's answer */
        if (strcmp(l, "Q2LIB/1 ok")) fetch_end(f, "Can't start the download");
        else f->answered = 1;
        return;
    }
    if (f->answered < 3 && (!strcmp(l, "ok") || !strncmp(l, "err", 3))) { /* watch's answer, then the fetch's */
        if (!strcmp(l, "ok")) ++f->answered;
        else fetch_end(f, f->answered == 2 && !f->id && !strcmp(l, "err none") ? "No album songs on the card" : "Can't start the download");
        return;
    }
    /* a watch line: any fetch's song outcome (every connection watching is told each), an album's end, a change */
    if (strncmp(l, "lyrics ", 7) || !api_field(l, "state", v, sizeof v)) return;
    char id[16];
    if (api_field(l, "id", id, sizeof id)) {
        if (!strcmp(v, "saved")) stale(atoi(id));
        if (f->id && atoi(id) == f->id) fetch_end(f, song_note(v));
    } else if (!f->id && api_field(l, "album", v, sizeof v) && !strcasecmp(v, f->album)) {
        char note[200];
        album_note(note, sizeof note, l);
        fetch_end(f, note);
    }
}

static void fetch_readable(void) {
    for (int i = 0; i < FETCHES; ++i) {
        struct fetch *f = &fetches[i];
        while (f->on) {
            if (f->len == sizeof f->buf) f->len = 0; /* a line past 1 KB: no line of these is, so it is dropped */
            ssize_t r = recv(f->fd, f->buf + f->len, sizeof f->buf - f->len, MSG_DONTWAIT);
            if (r < 0 && errno == EINTR) continue;
            if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            if (r <= 0) { /* q2libd went away: its fetch with it, unsaid once it had begun */
                fetch_end(f, f->answered < 3 ? "Can't start the download" : 0);
                break;
            }
            f->len += (size_t)r;
            char *nl;
            while (f->on && (nl = memchr(f->buf, '\n', f->len))) {
                *nl = 0;
                fetch_line(f, f->buf);
                if (!f->on) break;
                f->len -= (size_t)(nl + 1 - f->buf);
                memmove(f->buf, nl + 1, f->len);
            }
        }
    }
}

/* text percent-encoded into out, every byte but A-Z, a-z, 0-9 and -._~ (Q2LIB/1's free text) */
static void encode(char *out, size_t room, const char *text) {
    static const char hexd[] = "0123456789ABCDEF";
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p && n + 4 < room; ++p) {
        int keep = (*p >= '0' && *p <= '9') || ((*p | 32) >= 'a' && (*p | 32) <= 'z') || *p == '-' || *p == '.' || *p == '_' || *p == '~';
        if (keep) out[n++] = (char)*p;
        else out[n++] = '%', out[n++] = hexd[*p >> 4], out[n++] = hexd[*p & 15];
    }
    out[n] = 0;
}

/* song id's lyrics (album 0) or album's songs' (id 0) asked of q2libd; "Can't start the download" said when they
 * cannot be */
static void fetch(int id, const char *album) {
    struct fetch *f = 0;
    for (int i = 0; i < FETCHES && !f; ++i)
        if (!fetches[i].on) f = &fetches[i];
    char path[300], ask[600], name[480];
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(path, sizeof path, "%s/lib.sock", api_dir);
    int s = f && strlen(path) < sizeof a.sun_path ? socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0) : -1;
    if (s >= 0) strcpy(a.sun_path, path);
    if (album) encode(name, sizeof name, album);
    int n = album ? snprintf(ask, sizeof ask, "Q2LIB/1\nwatch\nlyrics fetch album=%s\n", name)
                  : snprintf(ask, sizeof ask, "Q2LIB/1\nwatch\nlyrics fetch %d\n", id);
    if (s < 0 || connect(s, (struct sockaddr *)&a, sizeof a) || send(s, ask, (size_t)n, MSG_NOSIGNAL) != n) {
        if (s >= 0) close(s);
        notice_toast("Can't start the download");
        return;
    }
    *f = (struct fetch){ .on = 1, .fd = s, .id = album ? 0 : id };
    snprintf(f->album, sizeof f->album, "%s", album ? album : "");
    ui_watch(s, fetch_readable);
}
void lyrics_fetch(int id) { fetch(id, 0); }
void lyrics_fetch_album(const char *album) { fetch(0, album); }
int lyrics_fetching(void) {
    int n = 0;
    for (int i = 0; i < FETCHES; ++i) n += fetches[i].on;
    return n;
}

/* A script's wait for an answer asked for (main.c's `api`): up to ms of real time, for the lyrics and each fetch's
 * outcome */
void lyrics_wait(unsigned ms) {
    for (uint64_t end = mono_us() + (uint64_t)ms * 1000u; (fd >= 0 || lyrics_fetching()) && mono_us() < end;) {
        struct pollfd p[1 + FETCHES];
        int n = 0;
        if (fd >= 0) p[n++] = (struct pollfd){ fd, POLLIN, 0 };
        for (int i = 0; i < FETCHES; ++i)
            if (fetches[i].on) p[n++] = (struct pollfd){ fetches[i].fd, POLLIN, 0 };
        if (poll(p, (nfds_t)n, 5) > 0) {
            if (fd >= 0 && p[0].revents) readable();
            fetch_readable();
        }
    }
}

unsigned lyrics_seq(void) { return seq; }
const lyrics_t *lyrics_held(void) { return &cur; }

/* The line playing at ms: the last whose start is at or before it, the first of the lines that start with it (a line
 * and its translation); -1 before the first, or for untimed lyrics. */
int lyrics_line_at(const lyrics_t *l, int ms) {
    int at = -1;
    if (l->kind != LYR_LINE && l->kind != LYR_WORD) return -1;
    for (int i = 0; i < l->n && l->line[i].at <= ms; ++i)
        if (l->line[i].at >= 0 && (at < 0 || l->line[i].at != l->line[at].at)) at = i;
    return at;
}
