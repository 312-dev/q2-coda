/* q2playd: VampOS's playback service (docs/vamp-os.md#who-owns-what, docs/playd.md). It is the server end of the
 * player's socket that demo is on today's Vamp (docs/player.md#the-socket): q2player connects to /tmp/sock_play and
 * q2playd says what to play. It owns the queue (the songs' ids from the library, an index, shuffle), what plays now,
 * and the volume, and takes commands from two places:
 *
 *   - the command queue q2ui and Car Remote write today (patch/coda_rc_cmdq.h): one "<seq> <verb>" line a command
 *     down the FIFO /tmp/coda-rc.cmdq, a play's ids in /tmp/coda-rc.list; what plays is written, as demo's shim
 *     writes it, to /tmp/coda-rc.now (key=value lines, on a change, twice a second at most), so q2ui runs on it
 *     unchanged;
 *   - its own socket, /run/vamp/play.sock: Q2PLAY/1, a line protocol with answers and a subscription to what plays
 *     (docs/platform/playback.md), the interface the UI is meant to move to.
 *
 * One thread, one poll loop. The player's status is asked for (player-status, media-info) when its push datagram
 * says it changed (/tmp/q2player.push, docs/internals.md#player-status-push) and once a second while a song is
 * loaded, never while nothing is. --root prefixes every path, for test/playd.py. */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <sqlite3.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "q2perm.h" /* perm/: the permission check */
#include "q2ini.h"  /* ini/: config.ini's one way of writing */
#include "peq_types.h" /* patch/: the EQ state */

/* patch/peq.c and patch/peq_level.c, linked as the player links peq.c (playd/Makefile): the EQ state demo's editor
 * keeps in /mnt/data/peq-active, read and written as it reads and writes it */
int eq_load_from(const char *path, eq_state *s), eq_save_to(const char *path, const eq_state *s);
int eq_auto_level(eq_state *s);
/* and the presets on the card, Equalizer APO text, as the editor reads and writes them (patch/peq.h) */
void peq_default(peq_preset *p), eq3_bands(peq_preset *p, const double gain[3]);
int peq_number(const char *s, double *out), peq_load(const char *path, peq_preset *out);
int peq_import_file(const char *path, peq_preset *out, peq_error *error);
int peq_export_file(const char *path, const peq_preset *p, int replace);
int peq_save_file(const char *path, const char *magic, const void *data, unsigned size);
double peq_headroom(const peq_preset *p);

#define QUEUE_MAX 20000  /* ids one play may queue (q2ui's PLAY_MAX, coda_rc_shim.c CR_LIST_MAX) */
#define CLIENTS 8        /* Q2PLAY/1 connections at once */
#define LINE 512         /* a Q2PLAY/1 line */
#define RX 4096          /* the player's messages waiting to be parsed */
#define NOW_EVERY_MS 500 /* the now file's position, rewritten at most this often */
#define POLL_MS 1000     /* the player asked for its status this often while a song is loaded, besides its pushes */
#define ERRORS_MAX 20    /* songs in a row that do not open before the queue stops */

static char root[256], db_path[300], cat_path[300];
static int dac = -1, dac_missing;
static const char *now_path_rel = "/tmp/coda-rc.now", *list_rel = "/tmp/coda-rc.list", *cmdq_rel = "/tmp/coda-rc.cmdq",
                  *sock_rel = "/tmp/sock_play", *push_rel = "/tmp/q2player.push", *api_rel = "/run/vamp/play.sock",
                  *pcm_rel = "/run/vamp/play.pcm"; /* `source pcm`'s FIFO: a WAV a holder writes (q2tuner's receiver) */

static char *path(const char *rel) { /* rel under --root, in one of four buffers (no two calls in an expression need more) */
    static char b[4][640];
    static int i;
    i = (i + 1) & 3;
    snprintf(b[i], sizeof b[i], "%s%s", root, rel);
    return b[i];
}

static unsigned long long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (unsigned long long)t.tv_sec * 1000 + (unsigned long long)t.tv_nsec / 1000000;
}

/* A line in the log. The services append to one log (/run/vamp/services.log), where each write(2) lands
 * whole, so the line is made whole first, name and newline included, and written in one: a line written in pieces
 * can have another service's line land inside it. A message longer than the buffer is cut, its newline kept. */
static void logf_(const char *fmt, ...) {
    static const char name[] = "q2playd: ";
    char b[4096];
    memcpy(b, name, sizeof name - 1);
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b + sizeof name - 1, sizeof b - sizeof name, fmt, ap);
    va_end(ap);
    size_t len = sizeof name - 1 + (n < 0 ? 0 : n < (int)(sizeof b - sizeof name) ? (size_t)n : sizeof b - sizeof name - 1);
    b[len++] = '\n';
    (void)!write(2, b, len);
}

/* ---- what plays ---- */

enum { STOPPED = 0, PLAYING = 1, PAUSED = 2 }; /* the now file's state: AVRCP's order, as q2ui reads it */

static struct {
    int ids[QUEUE_MAX], order[QUEUE_MAX], n, at; /* order: the play order (shuffled or not); at indexes it */
    int shuffle;
    int state, loaded;           /* loaded: a song was sent and has not ended */
    int pos_ms, len_s, volume;
    int errors;                  /* songs in a row that did not open */
    int expect_cut;              /* a set-nexturl or mcl-stop was sent: its answer is no song's end */
    char title[256], artist[256], album[256], file[1024];
    char row_url[1024];          /* a played-as-paths song's library row's fileurl, "" with none */
    int cue_start, cue_end;      /* a CUE track's span in its file, seconds (docs/playd.md#cue-tracks); cue_end 0: the file's end */
    char **paths;                /* a server list's answer: the app's m3u, played as paths in place of ids (np of them) */
    int np;
    int offline;                 /* the list played by q2playd itself: its server rows by their offline copies */
    unsigned seq;                /* moves with every change of what is written */
    unsigned list;               /* moves with each new queue (a play, a source's start and end): the now file's qlist */
} q = {.volume = 24};
/* the queue file's (queue_write): its gen and content's hash, and its lines' first index into the play order and count */
static struct { unsigned gen, hash; int start, listed; } ql;
/* the play mode (docs/playd.md#the-play-mode, pm_shuffle): stock's MCL_MODE and Now Playing's two keys */
static struct { int mode, shuf_one, rep_off; } pm;

/* A server list's answer as it grows (docs/playd.md#the-answer-as-it-grows): the app's m3u, read again when it changes,
 * its entries taken in order up to the first whose file is not there yet (want), as the firmware's m3u_songs. next
 * counts the entries taken or passed over, so the app may rewrite the lines after them. waiting: the queue has played
 * up to want, which plays once it lands. */
static struct {
    int on, next, waiting;
    char file[300], want[360];
    long long stamp, stream; /* the m3u's, and the app's .stream's */
    char app[64];  /* whose answer it is, and the seq its .play carried: Download Ahead's .ahead is written for them */
    unsigned seq;
} mq;

static unsigned long long now_written_at;
static unsigned now_written_seq = ~0u;

/* ---- the library: stock's songtable (docs/internals.md#library) ---- */

#define CAT_ID_BASE 0x40000000 /* server rows' ids (q2libd, patch/catalogue.c) */

/* Songs queued by their card path (an app's .queue, play paths and play folder: docs/playd.md#an-apps-queue), which
 * need not be the library's: in q.ids as -1 less their place here, so the queue keeps ids and Play Next, Up Next and
 * Shuffle work on them as on the library's. A play of a new queue empties it (pq_reset), and it holds QUEUE_MAX. */
static struct {
    char **p;
    int n;
} pq;
static void pq_reset(void) {
    for (int i = 0; i < pq.n; ++i) free(pq.p[i]);
    free(pq.p), pq.p = 0, pq.n = 0;
}
static int pq_add(const char *p) { /* its id, 0 with no room */
    char **g = pq.n < QUEUE_MAX ? realloc(pq.p, (size_t)(pq.n + 1) * sizeof *g) : 0;
    if (!g || !(g[pq.n] = strdup(p))) return pq.p = g ? g : pq.p, 0;
    pq.p = g;
    return -1 - pq.n++;
}
static const char *pq_path(int id) { return id < 0 && -1 - id < pq.n ? pq.p[-1 - id] : 0; }
static int shown_id(int id) { return id < 0 ? 0 : id; } /* a song queued by its path is shown as id 0, as one played as a path */
static void path_tags(const char *p);

/* A server row's offline copy (servermeta's local, docs/libd.md#offline-copies) into out: 1 with one */
static int copy_of(int id, char *out, size_t room) {
    sqlite3 *db;
    sqlite3_stmt *st;
    int ok = 0;
    if (sqlite3_open_v2(cat_path, &db, SQLITE_OPEN_READONLY, 0) == SQLITE_OK &&
        sqlite3_prepare_v2(db, "select local from servermeta where id = ? and local is not null", -1, &st, 0) == SQLITE_OK) {
        sqlite3_bind_int(st, 1, id);
        if (sqlite3_step(st) == SQLITE_ROW && sqlite3_column_text(st, 0))
            snprintf(out, room, "%s", (const char *)sqlite3_column_text(st, 0)), ok = 1;
        sqlite3_finalize(st);
    }
    sqlite3_close(db);
    return ok;
}

/* id's row into q: its path, title, artist and album. In a list played offline a server row's path is its copy's, and
 * row_url its own fileurl (its cover's). */
static int song_lookup(int id) {
    sqlite3 *db;
    sqlite3_stmt *st;
    int ok = 0, server = id >= CAT_ID_BASE;
    q.title[0] = q.artist[0] = q.album[0] = q.file[0] = q.row_url[0] = 0;
    q.cue_start = q.cue_end = 0;
    if (id < 0) return pq_path(id) ? path_tags(pq_path(id)), 1 : 0;
    if (sqlite3_open_v2(server ? cat_path : db_path, &db, SQLITE_OPEN_READONLY, 0) != SQLITE_OK) {
        logf_("cannot read %s", server ? cat_path : db_path);
        sqlite3_close(db);
        return 0;
    }
    /* a card row's time and time_end are stock's CUE start and end (docs/libd.md#cue-sheets): the end is a cut only
     * where the file's next track starts, as demo cuts one; a whole file's end is its own */
    if (sqlite3_prepare_v2(db, server ? "select fileurl, name, songer, album, 0, 0 from servertable where id = ?"
                                      : "select fileurl, name, songer, album, max(ifnull(time, 0), 0), case when exists"
                                        " (select 1 from songtable n where n.fileurl = s.fileurl and n.id <> s.id and"
                                        " n.time = s.time_end and s.time_end > s.time) then time_end else 0 end"
                                        " from songtable s where id = ?",
                           -1, &st, 0) == SQLITE_OK ||
        /* a songtable without stock's time columns (a test's stand-in): whole files */
        (!server && sqlite3_prepare_v2(db, "select fileurl, name, songer, album, 0, 0 from songtable where id = ?", -1, &st, 0) == SQLITE_OK)) {
        sqlite3_bind_int(st, 1, id);
        if (sqlite3_step(st) == SQLITE_ROW && sqlite3_column_text(st, 0)) {
            snprintf(q.file, sizeof q.file, "%s", (const char *)sqlite3_column_text(st, 0));
            snprintf(q.title, sizeof q.title, "%s", sqlite3_column_text(st, 1) ? (const char *)sqlite3_column_text(st, 1) : "");
            snprintf(q.artist, sizeof q.artist, "%s", sqlite3_column_text(st, 2) ? (const char *)sqlite3_column_text(st, 2) : "");
            snprintf(q.album, sizeof q.album, "%s", sqlite3_column_text(st, 3) ? (const char *)sqlite3_column_text(st, 3) : "");
            q.cue_start = sqlite3_column_int(st, 4), q.cue_end = sqlite3_column_int(st, 5);
            ok = 1;
        }
        sqlite3_finalize(st);
    }
    sqlite3_close(db);
    char copy[1024];
    if (ok && server && q.offline && copy_of(id, copy, sizeof copy))
        snprintf(q.row_url, sizeof q.row_url, "%s", q.file), snprintf(q.file, sizeof q.file, "%s", copy);
    return ok;
}

/* ---- the cover (docs/playd.md#the-cover) ----
 * The song's cover is copied to /tmp/externpic.jpg, where stock's cover thread leaves it and q2ui reads it (written
 * beside and renamed); none, and the file is removed. A card song's is q2libd's (library.db's vamp_cover), a server
 * song's its app's covers/<album id>.jpg (docs/server-library.md#covers); a song of an app's m3u, its row's: the
 * card song of that path, or the server row of a Stream Cache copy's sid. */
static void cover_lookup(int id, const char *file, char *out, size_t room) {
    sqlite3 *db;
    sqlite3_stmt *st;
    const char *pre = "/mnt/mmc/.", *cat;
    out[0] = 0;
    if (!*file) return;
    if ((id >= 0 && (unsigned)id >= CAT_ID_BASE) || (id < 0 && strstr(file, "/cat/") && !strncmp(file, pre, strlen(pre)))) {
        /* a server row: /mnt/mmc/.<app>/cat/<album id>/<sid>.<suffix> */
        const char *alb, *end;
        if (!strncmp(file, pre, strlen(pre)) && (cat = strstr(file, "/cat/")) && (end = strchr(alb = cat + 5, '/')))
            snprintf(out, room, "%.*s/covers/%.*s.jpg", (int)(cat - file), file, (int)(end - alb), alb);
        return;
    }
    if (sqlite3_open_v2(db_path, &db, SQLITE_OPEN_READONLY, 0) == SQLITE_OK &&
        sqlite3_prepare_v2(db, id >= 0 ? "select file from vamp_cover where id = ?1"
                                       : "select c.file from songtable s join vamp_cover c on c.id = s.id where s.fileurl = ?2",
                           -1, &st, 0) == SQLITE_OK) {
        sqlite3_bind_int(st, 1, id), sqlite3_bind_text(st, 2, file, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW && sqlite3_column_text(st, 0)) snprintf(out, room, "%s", (const char *)sqlite3_column_text(st, 0));
        sqlite3_finalize(st);
    }
    sqlite3_close(db);
}

static void set_cover(int id, const char *file) {
    char from[700], tmp[400];
    cover_lookup(id, file, from, sizeof from);
    FILE *in = *from ? fopen(path(from), "rb") : 0;
    snprintf(tmp, sizeof tmp, "%s.q2playd", path("/tmp/externpic.jpg"));
    FILE *out = in ? fopen(tmp, "wb") : 0;
    char b[16384];
    size_t n;
    int ok = out != 0;
    while (ok && (n = fread(b, 1, sizeof b, in)) > 0) ok = fwrite(b, 1, n, out) == n;
    if (in) fclose(in);
    if (out) {
        int bad = fclose(out) || !ok || rename(tmp, path("/tmp/externpic.jpg"));
        if (bad) unlink(tmp), ok = 0;
    }
    if (!ok) unlink(path("/tmp/externpic.jpg"));
}

/* ---- the player's socket ---- */

static int listen_fd = -1, player = -1, push_fd = -1, cmdq_fd = -1, api_fd = -1;
static char rx[RX];
static size_t rx_n;

static void player_send(const char *name, const char *arg) {
    char m[1200];
    int n = snprintf(m, sizeof m, "{%s\\%s}", name, arg);
    if (player < 0 || n <= 0 || n >= (int)sizeof m) return;
    if (send(player, m, (size_t)n, MSG_NOSIGNAL) != n) logf_("send to the player failed: %s", strerror(errno));
}

/* set-songurl or set-nexturl as demo's mclStartPlayer builds it (docs/player.md#commands): the start (ss, seconds), the
 * cache in KB by the file's kind and its fill percent, the Gapless setting, the Q2's hardware type 17; set-gapless as
 * mclAutoChange sends it, its cache -1 and no hardware type. */
static int gapless_on(void);
static void speed_for(const char *file);
static void send_song(const char *cmd, const char *file, int ss) {
    if (strcmp(cmd, "set-gapless")) speed_for(file); /* a song opened: its folder's speed first (a preload has it) */
    char url[1100], arg[1200];
    size_t j = 0;
    for (const char *p = file; *p && j + 6 < sizeof url; ++p)
        if (*p == '}') j += (size_t)snprintf(url + j, sizeof url - j, "%%0x7d");
        else url[j++] = *p;
    url[j] = 0;
    const char *dot = strrchr(file, '.');
    int cache = 512, fill = 20;
    if (dot && (!strcasecmp(dot, ".ape") || !strcasecmp(dot, ".flac"))) cache = 1024;
    if (dot && (!strcasecmp(dot, ".dff") || !strcasecmp(dot, ".dsf") || !strcasecmp(dot, ".iso"))) cache = 4096, fill = 50;
    if (!strcmp(cmd, "set-gapless")) snprintf(arg, sizeof arg, "%s|ss=%d|-1|%d|%d|90", url, ss, fill, gapless_on());
    else snprintf(arg, sizeof arg, "%s|ss=%d|%d|%d|%d|17|90", url, ss, cache, fill, gapless_on());
    player_send(cmd, arg);
}

/* ---- Gapless (docs/playd.md#gapless) ----
 * demo's mclAutoChange: with [PLAYSET] GAPLESS on, a song of 3 s or more less than 6 s from its end has the next song
 * sent ahead as set-gapless, never a DSD file (.dsf, .dff, .iso) either side; the player opens it on its own thread and
 * plays it at the end with nothing between, so the end's exit sends nothing (mclNextSong(1) only moves its index). Any
 * other change of what plays next first sends mcl-closegapless, as stock's queue edits do. */
#define GAPLESS_MIN_S 3
#define GAPLESS_AHEAD_S 6
static struct { int sent, at; } gl;
static void gapless_forget(void) {
    if (gl.sent) player_send("mcl-closegapless", "null"), gl.sent = 0;
}

/* ---- Speed per folder (docs/playd.md#speed) ----
 * Today's Vamp's (patch/playback.c speed_read, ringnav_speed): stock's play speed, 0 to 3 (1, 1.25, 1.5 and 2 times),
 * kept per parent folder, so each book or podcast keeps its own. /mnt/data/ringnav-speed-%08x, the folder's FNV-1a with
 * fnv's separator (coverflow.c fnv), holds the folder's full path, zero-padded to 1024 bytes, and the mode as a 32-bit
 * word; one whose path is not the folder's (a hash's collision) or whose mode is past 3 reads as normal speed. A song
 * with no folder (a stream's URL) takes a speed for itself alone, unsaved. The player keeps the last speed it was sent
 * (stock's decoder does), so a song's start sends its folder's when it is not the one the player has; a preload
 * across a change of speed is not sent (ringnav_open_preload), since a preloaded song opens at the speed it was
 * opened at. */
#define SPEED_FOLDER 1024
typedef struct {
    char folder[SPEED_FOLDER];
    unsigned mode;
} folder_speed;
_Static_assert(sizeof(folder_speed) == 1028, "playback.c's folder_speed");
static struct {
    int mode;              /* the song playing's */
    int sent;              /* what the player was last sent: 0 for one just connected, as it starts */
    char file[1100];       /* the song mode is for */
} sp;

static int speed_folder(const char *file, char folder[SPEED_FOLDER]) { /* playback.c speed_folder: through the last '/' */
    const char *end = file && *file == '/' ? strrchr(file, '/') : 0;
    size_t n = end ? (size_t)(end - file) + 1 : 0;
    if (!end || n >= SPEED_FOLDER || !end[1]) return 0;
    memset(folder, 0, SPEED_FOLDER), memcpy(folder, file, n);
    return 1;
}

static unsigned fnv(unsigned h, const void *p, size_t n);
static void speed_file(char *out, size_t room, const char *folder) {
    snprintf(out, room, "/mnt/data/ringnav-speed-%08x", fnv(2166136261u, folder, strlen(folder)) * 16777619u);
}

static int speed_saved(const char *file) {
    char folder[SPEED_FOLDER], rel[64];
    folder_speed saved;
    if (!speed_folder(file, folder)) return 0;
    speed_file(rel, sizeof rel, folder);
    FILE *f = fopen(path(rel), "rb");
    int ok = f && fread(&saved, sizeof saved, 1, f) == 1;
    if (f) fclose(f);
    return ok && !saved.folder[SPEED_FOLDER - 1] && !strcmp(saved.folder, folder) && saved.mode < 4 ? (int)saved.mode : 0;
}

static void speed_send(void) {
    char m[4];
    if (player < 0 || sp.mode == sp.sent) return;
    snprintf(m, sizeof m, "%d", sp.mode);
    player_send("mcl-playspeed", m);
    sp.sent = sp.mode;
}

/* file about to open: its folder's speed, or a folderless song's own as set while it played (an output's move opens
 * the same song again) */
static void speed_for(const char *file) {
    if (strcmp(file, sp.file)) {
        snprintf(sp.file, sizeof sp.file, "%s", file);
        sp.mode = speed_saved(file);
    }
    speed_send();
}

/* Q2PLAY/1 `speed MODE`: the song playing's folder keeps it (written whole beside and renamed); a song with no
 * folder takes it alone. A preload, opened at the old speed, is closed. -1 when it could not be saved: nothing
 * changes. */
static int speed_set(int mode) {
    char rel[64], tmp[80];
    folder_speed saved;
    if (mode < 0 || mode > 3 || !q.loaded) return -1;
    if (speed_folder(q.file, saved.folder)) {
        saved.mode = (unsigned)mode;
        speed_file(rel, sizeof rel, saved.folder);
        snprintf(tmp, sizeof tmp, "%s.tmp", rel);
        FILE *f = fopen(path(tmp), "wb");
        int ok = f && fwrite(&saved, sizeof saved, 1, f) == 1;
        if (f && (fflush(f) || fsync(fileno(f)))) ok = 0;
        if (!f || fclose(f) || !ok || rename(path(tmp), path(rel))) return unlink(path(tmp)), -1;
    }
    snprintf(sp.file, sizeof sp.file, "%s", q.file);
    sp.mode = mode;
    gapless_forget();
    speed_send();
    ++q.seq;
    return 0;
}

/* The song at q.order[q.at] to the player: set-songurl when nothing plays, set-nexturl to cut the one that does. */
/* A Stream Cache copy's app and sid: /mnt/mmc/.<app>/stream/.../<title> [<sid>].<suffix> (patch/stream_path.h); 0 for
 * any other path. */
static int stream_sid(const char *p, char *app, size_t an, char *sid, size_t sn) {
    const char *pre = "/mnt/mmc/.", *a = p + strlen(pre), *s, *o, *c;
    if (strncmp(p, pre, strlen(pre)) || !(s = strchr(a, '/')) || strncmp(s, "/stream/", 8)) return 0;
    if (!(o = strrchr(p, '[')) || !(c = strchr(o, ']')) || c == o + 1 || strchr(o, '/')) return 0;
    for (const char *k = o + 1; k < c; ++k)
        if (!isalnum((unsigned char)*k) && *k != '-' && *k != '_') return 0;
    snprintf(app, an, "%.*s", (int)(s - a), a), snprintf(sid, sn, "%.*s", (int)(c - o - 1), o + 1);
    return 1;
}

/* the row of a song played as a path, by its fileurl (q.paths' songs: the app's m3u): 1 with it in q */
static int row_of(const char *db_file, const char *sql, const char *arg) {
    sqlite3 *db;
    sqlite3_stmt *st;
    int ok = 0;
    if (sqlite3_open_v2(db_file, &db, SQLITE_OPEN_READONLY, 0) == SQLITE_OK && sqlite3_prepare_v2(db, sql, -1, &st, 0) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, arg, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW) {
            for (int i = 0; i < 3; ++i) {
                const char *t = (const char *)sqlite3_column_text(st, i);
                snprintf(i == 0 ? q.title : i == 1 ? q.artist : q.album, sizeof q.title, "%s", t ? t : "");
            }
            const char *u = (const char *)sqlite3_column_text(st, 3);
            snprintf(q.row_url, sizeof q.row_url, "%s", u ? u : "");
            ok = 1;
        }
        sqlite3_finalize(st);
    }
    sqlite3_close(db);
    return ok;
}

/* A played-as-paths song: its card row's title, artist and album; an offline copy's (servermeta's local) or a Stream
 * Cache copy's (by the sid in its name) its server row's; else the file's name as the title. */
static void path_tags(const char *p) { /* a song queued by its path (pq) is named the same way */
    const char *base = strrchr(p, '/');
    char app[64], sid[128], like[300];
    snprintf(q.file, sizeof q.file, "%s", p);
    q.row_url[0] = 0, q.cue_start = q.cue_end = 0;
    if (row_of(db_path, "select name, songer, album, fileurl from songtable where fileurl = ?1", p)) return;
    if (row_of(cat_path, "select s.name, s.songer, s.album, s.fileurl from servertable s join servermeta m on m.id = s.id"
                         " where m.local = ?1", p))
        return;
    if (stream_sid(p, app, sizeof app, sid, sizeof sid)) {
        snprintf(like, sizeof like, "/mnt/mmc/.%s/cat/%%/%s.%%", app, sid);
        if (row_of(cat_path, "select name, songer, album, fileurl from servertable where fileurl like ?1", like)) return;
    }
    snprintf(q.title, sizeof q.title, "%s", base ? base + 1 : p);
    q.artist[0] = q.album[0] = 0;
}
static int path_lookup(int at) { return path_tags(q.paths[at]), 1; }

/* Now Playing while a grown answer waits for mq.want: that song, by its row as path_lookup finds it, nothing sent */
static void path_lookup_want(void) {
    char *p[1] = {mq.want}, **was = q.paths;
    q.paths = p;
    path_lookup(0);
    q.paths = was, q.pos_ms = 0, q.len_s = 0, ++q.seq;
}

/* The queue's song at `at` from ss seconds (a queue given back after a source starts where it was put aside). */
static void resume_leave(void), dac_ready(void);
/* A-B Repeat (docs/playd.md#a-b-repeat): stock's g_repeatinfo, A and B in seconds of the song playing (a CUE track's
 * own), -1 not set; media_info past B seeks back to A, as check_abrepeatmode does. A song's start, a stop and a source
 * clear both. */
static struct { int a, b; } ab = {-1, -1};
static void ab_clear(void) {
    if (ab.a >= 0 || ab.b >= 0) ab.a = ab.b = -1, ++q.seq;
}

/* Up Next's Playing Next (docs/playd.md#up-next): the places right after the cursor that Play Next and Play Last
 * queued, q.order[q.at + 1] to q.order[q.at + pn], as today's Vamp keeps them (patch/playback.c's pending list,
 * PEND_LIMIT): a song played from it leaves it; Previous, a pick elsewhere, a new queue or play mode and a source end
 * it, its songs staying where they stand. */
#define PEND_LIMIT 64
#define UPNEXT_MAX 500 /* songs one queue list answers (upnext.c lists UN_ROWS at most) */
static int pn;
/* Where the queue came from, for Up Next's "From <source>" (upnext.c un_source_take): play's from=KIND:NAME, KIND a
 * lowercase word the UI chose and NAME decoded; empty for a queue no play named. A new queue clears it (play_ids, Play
 * Next into nothing); a source leaves it to the queue it puts aside. Not kept across a restart, so a kept queue brought
 * back at the start has none, as today's has none. */
static struct { char kind[16], name[256]; } qsrc;

static int start_from(int at, int ss) {
    ab_clear();
    resume_leave(); /* the song read before keeps its place; the one started is read anew */
    gapless_forget();
    while (at >= 0 && at < q.n) {
        q.at = at;
        if (q.paths ? path_lookup(at) : song_lookup(q.ids[q.order[at]])) {
            int cut = q.loaded;
            dac_ready();
            send_song(cut ? "set-nexturl" : "set-songurl", q.file, q.cue_start + ss);
            set_cover(q.paths ? -1 : q.ids[q.order[at]], q.paths || *q.row_url ? q.row_url : q.file);
            q.expect_cut = cut;
            q.loaded = 1, q.state = PLAYING, q.pos_ms = ss * 1000, q.len_s = 0;
            ++q.seq;
            return 0;
        }
        logf_("no song %d in the library", q.ids[q.order[at]]);
        if (++q.errors >= ERRORS_MAX) break;
        ++at, ss = 0;
    }
    return -1;
}

static int start_at(int at) { return start_from(at, 0); }

/* A source (docs/playd.md#sources-and-audio-focus): one URL a Q2PLAY/1 client plays with audio focus, the queue put
 * aside meanwhile, as it was, and given back when the source ends. holder is the client's slot in cl[]; song 1 while
 * the source is a library song's clip (source song ID, docs/playd.md#a-songs-clip). */
static struct {
    int on, holder, song;
    int ids[QUEUE_MAX], order[QUEUE_MAX], n, at, shuffle, offline, state, pos_ms, len_s;
    char **paths;
    int np;
} src;
static void source_end(const char *why);
static void source_drop(void);

static void stop(void) {
    gapless_forget();
    ab_clear();
    if (q.loaded) {
        player_send("mcl-stop", "null");
        q.expect_cut = 1;
    }
    q.loaded = 0, q.state = STOPPED, q.pos_ms = 0;
    ++q.seq;
}

/* A song ended on its own (played out, or did not open): the next, or the queue's end. */
static void reshuffle(int first);
static int pm_shuffle(void);

static int gapless_took(void);
static void ended_at(int error, int cue);
static void ended(int error) { ended_at(error, 0); }
/* cue: a CUE track's end, its file still playing (docs/playd.md#cue-tracks): the next song cuts it as set-nexturl does
 * a song changed by hand, and a queue's end stops it */
static void sleep_ended(int error);
static void ended_inner(int error, int cue);
static void ended_at(int error, int cue) {
    ended_inner(error, cue);
    sleep_ended(error);
}
static void ended_inner(int error, int cue) {
    logf_("song %d %s", q.n && !q.paths ? q.ids[q.order[q.at]] : 0, error ? "did not play" : cue ? "ended (its CUE end)" : "ended");
    if (!error && !cue && !src.on && gapless_took()) return; /* the player plays the preloaded song on alone */
    gl.sent = 0;
    q.loaded = cue;
    if (src.on) { /* a source's URL: its holder is told and the queue given back */
        source_end(error ? "error" : "end");
        return;
    }
    q.errors = error ? q.errors + 1 : 0;
    if (!error && pm.mode == 1 && q.n && !start_at(q.at)) return; /* Repeat One: the song again */
    if (q.errors < ERRORS_MAX && q.at + 1 < q.n && (pn -= pn > 0, !start_at(q.at + 1))) return;
    pn = 0;
    /* Repeat All, and stock's Shuffle, which never ends: the queue again from its first song (a shuffle's drawn again) */
    if (q.errors < ERRORS_MAX && (pm.mode == 3 || pm.mode == 2) && q.n && !q.paths) {
        if (q.shuffle) reshuffle(0);
        if (!start_at(0)) return;
    }
    if (q.errors < ERRORS_MAX && q.paths && mq.on && *mq.want) { /* the next not there yet: it plays once it lands */
        mq.waiting = 1, q.at = q.n - 1;
        logf_("waiting for %s", mq.want);
        path_lookup_want();
        return;
    }
    player_send("mcl-orderstop", "null");
    if (cue) q.loaded = 0, q.expect_cut = 1; /* the file stopped here: its close is no song's end */
    q.state = STOPPED, q.pos_ms = 0;
    ++q.seq;
}

static void listen_tick(int sec, int len), resume_tick(int sec, int len), gapless_tick(int sec, int len);
static int scan_holds(void);

static void player_message(const char *name, const char *arg) {
    if (!strcmp(name, "player-status")) {
        if (!strcmp(arg, "exit") || !strcmp(arg, "error")) {
            if (q.expect_cut) q.expect_cut = 0; /* the cut song's close came as an end: the next song is already sent */
            else ended(!strcmp(arg, "error"));
        }
    } else if (!strcmp(name, "player-nextstatus") || !strcmp(name, "player-stopstatus")) {
        q.expect_cut = 0;
    } else if (!strcmp(name, "media-info") && strcmp(arg, "no-playing-status")) {
        int rate, len, pos;
        if (sscanf(arg, "%*d|%d|%d|%d", &rate, &len, &pos) == 3 && q.loaded) {
            if (q.cue_end && pos >= q.cue_end && !src.on) { /* the next track's start: demo ends this one there */
                ended_at(0, 1);
                return;
            }
            if (q.cue_start || q.cue_end) { /* the track's own place and length, not its file's */
                len = (q.cue_end ? q.cue_end : len) - q.cue_start, pos -= q.cue_start;
                if (len < 0) len = 0;
                if (pos < 0) pos = 0;
            }
            if (len != q.len_s) q.len_s = len, ++q.seq;
            if (ab.b >= 0 && pos >= ab.b && !src.on && !scan_holds()) { /* past B: back to A */
                char s[16];
                snprintf(s, sizeof s, "%d", q.cue_start + ab.a);
                player_send("mcl-seek", s);
                q.pos_ms = ab.a * 1000, ++q.seq;
                return;
            }
            if (pos * 1000 != q.pos_ms && !scan_holds()) q.pos_ms = pos * 1000, ++q.seq;
            listen_tick(pos, len), resume_tick(pos, len);
            if (!q.cue_end && ab.b < 0) gapless_tick(pos, len); /* a preload would play only at the file's end, past the track's,
                                                              * or never, looped short of it */
        }
    }
}

static void player_read(void) {
    ssize_t got = recv(player, rx + rx_n, sizeof rx - 1 - rx_n, 0);
    if (got <= 0) {
        logf_("the player went away");
        close(player), player = -1, rx_n = 0;
        if (q.loaded) q.loaded = 0, q.state = STOPPED, ++q.seq; /* runsv starts it again; nothing plays */
        if (src.on) source_end("error");
        return;
    }
    rx_n += (size_t)got;
    rx[rx_n] = 0;
    char *p = rx;
    for (char *open; (open = strchr(p, '{'));) {
        char *close_ = strchr(open, '}');
        if (!close_) { p = open; break; }
        *close_ = 0;
        char *bs = strchr(open + 1, '\\');
        if (bs) *bs = 0, player_message(open + 1, bs + 1);
        p = close_ + 1;
    }
    if (!strchr(p, '{')) p = rx + rx_n; /* nothing but noise left */
    rx_n -= (size_t)(p - rx);
    memmove(rx, p, rx_n);
    if (rx_n >= sizeof rx - 1) rx_n = 0; /* a message no longer than the buffer: dropped, as both stock sides do */
}

static void ask_status(void) {
    if (player >= 0 && q.loaded) {
        player_send("player-status", "request");
        player_send("media-info", "get-music-info");
    }
}

/* ---- the DAC's volume (docs/playd.md#the-volume) ----
 * The CS43131s' volume, as stock's mclSetLocalVol sets it: one ioctl on /dev/shanling_dac (codec_cs43131.ko), its
 * argument the left channel's level in bits 8-15 and the right's in bits 0-7, each on the same 0 to 100 scale as the
 * volume itself; the driver maps that to the chips' attenuation. Sent at the start and at each change while the DAC is
 * the output. */
#define DAC_SET_VOLUME 0xc0044d00u

static void dac_volume_open(void) {
    if (dac < 0 && !dac_missing) {
        dac = open(path("/dev/shanling_dac"), O_RDWR | O_CLOEXEC);
        if (dac < 0) dac_missing = 1, logf_("no /dev/shanling_dac: the volume is kept and shown, not set");
    }
}
static void dac_volume(void) {
    dac_volume_open();
    if (dac < 0) return;
    int both = (q.volume & 0xff) << 8 | (q.volume & 0xff);
    if (ioctl(dac, DAC_SET_VOLUME, &both) < 0) logf_("the DAC refused volume %d: %s", q.volume, strerror(errno));
}

/* ---- the volume's settings, in stock's config.ini (docs/playd.md#the-volume) ----
 * [PLAYSET] VOLUME (the level), MAXVOLUME (a cap, 100 when absent), BOOTVOLFLAG and BOOTVOLUME (Default Volume: the
 * level every boot starts at). Read at the start; VOLUME written back VOLUME_SAVE_MS after the last change, the file
 * rewritten whole with that one line changed, so stock and today's Vamp read it as before. */
#define VOLUME_SAVE_MS 2000
static int max_volume = 100;
static unsigned long long volume_dirty_at;
/* The output (docs/playd.md#the-output): 0 the DAC, 1 Bluetooth, as q2player's mcl-setoutputway; on Bluetooth soft is
 * the player's own gain, else unity in the player and the level the headset's (absolute volume, q2btd's). Each output
 * keeps its own level, as today's Vamp does: [PLAYSET] VOLUME the DAC's, BT_VOLUME Bluetooth's (-1 until saved: the
 * DAC's then). */
static int way, soft, other_volume = -1;

/* ---- the DAC's output (docs/playd.md#the-dacs-output) ----
 * As stock's config_outputchannel(g_headset_output, 2), which player_start, player_play_pause, player_change_music and
 * a paused seek call before the player plays: on the DAC, the headset mode for the jack in use (mclSetHeadsetMode,
 * ioctl DAC_HEADSET: 1 the 4.4 mm jack when it is plugged, else 0 the 3.5 mm, check_outputdevice's choice) and the DAC
 * powered (mclSetDacPwr, DAC_POWER 1, the Q2's case of it). A plug while playing does the same (config_po_output,
 * config_bal_output); 30 s with nothing playing powers it off (check_dacoff_state, a count each second to 31), and so
 * do an output other than the DAC and q2playd's end (into_poweroff's and device_reboot's). The jacks are q2sysd's, in /run/vamp/jack ("po=N bal=N"). */
#define DAC_HEADSET 0xc0044d1cu
#define DAC_POWER 0xc0044d1au
#define DAC_OFF_S 31
static void dac_volume(void), dac_volume_open(void), read_small(const char *p, char *out, size_t room);
static struct { int on, bal, po, po_known; char seen[64]; unsigned long long idle_at; } dp;
static int dac_io(unsigned long req, int v) {
    dac_volume_open();
    if (dac < 0) return -1;
    if (ioctl(dac, req, &v) < 0) return logf_("the DAC refused 0x%lx %d: %s", req, v, strerror(errno)), -1;
    return 0;
}
static int jack_read(void) { /* 1 when the file says something new (read whole: a plug can keep its size and second) */
    char b[64] = "";
    read_small(path("/run/vamp/jack"), b, sizeof b);
    if (!strcmp(b, dp.seen)) return 0;
    memcpy(dp.seen, b, sizeof b);
    int po = -1, bal = -1; /* q2sysd's "po=N bal=N": 1 plugged, 0 not, -1 not read yet */
    sscanf(b, "po=%d bal=%d", &po, &bal);
    dp.bal = bal == 1, dp.po = po == 1;
    dp.po_known = (po == 0 || po == 1) && (bal == 0 || bal == 1); /* Headphones Required's (out_any) */
    return 1;
}
/* before the player plays on the DAC: the jack's mode and the power */
static void dac_ready(void) {
    if (way) return;
    jack_read();
    dac_io(DAC_HEADSET, dp.bal ? 1 : 0); /* every time, as stock's are: the driver's to keep */
    if (!dac_io(DAC_POWER, 1)) dp.on = 1;
    dp.idle_at = 0;
}
static void dac_off(void) {
    if (dp.on && !dac_io(DAC_POWER, 0)) dp.on = 0;
}
/* each time round the loop: a plug while playing readies the jack; 30 s not playing powers the DAC off */
static void dac_poll(unsigned long long t) {
    if (way) return;
    int bal = dp.bal, moved = jack_read();
    if (q.state == PLAYING) {
        if (moved && dp.bal != bal) dac_ready();
        dp.idle_at = 0;
        return;
    }
    if (!dp.on) return;
    if (!dp.idle_at) dp.idle_at = t | 1;
    else if (t >= dp.idle_at + DAC_OFF_S * 1000ull) dac_off(), logf_("the DAC powered off: %d s with nothing playing", DAC_OFF_S);
}

/* ---- Headphones Required, always on (docs/playd.md#headphones-required) ----
 * Today's Vamp holds stock's switch on (patch/output_rule.c): a start with nothing to play to is refused
 * (check_forbid_play_no_headset), and the outputs are has_valid_output_device's (either jack, a Bluetooth link with its
 * codec up, a USB DAC) and the car's USB audio (usb_car.c usb_car_output). Here: either jack by q2sysd's /run/vamp/jack;
 * Bluetooth while q2btd has the music there (`output bluetooth`, sent only while the device's A2DP PCM is up); the car
 * while q2-iap's /tmp/q2-iap.audio is there, or for USB_CAR_RELINK_MS after it went while a relink (/tmp/q2car.relink)
 * was under way. A refusal is answered NO_OUTPUT (Q2PLAY/1 `err nooutput`, the FIFO's 1) and shown as stock's gate
 * shows it, wherever the start came from: Q2UI/1 `toast`, today's words. ponytail: a jack not read yet (no file, or
 * q2sysd's -1) counts as an output, so a Q2 with no q2sysd (the emulator) still plays; stock's USB DAC (the Q2 a USB
 * host) is not on VampOS, and an AirPlay speaker is not an output, as on today's Vamp. */
#define NO_OUTPUT (-4)
#define CAR_AUDIO "/tmp/q2-iap.audio"   /* q2_iap.c car_file: the car takes the player's audio */
#define CAR_RELINK "/tmp/q2car.relink"  /* q2_iap.c relink_file: a lost link's relink under way */
#define CAR_RELINK_MS 30000             /* usb_car.c USB_CAR_RELINK_MS */
#define NO_OUTPUT_TOAST "Connect%20headphones%20or%20Bluetooth%20to%20play" /* tools/build.py LABELS msg_noheadset */
static struct { int audio; unsigned long long gone_at; } car;

static int out_any(void) {
    jack_read();
    return !dp.po_known || dp.po || dp.bal || way || car.gone_at || access(path(CAR_AUDIO), F_OK) == 0;
}

static void out_toast(void) { /* Q2UI/1 (docs/platform/notices.md), q2ui's ui/notice.c; dropped when q2ui is not up */
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    snprintf(a.sun_path, sizeof a.sun_path, "%s", path("/run/vamp/ui.sock"));
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return;
    static const char say[] = "Q2UI/1\ntoast " NO_OUTPUT_TOAST "\n";
    if (!connect(fd, (struct sockaddr *)&a, sizeof a)) (void)!send(fd, say, sizeof say - 1, MSG_NOSIGNAL);
    close(fd);
}

/* the gate before a start: 0 to go on, NO_OUTPUT refused (logged and shown) */
static int out_gate(const char *what) {
    if (out_any()) return 0;
    logf_("%s refused: nothing to play to (Headphones Required)", what);
    out_toast();
    return NO_OUTPUT;
}

/* a start the Q2 makes itself (a restart after an output change, a deleted song's successor): it starts and pauses at
 * once with nothing to play to, as stock's player_reconfig, player_save_start and delete_playqueue_file do */
static void out_hold(void) {
    if (q.state != PLAYING || out_any()) return;
    player_send("mcl-pause", "null");
    q.state = PAUSED, ++q.seq;
    logf_("paused: nothing to play to (Headphones Required)");
}

/* each time round: the car's audio followed; its end pauses a song playing with nowhere else to play, at once, or
 * during a relink once the relink is over without it or CAR_RELINK_MS on (usb_car.c usb_car_audio, usb_car_gone) */
static void car_poll(unsigned long long t) {
    int audio = access(path(CAR_AUDIO), F_OK) == 0, gone = 0;
    if (audio) car.audio = 1, car.gone_at = 0;
    else if (car.audio) {
        car.audio = 0;
        if (access(path(CAR_RELINK), F_OK)) gone = 1;
        else car.gone_at = t | 1;
    } else if (car.gone_at && (access(path(CAR_RELINK), F_OK) || t >= car.gone_at + CAR_RELINK_MS)) car.gone_at = 0, gone = 1;
    if (gone && q.state == PLAYING && !out_any()) {
        player_send("mcl-pause", "null");
        q.state = PAUSED, ++q.seq;
        logf_("the car's audio gone and nowhere else to play: paused");
    }
}

static int ini_get(const char *text, const char *section, const char *key, int fallback) {
    char head[64];
    snprintf(head, sizeof head, "[%s]", section);
    const char *sec = strstr(text, head);
    if (!sec) return fallback;
    size_t k = strlen(key);
    for (const char *l = strchr(sec, '\n'); l && *++l && *l != '['; l = strchr(l, '\n'))
        if (!strncmp(l, key, k) && l[k] == '=') return atoi(l + k + 1);
    return fallback;
}

static char *read_all(const char *p) {
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    char *b = calloc(1, 65537);
    size_t n = b ? fread(b, 1, 65536, f) : 0;
    fclose(f);
    if (b) b[n] = 0;
    return b;
}

/* The play mode (docs/playd.md#the-play-mode): stock's MCL_MODE, saved as [PLAYSET] PLAYMODE (0 in order, 1 Repeat
 * One, 2 Shuffle, 3 Repeat All), and Now Playing's two controls over it as today's Vamp keeps them (np_bar.c): shuffle
 * under Repeat One ([IPOD] NPSHUFONE) and Off chosen under shuffle ([IPOD] NPREPOFF), since stock's Shuffle never
 * ends. Read at the start (pm, above). */
static int pm_shuffle(void) { return pm.mode == 2 || (pm.mode == 1 && pm.shuf_one); }
static int pm_repeat(void) { /* Car Remote's numbers: 0 Off, 1 One, 2 All */
    return pm.mode == 1 ? 1 : pm.mode == 3 || (pm.mode == 2 && !pm.rep_off) ? 2 : 0;
}

static void volume_load(void) {
    char *t = read_all(path("/mnt/data/config.ini"));
    if (!t) return;
    max_volume = ini_get(t, "PLAYSET", "MAXVOLUME", 100);
    if (max_volume < 0 || max_volume > 100) max_volume = 100;
    int v = ini_get(t, "PLAYSET", "BOOTVOLFLAG", 0) ? ini_get(t, "PLAYSET", "BOOTVOLUME", -1) : ini_get(t, "PLAYSET", "VOLUME", -1);
    if (v >= 0 && v <= 100) q.volume = v > max_volume ? max_volume : v;
    other_volume = ini_get(t, "PLAYSET", "BT_VOLUME", -1); /* Bluetooth's, while the DAC is the output */
    if (other_volume > 100) other_volume = -1;
    pm.mode = ini_get(t, "PLAYSET", "PLAYMODE", 0);
    if (pm.mode < 0 || pm.mode > 3) pm.mode = 0;
    pm.shuf_one = ini_get(t, "IPOD", "NPSHUFONE", 0) != 0, pm.rep_off = ini_get(t, "IPOD", "NPREPOFF", 0) != 0;
    free(t);
}

/* KEY=v in [SECTION], the rest of the file as it was, under the lock every writer of the file takes (ini/q2ini.h,
 * docs/vamp-os.md#user-data): q2gate and q2btd write it too */
static void ini_set(const char *section, const char *key, int v);

/* ---- the EQ switch (docs/playd.md#the-eq-switch): Control Center's EQ circle, as patch/peq_ui.c has it ---- */
static const char *eq_rel = "/mnt/data/peq-active";

/* the mode playing: EQ_OFF with no state saved, as demo reads it (eq_load's defaults) */
static int eq_mode(void) {
    eq_state s;
    eq_load_from(path(eq_rel), &s);
    return s.mode;
}

/* peq_ui.c eq_commit: s, changed from was as read, saved with PEQ's Auto as the cut for every rate, the stock
 * switch's [PLAYSET] EQFLAG written when on and off change (today's Vamp's boot puts the filter in only when it is
 * set) and, with tell, the player told with stock's call, on which it loads the state saved (player/dsp.c
 * dsp_eq_changed). A state that ends as it was is not written and not told, so a file today's editor saved stays as
 * it is byte for byte. -1 when the state is not saved: nothing changes. */
static int eq_commit(const eq_state *was, eq_state *s, int tell) {
    eq_auto_level(s);
    if (!memcmp(was, s, sizeof *s)) return 0;
    if (!eq_save_to(path(eq_rel), s)) return -1;
    if ((was->mode != EQ_OFF) != (s->mode != EQ_OFF)) ini_set("PLAYSET", "EQFLAG", s->mode != EQ_OFF);
    if (tell) player_send("mcl-seteq", "0.000000|0.000000|0.000000|0.000000|0.000000|0.000000|0.000000|0.000000|0.000000|0.000000|1");
    return 0;
}

/* peq_ui.c eq_toggle: on, PEQ as the EQ page's Enabled switch turns it on (a mode on already stays); off, Off; the
 * hold the open page's */
static int eq_switch(int on) {
    eq_state was, s;
    eq_load_from(path(eq_rel), &was);
    if ((was.mode != EQ_OFF) == on) return 0;
    s = was, s.mode = on ? EQ_PEQ : EQ_OFF, s.hold = 0;
    return eq_commit(&was, &s, 1);
}

/* peq_ui.c peq_boot, at the start: Off's comparison preamp (hold) belongs to a page, which cannot survive a restart,
 * and an Auto saved by another version becomes the cut for every rate before anything plays */
static void eq_boot(void) {
    eq_state s;
    if (!eq_load_from(path(eq_rel), &s)) return;
    int changed = eq_auto_level(&s);
    if (s.hold) s.hold = 0, changed = 1;
    if (changed && !eq_save_to(path(eq_rel), &s)) logf_("%s: not saved", eq_rel);
}

static void ini_set(const char *section, const char *key, int v) {
    if (q2ini_set_int(path("/mnt/data/config.ini"), section, key, v) < 0) logf_("[%s] %s not saved: %s", section, key, strerror(errno));
}

static struct { int on, local, limit; } air_vol; /* a speaker playing: the earphones' level and Max Volume kept */

/* the level saved: the earphones' as PLAYSET VOLUME (BT_VOLUME on Bluetooth), an AirPlay speaker's as Q2POD AIRVOL
 * while one plays */
static void volume_save(void) {
    if (air_vol.on) ini_set("Q2POD", "AIRVOL", q.volume);
    else ini_set("PLAYSET", way ? "BT_VOLUME" : "VOLUME", q.volume);
}

/* The level where the output takes it: the DAC's ioctl, or on Bluetooth the player's mcl-setvol (L << 8 | R): the
 * level itself with soft, else 100, which takes the player's volume filter out (docs/player.md#output). */
static void volume_apply(void) {
    char a[16];
    if (!way) {
        dac_volume();
        return;
    }
    snprintf(a, sizeof a, "%d", soft ? q.volume << 8 | q.volume : 100 << 8 | 100);
    player_send("mcl-setvol", a);
}

/* ---- a Bluetooth device's Volume Limit (docs/playd.md#bluetooth-volume-limit) ----
 * Today's Vamp's patch/bt_vol_limit.c, in its file: one "AA:BB:CC:DD:EE:FF 60" line a device with a limit (0 to 99;
 * 100, No Limit, is never stored), "AA:BB:CC:DD:EE:FF gentle" lines (the Volume Curve, q2btd's) and anything else
 * passed over. While the output is Bluetooth to a device q2btd named (`output bluetooth dev=MAC`), the volume's top
 * is the lower of Max Volume and that device's limit, and no client goes past it. The limit pulls the level down
 * without saving it, as BT_VOLUME is every device's; the level it was pulled from (lim.from) is what Bluetooth keeps
 * when it goes and what the next device starts from, until the owner moves the volume. An AirPlay speaker's level is
 * its own: no limit while one plays. */
#define BTLIM_FILE "/mnt/data/q2-btvollimit"
#define BTLIM_LOOK_MS 500 /* how often the file is looked at for a change while a device is the output */
static struct {
    char dev[18];          /* the device the Bluetooth output goes to; "" none named, or the DAC */
    int limit;             /* its limit, 100 for none */
    int from, pulled;      /* the level the limit pulled the volume down from, and to plus 1; 0 none */
    long long mtime, size; /* the file as last read */
    unsigned long long at; /* the last look */
} lim = {.limit = 100};

/* dev's limit in BTLIM_FILE, 100 for none; the file's mtime and size kept for btlim_poll */
static int btlim_read(const char *dev) {
    struct stat st;
    int l = 100;
    lim.mtime = lim.size = -1;
    if (stat(path(BTLIM_FILE), &st) == 0) lim.mtime = (long long)st.st_mtime * 1000000000 + st.st_mtim.tv_nsec, lim.size = st.st_size;
    char *t = *dev ? read_all(path(BTLIM_FILE)) : 0;
    for (char *p = t; p && *p;) {
        char *end = p + strcspn(p, "\n");
        int v = 0, digits = 0;
        char *d = p + 18;
        if (end - p > 18 && p[17] == ' ' && !strncasecmp(p, dev, 17)) {
            for (; d < end && *d >= '0' && *d <= '9' && digits < 3; ++d, ++digits) v = v * 10 + *d - '0';
            if (digits && (d == end || *d == '\r') && v < 100) l = v;
        }
        p = *end ? end + 1 : end;
    }
    free(t);
    return l;
}

/* the volume's top now: Max Volume, and on Bluetooth the device's limit too */
static int volume_top(void) { return way && !air_vol.on && lim.limit < max_volume ? lim.limit : max_volume; }

/* the volume down to the top when above it, not saved */
static void btlim_pull(void) {
    int top = volume_top();
    if (q.volume <= top) return;
    if (!lim.pulled) lim.from = q.volume;
    lim.pulled = top + 1;
    q.volume = top, ++q.seq;
    if (!air_vol.on) volume_apply();
}

/* the level Bluetooth keeps as it goes, or the next device starts from: the pulled-from one while it has not moved */
static int btlim_unpulled(void) {
    int v = lim.pulled && q.volume == lim.pulled - 1 ? lim.from : q.volume;
    lim.pulled = 0;
    return v;
}

/* the device the output goes to: a new one starts from the level the last one pulled down from, then is held to its
 * own limit; the same one named again has its limit read again (q2btd's `limit`, docs/btd.md#volume-limit-and-volume-curve) */
static void btlim_device(const char *dev) {
    if (!strcasecmp(dev, lim.dev)) {
        if (*dev) lim.limit = btlim_read(lim.dev);
        return;
    }
    if (way && *lim.dev && *dev) {
        int v = btlim_unpulled();
        if (v != q.volume) q.volume = v > max_volume ? max_volume : v, ++q.seq;
    }
    snprintf(lim.dev, sizeof lim.dev, "%s", dev);
    lim.limit = btlim_read(lim.dev);
    if (lim.limit < 100) logf_("bluetooth device's volume limit %d", lim.limit);
}

/* each time round: a limit changed in the file while its device is the output pulls at once */
static void btlim_poll(void) {
    unsigned long long t = now_ms();
    if (!way || !*lim.dev || t < lim.at + BTLIM_LOOK_MS) return;
    lim.at = t;
    struct stat st;
    long long m = -1, s = -1;
    if (stat(path(BTLIM_FILE), &st) == 0) m = (long long)st.st_mtime * 1000000000 + st.st_mtim.tv_nsec, s = st.st_size;
    if (m == lim.mtime && s == lim.size) return;
    lim.limit = btlim_read(lim.dev);
    btlim_pull();
}

/* The output moved: the departing level saved, the incoming one's restored, the player told, and a song loaded
 * started again where it is heard (q2player takes a new way at its next song: docs/player.md#commands), paused if
 * it was. On Bluetooth, dev the device q2btd names ("" none), held to its Volume Limit. */
static void output_set(int w, int s, const char *dev) {
    if (w && w == way) btlim_device(dev), btlim_pull(); /* another headset: nothing to start again */
    if (w == way && s == soft) return;
    if (w != way) {
        if (volume_dirty_at) volume_save(), volume_dirty_at = 0;
        if (air_vol.on) { /* a speaker playing keeps its level: the earphones' kept one is what changes outputs */
            int incoming = other_volume >= 0 ? other_volume : air_vol.local;
            other_volume = air_vol.local, air_vol.local = incoming, way = w;
            btlim_device(w ? dev : "");
        } else {
            int incoming = other_volume >= 0 ? other_volume : q.volume;
            other_volume = way ? btlim_unpulled() : q.volume;
            if (way && other_volume != q.volume) ini_set("PLAYSET", "BT_VOLUME", other_volume); /* the level before the pull */
            way = w;
            q.volume = incoming > max_volume ? max_volume : incoming;
            ++q.seq;
            lim.pulled = 0;
            btlim_device(w ? dev : "");
            if (w) btlim_pull();
        }
    }
    soft = s;
    logf_("output %s%s, volume %d", way ? "bluetooth" : "dac", way && soft ? " soft" : "", q.volume);
    if (way) dac_off(); /* config_outputchannel's Bluetooth: mclSetDacPwr(0) */
    player_send("mcl-setoutputway", way ? "1" : "0");
    volume_apply();
    if (q.loaded) {
        int state = q.state, pos = q.pos_ms / 1000;
        player_send("mcl-stop", "null");
        q.expect_cut = 1;
        send_song("set-songurl", q.file, pos);
        if (state == PAUSED) player_send("mcl-pause", "null");
        else out_hold(); /* the restart paused with nothing to play to, as stock's player_reconfig */
    }
}

/* ---- commands: the same verbs from the FIFO and from Q2PLAY/1 ---- */

/* ---- server songs: the catplay hand-off to their app (docs/server-library.md, docs/playd.md#server-songs) ----
 * A list with server rows is handed to the app whose catalogue they are: /tmp/q2-<id>.catplay, "<seq> <start>" (the
 * chosen song's place in the list) and a path a line in play order (a server row's fileurl, a card file's path), written whole, while the app listens
 * (/tmp/q2-<id>.browse.sock). Its answer is /tmp/q2-<id>.play, "<seq> <m3u>": the m3u's card paths (Stream Cache copies
 * for server songs) from the row at <start> on, played in place of the list. No answer within CATPLAY_WAIT_MS: the list
 * is played offline, its card rows and its server rows by their offline copies (servermeta, docs/playd.md#offline-copies).
 * An app that is not listening is started first by q2pkgd (Q2PKG/1 start, the launcher:
 * docs/platform/packages.md#starting-and-stopping-q2pkg1), and the catplay written once its socket is there (an app
 * takes a .catplay there at its start as one answered); q2pkgd refusing, or no socket within CATPLAY_START_MS, and the
 * list is played offline. An app whose state says server=down is handed nothing: its list is played offline at once, as
 * it is with no Wi-Fi link; Smart Wi-Fi's radio off is woken first (docs/playd.md#wi-fis-state). */
#define CATPLAY_WAIT_MS 4000
#define CATPLAY_START_MS 15000 /* an app started for a catplay has this long to listen (today's Vamp's catalogue.c) */
#define PKG_ASK_MS 3000        /* q2pkgd's answer to a start, waited for in the loop */
#define LINK_WAIT_MS 15000     /* Smart Wi-Fi's radio woken for a press has this long to join (the firmware's SMART_CONNECT_MS) */
#define LINK_LOOK_MS 500       /* Q2NET/1's status asked this often while it joins */
static struct {
    int on, at, starting, linking;
    char app[64], before[600];
    unsigned seq;
    unsigned long long until, looked;
} cp;

static void free_paths(void) {
    for (int i = 0; i < q.np; ++i) free(q.paths[i]);
    free(q.paths), q.paths = 0, q.np = 0;
    mq.on = mq.waiting = 0;
}

/* a path an app names: on the card, with no ".." segment (patch/addon.c card_path) */
static int card_path(const char *p) {
    if (strncmp(p, "/mnt/mmc/", 9)) return 0;
    for (const char *s = p;;) {
        if (s[0] == '.' && s[1] == '.' && (!s[2] || s[2] == '/')) return 0;
        if (!(s = strchr(s, '/'))) return 1;
        ++s;
    }
}

/* A file's identity for "has it changed": its inode, its time to the nanosecond and its size. A writer that renames a
 * new file over it (ini/q2ini.h, an app's whole-file writes) changes the inode, so two writes inside one second that
 * leave it the same size (MONO=1, then MONO=0) are two changes; -1 for no file. */
static long long file_stamp(const char *p) {
    struct stat st;
    if (stat(p, &st)) return -1;
    unsigned long long h = 1469598103934665603ull; /* FNV-1a over the three */
    unsigned long long f[3] = {(unsigned long long)st.st_ino, (unsigned long long)st.st_mtime * 1000000000ull + (unsigned long long)st.st_mtim.tv_nsec,
                               (unsigned long long)st.st_size};
    for (int i = 0; i < 3; ++i) h = (h ^ f[i]) * 1099511628211ull;
    return (long long)(h >> 1);
}

/* the m3u's entries from mq.next on into q.paths, up to the first not there yet (mq.want); an entry off the card is
 * passed over. The file read whole each time (it is the app's few lines). */
/* ---- a song played while it arrives (grow: docs/server-library.md, "Starting before the end") ----
 * With the caps line's grow the app writes a song in place as it arrives and tells how far it has come in
 * /tmp/q2-<id>.stream: "#Q2STREAM/1\tseq=N", then "<state>\t<bytes>\t<total>\t<length ms>\t<path>" a song. A line of
 * the answer whose file is there is taken once its line is done or fail, or get or stall with START bytes: 3 s of
 * the song (total x 3000 / length), at least 256 KB, or the whole file when total or length is unknown; a get line in
 * a file not written for 3 s is stale and reads as fail. A song with no line is whole. q2player waits at the bytes
 * there are (player/grow.c). */
#define GROW_MIN_BYTES (256 * 1024)
#define STREAM_STALE_S 3
static long long stream_stamp(void) {
    char p[300];
    snprintf(p, sizeof p, "/tmp/q2-%s.stream", mq.app);
    return file_stamp(path(p));
}
/* whether e, there on the card, may be queued */
static int grow_ready(const char *e) {
    char p[300], line[1300];
    snprintf(p, sizeof p, "/tmp/q2-%s.stream", mq.app);
    struct stat st;
    FILE *f = stat(path(p), &st) ? 0 : fopen(path(p), "r");
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    /* to the millisecond: time(2) less a whole-second st_mtime would call a file stale anywhere from 2 to 3 s */
    long long age_ms = f ? (now.tv_sec - st.st_mtim.tv_sec) * 1000LL + (now.tv_nsec - st.st_mtim.tv_nsec) / 1000000 : 0;
    int ready = 1, stale = f && age_ms >= STREAM_STALE_S * 1000LL;
    while (f && fgets(line, sizeof line, f)) {
        char state[8];
        long long bytes, total, ms;
        int at = 0;
        line[strcspn(line, "\r\n")] = 0;
        if (sscanf(line, "%7[a-z]\t%lld\t%lld\t%lld\t%n", state, &bytes, &total, &ms, &at) != 4 || !at) continue;
        if (strcmp(line + at, e)) continue;
        if (!strcmp(state, "done") || !strcmp(state, "fail") || (stale && !strcmp(state, "get"))) ready = 1;
        else if (!strcmp(state, "wait")) ready = 0;
        else { /* get, stall: its start there */
            long long start = total > 0 && ms > 0 ? total * 3000 / ms : -1;
            if (start >= 0 && start < GROW_MIN_BYTES) start = GROW_MIN_BYTES;
            ready = start >= 0 ? bytes >= start : 0;
        }
    }
    if (f) fclose(f);
    return ready;
}

/* Now Playing's loading row (patch/np_stream.c "7.0 of 20 MB"): song e's .stream line's bytes there and its total, while
 * it is wait, get or stall; 0 and 0 otherwise */
static void stream_bytes(const char *e, long long *have, long long *total) {
    char p[300], line[1300];
    *have = *total = 0;
    snprintf(p, sizeof p, "/tmp/q2-%s.stream", mq.app);
    FILE *f = *mq.app ? fopen(path(p), "r") : 0;
    while (f && fgets(line, sizeof line, f)) {
        char state[8];
        long long bytes, all, ms;
        int at = 0;
        line[strcspn(line, "\r\n")] = 0;
        if (sscanf(line, "%7[a-z]\t%lld\t%lld\t%lld\t%n", state, &bytes, &all, &ms, &at) != 4 || !at || strcmp(line + at, e)) continue;
        if (!strcmp(state, "wait") || !strcmp(state, "get") || !strcmp(state, "stall")) *have = bytes, *total = all;
    }
    if (f) fclose(f);
}

static int music_rel(const char *rel, const char *app), resolved_ok(const char *p, const char *app);
/* An entry is a path the answering app may name (docs/playd.md#an-apps-queue: its own folder, none of another app's or
 * the firmware's), there or not yet; one there must resolve to such a path too. */
static void m3u_read(void) {
    FILE *f = fopen(path(mq.file), "r");
    char line[1100], e[sizeof mq.want];
    int entry = 0;
    mq.want[0] = 0, mq.stamp = file_stamp(path(mq.file)), mq.stream = stream_stamp();
    while (f && fgets(line, sizeof line, f)) {
        char *l = line;
        if (!strncmp(l, "\xEF\xBB\xBF", 3)) l += 3; /* a BOM */
        l[strcspn(l, "\r\n")] = 0;
        if (!*l || *l == '#' || entry++ < mq.next) continue;
        if (!card_path(l) || !music_rel(l + 9, mq.app) || strlen(l) >= sizeof e) { ++mq.next; continue; } /* not its to name, or too long to be a path here */
        memcpy(e, l, strlen(l) + 1);
        if (access(path(e), F_OK) || !grow_ready(e)) { memcpy(mq.want, e, strlen(e) + 1); break; }
        if (!resolved_ok(e, mq.app)) { ++mq.next; continue; } /* a symlink to what it may not name */
        char **g = realloc(q.paths, (size_t)(q.np + 1) * sizeof *g);
        if (!g) break;
        q.paths = g, q.paths[q.np++] = strdup(e), ++mq.next;
    }
    if (f) fclose(f);
    q.n = q.np;
}

/* while a grown answer plays: its file changed or the song waited for landed, read again; a queue waiting at its end
 * goes on with what came */
static void m3u_poll(void) {
    if (!mq.on || src.on) return;
    if (mq.stamp == file_stamp(path(mq.file)) && mq.stream == stream_stamp() &&
        !(*mq.want && !access(path(mq.want), F_OK) && grow_ready(mq.want)))
        return;
    int had = q.n;
    m3u_read();
    if (q.n > had) ++q.seq; /* the now file's qlen and the queue file */
    if (mq.waiting && q.n > had) {
        mq.waiting = 0;
        logf_("%s landed", q.paths[had]);
        if (q.state == PAUSED) q.at = had, q.pos_ms = 0, ++q.seq; /* paused while it waited: resume plays it */
        else start_at(had);
    }
}

/* ---- Download Ahead (docs/server-library.md#download-ahead-and-the-streaming-state, docs/playd.md#download-ahead) ----
 * Streaming > Configuration's Download Ahead, [Q2POD] AHEAD (0 Off, 1 to 3 songs; anything else 2, the firmware's
 * stream_state.c ahead_n), told to the app in /tmp/q2-<id>.ahead: "#Q2AHEAD/1\tseq=<the .play's seq>\tn=<n>", then
 * the card paths of the songs the queue holds after the one playing, at most n. Written whole (beside and renamed), and
 * only when it would change. */
#define AHEAD_DEFAULT 2
#define AHEAD_MAX 3
static struct {
    int n;
    long long stamp;
    char last[2200]; /* what was written last, its app's id first */
} ah = {.stamp = -2};

static int ahead_n(void) {
    long long st = file_stamp(path("/mnt/data/config.ini"));
    if (st != ah.stamp) {
        char *text = read_all(path("/mnt/data/config.ini"));
        int v = text ? ini_get(text, "Q2POD", "AHEAD", AHEAD_DEFAULT) : AHEAD_DEFAULT;
        free(text);
        ah.n = v >= 0 && v <= AHEAD_MAX ? v : AHEAD_DEFAULT, ah.stamp = st;
    }
    return ah.n;
}

static void ahead_write(const char *app, const char *text) {
    char key[sizeof ah.last], tmp[300], dst[300];
    snprintf(key, sizeof key, "%s\n%s", app, text);
    if (!strcmp(key, ah.last)) return;
    snprintf(dst, sizeof dst, "/tmp/q2-%s.ahead", app), snprintf(tmp, sizeof tmp, "/tmp/q2-%s.ahead.q2playd", app);
    FILE *f = fopen(path(tmp), "w");
    if (!f) return;
    fputs(text, f);
    if (fclose(f) || rename(path(tmp), path(dst))) return;
    memcpy(ah.last, key, strlen(key) + 1);
}

/* a list handed to app (before its .catplay of seq): n and no songs, as the queue holds none of it yet (ahead_start) */
static void ahead_start(const char *app, unsigned seq) {
    char text[64];
    snprintf(text, sizeof text, "#Q2AHEAD/1\tseq=%u\tn=%d\n", seq, ahead_n());
    ahead_write(app, text);
}

/* while the queue is an app's answer: the songs after the one playing (ahead_poll) */
static void ahead_poll(void) {
    if (!mq.on || src.on) return;
    char text[sizeof ah.last - 80];
    int n = ahead_n(), len = snprintf(text, sizeof text, "#Q2AHEAD/1\tseq=%u\tn=%d\n", mq.seq, n);
    for (int i = q.at + 1; i <= q.at + n && i < q.np; ++i) {
        if (len + strlen(q.paths[i]) + 2 > sizeof text) break;
        len += snprintf(text + len, sizeof text - (size_t)len, "%s\n", q.paths[i]);
    }
    ahead_write(mq.app, text);
}

static void read_small(const char *p, char *out, size_t room) {
    FILE *f = fopen(p, "r");
    size_t n = f ? fread(out, 1, room - 1, f) : 0;
    if (f) fclose(f);
    out[n] = 0;
}

/* the queue as q2playd plays it itself: its card rows and the server rows with an offline copy, from the first of them
 * at or after the one asked for (at), as the firmware's cat_offline */
static int play_offline(int at) {
    int n = 0, start = -1, copies = 0;
    char copy[1024];
    for (int i = 0; i < q.n; ++i) {
        int server = q.ids[q.order[i]] >= CAT_ID_BASE;
        if (!server || copy_of(q.ids[q.order[i]], copy, sizeof copy)) {
            if (i >= at && start < 0) start = n;
            q.order[n++] = q.order[i], copies += server;
        }
    }
    q.n = n, q.offline = 1;
    logf_("the list played offline: %d songs, %d of them offline copies", n, copies);
    return n ? start_at(start < 0 ? 0 : start) : -1;
}

/* the app of a server row's path, /mnt/mmc/.<id>/cat/... */
static int app_of(const char *fileurl, char *app, size_t room) {
    const char *pre = "/mnt/mmc/.", *p;
    if (strncmp(fileurl, pre, strlen(pre)) || !(p = strstr(fileurl + strlen(pre), "/cat/"))) return -1;
    snprintf(app, room, "%.*s", (int)(p - fileurl - strlen(pre)), fileurl + strlen(pre));
    return 0;
}

/* One Q2NET/1 command to q2netd (docs/platform/network.md): its answer line into out, 0; -1 with no q2netd */
static int net_ask(const char *cmd, char *out, size_t room) {
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    snprintf(a.sun_path, sizeof a.sun_path, "%s", path("/run/vamp/net.sock"));
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct timeval tv = {1, 0};
    char b[512], req[64];
    size_t n = 0;
    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv), setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    int len = snprintf(req, sizeof req, "Q2NET/1\n%s\n", cmd);
    if (connect(fd, (struct sockaddr *)&a, sizeof a) || send(fd, req, (size_t)len, MSG_NOSIGNAL) != len) return close(fd), -1;
    for (char *nl; n < sizeof b - 1;) {
        ssize_t k = recv(fd, b + n, sizeof b - 1 - n, 0);
        if (k <= 0) break;
        n += (size_t)k, b[n] = 0;
        if ((nl = strchr(b, '\n')) && strchr(nl + 1, '\n')) break;
    }
    close(fd);
    b[n] = 0;
    char *nl = strchr(b, '\n');
    if (strncmp(b, "Q2NET/1 ok\n", 11) || !nl || !strchr(nl + 1, '\n')) return -1;
    *strchr(nl + 1, '\n') = 0;
    snprintf(out, room, "%s", nl + 1);
    return 0;
}

/* Wi-Fi's state for a server list, as the firmware's cat_online and smart_wifi_wait judge it: 1 joined, or no q2netd to
 * ask (as before it); 2 Smart Wi-Fi has the radio off (a press wakes it); 0 no link (Wi-Fi off, or on and joined to
 * nothing) */
static int link_state(void) {
    char s[400];
    if (net_ask("status", s, sizeof s) || strncmp(s, "status ", 7)) return 1;
    if (strstr(s, " state=connected") || !strncmp(s, "status state=connected", 22)) return 1;
    return strstr(s, "state=off") && strstr(s, " smart=1") ? 2 : 0;
}

/* q2pkgd asked to start app (Q2PKG/1 start): 0 when it answers ok */
static int pkg_start(const char *app) {
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    snprintf(a.sun_path, sizeof a.sun_path, "%s", path("/run/vamp/pkg.sock"));
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct timeval tv = {PKG_ASK_MS / 1000, (PKG_ASK_MS % 1000) * 1000};
    char b[256], req[100];
    size_t n = 0;
    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv), setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    int len = snprintf(req, sizeof req, "Q2PKG/1\nstart %s\n", app);
    if (connect(fd, (struct sockaddr *)&a, sizeof a) || send(fd, req, (size_t)len, MSG_NOSIGNAL) != len) return close(fd), -1;
    for (char *nl; n < sizeof b - 1;) { /* two lines: the hello's answer and the start's */
        ssize_t k = recv(fd, b + n, sizeof b - 1 - n, 0);
        if (k <= 0) break;
        n += (size_t)k, b[n] = 0;
        if ((nl = strchr(b, '\n')) && strchr(nl + 1, '\n')) break;
    }
    close(fd);
    b[n] = 0;
    if (strncmp(b, "Q2PKG/1 ok\n", 11)) return logf_("q2pkgd did not answer the start of %s", app), -1;
    b[strcspn(b + 11, "\n") + 11] = 0;
    if (strcmp(b + 11, "ok")) return logf_("q2pkgd will not start %s: %s", app, b + 11), -1;
    return 0;
}

/* the catplay written for cp.app: 0, or the list played offline */
static int catplay_write(void) {
    char tmp[300], dst[300], play[300];
    snprintf(tmp, sizeof tmp, "/tmp/q2-%s.catplay.q2playd", cp.app), snprintf(dst, sizeof dst, "/tmp/q2-%s.catplay", cp.app);
    snprintf(play, sizeof play, "/tmp/q2-%s.play", cp.app);
    read_small(path(play), cp.before, sizeof cp.before);
    FILE *f = fopen(path(tmp), "w");
    if (!f) return cp.on = 0, play_offline(cp.at), -1;
    ahead_start(cp.app, cp.seq + 1); /* before the catplay, so the app never runs the list on its default */
    fprintf(f, "%u %d\n", ++cp.seq, cp.at);
    for (int i = 0; i < q.n; ++i) fprintf(f, "%s\n", song_lookup(q.ids[q.order[i]]) ? q.file : "");
    if (fclose(f) || rename(path(tmp), path(dst))) return cp.on = 0, play_offline(cp.at), -1;
    cp.starting = 0, cp.until = now_ms() + CATPLAY_WAIT_MS;
    logf_("list handed to %s (catplay %u)", cp.app, cp.seq);
    return 0;
}

/* the app's /tmp/q2-<id>.state says server=down (docs/server-library.md: its server is gone) */
/* Why the app's server fails, as Now Playing words it (patch/np_stream.c ns_badge_read, addon.c reach_read): its state's
 * reach=down <code>, an HTTP status http-<code>, none no-answer, dns not-found, else unreachable; server=down alone
 * unreachable; empty while neither */
static int server_down(const char *app);
static void app_reason(const char *app, char *out, size_t room) {
    char rel[96], raw[512], *r;
    snprintf(rel, sizeof rel, "/tmp/q2-%s.state", app);
    read_small(path(rel), raw, sizeof raw);
    *out = 0;
    for (r = raw; (r = strstr(r, "reach=")) && r != raw && r[-1] != '\n'; ++r) {}
    if (r && !strncmp(r + 6, "down", 4)) {
        const char *code = r + 10 + (r[10] == ' ');
        size_t n = strcspn(code, "\n");
        if (*code >= '1' && *code <= '9' && n < 6) snprintf(out, room, "http-%.*s", (int)n, code);
        else snprintf(out, room, "%s", !strncmp(code, "none", 4) ? "no-answer" : !strncmp(code, "dns", 3) ? "not-found" : "unreachable");
    } else if (server_down(app)) {
        snprintf(out, room, "unreachable");
    }
}

static int server_down(const char *app) {
    char p[300], s[600];
    snprintf(p, sizeof p, "/tmp/q2-%s.state", app);
    read_small(path(p), s, sizeof s);
    for (char *l = s; l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : 0)
        if (!strncmp(l, "server=down", 11) && (!l[11] || l[11] == '\n' || l[11] == '\r')) return 1;
    return 0;
}

/* whether a play from ids' at'th song must be refused: a server song with no offline copy while its app's server is
 * down (the firmware's "Not available offline"); what plays goes on */
static int unavailable(const int *ids, int at) {
    sqlite3 *db;
    sqlite3_stmt *st;
    char url[1024] = "", app[64], copy[1024];
    if (ids[at] < CAT_ID_BASE) return 0;
    if (sqlite3_open_v2(cat_path, &db, SQLITE_OPEN_READONLY, 0) == SQLITE_OK &&
        sqlite3_prepare_v2(db, "select fileurl from servertable where id = ?", -1, &st, 0) == SQLITE_OK) {
        sqlite3_bind_int(st, 1, ids[at]);
        if (sqlite3_step(st) == SQLITE_ROW && sqlite3_column_text(st, 0))
            snprintf(url, sizeof url, "%s", (const char *)sqlite3_column_text(st, 0));
        sqlite3_finalize(st);
    }
    sqlite3_close(db);
    if (!*url || app_of(url, app, sizeof app) || !server_down(app) || copy_of(ids[at], copy, sizeof copy)) return 0;
    logf_("song %d is not available offline: %s's server is down", ids[at], app);
    return 1;
}

static int listening(const char *app) {
    char sock[300];
    snprintf(sock, sizeof sock, "/tmp/q2-%s.browse.sock", app);
    return !access(path(sock), F_OK);
}

static int catplay_go(void);
/* 1: handed to the app, or to q2pkgd to start it, or Wi-Fi woken for it (an answer awaited); 0: nothing of the list is
 * a server's */
static int catplay(int at) {
    char app[64] = "";
    int server = 0;
    for (int i = 0; i < q.n && !server; ++i)
        if (q.ids[q.order[i]] >= CAT_ID_BASE && song_lookup(q.ids[q.order[i]]) && !app_of(q.file, app, sizeof app)) server = 1;
    if (!server) return 0;
    snprintf(cp.app, sizeof cp.app, "%s", app);
    if (server_down(app)) {
        logf_("%s's server is down", app);
        return play_offline(at), 1;
    }
    int link = link_state();
    if (!link) {
        logf_("no Wi-Fi link: the list played offline");
        return play_offline(at), 1;
    }
    cp.on = 1, cp.at = at, cp.linking = 0;
    if (link == 2) { /* Smart Wi-Fi's radio off: woken, and the list handed over once it joins */
        char ok[64];
        net_ask("wake", ok, sizeof ok);
        cp.linking = 1, cp.until = now_ms() + LINK_WAIT_MS, cp.looked = now_ms();
        logf_("Wi-Fi woken for the list");
        return 1;
    }
    return catplay_go();
}

/* the list to the app: written while it listens, else the app started first (q2pkgd); 1 */
static int catplay_go(void) {
    const char *app = cp.app;
    int at = cp.at;
    if (listening(app)) return catplay_write(), 1;
    if (pkg_start(app)) {
        cp.on = 0;
        logf_("%s is not running: the list's server songs cannot stream", app);
        return play_offline(at), 1;
    }
    cp.starting = 1, cp.until = now_ms() + CATPLAY_START_MS;
    logf_("%s started for the list (q2pkgd)", app);
    return 1;
}

/* while a catplay waits: its answer taken, or its time out */
static void catplay_poll(void) {
    char p[300], now[600];
    if (!cp.on) return;
    if (cp.linking) {
        unsigned long long t = now_ms();
        if (t >= cp.looked + LINK_LOOK_MS) {
            cp.looked = t;
            if (link_state() == 1) cp.linking = 0, logf_("Wi-Fi joined"), catplay_go();
        }
        if (cp.linking && t >= cp.until) {
            cp.on = cp.linking = 0;
            logf_("no Wi-Fi link within %d s: the list played offline", LINK_WAIT_MS / 1000);
            play_offline(cp.at);
        }
        return;
    }
    if (cp.starting) {
        if (listening(cp.app)) catplay_write();
        else if (now_ms() >= cp.until) {
            cp.on = cp.starting = 0;
            logf_("%s did not listen within %d s of its start", cp.app, CATPLAY_START_MS / 1000);
            play_offline(cp.at);
        }
        return;
    }
    snprintf(p, sizeof p, "/tmp/q2-%s.play", cp.app);
    read_small(path(p), now, sizeof now);
    unsigned seq = 0;
    char m3u[512] = "";
    if (strcmp(now, cp.before) && sscanf(now, "%u %511[^\n]", &seq, m3u) == 2 && seq == cp.seq) {
        cp.on = 0;
        free_paths();
        mq.on = 1, mq.next = 0, mq.waiting = 0, mq.seq = seq;
        snprintf(mq.app, sizeof mq.app, "%s", cp.app);
        if (strlen(m3u) >= sizeof mq.file) m3u[0] = 0; /* no such path here: an empty answer */
        memcpy(mq.file, m3u, strlen(m3u) + 1);
        m3u_read();
        logf_("%s answered catplay %u with %d songs there%s%s", cp.app, seq, q.np, *mq.want ? ", waiting for " : "", mq.want);
        if (q.np) {
            if (start_at(0)) free_paths(), q.state = STOPPED, ++q.seq;
        } else if (*mq.want) {
            mq.waiting = 1, q.at = 0, q.state = PLAYING, q.loaded = 0; /* nothing there yet: its first plays as it lands */
            path_lookup_want();
        } else {
            free_paths(), q.state = STOPPED, ++q.seq;
        }
        return;
    }
    if (now_ms() >= cp.until) {
        cp.on = 0;
        logf_("%s did not answer catplay %u", cp.app, cp.seq);
        play_offline(cp.at);
    }
}

static unsigned rnd = 0x9e3779b9u;
static unsigned next_rand(void) { return rnd = rnd * 1664525u + 1013904223u; }

/* The play order shuffled, the song at order index first first, the rest in a random order; q.at 0 */
static void reshuffle(int first) {
    int keep = q.order[first];
    rnd ^= (unsigned)now_ms();
    q.order[first] = q.order[0], q.order[0] = keep;
    for (int i = q.n - 1; i > 1; --i) {
        int j = 1 + (int)(next_rand() % (unsigned)i), t = q.order[i];
        q.order[i] = q.order[j], q.order[j] = t;
    }
    q.at = 0, q.shuffle = 1, ++q.seq;
}

/* The queue playing follows a shuffle turned on (the song playing first, the rest drawn) or off (its own order, at
 * the song playing); a source's URL and an app's list keep their own order */
static void mode_follow(int on) {
    if (q.n && !q.paths && !src.on && on != q.shuffle) {
        pn = 0; /* another order: Playing Next's songs where they stand */
        if (on) reshuffle(q.at);
        else {
            int id_at = q.order[q.at];
            for (int i = 0; i < q.n; ++i) q.order[i] = i;
            q.at = id_at, q.shuffle = 0;
        }
    }
    ++q.seq;
}

/* Car Remote's SetMode, "mode SHUFFLE REPEAT" (shuffle 0 or 1, repeat 0 Off, 1 One, 2 All; -1 leaves either), as
 * np_bar.c np_mode_set saves Now Playing's two controls: Repeat One plays as 1 whatever shuffle says, shuffle with
 * Off or All as 2, All alone as 3, neither as 0, and the queue playing follows (mode_follow). 0 set; -1 refused. */
static int set_mode(int shuffle, int repeat) {
    if (shuffle < -1 || shuffle > 1 || repeat < -1 || repeat > 2) return -1;
    gapless_forget();
    int on = shuffle >= 0 ? shuffle : pm_shuffle(), rep = repeat >= 0 ? repeat : pm_repeat();
    if (rep != 1 && pm.rep_off != (rep == 0)) pm.rep_off = rep == 0, ini_set("IPOD", "NPREPOFF", pm.rep_off);
    if (pm.shuf_one != on) pm.shuf_one = on, ini_set("IPOD", "NPSHUFONE", pm.shuf_one);
    int to = rep == 1 ? 1 : on ? 2 : rep == 2 ? 3 : 0;
    if (to != pm.mode) pm.mode = to, ini_set("PLAYSET", "PLAYMODE", to);
    mode_follow(on);
    return 0;
}

/* ---- the Playback settings written by others (docs/playd.md#the-playback-settings) ----
 * Read again whenever config.ini changes (q2gate's `set`, or anyone's): Max Volume ([PLAYSET] MAXVOLUME), as
 * inline_slider.c set_value IS_MAXVOL sets it, the cap from then on and a level above it brought down to it at once,
 * set on the output and saved; and the play mode as stock's Play Mode page writes it (PLAYMODE alone,
 * config_playmode), the queue playing following it as set_mode's does, with Now Playing's kept pair (NPSHUFONE,
 * NPREPOFF) read too; and the player's and the DAC's settings (psets_read, above). q2playd's own writes read back as
 * what it has. Default Volume (BOOTVOLFLAG, BOOTVOLUME) is a start's alone, so volume_load's read at the start is all
 * it needs. */
/* ---- the player's and the DAC's settings (docs/playd.md#the-players-and-the-dacs-settings) ----
 * Stock's [PLAYSET] keys that demo hands on and keeps nothing else of, each read as config_init reads it at a start
 * (a value outside its page's rows read as 0) and sent to the player as its word: at the player's connect (demo's
 * boot sends DSDMODE's and REPLAYGAIN's, player_initconfig both again to a player started again) and when the value
 * in config.ini changes. q2player takes ReplayGain at its next file, as stock's. Stock's demo sets the DAC's Gain,
 * Digital Filter and Balance itself (mclSetGainMode, mclSetFilter, mclSetBalance); on VampOS q2player holds the DAC
 * open, so they are its words too (Vamp's own, docs/player.md#commands), and it sets the DAC.
 * ponytail: stock's DSD Output page stops the song and starts it again where it was around mclSetDsdMode
 * (config_dsdoutputmode's player_save_stop and player_save_start), but only while the output way is 2, a USB DAC,
 * the one output the mode changes (docs/player.md: the Q2's own DAC always takes DoP, Bluetooth PCM). VampOS has no
 * way 2, so a change is sent and nothing restarted; a USB DAC output would need that restart here. */
#define PSET_UNREAD (-1000) /* not read yet: nothing to send */
static struct player_setting { const char *key, *word; int lo, hi, v; } psets[] = { /* config_init's order */
    {"GAIN", "mcl-gain", 0, 1, PSET_UNREAD},             /* 0 Low, 1 High: the DAC's, q2player's ioctl */
    {"FILTER", "mcl-filter", 0, 3, PSET_UNREAD},         /* the DAC's digital filter, q2player's ioctl */
    {"DSDMODE", "mcl-dsdmode", 0, 2, PSET_UNREAD},       /* 0 D2P, 1 DoP, 2 Native */
    {"REPLAYGAIN", "mcl-replaygain", 0, 2, PSET_UNREAD}, /* 0 Off, 1 Song, 2 Album */
    {"BALANCE", "mcl-balance", -10, 10, PSET_UNREAD},    /* the DAC's, q2player's ioctl */
};
static void pset_send(const struct player_setting *s) {
    char a[16];
    snprintf(a, sizeof a, "%d", s->v);
    player_send(s->word, a);
}
static void psets_read(const char *t) {
    for (size_t i = 0; i < sizeof psets / sizeof *psets; ++i) {
        struct player_setting *s = &psets[i];
        int v = ini_get(t, "PLAYSET", s->key, 0);
        if (v < s->lo || v > s->hi) v = 0;
        if (v == s->v) continue;
        int first = s->v == PSET_UNREAD;
        s->v = v;
        if (!first) logf_("%s %d", s->key, v);
        if (player >= 0) pset_send(s);
    }
}
static void psets_connect(void) { /* the player connected: each as the file has it */
    for (size_t i = 0; i < sizeof psets / sizeof *psets; ++i)
        if (psets[i].v != PSET_UNREAD) pset_send(&psets[i]);
}

static void settings_poll(void) {
    static long long stamp = -2;
    long long st = file_stamp(path("/mnt/data/config.ini"));
    if (st == stamp) return;
    stamp = st;
    char *t = read_all(path("/mnt/data/config.ini"));
    if (!t) return;
    int top = ini_get(t, "PLAYSET", "MAXVOLUME", 100), mode = ini_get(t, "PLAYSET", "PLAYMODE", 0);
    pm.shuf_one = ini_get(t, "IPOD", "NPSHUFONE", 0) != 0, pm.rep_off = ini_get(t, "IPOD", "NPREPOFF", 0) != 0;
    psets_read(t);
    free(t);
    if (top < 0 || top > 100) top = 100;
    if (air_vol.on) { /* a speaker plays at its own top: the earphones' is what changes */
        air_vol.limit = top;
        if (air_vol.local > top) air_vol.local = top, ini_set("PLAYSET", way ? "BT_VOLUME" : "VOLUME", top);
    } else if (top != max_volume) {
        max_volume = top;
        if (q.volume > top) {
            q.volume = top, lim.pulled = 0, ++q.seq;
            volume_apply(), volume_save(), volume_dirty_at = 0;
            logf_("Max Volume %d: the volume brought down to it", top);
        }
    }
    if (mode < 0 || mode > 3 || mode == pm.mode) return;
    gapless_forget();
    pm.mode = mode;
    mode_follow(pm_shuffle());
}

/* play AT SHUFFLE over ids (n of them): the song at AT first, then on in order, or, shuffled, the rest in a random order */
static int play_ids(const int *ids, int n, int at, int shuffle) {
    if (n <= 0 || at < 0 || at >= n) return -1;
    if (n > QUEUE_MAX) n = QUEUE_MAX;
    shuffle = shuffle || pm_shuffle(); /* under Shuffle every play is shuffled, as stock's mode plays it */
    memcpy(q.ids, ids, (size_t)n * sizeof *ids);
    q.n = n, q.shuffle = shuffle, q.errors = 0, pn = 0, ++q.list, *qsrc.kind = *qsrc.name = 0;
    for (int i = 0; i < n; ++i) q.order[i] = i;
    if (shuffle) {
        rnd ^= (unsigned)now_ms();
        if (at) q.order[0] = at, q.order[at] = 0;
        for (int i = n - 1; i > 1; --i) {
            int j = 1 + (int)(next_rand() % (unsigned)i), t = q.order[i];
            q.order[i] = q.order[j], q.order[j] = t;
        }
        at = 0;
    }
    free_paths(), cp.on = cp.starting = cp.linking = 0, q.offline = 0;
    if (catplay(at)) return 0;
    return start_at(at);
}

/* the ids of a play from the list file q2ui writes (one a line), into ids; how many */
static int read_list(int *ids) {
    FILE *f = fopen(path(list_rel), "r");
    int n = 0;
    char line[32];
    while (f && n < QUEUE_MAX && fgets(line, sizeof line, f)) ids[n++] = atoi(line);
    if (f) fclose(f);
    return n;
}

static int pending_ids[QUEUE_MAX];

/* One command. 0 done; -1 refused. */
/* ---- ratings and likes (docs/playd.md#ratings-and-likes) ----
 * A song's 0 to 5 stars in today's Vamp's table (patch/ratings.c, docs/internals.md#ratings), so either system reads
 * what the other wrote: /mnt/data/ringnav-ratings, words each holding a song's listen_key with its low three bits the
 * stars (0 a free slot, RATE_GONE a rating taken out), placed by the key's hash (rate_home) and probed on from there;
 * RATE_MIN words to start, doubled whenever a new rating would put more than three quarters of the slots in use, up
 * to RATE_SLOTS; the last two words the layout mark and the slots in use, written whole on each change. An older file,
 * its ratings from the first slot, is laid out at its first use and kept once as it was, ringnav-ratings.v1. The like
 * (the heart) is apart from the stars and is stock's My Fav, as today's is: q2libd's library has no myfav, so a like
 * is kept in /mnt/data/vamp/likes.db's myfav (stock's table's fileurl column alone, what coda-rc lists) and written
 * through to stock's myfav in /mnt/data/database.db in stock's form (fav_flush), waiting there when it cannot be yet;
 * at each start the likes are taken again from stock's myfav, which today's Vamp may have changed. A song is keyed by its path, a server song playing from its offline copy
 * by its server row's fileurl (catalogue.c catalogue_song_key). A source's URL has neither. */
#define RATE_GONE 7u
#define RATE_MIN 4096
#define RATE_SLOTS 16384
#define RATE_LAYOUT 0x48415356u /* "VSAH", its low bits 6 */
static const char *likes_rel = "/mnt/data/vamp/likes.db", *stock_db_rel = "/mnt/data/database.db";
/* The two tables, a song's stars and an album's hearts (ringnav-album-ratings, keyed by album_key), alike */
static struct rtab { unsigned *t, cap, used; int read; const char *rel; } rt[2] = {{.rel = "/mnt/data/ringnav-ratings"},
                                                                                   {.rel = "/mnt/data/ringnav-album-ratings"}};
static struct { unsigned key; int v; } lk; /* the song's like as last read (likes.db changes only here) */
static void ratings_copy_due(unsigned long long t);

static unsigned fnv(unsigned h, const void *p, size_t n) {
    for (size_t i = 0; i < n; ++i) h = (h ^ ((const unsigned char *)p)[i]) * 16777619u;
    return h;
}

static unsigned rate_room(unsigned cap) { return (cap - 2) / 4 * 3; } /* slots in use at most */
static unsigned rate_home(unsigned key, unsigned m) { return ((key >> 3) * 2654435761u) % m; }
static void rate_place(unsigned *t, unsigned m, unsigned v, unsigned *used) { /* v at its key's place in t's m slots */
    unsigned k = rate_home(v, m);
    for (unsigned n = 0; n < m && t[k] && (t[k] ^ v) >= 8; n++) k = (k + 1) % m;
    *used += !t[k];
    t[k] = v;
}
/* t's n words' ratings (marks and malformed slots passed over) in a new table of cap words for r; 0 with no memory */
static unsigned *rate_layout(struct rtab *r, const unsigned *t, unsigned n, unsigned cap) {
    unsigned *u = calloc(cap, sizeof *u), used = 0;
    for (unsigned i = 0; u && i < n && used < rate_room(cap); i++)
        if ((t[i] & 7) && (t[i] & 7) <= 5) rate_place(u, cap - 2, t[i], &used);
    if (u) r->cap = cap, r->used = used;
    return u;
}

/* buf written whole to p through p.tmp, synced and renamed: 1 when it was */
static int blob_save(const char *p, const void *buf, size_t n) {
    char tmp[700];
    snprintf(tmp, sizeof tmp, "%s.tmp", p);
    FILE *f = fopen(tmp, "wb");
    if (!f) return 0;
    int ok = fwrite(buf, 1, n, f) == n;
    if (fflush(f) || fsync(fileno(f))) ok = 0;
    if (fclose(f) || !ok || rename(tmp, p)) return unlink(tmp), 0;
    return 1;
}

static int rate_save(struct rtab *r) {
    unsigned m = r->cap - 2;
    r->t[m] = RATE_LAYOUT, r->t[m + 1] = r->used << 3 | 6;
    return blob_save(path(r->rel), r->t, r->cap * sizeof *r->t);
}

/* r's table, read at its first use (ratings.c rates) */
static unsigned *rates(struct rtab *r) {
    if (r->t || r->read) return r->t;
    r->read = 1;
    unsigned n = 0, room = RATE_MIN, rated = 0, cap = RATE_MIN;
    unsigned *in = calloc(room, sizeof *in);
    FILE *file = in ? fopen(path(r->rel), "rb") : 0;
    while (file && (n += (unsigned)fread(in + n, sizeof *in, room - n, file)) == room && room < RATE_SLOTS &&
           in[room - 2] != RATE_LAYOUT) {
        unsigned *more = calloc(room * 2, sizeof *more);
        if (!more) break;
        memcpy(more, in, room * sizeof *in);
        free(in), in = more, room *= 2;
    }
    if (file) fclose(file);
    if (!in) return 0;
    if (n == room && in[n - 2] == RATE_LAYOUT) { /* laid out already */
        r->cap = n, r->used = in[n - 1] >> 3;
        return r->t = in;
    }
    for (unsigned i = 0; i < n; i++) rated += (in[i] & 7) && (in[i] & 7) <= 5;
    while (cap < RATE_SLOTS && rate_room(cap) < rated + 1) cap *= 2;
    char v1[700];
    snprintf(v1, sizeof v1, "%s.v1", path(r->rel));
    if (rated && access(v1, F_OK)) blob_save(v1, in, n * sizeof *in); /* kept once as it was */
    r->t = rate_layout(r, in, n, cap);
    free(in);
    return r->t;
}

static int rate_grow(struct rtab *r) { /* twice the size, laid out again; 0 at RATE_SLOTS or with no memory */
    unsigned *u;
    if (r->cap >= RATE_SLOTS || !(u = rate_layout(r, r->t, r->cap - 2, r->cap * 2))) return 0;
    free(r->t), r->t = u;
    return 1;
}

/* key's slot; with room, the first free one on its probe when it has none (the table grown first when a new slot
 * would fill it past its room); -1 when neither */
static int rate_slot(struct rtab *r, unsigned key, int room) {
    unsigned *t = rates(r), m = t ? r->cap - 2 : 0, k = rate_home(key, m | !m);
    int empty = -1;
    for (unsigned n = 0; t && n < m; n++, k = (k + 1) % m) {
        if (!t[k]) {
            if (!room) return -1;
            if (empty >= 0) return empty;
            if (r->used < rate_room(r->cap)) return (int)k;
            return rate_grow(r) ? rate_slot(r, key, room) : -1;
        }
        if (t[k] == RATE_GONE) {
            if (empty < 0) empty = (int)k;
        } else if ((t[k] ^ key) < 8)
            return (int)k;
    }
    return room ? empty : -1;
}

static int table_kept(struct rtab *r, unsigned key) { /* 1 to 5, else 0 */
    int i = rate_slot(r, key, 0), n = i < 0 ? 0 : (int)(r->t[i] & 7);
    return n <= 5 ? n : 0;
}

/* n for key, none for 0: 1 saved, 0 the table full, -1 not written (the slot as it was) */
static int table_keep(struct rtab *r, unsigned key, int n) {
    int some = n > 0, i = rate_slot(r, key, some);
    if (i < 0) return !some;
    unsigned old = r->t[i];
    r->t[i] = some ? (key & ~7u) | (unsigned)n : RATE_GONE;
    r->used += !old;
    if (rate_save(r)) return 1;
    r->t[i] = old, r->used -= !old;
    return -1;
}
static int rate_kept(unsigned key) { return table_kept(&rt[0], key); }
static int rate_keep(unsigned key, int n) { return table_keep(&rt[0], key, n); }

/* What is rated: the queue's song, by its server row's fileurl for an offline copy; a source's URL has an empty queue
 * (its own put aside: source_take) */
static const char *rated_path(void) { return !q.n || !*q.file ? 0 : *q.row_url ? q.row_url : q.file; }
static int rated_cue(void) { return *q.row_url ? 0 : q.cue_start; } /* its CUE start: a server row has none */
/* listen_key's (patch/nav/chapters_streams_folders.c): the path's FNV-1a and fnv's separator, with a CUE track's start
 * (seconds) mixed in as its 32-bit word, since a CUE file's tracks share one path; never 0. A whole file and a CUE
 * file's first track (start 0) have the path's key alone, so what was kept under it before stays theirs. */
static unsigned listen_key_at(const char *p, int cue) {
    unsigned k = fnv(2166136261u, p, strlen(p)) * 16777619u;
    if (cue) k = fnv(k, &cue, sizeof cue);
    return k | !k;
}
static unsigned listen_key(const char *p) { return listen_key_at(p, 0); }
static int playing_id(void) { return q.n && !q.paths ? shown_id(q.ids[q.order[q.at]]) : 0; } /* the now file's id= */

/* likes.db: myfav, the likes as coda-rc lists them, and waiting, likes not yet written through to stock's myfav
 * (fav_flush); 0 when it cannot be opened */
static sqlite3 *likes_open(void) {
    sqlite3 *db;
    char dir[640];
    snprintf(dir, sizeof dir, "%s/mnt/data/vamp", root);
    mkdir(dir, 0755);
    if (sqlite3_open_v2(path(likes_rel), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_URI, 0) != SQLITE_OK ||
        sqlite3_exec(db, "create table if not exists myfav(fileurl text primary key);"
                         "create table if not exists waiting(fileurl text primary key, on_ int)", 0, 0, 0) != SQLITE_OK) {
        logf_("cannot open %s", path(likes_rel));
        sqlite3_close(db);
        return 0;
    }
    sqlite3_busy_timeout(db, 500);
    return db;
}

#define LIKES_LOOK_MS 2000 /* likes waiting for stock's myfav: fav_flush tried again this often */
static int fav_waiting;
static unsigned long long fav_looked;

/* The waiting likes written through to stock's myfav in /mnt/data/database.db, as today's Vamp writes it
 * (catalogue.c fav_set_on): the song's row out, and for a like its row copied in from the library's songtable, else
 * the catalogue's servertable, the columns stock's myfav has; a like whose row cannot be had (no myfav yet, the
 * catalogue's card away) waits. 1 when stock's myfav is there. */
static int fav_flush(sqlite3 *db) {
    char *u;
    int same = !strcmp(db_path, path(stock_db_rel)), cat = access(cat_path, R_OK) == 0, there = 0;
    if (access(path(stock_db_rel), W_OK)) return fav_waiting = 0, 0;
    u = sqlite3_mprintf("attach %Q as stock", path(stock_db_rel));
    int ok = sqlite3_exec(db, u, 0, 0, 0) == SQLITE_OK;
    sqlite3_free(u);
    if (!ok) return 0;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "select 1 from stock.sqlite_master where type = 'table' and name = 'myfav'", -1, &st, 0) == SQLITE_OK)
        there = sqlite3_step(st) == SQLITE_ROW, sqlite3_finalize(st);
    if (there && !same) {
        u = sqlite3_mprintf("attach %Q as lib", db_path);
        if (sqlite3_exec(db, u, 0, 0, 0) != SQLITE_OK) there = 0;
        sqlite3_free(u);
    }
    if (there && cat) {
        u = sqlite3_mprintf("attach %Q as cat", cat_path);
        if (sqlite3_exec(db, u, 0, 0, 0) != SQLITE_OK) cat = 0;
        sqlite3_free(u);
    }
    char cols[2][700] = {"", ""};
    for (int k = 0; there && k < 1 + cat; ++k) { /* the columns both have, stock's id its own */
        u = sqlite3_mprintf("select group_concat(name) from pragma_table_info('myfav', 'stock') where name != 'id' and "
                            "name in (select name from pragma_table_info(%Q, %Q))", k ? "servertable" : "songtable",
                            k ? "cat" : same ? "stock" : "lib");
        if (sqlite3_prepare_v2(db, u, -1, &st, 0) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW && sqlite3_column_text(st, 0))
            snprintf(cols[k], sizeof cols[k], "%s", (const char *)sqlite3_column_text(st, 0));
        sqlite3_finalize(st);
        sqlite3_free(u);
    }
    int left = 0;
    if (there && sqlite3_prepare_v2(db, "select fileurl, on_ from waiting", -1, &st, 0) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            const char *f = (const char *)sqlite3_column_text(st, 0);
            int on = sqlite3_column_int(st, 1), done = 0;
            sqlite3_exec(db, "begin", 0, 0, 0);
            u = sqlite3_mprintf("delete from stock.myfav where fileurl = %Q", f);
            done = sqlite3_exec(db, u, 0, 0, 0) == SQLITE_OK && !on;
            sqlite3_free(u);
            for (int k = 0; on && !done && k < 1 + cat; ++k) {
                if (!*cols[k]) continue;
                u = sqlite3_mprintf("insert into stock.myfav(%s) select %s from %s.%s where fileurl = %Q limit 1", cols[k],
                                    cols[k], k ? "cat" : same ? "stock" : "lib", k ? "servertable" : "songtable", f);
                done = sqlite3_exec(db, u, 0, 0, 0) == SQLITE_OK && sqlite3_changes(db) > 0;
                sqlite3_free(u);
            }
            sqlite3_exec(db, done ? "commit" : "rollback", 0, 0, 0);
            if (done) {
                u = sqlite3_mprintf("delete from waiting where fileurl = %Q", f);
                sqlite3_exec(db, u, 0, 0, 0);
                sqlite3_free(u);
            } else
                ++left;
        }
        sqlite3_finalize(st);
    } else if (sqlite3_prepare_v2(db, "select count(*) from waiting", -1, &st, 0) == SQLITE_OK) {
        left = sqlite3_step(st) == SQLITE_ROW ? sqlite3_column_int(st, 0) : 0;
        sqlite3_finalize(st);
    }
    fav_waiting = left;
    sqlite3_exec(db, "detach stock", 0, 0, 0);
    if (there && !same) sqlite3_exec(db, "detach lib", 0, 0, 0);
    if (there && cat) sqlite3_exec(db, "detach cat", 0, 0, 0);
    return there;
}

/* At the start: likes waiting written through, then the likes are stock's myfav as it is now (today's Vamp may have
 * changed it since) with those still waiting over it; with no stock myfav, likes.db's own stand */
static void likes_sync(void) {
    sqlite3 *db = likes_open();
    if (!db) return;
    if (fav_flush(db)) {
        char *u = sqlite3_mprintf("attach %Q as stock;begin;delete from myfav;"
                                  "insert or ignore into myfav select fileurl from stock.myfav where fileurl is not null;"
                                  "insert or ignore into myfav select fileurl from waiting where on_;"
                                  "delete from myfav where fileurl in (select fileurl from waiting where not on_);commit;"
                                  "detach stock", path(stock_db_rel));
        if (sqlite3_exec(db, u, 0, 0, 0) == SQLITE_OK) logf_("likes: stock's favorites taken");
        sqlite3_free(u);
    }
    sqlite3_close(db);
}

static void likes_poll(unsigned long long t) {
    if (!fav_waiting || t < fav_looked + LIKES_LOOK_MS) return;
    fav_looked = t;
    sqlite3 *db = likes_open();
    if (db) fav_flush(db);
    sqlite3_close(db);
}

static int liked_now(void) { /* the song's like, 0 or 1, -1 when nothing is rated */
    const char *p = rated_path();
    if (!p) return -1;
    unsigned key = listen_key(p);
    if (lk.key == key) return lk.v;
    sqlite3 *db = likes_open();
    sqlite3_stmt *st;
    int v = 0;
    if (db && sqlite3_prepare_v2(db, "select 1 from myfav where fileurl = ?", -1, &st, 0) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, p, -1, SQLITE_STATIC);
        v = sqlite3_step(st) == SQLITE_ROW;
        sqlite3_finalize(st);
    }
    sqlite3_close(db);
    if (db) lk.key = key, lk.v = v;
    return v;
}

static int hearts_now(void) { /* the song's stars (the shim's hearts), -1 when nothing is rated */
    const char *p = rated_path();
    return p ? rate_kept(listen_key_at(p, rated_cue())) : -1;
}

/* A change of the song's stars or like told to the servers (catalogue.c rated_line, docs/server-library.md#ratings-
 * and-favorites): "<listen_key>\t<sid>\t<stars=N|like=0|1>\t<time>" appended to the ratings.out of every app on the
 * card whose q2app says ratings=2 (ratings=1 takes one number and is sent nothing); the sid is the song's server row's
 * (servermeta), or for a card song a duplicate of one names (serverdup), and only in that row's app's line. */
static void rated_out_for(const char *p, const char *what, int v) {
    char app[64] = "", sid[256] = "", line[600], q2app[700], out[700];
    if (!p) return;
    sqlite3 *db;
    sqlite3_stmt *st;
    if (sqlite3_open_v2(cat_path, &db, SQLITE_OPEN_READONLY, 0) == SQLITE_OK &&
        (sqlite3_prepare_v2(db, "select m.app, m.sid from servermeta m where m.id in (select id from servertable where "
                                "fileurl = ?1 union select id from serverdup where fileurl = ?1) limit 1", -1, &st, 0) == SQLITE_OK ||
         sqlite3_prepare_v2(db, "select m.app, m.sid from servermeta m join servertable s on s.id = m.id where s.fileurl = ?1",
                            -1, &st, 0) == SQLITE_OK)) {
        sqlite3_bind_text(st, 1, p, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW && sqlite3_column_text(st, 0) && sqlite3_column_text(st, 1))
            snprintf(app, sizeof app, "%s", (const char *)sqlite3_column_text(st, 0)),
                snprintf(sid, sizeof sid, "%s", (const char *)sqlite3_column_text(st, 1));
        sqlite3_finalize(st);
    }
    sqlite3_close(db);
    DIR *d = opendir(path("/mnt/mmc"));
    for (struct dirent *e; d && (e = readdir(d));) {
        if (e->d_name[0] != '.' || !e->d_name[1] || !strcmp(e->d_name, "..")) continue;
        snprintf(q2app, sizeof q2app, "%s/mnt/mmc/%s/q2app", root, e->d_name);
        char *t = read_all(q2app);
        const char *r = t ? strstr(t, "ratings=") : 0;
        int takes = r && (r == t || r[-1] == '\n') && atoi(r + 8) == 2;
        free(t);
        if (!takes) continue;
        int n = snprintf(line, sizeof line, "%08x\t%s\t%s=%d\t%u\n", listen_key(p), !strcmp(app, e->d_name + 1) ? sid : "",
                         what, v, (unsigned)time(0));
        snprintf(out, sizeof out, "%s/mnt/mmc/%s/ratings.out", root, e->d_name);
        FILE *f = n > 0 && n < (int)sizeof line ? fopen(out, "ab") : 0;
        if (f) fwrite(line, 1, (size_t)n, f), fclose(f);
    }
    if (d) closedir(d);
}

/* The FIFO's "rate N ID" (coda_rc_shim.c): 0 set, 1 refused (past 5, the table full or not written), 3 when ID is not
 * the song playing */
/* n stars for the song p names (its path, or a server row's fileurl): 0 set, 1 refused (past 5, the table full or not
 * written) */
static int rate_path(const char *p, int cue, int n) {
    if (n < 0 || n > 5) return 1;
    int k = rate_keep(listen_key_at(p, cue), n);
    if (k <= 0) logf_(k ? "rating not saved" : "ratings are full");
    if (k > 0) rated_out_for(p, "stars", n), ratings_copy_due(now_ms());
    ++q.seq;
    return k > 0 ? 0 : 1;
}
static int rate_cmd(int n, int id) {
    const char *p = rated_path();
    if (!p || id != playing_id()) return 3;
    return rate_path(p, rated_cue(), n);
}

/* The FIFO's "like ID" (the pin's coda_rc_shim.c, ratings.c rate_now_like): the like flipped */
/* path's like set to on in likes.db, and through to stock's myfav now or once it can be: 1 when kept */
static int like_set(sqlite3 *db, const char *p, int on) {
    char *u = sqlite3_mprintf(on ? "insert or ignore into myfav values (%Q);insert or replace into waiting values (%Q, 1)"
                                 : "delete from myfav where fileurl = %Q;insert or replace into waiting values (%Q, 0)",
                              p, p);
    int ok = db && sqlite3_exec(db, u, 0, 0, 0) == SQLITE_OK;
    sqlite3_free(u);
    lk.key = 0; /* read again */
    return ok;
}

static int path_liked(const char *p) { /* p's like in likes.db, 0 or 1 */
    sqlite3 *db = likes_open();
    sqlite3_stmt *st;
    int v = 0;
    if (db && sqlite3_prepare_v2(db, "select 1 from myfav where fileurl = ?", -1, &st, 0) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, p, -1, SQLITE_STATIC);
        v = sqlite3_step(st) == SQLITE_ROW;
        sqlite3_finalize(st);
    }
    sqlite3_close(db);
    return v;
}

/* the song p names liked (on 1) or not: 0 done (nothing to change counts), 1 not saved */
static int like_path(const char *p, int on) {
    if (path_liked(p) == on) return 0;
    sqlite3 *db = likes_open();
    int ok = like_set(db, p, on);
    if (ok) fav_flush(db);
    sqlite3_close(db);
    if (!ok) return logf_("like not saved"), 1;
    ++q.seq;
    rated_out_for(p, "like", on);
    ratings_copy_due(now_ms());
    return 0;
}

static int like_cmd(int id) {
    const char *p = rated_path();
    if (!p || id != playing_id()) return 3;
    return like_path(p, !liked_now());
}

/* What Q2PLAY/1's rating words name: song ID's path (a card song's, or a server row's fileurl) and its CUE start (a card
 * row's time, 0 for a whole file or a server row), 0 the song playing; 1 when there is one */
static int id_path(int id, char *out, size_t room, int *cue) {
    *cue = 0;
    if (!id) {
        const char *p = rated_path();
        *cue = rated_cue();
        return p && snprintf(out, room, "%s", p) < (int)room;
    }
    sqlite3 *db;
    sqlite3_stmt *st;
    int ok = 0, server = id >= CAT_ID_BASE;
    *out = 0;
    if (sqlite3_open_v2(server ? cat_path : db_path, &db, SQLITE_OPEN_READONLY, 0) == SQLITE_OK &&
        (sqlite3_prepare_v2(db, server ? "select fileurl, 0 from servertable where id = ?"
                                       : "select fileurl, max(ifnull(time, 0), 0) from songtable where id = ?", -1, &st, 0) == SQLITE_OK ||
         /* a songtable without stock's time columns (a test's stand-in): whole files */
         (!server && sqlite3_prepare_v2(db, "select fileurl, 0 from songtable where id = ?", -1, &st, 0) == SQLITE_OK))) {
        sqlite3_bind_int(st, 1, id);
        if (sqlite3_step(st) == SQLITE_ROW && sqlite3_column_text(st, 0)) {
            ok = snprintf(out, room, "%s", (const char *)sqlite3_column_text(st, 0)) < (int)room && *out;
            *cue = sqlite3_column_int(st, 1);
        }
        sqlite3_finalize(st);
    }
    sqlite3_close(db);
    return ok;
}

/* A server's stars and likes coming in (docs/server-library.md#ratings-and-favorites, catalogue.c's ratings.in): each
 * app on the card with ratings=1 or 2 may write .<id>/ratings.in whole, in ratings.out's columns. stars=N is kept by
 * the line's listen_key; like=0|1 is the song's path's (a server row's by its sid in servermeta, a card song's by its
 * key in songtable), a server row's offline copy taken out of the likes either way; a ratings=1 app's one number is
 * its star at five (the like, the stars left alone), else that many stars and no like. A line is passed over when the
 * song's own ratings.out line of the same kind is newer (a line of one number counts as both). The file is then
 * removed. Looked for every LIKES_LOOK_MS; it waits while the card's catalogue is not there for a sid's line. */
static unsigned long long in_looked;

static int out_newer(const char *app, const char *key, char kind, unsigned t) {
    char f[700], line[600];
    int newer = 0;
    snprintf(f, sizeof f, "%s/mnt/mmc/.%s/ratings.out", root, app);
    FILE *o = fopen(f, "r");
    while (o && !newer && fgets(line, sizeof line, o)) {
        char k[16], sid[256], v[32];
        unsigned when;
        if (sscanf(line, "%15[^\t]\t%255[^\t]\t%31[^\t]\t%u", k, sid, v, &when) != 4 &&
            sscanf(line, "%15[^\t]\t\t%31[^\t]\t%u", k, v, &when) != 3)
            continue;
        newer = !strcmp(k, key) && when > t && (kind == 'h' || v[0] == kind);
    }
    if (o) fclose(o);
    return newer;
}

static void in_song(sqlite3 *cat, const char *app, const char *sid, unsigned key, char *path_, size_t room, char *copy, size_t croom) {
    sqlite3_stmt *st;
    path_[0] = copy[0] = 0;
    if (*sid && cat && sqlite3_prepare_v2(cat, "select s.fileurl, m.local from servermeta m join servertable s on s.id = m.id "
                                                "where m.app = ? and m.sid = ?", -1, &st, 0) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, app, -1, SQLITE_STATIC), sqlite3_bind_text(st, 2, sid, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW && sqlite3_column_text(st, 0)) {
            snprintf(path_, room, "%s", (const char *)sqlite3_column_text(st, 0));
            if (sqlite3_column_text(st, 1)) snprintf(copy, croom, "%s", (const char *)sqlite3_column_text(st, 1));
        }
        sqlite3_finalize(st);
    }
    sqlite3 *db;
    if (*path_ || sqlite3_open_v2(db_path, &db, SQLITE_OPEN_READONLY, 0) != SQLITE_OK) return;
    if (sqlite3_prepare_v2(db, "select fileurl, max(ifnull(time, 0), 0) from songtable", -1, &st, 0) == SQLITE_OK ||
        sqlite3_prepare_v2(db, "select fileurl, 0 from songtable", -1, &st, 0) == SQLITE_OK) { /* a CUE track's key has its start */
        while (!*path_ && sqlite3_step(st) == SQLITE_ROW)
            if (sqlite3_column_text(st, 0) && listen_key_at((const char *)sqlite3_column_text(st, 0), sqlite3_column_int(st, 1)) == key)
                snprintf(path_, room, "%s", (const char *)sqlite3_column_text(st, 0));
        sqlite3_finalize(st);
    }
    sqlite3_close(db);
}

static void ratings_in_poll(unsigned long long t) {
    if (t < in_looked + LIKES_LOOK_MS) return;
    in_looked = t;
    DIR *d = opendir(path("/mnt/mmc"));
    for (struct dirent *e; d && (e = readdir(d));) {
        char f[700], line[600];
        if (e->d_name[0] != '.' || !e->d_name[1] || !strcmp(e->d_name, "..")) continue;
        snprintf(f, sizeof f, "%s/mnt/mmc/%s/q2app", root, e->d_name);
        char *m = read_all(f);
        const char *r = m ? strstr(m, "ratings=") : 0;
        int level = r && (r == m || r[-1] == '\n') ? atoi(r + 8) : 0;
        free(m);
        snprintf(f, sizeof f, "%s/mnt/mmc/%s/ratings.in", root, e->d_name);
        if (level < 1 || level > 2 || access(f, R_OK)) continue;
        const char *app = e->d_name + 1;
        sqlite3 *cat = 0, *likes = likes_open();
        if (sqlite3_open_v2(cat_path, &cat, SQLITE_OPEN_READONLY, 0) != SQLITE_OK) sqlite3_close(cat), cat = 0;
        FILE *in = fopen(f, "r");
        int changed = 0, wait = 0;
        while (in && fgets(line, sizeof line, in)) {
            char k[16] = "", sid[256] = "", v[32] = "";
            unsigned when = 0;
            if (sscanf(line, "%15[^\t]\t%255[^\t]\t%31[^\t]\t%u", k, sid, v, &when) != 4 &&
                (sid[0] = 0, sscanf(line, "%15[^\t]\t\t%31[^\t]\t%u", k, v, &when) != 3))
                continue;
            unsigned key = (unsigned)strtoul(k, 0, 16);
            int stars = -1, like = -1;
            if (!strncmp(v, "stars=", 6)) stars = atoi(v + 6);
            else if (!strncmp(v, "like=", 5)) like = atoi(v + 5) != 0;
            else if (*v >= '0' && *v <= '9') like = atoi(v) == 5, stars = atoi(v) < 5 ? atoi(v) : -1;
            char kind = v[0] >= '0' && v[0] <= '9' ? 'h' : v[0];
            if (!key || out_newer(app, k, kind, when)) continue;
            if (stars >= 0 && stars <= 5 && rate_keep(key, stars) > 0) changed = 1;
            if (like >= 0) {
                char song[1024], copy[1024];
                if (*sid && !cat) { wait = 1; break; }
                in_song(cat, app, sid, key, song, sizeof song, copy, sizeof copy);
                if (*song && like_set(likes, song, like)) changed = 1;
                if (*copy) like_set(likes, copy, 0);
            }
        }
        if (in) fclose(in);
        if (likes && changed) fav_flush(likes);
        sqlite3_close(likes), sqlite3_close(cat);
        if (!wait) unlink(f);
        if (changed) lk.key = 0, ++q.seq, ratings_copy_due(t), logf_("ratings from %s taken", app);
    }
    if (d) closedir(d);
}

/* ---- the card's copy of the ratings (docs/playd.md#the-cards-copy) ----
 * Today's Vamp's /mnt/mmc/.ratings.tsv (patch/ratings.c rc_*, docs/internals.md#ratings "Card copy"), for a computer:
 * /mnt/data is not on the card that USB storage shows. Two comment lines naming the columns, then "song", stars,
 * liked, path, a CUE track's start (always 0: q2playd keys a song by its path alone, docs/playd.md#cue-tracks), and "album", hearts, name, album artist
 * and, for an album without one of those, its folder. The tables hold hashes, so a pass reads the paths and tags back:
 * the likes first (liked, with any stars kept for them), then the library's songtable, then the card catalogue's
 * servertable, a page of rows each time round the loop, the rated still to find sorted for a binary search; a table
 * is read on only while ratings are still to find. The file is built in memory and written only if it differs (a
 * temporary name, synced, renamed); a file with more lines is kept as .ratings.tsv.1 once the new one is written,
 * unless that has more still, so a lost table or a half-built library cannot take the only copy. A pass starts
 * RC_WAIT_MS after a change of the stars, the likes or an album's hearts, after the start, when the card comes back
 * and when either library file changes (a scan, a catalogue built); with the card away it waits for the card. A
 * rating whose song or album is in none of the three has only its hash and stays out until it is back. */
#define RC_WAIT_MS 5000
#define RC_PAGE 256
#define RC_HEADER "#song\tstars\tliked\tpath\tcue_start\n#album\thearts\tname\talbum_artist\tfolder\n"
static const char *rc_rel = "/mnt/mmc/.ratings.tsv";
static struct {
    int due, on, table, card, oom;
    long long last;           /* the last row id read of the table */
    unsigned long long at;    /* the last change, or the last look */
    unsigned *rated[2], n[2]; /* the rated still to find: keys with their stars or hearts, sorted; taken: low bits 0 */
    unsigned left[2];
    char *out;
    size_t len, cap;
    struct { long long ino, mtime, size; } lib, cat;
} rc;
static int card_mounted(void);

static void ratings_copy_due(unsigned long long t) { rc.due = 1, rc.at = t; }

/* coverflow.c album_dir(p, 1): the length of p's folder, a disc folder ("CD2", "Disc 1", "disk2") as its album's */
static unsigned album_dir(const char *p) {
    const char *e = strrchr(p, '/');
    unsigned n = e ? (unsigned)(e - p) : 0, i = n;
    while (i && p[i - 1] >= '0' && p[i - 1] <= '9') --i;
    if (i == n) return n;
    i -= i && (p[i - 1] == ' ' || p[i - 1] == '_' || p[i - 1] == '-');
    if (i >= 3 && p[i - 3] == '/' && !strncasecmp(p + i - 2, "cd", 2)) return i - 3;
    if (i >= 5 && p[i - 5] == '/' && !strncasecmp(p + i - 4, "dis", 3) && ((p[i - 1] | 32) == 'c' || (p[i - 1] | 32) == 'k'))
        return i - 5;
    return n;
}
static unsigned fnv_lower(unsigned h, const char *s) {
    for (; s && *s; ++s) {
        unsigned char c = (unsigned char)*s;
        c += (unsigned char)((unsigned)(c - 'A') < 26u) * 32;
        h = (h ^ c) * 16777619u;
    }
    return h * 16777619u;
}
/* coverflow.c album_ident, an album's key in ringnav-album-ratings: the name and the album artist ASCII-lowercased,
 * else the name and the folder (disc folders as one, case kept); never 0 */
static unsigned album_key(const char *album, const char *artist, const char *p) {
    unsigned h = fnv_lower(2166136261u, album);
    p = p ? p : "";
    h = album && *album && artist && *artist ? fnv_lower(h, artist) : fnv(h, p, album_dir(p)) * 16777619u;
    return h | !h;
}
static unsigned unknown_album_key(void) { /* coverflow.c album_id's Unknown Album card: fnv(FNV_SEED, "?") */
    unsigned h = fnv(2166136261u, "?", 1) * 16777619u;
    return h | !h;
}

static int rc_cmp(const void *a, const void *b) {
    unsigned x = *(const unsigned *)a >> 3, y = *(const unsigned *)b >> 3;
    return x < y ? -1 : x > y;
}
/* key's stars or hearts in table a's still to find, taken; 0 when it has none there */
static int rc_take(int a, unsigned key) {
    unsigned lo = 0, hi = rc.n[a];
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2, w = rc.rated[a][mid] >> 3;
        if (w == key >> 3) {
            int v = (int)(rc.rated[a][mid] & 7);
            rc.rated[a][mid] &= ~7u;
            rc.left[a] -= v != 0;
            return v;
        }
        if (w < key >> 3) lo = mid + 1;
        else hi = mid;
    }
    return 0;
}

static void rc_put(const char *s, size_t n) {
    if (rc.oom) return;
    if (rc.len + n + 1 > rc.cap) {
        size_t cap = (rc.cap + n) * 2 + 4096;
        char *o = realloc(rc.out, cap);
        if (!o) {
            rc.oom = 1; /* ends the pass: a copy with rows missing must not replace the last */
            return;
        }
        rc.out = o, rc.cap = cap;
    }
    memcpy(rc.out + rc.len, s, n), rc.len += n;
}
/* playback_power.c scrobble_tag: s, at most room bytes, its tabs and line ends as spaces, then end */
static void rc_field(const char *s, size_t room, char end) {
    char b[1100];
    size_t n = 0;
    for (; s && *s && n < room && n < sizeof b; ++s) b[n++] = *s == '\t' || *s == '\n' || *s == '\r' ? ' ' : *s;
    rc_put(b, n), rc_put(&end, 1);
}
static void rc_song(const char *p, int stars, int liked, int cue) { /* cue: a CUE track's start, ratings.c rc_song's */
    char b[32];
    rc_put(b, (size_t)snprintf(b, sizeof b, "song\t%d\t%d\t", stars, liked));
    rc_field(p, 1099, '\t');
    if (cue) rc_put(b, (size_t)snprintf(b, sizeof b, "%d", cue));
    rc_put("\n", 1);
}
static void rc_album(const char *name, const char *artist, const char *p, int hearts) {
    char b[32];
    rc_put(b, (size_t)snprintf(b, sizeof b, "album\t%d\t", hearts));
    rc_field(name, 599, '\t');
    rc_field(artist, 299, '\t');
    unsigned dir = name && *name && artist && *artist ? 0 : p ? album_dir(p) : 0;
    rc_field(p, dir < 1100 ? dir : 1100, '\n');
}

static void rc_end(void) {
    free(rc.rated[0]), free(rc.rated[1]), free(rc.out);
    memset(rc.rated, 0, sizeof rc.rated), rc.out = 0, rc.len = rc.cap = 0, rc.on = rc.oom = 0;
}

/* table a's valid ratings (1 to 5), sorted; 0 with no memory */
static int rc_rated(int a) {
    unsigned *t = rates(&rt[a]), m = t ? rt[a].cap - 2 : 0;
    rc.n[a] = rc.left[a] = 0;
    if (!(rc.rated[a] = calloc(m + 1, sizeof *rc.rated[a]))) return 0;
    for (unsigned i = 0; i < m; i++)
        if ((t[i] & 7) && (t[i] & 7) <= 5u) rc.rated[a][rc.n[a]++] = t[i];
    qsort(rc.rated[a], rc.n[a], sizeof *rc.rated[a], rc_cmp);
    rc.left[a] = rc.n[a];
    return 1;
}

static void rc_start(void) {
    int h;
    if (!rc_rated(0) || !rc_rated(1)) {
        rc_end();
        return;
    }
    rc.on = 1, rc.table = 0, rc.last = 0;
    rc_put(RC_HEADER, sizeof RC_HEADER - 1);
    if ((h = rc_take(1, unknown_album_key()))) rc_album("Unknown Album", "", 0, h);
}

/* path's lines, 0 with no file; same, if asked, whether it is this copy */
static unsigned rc_read(const char *p, int *same) {
    FILE *f = fopen(p, "rb");
    char b[1024];
    size_t n, at = 0;
    unsigned lines = 0;
    int eq = f != 0;
    while (f && (n = fread(b, 1, sizeof b, f)) > 0) {
        eq = eq && at + n <= rc.len && !memcmp(b, rc.out + at, n);
        at += n;
        for (size_t i = 0; i < n; i++) lines += b[i] == '\n';
    }
    if (f) fclose(f);
    if (same) *same = eq && at == rc.len;
    return lines;
}

static void rc_write(void) {
    char file[640], tmp[700], one[700];
    int same;
    snprintf(file, sizeof file, "%s", path(rc_rel));
    snprintf(tmp, sizeof tmp, "%s.tmp", file), snprintf(one, sizeof one, "%s.1", file);
    unsigned lines = rc_read(file, &same), now = 0;
    if (same) return;
    FILE *f = fopen(tmp, "wb");
    int ok = f && fwrite(rc.out, 1, rc.len, f) == rc.len;
    if (f && (fflush(f) || fsync(fileno(f)))) ok = 0;
    if (f && fclose(f)) ok = 0;
    if (!ok) {
        unlink(tmp);
        logf_("cannot write %s", file);
        return;
    }
    for (size_t i = 0; i < rc.len; i++) now += rc.out[i] == '\n';
    if (lines > now && lines >= rc_read(one, 0)) rename(file, one);
    if (rename(tmp, file)) unlink(tmp);
}

static void rc_row(sqlite3_stmt *st) { /* a library row: id, fileurl, album, albumsonger, its CUE start */
    const char *p = (const char *)sqlite3_column_text(st, 1);
    int v, cue = sqlite3_column_int(st, 4);
    rc.last = sqlite3_column_int64(st, 0);
    if (!p) return;
    if (rc.left[0] && (v = rc_take(0, listen_key_at(p, cue)))) rc_song(p, v, 0, cue);
    const char *al = (const char *)sqlite3_column_text(st, 2), *aa = (const char *)sqlite3_column_text(st, 3);
    if (rc.left[1] && (v = rc_take(1, album_key(al, aa, p)))) rc_album(al, aa, p, v);
}

/* A page of the pass, then its end: a read that fails leaves the copy as it was, for the next change */
static void rc_page(void) {
    if (rc.table == 0) { /* the likes, liked, with any stars kept for them */
        sqlite3 *db = likes_open();
        sqlite3_stmt *st;
        if (!db || sqlite3_prepare_v2(db, "select fileurl from myfav order by rowid", -1, &st, 0) != SQLITE_OK) {
            sqlite3_close(db);
            rc_end();
            return;
        }
        while (sqlite3_step(st) == SQLITE_ROW)
            if (sqlite3_column_text(st, 0)) {
                const char *p = (const char *)sqlite3_column_text(st, 0);
                rc_song(p, rc_take(0, listen_key(p)), 1, 0); /* a like is its file's (myfav's fileurl) */
            }
        sqlite3_finalize(st), sqlite3_close(db);
        rc.table = 1, rc.last = 0;
        return;
    }
    if (rc.table < 3 && (rc.left[0] || rc.left[1])) {
        const char *file = rc.table == 1 ? db_path : cat_path,
                   *table = rc.table == 1 ? "songtable" : "servertable";
        sqlite3 *db = 0;
        sqlite3_stmt *st;
        int rows = 0, there = 0;
        if (access(file, R_OK) == 0 && sqlite3_open_v2(file, &db, SQLITE_OPEN_READONLY, 0) == SQLITE_OK) {
            if (sqlite3_prepare_v2(db, "select 1 from sqlite_master where type = 'table' and name = ?", -1, &st, 0) == SQLITE_OK) {
                sqlite3_bind_text(st, 1, table, -1, SQLITE_STATIC);
                there = sqlite3_step(st) == SQLITE_ROW;
                sqlite3_finalize(st);
            }
            /* a card row's time is its CUE start; a server row, or a songtable without stock's time columns, has none */
            char *u = sqlite3_mprintf("select id, fileurl, album, albumsonger, max(ifnull(time, 0), 0) from %s where id > ? "
                                      "order by id limit %d", table, RC_PAGE),
                 *whole = sqlite3_mprintf("select id, fileurl, album, albumsonger, 0 from %s where id > ? order by id limit %d",
                                          table, RC_PAGE);
            if (there && sqlite3_prepare_v2(db, u, -1, &st, 0) != SQLITE_OK && sqlite3_prepare_v2(db, whole, -1, &st, 0) != SQLITE_OK)
                there = -1;
            else if (there) {
                sqlite3_bind_int64(st, 1, rc.last);
                while (sqlite3_step(st) == SQLITE_ROW) rc_row(st), rows++;
                sqlite3_finalize(st);
            }
            sqlite3_free(u), sqlite3_free(whole);
        }
        sqlite3_close(db);
        if (there < 0) {
            logf_("cannot read %s for the ratings' copy", file);
            rc_end();
            return;
        }
        if (rows == RC_PAGE && !rc.oom) return;
        rc.table++, rc.last = 0;
        if (rc.table < 3) return;
    }
    if (!rc.oom) {
        if (card_mounted()) rc_write();
        else rc.due = 1; /* the card away (shared over USB): the pass again once it is back */
    }
    rc_end();
}

static void stamp(const char *p, long long *ino, long long *mtime, long long *size, int *moved) {
    struct stat s;
    long long i = 0, m = 0, z = 0;
    if (!stat(p, &s)) i = (long long)s.st_ino, m = (long long)s.st_mtime, z = (long long)s.st_size;
    *moved |= i != *ino || m != *mtime || z != *size;
    *ino = i, *mtime = m, *size = z;
}

/* Each RC_WAIT_MS: a library file changed, or the card back, makes a pass due; a due one starts once nothing has
 * changed for RC_WAIT_MS and the card is there. 1 while a pass is under way, for the loop's wait. */
static int ratings_copy_poll(unsigned long long t) {
    if (rc.on) return rc_page(), rc.on;
    if (!rc.at) {
        rc.due = 1, rc.at = t | !t;
        stamp(db_path, &rc.lib.ino, &rc.lib.mtime, &rc.lib.size, &rc.due);
        stamp(cat_path, &rc.cat.ino, &rc.cat.mtime, &rc.cat.size, &rc.due);
        return 0;
    }
    if (t < rc.at + RC_WAIT_MS) return 0;
    rc.at = t;
    int card = card_mounted(), moved = 0;
    stamp(db_path, &rc.lib.ino, &rc.lib.mtime, &rc.lib.size, &moved);
    stamp(cat_path, &rc.cat.ino, &rc.cat.mtime, &rc.cat.size, &moved);
    if (moved || (card && !rc.card)) rc.due = 1;
    rc.card = card;
    if (!rc.due || !card) return 0;
    rc.due = 0;
    rc_start();
    return rc.on;
}

/* ---- albums' hearts (docs/playd.md#albums-hearts) ----
 * Today's Vamp's (patch/ratings.c, docs/internals.md#ratings "Albums"): an album's 0 to 5 hearts in
 * /mnt/data/ringnav-album-ratings, the song table's format, keyed by album_key. Only Favorite and Unfavorite are given
 * (5 or 0, the queue menu's; there is no Rate Album, so 1 to 4 kept before stay as they are). An album's favourite is
 * its songs' like: reaching 5 likes every song of the album (the library's and the card catalogue's rows with its
 * key), leaving 5 takes them all out of the likes, each written through and told to the servers as any like, their
 * stars left alone. ponytail: leaving 5 takes out a song liked on its own too, as today's does. */

/* row id's album, album artist and path (cut to their buffers), from the library or for a server id the card catalogue: 1 when found */
static int album_of(int id, char al[600], char aa[600], char p[1100]) {
    sqlite3 *db;
    sqlite3_stmt *st;
    int found = 0;
    if (sqlite3_open_v2(id >= CAT_ID_BASE ? cat_path : db_path, &db, SQLITE_OPEN_READONLY, 0) == SQLITE_OK &&
        sqlite3_prepare_v2(db, id >= CAT_ID_BASE ? "select album, albumsonger, fileurl from servertable where id = ?"
                                                 : "select album, albumsonger, fileurl from songtable where id = ?",
                           -1, &st, 0) == SQLITE_OK) {
        sqlite3_bind_int(st, 1, id);
        if (sqlite3_step(st) == SQLITE_ROW && sqlite3_column_text(st, 2)) {
            snprintf(al, 600, "%s", sqlite3_column_text(st, 0) ? (const char *)sqlite3_column_text(st, 0) : "");
            snprintf(aa, 600, "%s", sqlite3_column_text(st, 1) ? (const char *)sqlite3_column_text(st, 1) : "");
            snprintf(p, 1100, "%s", (const char *)sqlite3_column_text(st, 2));
            found = 1;
        }
        sqlite3_finalize(st);
    }
    sqlite3_close(db);
    return found;
}

/* every song of album key (its name al) in file's table liked or not; how many changed */
static int album_likes(sqlite3 *likes, const char *file, const char *table, const char *al, unsigned key, int on) {
    sqlite3 *db;
    sqlite3_stmt *st;
    int n = 0;
    char *u = sqlite3_mprintf("select fileurl, album, albumsonger from %s where coalesce(album, '') = ? collate nocase "
                              "order by id", table);
    if (access(file, R_OK) == 0 && sqlite3_open_v2(file, &db, SQLITE_OPEN_READONLY, 0) == SQLITE_OK) {
        if (sqlite3_prepare_v2(db, u, -1, &st, 0) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, al, -1, SQLITE_STATIC);
            while (sqlite3_step(st) == SQLITE_ROW) {
                const char *p = (const char *)sqlite3_column_text(st, 0);
                if (!p || album_key((const char *)sqlite3_column_text(st, 1), (const char *)sqlite3_column_text(st, 2), p) != key)
                    continue;
                if (like_set(likes, p, on)) rated_out_for(p, "like", on), ++n;
            }
            sqlite3_finalize(st);
        }
        sqlite3_close(db);
    }
    sqlite3_free(u);
    return n;
}

/* The FIFO's "album N ID": song ID's album made a favourite (5) or not (0). 0 done, 1 refused (another N, the table
 * full, not written), 3 when ID is no song of the library */
static int album_cmd(int n, int id) {
    char al[600], aa[600], p[1100];
    if (n != 0 && n != 5) return 1;
    if (!album_of(id, al, aa, p)) return 3;
    unsigned key = album_key(al, aa, p);
    int was = table_kept(&rt[1], key), k = table_keep(&rt[1], key, n);
    if (k <= 0) return logf_(k ? "album rating not saved" : "ratings are full"), 1;
    if ((was == 5) != (n == 5)) {
        sqlite3 *likes = likes_open();
        int changed = album_likes(likes, db_path, "songtable", al, key, n == 5) +
                      album_likes(likes, cat_path, "servertable", al, key, n == 5);
        if (likes && changed) fav_flush(likes);
        sqlite3_close(likes);
    }
    lk.key = 0, ++q.seq;
    ratings_copy_due(now_ms());
    return 0;
}

/* ---- play counts (docs/playd.md#play-counts) ----
 * Today's Vamp's (docs/internals.md#play-counts, playback_power.c play_count), in its file: a song over LISTEN_MIN_S
 * counts once half of it, or LISTEN_MAX_S, has been heard, a step of up to 3 s between the player's seconds while it
 * plays (a longer one is a seek, a pause hears nothing); a new song, or back under 2 s from past LISTEN_MIN_S (a
 * repeat, a seek to the start), is a new play. PLAYS_SLOTS key/count pairs, 4 KB, the card's .q2pod/ringnav-plays,
 * read at the first count and written whole: the song counted moves first, and with no free slot the furthest back of
 * the lowest counts is replaced. A song is keyed as its rating is (rated_path); Podcasts, Audiobooks and M4B files
 * are not counted (navigation.c spoken). With no card copy the flash file a release before wrote,
 * /mnt/data/ringnav-plays, is read and copied to the card once, never written; with the card away the counts are
 * kept here and written once it is back (card_store.c's blob). */
#define LISTEN_MIN_S 30
#define LISTEN_MAX_S 240
#define PLAYS_SLOTS 512
#define CARD_LOOK_MS 2000 /* a count kept while the card is away: the card looked for this often */
static const char *plays_card_rel = "/mnt/mmc/.q2pod/ringnav-plays", *plays_flash_rel = "/mnt/data/ringnav-plays";
static struct { unsigned key, n; } plays[PLAYS_SLOTS];
static struct { int read, held, moved; unsigned key; int sec, heard, done; unsigned long long looked; } pc;

static int card_mounted(void) { /* the card's mount line in /proc/mounts, as q2libd reads it */
    char line[600];
    int on = 0;
    FILE *f = fopen(path("/proc/mounts"), "r");
    while (f && !on && fgets(line, sizeof line, f)) on = strstr(line, " /mnt/mmc ") != 0;
    if (f) fclose(f);
    return on;
}

static int plays_card_save(void) {
    char dir[640];
    snprintf(dir, sizeof dir, "%s/mnt/mmc/.q2pod", root);
    mkdir(dir, 0755);
    return blob_save(path(plays_card_rel), plays, sizeof plays);
}

static void plays_load(void) {
    if (pc.read) return;
    pc.read = 1;
    int card = card_mounted(), n = -1;
    FILE *f = card ? fopen(path(plays_card_rel), "rb") : 0;
    if (f) n = (int)fread(plays, 1, sizeof plays, f), fclose(f);
    else if ((f = fopen(path(plays_flash_rel), "rb"))) { /* no card copy yet: the flash file, copied there once */
        n = (int)fread(plays, 1, sizeof plays, f), fclose(f);
        if (n == (int)sizeof plays && card) pc.moved = plays_card_save();
    }
    if (n != (int)sizeof plays) memset(plays, 0, sizeof plays);
}

static void plays_write(void) { /* on the card, or kept for it */
    pc.held = !card_mounted() || !plays_card_save();
    if (!pc.held) pc.moved = 1;
    if (pc.held) logf_("play counts kept for the card");
}

static void play_count(unsigned key) {
    plays_load();
    int i = 0;
    for (int j = 0; j < PLAYS_SLOTS && plays[i].key != key; j++)
        if (plays[j].key == key || plays[j].n <= plays[i].n) i = j;
    unsigned n = plays[i].key == key ? plays[i].n + 1 : 1;
    for (; i > 0; i--) plays[i] = plays[i - 1];
    plays[0].key = key, plays[0].n = n;
    plays_write();
}

static int spoken(const char *p) { /* under the card's Podcasts or Audiobooks, or an M4B */
    const char *ext = strrchr(p, '.'), *in = "/mnt/mmc/";
    if (ext && !strcasecmp(ext, ".m4b")) return 1;
    if (strncmp(p, in, strlen(in))) return 0;
    p += strlen(in);
    return (!strncasecmp(p, "Podcasts", 8) && (!p[8] || p[8] == '/')) || (!strncasecmp(p, "Audiobooks", 10) && (!p[10] || p[10] == '/'));
}

/* The player's second (media-info's) for the song playing, len its length */
static void listen_tick(int sec, int len) {
    const char *p = rated_path();
    if (!p || spoken(q.file)) return;
    unsigned key = listen_key_at(p, rated_cue());
    if (key != pc.key || (sec < 2 && pc.sec > LISTEN_MIN_S)) pc.key = key, pc.sec = sec, pc.heard = pc.done = 0;
    int d = sec - pc.sec;
    if (d > 0 && d <= 3 && q.state == PLAYING) pc.heard += d;
    pc.sec = sec;
    int listen = len / 2 < LISTEN_MAX_S ? len / 2 : LISTEN_MAX_S;
    if (!pc.done && len > LISTEN_MIN_S && pc.heard >= listen) pc.done = 1, play_count(key);
}

static void plays_flush(unsigned long long t) { /* counts kept while the card was away: written once it is back */
    if (!pc.held || t < pc.looked + CARD_LOOK_MS) return;
    pc.looked = t;
    if (card_mounted() && plays_card_save()) pc.held = 0, pc.moved = 1;
}

/* ---- Resume (docs/playd.md#resume) ----
 * Today's Vamp's long-song places (docs/internals.md#resume, playback_power.c resume_poll), in its file: a song at
 * least [Q2POD] RESUMEMIN minutes long (20 to 120 in fives, 30 by default, 0 Off), or spoken (an M4B, or under the
 * card's Podcasts or Audiobooks) whatever its length, keeps its place by its path's hash (listen_key's with no CUE start)
 * in RESUME_SLOTS key/second pairs, 4 KB, the card's .q2pod/ringnav-resume, the most recent first, written whole: each
 * RESUME_SAVE_S of movement, once the second stands still two reads (a pause) and as another song starts. A place
 * within RESUME_EDGE_S of either end is forgotten. A long song with a place that starts playing under RESUME_START_S
 * seeks there (paused, it waits for Play). A song's first second read only notes it, so the song before's time never
 * counts for it. The flash file of a release before is read until the card has one; with the card away the ring is
 * kept here for it, as the play counts are. */
#define RESUME_SLOTS 512
#define RESUME_EDGE_S 30
#define RESUME_SAVE_S 60
#define RESUME_START_S 5
static const char *resume_card_rel = "/mnt/mmc/.q2pod/ringnav-resume", *resume_flash_rel = "/mnt/data/ringnav-resume";
static struct { unsigned key; int sec; } spots[RESUME_SLOTS];
static struct {
    int read, held, min;
    unsigned key;                            /* the song read, 0 none: its first second then only noted */
    int settle, on, sec, saved, still, pending, total;
    int cue, cue_end; /* the song read's CUE span in its file (0 0 a whole file): a place is kept as its file's */
    unsigned long long looked;
} rs;

static int resume_min(void) { /* Resume Songs' minutes, 0 Off (crossfade.c resume_min) */
    char *t = read_all(path("/mnt/data/config.ini"));
    int n = t ? ini_get(t, "Q2POD", "RESUMEMIN", 30) : 30;
    free(t);
    return !n ? 0 : n >= 20 && n <= 120 && !(n % 5) ? n : 30;
}

static void spots_load(void) {
    if (rs.read) return;
    rs.read = 1, rs.min = resume_min();
    int card = card_mounted(), n = -1;
    FILE *f = card ? fopen(path(resume_card_rel), "rb") : 0;
    if (!f) f = fopen(path(resume_flash_rel), "rb");
    if (f) n = (int)fread(spots, 1, sizeof spots, f), fclose(f);
    if (n != (int)sizeof spots) memset(spots, 0, sizeof spots);
}

static void spots_write(void) {
    char dir[640];
    snprintf(dir, sizeof dir, "%s/mnt/mmc/.q2pod", root);
    if (card_mounted() && (mkdir(dir, 0755), blob_save(path(resume_card_rel), spots, sizeof spots))) rs.held = 0;
    else rs.held = 1;
}

static int spot_at(unsigned key) {
    for (int i = 0; i < RESUME_SLOTS; ++i)
        if (spots[i].key == key) return spots[i].sec;
    return 0;
}

/* key's place moved first at sec, or forgotten near either end (playback_power.c spot_keep) */
/* sec of total into the song, kept as its file's place, at seconds in (a CUE track's start; 0 for a whole file) */
static void spot_keep(unsigned key, int sec, int total, int at) {
    int i = 0, keep = sec >= RESUME_EDGE_S && sec < total - RESUME_EDGE_S;
    sec += at;
    while (i < RESUME_SLOTS - 1 && spots[i].key != key) i++;
    if (keep ? !i && spots[0].key == key && spots[0].sec == sec : spots[i].key != key) return;
    if (keep) {
        for (; i > 0; i--) spots[i] = spots[i - 1];
        spots[0].key = key, spots[0].sec = sec;
    } else {
        for (; i < RESUME_SLOTS - 1; i++) spots[i] = spots[i + 1];
        spots[i].key = 0, spots[i].sec = 0;
    }
    spots_write();
}

/* the song read before: its place kept as another starts (start_from) */
static void resume_leave(void) {
    if (rs.key && rs.on && !rs.pending) spot_keep(rs.key, rs.sec, rs.total, rs.cue);
    rs.key = 0;
}

/* The player's second for the song playing (media-info's), len its length */
static void resume_tick(int sec, int len) {
    if (!q.n || !*q.file || len <= 0) return;
    unsigned key = listen_key(q.file); /* the file's alone (playback.c's resume_key): a CUE file keeps one place */
    if (key != rs.key || q.cue_start != rs.cue) { /* another song, or the same file's next CUE track */
        resume_leave();
        rs.key = key, rs.on = 0, rs.settle = 1, rs.cue = q.cue_start, rs.cue_end = q.cue_end;
        return;
    }
    if (rs.settle) {
        rs.settle = 0;
        spots_load();
        rs.on = (rs.min && len >= rs.min * 60) || spoken(q.file);
        /* today's Vamp keeps one place a file, its file's (a CUE book's tracks share it): one inside this track's
         * span is gone back to, one in another track left for that track */
        int at = rs.on ? spot_at(key) - rs.cue : 0;
        rs.pending = at > 0 && (!rs.cue_end || at < rs.cue_end - rs.cue) ? at : 0;
        rs.sec = rs.saved = sec, rs.still = 0;
    }
    rs.total = len;
    if (rs.pending) {
        if (sec < 1 || q.state != PLAYING) return; /* a paused start waits for Play */
        if (sec < RESUME_START_S) {
            char s[16];
            snprintf(s, sizeof s, "%d", rs.cue + rs.pending); /* the file's place */
            player_send("mcl-seek", s);
            sec = rs.pending, q.pos_ms = sec * 1000, ++q.seq;
        }
        rs.pending = 0, rs.sec = rs.saved = sec;
        return;
    }
    if (!rs.on) return;
    rs.still = sec == rs.sec ? rs.still + 1 : 0;
    rs.sec = sec;
    int moved = sec - rs.saved;
    if (moved && (rs.still >= 2 || moved >= RESUME_SAVE_S || moved <= -RESUME_SAVE_S)) rs.saved = sec, spot_keep(key, sec, len, rs.cue);
}

static void resume_flush(unsigned long long t) { /* the ring kept while the card was away */
    if (!rs.held || t < rs.looked + CARD_LOOK_MS) return;
    rs.looked = t;
    if (card_mounted() && blob_save(path(resume_card_rel), spots, sizeof spots)) rs.held = 0;
}

/* ---- Memory Playback (docs/playd.md#memory-playback) ----
 * Today's Vamp's queue snapshot (playback.c playback_save, docs/internals.md#memory-playback-and-a-streamed-queue), in
 * its format, so either system brings back what the other kept: the card's .q2pod/ringnav-queue, version 4 (a queue
 * without advanced play): the header's words, the queue's order twice and n zeros, then each song's identity (its
 * path's length with the NUL, CUE start and end) and path; the checksum FNV-1a over the whole with its own word 0. The
 * second goes in ringnav-queue-elapsed beside it (the checkpoint: its checksum, the snapshot's, the place, the second)
 * at a pause or a stop and every CHECKPOINT_MS playing, and the snapshot is written again when the queue or its place
 * changes. Kept only while [PLAYSET] MEMORYPLAY (1 Track, 2 Location) or [SYSSET] CARMODE is on, for a queue of
 * library songs or an app's answer (its songs on the card by path, the rest in the tail beside: tail_write), not a
 * source's URL, at most SAVE_LIMIT songs (past it the kept one is dropped). At the start the queue comes back paused, at its second for Location and from the song's start for Track;
 * in car mode playing at its second, once the player connects (memeory_startplayer, ringnav_boot). A snapshot with
 * advanced play (version 3, or 2) comes back as its queue's rows; a song no longer in the library is left out; one
 * holding a Stream Cache copy comes back as the paths whose files are there, and its app is asked for the rest
 * (stream_ask). With no
 * card copy the flash files of a release before, /mnt/data/ringnav-queue and its -elapsed, are read. */
#define SAVE_LIMIT 999
#define SNAP_MAGIC 0x5132524eu
#define CHECKPOINT_MS 30000
#define MEMORY_LOOK_MS 500
#define TAIL_MAGIC 0x51325254u
static const char *snap_card_rel = "/mnt/mmc/.q2pod/ringnav-queue", *snap_flash_rel = "/mnt/data/ringnav-queue",
                  *tail_card_rel = "/mnt/mmc/.q2pod/ringnav-queue-stream";
static struct {
    int mode;                /* 0 off, 1 Track, 2 Location, 3 car mode */
    long long stamp;         /* config.ini's, when mode was read */
    unsigned sig, sum;       /* the queue's as kept (queue_sig), the kept snapshot's checksum */
    int at, sec, go;         /* the place and second kept; go: car mode's second + 1, started once the player is there */
    unsigned long long looked, at_ms;
} mp = {.at = -1, .sec = -1};

static void memory_mode(void) {
    long long stamp = file_stamp(path("/mnt/data/config.ini"));
    if (stamp == mp.stamp) return;
    mp.stamp = stamp;
    char *t = read_all(path("/mnt/data/config.ini"));
    int m = t ? ini_get(t, "PLAYSET", "MEMORYPLAY", 0) : 0, car = t ? ini_get(t, "SYSSET", "CARMODE", 0) : 0;
    free(t);
    mp.mode = car == 1 ? 3 : m == 1 || m == 2 ? m : 0;
}

/* A streamed queue's songs not on the card at a restore, asked of their app (stream_ask, docs/playd.md#a-streamed-queue-
 * at-a-restore): the request until it is written, the saved songs after the current one not restored (each with its
 * NUL), the seq, the app, the queue's list counter then and when the step began */
enum { SR_NONE, SR_ASK, SR_SENT };
static struct {
    int state, woke;
    char app[64], *req, *rows;
    size_t size, rows_len;
    unsigned seq, list, nrows;
    unsigned long long at;
} sr;

/* The songs still to come of a stream, for the tail: while the queue is an app's answer, its m3u's entries from the one
 * waited for on (card paths, as m3u_read takes them); while a restore's ask waits, the saved ones not restored. Each
 * with its NUL, at most room of them; 0 with none. */
static char *stream_tail(unsigned room, unsigned *k, size_t *bytes) {
    char *out = 0, line[1100];
    size_t len = 0;
    *k = 0, *bytes = 0;
    if (sr.state && sr.rows_len) {
        if (!(out = malloc(sr.rows_len))) return 0;
        memcpy(out, sr.rows, sr.rows_len);
        for (const char *p = out; p < out + sr.rows_len && *k < room; p += strlen(p) + 1) ++*k, len = (size_t)(p - out) + strlen(p) + 1;
        *bytes = len;
        return out;
    }
    FILE *f = mq.on ? fopen(path(mq.file), "r") : 0;
    for (int entry = 0; f && *k < room && fgets(line, sizeof line, f);) {
        char *l = line;
        if (!strncmp(l, "\xEF\xBB\xBF", 3)) l += 3;
        l[strcspn(l, "\r\n")] = 0;
        if (!*l || *l == '#' || entry++ < mq.next || !card_path(l)) continue;
        size_t n = strlen(l) + 1;
        char *g = realloc(out, len + n);
        if (!g) break;
        out = g, memcpy(out + len, l, n), len += n, ++*k;
    }
    if (f) fclose(f);
    if (!*k) free(out), out = 0;
    *bytes = len;
    return out;
}
static unsigned queue_sig(void) { /* the ids in play order, or the paths and the tail kept beside them */
    unsigned h = fnv(2166136261u, &q.n, sizeof q.n);
    for (int i = 0; i < q.n; ++i)
        h = q.paths ? fnv(h, q.paths[i], strlen(q.paths[i]) + 1) : fnv(h, &q.ids[q.order[i]], sizeof *q.ids);
    if (q.paths) {
        unsigned k;
        size_t bytes;
        char *tail = stream_tail(SAVE_LIMIT, &k, &bytes);
        if (tail) h = fnv(h, tail, bytes), free(tail);
    }
    return h;
}

/* id's path (a card song's, else a server row's fileurl) through the two statements */
static int path_of(sqlite3_stmt *card, sqlite3_stmt *cat, int id, char *out, size_t room) {
    sqlite3_stmt *st = id >= CAT_ID_BASE ? cat : card;
    int ok = 0;
    if (id < 0) return pq_path(id) && snprintf(out, room, "%s", pq_path(id)) < (int)room;
    if (!st) return 0;
    sqlite3_reset(st);
    sqlite3_bind_int(st, 1, id);
    if (sqlite3_step(st) == SQLITE_ROW && sqlite3_column_text(st, 0))
        ok = snprintf(out, room, "%s", (const char *)sqlite3_column_text(st, 0)) < (int)room;
    return ok && *out;
}

static int snap_save(const char *rel, const void *buf, size_t n) {
    char dir[640];
    snprintf(dir, sizeof dir, "%s/mnt/mmc/.q2pod", root);
    mkdir(dir, 0755);
    return blob_save(path(rel), buf, n);
}

static void checkpoint_write(int sec) {
    char rel[64];
    unsigned c[4] = {0, mp.sum, (unsigned)q.at, (unsigned)sec};
    c[0] = fnv(2166136261u, c + 1, 3 * sizeof *c);
    snprintf(rel, sizeof rel, "%s-elapsed", snap_card_rel);
    if (snap_save(rel, c, sizeof c)) mp.sec = sec;
}

static void snap_drop(void) {
    char rel[64];
    snprintf(rel, sizeof rel, "%s-elapsed", snap_card_rel);
    unlink(path(snap_card_rel)), unlink(path(rel));
}

/* The tail beside the snapshot whose checksum is sum (playback.c save_tail): TAIL_MAGIC, a checksum of what follows,
 * sum, the count, then the paths of the songs still to come of a stream (stream_tail), each with its NUL, at most
 * SAVE_LIMIT with the queue's n. None: the file goes. */
static void tail_write(unsigned sum, unsigned n) {
    unsigned k = 0;
    size_t bytes = 0;
    char *paths = q.paths ? stream_tail(SAVE_LIMIT - n, &k, &bytes) : 0;
    unsigned *buf = paths ? malloc(16 + bytes) : 0;
    if (!buf) {
        free(paths);
        unlink(path(tail_card_rel));
        return;
    }
    buf[0] = TAIL_MAGIC, buf[2] = sum, buf[3] = k;
    memcpy(buf + 4, paths, bytes);
    buf[1] = fnv(2166136261u, buf + 2, 8 + bytes);
    snap_save(tail_card_rel, buf, 16 + bytes);
    free(buf), free(paths);
}

/* the queue as a version 4 snapshot: 1 when the card took it */
static int snap_write(int sec) {
    sqlite3 *db = 0, *cat = 0;
    sqlite3_stmt *a = 0, *b = 0;
    if (sqlite3_open_v2(db_path, &db, SQLITE_OPEN_READONLY, 0) == SQLITE_OK)
        sqlite3_prepare_v2(db, "select fileurl from songtable where id = ?", -1, &a, 0);
    if (sqlite3_open_v2(cat_path, &cat, SQLITE_OPEN_READONLY, 0) == SQLITE_OK)
        sqlite3_prepare_v2(cat, "select fileurl from servertable where id = ?", -1, &b, 0);
    unsigned n = (unsigned)q.n, size = 56 + n * 12, room = size + n * 1036, len;
    unsigned char *buf = malloc(room), *p = buf ? buf + size : 0;
    int ok = buf != 0;
    char song[1024];
    for (unsigned i = 0; ok && i < n; ++i) {
        ok = q.paths ? snprintf(song, sizeof song, "%s", q.paths[i]) < (int)sizeof song
                     : path_of(a, b, q.ids[q.order[i]], song, sizeof song);
        unsigned id3[3] = {(len = (unsigned)strlen(song)) + 1, 0, 0};
        if (ok) memcpy(p, id3, sizeof id3), memcpy(p + 12, song, len + 1), p += 12 + len + 1;
    }
    sqlite3_finalize(a), sqlite3_finalize(b), sqlite3_close(db), sqlite3_close(cat);
    if (ok) {
        size = (unsigned)(p - buf);
        unsigned h[14] = {SNAP_MAGIC, 4, size, 0, n, (unsigned)q.at, (unsigned)sec, 0, 2, 0, (unsigned)q.at, 0, 0, 0xf001};
        memcpy(buf, h, sizeof h);
        for (unsigned i = 0; i < n * 3; ++i) {
            unsigned v = i < n * 2 ? i % n : 0;
            memcpy(buf + 56 + i * 4, &v, 4);
        }
        unsigned sum = fnv(2166136261u, buf, size);
        memcpy(buf + 12, &sum, 4);
        ok = snap_save(snap_card_rel, buf, size);
        if (ok) mp.sum = sum, mp.sec = sec, tail_write(sum, n);
    }
    free(buf);
    return ok;
}

/* the queue kept as it changes (the main loop's, and at the end) */
static void memory_poll(unsigned long long t, int last) {
    if (!last && t < mp.looked + MEMORY_LOOK_MS) return;
    mp.looked = t;
    memory_mode();
    if (!mp.mode || src.on || !q.n || (q.paths && q.np != q.n)) return;
    unsigned sig = queue_sig();
    int sec = q.pos_ms / 1000;
    if (sig == mp.sig && q.at == mp.at) {
        if (sec != mp.sec && (last || q.state != PLAYING || t >= mp.at_ms + CHECKPOINT_MS) && card_mounted())
            checkpoint_write(sec), mp.at_ms = t;
        return;
    }
    if (!card_mounted()) return;
    if (q.n > SAVE_LIMIT) snap_drop(), mp.sig = sig, mp.at = q.at;
    else if (snap_write(sec)) mp.sig = sig, mp.at = q.at, mp.at_ms = t;
}

/* rel read whole (at most room bytes): its length, -1 for none; the card's, else the flash's */
static long snap_read(const char *card_rel, const char *flash_rel, unsigned char *buf, size_t room) {
    FILE *f = card_mounted() ? fopen(path(card_rel), "rb") : 0;
    if (!f) f = fopen(path(flash_rel), "rb");
    if (!f) return -1;
    size_t n = fread(buf, 1, room, f);
    fclose(f);
    return (long)n;
}

/* ---- a streamed queue at a restore (docs/playd.md#a-streamed-queue-at-a-restore) ----
 * Today's Vamp's ask (patch/addon.c addon_resume_ask, docs/internals.md#memory-playback-and-a-streamed-queue): Memory
 * Playback brings back only the songs whose files are on the card, so a stream's others are asked of the app whose
 * folder holds a saved song, when its q2app says resume=1 and a song after the current one was not restored. Once the
 * app listens (started through q2pkgd as for a catplay) /tmp/q2-<id>.resume is written whole: "<seq> <index> <seconds>
 * paused|playing", then every saved song's path a line, the snapshot's then the tail's, index the current song's among
 * them. The app answers resumeack=<seq> <code> in its state file (0 resumed, 1 not its songs, 2 it cannot) and a .play
 * of that seq whose m3u starts with the song restored: that song stays where it is (paused stays paused, nothing
 * loaded) and the m3u's songs after it are the queue's rest, as any answer grows. The app not listening within
 * SR_START_MS, no .play within SR_WAIT_MS of the request, a code other than 0, an answer starting with another song or
 * another queue played first: the songs on the card are the queue, and the log says why. */
#define SR_START_MS 30000
#define SR_WAIT_MS 30000

/* path's app and sid, a Stream Cache copy's or a server row's (/mnt/mmc/.<id>/cat/<album>/<sid>.<suffix>) */
static int song_sid(const char *p, char *app, size_t an, char *sid, size_t sn) {
    if (stream_sid(p, app, an, sid, sn)) return 1;
    const char *base = strrchr(p, '/'), *dot = base ? strrchr(base, '.') : 0;
    if (app_of(p, app, an) || !base || !dot || dot == base + 1) return 0;
    snprintf(sid, sn, "%.*s", (int)(dot - base - 1), base + 1);
    return 1;
}
static int same_song(const char *a, const char *b) { /* catalogue.c catalogue_same_song */
    char a1[64], s1[128], a2[64], s2[128];
    return !strcmp(a, b) || (song_sid(a, a1, sizeof a1, s1, sizeof s1) && song_sid(b, a2, sizeof a2, s2, sizeof s2) &&
                             !strcmp(a1, a2) && !strcmp(s1, s2));
}

/* the app id in a card path /mnt/mmc/.<id>/..., 1 to 15 of a-z0-9- (patch/addon.c card_id) */
static int card_app(const char *p, char *id, size_t room) {
    const char *pre = "/mnt/mmc/.", *s = p + strlen(pre), *e;
    if (strncmp(p, pre, strlen(pre)) || !(e = strchr(s, '/')) || e == s || e - s > 15 || (size_t)(e - s) >= room) return 0;
    for (const char *c = s; c < e; ++c)
        if (!(*c >= 'a' && *c <= 'z') && !(*c >= '0' && *c <= '9') && *c != '-') return 0;
    snprintf(id, room, "%.*s", (int)(e - s), s);
    return 1;
}

static int resumes(const char *app) { /* its q2app says resume=1 */
    char f[400];
    snprintf(f, sizeof f, "%s/mnt/mmc/.%s/q2app", root, app);
    char *m = read_all(f);
    const char *r = m ? strstr(m, "resume=") : 0;
    int on = r && (r == m || r[-1] == '\n') && atoi(r + 7) == 1;
    free(m);
    return on;
}

static void stream_end(const char *why) {
    if (sr.state && why) logf_("resume: %s: %s; the restored songs on the card play as they are", sr.app, why);
    else if (sr.state) logf_("resume: %s resumed the stream, %u songs to come", sr.app, sr.nrows);
    free(sr.req), free(sr.rows);
    sr.req = sr.rows = 0, sr.size = sr.rows_len = 0, sr.nrows = 0, sr.state = SR_NONE;
}

/* The restored stream's ask: saved, n paths in the snapshot's order, in[i] whether path i was restored, at the index
 * of the song made current, sec its second; the tail beside the snapshot whose checksum is sum adds its paths. */
static void stream_ask(const char *const *saved, const unsigned char *in, unsigned n, unsigned at, int sec, unsigned sum) {
    size_t room = 16 + (size_t)SAVE_LIMIT * 1025;
    unsigned *tail = card_mounted() ? malloc(room) : 0, k = 0;
    FILE *f = tail ? fopen(path(tail_card_rel), "rb") : 0;
    size_t got = f ? fread(tail, 1, room, f) : 0;
    if (f) fclose(f);
    if (got < 16 || tail[0] != TAIL_MAGIC || tail[2] != sum || tail[3] > SAVE_LIMIT ||
        fnv(2166136261u, tail + 2, got - 8) != tail[1] || ((char *)tail)[got - 1])
        got = 0;
    for (const char *p = (char *)(tail + 4), *e = (char *)tail + got; got && p < e; p += strlen(p) + 1) ++k;
    if (got && k != tail[3]) got = 0, k = 0;
    if (!got) k = 0;
    char app[64] = "", id[64];
    unsigned missing = 0;
    size_t bytes = 64, rows = 0;
    const char *tp = (const char *)(tail + 4);
    for (unsigned i = 0; i < n + k; ++i) {
        const char *p = i < n ? saved[i] : tp;
        if (i >= n) tp += strlen(tp) + 1;
        if (strchr(p, '\n') || strchr(p, '\r')) { free(tail); return; } /* a line each */
        bytes += strlen(p) + 1;
        if (i > at && (i >= n || !in[i])) ++missing, rows += strlen(p) + 1;
        if (!*app && card_app(p, id, sizeof id) && resumes(id)) snprintf(app, sizeof app, "%s", id);
    }
    stream_end("another restore");
    if (!*app || !missing || at >= n || !(sr.req = malloc(bytes)) || !(sr.rows = malloc(rows))) {
        free(sr.req), sr.req = 0, free(tail);
        return;
    }
    sr.seq = (unsigned)now_ms() | 1;
    size_t len = (size_t)snprintf(sr.req, 64, "%u %u %d %s\n", sr.seq, at, sec, mp.mode == 3 ? "playing" : "paused"), r = 0;
    tp = (const char *)(tail + 4);
    for (unsigned i = 0; i < n + k; ++i) {
        const char *p = i < n ? saved[i] : tp;
        size_t l = strlen(p);
        if (i >= n) tp += l + 1;
        memcpy(sr.req + len, p, l), len += l, sr.req[len++] = '\n';
        if (i > at && (i >= n || !in[i])) memcpy(sr.rows + r, p, l + 1), r += l + 1;
    }
    snprintf(sr.app, sizeof sr.app, "%s", app);
    sr.size = len, sr.rows_len = r, sr.nrows = missing, sr.state = SR_ASK, sr.woke = 0, sr.at = now_ms();
    logf_("resume: asking %s to resume %u songs, %u not on the card", app, n + k, missing);
    free(tail);
}

/* the app's answer taken: the song playing kept at its place, the m3u's songs after its first the queue's rest */
static void stream_take(unsigned seq, const char *m3u) {
    FILE *f = fopen(path(m3u), "r");
    char line[1100], first[1100] = "";
    while (f && !*first && fgets(line, sizeof line, f)) {
        char *l = line;
        if (!strncmp(l, "\xEF\xBB\xBF", 3)) l += 3;
        l[strcspn(l, "\r\n")] = 0;
        if (*l && *l != '#') snprintf(first, sizeof first, "%s", l);
    }
    if (f) fclose(f);
    if (!q.paths || q.at >= q.np || strlen(m3u) >= sizeof mq.file || !same_song(first, q.paths[q.at])) {
        stream_end("its queue starts with another song");
        return;
    }
    char *keep = q.paths[q.at];
    gapless_forget();
    for (int i = 0; i < q.np; ++i)
        if (i != q.at) free(q.paths[i]);
    q.paths[0] = keep, q.np = q.n = 1, q.at = 0;
    mq.on = 1, mq.next = 1, mq.waiting = 0, mq.seq = seq;
    snprintf(mq.app, sizeof mq.app, "%s", sr.app);
    memcpy(mq.file, m3u, strlen(m3u) + 1);
    m3u_read();
    ++q.seq;
    stream_end(0);
}

static void stream_poll(void) {
    if (!sr.state) return;
    unsigned long long t = now_ms();
    if (q.list != sr.list) {
        stream_end("another queue played");
        return;
    }
    if (sr.state == SR_ASK) {
        if (!sr.woke && (sr.woke = 1) && !listening(sr.app) && pkg_start(sr.app)) {
            stream_end("the app cannot start");
            return;
        }
        if (listening(sr.app)) {
            char tmp[300], dst[300];
            snprintf(tmp, sizeof tmp, "/tmp/q2-%s.resume.q2playd", sr.app), snprintf(dst, sizeof dst, "/tmp/q2-%s.resume", sr.app);
            FILE *f = fopen(path(tmp), "w");
            int ok = f && fwrite(sr.req, 1, sr.size, f) == sr.size;
            if (f && fclose(f)) ok = 0;
            if (!ok || rename(path(tmp), path(dst))) {
                unlink(path(tmp));
                stream_end("the request could not be written");
                return;
            }
            free(sr.req), sr.req = 0, sr.state = SR_SENT, sr.at = t;
        } else if (t >= sr.at + SR_START_MS)
            stream_end("the app did not start");
        return;
    }
    char p[300], s[600], m3u[300]; /* mq.file's room */
    unsigned seq;
    int code;
    snprintf(p, sizeof p, "/tmp/q2-%s.state", sr.app);
    read_small(path(p), s, sizeof s);
    for (char *l = s; l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : 0)
        if (sscanf(l, "resumeack=%u %d", &seq, &code) == 2 && seq == sr.seq && code) {
            char why[40];
            snprintf(why, sizeof why, "the app declined (%d)", code);
            stream_end(why);
            return;
        }
    snprintf(p, sizeof p, "/tmp/q2-%s.play", sr.app);
    read_small(path(p), s, sizeof s);
    if (sscanf(s, "%u %299[^\n]", &seq, m3u) == 2 && seq == sr.seq) {
        stream_take(seq, m3u);
        return;
    }
    if (t >= sr.at + SR_WAIT_MS) stream_end("no queue from the app");
}

static void memory_restore(void) {
    memory_mode();
    if (!mp.mode) return;
    size_t room = 60 + (size_t)SAVE_LIMIT * 4 * 3 + 64 * 4 * 2 + (size_t)SAVE_LIMIT * 1036 + 1;
    unsigned char *buf = malloc(room);
    long got = buf ? snap_read(snap_card_rel, snap_flash_rel, buf, room) : -1;
    unsigned h[15] = {0}, hsize = 0;
    int ok = got >= 56;
    if (ok) memcpy(h, buf, 56), hsize = h[1] == 2 ? 60 : 56;
    unsigned n = h[4], pos = h[5], hn = h[11], npend = h[1] == 2 ? 0 : h[12];
    ok = ok && h[0] == SNAP_MAGIC && h[1] >= 2 && h[1] <= 4 && (long)h[2] == got && got >= (long)hsize && n && n <= SAVE_LIMIT &&
         pos < n && hn <= 4 * SAVE_LIMIT && npend <= 4 * SAVE_LIMIT && h[6] <= 0x7fffffff &&
         h[2] >= hsize + (n * 3 + hn + npend) * 4 + n * 14;
    if (ok) {
        unsigned sum = h[3], zero = 0;
        memcpy(buf + 12, &zero, 4);
        ok = fnv(2166136261u, buf, h[2]) == sum;
        memcpy(buf + 12, &sum, 4);
    }
    unsigned char *p = buf + hsize + (n * 3 + hn + npend) * 4, *end = buf + (ok ? h[2] : 0);
    for (unsigned i = 0; ok && i < n * 3; ++i) {
        unsigned v;
        memcpy(&v, buf + hsize + i * 4, 4);
        if (i >= n * 2 ? v > 1 : v >= n) ok = 0;
    }
    int at = -1, kept = 0, streamed = 0, *sid = ok ? malloc(n * sizeof *sid) : 0;
    const char **saved = ok ? malloc(n * sizeof *saved) : 0;
    char app[64], sd[128];
    if (ok && (!sid || !saved)) ok = 0;
    sqlite3 *db = 0, *cat = 0;
    sqlite3_stmt *a = 0, *b = 0;
    if (ok && sqlite3_open_v2(db_path, &db, SQLITE_OPEN_READONLY, 0) == SQLITE_OK)
        sqlite3_prepare_v2(db, "select id from songtable where fileurl = ?", -1, &a, 0);
    if (ok && sqlite3_open_v2(cat_path, &cat, SQLITE_OPEN_READONLY, 0) == SQLITE_OK)
        sqlite3_prepare_v2(cat, "select id from servertable where fileurl = ?", -1, &b, 0);
    for (unsigned i = 0; ok && i < n; ++i) {
        unsigned id3[3];
        if (end - p < 12) { ok = 0; break; }
        memcpy(id3, p, 12), p += 12;
        if (id3[0] < 2 || id3[0] > 1024 || id3[0] > (unsigned)(end - p) || p[id3[0] - 1] || strlen((char *)p) != id3[0] - 1) {
            ok = 0;
            break;
        }
        int id = -1;
        for (sqlite3_stmt *st = a; id < 0 && st; st = st == a ? b : 0) {
            sqlite3_reset(st);
            sqlite3_bind_text(st, 1, (const char *)p, -1, SQLITE_STATIC);
            if (sqlite3_step(st) == SQLITE_ROW) id = sqlite3_column_int(st, 0);
        }
        saved[i] = (const char *)p, sid[i] = id;
        streamed |= stream_sid((const char *)p, app, sizeof app, sd, sizeof sd);
        p += id3[0];
    }
    sqlite3_finalize(a), sqlite3_finalize(b), sqlite3_close(db), sqlite3_close(cat);
    if (ok && p != end) ok = 0;
    /* A stream's queue (a Stream Cache copy in it: an app's answer) comes back as the paths whose files are there, as
     * it played; any other as its library rows */
    unsigned char *in = ok ? calloc(n, 1) : 0;
    char **paths = ok && streamed ? calloc(n, sizeof *paths) : 0;
    int ask_at = -1;
    if (ok && (!in || (streamed && !paths))) ok = 0;
    for (unsigned i = 0; ok && i < n; ++i) {
        int here = streamed ? !access(path(saved[i]), F_OK) && card_path(saved[i]) : sid[i] >= 0;
        if (!here) continue;
        if (i == pos || (i > pos && at < 0)) at = kept, ask_at = (int)i; /* the place's song, else the next kept */
        if (streamed && !(paths[kept] = strdup(saved[i]))) { ok = 0; break; }
        if (!streamed) q.ids[kept] = sid[i], q.order[kept] = kept;
        in[i] = 1, ++kept;
    }
    if (ok && kept && at < 0) {
        at = kept - 1;
        for (int i = (int)n - 1; i >= 0 && ask_at < 0; --i)
            if (in[i]) ask_at = i;
    }
    unsigned c[4];
    char rel[64], frel[64];
    snprintf(rel, sizeof rel, "%s-elapsed", snap_card_rel), snprintf(frel, sizeof frel, "%s-elapsed", snap_flash_rel);
    int sec = ok ? (int)h[6] : 0;
    if (ok && snap_read(rel, frel, (unsigned char *)c, sizeof c) == (long)sizeof c && c[1] == h[3] && c[2] == pos &&
        c[3] <= 0x7fffffff && fnv(2166136261u, c + 1, 3 * sizeof *c) == c[0])
        sec = (int)c[3];
    if (mp.mode == 1) sec = 0;
    if (ok && kept && streamed) stream_ask(saved, in, n, (unsigned)ask_at, sec, h[3]);
    free(buf), free(sid), free(saved), free(in);
    if (!ok || !kept) {
        for (int i = 0; paths && i < kept; ++i) free(paths[i]);
        free(paths);
        if (got >= 0) logf_("the kept queue is not read: %s", ok ? "none of its songs is in the library" : "damaged");
        return;
    }
    if (streamed) q.paths = paths, q.np = kept;
    q.n = kept, q.at = at, q.shuffle = 0, q.errors = 0, q.loaded = 0, ++q.list, ++q.seq;
    if (streamed) path_lookup(q.at), set_cover(-1, *q.row_url ? q.row_url : q.file);
    else song_lookup(q.ids[q.at]), set_cover(q.ids[q.at], *q.row_url ? q.row_url : q.file);
    q.state = PAUSED, q.pos_ms = sec * 1000;
    if (mp.mode == 3) mp.go = sec + 1; /* playing once the player is there */
    if (sr.state) sr.list = q.list;
    mp.sig = queue_sig(), mp.at = q.at, mp.sum = h[3], mp.sec = sec;
    logf_("the kept queue: %d songs, song %d at %d s", kept, q.at + 1, sec);
}

static int gapless_on(void) { /* [PLAYSET] GAPLESS, read again when config.ini changes */
    static long long stamp = -2;
    static int on;
    long long st = file_stamp(path("/mnt/data/config.ini"));
    if (st != stamp) {
        char *text = read_all(path("/mnt/data/config.ini"));
        on = text ? ini_get(text, "PLAYSET", "GAPLESS", 0) == 1 : 0;
        free(text), stamp = st;
    }
    return on;
}

static int dsd(const char *p) {
    const char *dot = strrchr(p, '.');
    return dot && (!strcasecmp(dot, ".dsf") || !strcasecmp(dot, ".dff") || !strcasecmp(dot, ".iso"));
}

/* the play order's index after the song playing, as the end would take it: the same song for Repeat One, the first
 * again for Repeat All unshuffled (a shuffle is drawn again there), -1 for none known yet */
static int gapless_next(void) {
    if (pm.mode == 1) return q.at;
    if (q.at + 1 < q.n) return q.at + 1;
    return !q.paths && !q.shuffle && pm.mode == 3 && q.n ? 0 : -1;
}

/* index at's file into out, q's own fields as they were */
static int peek_file(int at, char *out, size_t room) {
    char title[sizeof q.title], artist[sizeof q.artist], album[sizeof q.album], file[sizeof q.file], row[sizeof q.row_url];
    memcpy(title, q.title, sizeof title), memcpy(artist, q.artist, sizeof artist), memcpy(album, q.album, sizeof album);
    memcpy(file, q.file, sizeof file), memcpy(row, q.row_url, sizeof row);
    int cue_start = q.cue_start, cue_end = q.cue_end;
    int ok = q.paths ? path_lookup(at) : song_lookup(q.ids[q.order[at]]);
    if (ok) snprintf(out, room, "%s", q.file);
    memcpy(q.title, title, sizeof title), memcpy(q.artist, artist, sizeof artist), memcpy(q.album, album, sizeof album);
    memcpy(q.file, file, sizeof file), memcpy(q.row_url, row, sizeof row);
    q.cue_start = cue_start, q.cue_end = cue_end;
    return ok;
}

static void gapless_tick(int sec, int len) {
    char next[sizeof q.file];
    int at;
    if (gl.sent || src.on || !q.loaded || q.state != PLAYING || len < GAPLESS_MIN_S || sec < 0 || len - sec >= GAPLESS_AHEAD_S ||
        !gapless_on() || (at = gapless_next()) < 0 || dsd(q.file) || !peek_file(at, next, sizeof next) || dsd(next) ||
        speed_saved(next) != sp.mode) /* opened at this song's speed: the next opens on its own at its own */
        return;
    send_song("set-gapless", next, 0);
    gl.sent = 1, gl.at = at;
    logf_("next song sent ahead: %s", next);
}

/* the end of a song whose next was sent ahead: that one plays, nothing sent; 1 when it was */
static int gapless_took(void) {
    if (!gl.sent) return 0;
    gl.sent = 0;
    resume_leave();
    q.at = gl.at, q.errors = 0;
    if (q.paths ? path_lookup(q.at) : song_lookup(q.ids[q.order[q.at]]))
        snprintf(sp.file, sizeof sp.file, "%s", q.file), /* at the speed it was sent ahead at, this song's */
        set_cover(q.paths ? -1 : q.ids[q.order[q.at]], q.paths || *q.row_url ? q.row_url : q.file);
    q.state = PLAYING, q.pos_ms = 0, q.len_s = 0;
    ++q.seq;
    return 1;
}

/* ---- the player's shared words: Mono Audio, Swap L/R and Smart Crossfade (docs/playd.md#mono-swap-and-crossfade) ----
 * As today's Vamp's crossfade.c: an int in a file of its own under /tmp, which q2player's chain maps read-only once it
 * appears (player/dsp.c watch) and reads as it plays, so a change is heard at once. Each file is made once (written
 * whole beside and renamed, as shared_int does) and from then on changed in place, never replaced, since the player
 * keeps the mapping it has; one left by a q2playd before is taken as it is. [Q2POD] MONO and SWAPLR, 1 on, are read
 * again when config.ini changes; a file that is not there reads as off, so none is made for a setting that is. */
#define XF_FALLBACK_MS 5000 /* the plain fade a smart one falls back to (docs/internals.md#smart-crossfade) */
#define XF_SMART 0x8000
#define XF_STOPS 16
static volatile int *shared_word(const char *rel) {
    char p[700], tmp[720];
    snprintf(p, sizeof p, "%s", path(rel)), snprintf(tmp, sizeof tmp, "%s.tmp", p);
    int fd = open(p, O_RDWR | O_CLOEXEC), made = 0;
    if (fd < 0) {
        int zero = 0;
        fd = open(tmp, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (fd < 0 || write(fd, &zero, sizeof zero) != sizeof zero) {
            if (fd >= 0) close(fd), unlink(tmp);
            return 0;
        }
        made = 1;
    }
    void *m = mmap(0, sizeof(int), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (m != MAP_FAILED && made && rename(tmp, p)) munmap(m, sizeof(int)), m = MAP_FAILED;
    if (m == MAP_FAILED && made) unlink(tmp);
    return m == MAP_FAILED ? 0 : m;
}

static struct {
    volatile int *mono, *swap, *fade;
    long long stamp;
    int mono_on, swap_on, fade_on, stops, was_stopped, done;
    long long key[8];
} xf = {.stamp = -2};

static void words_settings(void) {
    long long st = file_stamp(path("/mnt/data/config.ini"));
    if (st == xf.stamp) return;
    char *text = read_all(path("/mnt/data/config.ini"));
    xf.mono_on = text ? ini_get(text, "Q2POD", "MONO", 0) == 1 : 0;
    xf.swap_on = text ? ini_get(text, "Q2POD", "SWAPLR", 0) == 1 : 0;
    xf.fade_on = text ? ini_get(text, "Q2POD", "XFADE", 0) == 1 : 0;
    free(text), xf.stamp = st, xf.done = 0;
    if (!xf.mono && xf.mono_on) xf.mono = shared_word("/tmp/q2mono");
    if (xf.mono) *xf.mono = xf.mono_on;
    if (!xf.swap && xf.swap_on) xf.swap = shared_word("/tmp/q2swap");
    if (xf.swap) *xf.swap = xf.swap_on;
}

/* the album key of play order index at (album_key: the library row's, else what path_lookup finds), 0 for none */
static unsigned album_at(int at) {
    char al[600], aa[600], p[1100];
    if (!q.paths) return album_of(q.ids[q.order[at]], al, aa, p) ? album_key(al, aa, p) : 0;
    char title[sizeof q.title], artist[sizeof q.artist], album[sizeof q.album], row[sizeof q.row_url], f0[sizeof q.file];
    memcpy(title, q.title, sizeof title), memcpy(artist, q.artist, sizeof artist), memcpy(album, q.album, sizeof album);
    memcpy(row, q.row_url, sizeof row), memcpy(f0, q.file, sizeof f0);
    path_lookup(at);
    unsigned k = album_key(q.album, "", *q.row_url ? q.row_url : q.file);
    memcpy(q.title, title, sizeof title), memcpy(q.artist, artist, sizeof artist), memcpy(q.album, album, sizeof album);
    memcpy(q.row_url, row, sizeof row), memcpy(q.file, f0, sizeof f0);
    return k;
}

/* /tmp/q2xfade.next: the playing song's path and the next one's, a line each, written whole and renamed */
static void xfade_next_write(const char *cur, const char *next) {
    char tmp[720], dst[700];
    snprintf(dst, sizeof dst, "%s", path("/tmp/q2xfade.next")), snprintf(tmp, sizeof tmp, "%s.tmp", dst);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "%s\n%s\n", cur, next);
    if (fclose(f) || rename(tmp, dst)) unlink(tmp);
}

/* Each time round the loop (crossfade.c xfade_poll): the next change's fade in /tmp/q2xfade, XF_FALLBACK_MS with
 * XF_SMART (the player plans the overlap from both songs and falls back to that plain fade), only with Smart
 * Crossfade and Gapless on and the next song another album's (a shuffle's every next counts as one), never into a
 * DSD file or one not there; the two paths in /tmp/q2xfade.next. Each stop moves the count above XF_STOPS, so no
 * held tail outlives a stop. Worked out again only when what it rests on changes. */
static void words_poll(void) {
    words_settings();
    int stopped = q.state == STOPPED;
    if (stopped && !xf.was_stopped) ++xf.stops;
    xf.was_stopped = stopped;
    int at = q.n && q.loaded && !src.on ? gapless_next() : -1;
    long long key[8] = {xf.fade_on, gapless_on(), q.list, q.at, at, q.np, xf.stops, q.shuffle};
    if (xf.done && !memcmp(key, xf.key, sizeof key)) return;
    memcpy(xf.key, key, sizeof key);
    char cur[sizeof q.file], next[sizeof q.file], there[sizeof root + sizeof q.file];
    int ms = 0;
    if (xf.fade_on && gapless_on() && at >= 0 && at != q.at && peek_file(q.at, cur, sizeof cur) &&
        peek_file(at, next, sizeof next) && !dsd(next) &&
        snprintf(there, sizeof there, "%s%s", root, next) < (int)sizeof there && !access(there, F_OK) &&
        (q.shuffle || album_at(q.at) != album_at(at)))
        ms = XF_FALLBACK_MS | XF_SMART;
    xf.done = 0;
    if (!xf.fade && ms && !(xf.fade = shared_word("/tmp/q2xfade"))) return; /* tried again next time round */
    if (ms) xfade_next_write(cur, next);
    if (xf.fade) *xf.fade = ms | (xf.stops & 0x7fff) << XF_STOPS;
    xf.done = 1;
}

/* ---- the scan (docs/playd.md#scan) ----
 * Car Audio's held Next or Previous, through Car Remote's FIFO (the shim's "scan 1|-1|0", coda_rc_shim.c), and
 * Q2PLAY/1's scan: patch/seek.c's scan as seek_car starts it, with its plans and numbers. "scan 1" holds Next,
 * "scan -1" Previous, from now, as a button held past seek.c's SEEK_HOLD_MS; the same word again within SEEK_CAR_LOST_MS keeps
 * it going (the car's button is still down); "scan 0" is the release, the song playing on from where the scan
 * reached. Each SEEK_CYCLE_MS a cycle (scan_tick, seek.c seek_tick) either lets q2player run the song at a speed
 * ({mcl-scan\HUNDREDTHS}, player/stretch.c) or jumps it on by half the phase's speed in seconds (mcl-seek). */
#define SEEK_CYCLE_MS 500       /* seek.c: one jump and the stretch heard after it */
#define SEEK_CAR_LOST_MS 2000   /* seek.c: no word from the car for this long, the release was lost */
#define SCAN_FILE "/tmp/q2scan" /* player/q2player.h: there while q2player can scan the song playing at speed */
/* seek.c: 1, Previous steps back by stretches played forward; 0, it runs the song backward */
#ifndef SEEK_REWIND_SNIPPETS
#define SEEK_REWIND_SNIPPETS 1
#endif

/* seek.c seek_phase_t and seek_phases, the same rows: from `after` ms into the scan, `times` the song's speed overall;
 * `play` the speed q2player runs at, in hundredths (below 0 backward, 0 its own); `jump` set where each cycle also
 * seeks on by times / 2 seconds. */
typedef struct {
    unsigned short after;
    signed char times;
    short play;
    unsigned char jump;
} seek_phase_t;
#define PHASES 5
static const seek_phase_t seek_phases[][PHASES] = {
    /* SEEK_PLAN_JUMPS: no stretch (q2player cannot stretch the song, or it is paused): 4, 8, 16 then 32 times */
    { { 0, 4, 0, 1 }, { 3000, 8, 0, 1 }, { 6000, 16, 0, 1 }, { 10000, 32, 0, 1 }, { 10000, 32, 0, 1 } },
    /* SEEK_PLAN_FORWARD: heard at 2, 4 and 8 times, then jumps heard at 4 */
    { { 0, 2, 200, 0 }, { 2000, 4, 400, 0 }, { 4000, 8, 800, 0 }, { 6000, 16, 400, 1 }, { 10000, 32, 400, 1 } },
    /* SEEK_PLAN_BACKWARD: the same, backward */
    { { 0, 2, -200, 0 }, { 2000, 4, -400, 0 }, { 4000, 8, -800, 0 }, { 6000, 16, -400, 1 }, { 10000, 32, -400, 1 } },
    /* SEEK_PLAN_SNIPPETS: steps back, each heard forward at twice the speed */
    { { 0, 2, 200, 1 }, { 2000, 4, 200, 1 }, { 4000, 8, 200, 1 }, { 6000, 16, 200, 1 }, { 10000, 32, 200, 1 } },
};
enum { SEEK_PLAN_JUMPS, SEEK_PLAN_FORWARD, SEEK_PLAN_BACKWARD, SEEK_PLAN_SNIPPETS };

/* dir: 1 Next held, -1 Previous, 0 no scan; at the scan's start, seen the car's last word, due the next cycle;
 * scanning once the first cycle ran, on the song at queue place track of queue list; to the track second the scan has
 * reached; edge set at the track's start or end, where it waits for the next song (Next) or the release (Previous);
 * paused as the last cycle found the song; plan a row of seek_phases; sent the mcl-scan last sent (0: none, or the
 * song's own speed); live while the phase is heard at speed without jumps. */
static struct {
    int dir, scanning, track, to, edge, paused, plan, sent, live;
    unsigned list;
    unsigned long long at, seen, due;
} sk;

static const seek_phase_t *seek_phase(int plan, unsigned long long ms) {
    const seek_phase_t *p = seek_phases[plan];
    for (int i = 1; i < PHASES; ++i)
        if (ms >= seek_phases[plan][i].after) p = &seek_phases[plan][i];
    return p;
}

/* seek.c seek_plan: heard at speed when the song plays and q2player can stretch it */
static int seek_plan(int dir, int paused) {
    if (paused || access(path(SCAN_FILE), F_OK)) return SEEK_PLAN_JUMPS;
    return dir > 0 ? SEEK_PLAN_FORWARD : SEEK_REWIND_SNIPPETS ? SEEK_PLAN_SNIPPETS : SEEK_PLAN_BACKWARD;
}

/* q2player run at play hundredths of the song's speed, unless it already is (seek.c seek_send) */
static void seek_send(int play) {
    if (play == sk.sent) return;
    char m[16];
    snprintf(m, sizeof m, "%d", play);
    player_send("mcl-scan", m);
    sk.sent = play;
}

/* seek.c seek_target: a step one way from `to` within a track of `total` seconds; Next stops a second short of the end,
 * where the track runs out as it would anyway, Previous at its start */
static int seek_target(int to, int dir, int step, int total) {
    to += dir * step;
    if (total > 0 && to > total - 1) to = total - 1;
    return to < 0 ? 0 : to;
}

static void scan_seek(int to) { /* the track's second `to`, in its file: past a CUE track's start */
    char s[16];
    snprintf(s, sizeof s, "%d", q.cue_start + to);
    player_send("mcl-seek", s);
}

/* the now file's place held on a paused scan's target: the player's own second, unmoved, is not put back over it */
static int scan_holds(void) { return sk.dir && sk.scanning && sk.paused; }

static int scan_on(void) { return q.loaded && !src.on && (q.state == PLAYING || q.state == PAUSED); }

/* seek.c seek_stop: q2player back at the song's own speed, playing on from what was heard; a paused song's one seek
 * to the target (seek.c np_seek_bar phase 2, seek_position), so it stays paused and Play starts from there */
static void scan_stop(void) {
    seek_send(0);
    if (sk.scanning && !sk.edge && sk.paused) scan_seek(sk.to);
    sk.dir = sk.scanning = sk.edge = sk.live = 0;
}

/* One cycle (seek.c seek_tick): 1 while the scan goes on, 0 once it stopped. Heard at speed, q2player runs on its own
 * and the target follows its second; a backward run at the track's start plays on from there. Otherwise one jump: the
 * player sent to the target, playing on from it until the next; paused, only the now file's place moves and the
 * release sends the seek. At an end the scan waits: Next for the following song, which the queue starts as at any
 * song's end, Previous for the release. A scan that runs on into the next song goes on there from its second. */
static int scan_tick(unsigned long long t) {
    if (!sk.dir || t - sk.seen > SEEK_CAR_LOST_MS || !scan_on()) return scan_stop(), 0;
    int dir = sk.dir, sec = q.pos_ms / 1000, total = q.len_s;
    if (!sk.scanning || q.at != sk.track || q.list != sk.list) { /* the start, or the next song after an end */
        if (sk.scanning && dir < 0) return 1;                   /* Previous waits at the start */
        sk.scanning = 1, sk.edge = 0, sk.track = q.at, sk.list = q.list, sk.to = sec;
        sk.paused = q.state == PAUSED;
        sk.plan = seek_plan(dir, sk.paused);
    }
    if (sk.edge) return 1;
    sk.paused = q.state == PAUSED;
    if (sk.paused) sk.plan = SEEK_PLAN_JUMPS; /* paused mid-scan: nothing more is heard */
    const seek_phase_t *p = seek_phase(sk.plan, t - sk.at);
    seek_send(p->play);
    if (!p->jump) {
        sk.live = 1, sk.to = sec;
        ask_status(); /* the player's second, fresh for the next cycle */
        if (dir < 0 && sk.to == 0) seek_send(0), sk.edge = 1;
        return 1;
    }
    sk.live = 0;
    int to = seek_target(sk.to, dir, p->times / 2, total);
    if (!sk.paused) scan_seek(to);
    sk.to = to;
    if (to * 1000 != q.pos_ms) q.pos_ms = to * 1000, ++q.seq; /* the now file on the target, as seek.c's bar */
    if ((dir > 0 && total > 0 && to >= total - 1) || (dir < 0 && to == 0)) {
        if (dir < 0) seek_send(0); /* playing on from the start at its own speed */
        if (sk.paused) scan_seek(to);
        sk.edge = 1;
    }
    return 1;
}

/* "scan D" (seek.c seek_car): 0 once taken, -1 with nothing to scan. The release, and a word for the other button
 * while one scans, are answered 0 as the shim answers them. */
static int scan_cmd(int dir) {
    unsigned long long t = now_ms();
    if (!dir) {
        if (sk.dir) scan_stop();
        return 0;
    }
    if (sk.dir) {
        if (dir == sk.dir) sk.seen = t;
        return 0;
    }
    if (!scan_on()) return -1;
    sk.dir = dir, sk.at = sk.seen = t;
    if (scan_tick(t)) sk.due = t + SEEK_CYCLE_MS;
    return 0;
}

static void scan_poll(unsigned long long t) {
    if (sk.dir && t >= sk.due && scan_tick(t)) sk.due = t + SEEK_CYCLE_MS;
}

static int command(const char *verb, const int *ids, int n_ids) {
    int a = 0, b = 0, c = 0;
    if (sscanf(verb, "play %d %d %d", &a, &b, &c) == 3) {
        if (!ids) n_ids = read_list(pending_ids), ids = pending_ids;
        if (c != n_ids) logf_("play names %d songs, the list holds %d", c, n_ids);
        if (n_ids > 0 && a >= 0 && a < n_ids && unavailable(ids, a)) return -1;
        if (n_ids > 0 && a >= 0 && a < n_ids && out_gate("play")) return NO_OUTPUT; /* nothing loaded: as it was */
        if (n_ids > 0 && a >= 0 && a < n_ids && src.on) source_drop();
        if (n_ids > 0 && a >= 0 && a < n_ids) pq_reset(); /* the new queue's ids are the library's alone */
        return play_ids(ids, n_ids, a, b);
    }
    if (!strcmp(verb, "toggle")) return command(q.state == PLAYING ? "pause" : "resume", 0, 0);
    if (!strcmp(verb, "pause")) {
        if (q.state != PLAYING) return 0;
        player_send("mcl-pause", "null");
        q.state = PAUSED, ++q.seq;
        return 0;
    }
    if (!strcmp(verb, "resume")) {
        if (q.state != PLAYING && (q.state == PAUSED || q.n) && out_gate("resume")) return NO_OUTPUT; /* a pause always passes */
        if (q.state == PAUSED && !q.loaded) return start_from(q.at, q.pos_ms / 1000); /* a queue given back */
        if (q.state == PAUSED) {
            dac_ready();
            player_send("mcl-play", "null");
            q.state = PLAYING, ++q.seq;
            return 0;
        }
        return q.state == STOPPED && q.n ? start_at(q.at) : 0;
    }
    if (src.on && (!strcmp(verb, "next") || !strcmp(verb, "previous"))) return -1; /* a source is one URL */
    if ((!strcmp(verb, "next") || !strcmp(verb, "previous")) && out_gate(verb)) return NO_OUTPUT; /* stock's skip keys */
    if (!strcmp(verb, "next")) {
        if (q.at + 1 < q.n) return pn -= pn > 0, start_at(q.at + 1);
        if (mq.on && mq.waiting && !src.on) return 0; /* already waiting for it: nothing changes, as the firmware's */
        if (!q.paths || !mq.on || !*mq.want || src.on) return -1;
        stop(); /* the next not there yet: Now Playing on it, played as it lands (the firmware's addon_next_waits) */
        mq.waiting = 1, q.at = q.n - 1, q.state = PLAYING;
        logf_("next: waiting for %s", mq.want);
        path_lookup_want();
        return 0;
    }
    if (!strcmp(verb, "previous")) {
        if (q.loaded && q.pos_ms > 3000) {
            char s[16];
            snprintf(s, sizeof s, "%d", q.cue_start); /* a CUE track's own start */
            player_send("mcl-seek", s);
            q.pos_ms = 0, ++q.seq;
            return 0;
        }
        return q.at > 0 ? (pn = 0, start_at(q.at - 1)) : -1;
    }
    if (sscanf(verb, "seek %d", &a) == 1 && a >= 0) {
        char s[16];
        if (!q.loaded) return -1;
        snprintf(s, sizeof s, "%d", q.cue_start + a); /* a CUE track's place, in its file */
        player_send("mcl-seek", s);
        q.pos_ms = a * 1000, ++q.seq;
        return 0;
    }
    if (sscanf(verb, "scan %d", &a) == 1 && a >= -1 && a <= 1) return scan_cmd(a);
    if (!strcmp(verb, "ab off")) return ab_clear(), 0;
    if (!strncmp(verb, "ab a", 4) || !strncmp(verb, "ab b", 4)) { /* [ S]: the point, else the second playing */
        int n = 0, s = q.pos_ms / 1000;
        if (verb[4] && (sscanf(verb + 4, " %d%n", &s, &n) != 1 || verb[4 + n] || s < 0)) return -1;
        if (!q.loaded || src.on || (q.len_s > 0 && s >= q.len_s)) return -1;
        if (verb[3] == 'a') {
            ab.a = s, ab.b = -1, ++q.seq;
            return 0;
        }
        if (ab.a < 0 || s <= ab.a) return -1;
        gapless_forget(); /* a song sent ahead would never be reached */
        ab.b = s, ++q.seq;
        if (q.pos_ms / 1000 < ab.a) { /* playing before A: to A at once, as stock's open_repeatmode (demo 0x51d4e0) */
            char at[16];
            snprintf(at, sizeof at, "%d", q.cue_start + ab.a);
            player_send("mcl-seek", at);
            q.pos_ms = ab.a * 1000;
        }
        return 0;
    }
    if (sscanf(verb, "volume %d", &a) == 1 && a >= 0 && a <= 100) {
        if (a > volume_top()) a = volume_top(); /* Max Volume's cap, and a Bluetooth device's Volume Limit */
        if (a != q.volume) q.volume = a, ++q.seq, volume_dirty_at = now_ms() | 1, lim.pulled = 0; /* the owner's level now */
        if (!air_vol.on) volume_apply(); /* a speaker's level is the AirPlay app's to send; the Q2 is silent */
        return 0;
    }
    if (!strcmp(verb, "stop")) {
        stop();
        if (src.on) source_end("stop");
        return 0;
    }
    if (!strcmp(verb, "output dac")) return output_set(0, 0, ""), 0;
    if (!strncmp(verb, "output bluetooth", 16)) { /* [ soft][ dev=MAC] */
        const char *r = verb + 16, *d = "";
        int s = !strncmp(r, " soft", 5) && (r[5] == 0 || r[5] == ' ');
        if (s) r += 5;
        if (!strncmp(r, " dev=", 5) && strlen(r + 5) == 17) d = r + 5;
        else if (*r) return -1;
        return output_set(1, s, d), 0;
    }
    return -1;
}

/* The FIFO: "<seq> <verb>\n" lines (patch/coda_rc_cmdq.h). Each is answered in /tmp/coda-rc.ack as demo's shim answers
 * it (coda_rc_shim.c cr_ack): a "<seq> <code>" line for it and the three before it, newest first, the file replaced
 * whole, so the coda-rc daemon and q2-iap, which wait for their seq there (coda_rc.c ack_poll), each find theirs though
 * they read it once for several. The code is 0 done, 1 not done, 3 a jump to a line that no longer holds its song. */
#define ACKS 4 /* coda_rc_shim.c CR_ACKS */
static const char *ack_rel = "/tmp/coda-rc.ack";
static unsigned long acks[ACKS][2];
static void ack(unsigned long seq, int code) {
    char b[ACKS * 24], tmp[340];
    int n = 0;
    memmove(acks[1], acks[0], sizeof acks - sizeof acks[0]);
    acks[0][0] = seq, acks[0][1] = (unsigned long)code;
    for (int i = 0; i < ACKS && (i == 0 || acks[i][0]); ++i) n += snprintf(b + n, sizeof b - (size_t)n, "%lu %lu\n", acks[i][0], acks[i][1]);
    snprintf(tmp, sizeof tmp, "%s.q2playd", path(ack_rel));
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fwrite(b, 1, (size_t)n, f);
    if (fclose(f) == 0) rename(tmp, path(ack_rel));
}

/* Car Remote's "jump INDEX ID" (coda_rc.c queue_item), the FIFO's alone: line INDEX of the queue file played if it
 * still holds song ID, as a View Queue row plays it (coda_rc_shim.c cr_jump): the one playing plays on, paused or
 * not; else 3, the phone's queue stale. */
static int jump(int line, int id) {
    int at = ql.start + line;
    if (src.on || line < 0 || line >= ql.listed || at >= q.n || (q.paths ? 0 : shown_id(q.ids[q.order[at]])) != id) return 3;
    if (at == q.at && q.loaded) return q.state == PAUSED ? command("resume", 0, 0) : 0;
    if (out_gate("jump")) return 1; /* coda_rc_shim.c cr_jump's refusal */
    q.errors = 0, pn = 0;
    return start_at(at) ? 1 : 0;
}

/* q2ui's Play Next and Play Last (ui/player.c player_enqueue, the shim's "queue next|last N": library_pages.c
 * queue_apply; Q2PLAY/1's queue): n ids put after the song playing in the play order (next) or after the last
 * (last), the song playing left alone; with nothing queued, loaded as the queue and not started. A source's URL and a
 * server list's answer, which keep their own queue, refuse it, as stock's streams do. */
static int enqueue_ids(int next, const int *ids, int n) {
    if (src.on || q.paths || n <= 0) return -1;
    gapless_forget();
    if (n > QUEUE_MAX - q.n) n = QUEUE_MAX - q.n;
    if (n <= 0) return -1;
    memcpy(q.ids + q.n, ids, (size_t)n * sizeof *q.ids);
    if (!q.n) { /* nothing queued: loaded, stopped at its first song */
        for (int i = 0; i < n; ++i) q.order[i] = i;
        q.n = n, q.at = 0, q.shuffle = 0, q.errors = 0, ++q.list, ++q.seq, *qsrc.kind = *qsrc.name = 0;
        return 0;
    }
    /* Play Last after Playing Next's songs, as today's (playback.c: the list's end); with the list full, the queue's */
    if (pn > q.n - q.at - 1) pn = q.n - q.at - 1 > 0 ? q.n - q.at - 1 : 0;
    int listed = next || pn < PEND_LIMIT, at = next ? q.at + 1 : listed ? q.at + 1 + pn : q.n;
    memmove(q.order + at + n, q.order + at, (size_t)(q.n - at) * sizeof *q.order);
    for (int i = 0; i < n; ++i) q.order[at + i] = q.n + i;
    if (listed) pn = pn + n > PEND_LIMIT ? PEND_LIMIT : pn + n; /* past it, Play Next's last fall out of the list */
    q.n += n, ++q.seq;
    return 0;
}

/* Delete Song's queue half (docs/playd.md#delete-song), as stock's delete_playqueue_file (demo 0x5010d8) does it once the
 * song is out of the library: the place playing, which must be song id's, taken out of the queue (toolsClearDeqItem at
 * mclGetPlayPos; the song's other places stay), then the song now at that place started, playing whether or not the
 * deleted one was paused (player_start_queue), or with the last place deleted the new last; with no song left, stopped.
 * A source's URL and an app's answer, whose songs are paths, refuse it, as they refuse Play Next. */
/* Under Shuffle, as today's Vamp follows stock's delete (patch/playback.c follow_queue): the song started is the one
 * stock's position names, the queue's row after the deleted one (row, its place in q.ids), or the new last row with
 * none after it, and it joins the shuffle's history, so Previous goes back to the song before the deleted one. Its
 * entry moves to the cursor, the order otherwise kept: the songs played before, it, then the rest still to come; with
 * the last row deleted the rest go behind the songs played, so Next ends the queue there, as today's does. */
static void shuffle_drop(int row) {
    static int t[QUEUE_MAX];
    int last = row >= q.n, m = 0, at = q.at;
    if (last) row = q.n - 1, pn = 0; /* the songs to come behind those played: no Playing Next */
    for (int i = at; !last && i < at + pn && i < q.n; ++i)
        if (q.order[i] == row) --pn; /* played from Playing Next, it leaves it */
    if (last)
        for (int i = at; i < q.n; ++i) t[m] = q.order[i], m += t[m] != row;
    for (int i = 0; i < at && i < q.n; ++i) t[m] = q.order[i], m += t[m] != row;
    q.at = m, t[m++] = row;
    if (!last)
        for (int i = at; i < q.n; ++i) t[m] = q.order[i], m += t[m] != row;
    memcpy(q.order, t, (size_t)q.n * sizeof *t);
}

static int queue_drop(int id) {
    if (src.on || q.paths || id <= 0 || !q.n || q.ids[q.order[q.at]] != id) return -1;
    gapless_forget();
    int gone = q.order[q.at];
    /* the order names the places kept, renumbered past the gap */
    memmove(q.order + q.at, q.order + q.at + 1, (size_t)(q.n - q.at - 1) * sizeof *q.order);
    memmove(q.ids + gone, q.ids + gone + 1, (size_t)(q.n - gone - 1) * sizeof *q.ids);
    --q.n, ++q.seq, ++q.list;
    for (int i = 0; i < q.n; ++i) q.order[i] -= q.order[i] > gone;
    if (!q.n) {
        stop();
        q.at = 0, q.title[0] = q.artist[0] = q.album[0] = 0, set_cover(-1, "");
        return 0;
    }
    if (q.shuffle) shuffle_drop(gone);
    else if (q.at >= q.n) q.at = q.n - 1, pn = 0;
    else pn -= pn > 0; /* the one after it, Playing Next's first if any, plays: it leaves the list */
    if (start_at((q.errors = 0, q.at))) return stop(), 0;
    return out_hold(), 0; /* started and paused with nothing to play to (stock's g_block_withoutphone_flag) */
}

/* ---- Up Next (docs/playd.md#up-next): what patch/upnext.c lists and does to the queue ---- */
static int upnext_ok(void) { return !src.on && !q.paths; } /* a source's URL and an app's answer keep their own */
static int pn_now(void) { /* Playing Next's places, no more than there are after the cursor */
    if (pn > q.n - q.at - 1) pn = q.n - q.at - 1 > 0 ? q.n - q.at - 1 : 0;
    return pn;
}

/* the entry at play-order place pos out of the queue, its id with it, as playback.c playback_queue_remove: the cursor
 * and Playing Next follow */
static void order_remove(int pos) {
    int gone = q.order[pos];
    memmove(q.order + pos, q.order + pos + 1, (size_t)(q.n - pos - 1) * sizeof *q.order);
    memmove(q.ids + gone, q.ids + gone + 1, (size_t)(q.n - gone - 1) * sizeof *q.ids);
    --q.n;
    for (int i = 0; i < q.n; ++i) q.order[i] -= q.order[i] > gone;
    if (pos < q.at) --q.at;
    else if (pos <= q.at + pn) --pn;
}

/* queue move FROM TO: Playing Next's place FROM to TO, 0 its first (playback_next_move: Up Next's bump, to 0, and its
 * lift); the queue's songs and the rest of the order stay */
static int upnext_move(int from, int to) {
    if (!upnext_ok() || from < 0 || to < 0 || from >= pn_now() || to >= pn) return -1;
    if (from == to) return 0;
    gapless_forget(); /* the next song may change */
    int a = q.at + 1 + from, b = q.at + 1 + to, x = q.order[a];
    if (a > b) memmove(q.order + b + 1, q.order + b, (size_t)(a - b) * sizeof *q.order);
    else memmove(q.order + a, q.order + a + 1, (size_t)(b - a) * sizeof *q.order);
    q.order[b] = x, ++q.seq;
    return 0;
}

/* queue remove POS: the song at play-order place POS leaves the queue, never the one playing (Remove from Queue,
 * playback_queue_remove) */
static int upnext_remove(int pos) {
    if (!upnext_ok() || pos < 0 || pos >= q.n || pos == q.at) return -1;
    gapless_forget();
    pn_now(), order_remove(pos), ++q.seq;
    return 0;
}

/* queue clear: Playing Next's songs leave the queue (Clear, playback_next_clear), the one playing plays on */
static int upnext_clear(void) {
    if (!upnext_ok()) return -1;
    gapless_forget();
    for (int k = pn_now(); k > 0; k = pn) order_remove(q.at + k);
    ++q.seq;
    return 0;
}

/* queue play POS: the song at play-order place POS plays (a row pressed, upnext.c un_click and un_past_click); the one
 * playing plays on, a paused one resumed (playback_np). Under Shuffle, and from Playing Next, its entry moves to the
 * cursor's next place and plays, so the songs it jumped stay up next and the shuffle carries on after it
 * (ringnav_start_queue through Play Next's path; a pick in Playing Next takes only its own entry off the list); in
 * order the cursor moves to it, the songs after it following and Playing Next ended. */
static int upnext_play(int pos) {
    if (!upnext_ok() || pos < 0 || pos >= q.n) return -1;
    if (pos == q.at && q.loaded) return q.state == PAUSED ? command("resume", 0, 0) : 0;
    if (out_gate("queue play")) return NO_OUTPUT;
    q.errors = 0;
    int in_list = pos > q.at && pos <= q.at + pn_now();
    if (pos != q.at && (q.shuffle || in_list)) {
        int x = q.order[pos];
        memmove(q.order + pos, q.order + pos + 1, (size_t)(q.n - pos - 1) * sizeof *q.order);
        if (pos < q.at) --q.at;
        memmove(q.order + q.at + 2, q.order + q.at + 1, (size_t)(q.n - q.at - 2) * sizeof *q.order);
        q.order[q.at + 1] = x, pn -= in_list;
        return start_at(q.at + 1) ? -1 : 0;
    }
    if (pos != q.at) pn = 0;
    return start_at(pos) ? -1 : 0;
}

/* the FIFO's: the list file's first n ids */
static int enqueue(int next, int n) {
    if (src.on || q.paths || n <= 0) return -1;
    gapless_forget();
    int got = read_list(pending_ids);
    return enqueue_ids(next, pending_ids, got < n ? got : n);
}

static char cq[2048];
static size_t cq_n;
static int find_cmd(int stop);
static void cmdq_read(void) {
    ssize_t got = read(cmdq_fd, cq + cq_n, sizeof cq - 1 - cq_n);
    if (got <= 0) return;
    cq_n += (size_t)got;
    char *p = cq, *nl;
    while ((nl = memchr(p, '\n', cq_n - (size_t)(p - cq)))) {
        *nl = 0;
        char *verb = strchr(p, ' ');
        char where[8];
        int a, b, r = !verb                                                     ? -1
                      : sscanf(verb + 1, "jump %d %d", &a, &b) == 2               ? jump(a, b)
                      : sscanf(verb + 1, "mode %d %d", &a, &b) == 2               ? set_mode(a, b)
                      : sscanf(verb + 1, "rate %d %d", &a, &b) == 2               ? rate_cmd(a, b)
                      : sscanf(verb + 1, "like %d", &a) == 1                      ? like_cmd(a)
                      : sscanf(verb + 1, "album %d %d", &a, &b) == 2              ? album_cmd(a, b)
                      : !strcmp(verb + 1, "find") || !strcmp(verb + 1, "find stop") ? find_cmd(verb[5] == ' ')
                      : sscanf(verb + 1, "queue %7s %d", where, &a) == 2 && (!strcmp(where, "next") || !strcmp(where, "last"))
                          ? enqueue(where[0] == 'n', a)
                          : command(verb + 1, 0, 0);
        if (verb && r) logf_("refused: %s", verb + 1);
        if (verb) ack(strtoul(p, 0, 10), r == 3 || r == 2 ? r : r ? 1 : 0);
        p = nl + 1;
    }
    cq_n -= (size_t)(p - cq);
    memmove(cq, p, cq_n);
    if (cq_n >= sizeof cq - 1) cq_n = 0;
}

/* ---- what plays, written for q2ui and told to Q2PLAY/1's watchers ---- */

/* A free-text field (a title, an artist, an album: from tags, so anything) for one line: Q2PLAY/1's percent-encoding
 * (docs/platform/README.md#the-common-shape), every byte below 0x21, '%', '"', '=' and 0x7f as %XX, so a value holds no space, no line
 * end and no '=' and a client splits on spaces safely; or, for the now file, whose format is demo's shim's (one
 * key=value a line, read by ui/now.c), only line ends and other control bytes made spaces. */
static void field(char *out, size_t room, const char *in, int encode) {
    static const char hex[] = "0123456789ABCDEF";
    size_t j = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && j + 4 < room; ++p) {
        if (encode && (*p < 0x21 || *p == '%' || *p == '"' || *p == '=' || *p == 0x7f))
            out[j++] = '%', out[j++] = hex[*p >> 4], out[j++] = hex[*p & 15];
        else out[j++] = !encode && *p < 0x20 ? ' ' : (char)*p;
    }
    out[j] = 0;
}

static const char *air_speaker_name(void);
/* What plays: Q2PLAY/1's now fields (encode 1: free text percent-encoded, pos in seconds), or the now file's (pos in
 * ms, as demo's shim writes it). */
static void now_text(char *out, size_t room, const char *sep, int encode) {
    char t[800], a[800], b[800];
    int id = playing_id();
    field(t, sizeof t, q.title, encode), field(a, sizeof a, q.artist, encode), field(b, sizeof b, q.album, encode);
    int k = snprintf(out, room, "title=%s%sartist=%s%salbum=%s%sstate=%d%spos=%d%slen=%d%svolume=%d%sid=%d", t, sep, a, sep, b,
                     sep, q.state, sep, encode ? q.pos_ms / 1000 : q.pos_ms, sep, q.len_s, sep, q.volume, sep, id);
    /* Q2PLAY/1's: the play mode as the now file has it after these (now_write), then Now Playing's Retry and Skip
     * (patch/np_stream.c): wait, the queue waits for an app's song (docs/playd.md#the-answer-as-it-grows); down, that
     * app's state says server=down; then A-B Repeat's two points (docs/playd.md#a-b-repeat); then the loading row's
     * bytes, have of total, and why the app's server fails (docs/playd.md#a-song-played-while-it-arrives); then the AirPlay
     * speaker playing, by name (docs/playd.md#airplay) */
    if (encode && k > 0 && (size_t)k < room) {
        int wait = mq.on && mq.waiting && !src.on;
        /* source: what holds the player instead of the queue (docs/playd.md#sources-and-audio-focus): url, pcm (the PCM FIFO,
         * q2tuner's radio), song (a library song's clip), empty while the Library's own queue plays; a held key scans
         * only then (seek.c seek_allowed) */
        const char *kind = !src.on ? "" : src.song ? "song" : !strcmp(q.file, path(pcm_rel)) ? "pcm" : "url";
        long long have = 0, total = 0;
        char wp[1100] = "", why[24] = "";
        if (wait) stream_bytes(mq.want, &have, &total);
        else if (mq.on && q.loaded && !src.on) { /* q2player waiting at the bytes the song playing has (player/grow.c wait_mark) */
            read_small(path("/tmp/q2player.wait"), wp, sizeof wp);
            wp[strcspn(wp, "\n")] = 0;
            if (*wp && !strcmp(wp, q.file)) stream_bytes(q.file, &have, &total);
        }
        if (mq.on && *mq.app) app_reason(mq.app, why, sizeof why);
        char spk[200];
        field(spk, sizeof spk, air_speaker_name(), 1);
        snprintf(out + k, room - (size_t)k, " shuffle=%d repeat=%d wait=%d down=%d ab_a=%d ab_b=%d source=%s have=%lld total=%lld reason=%s"
                 " speaker=%s", q.shuffle != 0 || pm_shuffle(), pm_repeat(), wait, mq.on && *mq.app && server_down(mq.app), ab.a, ab.b, kind,
                 have, total, why, spk);
    }
}

/* Retry (patch/np_stream.c np_stream_retry): the app whose song the queue waits for tries it again now, told by
 * /tmp/q2-<id>.retry, written beside and renamed. -1 when nothing is waited for or it could not be written. */
static int stream_retry(void) {
    char rel[96], tmp[104];
    if (!mq.on || !mq.waiting || src.on || !*mq.app) return -1;
    snprintf(rel, sizeof rel, "/tmp/q2-%s.retry", mq.app);
    snprintf(tmp, sizeof tmp, "%s.tmp", rel);
    FILE *f = fopen(path(tmp), "wb");
    int ok = f && fputs("1\n", f) >= 0;
    if (!f || fclose(f) || !ok || rename(path(tmp), path(rel))) return unlink(path(tmp)), -1;
    return 0;
}

/* Car Remote's view of the queue (coda_rc_shim.c cr_queue, read by coda_rc_lib.c's GetQueue): /tmp/coda-rc.queue,
 * "gen place lines" and then a line a song in the order it plays (a shuffle's too), its library id, or for a
 * played-as-paths song 0 and its path, title and artist after tabs (the names blank: q2playd knows a path's names
 * only while it plays); a queue past QUEUE_LISTED songs as the QUEUE_LISTED around the one playing. Rewritten, gen
 * moved, only when that changes; the now file's qpos, qlen and qgen are its place, lines and gen. */
#define QUEUE_LISTED 5000 /* coda_rc_shim.c CR_QUEUE_MAX */
static const char *queue_rel = "/tmp/coda-rc.queue";

static void queue_write(void) {
    int n = q.n, start = 0, listed = n < QUEUE_LISTED ? n : QUEUE_LISTED;
    if (n > QUEUE_LISTED) {
        start = q.at - QUEUE_LISTED / 2;
        if (start > n - QUEUE_LISTED) start = n - QUEUE_LISTED;
        if (start < 0) start = 0;
    }
    unsigned h = fnv(fnv(fnv(2166136261u, &q.list, sizeof q.list), &start, sizeof start), &q.at, sizeof q.at);
    size_t cap = 40;
    for (int i = 0; i < listed; ++i) {
        int id = q.paths ? 0 : q.ids[q.order[start + i]];
        const char *p = q.paths ? q.paths[start + i] : pq_path(id);
        h = fnv(h, &id, sizeof id);
        if (p) h = fnv(h, p, strlen(p)), cap += strlen(p) + 4;
        cap += 12;
    }
    ql.start = start, ql.listed = listed;
    if (ql.gen && h == ql.hash) return;
    char *b = malloc(cap), tmp[340];
    if (!b) return;
    size_t len = (size_t)snprintf(b, cap, "%u %d %d\n", ql.gen + 1, q.at - start, listed);
    for (int i = 0; i < listed; ++i) {
        const char *p = q.paths ? q.paths[start + i] : pq_path(q.ids[q.order[start + i]]);
        if (!p) {
            len += (size_t)snprintf(b + len, cap - len, "%d\n", q.ids[q.order[start + i]]);
            continue;
        }
        b[len++] = '0', b[len++] = '\t';
        for (const char *c = p; *c; ++c) b[len++] = *c == '\t' || *c == '\n' || *c == '\r' ? ' ' : *c;
        b[len++] = '\t', b[len++] = '\t', b[len++] = '\n';
    }
    snprintf(tmp, sizeof tmp, "%s.q2playd", path(queue_rel));
    FILE *f = fopen(tmp, "w");
    if (f) {
        fwrite(b, 1, len, f);
        if (fclose(f) == 0 && rename(tmp, path(queue_rel)) == 0) ++ql.gen, ql.hash = h;
    }
    free(b);
}

/* The now file: seq= first, a count that moves with each change (coda-rc reads the rest only when it moved:
 * coda_rc.c np_read), what plays, then Car Remote's fields as demo's shim writes them (coda_rc_shim.c cr_now): the
 * modes (the play mode's: pm_shuffle, pm_repeat), hearts (the song's stars, 0 for none) and liked (its like, the pin's
 * shim's), each -1 for a source's URL, which cannot be rated, the queue file's place, lines and gen, qlist (the queue
 * itself), and the playing file's path. */
/* ---- Find My Vamp (docs/playd.md#find-my-vamp) ----
 * Car Remote's Find reaches the FIFO as the shim's "find" and "find stop" (coda_rc_shim.c); the jingle is q2sysd's
 * (Q2SYS/1 find, docs/sysd.md#find-my-vamp): answered 0 once it plays, 2 (UNAVAILABLE) when q2sysd refuses it or is
 * not there. While it plays q2sysd keeps /run/vamp/finding, and the now file says find=1. */
static int finding;
static int sys_ask(const char *cmd, char *out, size_t room) { /* one Q2SYS/1 command's answer line, 0; -1 with none */
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    snprintf(a.sun_path, sizeof a.sun_path, "%s", path("/run/vamp/sys.sock"));
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct timeval tv = {1, 0};
    char b[256], req[64];
    size_t n = 0;
    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv), setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    int len = snprintf(req, sizeof req, "Q2SYS/1\n%s\n", cmd);
    if (connect(fd, (struct sockaddr *)&a, sizeof a) || send(fd, req, (size_t)len, MSG_NOSIGNAL) != len) return close(fd), -1;
    for (char *nl; n < sizeof b - 1;) {
        ssize_t k = recv(fd, b + n, sizeof b - 1 - n, 0);
        if (k <= 0) break;
        n += (size_t)k, b[n] = 0;
        if ((nl = strchr(b, '\n')) && strchr(nl + 1, '\n')) break;
    }
    close(fd);
    b[n] = 0;
    char *nl = strchr(b, '\n');
    if (strncmp(b, "Q2SYS/1 ok\n", 11) || !nl || !strchr(nl + 1, '\n')) return -1;
    *strchr(nl + 1, '\n') = 0;
    snprintf(out, room, "%s", nl + 1);
    return 0;
}
static int find_cmd(int stop) {
    char r[64];
    if (sys_ask(stop ? "find stop" : "find", r, sizeof r) || strcmp(r, "ok")) return logf_("find: q2sysd did not play it"), 2;
    return 0;
}
static void find_poll(void) { /* q2sysd's mark, for the now file */
    int on = !access(path("/run/vamp/finding"), F_OK);
    if (on != finding) finding = on, ++q.seq;
}

static void now_write(void) {
    static unsigned writes;
    char text[2600], tmp[340];
    queue_write();
    now_text(text, sizeof text, "\n", 0);
    snprintf(tmp, sizeof tmp, "%s.q2playd", path(now_path_rel));
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "seq=%u\n%s\nshuffle=%d\nrepeat=%d\nhearts=%d\nliked=%d\nqpos=%d\nqlen=%d\nqgen=%u\nqlist=%u\npath=", ++writes,
            text, q.shuffle != 0 || pm_shuffle(), pm_repeat(), hearts_now(), liked_now(), q.at - ql.start, ql.listed, ql.gen,
            q.list);
    for (const char *c = q.file; *c; ++c) fputc(*c == '\n' || *c == '\r' ? ' ' : *c, f);
    fputc('\n', f);
    if (finding) fputs("find=1\n", f); /* the shim's, while Find My Vamp's jingle plays (coda-rc's NowPlaying.finding) */
    if (fclose(f) == 0) rename(tmp, path(now_path_rel)); /* whole or not at all */
}

/* want_ids: the ids still to come after a play (queue 0) or a queue next (1) or last (2) */
/* ---- an app's queue and its local rows (docs/playd.md#an-apps-queue) ----
 * Today's Vamp's Play Next and Play Last from an app's own page (addon.c queue_poll) and its local rows (addon.c's
 * "local" kind, library_lists.c songs_open). What an app names is held to the card's music: card_path's rule, no
 * segment led by a dot but the app's own folder first (.<id>, an id the firmware does not keep), and the same for the
 * file it resolves to, so a symlink leads nowhere else; and a regular file of a kind the player plays. */

/* The firmware's own card folders, never a card app's (patch/netupdate.c reserved[], the one list) */
static const char *const reserved_ids[] = {"coverflow", "downpic", "q2", "q2muse", "q2pod", "sldp", "tidal", "vamp", 0};
static int reserved_id(const char *id) {
    for (int i = 0; reserved_ids[i]; ++i)
        if (!strcmp(reserved_ids[i], id)) return 1;
    return 0;
}

/* whether id may be a card app's: 1 to 15 of a-z0-9- (addon.c card_id), not one the firmware keeps */
static int app_id_ok(const char *id) {
    size_t k = strlen(id);
    return k && k <= 15 && strspn(id, "abcdefghijklmnopqrstuvwxyz0123456789-") == k && !reserved_id(id);
}

/* rel, a card path after its "/mnt/mmc/": no empty segment, none led by a dot but a first ".<app>" (app "" for none) */
static int music_rel(const char *rel, const char *app) {
    for (const char *s = rel;;) {
        size_t k = strcspn(s, "/");
        if (!k) return 0;
        if (*s == '.' && (s != rel || !app_id_ok(app) || k != strlen(app) + 1 || strncmp(s + 1, app, k - 1))) return 0;
        if (!s[k]) return 1;
        s += k + 1;
    }
}

/* What the player plays, by extension (q2libd's audio(): player/README's formats) */
static int audio(const char *name) {
    static const char *ext[] = {"flac", "mp3", "wav", "aif", "aiff", "m4a", "mp4", "alac", "ogg", "oga", "opus", "ape", "wv",
                                "wma", "aac", "ac3", "dts", "dsf", "dff", "tak", 0};
    const char *dot = strrchr(name, '.');
    if (!dot || strchr(dot, '/')) return 0;
    for (int i = 0; ext[i]; ++i)
        if (!strcasecmp(dot + 1, ext[i])) return 1;
    return 0;
}

/* whether p, there on the card, resolves to a regular file app ("" none) may name: a symlink leads nowhere else */
static int resolved_ok(const char *p, const char *app) {
    char real[PATH_MAX], card[PATH_MAX];
    struct stat st;
    if (!realpath(path(p), real) || !realpath(path("/mnt/mmc"), card)) return 0;
    size_t k = strlen(card);
    return !strncmp(real, card, k) && real[k] == '/' && music_rel(real + k + 1, app) && !stat(real, &st) && S_ISREG(st.st_mode);
}

/* whether app ("" none) may name p, a song on the card: the rule above, for p and for the file it resolves to; a path
 * as long as an answer's may be (mq.want's room) */
static int app_song(const char *p, const char *app) {
    return strlen(p) < sizeof mq.want && card_path(p) && music_rel(p + 9, app) && audio(p) && resolved_ok(p, app);
}

static int hex_digit(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
/* A card path as Q2PLAY/1's play paths and play folder send it, one word: w's n bytes percent-decoded into a new string,
 * as Q2LIB/1's folder PATH and m3u PATH are (q2libd.c ldec: %XX, either case of hex), before app_song's rule is put to
 * the decoded bytes. 0 for a word that is empty or holds a space or control byte as it came, a % not followed by two
 * hex digits (ldec would keep it as it is: a path is no place to guess), or a byte decoded to a control one (%00 and
 * %0A among them). An encoded slash is a slash, so %2F and %2E%2E are held to the rule as the bytes they stand for. */
static char *path_word(const char *w, size_t n) {
    char *out = malloc(n + 1), *o = out;
    for (size_t i = 0; out && i < n; ++i) {
        unsigned char c = (unsigned char)w[i];
        if (c <= 0x20 || c == 0x7f) return free(out), (char *)0; /* as sent: no space or control byte ends or hides in a word */
        if (c == '%') {
            int hi = i + 2 < n ? hex_digit(w[i + 1]) : -1, lo = hi >= 0 ? hex_digit(w[i + 2]) : -1;
            if (lo < 0) return free(out), (char *)0;
            c = (unsigned char)(hi << 4 | lo), i += 2;
            if (c < 0x20 || c == 0x7f) return free(out), (char *)0; /* decoded: a space is a name's, a control byte no one's */
        }
        *o++ = (char)c;
    }
    if (!out || o == out) return free(out), (char *)0;
    return *o = 0, out;
}

/* The app a Q2PLAY/1 caller plays for (a play's app=ID, want; "" none) into out: root (q2ui, for the app whose page it
 * shows) any card app; a package's uid its own id alone, as /mnt/data/vamp/apps records it ("<id> <uid>" a line,
 * docs/platform/packages.md#users-and-groups). -1 for an app it may not name. */
static int caller_app(long uid, const char *want, char *out, size_t room) {
    *out = 0;
    if (!*want) return 0;
    if (!app_id_ok(want)) return -1;
    int mine = uid == 0;
    FILE *f = mine ? 0 : fopen(path("/mnt/data/vamp/apps"), "r");
    char line[128], id[64];
    long u;
    while (f && !mine && fgets(line, sizeof line, f)) mine = sscanf(line, "%63s %ld", id, &u) == 2 && u == uid && !strcmp(id, want);
    if (f) fclose(f);
    if (!mine) return -1;
    snprintf(out, room, "%s", want);
    return 0;
}

/* Q2PLAY/1 play paths: n songs by their card paths as a new queue from at, as play's ids are (a shuffle too); 0 played,
 * -1 refused (a path app may not name, or no such song: nothing changes), NO_OUTPUT with nothing to play to */
static int play_paths(char *const *paths, int n, int at, int shuffle, const char *app) {
    if (n <= 0 || n > QUEUE_MAX || at < 0 || at >= n) return -1;
    for (int i = 0; i < n; ++i)
        if (!app_song(paths[i], app)) return logf_("play paths refused: %s", paths[i]), -1;
    if (out_gate("play paths")) return NO_OUTPUT;
    if (src.on) source_drop();
    pq_reset();
    static int ids[QUEUE_MAX];
    for (int i = 0; i < n; ++i)
        if (!(ids[i] = pq_add(paths[i]))) return -1;
    return play_ids(ids, n, at, shuffle);
}

/* a folder's songs for play folder: a name and its mtime */
struct dsong {
    char *name;
    long long mtime;
};
static int dsong_newer(const void *a, const void *b) { /* card_songs' td_newer: newest first; a tie by name */
    const struct dsong *x = a, *y = b;
    return x->mtime != y->mtime ? (y->mtime > x->mtime) - (y->mtime < x->mtime) : strcmp(x->name, y->name);
}
static int dsong_named(const void *a, const void *b) { /* td_named: by name, an album's track order */
    return strcmp(((const struct dsong *)a)->name, ((const struct dsong *)b)->name);
}

/* Q2PLAY/1 play folder: a card app's local row's song (songs_open): its folder's songs, those app may name directly in
 * it, newest first or (by_name, the row's album context) by name, played from it. -1 refused (a path app may not
 * name, or the song not among them), NO_OUTPUT with nothing to play to */
static int play_folder(const char *song, int by_name, const char *app) {
    const char *slash = strrchr(song, '/');
    if (!app_song(song, app) || !slash) return logf_("play folder refused: %s", song), -1;
    char dir[360], one[360]; /* path()'s room, as mq.want's */
    if (snprintf(dir, sizeof dir, "%.*s", (int)(slash - song), song) >= (int)sizeof dir) return -1;
    DIR *d = opendir(path(dir));
    struct dsong *v = 0;
    int n = 0, at = -1, r = -1;
    for (struct dirent *e; d && n < QUEUE_MAX && (e = readdir(d));) {
        struct stat st;
        if (snprintf(one, sizeof one, "%s/%s", dir, e->d_name) >= (int)sizeof one || !app_song(one, app) || stat(path(one), &st)) continue;
        struct dsong *g = realloc(v, (size_t)(n + 1) * sizeof *v);
        if (!g || !(g[n].name = strdup(e->d_name))) { v = g ? g : v; break; }
        v = g, v[n++].mtime = (long long)st.st_mtime;
    }
    if (d) closedir(d);
    if (n) qsort(v, (size_t)n, sizeof *v, by_name ? dsong_named : dsong_newer);
    char **paths = n ? calloc((size_t)n, sizeof *paths) : 0;
    for (int i = 0; paths && i < n; ++i) {
        if (snprintf(one, sizeof one, "%s/%s", dir, v[i].name) >= (int)sizeof one) continue;
        if (!strcmp(one, song)) at = i;
        paths[i] = strdup(one);
    }
    int whole = paths != 0;
    for (int i = 0; whole && i < n; ++i) whole = paths[i] != 0;
    if (at >= 0 && whole) r = play_paths(paths, n, at, 0, app);
    else logf_("play folder: %s is not among its folder's songs", song);
    for (int i = 0; i < n; ++i) free(v[i].name), free(paths ? paths[i] : 0);
    free(v), free(paths);
    return r;
}

/* Today's toast (Q2UI/1, docs/platform/notices.md); text has no byte to encode but spaces */
static void ui_toast(const char *text) {
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    snprintf(a.sun_path, sizeof a.sun_path, "%s", path("/run/vamp/ui.sock"));
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return;
    char say[128];
    int k = snprintf(say, sizeof say, "Q2UI/1\ntoast ");
    for (const char *c = text; *c && k < (int)sizeof say - 5; ++c) k += *c == ' ' ? snprintf(say + k, sizeof say - (size_t)k, "%%20") : (say[k] = *c, 1);
    say[k++] = '\n';
    if (!connect(fd, (struct sockaddr *)&a, sizeof a)) (void)!send(fd, say, (size_t)k, MSG_NOSIGNAL);
    close(fd);
}

/* Play Next and Play Last from an app's own page (addon.c queue_poll, docs/internals.md#card-apps): the app names the
 * song it fetched to the card in /tmp/q2-<id>.queue, written whole, a line a request, "<seq> next <card path>" or
 * "<seq> last <card path>", seq a word of its own never reused. Each installed card app's (a .<id>/q2app on the card,
 * an id the firmware does not keep) is read every APPQ_POLL_MS, to APPQ_RAW bytes (a line cut there left out whole),
 * and taken again only when it changed. Each line is queued once, as Play Next and Play Last queue a library song
 * (enqueue_ids); the seqs queued are kept (APPQ_KEEP of them), so a line the app keeps in its next write is not queued
 * again, and what the file holds at the first look since q2playd started was there before: none of it is queued. A
 * path the app may not name (app_song), a song not there, or a queue that takes none (an app's answer's, a source's)
 * is "Queue unchanged"; one toast for the file, its last line's words. */
#define APPQ_POLL_MS 500 /* addon.c ADDON_POLL_MS */
#define APPQ_RAW 4096    /* addon.c QUEUE_RAW */
#define APPQ_KEEP 16     /* addon.c QUEUE_KEEP */
#define APPQ_APPS 32
static struct {
    struct {
        char id[16];
        unsigned hash, taken[APPQ_KEEP], next_taken;
        int seen;
    } a[APPQ_APPS];
    unsigned long long looked;
} aq;

static unsigned fnv1a(const char *s) {
    unsigned h = 2166136261u;
    for (; *s; ++s) h = (h ^ (unsigned char)*s) * 16777619u;
    return h;
}

static int appq_taken(int slot, unsigned seq) { /* addon.c queue_taken: kept, or kept now */
    for (int i = 0; i < APPQ_KEEP; ++i)
        if (aq.a[slot].taken[i] == seq) return 1;
    aq.a[slot].taken[aq.a[slot].next_taken++ % APPQ_KEEP] = seq;
    return 0;
}

static void appq_read(int slot) {
    char rel[64], raw[APPQ_RAW];
    snprintf(rel, sizeof rel, "/tmp/q2-%s.queue", aq.a[slot].id);
    FILE *f = fopen(path(rel), "rb");
    size_t got = f ? fread(raw + 1, 1, sizeof raw - 2, f) : 0; /* addon.c's state_read: a newline first */
    if (f) fclose(f);
    raw[0] = '\n', raw[got + 1] = 0;
    if (got >= sizeof raw - 2) strrchr(raw, '\n')[1] = 0; /* cut: its last line goes whole */
    unsigned h = got ? fnv1a(raw) : 0;
    int first = !aq.a[slot].seen;
    if (!first && h == aq.a[slot].hash) return;
    aq.a[slot].hash = h, aq.a[slot].seen = 1;
    const char *said = 0;
    for (char *line = got ? raw + 1 : 0, *end; line && *line; line = end) {
        if ((end = strchr(line, '\n'))) *end++ = 0;
        char *word = strchr(line, ' '), *song = word ? strchr(word + 1, ' ') : 0;
        if (!song || word == line) continue;
        *word++ = 0, *song++ = 0;
        int next = !strcmp(word, "next");
        if ((!next && strcmp(word, "last")) || appq_taken(slot, fnv1a(line)) || first) continue;
        int id = app_song(song, aq.a[slot].id) ? pq_add(song) : 0;
        int ok = id && !enqueue_ids(next, &id, 1);
        if (!ok && !app_song(song, aq.a[slot].id)) logf_("%s's queue: %s refused", aq.a[slot].id, song);
        said = !ok ? "Queue unchanged" : next ? "Playing Next" : "Playing Last";
    }
    if (said) ui_toast(said);
}

static void appq_poll(unsigned long long t) {
    if (t < aq.looked + APPQ_POLL_MS) return;
    aq.looked = t;
    DIR *d = opendir(path("/mnt/mmc"));
    for (struct dirent *e; d && (e = readdir(d));) {
        char q2app[300];
        if (e->d_name[0] != '.' || !app_id_ok(e->d_name + 1)) continue;
        snprintf(q2app, sizeof q2app, "/mnt/mmc/%s/q2app", e->d_name);
        if (access(path(q2app), F_OK)) continue;
        int slot = -1;
        for (int i = 0; i < APPQ_APPS && slot < 0; ++i)
            if (!strcmp(aq.a[i].id, e->d_name + 1)) slot = i;
        for (int i = 0; i < APPQ_APPS && slot < 0; ++i)
            if (!*aq.a[i].id) slot = i, snprintf(aq.a[i].id, sizeof aq.a[i].id, "%s", e->d_name + 1);
        if (slot >= 0) appq_read(slot);
    }
    if (d) closedir(d);
}

static struct client {
    int fd, hello, watch;
    char in[LINE];
    size_t n;
    int want_ids, got_ids, a, b, queue;
    char kind[sizeof qsrc.kind], name[sizeof qsrc.name]; /* a play's from=, while its ids are read (play_fields) */
    long uid;                                            /* the caller's (SO_PEERCRED's), from its hello */
    char **paths, app[16];                               /* a play paths' lines while they are read, and its app= */
    int want_paths, got_paths;
} cl[CLIENTS];
#define SAY_MAX 2700 /* a line out: three encoded fields at most 3 x 255 x 3 bytes, and the rest */
static void client_say(struct client *c, const char *fmt, ...);

static void client_say(struct client *c, const char *fmt, ...) {
    char line[SAY_MAX];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof line - 2) n = (int)sizeof line - 2;
    line[n++] = '\n';
    if (send(c->fd, line, (size_t)n, MSG_NOSIGNAL | MSG_DONTWAIT) != n) close(c->fd), c->fd = -1;
}

static void tell_watchers(void) {
    char text[2600];
    now_text(text, sizeof text, " ", 1);
    for (int i = 0; i < CLIENTS; ++i)
        if (cl[i].fd >= 0 && cl[i].watch) client_say(&cl[i], "now %s", text);
}

/* ---- sources and audio focus (docs/playd.md#sources-and-audio-focus) ---- */

/* a Q2PLAY/1 free-text value back to its bytes: %XX decoded, the rest as it is */
static void unfield(char *out, size_t room, const char *in, size_t len) {
    size_t j = 0;
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < len && j + 1 < room; ++i) {
        const char *h, *l;
        if (in[i] == '%' && i + 2 < len && in[i + 1] && in[i + 2] && (h = strchr(hex, tolower((unsigned char)in[i + 1]))) &&
            (l = strchr(hex, tolower((unsigned char)in[i + 2]))))
            out[j++] = (char)((h - hex) << 4 | (l - hex)), i += 2;
        else out[j++] = in[i];
    }
    out[j] = 0;
}

/* ---- EQ bands and presets (docs/playd.md#eq-bands-and-presets): the EQ page's rows, as patch/peq_ui.c has them ----
 * Each word is the editor's action on its draft and then Apply (peq_ui.c action, apply), or Simple's control, on the
 * state saved in /mnt/data/peq-active, so a client holds any draft of its own. */
static const char *eq_dir_rel = "/mnt/mmc/EQ", *eq_saved_rel = "/mnt/data/peq-presets";
/* peq_ui.c stock_names and stock_gains: reset_user_eq's genre presets (modes 4-11) in dB over the ten default bands */
static const char eq_stock_names[][10] = {"Pop", "Rock", "Dance", "Blues", "Metal", "Vocal", "Classical", "Jazz"};
static const signed char eq_stock_gains[][10] = {
    {3, 1, 0, -2, -4, -4, -2, 0, 1, 2}, {-2, 0, 2, 4, -2, -2, 0, 0, 4, 4}, {-2, 3, 4, 1, -2, -2, 0, 0, 4, 4},
    {-2, 0, 2, 1, 0, 0, 0, 0, -2, -4},  {-6, 0, 0, 0, 0, 0, 2, 0, 2, 0},   {-4, 0, 2, 1, 0, 0, 0, 0, -4, -6},
    {0, 3, 3, 2, 0, 0, 0, 0, 1, 1},     {0, 0, 0, 2, 2, 2, 0, 1, 2, 2}};
#define EQ_STOCKS (int)(sizeof eq_stock_names / sizeof *eq_stock_names)

/* the preset last loaded and its PEQ as applied since (peq_ui.c ui.applied and ui.named): its name stands while the
 * saved PEQ is still that one, and goes once anything else changed it. In RAM, as today's: a restart forgets it. */
static struct { char name[256]; peq_preset peq; } eq_named;

static const char *eq_name(const eq_state *s) {
    peq_preset p = s->peq;
    p.bypass = eq_named.peq.bypass; /* the switch is live state, not the preset (page_load) */
    if (eq_named.name[0] && memcmp(&p, &eq_named.peq, sizeof p)) eq_named.name[0] = 0;
    return eq_named.name;
}

/* v in the fewer digits of %.15g and %.17g that read back as v (patch/peq.c decimal) */
static const char *eq_num(char *s, double v) {
    double back;
    snprintf(s, 32, "%.15g", v);
    if (!peq_number(s, &back) || back != v) snprintf(s, 32, "%.17g", v);
    return s;
}

/* the picker's rows (peq_ui.c picks[]): first + step * row, from row lo up to rows; 1 when text is one of them */
static int eq_pick(const char *text, double first, double step, int lo, int rows, double *v) {
    if (!peq_number(text, v)) return 0;
    double r = (*v - first) / step;
    return r >= lo && r < rows && r == (int)r;
}

/* peq_ui.c preset_name: trailing spaces and dots dropped, as FAT drops them, and leading spaces; 0 if that is empty,
 * starts with a dot or holds a character the card's FAT cannot */
static const char *eq_preset_name(char *text) {
    size_t n = strlen(text);
    while (n && (text[n - 1] == ' ' || text[n - 1] == '.')) text[--n] = 0;
    const char *t = text;
    while (*t == ' ') ++t;
    if (strpbrk(t, "/\\:*?\"<>|")) return 0;
    return *t && *t != '.' ? t : 0;
}

static int eq_names_cmp(const void *a, const void *b) { return strcmp(a, b); }

/* peq_ui.c list_files(PEQ_FOLDER, ".txt"): the card's presets, file names with the extension in any case, sorted
 * as strcmp sorts them; the count, the names in *out (free them) */
static int eq_files(char (**out)[256]) {
    int n = 0, cap = 0;
    char (*names)[256] = 0;
    DIR *d = opendir(path(eq_dir_rel));
    struct dirent *e;
    while (d && (e = readdir(d))) {
        size_t l = strlen(e->d_name);
        if ((e->d_type != DT_REG && e->d_type != DT_UNKNOWN) || l <= 4 || l >= 256 || strcasecmp(e->d_name + l - 4, ".txt")) continue;
        if (n == cap) {
            void *more = realloc(names, (size_t)(cap = cap ? cap * 2 : 128) * sizeof *names);
            if (!more) break;
            names = more;
        }
        memcpy(names[n++], e->d_name, l + 1);
    }
    if (d) closedir(d);
    if (n) qsort(names, (size_t)n, sizeof *names, eq_names_cmp);
    *out = names;
    return n;
}

/* the card's file of preset name (q2eq_preset's match: the name as given, ".txt" in any case) into file; 0 if none */
static int eq_find(const char *name, char *file, size_t room) {
    char (*names)[256];
    int n = eq_files(&names), found = 0;
    size_t l = strlen(name);
    for (int i = 0; i < n && !found; ++i)
        if (!strncmp(names[i], name, l) && !strcasecmp(names[i] + l, ".txt"))
            found = 1, snprintf(file, room, "%s%s/%s", root, eq_dir_rel, names[i]);
    free(names);
    return found;
}

/* peq_ui.c write_out: earlier firmware's binary presets (the .peq files of /mnt/data/peq-presets) written out to
 * the card once, .written marking it done, the binaries kept; a text preset of the same name stays unless it reads whole and
 * differs (the binary is then that file's import with a Preamp picked since) */
static void eq_write_out(void) {
    char mark[700], from[700], to[700];
    DIR *d;
    struct dirent *e;
    int ok = 1;
    snprintf(mark, sizeof mark, "%s%s/.written", root, eq_saved_rel);
    if (!access(mark, F_OK) || !card_mounted() || !(d = opendir(path(eq_saved_rel)))) return;
    mkdir(path(eq_dir_rel), 0700);
    while ((e = readdir(d))) {
        size_t n = strlen(e->d_name);
        peq_preset p, text;
        peq_error err;
        if (n <= 4 || n >= 256 || strcmp(e->d_name + n - 4, ".peq")) continue;
        snprintf(from, sizeof from, "%s%s/%s", root, eq_saved_rel, e->d_name);
        snprintf(to, sizeof to, "%s%s/%.*s.txt", root, eq_dir_rel, (int)n - 4, e->d_name);
        if (!peq_load(from, &p)) continue;
        p.bypass = 0;
        if (p.automatic != 2) p.automatic = 1; /* never picked is Auto, as the editor takes it */
        if (!access(to, F_OK) && (!peq_import_file(to, &text, &err) || err.skipped || !memcmp(&text, &p, sizeof p))) continue;
        ok &= peq_export_file(to, &p, 1);
    }
    closedir(d);
    if (ok) peq_save_file(mark, 0, "", 0);
}

/* peq_ui.c apply(0) after an edit of the draft: the PEQ saved as edited, the mode kept, bypass the draft's (clear
 * while PEQ plays), the player told; the name loaded stays the applied one */
static int eq_apply(const eq_state *was, eq_state *s) {
    eq_name(was); /* a name stale before the edit stays gone */
    s->peq.bypass = s->mode != EQ_PEQ;
    if (eq_commit(was, s, 1)) return -1;
    eq_named.peq = s->peq;
    return 0;
}

/* peq_ui.c remember_preamp: a Preamp pick sticks to the card's preset it was loaded from, automatic and preamp alone,
 * written out again by peq_export; not a stock preset, nor a file with lines the parser left out */
static void eq_remember_preamp(const peq_preset *now) {
    char file[700];
    peq_preset p;
    peq_error e;
    snprintf(file, sizeof file, "%s%s/%s.txt", root, eq_dir_rel, eq_named.name);
    if (!eq_named.name[0] || !peq_import_file(file, &p, &e) || e.skipped) return;
    p.automatic = now->automatic, p.preamp = now->preamp;
    peq_export_file(file, &p, 1);
}

static void eq_state_say(struct client *c) {
    eq_state s;
    char a[32], b[32], d[32], name[800];
    eq_load_from(path(eq_rel), &s);
    field(name, sizeof name, eq_name(&s), 1);
    client_say(c, "eq on=%d mode=%s preamp=%s auto=%d balance=%s bands=%d name=%s", s.mode != EQ_OFF,
               s.mode == EQ_PEQ ? "peq" : s.mode == EQ_3 ? "3eq" : "off", eq_num(a, s.peq.preamp), s.peq.automatic != 2,
               eq_num(b, s.peq.balance), s.peq.count, name);
    for (int i = 0; i < s.peq.count; ++i) {
        const peq_band *x = &s.peq.bands[i];
        char q[32];
        client_say(c, "band i=%d on=%d type=%d freq=%s gain=%s q=%s", i, x->enabled, x->type, eq_num(a, x->frequency),
                   eq_num(b, x->gain), eq_num(q, x->q));
    }
    char p[32];
    client_say(c, "eq3 low=%s mid=%s high=%s preamp=%s", eq_num(a, s.eq3.bands[0].gain), eq_num(b, s.eq3.bands[1].gain),
               eq_num(d, s.eq3.bands[2].gain), eq_num(p, s.eq3.preamp));
    client_say(c, "ok");
}

/* eq band I [on=E] [type=T] [freq=F] [gain=G] [q=Q]: Advanced's band screen, its rows as q2eq presses them (peq_ui.c
 * q2eq_poll): a row past the ten only one past the last used, opening it counting it; a gain one of the picker's rows
 * on a gained type, which turns an off band on; frequency and Q typed values, clamped as the editor clamps them; a new
 * type brings a Q past its own down. Then Apply. */
static int eq_band(const char *args) {
    int b, n, on = -1, type = -1;
    double freq = 0, q = 0, gain = 0;
    unsigned seen = 0;
    eq_state was, s;
    if (sscanf(args, "%d%n", &b, &n) != 1 || b < 0 || b >= PEQ_BANDS) return -1;
    for (const char *p = args + n; *p;) {
        static const char *const keys[] = {"on", "type", "freq", "gain", "q"};
        char k[8], v[40];
        int m, i = 0;
        if (*p != ' ' || sscanf(p, " %7[a-z]=%39[^ ]%n", k, v, &m) != 2) return -1;
        p += m;
        while (i < 5 && strcmp(k, keys[i])) ++i;
        if (i == 5 || seen & 1u << i) return -1;
        seen |= 1u << i;
        if (i < 2) { /* a digit: on 0 off, 1 both channels, 2 left, 3 right; a type PEQ_* */
            if (!isdigit((unsigned char)v[0]) || v[1] || v[0] - '0' >= (i ? PEQ_TYPES : 4)) return -1;
            *(i ? &type : &on) = v[0] - '0';
        } else if (i == 3 ? !eq_pick(v, 24, -0.5, 0, 97, &gain) : !peq_number(v, i == 2 ? &freq : &q)) return -1;
    }
    if (!seen) return -1;
    eq_load_from(path(eq_rel), &was);
    s = was;
    if (b >= 10 && b > s.peq.count) return -1;
    peq_band *x = &s.peq.bands[b];
    if (type >= 0) x->type = type, x->q = x->q > PEQ_Q_MAX(type) ? PEQ_Q_MAX(type) : x->q;
    if (seen & 4) x->frequency = freq < 20 ? 20 : freq > 20000 ? 20000 : freq;
    if (seen & 16) x->q = q < 0.1 ? 0.1 : q > PEQ_Q_MAX(x->type) ? PEQ_Q_MAX(x->type) : q;
    if (seen & 8) {
        if (!PEQ_GAINED(x->type)) return -1;
        x->gain = gain, x->enabled = x->enabled ? x->enabled : 1; /* picking a gain is using the band */
    }
    if (on >= 0) x->enabled = on;
    if (s.peq.count <= b) s.peq.count = b + 1;
    return eq_apply(&was, &s);
}

/* eq preamp P|auto (Advanced's Preamp picker: Auto, or 12 to -24 dB in 0.5 dB rows) and eq balance B (-12 to 12, above
 * 0 the left quieter), then Apply; a preamp pick is also remembered in the card's preset loaded */
static int eq_level(const char *what, const char *v) {
    eq_state was, s;
    double x;
    int preamp = !strcmp(what, "preamp");
    if (preamp ? strcmp(v, "auto") && !eq_pick(v, 12.5, -0.5, 1, 74, &x) : !eq_pick(v, -12, 0.5, 0, 49, &x)) return -1;
    eq_load_from(path(eq_rel), &was);
    s = was;
    if (!preamp) s.peq.balance = x;
    else if (!strcmp(v, "auto")) s.peq.automatic = 1, s.peq.preamp = peq_headroom(&s.peq);
    else s.peq.automatic = 2, s.peq.preamp = x;
    if (eq_apply(&was, &s)) return -1;
    if (preamp) eq_remember_preamp(&s.peq);
    return 0;
}

/* eq 3eq L M H: Simple's three sliders, -6 to 6 dB in 0.5 dB steps (e3_take, e3_set, e3_done): over a playing PEQ the
 * 3EQ takes over (e3_switch); the gains saved as eq3_bands with their cut as the preamp (e3_preset), the player told
 * only while the 3EQ plays (e3_flush) */
static int eq_3eq(const char *args) {
    char v[3][32];
    double g[3];
    int n = 0;
    eq_state was, s;
    if (sscanf(args, "%31s %31s %31s%n", v[0], v[1], v[2], &n) != 3 || args[n]) return -1;
    for (int i = 0; i < 3; ++i)
        if (!eq_pick(v[i], -6, 0.5, 0, 25, &g[i])) return -1;
    eq_load_from(path(eq_rel), &was);
    s = was;
    if (s.mode == EQ_PEQ) s.mode = EQ_3, s.hold = 0;
    eq3_bands(&s.eq3, g), s.eq3.preamp = peq_headroom(&s.eq3);
    return eq_commit(&was, &s, s.mode == EQ_3 || s.hold);
}

/* eq reset: Advanced's Reset (peq_default, Auto, no name), then Apply */
static int eq_reset(void) {
    eq_state was, s;
    eq_load_from(path(eq_rel), &was);
    s = was;
    peq_default(&s.peq);
    if (eq_apply(&was, &s)) return -1;
    eq_named.name[0] = 0;
    return 0;
}

/* eq mode off|3eq|peq: Off with no hold (the page is not open to compare), Simple's switch on (the 3EQ, its preset
 * made again from its gains: e3_switch), Advanced's Enabled (PEQ) */
static int eq_set_mode(const char *m) {
    eq_state was, s;
    eq_load_from(path(eq_rel), &was);
    s = was, s.hold = 0;
    if (!strcmp(m, "off")) s.mode = EQ_OFF;
    else if (!strcmp(m, "peq")) s.mode = EQ_PEQ;
    else if (!strcmp(m, "3eq")) {
        double g[3] = {s.eq3.bands[0].gain, s.eq3.bands[1].gain, s.eq3.bands[2].gain};
        s.mode = EQ_3, eq3_bands(&s.eq3, g), s.eq3.preamp = peq_headroom(&s.eq3);
    } else return -1;
    return eq_commit(&was, &s, 1);
}

/* eq preset ...: list, load card=NAME or stock=NAME, save NAME [replace], rename OLD NEW, delete NAME; names
 * percent-encoded. Answers for itself. */
static void eq_preset(struct client *c, const char *line) {
    const char *a = line + 10; /* past "eq preset " */
    char name[256], other[256], file[700], to[700], enc[800];
    eq_state was, s;
#define SAY(...) do { client_say(c, __VA_ARGS__); return; } while (0)
    if (!strcmp(a, "list")) {
        char (*names)[256];
        eq_write_out();
        int n = eq_files(&names);
        for (int i = 0; i < n; ++i) names[i][strlen(names[i]) - 4] = 0, field(enc, sizeof enc, names[i], 1), client_say(c, "preset card=%s", enc);
        free(names);
        for (int i = 0; i < EQ_STOCKS; ++i) client_say(c, "preset stock=%s", eq_stock_names[i]);
        client_say(c, "ok");
        return;
    }
    if (!strncmp(a, "load card=", 10) || !strncmp(a, "load stock=", 11)) {
        int stock = a[5] == 's', k = -1;
        peq_preset p;
        peq_error e;
        memset(&e, 0, sizeof e);
        unfield(name, sizeof name, a + (stock ? 11 : 10), strlen(a + (stock ? 11 : 10)));
        if (stock) {
            for (int i = 0; i < EQ_STOCKS && k < 0; ++i)
                if (!strcasecmp(eq_stock_names[i], name)) k = i;
            if (k < 0) SAY("err %s", line);
            peq_default(&p); /* Stock presets' row: their gains on the default bands, a band with a gain on, Auto */
            for (int i = 0; i < 10; ++i) p.bands[i].enabled = (p.bands[i].gain = eq_stock_gains[k][i]) != 0;
            p.automatic = 1;
            snprintf(name, sizeof name, "%s", eq_stock_names[k]);
        } else if (!eq_find(name, file, sizeof file)) SAY("err %s", line);
        else if (!peq_import_file(file, &p, &e)) {
            field(enc, sizeof enc, e.reason ? e.reason : "", 1);
            SAY("err eq preset load line=%u why=%s", e.line, enc);
        }
        eq_load_from(path(eq_rel), &was);
        s = was, s.peq = p; /* load_draft, then Apply: Auto's cut by eq_commit */
        if (eq_apply(&was, &s)) SAY("err %s", line);
        snprintf(eq_named.name, sizeof eq_named.name, "%s", name);
        field(enc, sizeof enc, e.skipped ? e.what : "", 1);
        SAY("eq loaded skipped=%u what=%s", e.skipped, enc);
    }
    if (!strncmp(a, "save ", 5)) { /* save_candidate: the PEQ saved, as Equalizer APO text */
        const char *sp = strchr(a + 5, ' ');
        int replace = sp && !strcmp(sp, " replace");
        const char *t;
        if (sp && !replace) SAY("err %s", line);
        unfield(name, sizeof name, a + 5, sp ? (size_t)(sp - a - 5) : strlen(a + 5));
        if (!card_mounted() || !(t = eq_preset_name(name))) SAY("err %s", line);
        snprintf(file, sizeof file, "%s%s/%s.txt", root, eq_dir_rel, t);
        eq_load_from(path(eq_rel), &s);
        mkdir(path(eq_dir_rel), 0700);
        int r = peq_export_file(file, &s.peq, replace);
        SAY(r == 2 ? "err exists" : r ? "ok" : "err %s", line);
    }
    if (!strncmp(a, "rename ", 7)) { /* rename_preset: a name another preset has refused, its own in another case not */
        const char *sp = strchr(a + 7, ' '), *t;
        if (!sp || strchr(sp + 1, ' ')) SAY("err %s", line);
        unfield(name, sizeof name, a + 7, (size_t)(sp - a - 7)), unfield(other, sizeof other, sp + 1, strlen(sp + 1));
        if (!eq_find(name, file, sizeof file) || !(t = eq_preset_name(other))) SAY("err %s", line);
        if (!strcmp(t, name)) SAY("ok");
        snprintf(to, sizeof to, "%s%s/%s.txt", root, eq_dir_rel, t);
        if (strcasecmp(t, name) && !access(to, F_OK)) SAY("err exists");
        if (rename(file, to)) SAY("err %s", line);
        if (!strcmp(eq_named.name, name)) snprintf(eq_named.name, sizeof eq_named.name, "%s", t);
        SAY("ok");
    }
    if (!strncmp(a, "delete ", 7)) { /* Delete's YES: the file alone, the EQ playing as it is */
        unfield(name, sizeof name, a + 7, strlen(a + 7));
        SAY(eq_find(name, file, sizeof file) && !unlink(file) ? "ok" : "err %s", line);
    }
    client_say(c, "err %s", line);
#undef SAY
}

static void tell_holder(const char *why) {
    if (cl[src.holder].fd >= 0) client_say(&cl[src.holder], "focus lost why=%s", why);
}

/* the source's URL has stopped playing (why: end, error, stop; NULL for the holder's own release): the holder told,
 * and the queue back as it was put aside, paused where it was (stopped, if it was), its song shown again */
static void source_end(const char *why) {
    if (!src.on) return;
    if (why) tell_holder(why);
    src.on = 0;
    memcpy(q.ids, src.ids, (size_t)src.n * sizeof *q.ids), memcpy(q.order, src.order, (size_t)src.n * sizeof *q.order);
    q.n = src.n, q.at = src.at, q.shuffle = src.shuffle, q.offline = src.offline, q.paths = src.paths, q.np = src.np, src.paths = 0, src.np = 0;
    q.loaded = 0, q.errors = 0, ++q.list;
    q.state = src.state == STOPPED || (why && !strcmp(why, "stop")) || !q.n ? STOPPED : PAUSED;
    q.pos_ms = q.state == PAUSED ? src.pos_ms : 0, q.len_s = q.state == PAUSED ? src.len_s : 0;
    q.title[0] = q.artist[0] = q.album[0] = q.file[0] = q.row_url[0] = 0;
    if (q.n && (q.paths ? path_lookup(q.at) : song_lookup(q.ids[q.order[q.at]])))
        set_cover(q.paths ? -1 : q.ids[q.order[q.at]], q.paths || *q.row_url ? q.row_url : q.file);
    else set_cover(-1, "");
    ++q.seq;
}

/* a new play replaces the queue put aside: the holder told, the queue not given back */
static void source_drop(void) {
    tell_holder("taken");
    src.on = 0;
    for (int i = 0; i < src.np; ++i) free(src.paths[i]);
    free(src.paths), src.paths = 0, src.np = 0;
}

/* source song ID [at=S]'s file into out: a card song's, or a server song's offline copy; 0 for no such song, a server
 * song with no copy, or a CUE track, whose span is not its file's (song_lookup's cue_start and cue_end). The queue's
 * fields, which song_lookup fills, are kept as they were. */
static int clip_file(int id, char *out, size_t room) {
    static __typeof__(q) keep;
    keep = q;
    q.offline = 1;
    int ok = id > 0 && song_lookup(id) && !q.cue_start && !q.cue_end && ((unsigned)id < CAT_ID_BASE || *q.row_url);
    if (ok) snprintf(out, room, "%s", q.file);
    q = keep;
    return ok;
}

/* source URL [title=T] [artist=A] [album=B]: 0 played, -1 refused (not http:// or https://, or a byte the player's
 * message cannot carry). URL `pcm` is this service's PCM FIFO (docs/playd.md#a-pcm-source), which the holder writes.
 * source song ID [at=S] is a library song from S seconds (docs/playd.md#a-songs-clip): no title, artist or album shown,
 * no play counted (rated_path has no song with the queue put aside), Caller Ten's clips. */
static int source_take(int slot, const char *args) {
    char url[sizeof q.file], t[256] = "", a[256] = "", b[256] = "";
    int song = 0, at = 0, n = 0;
    const char *sp = strchr(args, ' ');
    size_t ul = sp ? (size_t)(sp - args) : strlen(args);
    unfield(url, sizeof url, args, ul);
    if (!strcmp(url, "song")) { /* song ID, then at=S or nothing */
        const char *w = sp ? sp + 1 : "";
        if (!isdigit((unsigned char)*w) || sscanf(w, "%d%n", &song, &n) != 1) return -1;
        w += n;
        if (*w && (strncmp(w, " at=", 4) || !isdigit((unsigned char)w[4]) || sscanf(w + 4, "%d%n", &at, &n) != 1 || w[4 + n]))
            return -1;
        if (!clip_file(song, url, sizeof url)) return -1;
        sp = 0; /* no fields */
    } else if (!strcmp(url, "pcm")) snprintf(url, sizeof url, "%s", path(pcm_rel));
    else if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) return -1;
    for (const unsigned char *p = (const unsigned char *)url; *p; ++p) /* a song's path goes as the queue's do, spaces and all */
        if ((!song && (*p < 0x21 || *p == 0x7f)) || *p == '|') return -1;
    if (out_gate("source")) return NO_OUTPUT; /* today's Radio and Internet Radio ask the gate (radio.c, radio_tuner.c) */
    for (const char *w = sp; w && *w; w = strchr(w, ' ')) { /* the fields; a key this service does not know is passed over */
        const char *k = ++w, *eq = strchr(k, '='), *end = strchr(k, ' ');
        size_t n = end ? (size_t)(end - k) : strlen(k);
        if (!eq || (end && eq > end)) continue;
        char *dst = !strncmp(k, "title=", 6) ? t : !strncmp(k, "artist=", 7) ? a : !strncmp(k, "album=", 6) ? b : 0;
        if (dst) unfield(dst, 256, eq + 1, n - (size_t)(eq + 1 - k));
    }
    if (!src.on) { /* the queue put aside as it is */
        memcpy(src.ids, q.ids, (size_t)q.n * sizeof *q.ids), memcpy(src.order, q.order, (size_t)q.n * sizeof *q.order);
        src.n = q.n, src.at = q.at, src.shuffle = q.shuffle, src.offline = q.offline, src.state = q.state, src.pos_ms = q.pos_ms, src.len_s = q.len_s;
        src.paths = q.paths, src.np = q.np, q.paths = 0, q.np = 0;
    } else if (src.holder != slot) tell_holder("taken");
    src.on = 1, src.holder = slot, src.song = song > 0, cp.on = 0, pn = 0;
    ab_clear(); /* the points were the song's put aside */
    q.n = 0, q.at = 0, ++q.list;
    snprintf(q.file, sizeof q.file, "%s", url);
    const char *base = strrchr(url, '/');
    snprintf(q.title, sizeof q.title, "%s", song ? "" : *t ? t : base + 1);
    snprintf(q.artist, sizeof q.artist, "%s", a), snprintf(q.album, sizeof q.album, "%s", b);
    int cut = q.loaded;
    gapless_forget();
    dac_ready();
    send_song(cut ? "set-nexturl" : "set-songurl", url, at);
    set_cover(-1, "");
    q.expect_cut = cut;
    q.loaded = 1, q.state = PLAYING, q.pos_ms = at * 1000, q.len_s = 0;
    ++q.seq;
    return 0;
}

/* focus release: the holder's source stopped and the queue given back */
static int source_release(int slot) {
    if (!src.on || src.holder != slot) return -1;
    if (q.loaded) player_send("mcl-stop", "null"), q.expect_cut = 1;
    source_end(0);
    return 0;
}

/* ---- the Ratings lists (docs/playd.md#the-ratings-lists) ----
 * Today's Library Ratings (patch/ratings.c ratings_menu, rated_open, rated_albums). A list's songs: every card and
 * server song (LIBRARY_ALL) whose stars (the table's, by listen_key) are within a range, Loved's those liked (likes.db),
 * most stars first, then the library's title order: stock's All Songs comparator (0x5cc870, every language but
 * Japanese) with the payload's sort key (ringnav_sort_key) in its trims, checked under emulation against title_less. */
static const char *title_key(const char *s) { /* ringnav_sort_key: toolsTrimLeft's tab, LF, CR and space, then "the ", "a ", "an " */
    while (*s == '\t' || *s == '\n' || *s == '\r' || *s == ' ') ++s;
    for (const char *a = "the a an "; *a;) {
        unsigned n = 0;
        while (a[n] != ' ' && (s[n] | 32) == a[n]) ++n;
        if (a[n] == ' ' && s[n] == ' ' && (unsigned char)s[n + 1] > ' ') return s + n + 1;
        while (*a++ != ' ') {}
    }
    return s;
}
static int title_group(unsigned char c) { /* the key's first byte's group, earliest first */
    return c >= '0' && c <= '9' ? 0 : c >= 0xe4 && c <= 0xe9 ? 1 : c < 0x30 ? 9 : c >= 0x3a && c <= 0x40 ? 8 : c >= 0x5b && c <= 0x60 ? 7
         : c >= 0x7b && c <= 0x7e ? 6 : c == 0xe0 ? 5 : c >= 0xea && c <= 0xec ? 4 : c == 0xe3 ? 3 : 2;
}
static int title_run(const char *s, char *d) { /* the first run of digits (10 at most) into d; where it starts, -1 for none */
    int at = -1, n = 0;
    for (int i = 0; s[i] && n < 10; ++i)
        if (isdigit((unsigned char)s[i])) at = at < 0 ? i : at, d[n++] = s[i];
        else if (at >= 0) break;
    d[n] = 0;
    return at;
}
static long title_num(const char *s) { /* glibc's atoi of a 32-bit long: held at LONG_MAX */
    long long n = 0;
    for (; *s >= '0' && *s <= '9'; ++s)
        if ((n = n * 10 + (*s - '0')) > INT_MAX) n = INT_MAX;
    return (long)n;
}
/* 0x5cc870 on two titles (ASCII; a CJK title stock compares by its pinyin): an empty title last; else their keys, a
 * number at the same place after the same bytes (case kept) by its value, else the first bytes' groups, then the
 * keys case aside */
static int title_less(const char *x, const char *y) {
    if (!*x || !*y) return *x && !*y;
    const char *a = title_key(x), *b = title_key(y);
    char da[12], db[12];
    int ia = title_run(a, da), ib = title_run(b, db);
    if (ia > 0 && ia == ib && !strncmp(a, b, (size_t)ia) && title_num(da) != title_num(db)) return title_num(da) < title_num(db);
    if (!(ia > 0 && ia == ib && !strncmp(a, b, (size_t)ia))) {
        int g = title_group((unsigned char)*a), h = title_group((unsigned char)*b);
        if (g != h) return g < h;
    }
    return strcasecmp(a, b) < 0;
}

struct rated { int id, stars, liked, first; char title[300]; };
static int rated_cmp(const void *pa, const void *pb) { /* most stars first, then the title order, then the library's */
    const struct rated *a = pa, *b = pb;
    if (a->stars != b->stars) return a->stars > b->stars ? -1 : 1;
    if (title_less(a->title, b->title)) return -1;
    if (title_less(b->title, a->title)) return 1;
    return a->first - b->first;
}

/* the catalogue online, as q2libd's song lines judge a server song away (docs/libd.md#songs-that-cannot-play, today's
 * catalogue.c path_unavailable): an app of servermeta's whose server is not down, and a link (link_state 1 or 2) */
static int plays_online(void) {
    sqlite3 *db;
    sqlite3_stmt *st = 0;
    int up = 0;
    if (sqlite3_open_v2(cat_path, &db, SQLITE_OPEN_READONLY, 0) == SQLITE_OK &&
        sqlite3_prepare_v2(db, "select distinct app from servermeta", -1, &st, 0) == SQLITE_OK)
        while (!up && sqlite3_step(st) == SQLITE_ROW) up = sqlite3_column_text(st, 0) && !server_down((const char *)sqlite3_column_text(st, 0));
    sqlite3_finalize(st);
    sqlite3_close(db);
    return up && link_state() != 0;
}
/* " away=1" for a played or rated line's song that cannot play now, else "": a server song with no offline copy while
 * the catalogue is not online, *online asked at the first such song of a listing (-1 not yet) */
static const char *song_away(int id, int *online) {
    char copy[300] = "";
    return id >= CAT_ID_BASE && !(copy_of(id, copy, sizeof copy) && *copy) && !(*online < 0 ? (*online = plays_online()) : *online)
               ? " away=1" : "";
}

/* rated stars=LO-HI, rated liked=1, rated albums (docs/platform/playback.md): albums 1, else the songs liked alone
 * (liked) of stars lo to hi */
static void rated_say(struct client *c, int lo, int hi, int liked, int albums) {
    struct rated *v = 0;
    size_t n = 0, cap = 0;
    int bad = 0, order = 0;
    char uri[700];
    snprintf(uri, sizeof uri, "file:%s?mode=ro", path(likes_rel));
    for (int server = 0; server < 2 && !bad; ++server) {
        sqlite3 *db = 0;
        sqlite3_stmt *st = 0;
        const char *file = server ? cat_path : db_path;
        if (access(file, R_OK) || sqlite3_open_v2(file, &db, SQLITE_OPEN_READONLY | SQLITE_OPEN_URI, 0) != SQLITE_OK) {
            sqlite3_close(db);
            continue;
        }
        int lk = 0;
        char *u = sqlite3_mprintf("attach %Q as lk", uri);
        lk = !access(path(likes_rel), R_OK) && sqlite3_exec(db, u, 0, 0, 0) == SQLITE_OK;
        sqlite3_free(u);
        /* a song's id, path, CUE start, title, liked, album, album artist, disc and track */
        u = sqlite3_mprintf("select id, fileurl, %s, ifnull(name, ''), %s, album, albumsonger, max(min(ifnull(cd_num, 0), 9999), 0),"
                            " max(min(ifnull(track, 0), 9999), 0) from %s order by id",
                            server ? "0" : "max(ifnull(time, 0), 0)", lk ? "exists (select 1 from lk.myfav f where f.fileurl = t.fileurl)" : "0",
                            server ? "servertable t" : "songtable t");
        int ok = sqlite3_prepare_v2(db, u, -1, &st, 0) == SQLITE_OK;
        if (!ok) { /* a table without stock's album artist, disc and CUE columns (a test's stand-in): none of them */
            sqlite3_free(u);
            u = sqlite3_mprintf("select id, fileurl, 0, ifnull(name, ''), %s, album, '', 0, max(min(ifnull(track, 0), 9999), 0) from %s"
                                " order by id", lk ? "exists (select 1 from lk.myfav f where f.fileurl = t.fileurl)" : "0",
                                server ? "servertable t" : "songtable t");
            ok = sqlite3_prepare_v2(db, u, -1, &st, 0) == SQLITE_OK;
        }
        if (ok)
            while (!bad && sqlite3_step(st) == SQLITE_ROW) {
                const char *p = (const char *)sqlite3_column_text(st, 1), *al = (const char *)sqlite3_column_text(st, 5);
                if (!p) continue;
                int stars = 0, like = 0, first = ++order;
                if (albums) { /* the album's key and hearts, its songs music alone (coverflow.c music_albums) */
                    if (!al || !*al || spoken(p)) continue;
                    unsigned key = album_key(al, (const char *)sqlite3_column_text(st, 6), p);
                    if (!(stars = table_kept(&rt[1], key))) continue;
                    like = (int)key; /* the album's key, to find its other songs by */
                    first = sqlite3_column_int(st, 7) * 10000 + sqlite3_column_int(st, 8);
                } else {
                    stars = rate_kept(listen_key_at(p, sqlite3_column_int(st, 2))), like = sqlite3_column_int(st, 4);
                    if (stars < lo || stars > hi || (liked && !like)) continue;
                }
                if (n == cap) {
                    struct rated *g = realloc(v, (cap = cap * 2 + 256) * sizeof *v);
                    if (!g) { bad = 1; break; }
                    v = g;
                }
                v[n].id = sqlite3_column_int(st, 0), v[n].stars = stars, v[n].liked = like, v[n].first = first;
                snprintf(v[n].title, sizeof v[n].title, "%s", albums ? al : (const char *)sqlite3_column_text(st, 3));
                ++n;
            }
        else bad = 1;
        sqlite3_free(u);
        sqlite3_finalize(st);
        sqlite3_close(db);
    }
    if (albums && !bad) { /* an album a row: its first song (the lowest disc, then track, then the library's order) */
        size_t m = 0;
        for (size_t i = 0; i < n; ++i) {
            size_t k = 0;
            while (k < m && v[k].liked != v[i].liked) ++k;
            if (k == m) v[m++] = v[i];
            else if (v[i].first < v[k].first) v[k].id = v[i].id, v[k].first = v[i].first;
        }
        n = m;
        for (size_t i = 0; i < n; ++i) v[i].first = (int)i; /* a tie of name: the order met */
    }
    if (!bad) qsort(v, n, sizeof *v, rated_cmp);
    int online = -1;
    for (size_t i = 0; !bad && i < n && c->fd >= 0; ++i)
        if (albums) client_say(c, "album first=%d hearts=%d", v[i].id, v[i].stars);
        else client_say(c, "rated id=%d stars=%d liked=%d%s", v[i].id, v[i].stars, v[i].liked, song_away(v[i].id, &online));
    free(v);
    if (c->fd >= 0) client_say(c, bad ? "err rated" : "ok");
}

/* plays [count=N]: today's Most Played (patch/library_lists.c most_played, mp_rank, docs/playd.md#most-played): the
 * library's music, card and server songs (an offline copy is counted as its server row), the PLAYS_TOP most played,
 * most plays first and among equal counts the most recently counted first, which is the table's order: a slot's score
 * plays * PLAYS_SLOTS + PLAYS_SLOTS - slot. Podcasts, Audiobooks and M4B files are not music (MUSIC_WHERE).
 * plays min N: the same order, every song with N plays or more and no cap (a slot each at most): Caller Ten's Deep cuts
 * (patch/game_callerten.c) leaves the songs played twice or more out of its contest. */
#define PLAYS_TOP 100
static void plays_say(struct client *c, int want, unsigned min) { /* want at most PLAYS_SLOTS; min 0 for any count */
    static unsigned short ix[2 * PLAYS_SLOTS]; /* the table's keys by hash, each its slot + 1 (library_lists.c plays_index) */
    static int idv[PLAYS_SLOTS];
    static unsigned score[PLAYS_SLOTS];
    int top = 0;
    plays_load();
    memset(ix, 0, sizeof ix);
    for (int j = 0; j < PLAYS_SLOTS; ++j) {
        unsigned h = plays[j].key;
        if (!h) continue; /* an empty slot: a key is never 0 */
        while (ix[h & (2 * PLAYS_SLOTS - 1)]) ++h;
        ix[h & (2 * PLAYS_SLOTS - 1)] = (unsigned short)(j + 1);
    }
    for (int server = 0; server < 2; ++server) {
        sqlite3 *db;
        sqlite3_stmt *st = 0;
        if (sqlite3_open_v2(server ? cat_path : db_path, &db, SQLITE_OPEN_READONLY, 0) == SQLITE_OK &&
            (sqlite3_prepare_v2(db, server ? "select id, fileurl, 0 from servertable order by id"
                                           : "select id, fileurl, max(ifnull(time, 0), 0) from songtable order by id", -1, &st, 0) == SQLITE_OK ||
             (!server && sqlite3_prepare_v2(db, "select id, fileurl, 0 from songtable order by id", -1, &st, 0) == SQLITE_OK)))
            while (sqlite3_step(st) == SQLITE_ROW) {
                const char *p = (const char *)sqlite3_column_text(st, 1);
                if (!p || spoken(p)) continue;
                unsigned key = listen_key_at(p, sqlite3_column_int(st, 2)), s = 0;
                for (unsigned h = key; ix[h & (2 * PLAYS_SLOTS - 1)]; ++h) {
                    int j = ix[h & (2 * PLAYS_SLOTS - 1)] - 1;
                    if (plays[j].key == key) { s = plays[j].n >= min ? plays[j].n * PLAYS_SLOTS + PLAYS_SLOTS - (unsigned)j : 0; break; }
                }
                if (!s || (top == want && score[top - 1] >= s)) continue;
                int at = top < want ? top++ : want - 1;
                for (; at > 0 && score[at - 1] < s; --at) score[at] = score[at - 1], idv[at] = idv[at - 1];
                score[at] = s, idv[at] = sqlite3_column_int(st, 0);
            }
        sqlite3_finalize(st);
        sqlite3_close(db);
    }
    int online = -1; /* the catalogue's, asked at the first server song with no copy */
    for (int i = 0; i < top && c->fd >= 0; ++i)
        client_say(c, "played id=%d plays=%u%s", idv[i], (score[i] - 1) / PLAYS_SLOTS, song_away(idv[i], &online));
    if (c->fd >= 0) client_say(c, "ok");
}

/* queue list FROM N: the places FROM to FROM+N-1 in play order (a shuffle's: the songs it played before the cursor).
 * Where the queue's end starts it again in order (ended_inner: Repeat All, or stock's Shuffle over a queue loaded in
 * order), the list goes on past the last place with the first to the one playing, again=1, as today's Up Next lists
 * them under Repeat All (playback.c plain_upcoming); a shuffle's next pass is drawn only at the end, so none. */
static void upnext_list(struct client *c, int from, int n) {
    int lap = (pm.mode == 3 || pm.mode == 2) && !q.shuffle && q.n ? q.at + 1 : 0;
    char name[800];
    field(name, sizeof name, qsrc.name, 1);
    client_say(c, "queue at=%d total=%d next=%d wrap=%d from=%s%s%s", q.n ? q.at : 0, q.n, pn_now(), lap > 0, qsrc.kind,
               *qsrc.kind ? ":" : "", name);
    for (int i = from; i < from + n && i < q.n + lap; ++i) {
        int id = q.ids[q.order[i < q.n ? i : i - q.n]];
        char p[3 * 1024] = "";
        if (pq_path(id)) field(p, sizeof p, pq_path(id), 1); /* a song queued by its path: id 0 and the path */
        client_say(c, "song pos=%d id=%d%s%s%s", i < q.n ? i : i - q.n, shown_id(id), *p ? " path=" : "", p, i < q.n ? "" : " again=1");
    }
    client_say(c, "ok");
}

/* the word after key (a field "key=WORD") among s's space-separated fields into out ("" with none, or too long) */
static const char *word_field(const char *s, const char *key, char *out, size_t room) {
    size_t kl = strlen(key);
    *out = 0;
    for (; *s; s += strcspn(s, " ")) {
        while (*s == ' ') ++s;
        size_t len = strcspn(s, " ");
        if (len > kl && !strncmp(s, key, kl) && len - kl < room) memcpy(out, s + kl, len - kl), out[len - kl] = 0;
    }
    return out;
}

/* play's fields after N: from=KIND:NAME into the client's, until its ids are read (KIND 1 to 15 of a-z, NAME
 * percent-encoded, possibly empty; a bare from= names none); a field this service does not know passed over. -1 for a
 * from= of another shape. */
static int play_fields(struct client *c, const char *s) {
    *c->kind = *c->name = 0;
    while (*s) {
        while (*s == ' ') ++s;
        size_t len = strcspn(s, " ");
        if (len > 5 && !strncmp(s, "from=", 5)) {
            size_t k = strspn(s + 5, "abcdefghijklmnopqrstuvwxyz");
            if (!k || k >= sizeof c->kind || k + 5 >= len || s[5 + k] != ':') return -1;
            memcpy(c->kind, s + 5, k), c->kind[k] = 0;
            unfield(c->name, sizeof c->name, s + 6 + k, len - 6 - k);
        }
        s += len;
    }
    return 0;
}

/* One Q2PLAY/1 line (docs/platform/playback.md). */
static void client_line(struct client *c, char *line) {
    if (!c->hello) {
        if (strcmp(line, "Q2PLAY/1")) { client_say(c, "err version"); close(c->fd), c->fd = -1; return; }
        char who[100];
        if (!q2perm_allowed(c->fd, path("/etc/passwd"), path("/etc/group"), "playback", who, sizeof who)) {
            logf_("refused %s: no playback permission", who); /* docs/platform/packages.md#users-and-groups */
            client_say(c, "err permission");
            close(c->fd), c->fd = -1;
            return;
        }
        c->hello = 1, c->uid = q2perm_peer_uid(c->fd);
        client_say(c, "Q2PLAY/1 ok");
        return;
    }
    if (c->want_paths) { /* a play paths' songs, one a line */
        c->paths[c->got_paths++] = path_word(line, strlen(line)); /* 0 for a line that is no word: the play is refused */
        if (c->got_paths < c->want_paths) return;
        int whole = 1, r;
        for (int i = 0; i < c->got_paths; ++i) whole &= c->paths[i] != 0;
        r = whole ? play_paths(c->paths, c->got_paths, c->a, c->b, c->app) : -1;
        for (int i = 0; i < c->got_paths; ++i) free(c->paths[i]);
        free(c->paths), c->paths = 0, c->want_paths = c->got_paths = 0;
        if (!r) memcpy(qsrc.kind, c->kind, sizeof qsrc.kind), memcpy(qsrc.name, c->name, sizeof qsrc.name);
        client_say(c, !r ? "ok" : r == NO_OUTPUT ? "err nooutput" : "err play");
        return;
    }
    if (c->want_ids) { /* a play's ids, one a line */
        pending_ids[c->got_ids++] = atoi(line);
        if (c->got_ids == c->want_ids) {
            char verb[48];
            snprintf(verb, sizeof verb, "play %d %d %d", c->a, c->b, c->want_ids);
            int r = c->queue ? enqueue_ids(c->queue == 1, pending_ids, c->want_ids) : command(verb, pending_ids, c->want_ids);
            c->want_ids = 0;
            if (!r && !c->queue) memcpy(qsrc.kind, c->kind, sizeof qsrc.kind), memcpy(qsrc.name, c->name, sizeof qsrc.name);
            client_say(c, !r ? "ok" : c->queue ? "err queue" : r == NO_OUTPUT ? "err nooutput" : "err play");
        }
        return;
    }
    int a, b, n;
    char where[8];
    int end = 0;
    if (sscanf(line, "play paths %d %d %d%n", &a, &b, &n, &end) == 3) { /* then N card paths, one a line */
        char app[16];
        if (n <= 0 || n > QUEUE_MAX || a < 0 || a >= n || play_fields(c, line + end) ||
            caller_app(c->uid, word_field(line + end, "app=", app, sizeof app), c->app, sizeof c->app) ||
            !(c->paths = calloc((size_t)n, sizeof *c->paths))) {
            client_say(c, "err play");
            return;
        }
        c->want_paths = n, c->got_paths = 0, c->a = a, c->b = b;
        return;
    }
    if (!strncmp(line, "play folder ", 12)) { /* play folder SONG [order=name] [app=ID] [from=KIND:NAME] */
        char song[1024], app[16], order[8], mine[16];
        int k = (int)strcspn(line + 12, " "), r = -1;
        char *dec = path_word(line + 12, (size_t)k); /* one percent-encoded word, decoded before the rule is put to it */
        const char *rest = line + 12 + k;
        if (dec && strlen(dec) < sizeof song && !play_fields(c, rest) &&
            !caller_app(c->uid, word_field(rest, "app=", app, sizeof app), mine, sizeof mine)) {
            snprintf(song, sizeof song, "%s", dec);
            r = play_folder(song, !strcmp(word_field(rest, "order=", order, sizeof order), "name"), mine);
        }
        free(dec);
        if (!r) memcpy(qsrc.kind, c->kind, sizeof qsrc.kind), memcpy(qsrc.name, c->name, sizeof qsrc.name);
        client_say(c, !r ? "ok" : r == NO_OUTPUT ? "err nooutput" : "err play");
        return;
    }
    if (sscanf(line, "play %d %d %d%n", &a, &b, &n, &end) == 3) {
        if (n <= 0 || n > QUEUE_MAX || a < 0 || a >= n || play_fields(c, line + end)) { client_say(c, "err play"); return; }
        c->want_ids = n, c->got_ids = 0, c->a = a, c->b = b, c->queue = 0;
        return;
    }
    if (sscanf(line, "queue drop %d%n", &a, &n) == 1 && !line[n]) {
        client_say(c, queue_drop(a) ? "err %s" : "ok", line);
        return;
    }
    if (sscanf(line, "queue list %d %d%n", &a, &b, &n) == 2 && !line[n]) { /* Up Next's listing */
        if (!upnext_ok() || a < 0 || b < 1 || b > UPNEXT_MAX) client_say(c, "err %s", line);
        else upnext_list(c, a, b);
        return;
    }
    if (sscanf(line, "queue move %d %d%n", &a, &b, &n) == 2 && !line[n]) {
        client_say(c, upnext_move(a, b) ? "err %s" : "ok", line);
        return;
    }
    if (sscanf(line, "queue remove %d%n", &a, &n) == 1 && !line[n]) {
        client_say(c, upnext_remove(a) ? "err %s" : "ok", line);
        return;
    }
    if (sscanf(line, "queue play %d%n", &a, &n) == 1 && !line[n]) {
        int r = upnext_play(a);
        client_say(c, r == NO_OUTPUT ? "err nooutput" : r ? "err %s" : "ok", line);
        return;
    }
    if (!strcmp(line, "queue clear")) {
        client_say(c, upnext_clear() ? "err %s" : "ok", line);
        return;
    }
    if (sscanf(line, "queue %7s %d%n", where, &a, &n) == 2 && !line[n] && (!strcmp(where, "next") || !strcmp(where, "last")) &&
        a > 0 && a <= QUEUE_MAX) {
        c->want_ids = a, c->got_ids = 0, c->queue = where[0] == 'n' ? 1 : 2;
        return;
    }
    if (!strcmp(line, "caps")) { /* Vamp API 1's capability words (docs/platform/README.md#capabilities) */
        client_say(c, "caps play toggle pause resume next previous seek scan volume stop now watch source focus output rating rate like album click eq queue mode speed retry ab plays rated queue-list queue-move queue-remove queue-play queue-clear eq-state eq-mode eq-band eq-preamp eq-balance eq-3eq eq-reset eq-preset plays-min source-song play-paths play-folder");
    } else if (!strcmp(line, "retry")) {
        client_say(c, stream_retry() ? "err retry" : "ok");
    } else if (!strncmp(line, "source ", 7)) {
        int r = source_take((int)(c - cl), line + 7);
        client_say(c, r == NO_OUTPUT ? "err nooutput" : r ? "err source" : "ok");
    } else if (!strcmp(line, "focus")) {
        client_say(c, "focus source=%d held=%d", src.on, src.on && src.holder == (int)(c - cl));
    } else if (!strcmp(line, "focus release")) {
        client_say(c, source_release((int)(c - cl)) ? "err focus release" : "ok");
    } else if (!strcmp(line, "now")) {
        char text[2600];
        now_text(text, sizeof text, " ", 1);
        client_say(c, "now %s", text);
    } else if (!strcmp(line, "plays") || (sscanf(line, "plays count=%d%n", &a, &n) == 1 && !line[n] && isdigit((unsigned char)line[12]))) {
        if (line[5] && (a < 1 || a > PLAYS_TOP)) client_say(c, "err %s", line);
        else plays_say(c, line[5] ? a : PLAYS_TOP, 0);
    } else if (!strncmp(line, "plays min ", 10)) { /* every song played at least N times */
        if (sscanf(line, "plays min %d%n", &a, &n) == 1 && !line[n] && isdigit((unsigned char)line[10]) && a >= 1)
            plays_say(c, PLAYS_SLOTS, (unsigned)a);
        else client_say(c, "err %s", line);
    } else if (!strncmp(line, "rated ", 6)) { /* the Ratings lists */
        if (!strcmp(line + 6, "albums")) rated_say(c, 0, 0, 0, 1);
        else if (!strcmp(line + 6, "liked=1")) rated_say(c, 0, 5, 1, 0);
        else if (!strncmp(line + 6, "stars=", 6) && strlen(line) == 15 && line[13] == '-' && line[12] >= '1' && line[12] <= line[14] && line[14] <= '5')
            rated_say(c, line[12] - '0', line[14] - '0', 0, 0); /* stars=LO-HI, 1 <= LO <= HI <= 5 */
        else client_say(c, "err %s", line);
    } else if (sscanf(line, "rating %d%n", &a, &n) == 1 && !line[n]) { /* the stars and like of song a, 0 the one playing */
        char p[1100];
        int cue;
        if (!id_path(a, p, sizeof p, &cue)) client_say(c, "err rating");
        else client_say(c, "rating id=%d stars=%d liked=%d", a ? a : playing_id(), rate_kept(listen_key_at(p, cue)), path_liked(p));
    } else if (sscanf(line, "rate %d %d%n", &a, &b, &n) == 2 && !line[n]) {
        char p[1100];
        int cue;
        client_say(c, !id_path(b, p, sizeof p, &cue) || rate_path(p, cue, a) ? "err rate" : "ok");
    } else if (sscanf(line, "like %d %d%n", &a, &b, &n) == 2 && !line[n]) {
        char p[1100];
        int cue; /* a like is the file's: stock's myfav keeps a song by its fileurl */
        client_say(c, (a != 0 && a != 1) || !id_path(b, p, sizeof p, &cue) || like_path(p, a) ? "err like" : "ok");
    } else if (sscanf(line, "album %d %d%n", &a, &b, &n) == 2 && !line[n]) {
        client_say(c, album_cmd(a, b) ? "err album" : "ok");
    } else if (!strcmp(line, "click wheel") || !strcmp(line, "click button") || !strcmp(line, "click beep")) {
        /* the Clicker's click mixed into what the player plays (clicker.c's {mcl-click\KIND}, docs/playd.md#key-tone):
         * the queue's song or a source's, which plays through the same q2player */
        if (player < 0) client_say(c, "err click");
        else player_send("mcl-click", line + 6), client_say(c, "ok");
    } else if (sscanf(line, "mode %d %d%n", &a, &b, &n) == 2 && !line[n]) { /* the FIFO's mode */
        client_say(c, set_mode(a, b) ? "err %s" : "ok", line);
    } else if (!strcmp(line, "speed")) { /* the song playing's: 0 to 3, and whether its folder keeps it */
        char folder[SPEED_FOLDER];
        client_say(c, "speed mode=%d folder=%d", q.loaded ? sp.mode : 0, q.loaded && speed_folder(q.file, folder));
    } else if (sscanf(line, "speed %d%n", &a, &n) == 1 && !line[n]) {
        client_say(c, speed_set(a) ? "err %s" : "ok", line);
    } else if (!strcmp(line, "eq state")) {
        eq_state_say(c);
    } else if (!strncmp(line, "eq band ", 8)) {
        client_say(c, eq_band(line + 8) ? "err %s" : "ok", line);
    } else if (!strncmp(line, "eq preamp ", 10) || !strncmp(line, "eq balance ", 11)) {
        client_say(c, eq_level(line[3] == 'p' ? "preamp" : "balance", strchr(line + 3, ' ') + 1) ? "err %s" : "ok", line);
    } else if (!strncmp(line, "eq 3eq ", 7)) {
        client_say(c, eq_3eq(line + 7) ? "err %s" : "ok", line);
    } else if (!strncmp(line, "eq mode ", 8)) {
        client_say(c, eq_set_mode(line + 8) ? "err %s" : "ok", line);
    } else if (!strcmp(line, "eq reset")) {
        client_say(c, eq_reset() ? "err %s" : "ok", line);
    } else if (!strncmp(line, "eq preset ", 10)) {
        eq_preset(c, line);
    } else if (!strcmp(line, "eq")) {
        int m = eq_mode();
        client_say(c, "eq on=%d mode=%s", m != EQ_OFF, m == EQ_PEQ ? "peq" : m == EQ_3 ? "3eq" : "off");
    } else if (!strcmp(line, "eq on") || !strcmp(line, "eq off")) {
        client_say(c, eq_switch(line[4] == 'n') ? "err %s" : "ok", line);
    } else if (!strcmp(line, "watch")) {
        c->watch = 1;
        client_say(c, "ok");
    } else if (!strcmp(line, "output")) {
        client_say(c, "output %s", !way ? "dac" : soft ? "bluetooth soft" : "bluetooth");
    } else {
        int r = command(line, 0, 0);
        client_say(c, r == NO_OUTPUT ? "err nooutput" : r ? "err %s" : "ok", line);
    }
}

static void client_read(struct client *c) {
    ssize_t got = recv(c->fd, c->in + c->n, sizeof c->in - 1 - c->n, 0);
    if (got <= 0) { close(c->fd), c->fd = -1; return; }
    c->n += (size_t)got;
    char *p = c->in, *nl;
    while (c->fd >= 0 && (nl = memchr(p, '\n', c->n - (size_t)(p - c->in)))) {
        *nl = 0;
        if (nl > p && nl[-1] == '\r') nl[-1] = 0;
        client_line(c, p);
        p = nl + 1;
    }
    if (c->fd < 0) return;
    c->n -= (size_t)(p - c->in);
    memmove(c->in, p, c->n);
    if (c->n >= sizeof c->in - 1) { client_say(c, "err line too long"); close(c->fd), c->fd = -1; }
}

/* ---- AirPlay's tap, the host's half (docs/playd.md#airplay) ----
 * The q2-airplay app makes /tmp/q2cast (a cast_tap, patch/peq.h) and beats it; q2player's DSP chain (player/dsp.c)
 * writes what plays into it while the beat is fresh, and keeps the Q2's own output silent while `volume` is 0 or
 * more. On today's Vamp demo writes the rest (patch/airplay.c airplay_poll); here q2playd does: the player's status,
 * Max Volume and the volume (the speaker's while one plays, else -1) and its beat, every CAST_BEAT_MS; the playing
 * song's tags to /tmp/q2cast.track once a song; and the volume's swap, the earphones' level kept while a speaker
 * plays and given back after. The layout is peq.h's, mirrored as the app mirrors it (test/playd.py compares them). */
#define CAST_MAGIC 0x31544351u /* "QCT1" */
#define CAST_RING 262144
#define CAST_CLOCK(ns) ((unsigned)((unsigned long long)(ns) >> 20)) /* 1.048576 ms ticks */
#define CAST_STALE 1430                                             /* 1.5 s of ticks: the host lets go first */
#define CAST_BEAT_MS 250
#define CAST_LOOK_MS 1000 /* the file looked for this often until the app makes it */
#define AIR_VOLUME 35     /* a speaker's level when the app gives none and Q2POD AIRVOL is not set */
enum { CAST_OFF, CAST_CONNECTING, CAST_ON };
typedef struct {
    unsigned magic, size;
    unsigned want; /* the app's: its CAST_CLOCK while it reads */
    int mute, state, pos_ms;
    unsigned pos_id, pos_at;
    int pos_run;
    char speaker[64];
    unsigned seq, id; /* the player's */
    int pts_ms;
    unsigned jumps, jump_seq;
    int dsd, spk; /* spk: the app's, the speaker's own level */
    long long stamp;
    unsigned beat;      /* the host's: bumped each pass */
    int status;         /* 1 stopped, 2 playing, 3 paused */
    int volume, maxvol; /* the speaker's level while one plays, else -1; Max Volume */
    unsigned track;     /* /tmp/q2cast.track's writes */
    unsigned spk_seq;   /* the app's, bumped with each spk */
    short ring[CAST_RING][2];
} cast_tap;
_Static_assert(__builtin_offsetof(cast_tap, stamp) == 128 && __builtin_offsetof(cast_tap, ring) == 160, "peq.h's cast_tap layout");

static struct { cast_tap *t; unsigned long long look, beat_at; unsigned spk_seq; char song[1300]; int len; } air;
/* Now Playing More's AirPlay row (patch/airplay.c airplay_more): the speaker's name once one plays (the volume swapped
 * to it) and the app names it, else "" and the row says AirPlay */
static const char *air_speaker_name(void) {
    static char name[sizeof air.t->speaker + 1];
    if (!air_vol.on || !air.t) return "";
    memcpy(name, air.t->speaker, sizeof air.t->speaker), name[sizeof air.t->speaker] = 0;
    return name;
}

static unsigned long long mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000000000ull + (unsigned long long)ts.tv_nsec;
}

static void air_map(void) {
    unsigned long long t = now_ms();
    if (air.t || t - air.look < CAST_LOOK_MS) return;
    air.look = t;
    int fd = open(path("/tmp/q2cast"), O_RDWR | O_CLOEXEC);
    if (fd < 0) return;
    unsigned head[2] = {0, 0}; /* the app's, whole before it renames it in */
    void *p = MAP_FAILED;
    if (read(fd, head, sizeof head) == sizeof head && head[0] == CAST_MAGIC && head[1] == sizeof(cast_tap))
        p = mmap(0, sizeof(cast_tap), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (p != MAP_FAILED) air.t = p, logf_("the AirPlay app's tap mapped");
}

/* the app's state while it beats; CAST_OFF once it stopped */
static int air_state(void) {
    return air.t && CAST_CLOCK(mono_ns()) - air.t->want < CAST_STALE ? air.t->state : CAST_OFF;
}

/* the speaker's level: its own, as the app said, else the one it last had (Q2POD AIRVOL) */
static int air_speaker(void) {
    char *c = read_all(path("/mnt/data/config.ini"));
    int saved = c ? ini_get(c, "Q2POD", "AIRVOL", AIR_VOLUME) : AIR_VOLUME;
    free(c);
    air.spk_seq = air.t ? air.t->spk_seq : 0;
    if (air.t && air.t->spk_seq && air.t->spk >= 0 && air.t->spk <= 100) return air.t->spk;
    return saved >= 0 && saved <= 100 ? saved : AIR_VOLUME;
}

/* a speaker starting: the earphones' level and Max Volume kept (the level saved), the limit lifted (it is the
 * earphones'), the speaker's taken up and the DAC left alone (q2player silences the Q2); stopping: the speaker's
 * saved as AIRVOL and the earphones' back, set on the DAC and saved */
static void air_swap(int on) {
    if (on) {
        air_vol.local = q.volume, air_vol.limit = max_volume, lim.pulled = 0; /* a pulled level saved is the owner's */
        ini_set("PLAYSET", way ? "BT_VOLUME" : "VOLUME", q.volume); /* the output's own level (volume_save) */
        air_vol.on = 1, max_volume = 100;
        q.volume = air_speaker();
    } else {
        ini_set("Q2POD", "AIRVOL", q.volume);
        air_vol.on = 0, max_volume = air_vol.limit;
        q.volume = air_vol.local > max_volume ? max_volume : air_vol.local;
        volume_apply();
        ini_set("PLAYSET", way ? "BT_VOLUME" : "VOLUME", q.volume);
        lim.pulled = 0;
        btlim_pull(); /* a headset's limit again, after the level is saved (bt_vol_limit.c's next look) */
    }
    volume_dirty_at = 0, ++q.seq;
}

/* "key=value" lines of the playing song for the app (the speaker's now-playing), written beside and renamed */
static void air_track(void) {
    char id[1300];
    snprintf(id, sizeof id, "%s\n%s", q.file, q.title);
    if (!q.loaded || (!strcmp(id, air.song) && q.len_s == air.len)) return;
    char tmp[340], v[4][800];
    const char *src[4] = {q.file, q.title, q.artist, q.album};
    for (int i = 0; i < 4; ++i) field(v[i], sizeof v[i], src[i], 0); /* line ends made spaces */
    snprintf(tmp, sizeof tmp, "%s.q2playd", path("/tmp/q2cast.track"));
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "path=%s\ntitle=%s\nartist=%s\nalbum=%s\nlength=%d\n", v[0], v[1], v[2], v[3], q.len_s);
    if (fclose(f) || rename(tmp, path("/tmp/q2cast.track"))) { unlink(tmp); return; }
    snprintf(air.song, sizeof air.song, "%s", id), air.len = q.len_s;
    ++air.t->track;
}

/* each pass of the loop, at most every CAST_BEAT_MS */
static void air_poll(void) {
    unsigned long long t = now_ms();
    if (t - air.beat_at < CAST_BEAT_MS) return;
    air.beat_at = t;
    air_map();
    int s = air_state();
    if (air.t) {
        air.t->status = q.state == PLAYING ? 2 : q.state == PAUSED ? 3 : 1;
        air.t->volume = air_vol.on ? q.volume : -1; /* the speaker's once it plays, never the earphones' */
        air.t->maxvol = max_volume;
        __atomic_thread_fence(__ATOMIC_RELEASE);
        ++air.t->beat;
        if (s != CAST_OFF) air_track();
    }
    if ((s == CAST_ON) != air_vol.on) air_swap(s == CAST_ON);
    else if (air_vol.on && air.t->spk_seq != air.spk_seq) q.volume = air_speaker(), ++q.seq; /* reconnected: the speaker's again */
}

/* ---- setup ---- */

/* A socket at where: with perm, Vamp API 1's, 0660 and perm's group (perm/q2perm.h q2perm_bind); else 0600, owner's
 * alone from its bind (q2perm_bind_private) */
static int listen_unix(const char *where, int type, int backlog, const char *perm) {
    unlink(where);
    int fd = socket(AF_UNIX, type | SOCK_CLOEXEC, 0);
    if (fd < 0 || (perm ? q2perm_bind(fd, where, path("/etc/group"), perm) : q2perm_bind_private(fd, where)) ||
        (type == SOCK_STREAM && listen(fd, backlog))) {
        logf_("%s: %s", where, strerror(errno));
        if (fd >= 0) close(fd);
        return -1;
    }
    if (!perm) chmod(where, 0600);
    return fd;
}

static volatile sig_atomic_t stopping;
static void on_term(int s) { (void)s, stopping = 1; }

/* ---- an app's sleep timer (docs/playd.md#an-apps-sleep-timer) ----
 * Today's Vamp's (addon.c sleep_read, sleep_check; docs/internals.md, "Sleep timers"): an app's /tmp/q2-<id>.sleep,
 * written whole, holds "until <time>" (seconds since 1970, at most SLEEP_MAX_S away) or "end" (the song playing ends).
 * q2playd keeps the timer, so it pauses what plays (the `pause` verb: the queue or a source) once the app has stopped
 * too. A time is kept as the time left on the boot clock, which counts a suspend and does not move when the clock is
 * set; one passed by SLEEP_LATE_S or more (slept through) is let go. "end" pauses when a song ends by itself, the next
 * one started and paused at its start. Stopped for SLEEP_STOP_MS, nothing loaded, or a source playing lets it go.
 * Done or let go, the file is removed, the app's sign that no timer runs; the app removes it to cancel. One timer:
 * the latest asked, any app's, another's file removed. ponytail: Next pressed in a song's last SLEEP_END_S seconds
 * does not count as its end (today's does, by the position it last saw); following the position at each Next would. */
#define SLEEP_MAX_S (7 * 24 * 3600)
#define SLEEP_LATE_S 60
#define SLEEP_STOP_MS 3000
#define SLEEP_APPS 16
static struct {
    struct { char id[64]; unsigned hash; } seen[SLEEP_APPS]; /* each file as last read */
    char owner[64];                                          /* the app whose timer runs; "" none */
    long long at;                                            /* the boot clock's second to pause at; 0 none */
    int end;
    unsigned long long stopped, looked;
} sl;

static long long boot_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_BOOTTIME, &t);
    return (long long)t.tv_sec;
}
static void sleep_rel(char *out, size_t room, const char *id) { snprintf(out, room, "/tmp/q2-%s.sleep", id); }
static void sleep_done(void) {
    char rel[100];
    if (*sl.owner) sleep_rel(rel, sizeof rel, sl.owner), unlink(path(rel));
    for (int i = 0; i < SLEEP_APPS; ++i)
        if (!strcmp(sl.seen[i].id, sl.owner)) sl.seen[i].hash = 0;
    *sl.owner = 0, sl.at = 0, sl.end = 0, sl.stopped = 0;
}
static void sleep_pause(const char *why) {
    logf_("an app's sleep timer (%s): %s", sl.owner, why);
    command("pause", 0, 0);
}

/* a request read from app id's file (its text, NUL-ended) */
static void sleep_take(const char *id, const char *req) {
    if (*sl.owner && strcmp(sl.owner, id)) sleep_done(); /* another app's timer gives way, its file removed */
    snprintf(sl.owner, sizeof sl.owner, "%s", id), sl.at = 0, sl.end = 0, sl.stopped = 0;
    if (!strncmp(req, "end", 3)) {
        sl.end = q.loaded && q.state != STOPPED && !src.on; /* the queue's song, playing or paused */
        if (!sl.end) sleep_done();
    } else if (!strncmp(req, "until ", 6)) {
        long long at = 0, now = (long long)time(0);
        const char *c = req + 6;
        for (; *c >= '0' && *c <= '9' && c < req + 6 + 11; ++c) at = at * 10 + (*c - '0');
        if (c == req + 6 || (*c && *c != '\n') || at - now > SLEEP_MAX_S) return sleep_done(); /* not a time this app could mean */
        if (at <= now) { /* due; passed by SLEEP_LATE_S, a stale file: let go */
            if (now - at < SLEEP_LATE_S) sleep_pause("due");
            return sleep_done();
        }
        sl.at = boot_s() + (at - now);
    } else
        sleep_done();
}

/* each time round, at most every 250 ms: the files read, a timer due paused, an end waited for let go when nothing
 * plays */
static void sleep_poll(unsigned long long t) {
    if (t < sl.looked + 250) return;
    sl.looked = t;
    DIR *d = opendir(path("/tmp"));
    int owner_there = 0, there[SLEEP_APPS] = {0};
    for (struct dirent *e; d && (e = readdir(d));) {
        size_t n = strlen(e->d_name);
        if (n <= 9 || n - 9 >= sizeof sl.owner || strncmp(e->d_name, "q2-", 3) || strcmp(e->d_name + n - 6, ".sleep")) continue;
        char id[64], rel[100], b[64] = "";
        memcpy(id, e->d_name + 3, n - 9), id[n - 9] = 0;
        sleep_rel(rel, sizeof rel, id);
        if (access(path(rel), F_OK)) continue; /* listed, but removed since (by sleep_done, a moment ago) */
        read_small(path(rel), b, sizeof b);
        unsigned h = 2166136261u;
        for (const char *c = b; *c; ++c) h = (h ^ (unsigned char)*c) * 16777619u;
        h |= 1;
        int slot = -1, free_slot = -1;
        for (int i = 0; i < SLEEP_APPS; ++i)
            if (!strcmp(sl.seen[i].id, id)) slot = i;
            else if (!sl.seen[i].hash && free_slot < 0) free_slot = i;
        if (slot < 0 && (slot = free_slot) < 0) continue;
        there[slot] = 1;
        if (!strcmp(id, sl.owner)) owner_there = 1;
        if (sl.seen[slot].hash == h && !strcmp(sl.seen[slot].id, id)) continue;
        snprintf(sl.seen[slot].id, sizeof sl.seen[slot].id, "%s", id), sl.seen[slot].hash = h;
        sleep_take(id, b);
        if (!strcmp(id, sl.owner)) owner_there = 1;
    }
    if (d) closedir(d);
    for (int i = 0; i < SLEEP_APPS; ++i)
        if (!there[i]) sl.seen[i].hash = 0; /* gone: the same request again is a new one */
    if (*sl.owner && !owner_there) { /* the app cancelled its own */
        *sl.owner = 0, sl.at = 0, sl.end = 0;
        return;
    }
    if (sl.at) {
        long long late = boot_s() - sl.at;
        if (late >= SLEEP_LATE_S) sleep_done(); /* the Q2 slept through it */
        else if (late >= 0) sleep_pause("its time"), sleep_done();
    } else if (sl.end) {
        if (src.on) return sleep_done(); /* another player: nothing to wait for */
        if (q.state == STOPPED || !q.loaded) {
            if (!sl.stopped) sl.stopped = t | 1;
            if (t >= sl.stopped + SLEEP_STOP_MS) sleep_done();
        } else
            sl.stopped = 0;
    }
}

/* a song's end (ended_at): with "end" waiting, the next song, started, waits paused at its start */
static void sleep_ended(int error) {
    if (!sl.end || error || src.on) return;
    if (q.state == PLAYING) sleep_pause("the song ended");
    sleep_done();
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--root") && i + 1 < argc) snprintf(root, sizeof root, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--db") && i + 1 < argc) snprintf(db_path, sizeof db_path, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--catalogue") && i + 1 < argc) snprintf(cat_path, sizeof cat_path, "%s", argv[++i]);
        else return fprintf(stderr, "usage: q2playd [--root DIR] [--db FILE] [--catalogue FILE]\n"), 2;
    }
    if (!*db_path) snprintf(db_path, sizeof db_path, "%s/mnt/data/database.db", root);
    if (!*cat_path) snprintf(cat_path, sizeof cat_path, "%s/mnt/mmc/.vamp/catalogue.db", root);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, on_term);
    signal(SIGINT, on_term);
    for (int i = 0; i < CLIENTS; ++i) cl[i].fd = -1;
    listen_fd = listen_unix(path(sock_rel), SOCK_STREAM, 1, 0);
    push_fd = listen_unix(path(push_rel), SOCK_DGRAM, 0, 0);
    mkdir(path("/run/vamp"), 0755);
    api_fd = listen_unix(path(api_rel), SOCK_STREAM, CLIENTS, "playback"); /* 0660, the playback group's */
    unlink(path(pcm_rel));
    if (mkfifo(path(pcm_rel), 0660)) logf_("%s: %s", path(pcm_rel), strerror(errno));
    q2perm_socket(path(pcm_rel), path("/etc/group"), "playback"); /* written by a holder with the playback permission */
    unlink(path(cmdq_rel));
    if (mkfifo(path(cmdq_rel), 0600)) logf_("%s: %s", path(cmdq_rel), strerror(errno));
    cmdq_fd = open(path(cmdq_rel), O_RDWR | O_NONBLOCK | O_CLOEXEC); /* RDWR: never an EOF when a writer leaves */
    if (listen_fd < 0) return 1;
    volume_load();
    eq_boot();
    likes_sync();
    memory_restore();
    now_write();
    dac_volume();
    unsigned long long polled = 0;
    while (!stopping) {
        struct pollfd p[5 + CLIENTS];
        int n = 0;
        p[n++] = (struct pollfd){.fd = player >= 0 ? -1 : listen_fd, .events = POLLIN};
        p[n++] = (struct pollfd){.fd = player, .events = POLLIN};
        p[n++] = (struct pollfd){.fd = push_fd, .events = POLLIN};
        p[n++] = (struct pollfd){.fd = cmdq_fd, .events = POLLIN};
        p[n++] = (struct pollfd){.fd = api_fd, .events = POLLIN};
        for (int i = 0; i < CLIENTS; ++i) p[n++] = (struct pollfd){.fd = cl[i].fd, .events = POLLIN};
        unsigned long long t = now_ms();
        int wait = -1;
        if (q.loaded) wait = (int)(polled + POLL_MS > t ? polled + POLL_MS - t : 0);
        if (q.seq != now_written_seq) {
            int w = (int)(now_written_at + NOW_EVERY_MS > t ? now_written_at + NOW_EVERY_MS - t : 0);
            if (wait < 0 || w < wait) wait = w;
        }
        if (volume_dirty_at) {
            int w = (int)(volume_dirty_at + VOLUME_SAVE_MS > t ? volume_dirty_at + VOLUME_SAVE_MS - t : 0);
            if (wait < 0 || w < wait) wait = w;
        }
        if ((cp.on || mq.on) && (wait < 0 || wait > 200)) wait = 200;
        if (sk.dir) { /* the scan's next cycle */
            int w = (int)(sk.due > t ? sk.due - t : 0);
            if (wait < 0 || w < wait) wait = w;
        }
        if (rc.on) wait = 0; /* the ratings' copy: a page each time round */
        int beat = air.t ? CAST_BEAT_MS : CAST_LOOK_MS; /* AirPlay's tap: its beat, or the look for it */
        if (wait < 0 || wait > beat) wait = beat;
        if (poll(p, (nfds_t)n, wait) < 0 && errno != EINTR) break;
        catplay_poll();
        m3u_poll();
        words_poll();
        settings_poll();
        sleep_poll(now_ms());
        appq_poll(now_ms());
        find_poll();
        dac_poll(now_ms());
        car_poll(now_ms());
        ahead_poll();
        air_poll();
        btlim_poll();
        if (src.on && cl[src.holder].fd < 0) source_release(src.holder); /* its holder gone (here and after the reads): before a new client takes its slot */
        if (p[0].revents & POLLIN) {
            player = accept4(listen_fd, 0, 0, SOCK_CLOEXEC);
            if (player >= 0) logf_("the player connected"), sp.sent = 0, psets_connect(); /* a player starts at normal speed */
            if (player >= 0 && way) player_send("mcl-setoutputway", "1"), volume_apply(); /* a player started again: the output it had */
            if (player >= 0 && mp.go && !out_gate("car mode's kept queue")) start_from(q.at, mp.go - 1); /* else paused */
            if (player >= 0) mp.go = 0;
        }
        if (player >= 0 && p[1].fd == player && p[1].revents) player_read();
        if (p[2].revents & POLLIN) {
            char b[16];
            while (recv(push_fd, b, sizeof b, MSG_DONTWAIT) > 0) {
            }
            ask_status(), polled = now_ms();
        }
        if (p[3].revents & POLLIN) cmdq_read();
        if (p[4].revents & POLLIN) {
            int fd = accept4(api_fd, 0, 0, SOCK_CLOEXEC);
            int i = 0;
            while (fd >= 0 && i < CLIENTS && cl[i].fd >= 0) ++i;
            if (fd >= 0 && i == CLIENTS) close(fd);
            else if (fd >= 0) {
                for (int k = 0; cl[i].paths && k < cl[i].got_paths; ++k) free(cl[i].paths[k]); /* a play paths left unfinished */
                free(cl[i].paths), cl[i] = (struct client){.fd = fd};
            }
        }
        for (int i = 0; i < CLIENTS; ++i)
            if (cl[i].fd >= 0 && p[5 + i].fd == cl[i].fd && p[5 + i].revents) client_read(&cl[i]);
        if (src.on && cl[src.holder].fd < 0) source_release(src.holder);
        t = now_ms();
        scan_poll(t);
        if (q.loaded && t >= polled + POLL_MS) ask_status(), polled = t;
        if (volume_dirty_at && t >= volume_dirty_at + VOLUME_SAVE_MS) volume_save(), volume_dirty_at = 0;
        plays_flush(t);
        memory_poll(t, 0);
        likes_poll(t);
        resume_flush(t);
        ratings_in_poll(t);
        ratings_copy_poll(t);
        stream_poll();
        if (q.seq != now_written_seq && t >= now_written_at + NOW_EVERY_MS) {
            now_write(), tell_watchers();
            now_written_seq = q.seq, now_written_at = t;
        }
    }
    if (volume_dirty_at) volume_save();
    memory_poll(now_ms(), 1);
    /* then the DAC off, as stock's into_poweroff and device_reboot power it down before the power goes or the restart
     * (docs/playd.md#the-dacs-output): rcK's stop is this end */
    dac_off();
    unlink(path(sock_rel)), unlink(path(push_rel)), unlink(path(api_rel)), unlink(path(cmdq_rel));
    return 0;
}
