/* Years on Vamp OS (docs/internals.md#era): q2ui's own of today's Library > Years (patch/library_lists.c era_menu,
 * era_open_decade), where Vamp OS has no demo to open era_page. The decades are Q2LIB/1's `decades`, a decade's albums
 * its `albums decade=D` (docs/platform/library.md, q2libd's Years), in the order q2libd sends them.
 *
 * The list: a row a decade, oldest first, titled as era_name titles it ("60s" to "90s", then "2000s" on), its album
 * count under it ("1 album", "12 albums"), with the chevron; none dated is one greyed row, No Dated Albums Yet, with
 * "Albums need a year tag" under it (demo's empty state is a glyph and words over the page: ponytail, as Playlists').
 * A decade: Play All, its album count under it, and Shuffle, "Every song, shuffled", then its albums, each with
 * "Artist • 1989" under it (the year alone with no artist) and the chevron. Centre on an album opens its songs, the
 * Library's own page of the album its first song is in (today's opens its tracks in Cover Flow). Play All plays the
 * decade's songs as today's era_decade_songs queues them, Q2LIB/1's `songs decade=D` in the order q2libd sends them
 * (the albums in the page's order, each by disc, track and path), from the first, and Shuffle plays the same songs
 * shuffled by the player, each opening Now Playing. A server song the answer says cannot play now (`away=1`, q2libd's
 * Songs that cannot play) is left out of what plays; a decade with nothing to play toasts "Storage unavailable", as
 * today's, and one whose every song is away "Not available offline", as Most Played's away row. A failed answer
 * toasts "Years unavailable", as today's.
 *
 * A decade's albums are asked YEARS_CHUNK at a time and its songs SONGS_CHUNK at a time (q2libd's most), the next as
 * soon as a whole one has come, as Folder view's (page_folder.c). One decade's page is open at a time, as one is
 * today (era.albums), and one Play All or Shuffle is asked at a time.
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
#define SONGS_CHUNK 500   /* Q2LIB/1's most a page (library.md's Pages) */
#define DECADE_SONGS 20000 /* Q2PLAY/1's play takes 20000 ids at most */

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
/* ---- Play All and Shuffle: the decade's songs, Q2LIB/1's songs decade=D ---- */
static struct {
    int asking, shuffle, n, cap, from, got, away; /* from: the next page's first line; got: the lines the page being
                                                   * read has brought; away: the songs left out */
    int *ids;
} ds;
static void ask_songs(void);
static int s_said(void *ctx, const char *l) {
    (void)ctx;
    char v[16];
    if (l && !strncmp(l, "song ", 5)) {
        ++ds.got;
        if (api_field(l, "away", v, sizeof v) && !strcmp(v, "1")) {
            ++ds.away; /* cannot play now: left out of the queue */
            return 0;
        }
        if (ds.n == ds.cap && ds.n < DECADE_SONGS) {
            int cap = ds.cap ? ds.cap * 2 : 256, *more = realloc(ds.ids, (size_t)cap * sizeof *more);
            if (more) ds.ids = more, ds.cap = cap;
        }
        if (ds.n < ds.cap && ds.n < DECADE_SONGS && api_field(l, "id", v, sizeof v) && atoi(v) > 0) ds.ids[ds.n++] = atoi(v);
        return 0;
    }
    ds.asking = 0;
    if (!l || strcmp(l, "ok")) {
        notice_toast("Years unavailable");
        return 1;
    }
    if (ds.got == SONGS_CHUNK && ds.n < DECADE_SONGS) { /* a whole page: there may be more */
        ds.from += ds.got;
        ask_songs();
        return 1;
    }
    char decade[8]; /* Up Next's From: the decade, as Years names it */
    decade_name(decade, sizeof decade, dc.decade);
    if (!ds.n) notice_toast(ds.away ? "Not available offline" : "Storage unavailable");
    else if (!player_play(ds.ids, ds.n, 0, ds.shuffle, "page", decade))
        ui_push(&page_now, 0);
    return 1;
}
static void ask_songs(void) {
    char cmd[64];
    snprintf(cmd, sizeof cmd, "songs decade=%d from=%d count=%d", dc.decade, ds.from, SONGS_CHUNK);
    ds.got = 0;
    if (lib_ask(cmd, s_said, 0)) {
        notice_toast("Years unavailable");
        return;
    }
    ds.asking = 1;
}
static void d_chosen(void *ctx, int i) {
    (void)ctx;
    if (i >= 2) {
        int song = lib_song_of(dc.v[i - 2].first), g = song >= 0 ? lib_group_of(LIB_ALBUM, song) : -1;
        if (g >= 0) group_songs_push(LIB_ALBUM, g);
        else notice_toast("Album not found");
        return;
    }
    if (ds.asking) return;
    ds.n = ds.from = ds.away = 0, ds.shuffle = i == 1;
    ask_songs();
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
