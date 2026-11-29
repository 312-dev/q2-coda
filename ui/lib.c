/* The library's songs, from stock's database (/mnt/data/database.db, table songtable: name is the
 * title, songer the artist) and, when the card has one, the server library's catalogue (attached
 * as cat: servertable has songtable's columns and holds the server rows the Library shows,
 * docs/server-library.md), read into one block: a row is two offsets into it and its id,
 * which is what the player is told to play. The order is
 * the title's, case folded, then the row's id. The tables are read whole, at the start and again
 * whenever Q2LIB/1 says they changed (lib_reload below); docs/ui-rewrite.md (#the-library) has what
 * a library of its own would keep instead. */
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <sqlite3.h>

#include "q2ui.h"

struct group {
    int n;      /* groups */
    int *first; /* each group's first place in order, and one past the last group's */
    int *order; /* the songs, group by group */
};
struct library {
    char *text;
    unsigned used, room;
    unsigned (*row)[5]; /* title, artist, album, file, genre */
    int *id, *track, *added; /* added: time_create, when the scan found it */
    int *sec; /* a CUE track's or a server row's length in seconds; -1 - its start: the file's, from the durations cache */
    struct group groups[LIB_KINDS];
    int n, rows;
    int *by_id;  /* the songs' numbers in their ids' order */
    int *recent; /* Recently Added's order */
};
static struct library lib; /* the library the pages read; a reload swaps another in (lib_reload) */
/* what lib_open was given, so a reload reads the same: the database (opened again for a playlist too), the catalogue
 * ("" none) and --limit */
static char lib_path[256], lib_cat[256];
static int lib_limit;

static unsigned keep(struct library *L, const unsigned char *s) {
    unsigned len = s ? (unsigned)strlen((const char *)s) + 1 : 1, at = L->used;
    if (L->used + len > L->room) {
        L->room = (L->room + len) * 2;
        L->text = realloc(L->text, L->room);
    }
    memcpy(L->text + at, s ? (const char *)s : "", len);
    L->used += len;
    return at;
}
int lib_songs(void) { return lib.n; }
const int *lib_ids(void) { return lib.id; }
const char *lib_album(int i) { return lib.text + lib.row[i][2]; }
int lib_track(int i) { return lib.track[i]; }

/* Artists, Albums and Genres: the songs put in the group's order (its name, case folded, the songs
 * with none last as demo's Unknown row is; inside an album by track, inside an artist or a genre by
 * title, which is the order they were read in), and the places a new name starts. Made the first
 * time a list of them opens, a sort of the songs' numbers; a reload's library has them made on its
 * thread. The sort's library and kind are the sorting thread's own (qsort has no context). */
static _Thread_local const struct library *sorting;
static _Thread_local int sorting_kind;
static const char *key_in(const struct library *L, int kind, int song) {
    return L->text + L->row[song][kind == LIB_ALBUM ? 2 : kind == LIB_GENRE ? 4 : 1];
}
/* two names in the groups' order: case folded, none after every name */
static int key_order(const char *a, const char *b) { return !*a || !*b ? !*a - !*b : strcasecmp(a, b); }
static int group_order(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    int c = key_order(key_in(sorting, sorting_kind, x), key_in(sorting, sorting_kind, y));
    if (c) return c;
    if (sorting_kind == LIB_ALBUM && sorting->track[x] != sorting->track[y]) return sorting->track[x] - sorting->track[y];
    return x - y;
}
static struct group *group_in(struct library *L, int kind) {
    struct group *g = &L->groups[kind];
    if (g->order || !L->n) return g;
    g->order = malloc((size_t)L->n * sizeof *g->order);
    g->first = malloc((size_t)(L->n + 1) * sizeof *g->first);
    for (int i = 0; i < L->n; ++i) g->order[i] = i;
    sorting = L, sorting_kind = kind;
    qsort(g->order, (size_t)L->n, sizeof *g->order, group_order);
    for (int i = 0; i < L->n; ++i)
        if (!i || strcasecmp(key_in(L, kind, g->order[i]), key_in(L, kind, g->order[i - 1]))) g->first[g->n++] = i;
    g->first[g->n] = L->n;
    return g;
}
static struct group *group(int kind) { return group_in(&lib, kind); }
int lib_groups(int kind) { return group(kind)->n; }
const char *lib_group_name(int kind, int g) {
    const char *name = key_in(&lib, kind, group(kind)->order[group(kind)->first[g]]);
    return *name ? name : kind == LIB_ALBUM ? "Unknown Album" : kind == LIB_GENRE ? "Unknown Genre" : "Unknown Artist";
}
const char *lib_group_artist(int g) { return lib_artist(group(LIB_ALBUM)->order[group(LIB_ALBUM)->first[g]]); }
const int *lib_group_songs(int kind, int g, int *n) {
    struct group *k = group(kind);
    *n = k->first[g + 1] - k->first[g];
    return k->order + k->first[g];
}
/* The group song is in: its name's place among the groups, by a search of their first songs' names */
int lib_group_of(int kind, int song) {
    struct group *k = group(kind);
    int lo = 0, hi = k->n - 1;
    const char *key = key_in(&lib, kind, song);
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (key_order(key_in(&lib, kind, k->order[k->first[mid]]), key) <= 0) lo = mid;
        else hi = mid - 1;
    }
    return k->n ? lo : -1;
}
/* a group's key that outlives a reload: its first song's id (Q2LIB/1's `first` of an album), 0 for none */
int lib_group_first(int kind, int g) {
    struct group *k = group(kind);
    return g >= 0 && g < k->n ? lib.id[k->order[k->first[g]]] : 0;
}
/* ... and the group that key names now: the group its song is in, -1 when the library has not got the song */
int lib_group_by_first(int kind, int id) {
    int song = id ? lib_song_of(id) : -1;
    return song >= 0 ? lib_group_of(kind, song) : -1;
}
const char *lib_title(int i) { return lib.text + lib.row[i][0]; }
const char *lib_artist(int i) { return lib.text + lib.row[i][1]; }

/* The songs of path (and catalogue's server rows, when it can be attached) into L, in the title's order; 0 read */
static int load(struct library *L, const char *path, const char *catalogue, int limit) {
    sqlite3 *db;
    sqlite3_stmt *q;
    if (sqlite3_open_v2(path, &db, SQLITE_OPEN_READONLY, 0) != SQLITE_OK) return sqlite3_close(db), -1;
    int server = 0;
    if (catalogue && *catalogue && sqlite3_prepare_v2(db, "attach ? as cat", -1, &q, 0) == SQLITE_OK) {
        sqlite3_bind_text(q, 1, catalogue, -1, SQLITE_STATIC);
        server = sqlite3_step(q) == SQLITE_DONE;
        sqlite3_finalize(q);
    }
    const char *sql =
        "select name, songer, id, album, track, fileurl, sec, style, time_create from (select name, songer, id, album, "
        "track, fileurl, case when time_end > time then time_end - time else -1 - max(time, 0) end as sec, style, "
        "time_create from main.songtable%s) "
        "order by name collate nocase, id limit ?";
    /* a server row's length is the catalogue's (servermeta, patch/catalogue.c ix_build), which a catalogue
     * without it leaves unknown */
    static const char *const servers[] = {
        " union all select s.name, s.songer, s.id, s.album, s.track, s.fileurl, coalesce((select m.seconds from "
        "cat.servermeta m where m.id = s.id), 0), s.style, s.time_create from cat.servertable s",
        " union all select name, songer, id, album, track, fileurl, 0, style, time_create from cat.servertable",
    };
    char text[640];
    int ok = 0;
    for (int k = server ? 0 : 2; k < 3 && !ok; ++k) {
        snprintf(text, sizeof text, sql, k < 2 ? servers[k] : "");
        ok = sqlite3_prepare_v2(db, text, -1, &q, 0) == SQLITE_OK;
    }
    if (!ok) {
        sqlite3_close(db);
        return -1;
    }
    sqlite3_bind_int(q, 1, limit > 0 ? limit : -1);
    int rc;
    while ((rc = sqlite3_step(q)) == SQLITE_ROW) {
        if (L->n == L->rows) {
            L->rows = L->rows ? L->rows * 2 : 1024;
            L->row = realloc(L->row, (size_t)L->rows * sizeof *L->row);
            L->id = realloc(L->id, (size_t)L->rows * sizeof *L->id);
            L->track = realloc(L->track, (size_t)L->rows * sizeof *L->track);
            L->sec = realloc(L->sec, (size_t)L->rows * sizeof *L->sec);
            L->added = realloc(L->added, (size_t)L->rows * sizeof *L->added);
        }
        L->id[L->n] = sqlite3_column_int(q, 2);
        L->row[L->n][2] = keep(L, sqlite3_column_text(q, 3));
        L->track[L->n] = sqlite3_column_int(q, 4);
        L->row[L->n][0] = keep(L, sqlite3_column_text(q, 0));
        L->row[L->n][1] = keep(L, sqlite3_column_text(q, 1));
        L->row[L->n][3] = keep(L, sqlite3_column_text(q, 5));
        L->sec[L->n] = sqlite3_column_int(q, 6);
        L->row[L->n][4] = keep(L, sqlite3_column_text(q, 7));
        L->added[L->n] = sqlite3_column_int(q, 8);
        ++L->n;
    }
    if (rc != SQLITE_DONE) fprintf(stderr, "q2ui: songs: %s\n", sqlite3_errmsg(db));
    sqlite3_finalize(q);
    sqlite3_close(db);
    return 0;
}

/* catalogue: a server library's catalogue.db, or 0; one that cannot be attached is left out */
int lib_open(const char *path, const char *catalogue, int limit) {
    snprintf(lib_path, sizeof lib_path, "%s", path);
    snprintf(lib_cat, sizeof lib_cat, "%s", catalogue ? catalogue : "");
    lib_limit = limit;
    return load(&lib, lib_path, lib_cat, lib_limit);
}

/* ---- Recently Added: every song, the newest the scan found first, songs found in the same second in the list's order
 * (demo's getAllMusic(3) by time_create, descending, its index keeping equal times in rowid order) ---- */
static _Thread_local const struct library *ordering;
static int newest_first(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    const struct library *L = ordering;
    if (L->added[x] != L->added[y]) return (L->added[x] < L->added[y]) - (L->added[x] > L->added[y]);
    return (L->id[x] > L->id[y]) - (L->id[x] < L->id[y]);
}
static const int *recent_in(struct library *L) {
    if (!L->recent && L->n) {
        L->recent = malloc((size_t)L->n * sizeof *L->recent);
        for (int i = 0; i < L->n; ++i) L->recent[i] = i;
        ordering = L;
        qsort(L->recent, (size_t)L->n, sizeof *L->recent, newest_first);
    }
    return L->recent;
}
const int *lib_recent(void) { return recent_in(&lib); }

static int by_id_cmp(const void *a, const void *b) {
    int x = ordering->id[*(const int *)a], y = ordering->id[*(const int *)b];
    return (x > y) - (x < y);
}
static void by_id_in(struct library *L) {
    if (L->by_id) return;
    L->by_id = malloc((size_t)(L->n ? L->n : 1) * sizeof *L->by_id);
    for (int i = 0; i < L->n; ++i) L->by_id[i] = i;
    ordering = L;
    qsort(L->by_id, (size_t)L->n, sizeof *L->by_id, by_id_cmp);
}

/* ---- reading it again (docs/ui-rewrite.md#reading-it-again): Q2LIB/1's `changed library` or
 * `changed catalogue` (ui/api.c) asks for it. A thread of its own reads the database into a new library and makes
 * every order the pages ask for there, then wakes the loop through a pipe; the loop swaps it in between two frames:
 * each page on the stack keeps its items' stable keys (ui_relib 0), the library is swapped and the generation
 * moves, and each page finds its items again (ui_relib 1), every list asking its rows again. A change during a read
 * is one more read after it. With an SQLite built without threads, or no thread or pipe to be had, the read is the
 * loop's, there and then. ---- */
static void lib_free(struct library *L) {
    free(L->text), free(L->row), free(L->id), free(L->track), free(L->added), free(L->sec), free(L->by_id), free(L->recent);
    for (int k = 0; k < LIB_KINDS; ++k) free(L->groups[k].first), free(L->groups[k].order);
    memset(L, 0, sizeof *L);
}
static struct {
    int loading, again, wake[2]; /* wake: the loader's pipe, -1 before the first threaded read */
    unsigned generation, reloads;
    unsigned load_ms, swap_us; /* the last read's time (its thread's), and the last swap's on the loop */
    pthread_mutex_t lock;
    struct library *ready; /* a read done, for the loop to swap in; 0 none or failed */
    int failed;
} rl = { .wake = { -1, -1 }, .lock = PTHREAD_MUTEX_INITIALIZER };
unsigned lib_generation(void) { return rl.generation; }
void lib_reload_stats(unsigned *reloads, unsigned *load_ms, unsigned *swap_us) {
    *reloads = rl.reloads, *load_ms = rl.load_ms, *swap_us = rl.swap_us;
}

/* a new library read whole, its orders made: 0 when it could not be read */
static struct library *read_all(void) {
    struct library *L = calloc(1, sizeof *L);
    if (!L) return 0;
    if (load(L, lib_path, lib_cat, lib_limit)) {
        lib_free(L), free(L);
        return 0;
    }
    for (int k = 0; k < LIB_KINDS; ++k) group_in(L, k);
    by_id_in(L);
    recent_in(L);
    return L;
}
static void swap_in(struct library *L) {
    uint64_t t = mono_us();
    ui_relib(0);
    struct library old = lib;
    lib = *L;
    free(L);
    ++rl.generation, ++rl.reloads;
    ui_relib(1);
    list_rows_changed();
    lib_free(&old);
    rl.swap_us = (unsigned)(mono_us() - t);
}
static void *loader(void *arg) {
    (void)arg;
    uint64_t t = mono_us();
    struct library *L = read_all();
    pthread_mutex_lock(&rl.lock);
    rl.ready = L, rl.failed = !L, rl.load_ms = (unsigned)((mono_us() - t) / 1000u);
    pthread_mutex_unlock(&rl.lock);
    char c = 1;
    if (write(rl.wake[1], &c, 1) < 0) {} /* the pipe full: the loop reads it anyway */
    return 0;
}
/* the loader's word, on the loop: its library swapped in, and a read asked meanwhile started */
static void arrived(void) {
    char c[16];
    while (read(rl.wake[0], c, sizeof c) > 0) {}
    pthread_mutex_lock(&rl.lock);
    struct library *L = rl.ready;
    int failed = rl.failed;
    rl.ready = 0, rl.failed = 0;
    pthread_mutex_unlock(&rl.lock);
    if (!L && !failed) return; /* a byte with no read done behind it */
    rl.loading = 0;
    if (L) swap_in(L);
    else fprintf(stderr, "q2ui: cannot read %s again\n", lib_path);
    if (rl.again) rl.again = 0, lib_reload();
}
void lib_reload(void) {
    if (!*lib_path) return;
    if (rl.loading) {
        rl.again = 1;
        return;
    }
    if (sqlite3_threadsafe() && rl.wake[0] < 0 && !pipe(rl.wake)) {
        fcntl(rl.wake[0], F_SETFL, O_NONBLOCK), fcntl(rl.wake[1], F_SETFL, O_NONBLOCK);
        fcntl(rl.wake[0], F_SETFD, FD_CLOEXEC), fcntl(rl.wake[1], F_SETFD, FD_CLOEXEC);
        ui_watch(rl.wake[0], arrived);
    }
    pthread_t th;
    if (rl.wake[0] >= 0 && !pthread_create(&th, 0, loader, 0)) {
        pthread_detach(th);
        rl.loading = 1;
        return;
    }
    uint64_t t = mono_us(); /* no thread: read here, the loop waiting */
    struct library *L = read_all();
    rl.load_ms = (unsigned)((mono_us() - t) / 1000u);
    if (L) swap_in(L);
    else fprintf(stderr, "q2ui: cannot read %s again\n", lib_path);
}
/* a script's wait for a read under way: its swap made once it is done, up to ms of real time */
void lib_reload_wait(unsigned ms) {
    for (uint64_t end = mono_us() + (uint64_t)ms * 1000u; rl.loading && mono_us() < end;) {
        struct pollfd p = { rl.wake[0], POLLIN, 0 };
        if (poll(&p, 1, 5) > 0) arrived();
    }
}

/* ---- song lengths (docs/oled-design.md#song-rows, Song Length): a CUE track's from its start and end, a server
 * row's from the catalogue, and a file's from demo's durations cache (patch/durations.c: "Q2DUR2" and its NUL,
 * then records ascending by the path's FNV-1a 64, each the key, the file's size, mtime and ns, and its seconds),
 * read again when the file changes (demo writes it after a scan or Long Songs' measuring). ---- */
const char *lib_durations_file = "/mnt/data/ringnav-durations-v1";
#define DUR_MAGIC "Q2DUR2"
struct dur_rec {
    unsigned long long key;
    unsigned size, mtime, ns;
    int sec;
};
static struct {
    struct dur_rec *rec;
    size_t n;
    time_t checked;
    struct timespec mtime;
    off_t size;
} dur;
static void dur_check(void) {
    time_t now = time(0);
    if (dur.checked == now) return; /* a list asks for many rows a frame: the file is looked at once a second */
    dur.checked = now;
    struct stat st;
    if (stat(lib_durations_file, &st)) st.st_size = -1, st.st_mtim = (struct timespec){ 0, 0 };
    if (st.st_size == dur.size && st.st_mtim.tv_sec == dur.mtime.tv_sec && st.st_mtim.tv_nsec == dur.mtime.tv_nsec) return;
    dur.size = st.st_size, dur.mtime = st.st_mtim;
    free(dur.rec);
    dur.rec = 0, dur.n = 0;
    FILE *f = st.st_size >= 8 ? fopen(lib_durations_file, "rb") : 0;
    if (!f) return;
    char magic[8];
    size_t n = ((size_t)st.st_size - 8) / sizeof *dur.rec;
    struct dur_rec *rec = malloc(n ? n * sizeof *rec : 1);
    int ok = rec && fread(magic, 1, 8, f) == 8 && !memcmp(magic, DUR_MAGIC, 8) && fread(rec, sizeof *rec, n, f) == n &&
             ((size_t)st.st_size - 8) % sizeof *rec == 0;
    for (size_t i = 1; ok && i < n; ++i) ok = rec[i - 1].key < rec[i].key; /* demo's own check: else no cache */
    fclose(f);
    if (ok) dur.rec = rec, dur.n = n;
    else free(rec);
}
static int dur_find(const char *path) {
    unsigned long long h = 0xcbf29ce484222325ull;
    for (const unsigned char *p = (const unsigned char *)path; *p; ++p) h = (h ^ *p) * 0x100000001b3ull;
    size_t lo = 0, hi = dur.n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (dur.rec[mid].key < h) lo = mid + 1;
        else hi = mid;
    }
    return lo < dur.n && dur.rec[lo].key == h ? dur.rec[lo].sec : -1;
}
int lib_seconds(int i) {
    int sec = lib.sec[i];
    if (sec >= 0) return sec;
    dur_check();
    int start = -1 - sec, whole = *(lib.text + lib.row[i][3]) ? dur_find(lib.text + lib.row[i][3]) : -1;
    return whole < 0 ? -1 : whole > start ? whole - start : 0;
}
const char *lib_length(int i, char *out, size_t room) {
    int sec = lib_seconds(i);
    if (sec <= 0) snprintf(out, room, "%s", ""); /* unknown or unreadable: no length, never 0:00 */
    else if (sec >= 3600) snprintf(out, room, "%d:%02d:%02d", sec / 3600, sec / 60 % 60, sec % 60);
    else snprintf(out, room, "%d:%02d", sec / 60, sec % 60);
    return out;
}

/* ---- playlists: stock's table playlist in the same database (patch/playlists.c). A list is a row
 * with an id of 100 or less, its name in filename; its songs are the rows over 100 whose cd_num is
 * the list's id, in id order, each naming its song by fileurl. On-The-Go is cd_num 100 with no row
 * of its own. Read when asked, as they change while q2ui runs (demo edits them). ---- */
static int song_of(int id) {
    by_id_in(&lib);
    int lo = 0, hi = lib.n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2, v = lib.id[lib.by_id[mid]];
        if (v == id) return lib.by_id[mid];
        if (v < id) lo = mid + 1;
        else hi = mid - 1;
    }
    return -1;
}
int lib_song_of(int id) { return song_of(id); }
int lib_playlists(int *ids, char (*names)[64], int room) {
    sqlite3 *db;
    sqlite3_stmt *q;
    int n = 0;
    if (sqlite3_open_v2(lib_path, &db, SQLITE_OPEN_READONLY, 0) != SQLITE_OK) return 0;
    /* On-The-Go first while it has songs, then the lists in the order they were made */
    if (sqlite3_prepare_v2(db, "select 100, 'On-The-Go' where exists (select 1 from playlist where id > 100 and cd_num = 100) "
                               "union all select id, filename from (select id, filename from playlist where id < 100 order by id)",
                           -1, &q, 0) == SQLITE_OK) {
        while (n < room && sqlite3_step(q) == SQLITE_ROW) {
            ids[n] = sqlite3_column_int(q, 0);
            snprintf(names[n], 64, "%s", sqlite3_column_text(q, 1) ? (const char *)sqlite3_column_text(q, 1) : "");
            ++n;
        }
        sqlite3_finalize(q);
    }
    sqlite3_close(db);
    return n;
}
int lib_playlist_songs(int list, int *songs, int room) {
    sqlite3 *db;
    sqlite3_stmt *q;
    int n = 0;
    if (sqlite3_open_v2(lib_path, &db, SQLITE_OPEN_READONLY, 0) != SQLITE_OK) return 0;
    if (sqlite3_prepare_v2(db, "select s.id from playlist p join songtable s on s.fileurl = p.fileurl "
                               "where p.id > 100 and p.cd_num = ? order by p.id", -1, &q, 0) == SQLITE_OK) {
        sqlite3_bind_int(q, 1, list);
        while (n < room && sqlite3_step(q) == SQLITE_ROW) {
            int song = song_of(sqlite3_column_int(q, 0));
            if (song >= 0) songs[n++] = song; /* a song past --limit is not listed */
        }
        sqlite3_finalize(q);
    }
    sqlite3_close(db);
    return n;
}
