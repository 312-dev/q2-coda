/* Years on Vamp OS (docs/internals.md#era): q2ui's own of today's Library > Years (patch/library_lists.c era_menu,
 * era_open_decade), where Vamp OS has no demo to open era_page. The decades are Q2LIB/1's `decades`, a decade's albums
 * its `albums decade=D` (docs/platform/library.md, q2libd's Years), in the order q2libd sends them.
 *
 * The list: a row a decade, oldest first, titled as era_name titles it ("60s" to "90s", then "2000s" on), its album
 * count under it ("1 album", "12 albums"), with the chevron; none dated is one greyed row, No Dated Albums Yet, with
 * "Albums need a year tag" under it (demo's empty state is a glyph and words over the page: ponytail, as Playlists').
 * A decade: Play All, its album count under it, and Shuffle, "Every song, shuffled", then its albums, each with
 * "Artist • 1989" under it (the year alone with no artist) and the chevron. Centre on an album opens its songs, the
 * Library's own page of the album its first song is in (today's opens its tracks in Cover Flow); Play All plays the
 * decade's albums' songs in the page's order from the first, each album's in its own order, and Shuffle shuffles them
 * in the library's order, each opening Now Playing. A failed answer toasts "Years unavailable", as today's.
 *
 * A decade's albums are asked YEARS_CHUNK at a time, the next as soon as a whole one has come, as Folder view's
 * (page_folder.c). One decade's page is open at a time, as one is today (era.albums).
 *
 * ponytail: an album here is q2libd's group (name and album artist, and its folder with no album artist) and its songs
 * q2ui's own album of its first song, which groups by name and album artist alone: two untagged albums of one name in
 * two folders are one album's songs here, twice listed. A Q2LIB/1 `songs album=... decade=D` or a folder field on the
 * album line would tell them apart. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "q2ui.h"

#define DECADES 32 /* q2libd sends 32 at most (ERA_DECADES) */
#define YEARS_CHUNK 200
#define DECADE_ALBUMS 20000

static struct {
    int n, year[DECADES], albums[DECADES], asking;
    char name[DECADES][8], count[DECADES][24];
} yr;

typedef struct {
    char *name, *sub;
    int first;
} album_t;
static struct {
    int asking, decade, n, cap, got;
    album_t *v;
    char name[8], count[24];
} dc;

/* "60s" to "90s", then "2000s" on (era_name) */
static void decade_name(char *out, size_t room, int year) {
    if (year < 2000) snprintf(out, room, "%02ds", year % 100);
    else snprintf(out, room, "%ds", year);
}

/* ---- a decade's albums ---- */
static int d_count(void *ctx) {
    (void)ctx;
    return dc.n + 2;
}
static void d_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    if (i == 0) out->title = "Play All", out->sub = dc.count;
    else if (i == 1) out->title = "Shuffle", out->sub = "Every song, shuffled";
    else out->title = dc.v[i - 2].name, out->sub = dc.v[i - 2].sub, out->flags = ROW_CHEVRON;
}
static int by_number(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }
/* the decade's songs as numbers for lib_title, album by album; their count */
static int decade_songs(int **out) {
    int n = 0, room = 0, *songs = 0, *seen = calloc((size_t)(lib_groups(LIB_ALBUM) + 1), sizeof *seen);
    for (int a = 0; seen && a < dc.n; ++a) {
        int song = lib_song_of(dc.v[a].first), g = song >= 0 ? lib_group_of(LIB_ALBUM, song) : -1, k;
        if (g < 0 || seen[g]++) continue; /* an album q2ui groups with one listed already: its songs are in */
        const int *of = lib_group_songs(LIB_ALBUM, g, &k);
        if (n + k > room) {
            room = (n + k) * 2;
            int *more = realloc(songs, (size_t)room * sizeof *songs);
            if (!more) break;
            songs = more;
        }
        memcpy(songs + n, of, (size_t)k * sizeof *songs);
        n += k;
    }
    free(seen);
    *out = songs;
    return n;
}
static void d_chosen(void *ctx, int i) {
    (void)ctx;
    if (i >= 2) {
        int song = lib_song_of(dc.v[i - 2].first), g = song >= 0 ? lib_group_of(LIB_ALBUM, song) : -1;
        if (g >= 0) group_songs_push(LIB_ALBUM, g);
        else notice_toast("Album not found");
        return;
    }
    int *songs, n = decade_songs(&songs);
    if (!n) {
        free(songs);
        notice_toast("Storage unavailable");
        return;
    }
    if (i == 1) qsort(songs, (size_t)n, sizeof *songs, by_number); /* the library's order, shuffled by the player */
    for (int k = 0; k < n; ++k) songs[k] = lib_ids()[songs[k]];
    if (!player_play(songs, n, 0, i == 1)) ui_push(&page_now, 0);
    free(songs);
}
static void decade_counted(void) {
    snprintf(dc.count, sizeof dc.count, dc.n == 1 ? "%d album" : "%d albums", dc.n);
}
static void ask_albums(void);
static int d_said(void *ctx, const char *l) {
    (void)ctx;
    char name[512], artist[512], v[16];
    if (l && !strncmp(l, "album ", 6)) {
        if (dc.n == dc.cap) {
            int cap = dc.cap ? dc.cap * 2 : 64;
            album_t *more = realloc(dc.v, (size_t)cap * sizeof *more);
            if (!more) return 0;
            dc.v = more, dc.cap = cap;
        }
        if (dc.n < DECADE_ALBUMS && api_field(l, "name", name, sizeof name) && api_field(l, "first", v, sizeof v)) {
            album_t *a = &dc.v[dc.n];
            char sub[600], year[16];
            if (!api_field(l, "artist", artist, sizeof artist)) *artist = 0;
            if (!api_field(l, "year", year, sizeof year)) *year = 0;
            if (*artist) snprintf(sub, sizeof sub, "%s \xe2\x80\xa2 %s", artist, year);
            else snprintf(sub, sizeof sub, "%s", year);
            a->name = strdup(name), a->sub = strdup(sub), a->first = atoi(v);
            if (a->name && a->sub) ++dc.n, ++dc.got;
            else free(a->name), free(a->sub);
        }
        return 0;
    }
    int first = dc.asking == 1; /* the page opens with its first answer */
    dc.asking = 0;
    if (!l || strcmp(l, "ok")) {
        if (first) notice_toast("Years unavailable"); /* as today's: no page rather than an empty decade */
        return 1;
    }
    decade_counted();
    if (first) {
        ui_source src = { .count = d_count, .row = d_row, .chosen = d_chosen, .row_h = 52 };
        ui_push(&list_page, &src);
    } else
        list_rows_changed();
    if (dc.got == YEARS_CHUNK && dc.n < DECADE_ALBUMS) ask_albums();
    return 1;
}
static void ask_albums(void) {
    char cmd[64];
    snprintf(cmd, sizeof cmd, "albums decade=%d from=%d count=%d", dc.decade, dc.n, YEARS_CHUNK);
    int first = dc.n == 0;
    dc.got = 0;
    if (lib_ask(cmd, d_said, 0)) {
        if (first) notice_toast("Years unavailable");
        return;
    }
    dc.asking = first ? 1 : 2;
}
static void decade_push(int k) {
    if (dc.asking) return;
    for (int i = 0; i < dc.n; ++i) free(dc.v[i].name), free(dc.v[i].sub);
    dc.n = 0, dc.decade = yr.year[k];
    ask_albums();
}

/* ---- the decades ---- */
static int y_count(void *ctx) {
    (void)ctx;
    return yr.n ? yr.n : 1;
}
static void y_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    if (!yr.n) out->title = "No Dated Albums Yet", out->sub = "Albums need a year tag", out->flags = ROW_GREY;
    else out->title = yr.name[i], out->sub = yr.count[i], out->flags = ROW_CHEVRON;
}
static void y_chosen(void *ctx, int i) {
    (void)ctx;
    if (yr.n) decade_push(i);
}
static struct {
    int n, year[DECADES], albums[DECADES];
} got;
static int y_said(void *ctx, const char *l) {
    (void)ctx;
    char v[16];
    if (l && !strncmp(l, "decade ", 7)) {
        if (got.n < DECADES && api_field(l, "year", v, sizeof v)) {
            got.year[got.n] = atoi(v);
            got.albums[got.n++] = api_field(l, "albums", v, sizeof v) ? atoi(v) : 0;
        }
        return 0;
    }
    yr.asking = 0;
    if (!l || strcmp(l, "ok")) {
        notice_toast("Years unavailable");
        return 1;
    }
    yr.n = got.n;
    for (int i = 0; i < yr.n; ++i) {
        yr.year[i] = got.year[i], yr.albums[i] = got.albums[i];
        decade_name(yr.name[i], sizeof yr.name[i], yr.year[i]);
        snprintf(yr.count[i], sizeof yr.count[i], yr.albums[i] == 1 ? "%d album" : "%d albums", yr.albums[i]);
    }
    ui_source src = { .count = y_count, .row = y_row, .chosen = y_chosen, .row_h = 52 };
    ui_push(&list_page, &src);
    return 1;
}
void years_push(void) {
    if (yr.asking) return;
    got.n = 0;
    if (lib_ask("decades", y_said, 0)) {
        notice_toast("Years unavailable");
        return;
    }
    yr.asking = 1;
}
