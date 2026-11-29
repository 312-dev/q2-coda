/* Ratings on Vamp OS (docs/internals.md#ratings): q2ui's own of today's Library > Ratings (patch/ratings.c
 * ratings_menu, rated_open, rated_albums), where Vamp OS has no demo to open ratings_page. The lists are Q2PLAY/1's
 * `rated` (docs/platform/playback.md, q2playd's The Ratings lists), in the order it sends them: most stars first, then
 * the Library's title order.
 *
 * The menu, as today's: Top Rated (`rated stars=4-5`), Loved (`rated liked=1`), Albums (`rated albums`), All Rated
 * (`rated stars=1-5`) and Disliked (`rated stars=1-1`). A list's row is a song titled as the library titles it (lib.c
 * lib_title), its stars as five glyphs leading the second line (ui_row.stars, as rate_row draws them; a liked song
 * with no stars, in Loved, has none) and "· Artist" after them (a space alone with no artist, as today's), the playing
 * song's row marked; Centre plays the list from that song and opens Now Playing, as today's rt_play. A server song
 * Q2LIB/1's `song` says cannot play now (`away=1`) is dimmed, still selectable, and its Centre toasts "Not available
 * offline", as Most Played's (page_mostplayed.c). A song q2ui's library does not hold is left out. Nothing listed is
 * one greyed row, No Rated Songs Yet or No Loved Songs Yet, as today's, with a caption of VampOS's own: today's
 * ("Swipe to the stars on Now Playing", "Tap the heart on Now Playing") name a rating page and a tap q2ui's Now
 * Playing has not got, so they say "Your rated songs show up here" and "Your loved songs show up here", as Most
 * Played's. A failed answer (`err rated ...`, or none) toasts "Ratings unavailable", as Most Played's does.
 *
 * Albums opens q2ui's Cover Flow on the rated albums alone (coverflow_push_albums), in `rated albums`' order (most
 * hearts first), each the Library's album its `first` song is in; an album q2ui's library does not hold is left out,
 * and none toasts "No rated albums yet", as today's. ponytail: today's rated Cover Flow has a Sort card (Rating,
 * Album, Artist, Year, Most Played); q2ui's Cover Flow has no card yet, so the shelf keeps rated albums' order.
 *
 * Each list opens with its answer, as Most Played's; its server rows' `song` lines are then asked one at a time. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "q2ui.h"

#define RT_MAX 20000 /* Q2PLAY/1's play takes 20000 ids at most */
#define RT_ALBUMS 20000

enum { R_TOP, R_LOVED, R_ALBUMS, R_ALL, R_DISLIKED, R_ROWS };
static const char *const r_names[] = { "Top Rated", "Loved", "Albums", "All Rated", "Disliked" };
static const char *const r_asks[] = { "rated stars=4-5", "rated liked=1", "rated albums", "rated stars=1-5", "rated stars=1-1" };

static struct {
    int asking, list, n, cap, away_at, away_asking, gen; /* gen: the list's, so a late `song` answer finds no other's row */
    int *id, *song;
    unsigned char *stars, *away;
    char sub[200];
} rt;
static struct {
    int n, cap, *id;
    unsigned char *stars;
    int *groups, ng; /* rated albums' */
} got;

static int grow(int **ids, unsigned char **stars, int *cap, int n) {
    if (n < *cap) return 1;
    int c = *cap ? *cap * 2 : 128;
    int *i = realloc(*ids, (size_t)c * sizeof *i);
    if (i) *ids = i;
    unsigned char *s = realloc(*stars, (size_t)c);
    if (s) *stars = s;
    if (!i || !s) return 0;
    *cap = c;
    return 1;
}

/* ---- a list ---- */
static int l_count(void *ctx) {
    (void)ctx;
    return rt.n ? rt.n : 1;
}
static void l_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    if (!rt.n) {
        int loved = rt.list == R_LOVED;
        out->title = loved ? "No Loved Songs Yet" : "No Rated Songs Yet";
        out->sub = loved ? "Your loved songs show up here" : "Your rated songs show up here", out->flags = ROW_GREY;
        return;
    }
    const char *artist = lib_artist(rt.song[i]);
    snprintf(rt.sub, sizeof rt.sub, *artist ? "\xc2\xb7 %s" : " ", artist); /* ratings.c rated_open's detail */
    out->title = lib_title(rt.song[i]), out->sub = rt.sub, out->stars = rt.stars[i], out->flags = rt.away[i] ? ROW_DIM : 0;
}
static int l_song(void *ctx, int i) {
    (void)ctx;
    return rt.n ? rt.id[i] : 0;
}
static void l_chosen(void *ctx, int i) {
    (void)ctx;
    if (!rt.n) return;
    if (rt.away[i]) {
        notice_toast("Not available offline");
        return;
    }
    if (!player_play(rt.id, rt.n, i, 0, "page", r_names[rt.list])) ui_push(&page_now, 0);
}

/* The library read again (docs/ui-rewrite.md#reading-it-again): each row's song found again by its id, a song gone
 * left out with its stars and dimming, the list's selection kept on its song (list.c lp_relib). A `song` answer still
 * to come is for the old rows (rt.gen moves): the asks start again from the first row not yet asked. */
static void ask_away(void);
static void l_relib(void *ctx) {
    (void)ctx;
    int n = 0, at = 0, upto = rt.away_asking ? rt.away_at - 1 : rt.away_at;
    for (int i = 0; i < rt.n; ++i) {
        int song = lib_song_of(rt.id[i]);
        if (song < 0) continue;
        if (i < upto) at = n + 1;
        rt.id[n] = rt.id[i], rt.song[n] = song, rt.stars[n] = rt.stars[i], rt.away[n++] = rt.away[i];
    }
    rt.n = n, rt.away_at = at, rt.away_asking = 0, rt.gen = (rt.gen + 1) % 1000;
    if (lib_has("song")) ask_away();
}

/* the server rows' `song` lines, one at a time (page_mostplayed.c's) */
static int away_said(void *ctx, const char *l) {
    long k = (long)ctx;
    int i = (int)(k % RT_MAX), gen = (int)(k / RT_MAX);
    char v[8];
    if (l && !strncmp(l, "song ", 5) && gen == rt.gen && i < rt.n && api_field(l, "away", v, sizeof v) && !strcmp(v, "1")) {
        rt.away[i] = 1;
        list_rows_changed();
    }
    if (gen == rt.gen) rt.away_asking = 0, ask_away();
    return 1;
}
static void ask_away(void) {
    while (!rt.away_asking && rt.away_at < rt.n) {
        int i = rt.away_at++;
        char cmd[32];
        if (rt.id[i] < LIB_SERVER_ID) continue; /* a card song never says it */
        snprintf(cmd, sizeof cmd, "song %d", rt.id[i]);
        if (!lib_ask(cmd, away_said, (void *)((long)rt.gen * RT_MAX + i))) rt.away_asking = 1;
    }
}

/* its trace for a script: the list's, then the first 30 rows' stars (a digit each, stars=) and dimmed rows (dim=) */
static int l_trace(void *st, char *out, size_t room) {
    (void)st;
    int n = list_trace(out, room), dim = 0;
    char stars[32] = "";
    for (int i = 0; i < rt.n && i < 30; ++i) {
        stars[i] = (char)('0' + rt.stars[i]), stars[i + 1] = 0;
        dim |= (rt.away[i] ? 1 : 0) << i;
    }
    return n + snprintf(out + n, n < (int)room ? room - (size_t)n : 0, " stars=%s dim=%d", *stars ? stars : "-", dim);
}
static ui_page rt_page;

static int rated_said(void *ctx, const char *l) {
    (void)ctx;
    char v[16];
    if (l && !strncmp(l, "rated ", 6)) {
        if (got.n < RT_MAX && api_field(l, "id", v, sizeof v) && grow(&got.id, &got.stars, &got.cap, got.n)) {
            got.id[got.n] = atoi(v);
            int s = api_field(l, "stars", v, sizeof v) ? atoi(v) : 0;
            got.stars[got.n++] = (unsigned char)(s < 0 ? 0 : s > 5 ? 5 : s);
        }
        return 0;
    }
    rt.asking = 0;
    if (!l || strcmp(l, "ok")) {
        notice_toast("Ratings unavailable");
        return 1;
    }
    rt.n = rt.away_at = rt.away_asking = 0, rt.gen = (rt.gen + 1) % 1000;
    free(rt.id), free(rt.song), free(rt.stars), free(rt.away);
    rt.id = malloc((size_t)(got.n + 1) * sizeof *rt.id), rt.song = malloc((size_t)(got.n + 1) * sizeof *rt.song);
    rt.stars = malloc((size_t)got.n + 1), rt.away = calloc((size_t)got.n + 1, 1);
    for (int k = 0; rt.id && rt.song && rt.stars && rt.away && k < got.n; ++k) {
        int song = lib_song_of(got.id[k]);
        if (song < 0) continue; /* not in q2ui's library: no title to show */
        rt.id[rt.n] = got.id[k], rt.song[rt.n] = song, rt.stars[rt.n++] = got.stars[k];
    }
    ui_source src = { .count = l_count, .row = l_row, .chosen = l_chosen, .song = l_song, .relib = l_relib, .row_h = 52 };
    if (!rt_page.step) rt_page = list_page, rt_page.trace = l_trace;
    ui_push(&rt_page, &src);
    if (lib_has("song")) ask_away();
    return 1;
}

/* ---- Albums ---- */
static int albums_said(void *ctx, const char *l) {
    (void)ctx;
    char v[16];
    if (l && !strncmp(l, "album ", 6)) {
        int song = api_field(l, "first", v, sizeof v) ? lib_song_of(atoi(v)) : -1, g = song >= 0 ? lib_group_of(LIB_ALBUM, song) : -1;
        if (g >= 0 && got.ng < RT_ALBUMS) {
            if (got.ng % 256 == 0) {
                int *more = realloc(got.groups, (size_t)(got.ng + 256) * sizeof *more);
                if (!more) return 0;
                got.groups = more;
            }
            got.groups[got.ng++] = g;
        }
        return 0;
    }
    rt.asking = 0;
    if (!l || strcmp(l, "ok"))
        notice_toast("Ratings unavailable");
    else if (!got.ng)
        notice_toast("No rated albums yet");
    else
        coverflow_push_albums(got.groups, got.ng);
    return 1;
}

/* ---- the menu ---- */
static int m_count(void *ctx) {
    (void)ctx;
    return R_ROWS;
}
static void m_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    out->title = r_names[i], out->flags = ROW_CHEVRON;
}
static void m_chosen(void *ctx, int i) {
    (void)ctx;
    if (rt.asking) return;
    got.n = got.ng = 0;
    if (play_ask(r_asks[i], i == R_ALBUMS ? albums_said : rated_said, 0)) {
        notice_toast("Ratings unavailable");
        return;
    }
    rt.asking = 1, rt.list = i;
}
void ratings_push(void) {
    ui_source src = { .count = m_count, .row = m_row, .chosen = m_chosen };
    ui_push(&list_page, &src);
}
