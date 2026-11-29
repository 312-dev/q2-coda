/* q2libd: VampOS's library service (docs/vamp-os.md#who-owns-what, docs/libd.md). It keeps two
 * databases in the shapes q2ui and q2playd already read, so they need no change:
 *
 *   - /mnt/data/vamp/library.db: the card's songs, a songtable with stock's columns (id, filename, fileurl, album,
 *     songer, style, name, composer, albumsonger, year, track, cd_num, time, ...), from a walk of /mnt/mmc (a CUE
 *     sheet's tracks as rows of its file) and each file's tags through FFmpeg's demuxers. A song keeps its id across
 *     scans while its path stays; a file whose size
 *     and time are unchanged is not read again. Stock's own /mnt/data/database.db is never scanned into: Q2LIB/1's playlist add
 *     alone writes it, a song into its playlist table as today's Add to Playlist does.
 *   - /mnt/mmc/.vamp/catalogue.db: the server library, a servertable of every signed-in card app's catalogue
 *     (/mnt/mmc/.<id>/catalogue.tsv, Q2CAT/1, docs/server-library.md), ids from 0x40000000 as the payload gives them.
 *     On the card, as today's Vamp keeps its own (/mnt/data is too small for a large server), but a file of VampOS's
 *     own, so today's Vamp's catalogue.db is never touched either. A server song that is a card song is left out
 *     (serverdup names it). servermeta gives each server song's app, sid and offline copy (docs/libd.md#offline-copies):
 *     the catalogue's local path, then catalogue.avail's lines. serverpl and serveritem are the servers' playlists
 *     and their songs in order (docs/libd.md#the-servers-playlists).
 *   - Besides: each album's cover in /mnt/mmc/.vamp/covers/ (vamp_cover names each song's), and the card's M3U
 *     playlists (/mnt/mmc/_explaylist_data/) in library.db's playlist, stock's table.
 *
 * Each is written whole beside itself and renamed over it, so a reader never sees half a scan; only catalogue.avail's
 * new lines change servermeta in place, one transaction each look, looked at every second. It scans at its start
 * once the card is mounted, when the card's mount or a playlist file changes, when an app's catalogue.tsv or credentials change (looked
 * at every 10 s), and at SIGHUP or Q2LIB/1's scan start (docs/libd.md#update-library), each card scan's end time kept in
 * /mnt/data/vamp/library-updated; --once scans and ends. Before the card is there it writes an empty library, so a
 * reader always has one; after each write it runs --after's command (the image: q2ui's restart in place, so its lists
 * are the new ones). --root prefixes every path, for test/libd.py.
 *
 * Unless --once, it serves Q2LIB/1 on /run/vamp/lib.sock (docs/platform/library.md#q2lib1-the-library-socket) from a
 * thread: queries of the two files, read-only, for callers with the library permission, and `lyrics ID`, which reads
 * a song's lyrics (its .lrc beside it, else its tags) at the moment it is asked, parsed as patch/lyrics.c parses them
 * (docs/libd.md#lyrics). `lyrics fetch`, for callers with the library-write permission too, asks LRCLIB for a song's
 * or an album's lyrics on a thread of its own and saves them beside each song, as patch/onlinematch.c does
 * (docs/libd.md#lyrics-from-lrclib); --lrclib names another search URL, for test/libd.py. `lyrics ID` for a server song
 * with no offline copy's lyrics asks its app's server on a thread of its own, as q2-subsonic asks it today, the asking
 * connection's answer waiting for it (docs/libd.md#lyrics-from-a-server). */
#define _GNU_SOURCE
#include <ctype.h>
#include <limits.h>
#include <dirent.h>
#include <errno.h>
#include <iconv.h>
#include <libavformat/avformat.h>
#include <libavutil/log.h>
#include <signal.h>
#include <sqlite3.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/un.h>

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/md5.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/sha1.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <psa/crypto.h>

#include "q2perm.h" /* perm/: the library permission's check */

#define CAT_ID_BASE 0x40000000u /* server rows' ids, above any card song's (patch/catalogue.c) */
#define CAT_APP_SPAN 0x01000000u
#define CAT_APPS 4
#define LOOK_S 10 /* the card and the catalogues; catalogue.avail every second */
#define LINE 8192

static char root[256], after[256];
static int once;
static volatile sig_atomic_t again, stopping;

static char *path(const char *rel) {
    static char b[6][600];
    static int i;
    i = (i + 1) % 6;
    snprintf(b[i], sizeof b[i], "%s%s", root, rel);
    return b[i];
}

/* A line in the log. The services append to one log (/run/vamp/services.log), where each write(2) lands
 * whole, so the line is made whole first, name and newline included, and written in one: a line written in pieces
 * can have another service's line land inside it. A message longer than the buffer is cut, its newline kept. */
static void say(const char *fmt, ...) {
    static const char name[] = "q2libd: ";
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

/* What the player plays (player/README's formats, tools/player.py's demuxers), by extension */
static int audio(const char *name) {
    static const char *ext[] = {"flac", "mp3", "wav", "aif", "aiff", "m4a", "mp4", "alac", "ogg", "oga", "opus", "ape", "wv",
                                "wma", "aac", "ac3", "dts", "dsf", "dff", "tak", 0};
    const char *dot = strrchr(name, '.');
    if (!dot) return 0;
    for (int i = 0; ext[i]; ++i)
        if (!strcasecmp(dot + 1, ext[i])) return 1;
    return 0;
}

/* ---- the card ---- */

static const char *SONGTABLE =
    "create table songtable(id integer primary key autoincrement, filename varchar(512), fileurl varchar(1024),"
    " album varchar(512), songer varchar(256), style varchar(128), name varchar(512), composer varchar(256),"
    " albumsonger varchar(256), year integer, track integer, cd_num integer, time integer, time_end integer,"
    " time_create integer, Initial integer, bitdepth integer, samprate integer);"
    "create table vamp_files(fileurl text primary key, size integer, mtime integer, id integer);"
    "create table vamp_cover(id integer primary key, file text);"
    "create table playlist(id integer primary key, filename varchar(512), fileurl varchar(1024), album varchar(512),"
    " songer varchar(256), style varchar(128), name varchar(512), composer varchar(256), albumsonger varchar(256),"
    " year integer, track integer, cd_num integer, time integer, time_end integer, time_create integer, Initial integer,"
    " bitdepth integer, samprate integer);";

static int initial(const char *t) { /* songtable's Initial as patch/catalogue.c gives it */
    unsigned char c = t ? (unsigned char)*t : 0;
    if (c >= 'a' && c <= 'z') c -= 32;
    return c >= 'A' && c <= 'Z' ? c : '#';
}

/* A tag by its whole key (any case): with AV_DICT_IGNORE_SUFFIX FFmpeg answers a key that only starts with it, so
 * "album" took a file's album_artist or ALBUMSORT, "track" its TRACKTOTAL, whichever came first in the file. */
static const char *tag(AVDictionary *m, const char *k) {
    AVDictionaryEntry *e = av_dict_get(m, k, 0, 0);
    return e && e->value ? e->value : "";
}

/* The tag reader's version, kept as the library's user_version: a library an older reader made is read again whole at
 * the next scan, its ids kept (keep_id), so rows stored by a reader since fixed are corrected without a file changed.
 * 1: tags by their whole key (tag). */
#define READER 1
#define READER_S "1" /* READER, for the pragma */
static int old_reader_current;

static sqlite3 *db, *old_db; /* a scan's new library, and the one before it read-only (scan_card) */
static void ro_uri(char *out, size_t room, const char *p);
static sqlite3_stmt *ins, *find, *ins_file, *ins_cover;
static int next_id, songs, read_n;

/* One file: its old row when unchanged, else its tags read. */
/* ---- covers (docs/libd.md#covers) ----
 * An album's cover is kept once, in /mnt/mmc/.vamp/covers/<key>.jpg (the bytes as found: a JPEG or a PNG, which q2ui
 * reads either way), key the FNV-1a of the album artist (else the artist) and the album, lower-cased, or of the song's
 * folder when it has no album tag. The picture is the file's own (FFmpeg's attached picture), else a cover.jpg,
 * folder.jpg or front.jpg (or .png) in its folder. vamp_cover names each song's. A cover file there already is kept. */
#define COVER_MAX (4 << 20)

static unsigned fnv_lower(unsigned h, const char *s) {
    for (; *s; ++s) h = (h ^ (unsigned char)tolower((unsigned char)*s)) * 16777619u;
    return h;
}

static int write_whole(const char *to, const void *b, size_t n) {
    char tmp[700];
    snprintf(tmp, sizeof tmp, "%s.q2libd", to);
    FILE *f = fopen(tmp, "wb");
    if (!f) return -1;
    int ok = fwrite(b, 1, n, f) == n;
    if (fclose(f) || !ok || rename(tmp, to)) return unlink(tmp), -1;
    return 0;
}

static int folder_picture(const char *full, char *out, size_t room) {
    static const char *names[] = {"cover.jpg", "folder.jpg", "front.jpg", "cover.png", "folder.png", "front.png",
                                  "Cover.jpg", "Folder.jpg", "Front.jpg", 0};
    const char *slash = strrchr(full, '/');
    struct stat st;
    for (int i = 0; slash && names[i]; ++i) {
        snprintf(out, room, "%.*s/%s", (int)(slash - full), full, names[i]);
        if (!stat(out, &st) && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size <= COVER_MAX) return 0;
    }
    return -1;
}

static void cover_of(int id, AVFormatContext *f, const char *full, const char *url, const char *aa, const char *album) {
    char dir[400], file[500], pic[1300];
    unsigned h = 2166136261u;
    if (*album) {
        h = fnv_lower(fnv_lower(fnv_lower(h, aa), "\t"), album);
    } else { /* no album: the folder, the url less its name */
        const char *slash = strrchr(url, '/');
        for (const char *p = url; slash && p < slash; ++p) h = (h ^ (unsigned char)tolower((unsigned char)*p)) * 16777619u;
    }
    snprintf(dir, sizeof dir, "%s", path("/mnt/mmc/.vamp/covers"));
    snprintf(file, sizeof file, "%s/%08x.jpg", dir, h);
    struct stat st;
    if (stat(file, &st)) {
        const AVPacket *pk = 0;
        for (unsigned i = 0; f && i < f->nb_streams; ++i)
            if (f->streams[i]->disposition & AV_DISPOSITION_ATTACHED_PIC && f->streams[i]->attached_pic.size > 0) {
                pk = &f->streams[i]->attached_pic;
                break;
            }
        mkdir(path("/mnt/mmc/.vamp"), 0755), mkdir(dir, 0755);
        if (pk && pk->size <= COVER_MAX) {
            if (write_whole(file, pk->data, (size_t)pk->size)) return;
        } else if (!folder_picture(full, pic, sizeof pic)) {
            FILE *in = fopen(pic, "rb");
            char *b = malloc(COVER_MAX);
            size_t n = in && b ? fread(b, 1, COVER_MAX, in) : 0;
            if (in) fclose(in);
            int bad = !n || write_whole(file, b, n);
            free(b);
            if (bad) return;
        } else {
            return;
        }
    }
    snprintf(file, sizeof file, "/mnt/mmc/.vamp/covers/%08x.jpg", h); /* the Q2's own path, whatever --root is */
    sqlite3_bind_int(ins_cover, 1, id);
    sqlite3_bind_text(ins_cover, 2, file, -1, SQLITE_TRANSIENT);
    sqlite3_step(ins_cover);
    sqlite3_reset(ins_cover);
}

/* Table's rows of id from the old library (old_db) into the new (db), column for column: how many */
static int copy_row(const char *table, int id) {
    char q[200];
    sqlite3_stmt *from = 0, *to = 0;
    int n = 0;
    snprintf(q, sizeof q, "select * from %s where id = %d", table, id);
    if (sqlite3_prepare_v2(old_db, q, -1, &from, 0) == SQLITE_OK) {
        int cols = sqlite3_column_count(from), k = snprintf(q, sizeof q, "insert into %s values (", table);
        for (int i = 0; i < cols && k < (int)sizeof q - 4; ++i) k += snprintf(q + k, sizeof q - (size_t)k, i ? ",?" : "?");
        snprintf(q + k, sizeof q - (size_t)k, ")");
        if (sqlite3_prepare_v2(db, q, -1, &to, 0) == SQLITE_OK)
            while (sqlite3_step(from) == SQLITE_ROW) {
                for (int i = 0; i < cols; ++i) sqlite3_bind_value(to, i + 1, sqlite3_column_value(from, i));
                if (sqlite3_step(to) == SQLITE_DONE) ++n;
                else say("%s", sqlite3_errmsg(db));
                sqlite3_reset(to);
            }
    }
    sqlite3_finalize(from), sqlite3_finalize(to);
    return n;
}

/* A row's id by its key in vamp_files (a file's path; a CUE track's path#N), the last scan's when the key is there, and
 * whether its size and time are those the last scan saw: then its rows are copied from the old library, 1, else 0. */
static int keep_id(const char *key, long long size, long long mtime, int *id) {
    int same = 0;
    *id = 0;
    if (find) {
        sqlite3_bind_text(find, 1, key, -1, SQLITE_STATIC);
        if (sqlite3_step(find) == SQLITE_ROW) {
            *id = sqlite3_column_int(find, 0);
            same = old_reader_current && sqlite3_column_int64(find, 1) == size && sqlite3_column_int64(find, 2) == mtime;
        }
        sqlite3_reset(find);
    }
    if (!*id) *id = next_id++;
    if (same) {
        same = copy_row("songtable", *id) == 1;
        if (same) copy_row("vamp_cover", *id); /* none in a library from before covers: read again next time it changes */
    }
    return same;
}

static void stamp(const char *key, long long size, long long mtime, int id) {
    sqlite3_bind_text(ins_file, 1, key, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(ins_file, 2, size);
    sqlite3_bind_int64(ins_file, 3, mtime);
    sqlite3_bind_int(ins_file, 4, id);
    sqlite3_step(ins_file);
    sqlite3_reset(ins_file);
    ++songs;
}

/* A song's tags and stream as add_file and add_cue read them */
struct song {
    const char *title, *artist, *album, *aa, *genre, *composer;
    int year, track, disc, seconds, rate, bits;
};

static AVFormatContext *read_song(const char *full, const char *url, struct song *g) {
    AVFormatContext *f = 0;
    *g = (struct song){"", "", "", "", "", "", 0, 0, 0, 0, 0, 0};
    if (avformat_open_input(&f, full, 0, 0) != 0) return say("cannot read %s", url), (AVFormatContext *)0;
    avformat_find_stream_info(f, 0);
    AVDictionary *m = f->metadata;
    if (f->nb_streams && !av_dict_count(m)) m = f->streams[0]->metadata; /* Ogg keeps them on the stream */
    g->title = tag(m, "title"), g->artist = tag(m, "artist"), g->album = tag(m, "album"), g->aa = tag(m, "album_artist");
    g->genre = tag(m, "genre"), g->composer = tag(m, "composer");
    g->year = atoi(tag(m, "date")), g->track = atoi(tag(m, "track")), g->disc = atoi(tag(m, "disc"));
    if (f->duration > 0) g->seconds = (int)(f->duration / AV_TIME_BASE);
    for (unsigned i = 0; i < f->nb_streams; ++i)
        if (f->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
            g->rate = f->streams[i]->codecpar->sample_rate;
            g->bits = f->streams[i]->codecpar->bits_per_raw_sample;
            break;
        }
    return f;
}

/* One songtable row. time and time_end are stock's CUE start and end in seconds (patch/offsets.inc REC_CUE_START, the
 * column patch/catalogue.c reads as it; q2ui's lib.c takes time_end - time as the length): a whole file is 0 to its
 * length, a CUE track its start to the next one's (docs/libd.md#cue-sheets). */
static void insert_row(int id, const char *url, const struct song *g, const char *name, int start, int end, long long mtime) {
    const char *base = strrchr(url, '/') ? strrchr(url, '/') + 1 : url;
    int c = 1;
    sqlite3_bind_int(ins, c++, id);
    sqlite3_bind_text(ins, c++, base, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(ins, c++, url, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(ins, c++, g->album, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(ins, c++, g->artist, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(ins, c++, g->genre, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(ins, c++, name, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(ins, c++, g->composer, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(ins, c++, g->aa, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(ins, c++, g->year);
    sqlite3_bind_int(ins, c++, g->track);
    sqlite3_bind_int(ins, c++, g->disc);
    sqlite3_bind_int(ins, c++, start);
    sqlite3_bind_int(ins, c++, end);
    sqlite3_bind_int(ins, c++, (int)mtime);
    sqlite3_bind_int(ins, c++, initial(name));
    sqlite3_bind_int(ins, c++, g->bits);
    sqlite3_bind_int(ins, c++, g->rate);
    if (sqlite3_step(ins) != SQLITE_DONE) say("insert %s: %s", url, sqlite3_errmsg(db));
    sqlite3_reset(ins);
}

static void add_file(const char *full, const char *url, const struct stat *st) {
    int id;
    if (!keep_id(url, st->st_size, st->st_mtime, &id)) {
        struct song g;
        AVFormatContext *f = read_song(full, url, &g);
        const char *base = strrchr(url, '/') ? strrchr(url, '/') + 1 : url;
        char name[1200];
        snprintf(name, sizeof name, "%s", base);
        if (!*g.title) { /* no title tag: the file's name without its extension, as stock lists it */
            char *dot = strrchr(name, '.');
            if (dot) *dot = 0;
        }
        insert_row(id, url, &g, *g.title ? g.title : name, 0, g.seconds, st->st_mtime);
        cover_of(id, f, full, url, *g.aa ? g.aa : g.artist, g.album);
        if (f) avformat_close_input(&f);
        ++read_n;
    }
    stamp(url, st->st_size, st->st_mtime, id);
}

/* ---- CUE sheets (docs/libd.md#cue-sheets) ----
 * A .cue beside its audio: each TRACK a row of the FILE it is in, from its INDEX 01 to the next track's (the file's
 * last track to the file's end), with the sheet's TITLE as the album and PERFORMER as the album artist, a track's own
 * TITLE and PERFORMER over them, REM DATE, GENRE and DISCNUMBER. A FILE named with another audio extension than the
 * file on the card has (a sheet made for the .wav before it was compressed) is found by its name without the
 * extension. The audio a sheet names is listed only through it. ponytail: a sheet in a legacy code page (stock read
 * GBK) shows its bytes as they are; uchardet and iconv would read it. */
#define CUE_TRACKS 99
#define CUE_FILES 16

struct cue_track { int file, n, start; char title[256], performer[256]; };
struct cue {
    char title[256], performer[256], genre[128], files[CUE_FILES][256];
    int year, disc, n_files, n;
    struct cue_track t[CUE_TRACKS];
};

/* the word after a keyword: "quoted text" or up to the end of the line */
static void cue_text(const char *s, char *out, size_t room) {
    while (*s == ' ' || *s == '\t') ++s;
    size_t k = 0;
    if (*s == '"') {
        for (++s; *s && *s != '"' && k + 1 < room; ++s) out[k++] = *s;
    } else {
        for (; *s && *s != '\r' && *s != '\n' && k + 1 < room; ++s) out[k++] = *s;
        while (k && (out[k - 1] == ' ' || out[k - 1] == '\t')) --k;
    }
    out[k] = 0;
}

static int cue_read(const char *full, struct cue *c) {
    FILE *f = fopen(full, "r");
    char line[1100];
    memset(c, 0, sizeof *c);
    if (!f) return -1;
    for (int first = 1; fgets(line, sizeof line, f); first = 0) {
        char *l = line;
        if (first && !strncmp(l, "\xef\xbb\xbf", 3)) l += 3; /* a UTF-8 BOM */
        while (*l == ' ' || *l == '\t') ++l;
        struct cue_track *t = c->n ? &c->t[c->n - 1] : 0;
        int mm, ss, ff;
        if (!strncasecmp(l, "FILE ", 5)) {
            if (c->n_files < CUE_FILES) cue_text(l + 5, c->files[c->n_files++], sizeof c->files[0]);
        } else if (!strncasecmp(l, "TRACK ", 6)) {
            if (c->n < CUE_TRACKS && c->n_files) c->t[c->n++] = (struct cue_track){.file = c->n_files - 1, .n = atoi(l + 6), .start = -1};
        } else if (!strncasecmp(l, "TITLE ", 6)) {
            cue_text(l + 6, t ? t->title : c->title, sizeof c->title);
        } else if (!strncasecmp(l, "PERFORMER ", 10)) {
            cue_text(l + 10, t ? t->performer : c->performer, sizeof c->performer);
        } else if (!strncasecmp(l, "INDEX 01 ", 9) && t && sscanf(l + 9, "%d:%d:%d", &mm, &ss, &ff) == 3) {
            t->start = mm * 60 + ss; /* whole seconds, as stock's column and the player's ss= take it */
        } else if (!strncasecmp(l, "REM DATE ", 9) && !t) {
            c->year = atoi(l + 9);
        } else if (!strncasecmp(l, "REM GENRE ", 10) && !t) {
            cue_text(l + 10, c->genre, sizeof c->genre);
        } else if (!strncasecmp(l, "REM DISCNUMBER ", 15) && !t) {
            c->disc = atoi(l + 15);
        }
    }
    fclose(f);
    return 0;
}

/* the file a sheet's FILE names among the folder's entries: as named, else the same name with an audio extension;
 * its name in found */
static int cue_file(const char *named, struct dirent **e, int n, char *found, size_t room) {
    const char *dot = strrchr(named, '.');
    size_t stem = dot ? (size_t)(dot - named) : strlen(named);
    for (int pass = 0; pass < 2; ++pass)
        for (int i = 0; i < n; ++i) {
            const char *d = e[i]->d_name;
            if (!audio(d)) continue;
            if (pass ? !strncmp(d, named, stem) && d[stem] == '.' : !strcmp(d, named))
                return snprintf(found, room, "%s", d), 0;
        }
    return -1;
}

/* a sheet's tracks into songtable; the audio files it took, by name, added to took */
static void add_cue(const char *rel, const char *cue_name, struct dirent **e, int n, char took[][256], int *n_took, int max_took) {
    static struct cue c;
    char full[1500];
    struct stat cst;
    snprintf(full, sizeof full, "%s%s/%s", root, rel, cue_name);
    if (stat(full, &cst) || cue_read(full, &c)) return;
    for (int fi = 0; fi < c.n_files; ++fi) {
        char name[256], url[1200], afull[1500];
        struct stat st;
        if (cue_file(c.files[fi], e, n, name, sizeof name)) {
            say("%s/%s: no %s beside it", rel, cue_name, c.files[fi]);
            continue;
        }
        snprintf(url, sizeof url, "%s/%s", rel, name);
        snprintf(afull, sizeof afull, "%s%s", root, url);
        if (stat(afull, &st)) continue;
        long long mtime = st.st_mtime > cst.st_mtime ? st.st_mtime : cst.st_mtime, size = st.st_size + cst.st_size;
        struct song g = {"", "", "", "", "", "", 0, 0, 0, 0, 0, 0};
        AVFormatContext *f = 0;
        int opened = 0, rows = 0;
        for (int i = 0; i < c.n; ++i) {
            struct cue_track *t = &c.t[i];
            if (t->file != fi || t->start < 0) continue;
            char key[1300];
            int id;
            snprintf(key, sizeof key, "%s#%d", url, t->n);
            ++rows;
            if (!keep_id(key, size, mtime, &id)) {
                if (!opened++) f = read_song(afull, url, &g);
                int end = g.seconds;
                for (int j = i + 1; j < c.n; ++j)
                    if (c.t[j].file == fi && c.t[j].start >= 0) { end = c.t[j].start; break; }
                struct song row = g;
                char title[300];
                row.album = c.title, row.aa = c.performer, row.artist = *t->performer ? t->performer : c.performer;
                row.genre = c.genre, row.year = c.year, row.disc = c.disc, row.track = t->n;
                if (*t->title) snprintf(title, sizeof title, "%s", t->title);
                else snprintf(title, sizeof title, "Track %02d", t->n);
                insert_row(id, url, &row, title, t->start, end, mtime);
                cover_of(id, f, afull, url, row.aa[0] ? row.aa : row.artist, row.album);
                ++read_n;
            }
            stamp(key, size, mtime, id);
        }
        if (f) avformat_close_input(&f);
        if (rows && *n_took < max_took) snprintf(took[(*n_took)++], 256, "%s", name);
    }
}

/* The card's tree under dir (its path as the Q2 names it, rel), in name order; dot folders and files are an app's or
 * the system's, not music. A folder's CUE sheets first, so the audio they name is listed as their tracks alone. */
static void walk(const char *rel, int depth) {
    struct dirent **e;
    char full[1200], took[32][256];
    int n_took = 0;
    snprintf(full, sizeof full, "%s%s", root, rel);
    int n = depth > 16 ? -1 : scandir(full, &e, 0, alphasort);
    for (int i = 0; i < n; ++i) {
        const char *d = e[i]->d_name, *dot = strrchr(d, '.');
        if (d[0] != '.' && dot && !strcasecmp(dot, ".cue")) add_cue(rel, d, e, n, took, &n_took, 32);
    }
    for (int i = 0; i < n; ++i) {
        if (e[i]->d_name[0] != '.') {
            char r[1200], f[1500];
            struct stat st;
            int taken = 0;
            for (int k = 0; k < n_took && !taken; ++k) taken = !strcmp(took[k], e[i]->d_name);
            snprintf(r, sizeof r, "%s/%s", rel, e[i]->d_name);
            snprintf(f, sizeof f, "%s%s", root, r);
            if (!taken && !stat(f, &st)) {
                if (S_ISDIR(st.st_mode)) walk(r, depth + 1);
                else if (S_ISREG(st.st_mode) && audio(e[i]->d_name)) add_file(f, r, &st);
            }
        }
    }
    for (int i = 0; i < n; ++i) free(e[i]);
    if (n >= 0) free(e);
}

static int exec_sql(sqlite3 *d, const char *sql) {
    char *e = 0;
    int r = sqlite3_exec(d, sql, 0, 0, &e);
    if (r != SQLITE_OK) say("%s", e ? e : "sql"), sqlite3_free(e);
    return r == SQLITE_OK ? 0 : -1;
}

/* ---- playlists (docs/libd.md#playlists) ----
 * Each M3U in the card's /mnt/mmc/_explaylist_data/ (.m3u or .m3u8, name order, the first PLAYLISTS) into library.db's
 * playlist table in stock's shape: a header row, id and cd_num its number from 1 and name and filename the file's name
 * less its extension; then its songs from id 101 on, in the file's order, each songtable's row with cd_num the
 * playlist's. An entry is a path on the card (/mnt/mmc/...) or one relative to the folder ('..' allowed), '\' read as '/'; one that is
 * no song in songtable is left out. */
#define PLAYLISTS 100

static void tidy(char *u) { /* "." and "x/.." segments and doubled slashes out of an absolute path, in place */
    char *seg[64], *o = u;
    int n = 0;
    for (char *t = strtok(u + 1, "/"); t; t = strtok(0, "/"))
        if (!strcmp(t, "..")) n -= n > 0;
        else if (strcmp(t, ".") && n < 64) seg[n++] = t;
    char out[1200];
    size_t k = 0;
    for (int i = 0; i < n && k < sizeof out - 1; ++i) k += (size_t)snprintf(out + k, sizeof out - k, "/%s", seg[i]);
    snprintf(o, 1200, "%s", k ? out : "/");
}

static int m3u(const char *name) {
    const char *dot = strrchr(name, '.');
    return name[0] != '.' && dot && (!strcasecmp(dot, ".m3u") || !strcasecmp(dot, ".m3u8"));
}

static void playlists(void) {
    struct dirent **e;
    int n = scandir(path("/mnt/mmc/_explaylist_data"), &e, 0, alphasort), lists = 0, next = 101;
    sqlite3_stmt *head = 0, *song = 0;
    sqlite3_prepare_v2(db, "insert into playlist(id, filename, fileurl, album, songer, style, name, composer, albumsonger,"
                           " year, track, cd_num, time, time_end, time_create, Initial, bitdepth, samprate)"
                           " values (?1, ?2, '', '', '', '', ?2, '', '', 0, 0, ?1, 0, 0, 0, 0, 0, 0)", -1, &head, 0);
    sqlite3_prepare_v2(db, "insert into playlist select ?1, filename, fileurl, album, songer, style, name, composer, albumsonger,"
                           " year, track, ?2, time, time_end, time_create, Initial, bitdepth, samprate from songtable"
                           " where fileurl = ?3 limit 1", -1, &song, 0);
    for (int i = 0; i < n; ++i) {
        const char *d = e[i]->d_name;
        if (m3u(d) && lists < PLAYLISTS && head && song) {
            char p[600], line[1100], url[1200], name[300];
            snprintf(p, sizeof p, "%s/%s", path("/mnt/mmc/_explaylist_data"), d);
            FILE *f = fopen(p, "r");
            if (f) {
                int no = ++lists, kept = 0, left = 0;
                snprintf(name, sizeof name, "%.*s", (int)(strrchr(d, '.') - d), d);
                sqlite3_bind_int(head, 1, no), sqlite3_bind_text(head, 2, name, -1, SQLITE_TRANSIENT);
                sqlite3_step(head), sqlite3_reset(head);
                for (int first = 1; fgets(line, sizeof line, f); first = 0) {
                    char *l = line;
                    if (first && !strncmp(l, "\xef\xbb\xbf", 3)) l += 3; /* a UTF-8 BOM */
                    l[strcspn(l, "\r\n")] = 0;
                    if (!*l || *l == '#') continue;
                    for (char *c = l; *c; ++c)
                        if (*c == '\\') *c = '/';
                    if (*l == '/') snprintf(url, sizeof url, "%s", l);
                    else snprintf(url, sizeof url, "/mnt/mmc/_explaylist_data/%s", l);
                    tidy(url);
                    sqlite3_bind_int(song, 1, next), sqlite3_bind_int(song, 2, no);
                    sqlite3_bind_text(song, 3, url, -1, SQLITE_TRANSIENT);
                    sqlite3_step(song), sqlite3_reset(song);
                    if (sqlite3_changes(db) == 1) ++next, ++kept;
                    else ++left;
                }
                fclose(f);
                say("playlist %s: %d songs%s", name, kept, left ? ", some not in the library left out" : "");
            }
        }
        free(e[i]);
    }
    if (n >= 0) free(e);
    sqlite3_finalize(head), sqlite3_finalize(song);
}

/* the playlists folder's files, to tell a change by */
static void playlist_stamp(char *out, size_t room) {
    struct dirent **e;
    int n = scandir(path("/mnt/mmc/_explaylist_data"), &e, 0, alphasort);
    size_t used = 0;
    out[0] = 0;
    for (int i = 0; i < n; ++i) {
        struct stat st;
        char p[600];
        snprintf(p, sizeof p, "%s/%s", path("/mnt/mmc/_explaylist_data"), e[i]->d_name);
        if (m3u(e[i]->d_name) && !stat(p, &st) && used < room)
            used += (size_t)snprintf(out + used, room - used, "%s:%lld:%lld;", e[i]->d_name, (long long)st.st_size, (long long)st.st_mtime);
        free(e[i]);
    }
    if (n >= 0) free(e);
}

/* Q2LIB/1's delete (docs/libd.md#delete-song) changes library.db in place from the socket's thread while a card scan
 * may be writing the next one from it: a row the scan copied before the delete, or a file it found again, would come
 * back when the scan renames its file over the old. So a delete and the end of a scan (the commit and the rename) are
 * one at a time under del_mu, and each delete made while a scan runs is kept in del_q (the song's fileurl, time and
 * time_end, its row's identity across scans) and taken out of the scan's new library too, before its commit. */
static pthread_mutex_t del_mu = PTHREAD_MUTEX_INITIALIZER;
static struct deleted { char *url; int time, time_end; } *del_q;
static int del_n, del_cap, scan_on;

/* Update Library (docs/libd.md#update-library): Q2LIB/1's scan start asks the main thread for a card scan as SIGHUP
 * does (want, then the signal to end its sleep), refused with no card (card_in) and folded into one already running.
 * A card scan's start and end each count (runs, ends) for the socket's thread to tell watchers; last is when the last
 * card scan was written (wall time, 0 for none), kept in SCANNED as today's payload keeps its own (patch/storage.c
 * storage_scanned, which is demo's and stock's database.db's), and run_last the one before the scan running. */
#define SCANNED "/mnt/data/vamp/library-updated" /* decimal, written whole beside itself */
static pthread_mutex_t scan_mu = PTHREAD_MUTEX_INITIALIZER;
static struct { int want, running, card_in; unsigned runs, ends; long long last, run_last; } sc;

static long long scanned_read(void) {
    char b[24] = "";
    FILE *f = fopen(path(SCANNED), "r");
    if (f) b[fread(b, 1, sizeof b - 1, f)] = 0, fclose(f);
    long long when = 0;
    for (const char *s = b; *s >= '0' && *s <= '9'; ++s) when = when * 10 + (*s - '0');
    return when;
}
static void scanned_write(long long when) {
    char final[600], tmp[620];
    snprintf(final, sizeof final, "%s", path(SCANNED));
    snprintf(tmp, sizeof tmp, "%s.tmp", final);
    FILE *f = fopen(tmp, "w");
    int ok = f && fprintf(f, "%lld", when) > 0;
    if (f) ok = !fclose(f) && ok;
    if (!ok || rename(tmp, final)) unlink(tmp), say("%s not written", final);
    pthread_mutex_lock(&scan_mu);
    sc.last = when;
    pthread_mutex_unlock(&scan_mu);
}

static void scan_begin(void) {
    pthread_mutex_lock(&del_mu);
    for (int i = 0; i < del_n; ++i) free(del_q[i].url);
    del_n = 0, scan_on = 1;
    pthread_mutex_unlock(&del_mu);
}

/* under del_mu, inside the scan's transaction on d */
static void scan_deletes(sqlite3 *d) {
    sqlite3_stmt *st;
    if (del_n && sqlite3_prepare_v2(d, "delete from vamp_files where id in (select id from songtable where fileurl = ?1"
                                       " and coalesce(time, 0) = ?2 and coalesce(time_end, 0) = ?3)", -1, &st, 0) == SQLITE_OK) {
        for (int i = 0; i < del_n; ++i) {
            sqlite3_bind_text(st, 1, del_q[i].url, -1, SQLITE_STATIC), sqlite3_bind_int(st, 2, del_q[i].time);
            sqlite3_bind_int(st, 3, del_q[i].time_end), sqlite3_step(st), sqlite3_reset(st);
        }
        sqlite3_finalize(st);
    }
    if (del_n && sqlite3_prepare_v2(d, "delete from vamp_cover where id in (select id from songtable where fileurl = ?1"
                                       " and coalesce(time, 0) = ?2 and coalesce(time_end, 0) = ?3)", -1, &st, 0) == SQLITE_OK) {
        for (int i = 0; i < del_n; ++i) {
            sqlite3_bind_text(st, 1, del_q[i].url, -1, SQLITE_STATIC), sqlite3_bind_int(st, 2, del_q[i].time);
            sqlite3_bind_int(st, 3, del_q[i].time_end), sqlite3_step(st), sqlite3_reset(st);
        }
        sqlite3_finalize(st);
    }
    if (del_n && sqlite3_prepare_v2(d, "delete from songtable where fileurl = ?1 and coalesce(time, 0) = ?2 and coalesce(time_end, 0) = ?3", -1, &st, 0) == SQLITE_OK) {
        for (int i = 0; i < del_n; ++i) {
            sqlite3_bind_text(st, 1, del_q[i].url, -1, SQLITE_STATIC), sqlite3_bind_int(st, 2, del_q[i].time);
            sqlite3_bind_int(st, 3, del_q[i].time_end), sqlite3_step(st), sqlite3_reset(st);
        }
        sqlite3_finalize(st);
    }
}

/* The library from the card (walk) or, without walk, an empty one. */
static int scan_card(int walk_card) {
    char final[600], tmp[620];
    snprintf(final, sizeof final, "%s", path("/mnt/data/vamp/library.db"));
    snprintf(tmp, sizeof tmp, "%s.new", final);
    mkdir(path("/mnt/data/vamp"), 0755);
    unlink(tmp);
    scan_begin();
    if (sqlite3_open(tmp, &db) != SQLITE_OK || exec_sql(db, SONGTABLE) || exec_sql(db, "pragma user_version = " READER_S) ||
        exec_sql(db, "begin"))
        return sqlite3_close(db), pthread_mutex_lock(&del_mu), scan_on = 0, pthread_mutex_unlock(&del_mu), -1;
    next_id = 1, songs = read_n = 0, find = 0, old_reader_current = 0;
    struct stat st;
    /* The old library on a connection of its own, read-only, each read its own transaction: attached to the scan's, it
     * would hold its read lock through the whole walk, and a delete on the socket's thread (del_mu) could not commit. */
    if (!stat(final, &st)) {
        char uri[1400];
        ro_uri(uri, sizeof uri, final);
        if (sqlite3_open_v2(uri, &old_db, SQLITE_OPEN_READONLY | SQLITE_OPEN_URI, 0) == SQLITE_OK && !sqlite3_busy_timeout(old_db, 2000) &&
            sqlite3_prepare_v2(old_db, "select id, size, mtime from vamp_files where fileurl = ?", -1, &find, 0) == SQLITE_OK) {
            sqlite3_stmt *m;
            if (sqlite3_prepare_v2(old_db, "select max(id) from songtable", -1, &m, 0) == SQLITE_OK) {
                if (sqlite3_step(m) == SQLITE_ROW) next_id = sqlite3_column_int(m, 0) + 1;
                sqlite3_finalize(m);
            }
            if (sqlite3_prepare_v2(old_db, "pragma user_version", -1, &m, 0) == SQLITE_OK) {
                old_reader_current = sqlite3_step(m) == SQLITE_ROW && sqlite3_column_int(m, 0) >= READER;
                sqlite3_finalize(m);
            }
        }
    }
    sqlite3_prepare_v2(db, "insert into songtable(id, filename, fileurl, album, songer, style, name, composer, albumsonger, year,"
                           " track, cd_num, time, time_end, time_create, Initial, bitdepth, samprate)"
                           " values (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                       -1, &ins, 0);
    sqlite3_prepare_v2(db, "insert or replace into vamp_files values (?,?,?,?)", -1, &ins_file, 0);
    sqlite3_prepare_v2(db, "insert or replace into vamp_cover values (?,?)", -1, &ins_cover, 0);
    if (walk_card) walk("/mnt/mmc", 0), playlists();
    sqlite3_finalize(ins), sqlite3_finalize(ins_file), sqlite3_finalize(ins_cover);
    if (find) sqlite3_finalize(find), find = 0;
    sqlite3_close(old_db), old_db = 0;
    pthread_mutex_lock(&del_mu);
    scan_deletes(db);
    int ok = !exec_sql(db, "commit");
    sqlite3_close(db);
    ok = ok && !rename(tmp, final);
    scan_on = 0;
    pthread_mutex_unlock(&del_mu);
    if (!ok) return say("library not written"), -1;
    say("card: %d songs, %d read", songs, read_n);
    return 0;
}

/* ---- the server catalogue ---- */

static int hexv(char c) {
    return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
}
static void unescape(char *s) { /* the card-app channel's percent escapes (patch/catalogue.c) */
    char *o = s;
    for (; *s; ++s)
        if (*s == '%' && hexv(s[1]) >= 0 && hexv(s[2]) >= 0) *o++ = (char)(hexv(s[1]) << 4 | hexv(s[2])), s += 2;
        else *o++ = *s;
    *o = 0;
}
static int split(char *line, char **f, int max) {
    int n = 0;
    for (char *p = line; n < max;) {
        f[n++] = p;
        char *t = strchr(p, '\t');
        if (!t) break;
        *t = 0, p = t + 1;
    }
    for (int i = 0; i < n; ++i) unescape(f[i]);
    return n;
}
static int plain(const char *s) { return *s && !strchr(s, '/') && strcmp(s, ".") && strcmp(s, ".."); }

/* A path an app names: on the card, with no ".." segment (patch/addon.c card_path) */
static int card_path(const char *p) {
    if (strncmp(p, "/mnt/mmc/", 9)) return 0;
    for (const char *s = p;;) {
        if (s[0] == '.' && s[1] == '.' && (!s[2] || s[2] == '/')) return 0;
        if (!(s = strchr(s, '/'))) return 1;
        ++s;
    }
}

/* One app's catalogue.tsv into servertable (ins) and servermeta (meta: its copy, the local path when it is a card
 * path), ids from base; its p and i rows into serverpl (pl) and serveritem (item, each at the next pos of its
 * playlist, its path a synced song's card file or NULL). Its rows=, counted over s, p and i lines, must be
 * met, so a file cut short is not taken for a smaller library: -1 then, and nothing of it is kept. */
static int import_app(sqlite3 *d, sqlite3_stmt *st, sqlite3_stmt *meta, sqlite3_stmt *pl, sqlite3_stmt *item, const char *id,
                      unsigned base) {
    char p[300], *line = malloc(LINE + 2), *f[20];
    snprintf(p, sizeof p, "/mnt/mmc/.%s/catalogue.tsv", id);
    FILE *in = line ? fopen(path(p), "r") : 0;
    int rows = -1, counted = 0, first = 1, ok = in != 0;
    unsigned next = base;
    exec_sql(d, "savepoint app");
    while (ok && fgets(line, LINE + 1, in)) {
        size_t k = strlen(line);
        if (k && line[k - 1] != '\n' && !feof(in)) { /* too long: counted, skipped */
            int c;
            while ((c = fgetc(in)) != EOF && c != '\n') {
            }
            if (line[0] == 's' || line[0] == 'p' || line[0] == 'i') ++counted;
            continue;
        }
        while (k && (line[k - 1] == '\n' || line[k - 1] == '\r')) line[--k] = 0;
        if (first) {
            first = 0;
            const char *r = strstr(line, "\trows=");
            if (strncmp(line, "#Q2CAT/1\t", 9) || !r) ok = 0;
            else rows = atoi(r + 6);
            continue;
        }
        if ((line[0] == 's' || line[0] == 'p' || line[0] == 'i') && line[1] == '\t') ++counted;
        int n = split(line, f, 20);
        if (!strcmp(f[0], "p") && n >= 3) { /* p pid name */
            sqlite3_bind_text(pl, 1, id, -1, SQLITE_TRANSIENT), sqlite3_bind_text(pl, 2, f[1], -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(pl, 3, f[2], -1, SQLITE_TRANSIENT);
            sqlite3_step(pl), sqlite3_reset(pl);
            continue;
        }
        if (!strcmp(f[0], "i") && n >= 3) { /* i pid sid [card path] */
            sqlite3_bind_text(item, 1, id, -1, SQLITE_TRANSIENT), sqlite3_bind_text(item, 2, f[1], -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(item, 3, f[2], -1, SQLITE_TRANSIENT);
            if (n > 3 && card_path(f[3])) sqlite3_bind_text(item, 4, f[3], -1, SQLITE_TRANSIENT);
            else sqlite3_bind_null(item, 4);
            sqlite3_step(item), sqlite3_reset(item);
            continue;
        }
        /* s sid title artist albumartist album albumid year disc track seconds genre suffix [local size mbid] */
        if (strcmp(f[0], "s") || n < 13 || !plain(f[1]) || !plain(f[6]) || !plain(f[12])) continue;
        if (next - base >= CAT_APP_SPAN) break;
        char url[700];
        snprintf(url, sizeof url, "/mnt/mmc/.%s/cat/%s/%s.%s", id, f[6], f[1], f[12]);
        int c = 1;
        sqlite3_bind_int64(st, c++, next++);
        sqlite3_bind_text(st, c++, *f[2] ? f[2] : f[1], -1, SQLITE_TRANSIENT); /* filename: the title */
        sqlite3_bind_text(st, c++, url, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, c++, f[5], -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, c++, f[3], -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, c++, f[11], -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, c++, f[2], -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, c++, f[4], -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(st, c++, atoi(f[7]));
        sqlite3_bind_int(st, c++, atoi(f[9]));
        sqlite3_bind_int(st, c++, atoi(f[8]));
        sqlite3_bind_int(st, c++, atoi(f[10]));
        sqlite3_bind_int(st, c++, initial(f[2]));
        sqlite3_step(st);
        sqlite3_reset(st);
        sqlite3_bind_int64(meta, 1, next - 1);
        sqlite3_bind_text(meta, 2, id, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(meta, 3, f[1], -1, SQLITE_TRANSIENT);
        if (n > 13 && card_path(f[13])) sqlite3_bind_text(meta, 4, f[13], -1, SQLITE_TRANSIENT);
        else sqlite3_bind_null(meta, 4);
        sqlite3_step(meta);
        sqlite3_reset(meta);
    }
    if (in) fclose(in);
    free(line);
    if (!ok || counted != rows) {
        say("%s: catalogue.tsv is not a whole Q2CAT/1 file (rows=%d, %d read): left out", id, rows, counted);
        exec_sql(d, "rollback to app"), exec_sql(d, "release app");
        return -1;
    }
    exec_sql(d, "release app");
    say("%s: %u server songs", id, next - base);
    return 0;
}

/* The signed-in apps with a catalogue (a card folder .<id> with catalogue.tsv and credentials), in name order, the
 * first CAT_APPS; their ids, and a stamp of their files to tell a change by. */
static int apps(char ids[CAT_APPS][64], char *stamp, size_t room) {
    struct dirent **e;
    int n = scandir(path("/mnt/mmc"), &e, 0, alphasort), k = 0;
    size_t used = 0;
    stamp[0] = 0;
    for (int i = 0; i < n; ++i) {
        const char *d = e[i]->d_name;
        if (d[0] == '.' && d[1] && strcmp(d, "..") && strcmp(d, ".vamp") && strlen(d) < 60 && k < CAT_APPS) {
            char c[300], cr[300];
            struct stat sc, scr;
            snprintf(c, sizeof c, "%s/%s/catalogue.tsv", path("/mnt/mmc"), d);
            snprintf(cr, sizeof cr, "%s/%s/credentials", path("/mnt/mmc"), d);
            if (!stat(c, &sc) && !stat(cr, &scr)) {
                snprintf(ids[k++], 64, "%s", d + 1);
                used += (size_t)snprintf(stamp + used, used < room ? room - used : 0, "%s:%lld:%lld:%lld;", d, (long long)sc.st_size,
                                         (long long)sc.st_mtime, (long long)scr.st_mtime);
            }
        }
        free(e[i]);
    }
    if (n >= 0) free(e);
    return k;
}

/* Duplicates (docs/libd.md#duplicates): a server song that is already a card song is left out of servertable, so the
 * Library lists the card's file once, and serverdup names the card file each was (the payload's cat_match, its tags
 * layer): the same title, album and track, the same artist or album artist (case aside), and lengths within 2 s, both
 * known. Matched again at each catalogue write, which follows each card scan too. */
static void dups(sqlite3 *d) {
    struct stat st;
    exec_sql(d, "create table serverdup(id integer primary key, fileurl)");
    if (stat(path("/mnt/data/vamp/library.db"), &st)) return;
    char *q = sqlite3_mprintf("attach %Q as card", path("/mnt/data/vamp/library.db"));
    int bad = exec_sql(d, q);
    sqlite3_free(q);
    if (bad) return;
    exec_sql(d, "begin;insert or ignore into serverdup select s.id, c.fileurl from servertable s join card.songtable c"
                " on c.name = s.name collate nocase and c.album = s.album collate nocase and c.track = s.track"
                " and (c.songer = s.songer collate nocase or (c.albumsonger <> '' and c.albumsonger = s.albumsonger collate nocase))"
                " and c.time_end - c.time > 0 and s.time > 0 and abs(c.time_end - c.time - s.time) <= 2 where s.name <> '';"
                "delete from servertable where id in (select id from serverdup);"
                "delete from servermeta where id in (select id from serverdup);commit");
    sqlite3_stmt *c;
    if (sqlite3_prepare_v2(d, "select count(*) from serverdup", -1, &c, 0) == SQLITE_OK) {
        if (sqlite3_step(c) == SQLITE_ROW && sqlite3_column_int(c, 0)) say("%d server songs are card songs: left out", sqlite3_column_int(c, 0));
        sqlite3_finalize(c);
    }
}

/* ---- offline copies: catalogue.avail (docs/libd.md#offline-copies) ----
 * An app appends "<sid>\t<local path>" when a song's copy is whole on the card and "-<sid>" when it is evicted; each
 * line sets a state, so the lines are applied in order from where the last reading stopped, and from the start when
 * the file is shorter than that (rewritten) or a catalogue is imported. A cut last line waits for its newline. */
static char cat_ids[CAT_APPS][64]; /* the apps of the catalogue.db written last, by slot */
static int cat_n;
static long avail_at[CAT_APPS]; /* catalogue.avail read this far, by slot */

static long avail_size(int slot) {
    char p[300];
    struct stat st;
    snprintf(p, sizeof p, "/mnt/mmc/.%s/catalogue.avail", cat_ids[slot]);
    return stat(path(p), &st) ? -1 : (long)st.st_size;
}

/* slot's catalogue.avail from byte from into d's servermeta; where the reading stopped */
static long apply_avail(sqlite3 *d, int slot, long from) {
    char p[300], *line = malloc(LINE + 2), *f[2];
    snprintf(p, sizeof p, "/mnt/mmc/.%s/catalogue.avail", cat_ids[slot]);
    FILE *in = line ? fopen(path(p), "r") : 0;
    sqlite3_stmt *up = 0;
    if (!in || fseek(in, from, SEEK_SET) ||
        sqlite3_prepare_v2(d, "update servermeta set local = ?1 where app = ?2 and sid = ?3", -1, &up, 0) != SQLITE_OK) {
        if (in) fclose(in);
        return free(line), from;
    }
    long at = from;
    while (fgets(line, LINE + 1, in)) {
        size_t k = strlen(line);
        if (k && line[k - 1] != '\n' && k == LINE) { /* too long for a path: passed over once its newline is there */
            long skip = (long)k;
            int c;
            while ((c = fgetc(in)) != EOF && c != '\n') ++skip;
            if (c == EOF) break;
            at += skip + 1;
            continue;
        }
        if (!k || line[k - 1] != '\n') break; /* a cut last line waits for its newline */
        at += (long)k;
        while (k && (line[k - 1] == '\n' || line[k - 1] == '\r')) line[--k] = 0;
        int gone = line[0] == '-', n = split(line + gone, f, 2);
        if (!gone && n >= 2 && card_path(f[1])) sqlite3_bind_text(up, 1, f[1], -1, SQLITE_TRANSIENT);
        else sqlite3_bind_null(up, 1);
        sqlite3_bind_text(up, 2, cat_ids[slot], -1, SQLITE_STATIC);
        sqlite3_bind_text(up, 3, f[0], -1, SQLITE_TRANSIENT);
        sqlite3_step(up);
        sqlite3_reset(up);
    }
    sqlite3_finalize(up);
    fclose(in);
    free(line);
    return at;
}

/* the live catalogue.db's servermeta brought up to each app's catalogue.avail, in place */
static void look_avail(void) {
    sqlite3 *d = 0;
    for (int i = 0; i < cat_n; ++i) {
        long size = avail_size(i);
        if (size < 0 || size == avail_at[i]) continue;
        if (!d && (sqlite3_open_v2(path("/mnt/mmc/.vamp/catalogue.db"), &d, SQLITE_OPEN_READWRITE, 0) != SQLITE_OK ||
                   exec_sql(d, "begin immediate")))
            break;
        avail_at[i] = apply_avail(d, i, size < avail_at[i] ? 0 : avail_at[i]);
    }
    if (d && exec_sql(d, "commit")) say("catalogue.avail not applied");
    sqlite3_close(d);
}

static int scan_catalogue(void) {
    char ids[CAT_APPS][64], stamp[1024], final[600], tmp[620];
    int n = apps(ids, stamp, sizeof stamp);
    snprintf(final, sizeof final, "%s", path("/mnt/mmc/.vamp/catalogue.db"));
    snprintf(tmp, sizeof tmp, "%s.new", final);
    mkdir(path("/mnt/mmc/.vamp"), 0755);
    unlink(tmp);
    sqlite3 *d;
    sqlite3_stmt *st = 0, *meta = 0, *pl = 0, *item = 0;
    if (sqlite3_open(tmp, &d) != SQLITE_OK ||
        exec_sql(d, "create table servertable(id int, filename, fileurl, album, songer, style, name, composer, albumsonger,"
                    " year int, track int, cd_num int, time int, time_end int, time_create int, Initial int, bitdepth int,"
                    " samprate int); create table servermeta(id integer primary key, app, sid, local);"
                    " create index servermeta_sid on servermeta(app, sid);"
                    " create table serverpl(app, pid, name); create table serveritem(app, pid, pos int, sid, path);"
                    " create index serveritem_pid on serveritem(app, pid); begin") ||
        sqlite3_prepare_v2(d, "insert into servermeta values (?,?,?,?)", -1, &meta, 0) != SQLITE_OK ||
        sqlite3_prepare_v2(d, "insert into serverpl values (?,?,?)", -1, &pl, 0) != SQLITE_OK ||
        sqlite3_prepare_v2(d, "insert into serveritem select ?1, ?2, (select count(*) from serveritem where app = ?1 and pid = ?2),"
                              " ?3, ?4", -1, &item, 0) != SQLITE_OK ||
        sqlite3_prepare_v2(d, "insert into servertable(id, filename, fileurl, album, songer, style, name, albumsonger, year, track,"
                              " cd_num, time, Initial) values (?,?,?,?,?,?,?,?,?,?,?,?,?)", -1, &st, 0) != SQLITE_OK)
        return sqlite3_finalize(meta), sqlite3_finalize(pl), sqlite3_finalize(item), sqlite3_close(d), -1;
    memcpy(cat_ids, ids, sizeof ids), cat_n = n;
    for (int i = 0; i < n; ++i) {
        import_app(d, st, meta, pl, item, ids[i], CAT_ID_BASE + (unsigned)i * CAT_APP_SPAN);
        avail_at[i] = apply_avail(d, i, 0); /* the whole file again: the catalogue's paths, then its lines */
    }
    sqlite3_finalize(st), sqlite3_finalize(meta), sqlite3_finalize(pl), sqlite3_finalize(item);
    int ok = !exec_sql(d, "commit");
    if (ok) dups(d); /* after the commit: an attach cannot be made inside a transaction */
    sqlite3_close(d);
    if (!ok || rename(tmp, final)) return cat_n = 0, -1; /* the old file's slots are not known: its lines wait */
    return 0;
}

/* ---- Q2LIB/1: the library socket (docs/platform/library.md#q2lib1-the-library-socket) ----
 *
 * A thread of its own, so a scan never holds an answer up. Each command opens the two files as they are (read-only,
 * catalogue.db attached as cat) through the temp view s, card and server songs alike. It uses none of the scan's
 * state: its paths are made once at its start (path()'s buffers are the main thread's). */

#define LIB_CLIENTS 8
#define PAGE_DEFAULT 100
#define PAGE_MAX 500
#define NEXT_MAX 20000 /* search-next's songs walked at most (docs/libd.md#search-next) */

/* pending: its lyrics ID waits for a server (srv_run), and nothing more is read from it until it is answered; gen tells a
 * connection from a later one in the same slot */
static struct lclient { int fd, hello, watch, pending; unsigned gen; size_t n; char in[513]; } lc[LIB_CLIENTS];
static char lib_db[600], cat_db[600], stock_db[600], lib_passwd[600], lib_group[600], lib_sock[600], lib_ca[600], lib_webca[600],
    lib_net[600];

static void lenc(char *out, size_t room, const char *in) { /* Vamp API 1's percent-encoding (docs/platform/README.md) */
    static const char hex[] = "0123456789ABCDEF";
    size_t j = 0;
    for (const unsigned char *p = (const unsigned char *)(in ? in : ""); *p && j + 4 < room; ++p)
        if (*p < 0x21 || *p == '%' || *p == '"' || *p == '=' || *p == 0x7f) out[j++] = '%', out[j++] = hex[*p >> 4], out[j++] = hex[*p & 15];
        else out[j++] = (char)*p;
    out[j] = 0;
}

static void ldec(char *s) {
    char *o = s;
    for (; *s; ++s)
        if (*s == '%' && hexv(s[1]) >= 0 && hexv(s[2]) >= 0) *o++ = (char)(hexv(s[1]) << 4 | hexv(s[2])), s += 2;
        else *o++ = *s;
    *o = 0;
}

static void lsend(struct lclient *c, char *line, int n) { /* line's n bytes, the last of them its newline, or the client closed */
    for (int off = 0; off < n && c->fd >= 0;) {
        ssize_t w = send(c->fd, line + off, (size_t)(n - off), MSG_NOSIGNAL);
        if (w <= 0) {
            close(c->fd), c->fd = -1;
            return;
        }
        off += (int)w;
    }
}

static void lsay(struct lclient *c, const char *fmt, ...) { /* a whole line, or the client closed (2 s at most: SO_SNDTIMEO) */
    char line[4096];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line - 1, fmt, ap);
    va_end(ap);
    if (n < 0 || c->fd < 0) return;
    if (n > (int)sizeof line - 2) n = (int)sizeof line - 2;
    line[n++] = '\n';
    lsend(c, line, n);
}

/* SQLite's file: URI for a path (its %, ? and # escaped), read-only */
static void ro_uri(char *out, size_t room, const char *p) {
    size_t j = (size_t)snprintf(out, room, "file:");
    for (; *p && j + 4 < room; ++p)
        if (*p == '%' || *p == '?' || *p == '#') j += (size_t)snprintf(out + j, room - j, "%%%02X", (unsigned char)*p);
        else out[j++] = *p;
    snprintf(out + j, room - j, "?mode=ro");
}

static sqlite3 *lib_open(void) {
    char uri[1400];
    sqlite3 *d = 0;
    ro_uri(uri, sizeof uri, lib_db);
    /* read-only by the URI's mode=ro (the library and each file attached), not by the connection's flag, which would
     * refuse the in-memory stand-ins below too ("attempt to write a readonly database") */
    if (sqlite3_open_v2(uri, &d, SQLITE_OPEN_READWRITE | SQLITE_OPEN_URI, 0) != SQLITE_OK) return sqlite3_close(d), (sqlite3 *)0;
    sqlite3_busy_timeout(d, 2000);
    struct stat st;
    sqlite3_stmt *at = 0;
    ro_uri(uri, sizeof uri, cat_db);
    int cat = !stat(cat_db, &st) && sqlite3_prepare_v2(d, "attach database ? as cat", -1, &at, 0) == SQLITE_OK &&
              sqlite3_bind_text(at, 1, uri, -1, SQLITE_TRANSIENT) == SQLITE_OK && sqlite3_step(at) == SQLITE_DONE;
    sqlite3_finalize(at), at = 0;
    /* the Q2's own playlists, today's firmware's: stock's database.db playlist, read-only (docs/platform/library.md#the-q2s-playlists) */
    ro_uri(uri, sizeof uri, stock_db);
    int pl = !stat(stock_db, &st) && sqlite3_prepare_v2(d, "attach database ? as stock", -1, &at, 0) == SQLITE_OK &&
             sqlite3_bind_text(at, 1, uri, -1, SQLITE_TRANSIENT) == SQLITE_OK && sqlite3_step(at) == SQLITE_DONE;
    sqlite3_finalize(at), at = 0;
    if (pl && (sqlite3_prepare_v2(d, "select 1 from stock.sqlite_master where type = 'table' and name = 'playlist'", -1, &at, 0) != SQLITE_OK ||
               sqlite3_step(at) != SQLITE_ROW))
        pl = 0, exec_sql(d, "detach database stock");
    sqlite3_finalize(at);
    if (!pl && exec_sql(d, "attach database ':memory:' as stock; create table stock.playlist(id integer primary key, filename, fileurl,"
                           " name, cd_num int, time int, time_end int)"))
        return sqlite3_close(d), (sqlite3 *)0;
    if (!cat && exec_sql(d, "attach database ':memory:' as cat; create table cat.servertable(id int, filename, fileurl, album,"
                            " songer, style, name, composer, albumsonger, year int, track int, cd_num int, time int);"
                            " create table cat.servermeta(id integer primary key, app, sid, local);"
                            " create table cat.serverpl(app, pid, name); create table cat.serveritem(app, pid, pos int, sid, path)"))
        return sqlite3_close(d), (sqlite3 *)0;
    if (exec_sql(d, "create temp view s as"
                    " select id, name, songer, albumsonger, album, style, composer, year, track, cd_num,"
                    " max(time_end - time, 0) as time, 'card' as source,"
                    " fileurl, coalesce(nullif(albumsonger, ''), songer, '') as aa, '' as copy, '' as sid from main.songtable"
                    " union all select t.id, t.name, t.songer, t.albumsonger, t.album, t.style, t.composer, t.year, t.track,"
                    " t.cd_num, t.time, coalesce(m.app, ''), t.fileurl, coalesce(nullif(t.albumsonger, ''), t.songer, ''),"
                    " coalesce(m.local, ''), coalesce(m.sid, '') from cat.servertable t left join cat.servermeta m on m.id = t.id"))
        return sqlite3_close(d), (sqlite3 *)0;
    return d;
}

#define SONG_COLS "s.id, s.name, s.songer, s.albumsonger, s.album, s.style, s.composer, s.year, s.track, s.cd_num, s.time, s.source, s.copy, s.sid"
#define SONG_ORDER " order by s.aa collate nocase, s.album collate nocase, s.cd_num, s.track, s.name collate nocase, s.id"

static const char *col(sqlite3_stmt *st, int i) {
    const unsigned char *t = sqlite3_column_text(st, i);
    return t ? (const char *)t : "";
}

/* ---- a server song that cannot play now (docs/libd.md#songs-that-cannot-play) ----
 * Today's patch/catalogue.c path_unavailable, which greys the row: a server song with no offline copy while the
 * catalogue is not online, online being an app's server up (its /tmp/q2-<app>.state not server=down, catalogue_poll)
 * and a link, Wi-Fi joined or Smart Wi-Fi's radio off to be woken (smart_wifi_back), as lyrics fetch judges it with
 * no q2netd to ask counting as one. Looked at once a second at most. */
static int lrc_net(const char *cmd, char *out, size_t room);
static int cat_online(sqlite3 *d) {
    static long long at = -1;
    static int on;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    long long now = ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
    if (at >= 0 && now - at < 1000) return on;
    at = now, on = 0;
    sqlite3_stmt *st = 0;
    if (sqlite3_prepare_v2(d, "select distinct app from cat.servermeta", -1, &st, 0) == SQLITE_OK)
        while (!on && sqlite3_step(st) == SQLITE_ROW) {
            char f[700], line[200];
            snprintf(f, sizeof f, "%s/tmp/q2-%s.state", root, col(st, 0));
            FILE *g = fopen(f, "r");
            int down = 0;
            while (g && !down && fgets(line, sizeof line, g)) down = !strncmp(line, "server=down", 11);
            if (g) fclose(g);
            on = !down;
        }
    sqlite3_finalize(st);
    char w[400];
    if (on && !lrc_net("status", w, sizeof w) && !strncmp(w, "status ", 7))
        on = !strncmp(w, "status state=connected", 22) || (strstr(w, "state=off") && strstr(w, " smart=1"));
    return on;
}

static int sync_state(const char *app, const char *sid);
static void song_line(struct lclient *c, sqlite3_stmt *st) {
    char t[6][1200];
    for (int i = 0; i < 6; ++i) lenc(t[i], sizeof t[i], col(st, 1 + i));
    char src[200];
    lenc(src, sizeof src, col(st, 11));
    int away = strcmp(col(st, 11), "card") && !*col(st, 12) && !cat_online(sqlite3_db_handle(st));
    int sync = strcmp(col(st, 11), "card") ? sync_state(col(st, 11), col(st, 13)) : -1;
    lsay(c, "song id=%lld title=%s artist=%s albumartist=%s album=%s genre=%s composer=%s year=%d track=%d disc=%d time=%d source=%s%s%s",
         sqlite3_column_int64(st, 0), t[0], t[1], t[2], t[3], t[4], t[5], sqlite3_column_int(st, 7), sqlite3_column_int(st, 8),
         sqlite3_column_int(st, 9), sqlite3_column_int(st, 10), src, away ? " away=1" : "",
         sync == 0 ? " sync=0" : sync == 1 ? " sync=1" : "");
}

/* " away=1" for an album's or an artist's line that cannot play now, else "": today's patch/catalogue.c
 * group_unavailable, which greys Search's Albums and Artists rows and the Library's album rows. The catalogue not
 * online (cat_online), and no song of the name (an album's, or an artist's as its artist or album artist, case aside)
 * on the card or with an offline copy. By name, as today: ponytail: a server-only album sharing its name with a card
 * album (another artist's "Greatest Hits") is not away; telling them apart means judging by the line's album artist
 * too, which today's rows do not. *q is the statement, prepared at its first use; the caller finalizes it. */
static const char *group_away(sqlite3 *d, sqlite3_stmt **q, int artist, const char *name) {
    if (!*name || cat_online(d)) return "";
    if (!*q && sqlite3_prepare_v2(d, artist ? "select not exists (select 1 from s where (s.songer = ?1 collate nocase or"
                                              " s.albumsonger = ?1 collate nocase) and (s.source = 'card' or s.copy != ''))"
                                            : "select not exists (select 1 from s where s.album = ?1 collate nocase and"
                                              " (s.source = 'card' or s.copy != ''))", -1, q, 0) != SQLITE_OK)
        return sqlite3_finalize(*q), *q = 0, "";
    sqlite3_reset(*q);
    sqlite3_bind_text(*q, 1, name, -1, SQLITE_TRANSIENT);
    return sqlite3_step(*q) == SQLITE_ROW && sqlite3_column_int(*q, 0) ? " away=1" : "";
}

/* a command's key=value words: each key one of keys (vals[i] its value, decoded, or 0), from and count numbers; -1 when
 * a word is not one of them or a number is not one */
struct largs { const char *v[8]; long from, count; };
static int largs(char *rest, const char *const *keys, struct largs *a) {
    memset(a, 0, sizeof *a), a->count = PAGE_DEFAULT;
    for (char *w = strtok(rest, " "); w; w = strtok(0, " ")) {
        char *eq = strchr(w, '=');
        if (!eq || eq == w) return -1;
        *eq++ = 0;
        if (!strcmp(w, "from") || !strcmp(w, "count")) {
            char *end;
            long n = strtol(eq, &end, 10);
            if (!*eq || *end || !isdigit((unsigned char)*eq) || n < 0 || (!strcmp(w, "count") && (n < 1 || n > PAGE_MAX))) return -1;
            *(w[0] == 'f' ? &a->from : &a->count) = n;
            continue;
        }
        int k = 0;
        while (keys[k] && strcmp(keys[k], w)) ++k;
        if (!keys[k]) return -1;
        ldec(eq), a->v[k] = eq;
    }
    return 0;
}

/* runs sql (its ?s: the given texts in order, then the page's count and from when page), a song line a row */
static int songs_of(struct lclient *c, sqlite3 *d, const char *sql, const char *const *texts, int nt, const struct largs *page) {
    sqlite3_stmt *st = 0;
    if (sqlite3_prepare_v2(d, sql, -1, &st, 0) != SQLITE_OK) return say("Q2LIB/1: %s", sqlite3_errmsg(d)), -1;
    int b = 1;
    for (int i = 0; i < nt; ++i) sqlite3_bind_text(st, b++, texts[i], -1, SQLITE_TRANSIENT);
    if (page) sqlite3_bind_int64(st, b++, page->count), sqlite3_bind_int64(st, b++, page->from);
    while (c->fd >= 0 && sqlite3_step(st) == SQLITE_ROW) song_line(c, st);
    sqlite3_finalize(st);
    return 0;
}

/* ---- lyrics (docs/libd.md#lyrics) ----
 * A port of patch/lyrics.c's reading, kept to its rules: [mm:ss], [mm:ss.xx] or [mm:ss:xx] line stamps (several before a
 * line copy it once each, then the lines go in time order, a tie in the file's order), "<mm:ss.xx>" word stamps cut from
 * the text and kept (ms, byte offset) only on a line with exactly one line stamp, spaces trimmed at a line's ends, blank
 * lines and tag lines ("[ar:Ann]") dropped, the lines before the first stamped one dropped. */
#define LYRIC_MAX 65536
#define LYRIC_NO_TIME (-1)

struct lymark { int ms; unsigned at; };
struct lyline { int time, order; const char *text; unsigned first, n; };

/* A time at p between open and close; its milliseconds into *ms and its end, else 0 */
static char *ly_time(char *p, char open, char close, int *ms) {
    int mm = 0, ss = 0, frac = 0, scale = 100, digits = 0;
    if (*p++ != open) return 0;
    for (; *p >= '0' && *p <= '9' && digits < 4; ++digits) mm = mm * 10 + *p++ - '0';
    if (!digits || *p++ != ':') return 0;
    for (digits = 0; *p >= '0' && *p <= '9' && digits < 2; ++digits) ss = ss * 10 + *p++ - '0';
    if (digits != 2 || ss > 59) return 0;
    if (*p == '.' || *p == ':')
        for (++p; *p >= '0' && *p <= '9'; ++p, scale /= 10) frac += (*p - '0') * scale;
    if (*p++ != close) return 0;
    *ms = (mm * 60 + ss) * 1000 + frac;
    return p;
}

/* the line stamps leading *s into t (at most n), *s moved past them all; how many */
static int ly_stamps(char **s, int *t, int n) {
    int k = 0, ms;
    for (char *q; (q = ly_time(*s, '[', ']', &ms)); *s = q)
        if (k < n) t[k++] = ms;
    return k;
}

/* s with its word stamps cut out, in place; when keep, each one's ms and byte offset into m (up to cap, counted in *n) */
static void ly_words(char *s, struct lymark *m, unsigned cap, unsigned *n, int keep) {
    char *text = s, *o = s, *q;
    for (int ms; *s;)
        if ((q = ly_time(s, '<', '>', &ms))) {
            if (keep && *n < cap) m[(*n)++] = (struct lymark){ms, (unsigned)(o - text)};
            s = q;
        } else {
            *o++ = *s++;
        }
    *o = 0;
}

/* the bytes of the space at p (ASCII's, a no-break, ideographic or zero-width space, a byte-order mark), else 0 */
static int ly_space(const char *p) {
    const unsigned char *u = (const unsigned char *)p;
    if (*u == ' ' || *u == '\t' || *u == '\v' || *u == '\f') return 1;
    if (u[0] == 0xc2 && u[1] == 0xa0) return 2;
    return (u[0] == 0xe3 && u[1] == 0x80 && u[2] == 0x80) || (u[0] == 0xe2 && u[1] == 0x80 && u[2] == 0x8b) ||
                   (u[0] == 0xef && u[1] == 0xbb && u[2] == 0xbf)
               ? 3 : 0;
}

/* line without the spaces at either end, in place: its new start, and its n marks' offsets moved with it */
static char *ly_trim(char *line, struct lymark *m, unsigned n) {
    char *start = line, *end;
    int k;
    while ((k = ly_space(line))) line += k;
    for (end = line + strlen(line); end > line;)
        if (ly_space(end - 1) == 1) --end;
        else if (end - line >= 2 && ly_space(end - 2) == 2) end -= 2;
        else if (end - line >= 3 && ly_space(end - 3) == 3) end -= 3;
        else break;
    *end = 0;
    for (unsigned i = 0; i < n; ++i) {
        int at = (int)m[i].at - (int)(line - start);
        m[i].at = at < 0 ? 0 : at > end - line ? (unsigned)(end - line) : (unsigned)at;
    }
    return line;
}

static int ly_order(const void *a, const void *b) {
    const struct lyline *x = a, *y = b;
    return x->time != y->time ? (x->time > y->time) - (x->time < y->time) : x->order - y->order;
}

/* whether s is an LRC tag line such as "[ar:Name]" */
static int ly_idtag(const char *s) {
    const char *p = s + (*s == '[');
    while ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || *p == '#') ++p;
    return *s == '[' && p > s + 1 && *p == ':' && s[strlen(s) - 1] == ']';
}

/* text's lines, cut in place, into *lp, and their word marks into *mp, both calloc'd for the caller; how many lines, -1
 * out of memory. A line has LYRIC_NO_TIME when the text has no stamped line. */
static int ly_parse(char *text, struct lyline **lp, struct lymark **mp) {
    unsigned cap = 1, caps = 0, n = 0, nm = 0;
    for (const char *s = text; *s; ++s) cap += *s == '\n' || *s == '\r' || *s == '[', caps += *s == '<';
    struct lyline *l = *lp = calloc(cap, sizeof *l);
    struct lymark *m = *mp = calloc(caps + 1, sizeof *m);
    if (!l || !m) return -1;
    int synced = 0;
    for (char *s = text; *s;) {
        char *e = s, c, *line = s;
        int t[8], k;
        unsigned first;
        while (*e && *e != '\n' && *e != '\r') ++e;
        c = *e, *e = 0;
        if ((k = ly_stamps(&line, t, 8)) && !synced) synced = 1, n = 0; /* the lines before the first stamp go */
        first = nm;
        ly_words(line, m, caps, &nm, k == 1);
        line = ly_trim(line, m + first, nm - first);
        if (!*line) nm = first;
        for (int i = 0; i < (*line ? k ? k : !synced : 0) && n < cap; ++i)
            l[n] = (struct lyline){k ? t[i] : LYRIC_NO_TIME, (int)n, line, first, nm - first}, ++n;
        s = e + (c != 0) + (c == '\r' && e[1] == '\n');
    }
    if (synced) qsort(l, n, sizeof *l, ly_order);
    return (int)n;
}

/* whether the n bytes at s are UTF-8 */
static int ly_utf8(const unsigned char *s, size_t n) {
    for (size_t i = 0; i < n;) {
        int k = s[i] < 0x80 ? 1 : s[i] >= 0xc2 && s[i] < 0xe0 ? 2 : s[i] >= 0xe0 && s[i] < 0xf0 ? 3 : s[i] >= 0xf0 && s[i] < 0xf5 ? 4 : 0;
        if (!k || i + (size_t)k > n) return 0;
        for (int j = 1; j < k; ++j)
            if ((s[i + (size_t)j] & 0xc0) != 0x80) return 0;
        if ((k == 3 && s[i] == 0xe0 && s[i + 1] < 0xa0) || (k == 3 && s[i] == 0xed && s[i + 1] >= 0xa0) ||
            (k == 4 && ((s[i] == 0xf0 && s[i + 1] < 0x90) || (s[i] == 0xf4 && s[i + 1] >= 0x90))))
            return 0;
        i += (size_t)k;
    }
    return 1;
}

/* A text of n bytes (what a file or tag held, at most LYRIC_MAX of them) as UTF-8 without a byte-order mark, in a new
 * NUL-ended buffer: UTF-8 as it is, else from GB18030 as today's firmware reads it, through glibc's GB18030 gconv
 * module (the image carries that one alone, os/configs/vamp_q2_defconfig). Text that is not GB18030 either goes as its
 * bytes are. A character cut by the 64 KB limit is dropped. */
static char *ly_text(const char *in, size_t n) {
    char *out = malloc(2 * n + 8);
    if (!out) return 0;
    if (n >= 3 && !memcmp(in, "\xef\xbb\xbf", 3)) in += 3, n -= 3;
    for (size_t back = 1; n == LYRIC_MAX && back <= 3 && back <= n; ++back) { /* a character the limit cut: its lead byte and what follows go */
        unsigned char u = (unsigned char)in[n - back];
        if ((u & 0xc0) == 0x80) continue;
        if (u >= 0xc0 && (size_t)(u >= 0xf0 ? 4 : u >= 0xe0 ? 3 : 2) > back) n -= back;
        break;
    }
    size_t got = 0;
    int done = 0;
    iconv_t cd = ly_utf8((const unsigned char *)in, n) ? (iconv_t)-1 : iconv_open("UTF-8", "GB18030");
    if (cd != (iconv_t)-1) {
        char *ip = (char *)in, *op = out;
        size_t il = n, ol = 2 * n + 4;
        if (iconv(cd, &ip, &il, &op, &ol) != (size_t)-1) got = (size_t)(op - out), done = 1;
        iconv_close(cd);
    }
    if (!done) memcpy(out, in, n), got = n;
    out[got] = 0;
    return out;
}

/* path's first LYRIC_MAX bytes through ly_text; 0 when it is no file or holds nothing */
static char *ly_file(const char *file) {
    struct stat st;
    FILE *f = !stat(file, &st) && S_ISREG(st.st_mode) ? fopen(file, "rb") : 0;
    char *b = f ? malloc(LYRIC_MAX) : 0, *t = 0;
    if (b) {
        size_t n = fread(b, 1, LYRIC_MAX, f);
        t = n ? ly_text(b, n) : 0;
    }
    if (f) fclose(f);
    free(b);
    return t;
}

/* a song's lyrics tag as FFmpeg gives it: "lyrics" or "lyrics-xxx", else "UNSYNCEDLYRICS", names case aside; 0 for none */
static char *ly_tag(const char *file, const char *url) {
    struct song g;
    AVFormatContext *f = read_song(file, url, &g);
    char *t = 0;
    if (!f) return 0;
    AVDictionary *dicts[2] = {f->metadata, f->nb_streams ? f->streams[0]->metadata : 0};
    for (int pass = 0; pass < 2 && !t; ++pass)
        for (int d = 0; d < 2 && !t; ++d)
            for (AVDictionaryEntry *e = 0; dicts[d] && !t && (e = av_dict_get(dicts[d], "", e, AV_DICT_IGNORE_SUFFIX));)
                if (e->value && *e->value &&
                    (pass ? !strcasecmp(e->key, "unsyncedlyrics") : !strcasecmp(e->key, "lyrics") || !strncasecmp(e->key, "lyrics-", 7))) {
                    size_t n = strlen(e->value);
                    t = ly_text(e->value, n > LYRIC_MAX ? LYRIC_MAX : n);
                }
    avformat_close_input(&f);
    return t;
}

/* the lyrics of the song at url (a card path): its sidecar's lines (.lrc, then .LRC), else its tag's, parsed into *tp
 * (the text the lines point into), *lp and *mp for the caller to free, *source which answered; how many lines, 0 none */
static int ly_read(const char *url, char **tp, struct lyline **lp, struct lymark **mp, const char **source) {
    char side[800], *text = 0, *dot;
    struct lyline *l = 0;
    struct lymark *m = 0;
    int n = 0;
    snprintf(side, sizeof side, "%s%s", root, url);
    dot = strrchr(side, '.');
    if (!dot || strchr(dot, '/')) dot = side + strlen(side);
    for (int i = 0; i < 3 && n <= 0; ++i) {
        free(text), free(l), free(m);
        text = 0, l = 0, m = 0, n = 0;
        if (i < 2) {
            if ((size_t)(dot - side) + 5 > sizeof side) continue;
            strcpy(dot, i ? ".LRC" : ".lrc");
            text = ly_file(side);
            *source = "file";
        } else {
            snprintf(side, sizeof side, "%s%s", root, url);
            text = ly_tag(side, url);
            *source = "tag";
        }
        if (!text || (n = ly_parse(text, &l, &m)) <= 0) {
            n = 0;
            continue;
        }
        if (l[0].time == LYRIC_NO_TIME && i < 2) { /* a plain sidecar: its tag lines are no lyrics */
            int k = 0;
            for (int j = 0; j < n; ++j)
                if (!ly_idtag(l[j].text)) l[k++] = l[j];
            n = k;
        }
    }
    *tp = text, *lp = l, *mp = m;
    return n;
}

/* lyrics ID's answer (docs/platform/library.md#q2lib1-the-library-socket) for n lines (none: err none) */
static void ly_say(struct lclient *c, long long id, const char *source, const struct lyline *l, const struct lymark *m, int n) {
    if (n <= 0) return lsay(c, "err none");
    unsigned marks = 0;
    size_t room = 64;
    for (int i = 0; i < n; ++i) marks += l[i].n, room += 3 * strlen(l[i].text) + 40 + 24 * (size_t)l[i].n;
    lsay(c, "lyrics id=%lld kind=%s source=%s lines=%d", id, marks ? "word" : l[0].time == LYRIC_NO_TIME ? "plain" : "line", source, n);
    char *b = malloc(room);
    for (int i = 0; b && i < n && c->fd >= 0; ++i) {
        size_t j = (size_t)sprintf(b, "line at=%d text=", l[i].time);
        lenc(b + j, room - j, l[i].text);
        j += strlen(b + j);
        j += (size_t)sprintf(b + j, " words=");
        for (unsigned w = 0; w < l[i].n; ++w) j += (size_t)sprintf(b + j, "%s%d:%u", w ? "," : "", m[l[i].first + w].ms, m[l[i].first + w].at);
        b[j++] = '\n';
        lsend(c, b, (int)j);
    }
    free(b);
    lsay(c, "ok");
}

/* a card song's lyrics ID: its sidecar's lines, else its tag's */
static void lyrics_say(struct lclient *c, long long id, const char *url) {
    char *text;
    struct lyline *l;
    struct lymark *m;
    const char *source = "file";
    int n = ly_read(url, &text, &l, &m, &source);
    ly_say(c, id, source, l, m, n);
    free(text), free(l), free(m);
}

/* ---- lyrics from LRCLIB: lyrics fetch (docs/libd.md#lyrics-from-lrclib) ----
 * patch/onlinematch.c's lookup, the same request, choice and file: LRCLIB's search by title and artist (lrclib_url),
 * the first result with syncedLyrics less its opening credits (lrc_body), asked again without accents when that finds
 * none (lrc_fold), written beside the song as <path less extension>.lrc, UTF-8 with a byte-order mark, through .part
 * renamed once whole (album_lyrics). One worker thread takes the fetches in the order asked; each song's outcome goes
 * to the watching clients as a line, through a queue the socket's thread drains (only it writes to clients). */
#define LRCLIB_MAX (512 << 10) /* onlinematch.c's: up to 20 results, each with plain and synced text */
#define LRC_CONNECT_S 10       /* onlinematch.c easy(): CONNECTTIMEOUT 10, TIMEOUT 20 */
#define LRC_TOTAL_S 20
#define LRC_BUSY_TRIES 3       /* onlinematch.c LJ_BUSY_TRIES: requests for a song while LRCLIB answers busy */
#define LRC_RETRY_MS 2000      /* onlinematch.c LJ_RETRY_US: twice the moment LRCLIB's busy reply asks for */
#define LRC_OFFLINE_RUN 2      /* onlinematch.c LJ_OFFLINE_RUN: songs in a row LRCLIB never answered end an album */
#define LRC_JOBS 16            /* fetches waiting; past it, err busy */
#define LRC_ALBUM_MAX 500
#define LRC_HOLD_S 60          /* Q2NET/1 hold before each request: the radio stays up while a job runs */
#define LRC_LINK_WAIT_MS 15000 /* Smart Wi-Fi's radio woken for a fetch has this long to join (q2playd's LINK_WAIT_MS) */
#define LRC_UA "Vamp (https://github.com/312-dev/q2-coda)" /* as LRCLIB asks: the app and its home */

/* a song's outcome; the names are the watch line's state= */
enum { LRC_SAVED, LRC_NONE, LRC_HAD, LRC_OFFLINE, LRC_BUSY, LRC_CARD };
static const char *const LRC_STATE[] = {"saved", "none", "had", "offline", "busy", "unwritable"};
static const char *lrclib_search_url = "https://lrclib.net/api/search";

/* onlinematch.c lrclib_url: the search URL for title and artist, both percent-encoded but for letters, digits and
 * -._~; 0 if it does not fit in n */
static int lrc_url(char *out, size_t n, const char *title, const char *artist) {
    static const char hex[] = "0123456789ABCDEF";
    const char *part[] = {lrclib_search_url, "?track_name=", title, "&artist_name=", artist};
    size_t at = 0;
    for (int i = 0; i < 5; ++i)
        for (const unsigned char *s = (const unsigned char *)part[i]; *s; ++s) {
            int keep = (i != 2 && i != 4) || (*s >= '0' && *s <= '9') || ((*s | 32) >= 'a' && (*s | 32) <= 'z') || *s == '-' ||
                       *s == '.' || *s == '_' || *s == '~';
            if (at + (keep ? 1 : 3) >= n) return 0;
            if (keep) out[at++] = (char)*s;
            else out[at++] = '%', out[at++] = hex[*s >> 4], out[at++] = hex[*s & 15];
        }
    out[at] = 0;
    return 1;
}

/* onlinematch.c lrc_body: t past its opening credit lines ("[00:01.00] Mix Engineer : Name", NetEase's style, which
 * LRCLIB keeps): each line, up to the first sung one, whose text holds " : ", and any blank line before one. A tag
 * line such as [offset:...] ends the search, so it stays; lyrics with no sung line at all come back empty. */
static const char *lrc_body(const char *t) {
    const char *line = t;
    while (*line) {
        const char *text = line, *end = line;
        while (*end && *end != '\n') ++end;
        while (*text == '[' && text[1] >= '0' && text[1] <= '9') { /* the line's [mm:ss.xx] times */
            const char *c = text;
            while (c < end && *c != ']') ++c;
            if (c == end) break;
            text = c + 1;
        }
        int credit = 0, blank = 1;
        for (const char *c = text; c < end; ++c) {
            if (*c != ' ' && *c != '\r') blank = 0;
            if (c[0] == ' ' && c + 2 < end && c[1] == ':' && c[2] == ' ') credit = 1;
        }
        if (!credit && !blank) return t; /* the first sung line, or a tag */
        line = *end ? end + 1 : end;
        if (credit) t = line;
    }
    return line;
}

/* onlinematch.c lrc_fold: s without accents, to out: each Latin letter of U+00C0-U+017F and U+1E00-U+1EFF
 * (Vietnamese's among them) and Vietnamese's ơ and ư as its plain letter, a stroke or ligature too (ł l, ø o, đ d,
 * æ ae, ß ss, þ th), and combining marks dropped; other text as it is. LRCLIB's search folds é but not ł or ø. Never
 * longer than s; 0 if it does not fit in n. */
static int lrc_fold(char *out, size_t n, const char *s) {
    /* A letter for each code point; '.' kept, a digit a wide[] pair (tools: Python's NFD bases). */
    static const char latin[] = "AAAAAA0CEEEEIIIIDNOOOOO.OUUUUY24aaaaaa1ceeeeiiiidnooooo.ouuuuy3y"
                                "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIi56JjKkkLlLlLlLlLlNnNnNnnNnOoOoOo78"
                                "RrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs"; /* U+00C0-U+017F */
    static const char ext[] = "AaBbBbBbCcDdDdDdDdDdEeEeEeEeEeFfGgHhHhHhHhHhIiIiKkKkKkLlLlLlLlMmMmMmNnNnNnNnOoOoOoOo"
                              "PpPpRrRrRrRrSsSsSsSsSsTtTtTtTtUuUuUuUuUuVvVvWwWwWwWwWwXxXxYyZzZzZzhtwy......AaAaAaAa"
                              "AaAaAaAaAaAaAaAaEeEeEeEeEeEeEeEeIiIiOoOoOoOoOoOoOoOoOoOoOoOoUuUuUuUuUuUuUuYyYyYyYy......"; /* U+1E00-U+1EFF */
    static const char wide[][3] = {"AE", "ae", "TH", "th", "ss", "IJ", "ij", "OE", "oe"};
    size_t at = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p;) {
        unsigned c = *p, len = 1;
        if (c >= 0xc0 && c < 0xe0 && (p[1] & 0xc0) == 0x80) c = (c & 0x1f) << 6 | (p[1] & 0x3f), len = 2;
        else if (c >= 0xe0 && c < 0xf0 && (p[1] & 0xc0) == 0x80 && (p[2] & 0xc0) == 0x80)
            c = (c & 0x0f) << 12 | (p[1] & 0x3f) << 6 | (p[2] & 0x3f), len = 3;
        char k = len == 1                    ? '.' /* ASCII, or a byte not decoded here */
                 : c >= 0xc0 && c < 0x180    ? latin[c - 0xc0]
                 : c >= 0x1e00 && c < 0x1f00 ? ext[c - 0x1e00]
                 : c == 0x1a0 || c == 0x1af  ? (c == 0x1a0 ? 'O' : 'U')
                 : c == 0x1a1 || c == 0x1b0  ? (c == 0x1a1 ? 'o' : 'u')
                 : c >= 0x300 && c < 0x370   ? 0 /* combining marks */
                                             : '.';
        const char *to = k >= '0' && k <= '8' ? wide[k - '0'] : 0;
        size_t w = k == '.' ? len : to ? 2 : k != 0;
        if (at + w >= n) return 0;
        if (k == '.') memcpy(out + at, p, len);
        else if (to) memcpy(out + at, to, 2);
        else if (k) out[at] = k;
        at += w, p += len;
    }
    out[at] = 0;
    return 1;
}

/* onlinematch.c lrc_path: path with its file name's extension (or none) replaced by ext; 0 if it does not fit in n */
static int lrc_path(char *out, size_t n, const char *p, const char *ext) {
    const char *name = strrchr(p, '/'), *dot;
    name = name ? name + 1 : p;
    dot = strrchr(name, '.');
    size_t keep = dot && dot > name ? (size_t)(dot - p) : strlen(p), e = strlen(ext);
    if (keep + e >= n) return 0;
    memcpy(out, p, keep);
    memcpy(out + keep, ext, e + 1);
    return 1;
}

static long long lrc_now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* the socket and the time every wait of one request must end by (LRC_TOTAL_S from its start, onlinematch.c's TIMEOUT) */
struct lrc_io { int fd; long long until; };

static int lrc_tcp(const char *host, const char *port, long long until) {
    struct addrinfo hints = {.ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM}, *res, *a;
    int fd = -1;
    if (getaddrinfo(host, port, &hints, &res)) return -1;
    for (a = res; a && fd < 0; a = a->ai_next) {
        fd = socket(a->ai_family, a->ai_socktype | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (fd < 0) continue;
        struct pollfd pf = {.fd = fd, .events = POLLOUT};
        int err = 0;
        long long left = until - lrc_now_ms();
        socklen_t el = sizeof err;
        if ((connect(fd, a->ai_addr, a->ai_addrlen) && errno != EINPROGRESS) || left <= 0 ||
            poll(&pf, 1, (int)(left < LRC_CONNECT_S * 1000 ? left : LRC_CONNECT_S * 1000)) != 1 ||
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) || err)
            close(fd), fd = -1;
    }
    freeaddrinfo(res);
    if (fd >= 0) fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
    return fd;
}

/* mbedTLS's I/O on the socket (the image's mbedTLS has no net module, as q2scrobd's), a read waiting until io->until */
static int lrc_send(void *ctx, const unsigned char *b, size_t n) {
    ssize_t w = send(((struct lrc_io *)ctx)->fd, b, n, MSG_NOSIGNAL);
    return w >= 0 ? (int)w : errno == EINTR ? MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_NET_SEND_FAILED;
}

static int lrc_recv(void *ctx, unsigned char *b, size_t n) {
    struct lrc_io *io = ctx;
    struct pollfd pf = {.fd = io->fd, .events = POLLIN};
    long long left = io->until - lrc_now_ms();
    int r = left > 0 ? poll(&pf, 1, (int)left) : 0;
    if (r == 0) return MBEDTLS_ERR_SSL_TIMEOUT;
    if (r < 0) return errno == EINTR ? MBEDTLS_ERR_SSL_WANT_READ : MBEDTLS_ERR_NET_RECV_FAILED;
    ssize_t got = recv(pf.fd, b, n, 0);
    return got >= 0 ? (int)got : errno == EINTR ? MBEDTLS_ERR_SSL_WANT_READ : MBEDTLS_ERR_NET_RECV_FAILED;
}

/* a header's value in the head hdr (its lines after the status line, each ending \r\n), 0 when it has none */
static const char *lrc_header(const char *hdr, const char *name, char *out, size_t room) {
    size_t k = strlen(name);
    for (const char *l = strstr(hdr, "\r\n"); l && l[2]; l = strstr(l + 2, "\r\n"))
        if (!strncasecmp(l + 2, name, k) && l[2 + k] == ':') {
            const char *v = l + 3 + k;
            while (*v == ' ' || *v == '\t') v++;
            snprintf(out, room, "%.*s", (int)strcspn(v, "\r\n"), v);
            return out;
        }
    return 0;
}

/* a chunked body of n bytes at b decoded in place; its length, -1 when it is cut short or not chunks */
static long lrc_unchunk(char *b, size_t n) {
    size_t in = 0, out = 0;
    for (;;) {
        char *end;
        if (in >= n || !isxdigit((unsigned char)b[in])) return -1;
        unsigned long k = strtoul(b + in, &end, 16);
        char *nl = memchr(end, '\n', n - (size_t)(end - b));
        if (!nl) return -1;
        in = (size_t)(nl - b) + 1;
        if (!k) return (long)out;
        if (k > n - in) return -1;
        memmove(b + out, b + in, k);
        out += k, in += k;
        if (in < n && b[in] == '\r') ++in;
        if (in < n && b[in] == '\n') ++in;
    }
}

/* url's answer, over TLS verified against the CA file ca for https:// (plain http:// is a server app's on a private
 * address, srv_base): its body, NUL-ended, under LRCLIB_MAX bytes, to free; 0 when no whole answer came (no
 * link, TLS refused, LRC_TOTAL_S passed, too big), as onlinematch.c get() fails a transfer. Any HTTP status is an
 * answer: LRCLIB's 503 is told by its body. */
static char *lrc_get(const char *url, const char *ca) {
    int tls = !strncmp(url, "https://", 8);
    char host[256], port[8], where[6400];
    const char *h = url + (tls ? 8 : 7), *slash, *colon;
    if (!tls && strncmp(url, "http://", 7)) return 0;
    snprintf(port, sizeof port, "%s", tls ? "443" : "80");
    if (!(slash = strchr(h, '/'))) slash = h + strlen(h);
    colon = memchr(h, ':', (size_t)(slash - h));
    snprintf(host, sizeof host, "%.*s", (int)((colon ? colon : slash) - h), h);
    if (colon) snprintf(port, sizeof port, "%.*s", (int)(slash - colon - 1), colon + 1);
    snprintf(where, sizeof where, "%s", *slash ? slash : "/");
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_x509_crt chain;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_entropy_context ent;
    struct lrc_io io = {-1, lrc_now_ms() + LRC_TOTAL_S * 1000};
    mbedtls_ssl_init(&ssl), mbedtls_ssl_config_init(&conf), mbedtls_x509_crt_init(&chain), mbedtls_ctr_drbg_init(&drbg);
    mbedtls_entropy_init(&ent);
    psa_crypto_init();
    size_t room = LRCLIB_MAX + 16384, got = 0; /* the body and a head */
    char req[6800], *all = malloc(room + 1), *body = 0;
    int n = snprintf(req, sizeof req, "GET %s HTTP/1.1\r\nHost: %s%s%s\r\nUser-Agent: " LRC_UA "\r\nAccept: application/json\r\n"
                     "Connection: close\r\n\r\n", where, host, colon ? ":" : "", colon ? port : "");
    int ok = all && n > 0 && n < (int)sizeof req &&
             (!tls || (!mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &ent, (const unsigned char *)"q2libd", 6) &&
                       mbedtls_x509_crt_parse_file(&chain, ca) >= 0 &&
                       !mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT)));
    if (ok && tls) {
        mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_REQUIRED);
        mbedtls_ssl_conf_ca_chain(&conf, &chain, 0);
        mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &drbg);
        ok = !mbedtls_ssl_setup(&ssl, &conf) && !mbedtls_ssl_set_hostname(&ssl, host);
    }
    if (ok) ok = (io.fd = lrc_tcp(host, port, io.until)) >= 0;
    if (ok && tls) {
        mbedtls_ssl_set_bio(&ssl, &io, lrc_send, lrc_recv, 0);
        int r;
        while ((r = mbedtls_ssl_handshake(&ssl)) == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) {
        }
        if (r) say("lyrics: %s: TLS refused (-0x%x)", host, (unsigned)-r), ok = 0;
    }
    for (int off = 0; ok && off < n;) { /* plain http's send and recv answer as mbedTLS's do */
        const unsigned char *b = (const unsigned char *)req + off;
        int w = tls ? mbedtls_ssl_write(&ssl, b, (size_t)(n - off)) : lrc_send(&io, b, (size_t)(n - off));
        if (w > 0) off += w;
        else if (w != MBEDTLS_ERR_SSL_WANT_WRITE) ok = 0;
    }
    int r = 0;
    while (ok && got < room &&
           ((r = tls ? mbedtls_ssl_read(&ssl, (unsigned char *)all + got, room - got) : lrc_recv(&io, (unsigned char *)all + got, room - got)) > 0 ||
            r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET))
        if (r > 0) got += (size_t)r;
    /* the whole answer: the server closed, or its length or last chunk says so (checked below) */
    if (ok && (got == room || r == MBEDTLS_ERR_SSL_TIMEOUT)) ok = 0;
    if (ok) {
        all[got] = 0;
        char *end = strstr(all, "\r\n\r\n"), v[64];
        if (strncmp(all, "HTTP/1.", 7) || !end) ok = 0;
        if (ok) {
            end[2] = 0; /* the head's lines, each ending \r\n */
            char *b = end + 4;
            long len = (long)(got - (size_t)(b - all));
            if (lrc_header(all, "Transfer-Encoding", v, sizeof v) && strcasestr(v, "chunked")) len = lrc_unchunk(b, (size_t)len);
            else if (lrc_header(all, "Content-Length", v, sizeof v)) len = strtol(v, 0, 10) <= len ? strtol(v, 0, 10) : -1;
            if (len < 0 || len >= LRCLIB_MAX) ok = 0;
            else if ((body = malloc((size_t)len + 1))) memcpy(body, b, (size_t)len), body[len] = 0;
        }
        if (tls) mbedtls_ssl_close_notify(&ssl);
    }
    if (io.fd >= 0) close(io.fd);
    free(all);
    mbedtls_ssl_free(&ssl), mbedtls_ssl_config_free(&conf), mbedtls_x509_crt_free(&chain);
    mbedtls_ctr_drbg_free(&drbg), mbedtls_entropy_free(&ent);
    return body;
}

/* JSON, as much as onlinematch.c's cJSON reads of LRCLIB's answer: the value at *p skipped (*p past it), 0 when it is
 * not JSON; with out, a string's value decoded to UTF-8 into a new buffer (it ends at a \u0000, as cJSON's C string) */
static void js_ws(const char **p) {
    while (**p == ' ' || **p == '\t' || **p == '\n' || **p == '\r') ++*p;
}

static unsigned js_hex4(const char *s) { /* 0x10000 when s is not four hex digits */
    unsigned v = 0;
    for (int i = 0; i < 4; ++i) {
        int d = hexv(s[i]);
        if (d < 0) return 0x10000;
        v = v << 4 | (unsigned)d;
    }
    return v;
}

static int js_string(const char **p, char **out) {
    const char *s = *p + 1;
    char *o = 0;
    size_t k = 0;
    if (**p != '"') return 0;
    if (out) {
        const char *e = s;
        while (*e && *e != '"') e += *e == '\\' && e[1] ? 2 : 1;
        if (!(o = *out = malloc((size_t)(e - s) + 1))) return 0;
    }
    while (*s != '"') {
        unsigned c = (unsigned char)*s++;
        if (!c) goto bad;
        if (c == '\\') {
            char e = *s++;
            c = e == 'b' ? '\b' : e == 'f' ? '\f' : e == 'n' ? '\n' : e == 'r' ? '\r' : e == 't' ? '\t' : e == '"' || e == '\\' || e == '/' ? (unsigned)e : 0;
            if (e == 'u') {
                if ((c = js_hex4(s)) > 0xffff) goto bad;
                s += 4;
                if (c >= 0xd800 && c < 0xdc00 && s[0] == '\\' && s[1] == 'u') { /* a surrogate pair */
                    unsigned lo = js_hex4(s + 2);
                    if (lo >= 0xdc00 && lo < 0xe000) c = 0x10000 + ((c - 0xd800) << 10) + (lo - 0xdc00), s += 6;
                }
                if (o && c < 0x80) o[k++] = (char)c;
                else if (o && c < 0x800) o[k++] = (char)(0xc0 | c >> 6), o[k++] = (char)(0x80 | (c & 0x3f));
                else if (o && c < 0x10000) o[k++] = (char)(0xe0 | c >> 12), o[k++] = (char)(0x80 | (c >> 6 & 0x3f)), o[k++] = (char)(0x80 | (c & 0x3f));
                else if (o) o[k++] = (char)(0xf0 | c >> 18), o[k++] = (char)(0x80 | (c >> 12 & 0x3f)), o[k++] = (char)(0x80 | (c >> 6 & 0x3f)), o[k++] = (char)(0x80 | (c & 0x3f));
                continue;
            }
            if (!c) goto bad;
        }
        if (o) o[k++] = (char)c;
    }
    if (o) o[k] = 0; /* never longer than the text: each escape is at least as long as what it decodes to */
    *p = s + 1;
    return 1;
bad:
    free(o);
    if (out) *out = 0;
    return 0;
}

static int js_value(const char **p, int depth) {
    js_ws(p);
    char c = **p;
    if (c == '"') return js_string(p, 0);
    if (c == '{' || c == '[') {
        if (depth > 64) return 0;
        ++*p, js_ws(p);
        if (**p == (c == '{' ? '}' : ']')) return ++*p, 1;
        for (;;) {
            if (c == '{') {
                js_ws(p);
                if (!js_string(p, 0)) return 0;
                js_ws(p);
                if (*(*p)++ != ':') return 0;
            }
            if (!js_value(p, depth + 1)) return 0;
            js_ws(p);
            if (**p == ',') { ++*p; continue; }
            if (**p != (c == '{' ? '}' : ']')) return 0;
            return ++*p, 1;
        }
    }
    for (const char *const *w = (const char *const[]){"true", "false", "null", 0}; *w; ++w)
        if (!strncmp(*p, *w, strlen(*w))) return *p += strlen(*w), 1;
    const char *s = *p;
    if (*s == '-') ++s;
    if (!isdigit((unsigned char)*s)) return 0;
    while (isdigit((unsigned char)*s)) ++s;
    if (*s == '.') for (++s; isdigit((unsigned char)*s);) ++s;
    if (*s == 'e' || *s == 'E') {
        ++s;
        if (*s == '+' || *s == '-') ++s;
        while (isdigit((unsigned char)*s)) ++s;
    }
    return *p = s, 1;
}

/* the object at p's first member named name (case aside, as cJSON_GetObjectItem): its string value, new, or 0 */
static char *js_member(const char *p, const char *name) {
    char *key = 0, *v = 0;
    if (*p != '{') return 0;
    ++p, js_ws(&p);
    while (*p == '"' && js_string(&p, &key)) {
        js_ws(&p), ++p, js_ws(&p); /* the ':' */
        int match = !strcasecmp(key, name);
        free(key), key = 0;
        if (match) return *p == '"' && js_string(&p, &v) ? v : 0;
        if (!js_value(&p, 1)) return 0;
        js_ws(&p);
        if (*p == ',') ++p, js_ws(&p);
    }
    return 0;
}

/* onlinematch.c lrclib_search: the first result for title and artist with synced lyrics, less its opening credits,
 * to out, a BOM before it: LRC_SAVED, LRC_NONE, LRC_OFFLINE when LRCLIB never answered, LRC_BUSY when it answered
 * with no results array (an error object, its 503 "ServerOverloaded"), LRC_CARD when out could not be written. An
 * answer that is not JSON has no results. */
static int lrc_search(const char *title, const char *artist, const char *out) {
    char url[3 * 2048 + 200];
    int found = LRC_NONE;
    if (!*title || !lrc_url(url, sizeof url, title, artist)) return LRC_NONE;
    char *body = lrc_get(url, lib_ca);
    if (!body) return LRC_OFFLINE;
    if (*body != '[') return free(body), LRC_BUSY; /* the search's results are an array, even when empty */
    const char *p = body;
    if (js_value(&p, 0)) {
        p = body + 1;
        for (js_ws(&p); found == LRC_NONE && *p && *p != ']';) {
            const char *item = p;
            if (!js_value(&p, 1)) break;
            char *synced = js_member(item, "syncedLyrics");
            const char *text = synced ? lrc_body(synced) : 0;
            FILE *f = text && *text ? fopen(out, "w") : 0;
            if (text && *text && !f) found = LRC_CARD;
            if (f) {
                fputs("\xef\xbb\xbf", f), fputs(text, f);
                found = fclose(f) ? LRC_CARD : LRC_SAVED; /* a failed write shows at close */
            }
            free(synced);
            js_ws(&p);
            if (*p == ',') ++p, js_ws(&p);
        }
    }
    free(body);
    return found;
}

/* onlinematch.c lrclib: lrc_search for title and artist, else, when that finds none and taking their accents off
 * changes them, for those: LRCLIB has some songs only under the plain names */
static int lrc_lookup(const char *title, const char *artist, const char *out) {
    char t[2048], a[2048];
    int found = lrc_search(title, artist, out);
    if (found != LRC_NONE || !lrc_fold(t, sizeof t, title) || !lrc_fold(a, sizeof a, artist) || (!strcmp(t, title) && !strcmp(a, artist)))
        return found;
    return lrc_search(t, a, out);
}

/* One Q2NET/1 command (docs/platform/network.md), as q2playd's net_ask: its answer line into out, 0; -1 with no q2netd */
static int lrc_net(const char *cmd, char *out, size_t room) {
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    if (strlen(lib_net) >= sizeof a.sun_path) return -1;
    memcpy(a.sun_path, lib_net, strlen(lib_net) + 1);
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

/* Wi-Fi joined for a fetch, as q2playd's link_state and onlinematch.c's need_link judge it: 1 joined, or no q2netd to
 * ask (the request then finds out); Smart Wi-Fi's radio off is woken and given LRC_LINK_WAIT_MS to join; 0 no link */
static int lrc_link(void) {
    char s[400];
    if (lrc_net("status", s, sizeof s) || strncmp(s, "status ", 7)) return 1;
    if (!strncmp(s, "status state=connected", 22)) return 1;
    if (!strstr(s, "state=off") || !strstr(s, " smart=1")) return 0;
    lrc_net("wake", s, sizeof s);
    for (long long until = lrc_now_ms() + LRC_LINK_WAIT_MS; lrc_now_ms() < until;) {
        usleep(250000);
        if (!lrc_net("status", s, sizeof s) && !strncmp(s, "status state=connected", 22)) return 1;
    }
    return 0;
}

/* a fetch: one song (album 0), or an album's songs in its order with the album and artist it was asked by */
struct lrc_song { long long id; char *path, *title, *artist; };
struct lrc_job { struct lrc_job *next; int album, n; char *name, *by; struct lrc_song s[]; };
static struct { pthread_mutex_t mu; pthread_cond_t cv; struct lrc_job *head, *tail; int jobs; char **ev; int nev, cap; int wake[2]; } lq = {
    PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0, 0, 0, 0, 0, 0, {-1, -1}};

static void lrc_free(struct lrc_job *j) {
    for (int i = 0; j && i < j->n; ++i) free(j->s[i].path), free(j->s[i].title), free(j->s[i].artist);
    if (j) free(j->name), free(j->by);
    free(j);
}

/* a watch line for the socket's thread to send */
static void lrc_tell(const char *fmt, ...) {
    char *line = 0;
    va_list ap;
    va_start(ap, fmt);
    int n = vasprintf(&line, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    pthread_mutex_lock(&lq.mu);
    if (lq.nev == lq.cap) {
        char **more = realloc(lq.ev, (size_t)(lq.cap * 2 + 8) * sizeof *more);
        if (more) lq.ev = more, lq.cap = lq.cap * 2 + 8;
    }
    if (lq.nev < lq.cap) lq.ev[lq.nev++] = line, line = 0;
    pthread_mutex_unlock(&lq.mu);
    free(line);
    if (lq.wake[1] >= 0 && write(lq.wake[1], "", 1) < 0) { /* the pipe full: a wake is already waiting */
    }
}

/* onlinematch.c album_lyrics for a job: each song asked on its own; in an album one with a .lrc (or .LRC) already is
 * left as it is (had), while a single song's is replaced; a file gone since it was asked is passed over. A busy answer
 * is asked again after LRC_RETRY_MS, LRC_BUSY_TRIES requests in all; an unanswered request is asked once more after
 * LRCLIB has answered in this job. LRC_OFFLINE_RUN songs unanswered (or still busy) in a row end the job, as does a
 * card that cannot be written, and the songs not asked then take the job's end as theirs; no Wi-Fi link ends it
 * before the first. An album ends with its line: the end and album_note's counts. */
static void lrc_run(struct lrc_job *j) {
    char lrc[1200], upper[1200], part[1220], st[400], hold[32];
    int stop = lrc_link() ? -1 : LRC_OFFLINE, answered = 0, unanswered = 0, saved = 0, none = 0, had = 0, failed = 0;
    snprintf(hold, sizeof hold, "hold %d", LRC_HOLD_S);
    for (int i = 0; i < j->n; ++i) {
        const struct lrc_song *s = &j->s[i];
        int got = LRC_OFFLINE, busy = 0, lost = 0;
        if (stop >= 0) {
            lrc_tell("lyrics id=%lld state=%s", s->id, LRC_STATE[stop]);
            continue;
        }
        if (access(s->path, F_OK)) continue;
        if (!lrc_path(lrc, sizeof lrc, s->path, ".lrc") || !lrc_path(upper, sizeof upper, s->path, ".LRC")) {
            ++failed;
            lrc_tell("lyrics id=%lld state=%s", s->id, LRC_STATE[LRC_CARD]);
            continue;
        }
        if (j->album && (!access(lrc, F_OK) || !access(upper, F_OK))) {
            ++had;
            lrc_tell("lyrics id=%lld state=%s", s->id, LRC_STATE[LRC_HAD]);
            continue;
        }
        snprintf(part, sizeof part, "%s.part", lrc);
        for (;;) {
            lrc_net(hold, st, sizeof st); /* none without q2netd */
            got = lrc_lookup(s->title, s->artist, part);
            if (got == LRC_BUSY) answered = 1; /* there, just busy */
            if (!(got == LRC_BUSY ? ++busy < LRC_BUSY_TRIES : got == LRC_OFFLINE && answered && !lost++)) break;
            usleep(LRC_RETRY_MS * 1000);
        }
        if (got == LRC_SAVED && !rename(part, lrc)) {
            ++saved, answered = 1, unanswered = 0;
            lrc_tell("lyrics id=%lld state=%s", s->id, LRC_STATE[LRC_SAVED]);
            continue;
        }
        unlink(part); /* what a failed or unrenamed write left */
        if (got == LRC_SAVED || got == LRC_CARD) {
            stop = LRC_CARD;
            lrc_tell("lyrics id=%lld state=%s", s->id, LRC_STATE[LRC_CARD]);
        } else if (got == LRC_OFFLINE || got == LRC_BUSY) {
            ++failed;
            if (++unanswered >= LRC_OFFLINE_RUN) stop = LRC_OFFLINE;
            lrc_tell("lyrics id=%lld state=%s", s->id, LRC_STATE[got]);
        } else {
            ++none, answered = 1, unanswered = 0; /* LRCLIB has no synced lyrics for it */
            lrc_tell("lyrics id=%lld state=%s", s->id, LRC_STATE[LRC_NONE]);
        }
    }
    if (j->album) {
        char al[1200], by[1200];
        lenc(al, sizeof al, j->name), lenc(by, sizeof by, j->by);
        lrc_tell("lyrics album=%s artist=%s state=%s saved=%d none=%d had=%d failed=%d", al, by,
                 stop < 0 ? "done" : LRC_STATE[stop], saved, none, had, failed);
    }
}

static void *lrc_worker(void *unused) {
    (void)unused;
    for (;;) {
        pthread_mutex_lock(&lq.mu);
        while (!lq.head) pthread_cond_wait(&lq.cv, &lq.mu);
        struct lrc_job *j = lq.head;
        pthread_mutex_unlock(&lq.mu);
        lrc_run(j);
        pthread_mutex_lock(&lq.mu);
        if (!(lq.head = j->next)) lq.tail = 0;
        --lq.jobs;
        pthread_mutex_unlock(&lq.mu);
        lrc_free(j);
    }
    return 0;
}

/* the watch lines the worker told, to every watching client */
static void lrc_drain(void) {
    char b[64];
    while (read(lq.wake[0], b, sizeof b) > 0) {
    }
    pthread_mutex_lock(&lq.mu);
    char **ev = lq.ev;
    int n = lq.nev;
    lq.ev = 0, lq.nev = lq.cap = 0;
    pthread_mutex_unlock(&lq.mu);
    for (int e = 0; e < n; ++e) {
        for (int i = 0; i < LIB_CLIENTS; ++i)
            if (lc[i].fd >= 0 && lc[i].watch) lsay(&lc[i], "%s", ev[e]);
        free(ev[e]);
    }
    free(ev);
}

/* lyrics fetch ID, or lyrics fetch album=AL [artist=AA]: the card songs to ask for, queued for the worker, then ok; err
 * none for no such card song (a server song, a CUE track, which shares its file's .lrc, or a file gone), err busy with
 * LRC_JOBS waiting */
static void lyrics_fetch(struct lclient *c, sqlite3 *d, char *rest) {
    static const char *const KEYS[] = {"album", "artist", 0};
    struct largs a;
    char *end;
    long long id = 0;
    memset(&a, 0, sizeof a);
    int album = !isdigit((unsigned char)*rest);
    if (album ? largs(rest, KEYS, &a) || !a.v[0] || !*a.v[0] || a.from || a.count != PAGE_DEFAULT : (id = strtoll(rest, &end, 10), *end != 0))
        return lsay(c, "err argument");
    sqlite3_stmt *st = 0;
    /* a CUE track's vamp_files key is its file's path and #N: it has no file of its own */
    if (sqlite3_prepare_v2(d, album ? "select t.id, t.fileurl, t.name, t.songer from main.songtable t where t.album = ?1 collate nocase"
                                      " and (?2 is null or coalesce(nullif(t.albumsonger, ''), t.songer, '') = ?2 collate nocase)"
                                      " and not exists (select 1 from main.vamp_files f where f.id = t.id and f.fileurl != t.fileurl)"
                                      " order by t.cd_num, t.track, t.name collate nocase, t.id"
                                    : "select t.id, t.fileurl, t.name, t.songer from main.songtable t where t.id = ?1"
                                      " and not exists (select 1 from main.vamp_files f where f.id = t.id and f.fileurl != t.fileurl)",
                           -1, &st, 0) != SQLITE_OK)
        return lsay(c, "err library");
    if (album) {
        sqlite3_bind_text(st, 1, a.v[0], -1, SQLITE_TRANSIENT);
        if (a.v[1]) sqlite3_bind_text(st, 2, a.v[1], -1, SQLITE_TRANSIENT);
    } else {
        sqlite3_bind_int64(st, 1, id);
    }
    struct lrc_job *j = calloc(1, sizeof *j + LRC_ALBUM_MAX * sizeof j->s[0]);
    while (j && sqlite3_step(st) == SQLITE_ROW && j->n < LRC_ALBUM_MAX) {
        struct lrc_song *s = &j->s[j->n];
        if (asprintf(&s->path, "%s%s", root, col(st, 1)) < 0) s->path = 0;
        s->id = sqlite3_column_int64(st, 0), s->title = strdup(col(st, 2)), s->artist = strdup(col(st, 3));
        if (!s->path || !s->title || !s->artist) {
            free(s->path), free(s->title), free(s->artist);
            continue;
        }
        if (access(s->path, F_OK)) free(s->path), free(s->title), free(s->artist);
        else ++j->n;
    }
    sqlite3_finalize(st);
    if (!j || !j->n) return lrc_free(j), lsay(c, "err none");
    j->album = album, j->name = strdup(album ? a.v[0] : ""), j->by = strdup(album && a.v[1] ? a.v[1] : "");
    pthread_mutex_lock(&lq.mu);
    int full = lq.jobs >= LRC_JOBS || lq.wake[0] < 0;
    if (!full) {
        if (lq.tail) lq.tail->next = j;
        else lq.head = j;
        lq.tail = j, ++lq.jobs;
        pthread_cond_signal(&lq.cv);
    }
    pthread_mutex_unlock(&lq.mu);
    if (full) return lrc_free(j), lsay(c, "err busy");
    lsay(c, "ok");
}

/* ---- lyrics from a server app: lyrics ID for a server song (docs/libd.md#lyrics-from-a-server) ----
 * What today's firmware has the song's app ask its server (q2-subsonic's lyrics.go, docs/internals.md#server-lyrics),
 * asked by q2libd itself with the app's sign-in, for an app whose q2app says lyrics=1: OpenSubsonic's
 * getLyricsBySongId when the server lists the songLyrics extension (learned once per server and user in q2libd's run),
 * its synced lyrics before its unsynced ones, else Subsonic's getLyrics by the song's artist and title. The answer is
 * made the LRC q2-subsonic writes beside the song (lrcText) and parsed as a sidecar is, so it gives the lines that
 * .lrc would. One thread asks, a song at a time; the asking connection's answer waits, nothing more read from it
 * meanwhile, while every other connection is answered. */
#define SRV_CLIENT "q2-subsonic" /* the c= today's requests carry, so the server sees the client it knows */
enum { SRV_LYRICS, SRV_NONE, SRV_OFFLINE };
enum { SRV_CALLS_SONG = 1, SRV_CALLS_PLAIN };
struct srv_job { struct srv_job *next; int slot, state; unsigned gen; long long id; char *app, *sid, *title, *artist, *text; };
static struct { pthread_mutex_t mu; pthread_cond_t cv; struct srv_job *head, *tail, *done; int up; } sq = {
    PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0, 0, 0, 0};

/* the object at p's first member named name (case aside): where its value starts, or 0 */
static const char *js_find(const char *p, const char *name) {
    char *key = 0;
    js_ws(&p);
    if (*p != '{') return 0;
    ++p, js_ws(&p);
    while (*p == '"' && js_string(&p, &key)) {
        int match = !strcasecmp(key, name);
        free(key), key = 0;
        js_ws(&p);
        if (*p++ != ':') return 0;
        js_ws(&p);
        if (match) return p;
        if (!js_value(&p, 1)) return 0;
        js_ws(&p);
        if (*p == ',') ++p, js_ws(&p);
    }
    return 0;
}

/* *p inside an array (just past its '[' or an item): the next item's start, *p past it; 0 after the last */
static const char *js_item(const char **p) {
    js_ws(p);
    if (**p == ',') ++*p, js_ws(p);
    const char *item = *p;
    return **p && **p != ']' && js_value(p, 1) ? item : 0;
}

/* a small file whole, NUL-ended, to free; 0 for none or one past max bytes */
static char *srv_file(const char *file, size_t max) {
    FILE *f = fopen(file, "rb");
    char *b = f ? malloc(max + 1) : 0;
    size_t n = b ? fread(b, 1, max + 1, f) : 0;
    if (f) fclose(f);
    if (b && n <= max) return b[n] = 0, b;
    return free(b), (char *)0;
}

/* whether app's q2app says lyrics=1: its card folder's, else the copy the firmware carries (patch/addon.c BUNDLED) */
static int srv_lyrics_app(const char *app) {
    char f[800], *t;
    snprintf(f, sizeof f, "%s/mnt/mmc/.%s/q2app", root, app);
    if (!(t = srv_file(f, 4096))) snprintf(f, sizeof f, "%s/usr/lib/q2apps/%s/q2app", root, app), t = srv_file(f, 4096);
    int yes = 0;
    for (char *l = t; l && *l;) {
        if (!strncmp(l, "lyrics=", 7)) yes = atoi(l + 7) == 1;
        l += strcspn(l, "\n");
        if (*l) ++l;
    }
    free(t);
    return yes;
}

/* s, a server's address, with spaces and trailing slashes off in place, when it may carry a sign-in as q2-subsonic's
 * secure() judges it: https://, or http:// to a private IPv4 address (RFC 1918; a name is not one, whatever it resolves
 * to); 0 when not */
static int srv_base(char *s) {
    size_t k = strlen(s);
    while (k && (s[k - 1] == '/' || isspace((unsigned char)s[k - 1]))) s[--k] = 0;
    size_t lead = strspn(s, " \t\r\n");
    memmove(s, s + lead, k - lead + 1);
    if (!strncmp(s, "https://", 8)) return s[8] && s[8] != '/' && s[8] != ':';
    if (strncmp(s, "http://", 7)) return 0;
    char host[64];
    struct in_addr a;
    size_t h = strcspn(s + 7, ":/?#");
    if (!h || h >= sizeof host) return 0;
    memcpy(host, s + 7, h), host[h] = 0;
    if (inet_pton(AF_INET, host, &a) != 1) return 0;
    unsigned ip = ntohl(a.s_addr);
    return (ip >> 24) == 10 || (ip >> 20) == 0xac1 || (ip >> 16) == 0xc0a8;
}

/* s appended to b (n bytes) at *at, percent-encoded but for letters, digits and -._~ when enc; 0 if it does not fit */
static int srv_put(char *b, size_t n, size_t *at, const char *s, int enc) {
    static const char hex[] = "0123456789ABCDEF";
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        int keep = !enc || (*p >= '0' && *p <= '9') || ((*p | 32) >= 'a' && (*p | 32) <= 'z') || *p == '-' || *p == '.' || *p == '_' || *p == '~';
        if (*at + (keep ? 1 : 3) >= n) return 0;
        if (keep) b[(*at)++] = (char)*p;
        else b[(*at)++] = '%', b[(*at)++] = hex[*p >> 4], b[(*at)++] = hex[*p & 15];
    }
    b[*at] = 0;
    return 1;
}

/* the app's sign-in, as q2-subsonic keeps it (its internal/creds: JSON of Server, User, and Password or an OpenSubsonic
 * APIKey) */
struct srv_sign { char *server, *user, *password, *key; };

/* one call of the server's API (/rest/op), with up to two arguments, signed in as q2-subsonic's auth() signs (the key,
 * else a token: the MD5 of the password and a new salt), or not when anon (a public call): the answer's body as
 * lrc_get gives it, 0 when no answer came */
static char *srv_call(const struct srv_sign *g, int anon, const char *op, const char *k1, const char *v1, const char *k2, const char *v2) {
    char url[8192], salt[13], token[33];
    size_t at = 0;
    int ok = srv_put(url, sizeof url, &at, g->server, 0) && srv_put(url, sizeof url, &at, "/rest/", 0) && srv_put(url, sizeof url, &at, op, 0) &&
             srv_put(url, sizeof url, &at, "?", 0);
    if (ok && !anon && g->key) {
        ok = srv_put(url, sizeof url, &at, "apiKey=", 0) && srv_put(url, sizeof url, &at, g->key, 1) && srv_put(url, sizeof url, &at, "&", 0);
    } else if (ok && !anon) {
        unsigned char r[6], sum[16];
        char *mix = 0;
        if (getrandom(r, sizeof r, 0) != (ssize_t)sizeof r) return 0;
        for (int i = 0; i < 6; ++i) sprintf(salt + 2 * i, "%02x", r[i]);
        if (asprintf(&mix, "%s%s", g->password ? g->password : "", salt) < 0) return 0;
        ok = !mbedtls_md5((const unsigned char *)mix, strlen(mix), sum);
        free(mix);
        for (int i = 0; i < 16; ++i) sprintf(token + 2 * i, "%02x", sum[i]);
        ok = ok && srv_put(url, sizeof url, &at, "u=", 0) && srv_put(url, sizeof url, &at, g->user, 1) && srv_put(url, sizeof url, &at, "&t=", 0) &&
             srv_put(url, sizeof url, &at, token, 0) && srv_put(url, sizeof url, &at, "&s=", 0) && srv_put(url, sizeof url, &at, salt, 0) &&
             srv_put(url, sizeof url, &at, "&", 0);
    }
    /* v: token auth's version (a higher one makes Airsonic refuse every request, as q2-subsonic notes) */
    ok = ok && srv_put(url, sizeof url, &at, "v=1.13.0&c=" SRV_CLIENT "&f=json", 0);
    for (int i = 0; ok && i < 2; ++i) {
        const char *k = i ? k2 : k1, *v = i ? v2 : v1;
        if (k) ok = srv_put(url, sizeof url, &at, "&", 0) && srv_put(url, sizeof url, &at, k, 0) && srv_put(url, sizeof url, &at, "=", 0) &&
                    srv_put(url, sizeof url, &at, v, 1);
    }
    return ok ? lrc_get(url, lib_webca) : 0;
}

/* body's subsonic-response when its status is ok, else 0 (an error, or an answer that is none) */
static const char *srv_ok(const char *body) {
    const char *r = js_find(body, "subsonic-response");
    char *status = r ? js_member(r, "status") : 0;
    int ok = status && !strcmp(status, "ok");
    free(status);
    return ok ? r : 0;
}

/* the server's lyrics calls, as q2-subsonic's lyricsCalls learns them: SRV_CALLS_SONG when getOpenSubsonicExtensions
 * lists songLyrics, SRV_CALLS_PLAIN when it does not or the server has no such call; 0 when it never answered */
static int srv_calls(const struct srv_sign *g) {
    char *b = srv_call(g, 1, "getOpenSubsonicExtensions", 0, 0, 0, 0);
    const char *r = b ? srv_ok(b) : 0, *a = r ? js_find(r, "openSubsonicExtensions") : 0, *q = a && *a == '[' ? a + 1 : 0;
    int calls = b ? SRV_CALLS_PLAIN : 0;
    for (const char *item; q && (item = js_item(&q));) {
        char *name = js_member(item, "name");
        if (name && !strcmp(name, "songLyrics")) calls = SRV_CALLS_SONG;
        free(name);
    }
    free(b);
    return calls;
}

/* text's lines, each less a trailing \r, onto f; joined by spaces when join (a synced line's own line breaks) */
static void srv_lines(FILE *f, const char *text, int join) {
    for (const char *s = text; *s;) {
        size_t k = strcspn(s, "\n");
        size_t e = k;
        while (e && s[e - 1] == '\r') --e;
        fwrite(s, 1, e, f);
        s += k;
        if (*s) ++s, fputc(join ? ' ' : '\n', f);
    }
    if (!join) fputc('\n', f);
}

/* getLyricsBySongId's answer r as LRC, as q2-subsonic's LyricsBySongID picks and lrcText writes: the first of
 * structuredLyrics with lines, a synced one before any unsynced; synced, "[mm:ss.xx]" before each line, its start less
 * the offset (never below 0); unsynced, a line a line. 0 for none */
static char *srv_structured(const char *r) {
    const char *list = js_find(r, "lyricsList"), *a = list ? js_find(list, "structuredLyrics") : 0, *q = a && *a == '[' ? a + 1 : 0, *pick = 0;
    int synced = 0;
    for (const char *item; q && (item = js_item(&q));) {
        const char *line = js_find(item, "line"), *s = js_find(item, "synced"), *l = line && *line == '[' ? line + 1 : 0;
        int sync = s && !strncmp(s, "true", 4);
        if (l && js_item(&l) && (!pick || (sync && !synced))) pick = item, synced = sync;
    }
    if (!pick) return 0;
    const char *o = js_find(pick, "offset"), *line = js_find(pick, "line"), *l = line + 1;
    long long offset = o ? strtoll(o, 0, 10) : 0;
    char *out = 0;
    size_t n = 0;
    FILE *f = open_memstream(&out, &n);
    if (!f) return 0;
    for (const char *item; (item = js_item(&l));) {
        const char *st = js_find(item, "start");
        char *v = js_member(item, "value");
        long long ms = (st ? strtoll(st, 0, 10) : 0) - offset;
        if (synced) {
            if (ms < 0) ms = 0;
            fprintf(f, "[%02lld:%02lld.%02lld]", ms / 60000, ms / 1000 % 60, ms % 1000 / 10);
        }
        srv_lines(f, v ? v : "", synced);
        if (synced) fputc('\n', f);
        free(v);
    }
    fclose(f);
    return out;
}

/* a server song's lyrics from its app's server: j->state, and j->text (LRC) for SRV_LYRICS */
/* Songs the server had no lyrics for, kept as q2-subsonic keeps them (lyrics.go's lyricsNone*), in the same file, so
 * either firmware's ask counts for the other: the app's card folder's lyrics-none.txt, "<account> <id> <unix seconds>"
 * a line, the account the first 4 bytes of SHA-1 of the credentials' Server and User as written (acctDir), a later
 * line for the same song winning. A song in it under SRV_NONE_DAYS old is none without asking. */
#define SRV_NONE_DAYS 30
#define SRV_NONE_MAX 5000 /* songs kept when the file is written again, the newest; it is, at a quarter more lines */
struct srv_none { char *key; long long at; };

static void srv_none_file(char *f, size_t n, const char *app) { snprintf(f, n, "%s/mnt/mmc/.%s/lyrics-none.txt", root, app); }

/* "<account> <sid>" for server and user as the credentials hold them, into key; 0 when it does not fit */
static int srv_none_key(char *key, size_t n, const char *server, const char *user, const char *sid) {
    unsigned char h[20];
    size_t a = strlen(server), b = strlen(user);
    char *both = malloc(a + b + 2);
    int ok = both && (memcpy(both, server, a), both[a] = 0, memcpy(both + a + 1, user, b + 1),
                      !mbedtls_sha1((const unsigned char *)both, a + b + 1, h));
    free(both);
    return ok && snprintf(key, n, "%02x%02x%02x%02x %s", h[0], h[1], h[2], h[3], sid) < (int)n;
}

/* the file's lines as entries (pointing into *text, to free with it), one more slot spare; *lines counts every line */
static struct srv_none *srv_none_read(const char *f, char **text, size_t *n, size_t *lines) {
    struct srv_none *e = 0;
    *n = *lines = 0;
    if (!(*text = srv_file(f, 1 << 20))) return calloc(1, sizeof *e);
    for (char *l = *text; *l; ++*lines) {
        char *end = l + strcspn(l, "\n"), *sp, *sp2;
        if (*end) *end++ = 0;
        if ((sp = strchr(l, ' ')) && (sp2 = strchr(sp + 1, ' ')) && !strchr(sp2 + 1, ' ') && sp2[1]) {
            struct srv_none *g = realloc(e, (*n + 2) * sizeof *e);
            if (!g) break;
            e = g, *sp2 = 0, e[(*n)++] = (struct srv_none){l, atoll(sp2 + 1)};
        }
        l = end;
    }
    return e ? e : calloc(1, sizeof *e);
}

static int srv_none_fresh(long long at) { return (long long)time(0) - at < SRV_NONE_DAYS * 86400LL; }

/* whether key's latest line in app's file is under SRV_NONE_DAYS old */
static int srv_none_has(const char *app, const char *key) {
    char f[800], *text = 0;
    size_t n, lines;
    srv_none_file(f, sizeof f, app);
    struct srv_none *e = srv_none_read(f, &text, &n, &lines);
    long long at = LLONG_MIN;
    for (size_t i = 0; e && i < n; ++i)
        if (!strcmp(e[i].key, key)) at = e[i].at;
    free(e), free(text);
    return at != LLONG_MIN && srv_none_fresh(at);
}

static int srv_none_by_key(const void *a, const void *b) { /* the same key together, its newest first */
    const struct srv_none *x = a, *y = b;
    int k = strcmp(x->key, y->key);
    return k ? k : (x->at < y->at) - (x->at > y->at);
}
static int srv_none_by_age(const void *a, const void *b) { /* newest first */
    const struct srv_none *x = a, *y = b;
    return (x->at < y->at) - (x->at > y->at);
}

/* key remembered now: a line added to the file's end while it holds under SRV_NONE_MAX and a quarter lines, else the
 * file written again whole (renamed into place) with each song's latest line under SRV_NONE_DAYS old, the newest
 * SRV_NONE_MAX, newest first, as lyricsNoneAdd */
static void srv_none_add(const char *app, char *key) {
    char f[800], tmp[820], *text = 0;
    size_t n, lines;
    long long now = (long long)time(0);
    srv_none_file(f, sizeof f, app);
    struct srv_none *e = srv_none_read(f, &text, &n, &lines);
    FILE *o = 0;
    if (lines < SRV_NONE_MAX + SRV_NONE_MAX / 4) {
        if ((o = fopen(f, "a"))) fprintf(o, "%s %lld\n", key, now), fclose(o);
    } else if (e) {
        e[n++] = (struct srv_none){key, now};
        qsort(e, n, sizeof *e, srv_none_by_key);
        size_t k = 0;
        for (size_t i = 0; i < n; ++i)
            if ((!i || strcmp(e[i].key, e[i - 1].key)) && srv_none_fresh(e[i].at)) e[k++] = e[i];
        qsort(e, k, sizeof *e, srv_none_by_age);
        snprintf(tmp, sizeof tmp, "%s.new", f);
        if ((o = fopen(tmp, "w"))) {
            for (size_t i = 0; i < k && i < SRV_NONE_MAX; ++i) fprintf(o, "%s %lld\n", e[i].key, e[i].at);
            if (fclose(o) || rename(tmp, f)) say("lyrics: %s: %s", f, strerror(errno)), unlink(tmp);
        }
    }
    if (!o) say("lyrics: %s: %s", f, strerror(errno));
    free(e), free(text);
}

static void srv_run(struct srv_job *j) {
    static struct { char *who; int calls; } known[CAT_APPS]; /* each server and user's calls; this thread's own */
    char f[800], hold[32], *c = 0, *who = 0, *b = 0;
    struct srv_sign g = {0};
    j->state = SRV_NONE;
    snprintf(f, sizeof f, "%s/mnt/mmc/.%s/credentials", root, j->app);
    if (srv_lyrics_app(j->app) && (c = srv_file(f, 16384)))
        g.server = js_member(c, "Server"), g.user = js_member(c, "User"), g.password = js_member(c, "Password"), g.key = js_member(c, "APIKey");
    free(c);
    if (g.key && !*g.key) free(g.key), g.key = 0;
    char none[300] = "";
    if (g.server && g.user && !srv_none_key(none, sizeof none, g.server, g.user, j->sid)) *none = 0;
    if (!g.server || !g.user || !*g.user || !srv_base(g.server)) {
        if (g.server) say("lyrics: %s: no sign-in to ask its server with", j->app);
    } else if (*none && srv_none_has(j->app, none)) {
        /* none, asked within SRV_NONE_DAYS */
    } else if (!lrc_link()) {
        j->state = SRV_OFFLINE;
    } else if (asprintf(&who, "%s\t%s\t%s", j->app, g.server, g.user) >= 0) {
        int k = 0;
        while (k < CAT_APPS && known[k].who && strcmp(known[k].who, who)) ++k;
        if (k == CAT_APPS) k = 0, free(known[0].who), known[0].who = 0; /* a fifth sign-in takes the first's place */
        int calls = known[k].who ? known[k].calls : 0;
        snprintf(hold, sizeof hold, "hold %d", LRC_HOLD_S);
        lrc_net(hold, f, sizeof f); /* none without q2netd */
        if (!calls && (calls = srv_calls(&g))) {
            if (!known[k].who) known[k].who = who, who = 0;
            known[k].calls = calls;
        }
        if (calls == SRV_CALLS_SONG) b = srv_call(&g, 0, "getLyricsBySongId", "id", j->sid, 0, 0);
        else if (calls) b = srv_call(&g, 0, "getLyrics", "artist", j->artist, "title", j->title);
        const char *r = b ? srv_ok(b) : 0, *lyr = r && calls == SRV_CALLS_PLAIN ? js_find(r, "lyrics") : 0;
        char *v = lyr ? js_member(lyr, "value") : 0;
        if (!b) j->state = SRV_OFFLINE;
        else if (calls == SRV_CALLS_SONG && r) j->text = srv_structured(r);
        else if (v && v[strspn(v, " \t\r\n")]) {
            size_t n = 0;
            FILE *t = open_memstream(&j->text, &n);
            if (t) srv_lines(t, v, 0), fclose(t);
        }
        if (j->text) j->state = SRV_LYRICS;
        else if (r && *none) srv_none_add(j->app, none); /* the server answered, with none */
        free(v), free(b);
    }
    free(who), free(g.server), free(g.user), free(g.password), free(g.key);
}

static void srv_free(struct srv_job *j) {
    if (j) free(j->app), free(j->sid), free(j->title), free(j->artist), free(j->text);
    free(j);
}

static void *srv_worker(void *unused) {
    (void)unused;
    for (;;) {
        pthread_mutex_lock(&sq.mu);
        while (!sq.head) pthread_cond_wait(&sq.cv, &sq.mu);
        struct srv_job *j = sq.head;
        if (!(sq.head = j->next)) sq.tail = 0;
        pthread_mutex_unlock(&sq.mu);
        srv_run(j);
        pthread_mutex_lock(&sq.mu);
        j->next = sq.done, sq.done = j;
        pthread_mutex_unlock(&sq.mu);
        if (lq.wake[1] >= 0 && write(lq.wake[1], "", 1) < 0) { /* the pipe full: a wake is already waiting */
        }
    }
    return 0;
}

static void lib_lines(struct lclient *c);

/* each answer the worker has, to the connection that asked, if it is still there; then what it sent meanwhile */
static void srv_drain(void) {
    pthread_mutex_lock(&sq.mu);
    struct srv_job *j = sq.done;
    sq.done = 0;
    pthread_mutex_unlock(&sq.mu);
    for (struct srv_job *next; j; j = next) {
        struct lclient *c = &lc[j->slot];
        next = j->next;
        if (c->fd >= 0 && c->pending && c->gen == j->gen) {
            char *text = j->state == SRV_LYRICS ? ly_text(j->text, strlen(j->text) < LYRIC_MAX ? strlen(j->text) : LYRIC_MAX) : 0;
            struct lyline *l = 0;
            struct lymark *m = 0;
            int n = text ? ly_parse(text, &l, &m) : 0;
            if (n > 0 && l[0].time == LYRIC_NO_TIME) { /* as a plain sidecar's: its tag lines are no lyrics */
                int k = 0;
                for (int i = 0; i < n; ++i)
                    if (!ly_idtag(l[i].text)) l[k++] = l[i];
                n = k;
            }
            c->pending = 0;
            if (j->state == SRV_OFFLINE) lsay(c, "err offline");
            else ly_say(c, j->id, "server", l, m, n);
            free(text), free(l), free(m);
            lib_lines(c);
        }
        srv_free(j);
    }
}

/* lyrics ID for a server song: its offline copy's own (sidecar or tag) at once, as today's firmware finds the .lrc
 * q2-subsonic wrote beside it; else asked of its server on the worker, the connection's answer waiting for it */
static void lyrics_server(struct lclient *c, sqlite3 *d, long long id) {
    sqlite3_stmt *st = 0;
    struct srv_job *j = 0;
    if (sqlite3_prepare_v2(d, "select t.name, t.songer, m.app, m.sid, m.local from cat.servertable t join cat.servermeta m on m.id = t.id"
                              " where t.id = ?", -1, &st, 0) != SQLITE_OK)
        return lsay(c, "err library");
    sqlite3_bind_int64(st, 1, id);
    if (sqlite3_step(st) == SQLITE_ROW) {
        char *text = 0;
        struct lyline *l = 0;
        struct lymark *m = 0;
        const char *source = "file";
        int n = *col(st, 4) ? ly_read(col(st, 4), &text, &l, &m, &source) : 0;
        if (n > 0) ly_say(c, id, source, l, m, n);
        else if (sq.up && plain(col(st, 2)) && *col(st, 3) && (j = calloc(1, sizeof *j)) &&
                 (j->app = strdup(col(st, 2))) && (j->sid = strdup(col(st, 3))) && (j->title = strdup(col(st, 0))) && (j->artist = strdup(col(st, 1)))) {
            j->slot = (int)(c - lc), j->gen = c->gen, j->id = id;
            pthread_mutex_lock(&sq.mu);
            if (sq.tail) sq.tail->next = j;
            else sq.head = j;
            sq.tail = j, j = 0;
            pthread_cond_signal(&sq.cv);
            pthread_mutex_unlock(&sq.mu);
            c->pending = 1; /* answered by srv_drain */
        } else lsay(c, "err none");
        free(text), free(l), free(m);
    } else {
        lsay(c, "err none");
    }
    srv_free(j);
    sqlite3_finalize(st);
}

/* ---- Sync Offline (docs/libd.md#sync-offline) ----
 * Today's Sync Offline for a server song (patch/offline.c, patch/addon.c addon_offline_ask, offline_send and
 * offline_read; docs/internals.md#sync-offline). The row is offered for a song of an app whose q2app says offline=1,
 * labelled by the app's own list, /mnt/mmc/.<id>/offline.txt (a line "<kind>\t<id>\t<name>" an item, the song's kind
 * "song" and id its server id), and not offered while the list holds "library\tall" (Entire Library). A press writes
 * the app "<seq> <add|remove> song <sid>" in /tmp/q2-<id>.offline, whole (beside it, renamed over it), only once the
 * app listens (its /tmp/q2-<id>.browse.sock there: an app takes a request present at its start as answered), the app
 * started first (q2pkgd's start, as q2playd starts one for a list); its answer is offlineack=<seq> <words> in its
 * /tmp/q2-<id>.state, or none within SYNC_WAIT_MS. One request waits at a time, a new one replacing it. The app keeps
 * the list and does the download; q2libd reads the list and writes the request, nothing else. */
#define SYNC_LIST_MAX (64 << 10)   /* offline.c OFF_LIST_MAX: offline.txt read this far */
#define SYNC_WAIT_MS 25000         /* addon.c OFF_WAIT_MS */
#define SYNC_STATE_SCAN (16 << 10) /* addon.c STATE_SCAN: the state file read this far */
#define SYNC_ACK_MAX 160           /* offline_read's v: the answer's bytes, its NUL included */
#define PKG_ASK_MS 3000            /* q2playd's: Q2PKG/1's start answered within it */

static long long mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

/* an app id as today's firmware takes one (addon.c valid_id): lowercase letters, digits and '-', 15 at most */
static int app_id(const char *s) {
    size_t k = 0;
    for (; s[k]; ++k)
        if (k >= 15 || !((s[k] >= 'a' && s[k] <= 'z') || (s[k] >= '0' && s[k] <= '9') || s[k] == '-')) return 0;
    return k > 0;
}

/* a regular file's first max bytes and a NUL, never through a symlink and never waiting on a FIFO; 0 for none */
static char *small_file(const char *file, size_t max, size_t *n) {
    int fd = open(file, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    struct stat sb;
    if (fd < 0) return 0;
    char *b = !fstat(fd, &sb) && S_ISREG(sb.st_mode) ? malloc(max + 1) : 0;
    size_t k = 0;
    for (ssize_t r; b && k < max && (r = read(fd, b + k, max - k)) > 0;) k += (size_t)r;
    close(fd);
    if (b) b[k] = 0, *n = k;
    return b;
}

/* key's value in text, its first "key=" line's (patch/spotify.c field: up to the line's end, at most room - 1 bytes,
 * a UTF-8 character cut there left out), into out; "" with none */
static void field_of(const char *text, const char *key, char *out, size_t room) {
    size_t kn = strlen(key), len = 0;
    const char *v = 0;
    for (const char *l = text; l && *l && !v; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : 0)
        if (!strncmp(l, key, kn) && l[kn] == '=') v = l + kn + 1;
    while (v && v[len] && v[len] != '\n' && len + 1 < room) ++len;
    while (len && ((unsigned char)v[len] & 0xc0) == 0x80) --len;
    if (len) memcpy(out, v, len);
    out[len] = 0;
}

/* whether app's q2app says offline=1 (addon.c addon_offline_ok, a->offline): its card folder's, else the copy the
 * firmware carries */
static int sync_app(const char *app) {
    char f[800], v[24];
    size_t n;
    snprintf(f, sizeof f, "%s/mnt/mmc/.%s/q2app", root, app);
    char *t = small_file(f, 4096, &n);
    if (!t) snprintf(f, sizeof f, "%s/usr/lib/q2apps/%s/q2app", root, app), t = small_file(f, 4096, &n);
    if (!t) return 0;
    field_of(t, "offline", v, sizeof v);
    free(t);
    return atoi(v) == 1;
}

/* sid's state in a list read as offline.c offline_state reads it: 1 a "song" line of it, 2 Entire Library, 0 neither;
 * the first line that says either decides. Lines end at '\n' (a '\r' before it dropped, one with no '\n' passed over),
 * each kept to 511 bytes, its kind and id the text before its first and second tabs. */
static int sync_in(const char *list, size_t n, const char *sid) {
    char line[512];
    size_t k = 0;
    int state = 0;
    for (size_t i = 0; i < n && !state; ++i) {
        if (list[i] != '\n') {
            if (k < sizeof line - 1) line[k++] = list[i];
            continue;
        }
        if (k && line[k - 1] == '\r') --k;
        line[k] = 0, k = 0;
        char *t1 = strchr(line, '\t'), *t2 = t1 ? strchr(t1 + 1, '\t') : 0;
        if (!t1 || !t2) continue;
        *t1 = *t2 = 0;
        if (!strcmp(line, "library") && !strcmp(t1 + 1, "all")) state = 2;
        else state = !strcmp(line, "song") && !strcmp(t1 + 1, sid);
    }
    return state;
}

/* a server song's Sync Offline row as today's offline_row gives it: -1 none (no app or server id, an app without
 * offline=1, or its Entire Library chosen), 0 Sync Offline, 1 Stop Syncing Offline. Each app's q2app is read again
 * once a second at most, its list when the file changes. The socket's thread alone asks. */
static int sync_state(const char *app, const char *sid) {
    static struct {
        char app[16], *list;
        size_t n;
        long long looked, size, sec, nsec;
        ino_t ino;
        int offline;
    } sy[4];
    static int next;
    if (!*sid || !app_id(app)) return -1;
    int e = 0;
    while (e < 4 && strcmp(sy[e].app, app)) ++e;
    if (e == 4) {
        e = next, next = (next + 1) % 4;
        free(sy[e].list), memset(&sy[e], 0, sizeof sy[e]);
        snprintf(sy[e].app, sizeof sy[e].app, "%s", app), sy[e].looked = -1;
    }
    long long now = mono_ms();
    if (sy[e].looked < 0 || now - sy[e].looked >= 1000) sy[e].offline = sync_app(app), sy[e].looked = now;
    if (!sy[e].offline) return -1;
    char f[800];
    struct stat sb;
    snprintf(f, sizeof f, "%s/mnt/mmc/.%s/offline.txt", root, app);
    if (lstat(f, &sb) || !S_ISREG(sb.st_mode)) return free(sy[e].list), sy[e].list = 0, sy[e].n = 0, sy[e].ino = 0, 0;
    if (!sy[e].list || sb.st_ino != sy[e].ino || (long long)sb.st_size != sy[e].size || (long long)sb.st_mtim.tv_sec != sy[e].sec ||
        (long long)sb.st_mtim.tv_nsec != sy[e].nsec) {
        free(sy[e].list), sy[e].n = 0;
        sy[e].list = small_file(f, SYNC_LIST_MAX, &sy[e].n);
        sy[e].ino = sb.st_ino, sy[e].size = (long long)sb.st_size, sy[e].sec = (long long)sb.st_mtim.tv_sec, sy[e].nsec = (long long)sb.st_mtim.tv_nsec;
    }
    int in = sy[e].list ? sync_in(sy[e].list, sy[e].n, sid) : 0;
    return in == 2 ? -1 : in;
}

/* the request waiting (addon.c's off): its app and line, seq, when it was asked, whether it is written; failed set by
 * the starter thread when q2pkgd would not start the app for request gen */
static struct {
    char app[16], line[300];
    long long id, at;
    unsigned seq, gen;
    int on, sent, failed;
} oq;
static pthread_mutex_t oq_mu = PTHREAD_MUTEX_INITIALIZER;

static int sync_listening(const char *app) {
    char f[600];
    snprintf(f, sizeof f, "%s/tmp/q2-%s.browse.sock", root, app);
    return !access(f, F_OK);
}

struct sync_start { char sock[600], app[16]; unsigned gen; };
/* q2pkgd asked to start the app (Q2PKG/1 start, as q2playd's pkg_start asks it); a refusal, or no answer within
 * PKG_ASK_MS, marks the request it was for as failed */
static void *sync_starter(void *arg) {
    struct sync_start *s = arg;
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    struct timeval tv = {PKG_ASK_MS / 1000, (PKG_ASK_MS % 1000) * 1000};
    char b[256], req[100];
    size_t n = 0;
    int fd = strlen(s->sock) < sizeof a.sun_path ? socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0) : -1, ok = 0;
    if (fd >= 0) {
        memcpy(a.sun_path, s->sock, strlen(s->sock) + 1);
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv), setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        int len = snprintf(req, sizeof req, "Q2PKG/1\nstart %s\n", s->app);
        if (!connect(fd, (struct sockaddr *)&a, sizeof a) && send(fd, req, (size_t)len, MSG_NOSIGNAL) == len)
            for (char *nl; n < sizeof b - 1;) { /* two lines: the hello's answer and the start's */
                ssize_t k = recv(fd, b + n, sizeof b - 1 - n, 0);
                if (k <= 0) break;
                n += (size_t)k, b[n] = 0;
                if ((nl = strchr(b, '\n')) && strchr(nl + 1, '\n')) break;
            }
        close(fd);
        b[n] = 0;
        ok = !strncmp(b, "Q2PKG/1 ok\n", 11) && !strncmp(b + 11, "ok", 2) && (b[13] == '\n' || !b[13]);
    }
    say(ok ? "%s started for Sync Offline (q2pkgd)" : "q2pkgd did not start %s for Sync Offline", s->app);
    pthread_mutex_lock(&oq_mu);
    if (!ok && s->gen == oq.gen) oq.failed = 1;
    pthread_mutex_unlock(&oq_mu);
    if (!ok && lq.wake[1] >= 0 && write(lq.wake[1], "", 1) < 0) { /* the pipe full: a wake is already waiting */
    }
    free(s);
    return 0;
}

/* the request written for the app, whole: beside it, a new file (whatever was left there, a link too, taken away
 * first, never written through), then renamed over it; 1 */
static int sync_write(void) {
    char dst[600], tmp[620], text[340];
    snprintf(dst, sizeof dst, "%s/tmp/q2-%s.offline", root, oq.app);
    snprintf(tmp, sizeof tmp, "%s.q2libd", dst);
    int n = snprintf(text, sizeof text, "%u %s\n", oq.seq, oq.line);
    unlink(tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0) return 0;
    int ok = !fchmod(fd, 0644) && write(fd, text, (size_t)n) == n && !fsync(fd);
    if (close(fd)) ok = 0;
    if (ok && !rename(tmp, dst)) return say("Sync Offline asked of %s: %s", oq.app, oq.line), 1;
    unlink(tmp);
    return 0;
}

static void sync_tell(const char *state, const char *text) {
    char enc[SYNC_ACK_MAX * 3 + 1] = "";
    if (text) lenc(enc, sizeof enc, text);
    for (int i = 0; i < LIB_CLIENTS; ++i)
        if (lc[i].fd >= 0 && lc[i].watch)
            lsay(&lc[i], "offline id=%lld app=%s state=%s%s%s", oq.id, oq.app, state, text ? " text=" : "", enc);
    oq.on = 0;
}

/* each turn of the socket's thread (a second at most apart): the waiting request written once the app listens, then
 * its answer looked for, as addon.c's offline_read does at each poll */
static void sync_poll(void) {
    if (!oq.on) return;
    pthread_mutex_lock(&oq_mu);
    int failed = oq.failed;
    pthread_mutex_unlock(&oq_mu);
    int up = sync_listening(oq.app);
    if (!oq.sent && up) oq.sent = sync_write();
    if (oq.sent) {
        char f[600], v[SYNC_ACK_MAX] = "", seq[16];
        size_t n;
        snprintf(f, sizeof f, "%s/tmp/q2-%s.state", root, oq.app);
        char *t = small_file(f, SYNC_STATE_SCAN, &n);
        if (t) field_of(t, "offlineack", v, sizeof v), free(t);
        int k = snprintf(seq, sizeof seq, "%u ", oq.seq);
        if (!strncmp(v, seq, (size_t)k) && v[k]) return sync_tell("answered", v + k);
    } else if (failed && !up) {
        return sync_tell("unreachable", 0);
    }
    if (mono_ms() - oq.at > SYNC_WAIT_MS) sync_tell("noanswer", 0);
}

/* offline add ID or offline remove ID: Sync Offline, or Stop Syncing Offline, for server song ID, asked of its app;
 * ok once asked, its outcome a watch line (sync_tell) */
static void sync_ask(struct lclient *c, char *rest) {
    char *sp = strchr(rest, ' '), *end, app[64] = "", sid[300] = "";
    if (!sp) return lsay(c, "err argument");
    *sp++ = 0;
    int add = !strcmp(rest, "add");
    long long id = strtoll(sp, &end, 10);
    if ((!add && strcmp(rest, "remove")) || !isdigit((unsigned char)*sp) || *end) return lsay(c, "err argument");
    sqlite3 *d = lib_open();
    sqlite3_stmt *st = 0;
    if (!d) return lsay(c, "err library");
    if (sqlite3_prepare_v2(d, "select m.app, m.sid from cat.servertable t join cat.servermeta m on m.id = t.id where t.id = ?",
                           -1, &st, 0) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, id);
        if (sqlite3_step(st) == SQLITE_ROW) snprintf(app, sizeof app, "%s", col(st, 0)), snprintf(sid, sizeof sid, "%s", col(st, 1));
    }
    sqlite3_finalize(st), sqlite3_close(d);
    char line[sizeof oq.line];
    if (sync_state(app, sid) < 0 || snprintf(line, sizeof line, "%s song %s", add ? "add" : "remove", sid) >= (int)sizeof line ||
        strchr(sid, '\n'))
        return lsay(c, "err none");
    pthread_mutex_lock(&oq_mu);
    snprintf(oq.app, sizeof oq.app, "%s", app), memcpy(oq.line, line, sizeof line);
    oq.id = id, oq.at = mono_ms(), oq.seq = (unsigned)time(0) * 8u + (oq.seq + 1) % 8u, oq.on = 1, oq.sent = 0, oq.failed = 0;
    unsigned gen = ++oq.gen;
    pthread_mutex_unlock(&oq_mu);
    struct sync_start *s;
    pthread_t t;
    if (!sync_listening(app) && (s = calloc(1, sizeof *s))) {
        snprintf(s->sock, sizeof s->sock, "%s/run/vamp/pkg.sock", root), snprintf(s->app, sizeof s->app, "%s", app), s->gen = gen;
        pthread_attr_t at;
        pthread_attr_init(&at), pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&t, &at, sync_starter, s)) free(s), pthread_mutex_lock(&oq_mu), oq.failed = 1, pthread_mutex_unlock(&oq_mu);
        pthread_attr_destroy(&at);
    }
    lsay(c, "ok");
    sync_poll();
}

/* playlist add q2=N ID, playlist add new ID or playlist add otg ID: today's Add to Playlist (patch/playlists.c
 * pick_done, playlist_add, ringnav_playlist_create) on stock's database.db playlist, in one transaction: song ID's
 * library row copied as stock's batch_add_file files it (demo 0x4ff344: the id max(100, the table's highest) + 1,
 * cd_num N, then addPlayList's toolsInsertDbTable, which writes bitdepth and samprate 0), unless the song (its path and
 * CUE span, stock's checkPlayListExist) is there already; new makes "New Playlist K" first, K the playlists' count and
 * one or the first free after it, at the first free number, its header as today's
 * (docs/platform/library.md#the-q2s-playlists). otg is the hold menu's Add to On-The-Go (nav/hold_menu.c QA_OTG,
 * playlist_add(r, ON_THE_GO)): the same row under cd_num OTG, which has no header, after the songs there; nothing else
 * in the file changes */
#define OTG 100 /* On-The-Go's cd_num, patch/navigation.h ON_THE_GO */
#define PL_COLS "filename, fileurl, album, songer, style, name, composer, albumsonger, year, track, %s, time, time_end," \
                " time_create, Initial, %s, %s"
static void playlist_add(struct lclient *c, char *rest) {
    char *sp = strchr(rest, ' '), *end, name[64] = "", q[1200], cols[300];
    long n = -1;
    if (!sp) return lsay(c, "err argument");
    *sp++ = 0;
    long long id = strtoll(sp, &end, 10);
    int fresh = !strcmp(rest, "new"), otg = !strcmp(rest, "otg");
    if (!isdigit((unsigned char)*sp) || *end) return lsay(c, "err argument");
    if (otg) n = OTG;
    else if (!fresh && (strncmp(rest, "q2=", 3) || !isdigit((unsigned char)rest[3]) || (n = strtol(rest + 3, &end, 10), *end) || n > 99))
        return lsay(c, "err argument");
    sqlite3 *d = 0;
    sqlite3_stmt *st = 0;
    struct stat sb;
    if (stat(stock_db, &sb) || sqlite3_open_v2(stock_db, &d, SQLITE_OPEN_READWRITE, 0) != SQLITE_OK) {
        sqlite3_close(d);
        return lsay(c, "err unwritable");
    }
    sqlite3_busy_timeout(d, 2000);
    const char *table = id >= 0x40000000 ? "cat.servertable" : "lib.songtable", *said = "err none";
    if (sqlite3_prepare_v2(d, "attach database ?1 as lib", -1, &st, 0) == SQLITE_OK) sqlite3_bind_text(st, 1, lib_db, -1, SQLITE_TRANSIENT), sqlite3_step(st);
    sqlite3_finalize(st), st = 0;
    if (id >= 0x40000000 && sqlite3_prepare_v2(d, "attach database ?1 as cat", -1, &st, 0) == SQLITE_OK)
        sqlite3_bind_text(st, 1, cat_db, -1, SQLITE_TRANSIENT), sqlite3_step(st);
    sqlite3_finalize(st), st = 0;
    if (exec_sql(d, "begin immediate")) {
        said = "err unwritable";
        goto out;
    }
    snprintf(q, sizeof q, "select count(*) from %s where id = %lld", table, id);
    if (sqlite3_prepare_v2(d, q, -1, &st, 0) != SQLITE_OK || sqlite3_step(st) != SQLITE_ROW || !sqlite3_column_int(st, 0)) goto back;
    sqlite3_finalize(st), st = 0;
    if (fresh) { /* the first free number, and the first free "New Playlist K" from the count and one */
        int used[100] = {0}, count = 0;
        if (sqlite3_prepare_v2(d, "select id from main.playlist where id <= 100", -1, &st, 0) != SQLITE_OK) goto back;
        while (sqlite3_step(st) == SQLITE_ROW) {
            int h = sqlite3_column_int(st, 0);
            if (h >= 0 && h < 100) used[h] = 1, ++count;
        }
        sqlite3_finalize(st), st = 0;
        for (n = 0; n < 100 && used[n]; ++n) {}
        if (n == 100) goto back;
        for (int k = count + 1, taken = 1; taken && k < count + 101; ++k) {
            snprintf(name, sizeof name, "New Playlist %d", k);
            if (sqlite3_prepare_v2(d, "select count(*) from main.playlist where id <= 100 and filename = ?1", -1, &st, 0) != SQLITE_OK) goto back;
            sqlite3_bind_text(st, 1, name, -1, SQLITE_TRANSIENT);
            taken = sqlite3_step(st) == SQLITE_ROW && sqlite3_column_int(st, 0);
            sqlite3_finalize(st), st = 0;
            if (taken && k == count + 100) goto back;
        }
        if (sqlite3_prepare_v2(d, "insert into main.playlist values (?1, ?2, '', '', '', '', ?2, '', '', 0, 0, ?1, 0, 0, 0, 0, 0, 0)", -1, &st, 0) != SQLITE_OK)
            goto fail;
        sqlite3_bind_int64(st, 1, n), sqlite3_bind_text(st, 2, name, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) != SQLITE_DONE) goto fail;
        sqlite3_finalize(st), st = 0;
    } else if (!otg) { /* On-The-Go has no header: it is always there */
        if (sqlite3_prepare_v2(d, "select name from main.playlist where id <= 100 and cd_num = ?1", -1, &st, 0) != SQLITE_OK) goto back;
        sqlite3_bind_int64(st, 1, n);
        if (sqlite3_step(st) != SQLITE_ROW) goto back;
        snprintf(name, sizeof name, "%s", col(st, 0));
        sqlite3_finalize(st), st = 0;
    }
    snprintf(q, sizeof q, "select count(*) from main.playlist p join %s t on t.id = %lld where p.id > 100 and p.cd_num = %ld"
                          " and p.fileurl = t.fileurl and coalesce(p.time, 0) = coalesce(t.time, 0)"
                          " and coalesce(p.time_end, 0) = coalesce(t.time_end, 0)", table, id, n);
    if (sqlite3_prepare_v2(d, q, -1, &st, 0) != SQLITE_OK || sqlite3_step(st) != SQLITE_ROW) goto fail;
    if (sqlite3_column_int(st, 0)) {
        said = "err had";
        goto back;
    }
    sqlite3_finalize(st), st = 0;
    snprintf(cols, sizeof cols, PL_COLS, "cd_num", "bitdepth", "samprate");
    char from[300];
    snprintf(from, sizeof from, PL_COLS, "?1", "0", "0");
    snprintf(q, sizeof q, "insert into main.playlist(id, %s) select (select max(max(id), 100) + 1 from main.playlist), %s from %s where id = %lld",
             cols, from, table, id);
    if (sqlite3_prepare_v2(d, q, -1, &st, 0) != SQLITE_OK) goto fail;
    sqlite3_bind_int64(st, 1, n);
    if (sqlite3_step(st) != SQLITE_DONE || sqlite3_changes(d) != 1) goto fail;
    sqlite3_finalize(st), st = 0;
    if (exec_sql(d, "commit")) goto fail;
    char enc[200];
    lenc(enc, sizeof enc, name);
    if (otg) say("added song %lld to On-The-Go", id), lsay(c, "added otg");
    else say("added song %lld to playlist %ld (%s)", id, n, name), lsay(c, "added q2=%ld name=%s", n, enc);
    return (void)sqlite3_close(d);
fail:
    said = "err unwritable";
back:
    sqlite3_finalize(st), st = 0;
    exec_sql(d, "rollback");
out:
    sqlite3_finalize(st);
    sqlite3_close(d);
    lsay(c, "%s", said);
}

/* delete ID [file] [q2=N]: Now Playing More's Delete Song, as stock's delete_playqueue_file (demo 0x5010d8) does it for
 * the song playing (docs/libd.md#delete-song). Played from the Library: card song ID out of library.db, in place in one
 * transaction (songtable, vamp_files, vamp_cover; deleteMusicFromMusicDb), and with file ("Also delete source file")
 * its file removed from the card first (remove_file), nothing changed when that fails. Played from Q2 playlist N
 * (mclGetPlayType 0xff13): the song's row in that playlist of stock's database.db goes (deleteMusicFromPlaylist), and
 * the library's rows and the file only with file. A CUE track's file is its file's other tracks' too, so file is
 * refused for one. A song left on the card comes back, under a new id, at the next scan, as stock's comes back at its
 * next; a delete made while a scan runs holds for that scan too (del_q). */
static void song_delete(struct lclient *c, char *rest, int file, long q2) {
    char *end, url[1100] = "", full[1700];
    long long id = strtoll(rest, &end, 10);
    if (!isdigit((unsigned char)*rest) || *end) return lsay(c, "err argument");
    sqlite3 *d = 0, *pl = 0;
    sqlite3_stmt *st = 0;
    const char *said = "err none";
    int cue = 0, t0 = 0, t1 = 0;
    pthread_mutex_lock(&del_mu);
    if (sqlite3_open_v2(lib_db, &d, SQLITE_OPEN_READWRITE, 0) != SQLITE_OK) {
        said = "err unwritable";
        goto out;
    }
    sqlite3_busy_timeout(d, 2000);
    if (exec_sql(d, "begin immediate")) {
        said = "err unwritable";
        goto out;
    }
    if (sqlite3_prepare_v2(d, "select t.fileurl, exists (select 1 from vamp_files f where f.id = t.id and f.fileurl != t.fileurl),"
                              " coalesce(t.time, 0), coalesce(t.time_end, 0) from songtable t where t.id = ?1", -1, &st, 0) != SQLITE_OK)
        goto back;
    sqlite3_bind_int64(st, 1, id);
    if (sqlite3_step(st) != SQLITE_ROW) goto back;
    snprintf(url, sizeof url, "%s", col(st, 0)), cue = sqlite3_column_int(st, 1);
    t0 = sqlite3_column_int(st, 2), t1 = sqlite3_column_int(st, 3);
    sqlite3_finalize(st), st = 0;
    if (file && cue) {
        said = "err cue";
        goto back;
    }
    if (q2 >= 0) { /* the song's rows in playlist N: stock matches the queue's row (filename, fileurl, time, time_end), the
                    * playlist's own; here the library's row stands for it, so its path and CUE start alone, as a row
                    * stock's batch add filed from its own songtable may carry another filename or time_end */
        struct stat sb;
        if (stat(stock_db, &sb)) goto back; /* no stock database: no Q2 playlist holds it */
        if (sqlite3_open_v2(stock_db, &pl, SQLITE_OPEN_READWRITE, 0) != SQLITE_OK) {
            said = "err unwritable";
            goto back;
        }
        sqlite3_busy_timeout(pl, 2000);
        if (exec_sql(pl, "begin immediate")) {
            said = "err unwritable";
            goto back;
        }
        if (sqlite3_prepare_v2(pl, "select 1 from sqlite_master where type = 'table' and name = 'playlist'", -1, &st, 0) != SQLITE_OK ||
            sqlite3_step(st) != SQLITE_ROW)
            goto back; /* a database.db with no playlists: none holds it */
        sqlite3_finalize(st), st = 0;
        if (
            sqlite3_prepare_v2(pl, "delete from playlist where id > 100 and cd_num = ?1 and fileurl = ?2 and coalesce(time, 0) = ?3",
                               -1, &st, 0) != SQLITE_OK) {
            said = "err unwritable";
            goto back;
        }
        sqlite3_bind_int64(st, 1, q2), sqlite3_bind_text(st, 2, url, -1, SQLITE_STATIC), sqlite3_bind_int(st, 3, t0);
        if (sqlite3_step(st) != SQLITE_DONE) {
            said = "err unwritable";
            goto back;
        }
        sqlite3_finalize(st), st = 0;
        if (!sqlite3_changes(pl)) goto back; /* not a song of playlist N */
        if (exec_sql(pl, "commit")) { /* first, as stock takes it out of the playlist first */
            said = "err unwritable";
            goto back;
        }
        sqlite3_close(pl), pl = 0;
        say("deleted song %lld (%s) from playlist q2=%ld", id, url, q2);
        if (!file) {
            said = "ok";
            goto back; /* library.db as it was */
        }
    }
    snprintf(full, sizeof full, "%s%s", root, url);
    if (file && (strncmp(url, "/mnt/mmc/", 9) || strstr(url, "/../") || remove(full))) {
        say("delete %lld: %s not removed: %s", id, url, strerror(errno));
        said = "err unwritable";
        goto back;
    }
    char q[200];
    snprintf(q, sizeof q, "delete from songtable where id = %lld; delete from vamp_files where id = %lld;"
                          " delete from vamp_cover where id = %lld; commit", id, id, id);
    if (exec_sql(d, q)) {
        said = "err unwritable";
        goto back;
    }
    if (scan_on) { /* the scan running copied the song, or finds its file again: its library loses it too */
        struct deleted *g = del_n < del_cap ? del_q : realloc(del_q, (size_t)(del_cap = del_cap * 2 + 16) * sizeof *del_q);
        if (g) del_q = g, del_q[del_n].url = strdup(url), del_q[del_n].time = t0, del_q[del_n].time_end = t1, del_n += !!del_q[del_n].url;
    }
    say("deleted song %lld (%s)%s%s", id, url, file ? " and its file" : "", q2 >= 0 ? " and its playlist row" : "");
    said = "ok";
    goto out;
back:
    sqlite3_finalize(st), st = 0;
    if (d) exec_sql(d, "rollback");
    if (pl) exec_sql(pl, "rollback");
out:
    sqlite3_close(d), sqlite3_close(pl);
    pthread_mutex_unlock(&del_mu);
    lsay(c, "%s", said);
}

/* ---- Folder view (docs/libd.md#folder-view) ----
 * A folder's rows as stock's toolsLoadDirectory (demo 0x5d4784) lists and sorts them, which today's Podcasts and
 * Audiobooks rows open: its folders (stock's hidden ones left out), its M3U playlists, then its songs, the library's
 * rows of its files. The order is algo_sort_if's with the comparator stock picks for every language but Japanese
 * (0x5c7234, set_jplanguage's flag 0xa5011d clear), checked under emulation against the code (dir_less). */
struct dentry { int rank, cue, start; long long id; char name[256]; };

static long dir_atoi(const char *s) { /* glibc's atoi of a 32-bit long: the leading digits, held at LONG_MAX */
    long long n = 0;
    for (; *s >= '0' && *s <= '9'; ++s)
        if ((n = n * 10 + (*s - '0')) > INT_MAX) n = INT_MAX;
    return (long)n;
}
static int dir_group(unsigned char c) { /* the first byte's group, earliest first: digits, a CJK lead, the rest, ... */
    return c >= '0' && c <= '9' ? 0 : c >= 0xe4 && c <= 0xe9 ? 1 : c < 0x30 ? 9 : c >= 0x3a && c <= 0x40 ? 8 : c >= 0x5b && c <= 0x60 ? 7
         : c >= 0x7b && c <= 0x7e ? 6 : c == 0xe0 ? 5 : c >= 0xea && c <= 0xec ? 4 : c == 0xe3 ? 3 : 2;
}
static int dir_run(const char *s, char *d) { /* the first run of digits (10 at most) into d; where it starts, -1 for none */
    int at = -1, n = 0;
    for (int i = 0; s[i] && n < 10; ++i)
        if (isdigit((unsigned char)s[i])) at = at < 0 ? i : at, d[n++] = s[i];
        else if (at >= 0) break;
    d[n] = 0;
    return at;
}
/* stock's name comparator (0x5c7234 on two names, ASCII; a CJK name stock compares by its pinyin): the same text up
 * to a first number at the same place compares that number; else the first bytes' groups, a leading number's value,
 * then the text case aside */
static int dir_name_less(const char *a, const char *b) {
    char da[12], db[12];
    int ia = dir_run(a, da), ib = dir_run(b, db);
    long na, nb;
    if (ia > 0 && ia == ib && !strncmp(a, b, (size_t)ia)) {
        if ((na = dir_atoi(da)) != (nb = dir_atoi(db))) return na < nb;
        return strcasecmp(a, b) < 0;
    }
    int x = dir_group((unsigned char)*a), y = dir_group((unsigned char)*b);
    if (x != y) return x < y;
    if (!x && (na = dir_atoi(a)) != (nb = dir_atoi(b))) return na < nb;
    return strcasecmp(a, b) < 0;
}
/* The Library's title order (docs/libd.md#search): stock's All Songs comparator (0x5cc870, every language but Japanese)
 * with the payload's ringnav_sort_key in its trims, as q2playd's title_less (docs/playd.md#the-ratings-lists): an empty
 * title last; else past leading tabs, line ends and spaces and a "the ", "a " or "an ", a number at the same place
 * after the same bytes by its value, else the first bytes' groups (dir_group), then case aside. A leading number is
 * text here, where Folder view's comparator takes its value. */
static const char *title_key(const char *s) {
    while (*s == '\t' || *s == '\n' || *s == '\r' || *s == ' ') ++s;
    for (const char *a = "the a an "; *a;) {
        unsigned n = 0;
        while (a[n] != ' ' && (s[n] | 32) == a[n]) ++n;
        if (a[n] == ' ' && s[n] == ' ' && (unsigned char)s[n + 1] > ' ') return s + n + 1;
        while (*a++ != ' ') {}
    }
    return s;
}
static int title_less(const char *x, const char *y) {
    if (!*x || !*y) return *x && !*y;
    const char *a = title_key(x), *b = title_key(y);
    char da[12], db[12];
    int ia = dir_run(a, da), ib = dir_run(b, db), same = ia > 0 && ia == ib && !strncmp(a, b, (size_t)ia);
    if (same && dir_atoi(da) != dir_atoi(db)) return dir_atoi(da) < dir_atoi(db);
    if (!same && dir_group((unsigned char)*a) != dir_group((unsigned char)*b)) return dir_group((unsigned char)*a) < dir_group((unsigned char)*b);
    return strcasecmp(a, b) < 0;
}

/* folders, then playlists, then whole files, then CUE tracks; tracks by their file's path case aside, and one file's,
 * which stock's comparator holds equal, in their order in it (docs/libd.md#folder-view) */
static int dir_cmp(const void *pa, const void *pb) {
    const struct dentry *a = pa, *b = pb;
    if (a->rank != b->rank) return a->rank < b->rank ? -1 : 1;
    if (a->cue != b->cue) return a->cue ? 1 : -1;
    if (a->cue) {
        int k = strcmp(a->name, b->name) ? strcasecmp(a->name, b->name) : 0;
        if (k) return k < 0 ? -1 : 1;
        return a->start != b->start ? (a->start < b->start ? -1 : 1) : (a->id > b->id) - (a->id < b->id);
    }
    return dir_name_less(a->name, b->name) ? -1 : dir_name_less(b->name, a->name) ? 1 : (a->id > b->id) - (a->id < b->id);
}

/* a folder of the card as the Q2 names it, its every name a plain one not starting with '.' (an app's or the system's) */
/* Folder Root (today's rows_settings.c root_read and root_dir): [Q2POD] FOLDERROOT in stock's config.ini, the card's
 * top-level folder Home's Folders opens in, trimmed as toolsReadConfig trims; 1 when it names one (no '/', not a
 * dot-name), its name in name (256), else 0, the card itself */
static int folder_root(char *name) {
    char line[300];
    int in = 0;
    name[0] = 0;
    FILE *f = fopen(path("/mnt/data/config.ini"), "r");
    while (f && fgets(line, sizeof line, f)) {
        char *l = line;
        while (*l == ' ' || *l == '\t') ++l;
        size_t n = strlen(l);
        while (n && strchr("\r\n \t", l[n - 1])) l[--n] = 0;
        if (*l == '[') { in = !strncmp(l, "[Q2POD]", 7); continue; }
        char *eq = strchr(l, '=');
        if (!in || !eq) continue;
        char *k = l, *ke = eq;
        while (ke > k && (ke[-1] == ' ' || ke[-1] == '\t')) --ke;
        if (ke - k != 10 || strncmp(k, "FOLDERROOT", 10)) continue;
        char *v = eq + 1;
        while (*v == ' ' || *v == '\t') ++v;
        snprintf(name, 256, "%s", v);
    }
    if (f) fclose(f);
    return name[0] && name[0] != '.' && !strchr(name, '/');
}

static int dir_path(const char *p) {
    if (strncmp(p, "/mnt/mmc", 8) || (p[8] && p[8] != '/') || strlen(p) > 1000) return 0;
    for (const char *s = p + 8; *s; ) {
        const char *e = strchr(++s, '/');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        if (!n || *s == '.') return 0;
        s += n;
    }
    return 1;
}

/* Folder view's M3U row (an `m3u` line of folder_list) opened: its songs in the file's order, each line read as the
 * playlists folder's are (playlists: a BOM, # lines and blank ones passed over, backslashes as slashes, a relative line
 * from the playlist's own folder), a line not naming a library song left out, paged as folder pages.
 * ponytail: stock plays an M3U's line whose file is on the card but not yet scanned; here it is left out until a scan. */
static void m3u_list(struct lclient *c, sqlite3 *d, const char *at, const struct largs *a) {
    char full[1300], line[1100], url[1300];
    snprintf(full, sizeof full, "%s%s", root, at);
    struct stat st;
    FILE *f = !stat(full, &st) && S_ISREG(st.st_mode) ? fopen(full, "r") : 0;
    if (!f) return lsay(c, "err none");
    sqlite3_stmt *st1 = 0;
    if (sqlite3_prepare_v2(d, "select " SONG_COLS " from s where s.fileurl = ?1 limit 1", -1, &st1, 0) != SQLITE_OK)
        return fclose(f), lsay(c, "err library");
    const char *slash = strrchr(at, '/');
    long n = 0;
    for (int first = 1; c->fd >= 0 && fgets(line, sizeof line, f); first = 0) {
        char *l = line;
        if (first && !strncmp(l, "\xef\xbb\xbf", 3)) l += 3;
        l[strcspn(l, "\r\n")] = 0;
        if (!*l || *l == '#') continue;
        for (char *ch = l; *ch; ++ch)
            if (*ch == '\\') *ch = '/';
        if (*l == '/') snprintf(url, sizeof url, "%s", l);
        else snprintf(url, sizeof url, "%.*s/%s", (int)(slash - at), at, l);
        tidy(url);
        sqlite3_bind_text(st1, 1, url, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st1) == SQLITE_ROW && n++ >= a->from && n <= a->from + a->count) song_line(c, st1);
        sqlite3_reset(st1);
    }
    fclose(f), sqlite3_finalize(st1);
    lsay(c, "ok");
}

static void folder_list(struct lclient *c, sqlite3 *d, const char *at, const struct largs *a) {
    /* the folders stock's listing leaves out, beside every name starting with '.' (demo 0x5d4af4 on) */
    static const char *const hidden[] = {"lost+found", "System Volume Information", "RECYCLER", "$RECYCLE.BIN", "lockscreenimage", 0};
    char full[1300];
    snprintf(full, sizeof full, "%s%s", root, at);
    DIR *dir = opendir(full);
    if (!dir) return lsay(c, "err none");
    struct dentry *v = 0;
    size_t n = 0, cap = 0;
    int bad = 0;
    for (struct dirent *e; !bad && strcmp(at, "/mnt/mmc/Android/data") && (e = readdir(dir));) { /* stock lists that one empty */
        int type = e->d_type;
        if (type == DT_UNKNOWN) { /* stock's stat for a type the filesystem does not say */
            struct stat st;
            char f[1600];
            snprintf(f, sizeof f, "%s/%s", full, e->d_name);
            type = stat(f, &st) ? DT_UNKNOWN : S_ISDIR(st.st_mode) ? DT_DIR : S_ISREG(st.st_mode) ? DT_REG : DT_UNKNOWN;
        }
        int k = 0, rank = -1;
        if (type == DT_DIR && e->d_name[0] != '.') {
            while (hidden[k] && strcmp(hidden[k], e->d_name)) ++k;
            rank = hidden[k] ? -1 : 0;
        } else if (type == DT_REG && strncmp(e->d_name, "._", 2)) {
            /* stock's M3U test: the name's last four bytes, or five for a five-byte extension, found in its list */
            size_t len = strlen(e->d_name);
            const char *dot = strrchr(e->d_name, '.');
            size_t tail = dot && strlen(dot) == 5 ? 5 : 4;
            if (len >= tail && strstr(".m3u .M3u .M3U .m3u8 .M3u8 .M3U8", e->d_name + len - tail)) rank = 1;
        }
        if (rank < 0 || strlen(e->d_name) >= sizeof v->name) continue;
        if (n == cap && !(v = realloc(v, (cap = cap * 2 + 32) * sizeof *v))) bad = 1;
        else v[n].rank = rank, v[n].cue = 0, v[n].start = 0, v[n].id = 0, snprintf(v[n].name, sizeof v[n].name, "%s", e->d_name), ++n;
    }
    closedir(dir);
    /* the songs: the library's rows of the folder's files, a CUE track's name its file's path */
    sqlite3_stmt *st = 0;
    if (!bad && sqlite3_prepare_v2(d, "select t.id, t.fileurl, t.time, exists (select 1 from main.vamp_files f where f.id = t.id and"
                                      " f.fileurl != t.fileurl) from main.songtable t where substr(t.fileurl, 1, length(?1) + 1) = ?1 || '/'"
                                      " and instr(substr(t.fileurl, length(?1) + 2), '/') = 0", -1, &st, 0) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, at, -1, SQLITE_TRANSIENT);
        while (!bad && sqlite3_step(st) == SQLITE_ROW) {
            const char *u = col(st, 1);
            int cue = sqlite3_column_int(st, 3);
            if (strlen(u) >= sizeof v->name) continue;
            if (n == cap && !(v = realloc(v, (cap = cap * 2 + 32) * sizeof *v))) { bad = 1; break; }
            v[n].rank = 2, v[n].cue = cue, v[n].start = sqlite3_column_int(st, 2), v[n].id = sqlite3_column_int64(st, 0);
            snprintf(v[n].name, sizeof v[n].name, "%s", cue ? u : u + strlen(at) + 1), ++n;
        }
    } else bad = 1;
    sqlite3_finalize(st), st = 0;
    if (!bad) qsort(v, n, sizeof *v, dir_cmp);
    if (!bad && sqlite3_prepare_v2(d, "select " SONG_COLS " from s where s.id = ?", -1, &st, 0) != SQLITE_OK) bad = 1;
    for (size_t i = (size_t)a->from; !bad && c->fd >= 0 && i < n && i < (size_t)(a->from + a->count); ++i) {
        char nm[1200], p[1400], pe[2000];
        if (v[i].rank == 2) {
            sqlite3_reset(st), sqlite3_bind_int64(st, 1, v[i].id);
            if (sqlite3_step(st) == SQLITE_ROW) song_line(c, st);
            continue;
        }
        snprintf(p, sizeof p, "%s/%s", at, v[i].name);
        lenc(nm, sizeof nm, v[i].name), lenc(pe, sizeof pe, p);
        lsay(c, "%s name=%s path=%s", v[i].rank ? "m3u" : "folder", nm, pe);
    }
    sqlite3_finalize(st);
    free(v);
    lsay(c, bad ? "err library" : "ok");
}

/* ---- Search (docs/libd.md#search) ----
 * Today's Search (patch/search_strip.c ss_filter) over the Library's music (all_songs of LIBRARY_MUSIC, MUSIC_WHERE):
 * a song whose title, artist or album holds the text, ASCII case aside (strcasestr, as LIKE's escaped pattern here),
 * in the Library's title order (title_less; equal titles in the album order, SONG_ORDER); an artist or an album whose
 * own name holds it, one a name, A to Z case aside. */
#define MUSIC_ONLY " s.fileurl not like '/mnt/mmc/audiobooks/%' and s.fileurl not like '/mnt/mmc/podcasts/%' and s.fileurl not like '%.m4b'"
struct hit { long long id; char title[512]; int at; };
static int search_cmp(const void *pa, const void *pb) {
    const struct hit *a = pa, *b = pb;
    return title_less(a->title, b->title) ? -1 : title_less(b->title, a->title) ? 1 : a->at - b->at;
}
static void search_say(struct lclient *c, sqlite3 *d, const char *pat, const struct largs *a) {
    sqlite3_stmt *st = 0;
    struct hit *v = 0;
    size_t n = 0, cap = 0;
    int bad = sqlite3_prepare_v2(d, "select s.id, s.name from s where (s.name like ?1 escape '\\' or s.songer like ?1 escape '\\'"
                                    " or s.album like ?1 escape '\\') and" MUSIC_ONLY SONG_ORDER, -1, &st, 0) != SQLITE_OK;
    if (!bad) sqlite3_bind_text(st, 1, pat, -1, SQLITE_TRANSIENT);
    while (!bad && sqlite3_step(st) == SQLITE_ROW) {
        if (n == cap) {
            struct hit *g = realloc(v, (cap = cap * 2 + 256) * sizeof *v);
            if (!g) { bad = 1; break; }
            v = g;
        }
        v[n].id = sqlite3_column_int64(st, 0), v[n].at = (int)n;
        snprintf(v[n].title, sizeof v[n].title, "%s", col(st, 1)), ++n;
    }
    sqlite3_finalize(st), st = 0;
    if (!bad) qsort(v, n, sizeof *v, search_cmp);
    if (!bad && sqlite3_prepare_v2(d, "select " SONG_COLS " from s where s.id = ?", -1, &st, 0) != SQLITE_OK) bad = 1;
    for (size_t i = (size_t)a->from; !bad && c->fd >= 0 && i < n && i < (size_t)(a->from + a->count); ++i) {
        sqlite3_reset(st), sqlite3_bind_int64(st, 1, v[i].id);
        if (sqlite3_step(st) == SQLITE_ROW) song_line(c, st);
    }
    sqlite3_finalize(st);
    free(v);
    lsay(c, bad ? "err library" : "ok");
}
/* `search-next TEXT` (docs/libd.md#search-next): for Search's letter strip, each character that can follow TEXT and
 * still find a song, under search_say's rule. Each song search_say would find for TEXT (MUSIC_ONLY, the same LIKE) is
 * walked, its title, artist and album, at every place TEXT is (ASCII case aside, as LIKE), and the character after it
 * counted once a song: a UTF-8 sequence whole, else the byte, A to Z as a to z. So a character's n is the songs
 * `search TEXT+CHAR` finds. At most next_max songs are walked, in the library's own order (the card's, then the
 * servers'); with more holding TEXT the answer says `cut walked=N` before `ok`, its counts those N songs'. */
static long next_max = NEXT_MAX; /* --next-max, for test/libd.py */
struct nextc { unsigned key; int n; long last; };
static unsigned next_key(const unsigned char *p, int *len) { /* the character at p, packed, its bytes in *len */
    int k = *p < 0x80 ? 1 : (*p & 0xe0) == 0xc0 ? 2 : (*p & 0xf0) == 0xe0 ? 3 : (*p & 0xf8) == 0xf0 ? 4 : 1;
    for (int i = 1; i < k; ++i)
        if ((p[i] & 0xc0) != 0x80) { k = 1; break; } /* a cut-short sequence (its NUL among them): the lead byte alone */
    unsigned key = k == 1 && *p >= 'A' && *p <= 'Z' ? *p + 32u : *p;
    for (int i = 1; i < k; ++i) key = key << 8 | p[i];
    return *len = k, key;
}
static int nextc_cmp(const void *pa, const void *pb) {
    const struct nextc *a = pa, *b = pb;
    return a->n != b->n ? b->n - a->n : a->key < b->key ? -1 : a->key > b->key;
}
static void search_next(struct lclient *c, sqlite3 *d, const char *text, const char *pat) {
    sqlite3_stmt *st = 0;
    struct nextc *v = 0;
    int *at = 0;                   /* v's places by key, open addressing, -1 free */
    size_t n = 0, slots = 0, tl = strlen(text);
    long songs = 0;
    int bad = sqlite3_prepare_v2(d, "select s.name, s.songer, s.album from s where (s.name like ?1 escape '\\' or s.songer like ?1 escape '\\'"
                                    " or s.album like ?1 escape '\\') and" MUSIC_ONLY " limit ?2", -1, &st, 0) != SQLITE_OK;
    if (!bad) sqlite3_bind_text(st, 1, pat, -1, SQLITE_TRANSIENT), sqlite3_bind_int64(st, 2, next_max + 1);
    while (!bad && songs < next_max && sqlite3_step(st) == SQLITE_ROW) {
        ++songs;
        for (int f = 0; !bad && f < 3; ++f) {
            const unsigned char *s = sqlite3_column_text(st, f);
            for (size_t i = 0; !bad && s && s[i]; ++i) {
                if (strncasecmp((const char *)s + i, text, tl) || !s[i + tl]) continue;
                int len;
                unsigned key = next_key(s + i + tl, &len);
                if (2 * (n + 1) > slots) { /* half full at most: twice the slots, every key placed again */
                    size_t more = slots ? 2 * slots : 256;
                    int *g = malloc(more * sizeof *g);
                    struct nextc *w = realloc(v, more / 2 * sizeof *v);
                    if (!g || !w) { free(g), v = w ? w : v, bad = 1; break; }
                    v = w, free(at), at = g, slots = more;
                    for (size_t j = 0; j < slots; ++j) at[j] = -1;
                    for (size_t j = 0; j < n; ++j) {
                        size_t h = v[j].key * 2654435761u & (slots - 1);
                        while (at[h] >= 0) h = (h + 1) & (slots - 1);
                        at[h] = (int)j;
                    }
                }
                size_t h = key * 2654435761u & (slots - 1);
                while (at[h] >= 0 && v[at[h]].key != key) h = (h + 1) & (slots - 1);
                if (at[h] < 0) at[h] = (int)n, v[n++] = (struct nextc){key, 0, 0};
                struct nextc *e = &v[at[h]];
                if (e->last != songs) e->last = songs, ++e->n; /* once a song, whichever fields and places have it */
            }
        }
    }
    int more = !bad && songs == next_max && sqlite3_step(st) == SQLITE_ROW; /* a song past next_max's: not walked */
    sqlite3_finalize(st);
    if (!bad) qsort(v, n, sizeof *v, nextc_cmp);
    for (size_t k = 0; !bad && c->fd >= 0 && k < n; ++k) {
        char ch[5] = {0}, enc[16];
        int len = v[k].key > 0xffffff ? 4 : v[k].key > 0xffff ? 3 : v[k].key > 0xff ? 2 : 1;
        for (int i = 0; i < len; ++i) ch[i] = (char)(v[k].key >> 8 * (len - 1 - i));
        lenc(enc, sizeof enc, ch);
        lsay(c, "next c=%s n=%d", enc, v[k].n);
    }
    if (more) lsay(c, "cut walked=%ld", songs);
    free(v), free(at);
    lsay(c, bad ? "err library" : "ok");
}
/* text as a LIKE pattern holding it anywhere, its %, _ and \ escaped */
static void like_pat(char *pat, size_t room, const char *text) {
    size_t j = 0;
    pat[j++] = '%';
    for (const char *p = text; *p && j + 4 < room; ++p) {
        if (*p == '%' || *p == '_' || *p == '\\') pat[j++] = '\\';
        pat[j++] = *p;
    }
    pat[j++] = '%', pat[j] = 0;
}

/* ---- Years (docs/libd.md#years) ----
 * Today's Years page (patch/library_lists.c era_menu, era_open_decade): albums grouped as Cover Flow tells them apart
 * (patch/offsets.inc ALBUM_GROUP: the name and the album artist case aside, and with no album artist the folder), the
 * music alone (MUSIC_WHERE: not the card's podcasts or audiobooks folders, not an .m4b), an album's year its tracks'
 * latest (ALBUM_YEAR of TRACK_YEAR: a year tag's first four digits), undated albums in no decade. ERA_GROUPS is a row
 * per album with its year, its song count and its first song (ALBUM_TRACK: the lowest disc, then track, then path). */
#define ERA_DECADES 32 /* library_lists.c's: the oldest 32 decades */
#define ERA_GROUPS                                                                                                                  \
    "select album, aa, id, kb, kd, max(ty) over w as y, count(*) over w as n, row_number() over (w order by dk, tk, fileurl, id) as r"  \
    " from (select s.album, s.aa, s.id, s.fileurl, lower(s.album) as ka, lower(ifnull(s.albumsonger, '')) as kb,"                   \
    " case ifnull(s.albumsonger, '') when '' then rtrim(s.fileurl, replace(s.fileurl, '/', '')) end as kd,"                          \
    " case when cast(s.year as text) glob '[1-9][0-9][0-9][0-9]*' then cast(substr(s.year, 1, 4) as integer) else 0 end as ty,"    \
    " max(min(ifnull(s.cd_num, 0), 9999), 0) as dk, max(min(ifnull(s.track, 0), 9999), 0) as tk from s"                            \
    " where s.fileurl not like '/mnt/mmc/audiobooks/%' and s.fileurl not like '/mnt/mmc/podcasts/%' and s.fileurl not like '%.m4b'" \
    " and ifnull(s.album, '') != '') window w as (partition by ka, kb, kd)"

static void lib_command(struct lclient *c, char *line) {
    char *rest = strchr(line, ' ');
    if (rest) *rest++ = 0;
    else rest = line + strlen(line);
    if (!strcmp(line, "caps")) return lsay(c, "caps songs song albums artists genres playlists playlist search art watch lyrics lyrics-fetch playlist-add delete about media folder decades m3u scan search-next playlist-otg offline");
    if (!strcmp(line, "watch")) return c->watch = 1, lsay(c, "ok");
    if (!strcmp(line, "scan")) { /* Update Library (docs/libd.md#update-library): the state, or with start a card scan */
        int start = !strcmp(rest, "start"), none = 0;
        char who[64];
        if (*rest && !start) return lsay(c, "err argument");
        if (start && !q2perm_allowed(c->fd, lib_passwd, lib_group, "library-write", who, sizeof who))
            return say("refused %s scan start: no library-write permission", who), lsay(c, "err permission");
        pthread_mutex_lock(&scan_mu);
        if (start && !(none = !sc.card_in) && !sc.running && !sc.want) sc.want = 1, kill(getpid(), SIGHUP);
        int running = sc.running || sc.want;
        long long last = sc.last;
        pthread_mutex_unlock(&scan_mu);
        return none ? lsay(c, "err none") : lsay(c, "scan state=%s last=%lld", running ? "running" : "idle", last);
    }
    if (!strcmp(line, "media")) { /* Library's Podcasts and Audiobooks rows: today's media_find (docs/libd.md#podcasts-and-audiobooks) */
        static const char *const kinds[] = {"podcasts", "Podcasts", "audiobooks", "Audiobooks"};
        if (*rest) return lsay(c, "err argument");
        char card[300], enc[1200], at[600];
        snprintf(card, sizeof card, "%s/mnt/mmc", root);
        for (int k = 0; k < 4; k += 2) {
            DIR *dir = opendir(card);
            int found = 0;
            for (struct dirent *e; dir && !found && (e = readdir(dir));)
                if ((e->d_type == DT_DIR || e->d_type == DT_UNKNOWN) && !strcasecmp(e->d_name, kinds[k + 1])) {
                    snprintf(at, sizeof at, "/mnt/mmc/%s", e->d_name), lenc(enc, sizeof enc, at), found = 1;
                    lsay(c, "media kind=%s path=%s", kinds[k], enc);
                }
            if (dir) closedir(dir);
        }
        char name[256];
        struct stat rs;
        if (folder_root(name) && (snprintf(at, sizeof at, "%s/mnt/mmc/%s", root, name), !stat(at, &rs)) && S_ISDIR(rs.st_mode))
            snprintf(at, sizeof at, "/mnt/mmc/%s", name), lenc(enc, sizeof enc, at), lsay(c, "media kind=root path=%s", enc);
        return lsay(c, "ok");
    }
    static const char *const SONG_KEYS[] = {"album", "artist", "genre", "source", "decade", 0}, *const NONE[] = {0},
                             *const ALBUM_KEYS[] = {"artist", "decade", "name", 0}, *const ARTIST_KEYS[] = {"name", 0}, *const PL_KEYS[] = {"id", "app", "pid", "q2", 0};
    int known = !strcmp(line, "songs") || !strcmp(line, "song") || !strcmp(line, "albums") || !strcmp(line, "artists") ||
                !strcmp(line, "genres") || !strcmp(line, "playlists") || !strcmp(line, "playlist") || !strcmp(line, "search") ||
                !strcmp(line, "art") || !strcmp(line, "lyrics") || !strcmp(line, "delete") || !strcmp(line, "about") ||
                !strcmp(line, "folder") || !strcmp(line, "decades") || !strcmp(line, "m3u") || !strcmp(line, "search-next") ||
                !strcmp(line, "offline");
    if (!known) return lsay(c, "err command");
    if (!strcmp(line, "lyrics") && !strncmp(rest, "fetch", 5) && (!rest[5] || rest[5] == ' ')) { /* it writes the card */
        char who[100];
        if (!q2perm_allowed(c->fd, lib_passwd, lib_group, "library-write", who, sizeof who))
            return say("refused %s lyrics fetch: no library-write permission", who), lsay(c, "err permission");
        sqlite3 *d = lib_open();
        if (!d) return lsay(c, "err library");
        lyrics_fetch(c, d, rest + 5 + (rest[5] == ' '));
        return (void)sqlite3_close(d);
    }
    if (!strcmp(line, "playlist") && !strncmp(rest, "add", 3) && (!rest[3] || rest[3] == ' ')) { /* it writes stock's database.db */
        char who[100];
        if (!q2perm_allowed(c->fd, lib_passwd, lib_group, "library-write", who, sizeof who))
            return say("refused %s playlist add: no library-write permission", who), lsay(c, "err permission");
        return playlist_add(c, rest + 3 + (rest[3] == ' '));
    }
    if (!strcmp(line, "offline")) { /* a request to the song's app (docs/libd.md#sync-offline): library-write */
        char who[100];
        if (!q2perm_allowed(c->fd, lib_passwd, lib_group, "library-write", who, sizeof who))
            return say("refused %s offline: no library-write permission", who), lsay(c, "err permission");
        return sync_ask(c, rest);
    }
    if (!strcmp(line, "delete")) { /* library.db, with file the card's music too, with q2=N stock's database.db: library-write,
                                    * and for file music-files */
        char who[100], *sp = strchr(rest, ' '), *w, *e;
        int file = 0;
        long q2 = -1;
        if (sp) *sp++ = 0;
        for (w = sp; w && *w; w = e) {
            if ((e = strchr(w, ' '))) *e++ = 0;
            if (!strcmp(w, "file") && !file) file = 1;
            else if (!strncmp(w, "q2=", 3) && q2 < 0 && isdigit((unsigned char)w[3]) && (q2 = strtol(w + 3, &w, 10), !*w) && q2 <= 99) {}
            else return lsay(c, "err argument");
        }
        if (!q2perm_allowed(c->fd, lib_passwd, lib_group, "library-write", who, sizeof who) ||
            (file && !q2perm_allowed(c->fd, lib_passwd, lib_group, "music-files", who, sizeof who)))
            return say("refused %s delete: no %s permission", who, file ? "library-write or music-files" : "library-write"), lsay(c, "err permission");
        return song_delete(c, rest, file, q2);
    }
    /* playlist otg: today's On-The-Go, no playlist row of its own (docs/platform/library.md#on-the-go) */
    int otg = !strcmp(line, "playlist") && !strncmp(rest, "otg", 3) && (!rest[3] || rest[3] == ' ');
    if (otg) rest += 3 + (rest[3] == ' ');
    struct largs a;
    char q[1500], *end;
    long long id = 0;
    char text[600] = "";
    int next = 0; /* search-next TEXT */
    if (!strcmp(line, "song") || !strcmp(line, "art") || !strcmp(line, "lyrics") || !strcmp(line, "about")) {
        id = strtoll(rest, &end, 10);
        if (!isdigit((unsigned char)*rest) || *end) return lsay(c, "err argument");
    } else if (!strcmp(line, "search-next")) { /* search-next TEXT, one word or none */
        snprintf(text, sizeof text, "%s", rest);
        if (strchr(text, ' ')) return lsay(c, "err argument");
        ldec(text);
        next = 1;
    } else if (!strcmp(line, "search") || !strcmp(line, "folder") || !strcmp(line, "m3u")) {
        char *sp = strchr(rest, ' ');
        if (sp) *sp++ = 0;
        snprintf(text, sizeof text, "%s", rest);
        ldec(text);
        if (!*text || largs(sp ? sp : rest + strlen(rest), NONE, &a) || (line[0] != 's' && !dir_path(text)) || (line[0] == 'm' && !m3u(strrchr(text, '/') + 1))) return lsay(c, "err argument");
    } else if (largs(rest, !strcmp(line, "songs") ? SONG_KEYS : !strcmp(line, "albums") ? ALBUM_KEYS : !strcmp(line, "artists") ? ARTIST_KEYS : !strcmp(line, "playlist") ? PL_KEYS : NONE,
                     &a) || (a.v[2] && !strcmp(line, "albums") && (a.v[0] || a.v[1] || !*a.v[2])) || (a.v[0] && !strcmp(line, "artists") && !*a.v[0])) {
        return lsay(c, "err argument");
    }
    sqlite3 *d = lib_open();
    if (!d) return lsay(c, "err library");
    sqlite3_stmt *st = 0, *ga = 0; /* ga: group_away's */
    if (!strcmp(line, "songs") && a.v[4]) {
        /* a decade's songs as today's Years Play All queues them (library_lists.c era_decade_songs, ordered): the page's
         * album order (year, name, album artist, folder), each album by disc, track and path */
        long from = strtol(a.v[4], &end, 10);
        if (*end || !isdigit((unsigned char)*a.v[4]) || from % 10 || a.v[0] || a.v[1] || a.v[2] || a.v[3]) lsay(c, "err argument");
        else if (sqlite3_prepare_v2(d, "select " SONG_COLS " from s join (" ERA_GROUPS ") g on g.id = s.id where g.y between ?1 and ?1 + 9"
                                       " order by g.y, g.album collate nocase, g.kb, g.kd, ifnull(s.cd_num, 0), ifnull(s.track, 0), s.fileurl, s.id"
                                       " limit ?2 offset ?3", -1, &st, 0) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, from), sqlite3_bind_int64(st, 2, a.count), sqlite3_bind_int64(st, 3, a.from);
            while (c->fd >= 0 && sqlite3_step(st) == SQLITE_ROW) song_line(c, st);
            lsay(c, "ok");
        } else lsay(c, "err library");
    } else if (!strcmp(line, "songs")) {
        static const char *const where[] = {" and s.album = ?%d collate nocase", " and (s.songer = ?%d collate nocase or s.albumsonger = ?%d collate nocase)",
                                            " and s.style = ?%d collate nocase", " and s.source = ?%d"};
        const char *texts[4];
        int nt = 0;
        size_t k = (size_t)snprintf(q, sizeof q, "select " SONG_COLS " from s where 1");
        for (int i = 0; i < 4; ++i)
            if (a.v[i]) texts[nt++] = a.v[i], k += (size_t)snprintf(q + k, sizeof q - k, where[i], nt, nt);
        snprintf(q + k, sizeof q - k, SONG_ORDER " limit ?%d offset ?%d", nt + 1, nt + 2);
        if (!songs_of(c, d, q, texts, nt, &a)) lsay(c, "ok");
        else lsay(c, "err library");
    } else if (!strcmp(line, "song")) {
        if (sqlite3_prepare_v2(d, "select " SONG_COLS " from s where s.id = ?", -1, &st, 0) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, id);
            if (sqlite3_step(st) == SQLITE_ROW) song_line(c, st);
            else lsay(c, "err none");
        }
    } else if (next) {
        char pat[1300];
        like_pat(pat, sizeof pat, text);
        search_next(c, d, text, pat);
    } else if (!strcmp(line, "search")) {
        char pat[1300];
        like_pat(pat, sizeof pat, text);
        search_say(c, d, pat, &a);
    } else if (!strcmp(line, "folder")) {
        folder_list(c, d, text, &a);
    } else if (!strcmp(line, "m3u")) {
        m3u_list(c, d, text, &a);
    } else if (!strcmp(line, "decades")) {
        if (*rest) lsay(c, "err argument");
        else if (sqlite3_prepare_v2(d, "select y / 10 * 10, count(*) from (" ERA_GROUPS ") where r = 1 and y > 0 group by 1 order by 1 limit ?",
                                    -1, &st, 0) == SQLITE_OK) {
            sqlite3_bind_int(st, 1, ERA_DECADES);
            while (c->fd >= 0 && sqlite3_step(st) == SQLITE_ROW)
                lsay(c, "decade year=%d albums=%d", sqlite3_column_int(st, 0), sqlite3_column_int(st, 1));
            lsay(c, "ok");
        } else lsay(c, "err library");
    } else if ((!strcmp(line, "albums") && a.v[2]) || (!strcmp(line, "artists") && a.v[0])) {
        /* Search's Albums and Artists tabs (ss_filter): each album name, or each song artist, of the music that holds
         * the text, once a name case aside, A to Z; an album's line as albums gives it, its first song in the album
         * order, an artist's with its own songs' counts */
        char pat[1300];
        int albums = line[1] == 'l';
        like_pat(pat, sizeof pat, a.v[albums ? 2 : 0]);
        if (sqlite3_prepare_v2(d, albums ? "select album, aa, y, n, id from (select s.album, s.aa, s.id, max(s.year) over w as y, count(*) over w as n,"
                                           " row_number() over (w order by s.aa collate nocase, s.cd_num, s.track, s.name collate nocase, s.id) as r"
                                           " from s where s.album like ?1 escape '\\' and" MUSIC_ONLY " window w as (partition by lower(s.album)))"
                                           " where r = 1 order by album collate nocase limit ?2 offset ?3"
                                         : "select min(s.songer), count(distinct case when coalesce(s.album, '') != '' then lower(s.album) end), count(*)"
                                           " from s where s.songer like ?1 escape '\\' and" MUSIC_ONLY " group by s.songer collate nocase"
                                           " order by s.songer collate nocase limit ?2 offset ?3", -1, &st, 0) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, pat, -1, SQLITE_TRANSIENT), sqlite3_bind_int64(st, 2, a.count), sqlite3_bind_int64(st, 3, a.from);
            while (c->fd >= 0 && sqlite3_step(st) == SQLITE_ROW) {
                char al[1200], aa[1200];
                lenc(al, sizeof al, col(st, 0)), lenc(aa, sizeof aa, col(st, 1));
                if (albums) lsay(c, "album name=%s artist=%s year=%d songs=%d first=%lld%s", al, aa, sqlite3_column_int(st, 2),
                                 sqlite3_column_int(st, 3), sqlite3_column_int64(st, 4), group_away(d, &ga, 0, col(st, 0)));
                else lsay(c, "artist name=%s albums=%d songs=%d%s", al, sqlite3_column_int(st, 1), sqlite3_column_int(st, 2),
                          group_away(d, &ga, 1, col(st, 0)));
            }
            lsay(c, "ok");
        } else lsay(c, "err library");
        sqlite3_finalize(ga);
    } else if (!strcmp(line, "albums") && a.v[1]) {
        /* a decade's albums, as its Years page lists them: by year, then name, album artist and folder, case aside */
        long from = strtol(a.v[1], &end, 10);
        if (*end || !isdigit((unsigned char)*a.v[1]) || from % 10) lsay(c, "err argument");
        else if (sqlite3_prepare_v2(d, "select album, aa, y, n, id from (" ERA_GROUPS ") where r = 1 and y between ?1 and ?1 + 9"
                                       " and (?2 is null or aa = ?2 collate nocase) order by y, album collate nocase, kb, kd limit ?3 offset ?4",
                                    -1, &st, 0) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, from), sqlite3_bind_int64(st, 3, a.count), sqlite3_bind_int64(st, 4, a.from);
            if (a.v[0]) sqlite3_bind_text(st, 2, a.v[0], -1, SQLITE_TRANSIENT);
            while (c->fd >= 0 && sqlite3_step(st) == SQLITE_ROW) {
                char al[1200], aa[1200];
                lenc(al, sizeof al, col(st, 0)), lenc(aa, sizeof aa, col(st, 1));
                lsay(c, "album name=%s artist=%s year=%d songs=%d first=%lld%s", al, aa, sqlite3_column_int(st, 2), sqlite3_column_int(st, 3),
                     sqlite3_column_int64(st, 4), group_away(d, &ga, 0, col(st, 0)));
            }
            lsay(c, "ok");
        } else lsay(c, "err library");
        sqlite3_finalize(ga);
    } else if (!strcmp(line, "albums")) {
        snprintf(q, sizeof q, "select s.album, s.aa, max(s.year), count(*) from s where coalesce(s.album, '') != ''%s"
                              " group by s.aa collate nocase, s.album collate nocase order by s.aa collate nocase, s.album collate nocase"
                              " limit ? offset ?", a.v[0] ? " and s.aa = ? collate nocase" : "");
        sqlite3_stmt *first = 0;
        if (sqlite3_prepare_v2(d, q, -1, &st, 0) == SQLITE_OK &&
            sqlite3_prepare_v2(d, "select s.id from s where s.album = ?1 collate nocase and s.aa = ?2 collate nocase"
                                  " order by s.cd_num, s.track, s.name collate nocase, s.id limit 1", -1, &first, 0) == SQLITE_OK) {
            int b = 1;
            if (a.v[0]) sqlite3_bind_text(st, b++, a.v[0], -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, b++, a.count), sqlite3_bind_int64(st, b, a.from);
            while (c->fd >= 0 && sqlite3_step(st) == SQLITE_ROW) {
                char al[1200], aa[1200];
                lenc(al, sizeof al, col(st, 0)), lenc(aa, sizeof aa, col(st, 1));
                sqlite3_reset(first);
                sqlite3_bind_text(first, 1, col(st, 0), -1, SQLITE_TRANSIENT), sqlite3_bind_text(first, 2, col(st, 1), -1, SQLITE_TRANSIENT);
                long long f = sqlite3_step(first) == SQLITE_ROW ? sqlite3_column_int64(first, 0) : 0;
                lsay(c, "album name=%s artist=%s year=%d songs=%d first=%lld%s", al, aa, sqlite3_column_int(st, 2), sqlite3_column_int(st, 3), f,
                     group_away(d, &ga, 0, col(st, 0)));
            }
            lsay(c, "ok");
        } else lsay(c, "err library");
        sqlite3_finalize(first), sqlite3_finalize(ga);
    } else if (!strcmp(line, "artists") || !strcmp(line, "genres")) {
        int artists = line[0] == 'a';
        if (sqlite3_prepare_v2(d, artists ? "select s.aa, count(distinct case when coalesce(s.album, '') != '' then lower(s.album) end), count(*)"
                                            " from s where s.aa != '' group by s.aa collate nocase order by s.aa collate nocase limit ? offset ?"
                                          : "select s.style, 0, count(*) from s where coalesce(s.style, '') != '' group by s.style collate nocase"
                                            " order by s.style collate nocase limit ? offset ?", -1, &st, 0) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, a.count), sqlite3_bind_int64(st, 2, a.from);
            while (c->fd >= 0 && sqlite3_step(st) == SQLITE_ROW) {
                char n[1200];
                lenc(n, sizeof n, col(st, 0));
                if (artists) lsay(c, "artist name=%s albums=%d songs=%d%s", n, sqlite3_column_int(st, 1), sqlite3_column_int(st, 2),
                                  group_away(d, &ga, 1, col(st, 0)));
                else lsay(c, "genre name=%s songs=%d", n, sqlite3_column_int(st, 2));
            }
            lsay(c, "ok");
        } else lsay(c, "err library");
        sqlite3_finalize(ga);
    } else if (!strcmp(line, "playlists")) {
        if (sqlite3_prepare_v2(d, "select p.cd_num, p.name, (select count(*) from main.playlist i join s on s.fileurl = i.fileurl and"
                                  " s.source = 'card' where i.cd_num = p.cd_num and i.id > 100) from main.playlist p where p.id <= 100"
                                  " order by p.cd_num", -1, &st, 0) == SQLITE_OK) {
            while (c->fd >= 0 && sqlite3_step(st) == SQLITE_ROW) {
                char n[1200];
                lenc(n, sizeof n, col(st, 1));
                lsay(c, "playlist id=%d name=%s songs=%d", sqlite3_column_int(st, 0), n, sqlite3_column_int(st, 2));
            }
        }
        sqlite3_finalize(st), st = 0;
        /* the Q2's own, today's firmware's (stock's database.db), by name: a song the library has, by its path */
        if (sqlite3_prepare_v2(d, "select p.cd_num, p.name, (select count(*) from stock.playlist i where i.cd_num = p.cd_num and i.id > 100"
                                  " and exists (select 1 from s where s.fileurl = i.fileurl)) from stock.playlist p where p.id <= 100"
                                  " order by p.name collate nocase, p.cd_num", -1, &st, 0) == SQLITE_OK) {
            while (c->fd >= 0 && sqlite3_step(st) == SQLITE_ROW) {
                char n[1200];
                lenc(n, sizeof n, col(st, 1));
                lsay(c, "playlist q2=%d name=%s songs=%d", sqlite3_column_int(st, 0), n, sqlite3_column_int(st, 2));
            }
        }
        sqlite3_finalize(st), st = 0;
        if (sqlite3_prepare_v2(d, "select p.app, p.pid, p.name, (select count(*) from cat.serveritem i join s on (coalesce(i.path, '') != ''"
                                  " and s.source = 'card' and s.fileurl = i.path) or (coalesce(i.path, '') = '' and s.id = (select m.id from"
                                  " cat.servermeta m where m.app = i.app and m.sid = i.sid)) where i.app = p.app and i.pid = p.pid)"
                                  " from cat.serverpl p order by p.app, p.rowid", -1, &st, 0) == SQLITE_OK) {
            while (c->fd >= 0 && sqlite3_step(st) == SQLITE_ROW) {
                char ap[200], pid[600], n[1200];
                lenc(ap, sizeof ap, col(st, 0)), lenc(pid, sizeof pid, col(st, 1)), lenc(n, sizeof n, col(st, 2));
                lsay(c, "playlist app=%s pid=%s name=%s songs=%d", ap, pid, n, sqlite3_column_int(st, 3));
            }
        }
        lsay(c, "ok");
    } else if (!strcmp(line, "playlist")) {
        const char *texts[2] = {0, 0};
        int own = a.v[3] && !a.v[0] && !a.v[1] && !a.v[2], card = (a.v[0] && !a.v[1] && !a.v[2] && !a.v[3]) || own,
            server = !a.v[0] && a.v[1] && a.v[2] && !a.v[3];
        const char *num = own ? a.v[3] : a.v[0];
        long n = card ? strtol(num, &end, 10) : 0;
        if (otg) { /* its songs in the order added, as stock's sort_playlist_addtime (playlist_pages.c) lists them */
            if (a.v[0] || a.v[1] || a.v[2] || a.v[3]) lsay(c, "err argument");
            else if (snprintf(q, sizeof q, "select " SONG_COLS " from stock.playlist i join s on s.fileurl = i.fileurl"
                                           " where i.cd_num = %d and i.id > 100 order by i.id limit ?1 offset ?2", OTG),
                     !songs_of(c, d, q, texts, 0, &a))
                lsay(c, "ok");
            else lsay(c, "err library");
        } else if ((!card && !server) || (card && (*end || !isdigit((unsigned char)*num)))) {
            lsay(c, "err argument");
        } else {
            if (card) snprintf(q, sizeof q, "select count(*) from %s.playlist where id <= 100 and cd_num = %ld", own ? "stock" : "main", n);
            else snprintf(q, sizeof q, "select count(*) from cat.serverpl where app = ?1 and pid = ?2");
            int there = 0;
            if (sqlite3_prepare_v2(d, q, -1, &st, 0) == SQLITE_OK) {
                if (server) sqlite3_bind_text(st, 1, a.v[1], -1, SQLITE_TRANSIENT), sqlite3_bind_text(st, 2, a.v[2], -1, SQLITE_TRANSIENT);
                there = sqlite3_step(st) == SQLITE_ROW && sqlite3_column_int(st, 0) > 0;
            }
            if (!there) {
                lsay(c, "err none");
            } else if (card) {
                /* a card M3U's songs are the card's; the Q2's own may hold server rows, each by its path */
                snprintf(q, sizeof q, "select " SONG_COLS " from %s.playlist i join s on s.fileurl = i.fileurl%s"
                                      " where i.cd_num = %ld and i.id > 100 order by i.id limit ?1 offset ?2", own ? "stock" : "main",
                         own ? "" : " and s.source = 'card'", n);
                if (!songs_of(c, d, q, texts, 0, &a)) lsay(c, "ok");
                else lsay(c, "err library");
            } else {
                texts[0] = a.v[1], texts[1] = a.v[2];
                if (!songs_of(c, d, "select " SONG_COLS " from cat.serveritem i join s on (coalesce(i.path, '') != '' and s.source = 'card'"
                                    " and s.fileurl = i.path) or (coalesce(i.path, '') = '' and s.id = (select m.id from cat.servermeta m"
                                    " where m.app = i.app and m.sid = i.sid)) where i.app = ?1 and i.pid = ?2 order by i.pos limit ?3 offset ?4",
                              texts, 2, &a))
                    lsay(c, "ok");
                else lsay(c, "err library");
            }
        }
    } else if (!strcmp(line, "lyrics")) {
        char url[1100] = "";
        if (sqlite3_prepare_v2(d, "select fileurl from main.songtable where id = ?", -1, &st, 0) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, id);
            if (sqlite3_step(st) == SQLITE_ROW) snprintf(url, sizeof url, "%s", col(st, 0));
        }
        sqlite3_finalize(st), st = 0;
        if (*url) lyrics_say(c, id, url);
        else lyrics_server(c, d, id);
    } else if (!strcmp(line, "about")) {
        /* Now Playing More's About (patch/np_about.c): what the song line has not, the file's path, its format by its
         * extension, the bit depth and rate the scan read, its size and the average bit rate from them (0 unknown: a CUE
         * track, whose size is its file's), and for a server song the offline copy it plays from, if any */
        int server = id >= 0x40000000;
        if (sqlite3_prepare_v2(d, server ? "select t.fileurl, t.bitdepth, t.samprate, t.time, m.local, 0, 0 from cat.servertable t"
                                           " left join cat.servermeta m on m.id = t.id where t.id = ?"
                                         : "select t.fileurl, t.bitdepth, t.samprate, max(t.time_end - t.time, 0), '',"
                                           " (select f.size from main.vamp_files f where f.id = t.id order by f.fileurl limit 1),"
                                           " exists (select 1 from main.vamp_files f where f.id = t.id and f.fileurl != t.fileurl)"
                                           " from main.songtable t where t.id = ?", -1, &st, 0) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, id);
            if (sqlite3_step(st) == SQLITE_ROW) {
                char u[1200], copy[1200], ext[40] = "", full[1400];
                const char *url = col(st, 0), *dot = strrchr(url, '.'), *local = col(st, 4);
                long long size = sqlite3_column_int64(st, 5);
                int len = sqlite3_column_int(st, 3), cue = sqlite3_column_int(st, 6);
                struct stat sb;
                if (dot && !strchr(dot, '/')) lenc(ext, sizeof ext, dot + 1);
                if (server && *local) snprintf(full, sizeof full, "%s%s", root, local), size = stat(full, &sb) ? 0 : (long long)sb.st_size;
                lenc(u, sizeof u, url), lenc(copy, sizeof copy, local);
                lsay(c, "about id=%lld path=%s format=%s bits=%d rate=%d kbps=%lld size=%lld copy=%s", id, u, ext,
                     sqlite3_column_int(st, 1), sqlite3_column_int(st, 2), !cue && len > 0 ? size * 8 / len / 1000 : 0, size, copy);
            } else {
                lsay(c, "err none");
            }
        }
    } else if (!strcmp(line, "art")) {
        if (sqlite3_prepare_v2(d, "select c.file from main.vamp_cover c join main.songtable t on t.id = c.id where c.id = ?"
                                  " and coalesce(c.file, '') != ''", -1, &st, 0) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, id);
            if (sqlite3_step(st) == SQLITE_ROW) {
                char f[1200];
                lenc(f, sizeof f, col(st, 0));
                lsay(c, "art id=%lld file=%s", id, f);
            } else {
                lsay(c, "err none");
            }
        }
    }
    sqlite3_finalize(st);
    sqlite3_close(d);
}

static void lib_line(struct lclient *c, char *line) {
    if (!c->hello) {
        if (strcmp(line, "Q2LIB/1")) return lsay(c, "err version"), (void)(c->fd >= 0 && close(c->fd)), (void)(c->fd = -1);
        char who[100];
        if (!q2perm_allowed(c->fd, lib_passwd, lib_group, "library", who, sizeof who)) {
            say("refused %s: no library permission", who); /* docs/platform/packages.md#users-and-groups */
            lsay(c, "err permission");
            if (c->fd >= 0) close(c->fd), c->fd = -1;
            return;
        }
        c->hello = 1;
        return lsay(c, "Q2LIB/1 ok");
    }
    lib_command(c, line);
}

static void lib_read(struct lclient *c) {
    ssize_t got = recv(c->fd, c->in + c->n, sizeof c->in - 1 - c->n, 0);
    if (got <= 0) {
        close(c->fd), c->fd = -1;
        return;
    }
    c->n += (size_t)got;
    lib_lines(c);
}

/* the whole lines c has sent, each answered in turn; none while its answer waits for a server (srv_drain goes on) */
static void lib_lines(struct lclient *c) {
    char *p = c->in, *nl;
    while (c->fd >= 0 && !c->pending && (nl = memchr(p, '\n', c->n - (size_t)(p - c->in)))) {
        *nl = 0;
        if (nl > p && nl[-1] == '\r') nl[-1] = 0;
        lib_line(c, p);
        p = nl + 1;
    }
    if (c->fd < 0) return;
    c->n -= (size_t)(p - c->in);
    memmove(c->in, p, c->n);
    if (!c->pending && c->n >= sizeof c->in - 1) close(c->fd), c->fd = -1; /* a line past 512 bytes */
}

struct fstamp { ino_t ino; long long size, sec, nsec; };
static struct fstamp stamp_of(const char *p) {
    struct stat st;
    if (stat(p, &st)) return (struct fstamp){0, -1, 0, 0};
    return (struct fstamp){st.st_ino, (long long)st.st_size, (long long)st.st_mtim.tv_sec, (long long)st.st_mtim.tv_nsec};
}

static void *lib_serve(void *arg) {
    int lfd = *(int *)arg;
    unsigned gens = 0, seen_runs = 0, seen_ends = 0;
    struct fstamp seen[2] = {stamp_of(lib_db), stamp_of(cat_db)};
    for (int i = 0; i < LIB_CLIENTS; ++i) lc[i].fd = -1;
    for (;;) {
        struct pollfd p[2 + LIB_CLIENTS];
        p[0] = (struct pollfd){.fd = lfd, .events = POLLIN};
        for (int i = 0; i < LIB_CLIENTS; ++i) p[1 + i] = (struct pollfd){.fd = lc[i].pending ? -1 : lc[i].fd, .events = POLLIN};
        p[1 + LIB_CLIENTS] = (struct pollfd){.fd = lq.wake[0], .events = POLLIN}; /* a lyrics fetch's outcome, a server's lyrics */
        poll(p, 2 + LIB_CLIENTS, 1000);
        if (p[0].revents & POLLIN) {
            int fd = accept4(lfd, 0, 0, SOCK_CLOEXEC), i = 0;
            while (fd >= 0 && i < LIB_CLIENTS && lc[i].fd >= 0) ++i;
            if (fd >= 0 && i == LIB_CLIENTS) close(fd);
            else if (fd >= 0) {
                struct timeval tv = {2, 0};
                setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
                lc[i] = (struct lclient){.fd = fd, .gen = ++gens};
            }
        }
        for (int i = 0; i < LIB_CLIENTS; ++i)
            if (lc[i].fd >= 0 && p[1 + i].fd == lc[i].fd && p[1 + i].revents) lib_read(&lc[i]);
        if (p[1 + LIB_CLIENTS].revents) lrc_drain(), srv_drain();
        sync_poll(); /* a Sync Offline request: written once its app listens, its answer told */
        /* A scan's start before its files' changes, its end after them: the end counted before the files are looked
         * at (a scan over has written both by then), the start after (a file written again had its scan begun). */
        pthread_mutex_lock(&scan_mu);
        unsigned ends = sc.ends;
        long long last = sc.last;
        pthread_mutex_unlock(&scan_mu);
        const char *files[2] = {lib_db, cat_db}, *names[2] = {"library", "catalogue"};
        struct fstamp now[2] = {stamp_of(files[0]), stamp_of(files[1])};
        pthread_mutex_lock(&scan_mu);
        unsigned runs = sc.runs;
        long long run_last = sc.run_last;
        pthread_mutex_unlock(&scan_mu);
        for (int i = 0; runs != seen_runs && i < LIB_CLIENTS; ++i)
            if (lc[i].fd >= 0 && lc[i].watch) lsay(&lc[i], "scan state=running last=%lld", run_last);
        seen_runs = runs;
        for (int f = 0; f < 2; ++f) { /* written again: a new file renamed over it, or changed in place */
            if (!memcmp(&now[f], &seen[f], sizeof now[f])) continue;
            seen[f] = now[f];
            for (int i = 0; i < LIB_CLIENTS; ++i)
                if (lc[i].fd >= 0 && lc[i].watch) lsay(&lc[i], "changed %s", names[f]);
        }
        for (int i = 0; ends != seen_ends && i < LIB_CLIENTS; ++i)
            if (lc[i].fd >= 0 && lc[i].watch) lsay(&lc[i], "scan state=idle last=%lld", last);
        seen_ends = ends;
    }
    return 0;
}

/* the socket, 0660 and the library group's, its thread and lyrics fetch's; signals stay the main thread's */
static void lib_start(void) {
    static int lfd;
    snprintf(lib_db, sizeof lib_db, "%s", path("/mnt/data/vamp/library.db"));
    snprintf(cat_db, sizeof cat_db, "%s", path("/mnt/mmc/.vamp/catalogue.db"));
    snprintf(stock_db, sizeof stock_db, "%s", path("/mnt/data/database.db"));
    snprintf(lib_passwd, sizeof lib_passwd, "%s", path("/etc/passwd"));
    snprintf(lib_group, sizeof lib_group, "%s", path("/etc/group"));
    snprintf(lib_sock, sizeof lib_sock, "%s", path("/run/vamp/lib.sock"));
    snprintf(lib_ca, sizeof lib_ca, "%s", path("/etc/scrobble-ca.pem")); /* q2scrobd's and onlinematch.c's: GTS Root R4 signs LRCLIB */
    /* a server app's own server may have any public CA: Mozilla's bundle, as the stock firmware's (tools/build.py STOCK_CA) */
    snprintf(lib_webca, sizeof lib_webca, "%s", path("/etc/ssl/certs/ca-certificates.crt"));
    snprintf(lib_net, sizeof lib_net, "%s", path("/run/vamp/net.sock"));
    mkdir(path("/run"), 0755), mkdir(path("/run/vamp"), 0755);
    unlink(lib_sock);
    lfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (lfd < 0 || q2perm_bind(lfd, lib_sock, lib_group, "library") || listen(lfd, LIB_CLIENTS)) /* 0660, the library group's */
        return say("Q2LIB/1: %s: %s", lib_sock, strerror(errno));
    sigset_t all, old;
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, &old);
    pthread_t t;
    if (!pipe(lq.wake)) /* the worker's wake for the socket's thread, never blocking it */
        for (int i = 0; i < 2; ++i) fcntl(lq.wake[i], F_SETFL, O_NONBLOCK), fcntl(lq.wake[i], F_SETFD, FD_CLOEXEC);
    if (lq.wake[0] >= 0 && pthread_create(&t, 0, lrc_worker, 0)) say("lyrics fetch: no thread"), close(lq.wake[0]), lq.wake[0] = -1;
    else if (lq.wake[0] >= 0) pthread_detach(t);
    if (lq.wake[0] >= 0 && !pthread_create(&t, 0, srv_worker, 0)) pthread_detach(t), sq.up = 1; /* a server's lyrics */
    else say("server lyrics: no thread");
    if (pthread_create(&t, 0, lib_serve, &lfd)) say("Q2LIB/1: no thread");
    else pthread_detach(t);
    pthread_sigmask(SIG_SETMASK, &old, 0);
}

/* ---- when ---- */

/* a card scan begun or over (sc), the socket's thread woken to tell it */
static void scan_state(int running) {
    pthread_mutex_lock(&scan_mu);
    if (running) sc.running = 1, sc.want = 0, sc.run_last = sc.last, ++sc.runs;
    else sc.running = 0, ++sc.ends;
    pthread_mutex_unlock(&scan_mu);
    if (lq.wake[1] >= 0 && write(lq.wake[1], "", 1) < 0) { /* the pipe full: a wake is already waiting */
    }
}

static void run_after(void) {
    if (*after && system(after) != 0) say("%s failed", after);
}

static void card_stamp(char *out, size_t room) { /* the card's mount line, "" when it is not mounted */
    char line[600];
    FILE *f = fopen(path("/proc/mounts"), "r");
    out[0] = 0;
    while (f && fgets(line, sizeof line, f))
        if (strstr(line, " /mnt/mmc ")) snprintf(out, room, "%s", line);
    if (f) fclose(f);
}

static void on_hup(int s) { (void)s, again = 1; }
static void on_term(int s) { (void)s, stopping = 1; }

int main(int argc, char **argv) {
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--root") && i + 1 < argc) snprintf(root, sizeof root, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--once")) once = 1;
        else if (!strcmp(argv[i], "--after") && i + 1 < argc) snprintf(after, sizeof after, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--lrclib") && i + 1 < argc) lrclib_search_url = argv[++i]; /* a test's stand-in */
        else if (!strcmp(argv[i], "--next-max") && i + 1 < argc && atol(argv[i + 1]) > 0) next_max = atol(argv[++i]);
        else return fprintf(stderr, "usage: q2libd [--root DIR] [--once] [--after COMMAND] [--lrclib URL] [--next-max N]\n"), 2;
    }
    av_log_set_level(AV_LOG_QUIET);
    signal(SIGHUP, on_hup);
    signal(SIGTERM, on_term);
    signal(SIGINT, on_term);
    signal(SIGPIPE, SIG_IGN);
    sc.last = scanned_read();
    if (!once) lib_start(); /* Q2LIB/1 */
    char card[600] = "", seen_card[600] = "-", cat[1024], seen_cat[1024] = "-", ids[CAT_APPS][64], pls[2048], seen_pls[2048] = "-";
    struct stat st;
    if (!once && stat(path("/mnt/data/vamp/library.db"), &st) && !scan_card(0)) run_after(); /* none yet: an empty one */
    while (!stopping) {
        card_stamp(card, sizeof card);
        apps(ids, cat, sizeof cat);
        playlist_stamp(pls, sizeof pls);
        int mounted = once || *card;
        int wrote = 0, card_wrote = 0, card_scan = 0;
        pthread_mutex_lock(&scan_mu);
        sc.card_in = mounted;
        int want = sc.want = sc.want && mounted; /* asked as the card went: no scan */
        pthread_mutex_unlock(&scan_mu);
        if (mounted && (again || want || strcmp(card, seen_card) || strcmp(pls, seen_pls))) {
            scan_state(card_scan = 1);
            wrote |= card_wrote = !scan_card(1);
            snprintf(seen_card, sizeof seen_card, "%s", card), snprintf(seen_pls, sizeof seen_pls, "%s", pls);
        }
        if (mounted && (again || card_wrote || strcmp(cat, seen_cat))) { /* a card scan: its duplicates matched again */
            wrote |= !scan_catalogue();
            snprintf(seen_cat, sizeof seen_cat, "%s", cat);
        }
        if (card_wrote) scanned_write((long long)time(0)); /* Update Library's "Last updated" */
        if (card_scan) scan_state(0);
        if (wrote) run_after();
        again = 0;
        if (once) break;
        for (int s = 0; s < LOOK_S && !again && !stopping; ++s) { /* a signal ends a sleep early */
            sleep(1);
            if (mounted) look_avail();
        }
    }
    return 0;
}
