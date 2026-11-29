/* Folder view on Vamp OS (docs/internals.md#folder-entry): q2ui's own of today's Folders page (stock's folder_page
 * with the payload's rows, patch/song_rows.c folder_row), where Vamp OS has no demo to open it. A folder's rows are
 * Q2LIB/1's `folder PATH` (docs/platform/library.md, q2libd's Folder view), in stock's order as q2libd sends them: its
 * folders, then its M3U playlists, then its songs. A folder's row and an M3U's lead with the folder glyph and end
 * with the chevron, the name after the glyph; a song's row is its tag title with its track number in the leading
 * column (none when it has none) and its length at the right column unless Song Length is Off, as folder_row draws
 * them. Centre on a folder opens it; on an M3U opens its songs in the file's order, Q2LIB/1's `m3u PATH`, drawn as a
 * folder's (stock's folder_enter on a playlist row lists its songs as a level); on a song plays the level's songs from
 * it (stock's folder play) and opens Now Playing; Centre held on a song is the Library's song menu. Return steps back up, and from the folder first opened
 * leaves the page, as today's root exit. With today's Folder Root set, Home's Folders opens in it over the card's
 * root (folders_home_push), so Return climbs to the card before it leaves, as today's (docs/internals.md#folder-root). A level with nothing listed is one greyed row, No Folders (No SD Card when
 * the card itself is not there): demo's empty state is a glyph and words over the page (ponytail, as Playlists').
 *
 * The rows are asked FOLDER_CHUNK at a time (`from=`, `count=`), each next chunk as soon as a whole one has come, so a
 * long folder fills in behind the first screenful; the page opens with its first chunk. Each page keeps its rows
 * until it closes (folder_owned_page's close), and an answer still coming when it closes is read to its end first.
 *
 * An M3U that cannot be read (err none, err argument) toasts "Can't open the playlist", as the Library's playlists do;
 * with no `m3u` in Q2LIB/1's caps the row says Vamp OS has not got it yet. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "q2ui.h"

#define FOLDER_CHUNK 200
#define FOLDER_ROWS 20000 /* past this many rows a folder's are cut: stock's own list holds them all */
#define CARD_ROOT "/mnt/mmc"

enum { F_FOLDER, F_M3U, F_SONG };
typedef struct {
    int kind, id, track, sec; /* a song's: its id, track number and length in seconds */
    unsigned name, path;      /* offsets into text: the row's name or title, a folder's path */
} frow;
struct folder_st {
    int asking, closed; /* an answer coming; the page gone, so its end frees this */
    int pushed;         /* the page is open */
    int media;          /* FOLDER_CARD, _PODCASTS, _AUDIOBOOKS, _M3U: the word asked, and what `err none` says */
    int quiet;          /* Folder Root's, opened over the card's root: a first answer that fails opens nothing, says nothing */
    char path[1024];
    char then[1024];    /* the card's root's: Folder Root's folder, opened over it once it has opened */
    frow *row;
    int n, cap, got; /* rows, room, and rows the chunk being read has brought */
    int *ids, songs; /* the songs' ids in the rows' order, for the player */
    char *text;
    size_t used, room;
    char lead[12], len[16];
};

static unsigned keep(struct folder_st *f, const char *s) {
    size_t n = strlen(s) + 1;
    if (f->used + n > f->room) {
        size_t room = (f->room + n) * 2;
        char *t = realloc(f->text, room);
        if (!t) return 0; /* offset 0 is the first string kept, "": a row with no room says nothing */
        f->text = t, f->room = room;
    }
    memcpy(f->text + f->used, s, n);
    f->used += n;
    return (unsigned)(f->used - n);
}
static void folder_free(struct folder_st *f) {
    free(f->row), free(f->ids), free(f->text), free(f);
}

/* ---- a list page that frees its context when it closes ---- */
#define OWNED 32
static struct folder_st *owned[OWNED];
static int owned_n;
static struct folder_st *opening;
static void *own_open(void *arg) {
    if (owned_n < OWNED) owned[owned_n++] = opening; /* deeper than OWNED: kept for the program's life */
    return list_page.open(arg);
}
static void own_close(void *st) {
    list_page.close(st);
    if (owned_n > 0) { /* pages close newest first, so the newest owned is this one's */
        struct folder_st *f = owned[--owned_n];
        if (f->asking) f->closed = 1;
        else folder_free(f);
    }
}
static ui_page folder_owned_page;

/* ---- the rows ---- */
static int f_count(void *ctx) {
    struct folder_st *f = ctx;
    return f->n ? f->n : 1;
}
static void f_row(void *ctx, int i, ui_row *out) {
    struct folder_st *f = ctx;
    if (!f->n) {
        out->title = strcmp(f->path, CARD_ROOT) || f->got >= 0 ? "No Folders" : "No SD Card", out->flags = ROW_GREY;
        return;
    }
    const frow *r = &f->row[i];
    out->title = f->text + r->name;
    if (r->kind != F_SONG) {
        out->icon = icon("folder"), out->flags = ROW_CHEVRON;
        return;
    }
    if (r->track > 0) snprintf(f->lead, sizeof f->lead, "%d", r->track % 1000);
    else *f->lead = 0;
    out->lead = f->lead; /* the title in the number's column's place, a number or none */
    if (config_song_length() != SONG_LENGTH_OFF && r->sec > 0) {
        if (r->sec >= 3600) snprintf(f->len, sizeof f->len, "%d:%02d:%02d", r->sec / 3600, r->sec / 60 % 60, r->sec % 60);
        else snprintf(f->len, sizeof f->len, "%d:%02d", r->sec / 60, r->sec % 60);
        out->length = f->len;
    }
}
static int f_song(void *ctx, int i) {
    struct folder_st *f = ctx;
    return i < f->n && f->row[i].kind == F_SONG ? f->row[i].id : 0;
}
static void f_chosen(void *ctx, int i) {
    struct folder_st *f = ctx;
    if (i >= f->n) return;
    const frow *r = &f->row[i];
    if (r->kind == F_FOLDER) folder_push(f->text + r->path, FOLDER_CARD);
    else if (r->kind == F_M3U && lib_has("m3u")) folder_push(f->text + r->path, FOLDER_M3U);
    else if (r->kind == F_M3U) notice_toast("Not on VampOS yet");
    else {
        int at = 0;
        for (int k = 0; k < i; ++k) at += f->row[k].kind == F_SONG;
        const char *base = strrchr(f->path, '/'); /* Up Next's From: the folder's own name */
        if (!player_play(f->ids, f->songs, at, 0, "folder", base && base[1] ? base + 1 : f->path))
            ui_push(&page_now, 0); /* the folder's songs, from this one */
    }
}
static void f_held(void *ctx, int i) {
    int id = f_song(ctx, i), song = id ? lib_song_of(id) : -1;
    if (song >= 0) song_menu(song);
}

/* ---- the answer ---- */
static void ask_chunk(struct folder_st *f);
static void folder_push_over(const char *path);
static void open_page(struct folder_st *f) {
    f->pushed = 1;
    ui_source src = { .count = f_count, .row = f_row, .chosen = f_chosen, .held = f_held, .song = f_song, .ctx = f };
    opening = f;
    folder_owned_page = list_page, folder_owned_page.open = own_open, folder_owned_page.close = own_close;
    ui_push(&folder_owned_page, &src);
}
static int add_row(struct folder_st *f, int kind, const char *l) {
    char name[768], path[1024], v[16];
    if (f->n == f->cap) {
        int cap = f->cap ? f->cap * 2 : 64;
        frow *row = realloc(f->row, (size_t)cap * sizeof *row);
        int *ids = realloc(f->ids, (size_t)cap * sizeof *ids);
        if (row) f->row = row;
        if (ids) f->ids = ids;
        if (!row || !ids) return 0;
        f->cap = cap;
    }
    frow *r = &f->row[f->n];
    *r = (frow){ .kind = kind };
    if (kind == F_SONG) {
        if (!api_field(l, "id", v, sizeof v) || atoi(v) <= 0) return 0;
        r->id = atoi(v);
        if (!api_field(l, "title", name, sizeof name)) *name = 0;
        if (!*name && lib_song_of(r->id) >= 0) snprintf(name, sizeof name, "%s", lib_title(lib_song_of(r->id)));
        r->track = api_field(l, "track", v, sizeof v) ? atoi(v) : 0;
        r->sec = api_field(l, "time", v, sizeof v) ? atoi(v) : 0;
        f->ids[f->songs++] = r->id;
    } else {
        if (!api_field(l, "name", name, sizeof name) || !api_field(l, "path", path, sizeof path)) return 0;
        r->path = keep(f, path);
    }
    r->name = keep(f, name);
    ++f->n;
    return 1;
}
/* the folder's lines: a row each, then ok, err none or err argument; null when the connection failed */
static int f_said(void *ctx, const char *l) {
    struct folder_st *f = ctx;
    int kind = !l ? -1 : !strncmp(l, "folder ", 7) ? F_FOLDER : !strncmp(l, "m3u ", 4) ? F_M3U : !strncmp(l, "song ", 5) ? F_SONG : -1;
    if (kind >= 0) {
        if (f->n < FOLDER_ROWS && add_row(f, kind, l)) ++f->got;
        return 0;
    }
    f->asking = 0;
    if (f->closed) {
        folder_free(f);
        return 1;
    }
    int ok = l && !strcmp(l, "ok"), none = l && !strcmp(l, "err none");
    if (!f->pushed) {
        if (f->media == FOLDER_M3U && !ok) {
            notice_toast("Can't open the playlist");
        } else if (none && f->media) {
            notice_toast(f->media == FOLDER_PODCASTS ? "No Podcasts folder on the card" : "No Audiobooks folder on the card");
        } else if (f->quiet && !ok) {
            /* Folder Root gone since media named it: the card's root, under it, stays */
        } else if (ok || none) {
            if (none) f->got = -1; /* no such folder: the card's root missing says No SD Card */
            open_page(f);
        } else
            notice_toast("Can't open the folder");
        if (!f->pushed) {
            folder_free(f);
            return 1;
        }
        if (*f->then) folder_push_over(f->then);
    } else
        list_rows_changed();
    if (ok && f->got == FOLDER_CHUNK && f->n < FOLDER_ROWS) ask_chunk(f); /* a whole chunk: there may be more */
    return 1;
}
/* path percent-encoded, its slashes kept as the docs' transcripts write them */
static void pct_path(const char *path, char *out, size_t room) {
    size_t n = 0;
    for (const char *p = path; *p && n + 4 < room; ++p) {
        char one[2] = { *p, 0 };
        if (*p == '/') out[n++] = '/';
        else api_pct(one, out + n, room - n), n += strlen(out + n);
    }
    if (room) out[n] = 0;
}
static void ask_chunk(struct folder_st *f) {
    char path[3200], cmd[3300];
    pct_path(f->path, path, sizeof path);
    snprintf(cmd, sizeof cmd, "%s %s from=%d count=%d", f->media == FOLDER_M3U ? "m3u" : "folder", path, f->n, FOLDER_CHUNK);
    f->got = 0;
    if (lib_ask(cmd, f_said, f)) {
        if (!f->pushed) {
            if (!f->quiet) notice_toast("Can't open the folder");
            folder_free(f);
        }
        return;
    }
    f->asking = 1;
}

static struct folder_st *folder_new(const char *path, int media) {
    struct folder_st *f = calloc(1, sizeof *f);
    if (!f) return 0;
    snprintf(f->path, sizeof f->path, "%s", path);
    f->media = media;
    keep(f, ""); /* offset 0: the empty string */
    return f;
}
void folder_push(const char *path, int media) {
    struct folder_st *f = folder_new(path, media);
    if (f) ask_chunk(f);
}
/* Folder Root's folder over the card's root, quiet when it fails (the card's root stays) */
static void folder_push_over(const char *path) {
    struct folder_st *f = folder_new(path, FOLDER_CARD);
    if (!f) return;
    f->quiet = 1;
    ask_chunk(f);
}

/* Home's Folders on Vamp OS (docs/internals.md#folder-root): Q2LIB/1's media names today's Folder Root, when it is
 * set and there, as `media kind=root path=P`; Folders then opens the card's root and P over it, so Return climbs
 * from P to the card and leaves from there, as today's. No such line, a failed media or no media in caps: the card's
 * root alone, as before. */
static int root_said(void *ctx, const char *l) {
    static char root[1024];
    char kind[16];
    (void)ctx;
    if (l && !strncmp(l, "media ", 6)) {
        if (!*root && api_field(l, "kind", kind, sizeof kind) && !strcmp(kind, "root") && !api_field(l, "path", root, sizeof root))
            *root = 0;
        return 0;
    }
    struct folder_st *f = folder_new(CARD_ROOT, FOLDER_CARD);
    if (f && l && !strcmp(l, "ok") && *root) snprintf(f->then, sizeof f->then, "%s", root);
    *root = 0;
    if (f) ask_chunk(f);
    return 1;
}
void folders_home_push(void) {
    if (!lib_has("media") || lib_ask("media", root_said, 0)) folder_push(CARD_ROOT, FOLDER_CARD);
}
