/* Most Played on Vamp OS: q2ui's own of today's Library > Most Played (patch/library_lists.c most_played), where Vamp
 * OS has no demo to open mostplayed_page. The songs are Q2PLAY/1's `plays` (docs/platform/playback.md, q2playd's Most
 * Played: today's play counts, the 100 most played of the library's songs, card and server, most plays first and a tie
 * by the more recently counted, podcasts, audiobooks and .m4b never listed), in the order it sends them.
 *
 * A row a song, titled as the library titles it (lib.c lib_title), with "Artist · 12 plays" under it ("1 play", and
 * the count alone with no artist), the playing song's row marked; Centre plays the list from that song, as today's
 * row plays its ranked list (play_folder), and opens Now Playing. A server song Q2LIB/1's `song` says cannot play now
 * (`away=1`, q2libd's Songs that cannot play) is dimmed as today's greyed rows (catalogue.c), still selectable, and
 * Centre on it toasts "Not available offline" and plays nothing, as today's catalogue_load. A song q2ui's library does
 * not hold (an id lib_song_of does not find) is left out. Nothing counted is one greyed row, No Plays Yet, with "Your
 * most played songs show up here" under it (demo's empty state is a glyph and words over the page: ponytail, as
 * Years'). A failed answer toasts "Most Played unavailable".
 *
 * The page opens with `plays`' answer, as Years' does with `decades'`. Its server rows' `song` lines are then asked one
 * at a time, each dimming its row as it comes. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "q2ui.h"

#define MP_TOP 100 /* q2playd's PLAYS_TOP: plays' default count, its most */

static struct {
    int asking, n, away_at, away_asking, gen; /* gen: the list's, so a late `song` answer finds no other list's row */
    int id[MP_TOP], song[MP_TOP], plays[MP_TOP];
    unsigned char away[MP_TOP];
    char sub[MP_TOP][160];
} mp;
static struct {
    int n, id[MP_TOP], plays[MP_TOP];
} got;

static int m_count(void *ctx) {
    (void)ctx;
    return mp.n ? mp.n : 1;
}
static void m_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    if (!mp.n) {
        out->title = "No Plays Yet", out->sub = "Your most played songs show up here", out->flags = ROW_GREY;
        return;
    }
    out->title = lib_title(mp.song[i]), out->sub = mp.sub[i], out->flags = mp.away[i] ? ROW_DIM : 0;
}
static int m_song(void *ctx, int i) {
    (void)ctx;
    return mp.n ? mp.id[i] : 0;
}
static void m_chosen(void *ctx, int i) {
    (void)ctx;
    if (!mp.n) return;
    if (mp.away[i]) {
        notice_toast("Not available offline");
        return;
    }
    if (!player_play(mp.id, mp.n, i, 0)) ui_push(&page_now, 0);
}

/* ---- the server rows' `song` lines, one at a time ---- */
static void ask_away(void);
static int away_said(void *ctx, const char *l) {
    int i = (int)((long)ctx % MP_TOP), gen = (int)((long)ctx / MP_TOP);
    char v[8];
    /* `song ID`'s answer is its one line (or err none): whole either way */
    if (l && !strncmp(l, "song ", 5) && gen == mp.gen && i < mp.n && api_field(l, "away", v, sizeof v) && !strcmp(v, "1")) {
        mp.away[i] = 1;
        list_rows_changed();
    }
    if (gen == mp.gen) mp.away_asking = 0, ask_away();
    return 1;
}
static void ask_away(void) {
    while (!mp.away_asking && mp.away_at < mp.n) {
        int i = mp.away_at++;
        char cmd[32];
        if (mp.id[i] < LIB_SERVER_ID) continue; /* a card song never says it */
        snprintf(cmd, sizeof cmd, "song %d", mp.id[i]);
        if (!lib_ask(cmd, away_said, (void *)((long)mp.gen * MP_TOP + i))) mp.away_asking = 1;
    }
}

/* its trace for a script: the list's, then the dimmed rows of the first 30, a bit a row (dim=) */
static int m_trace(void *st, char *out, size_t room) {
    (void)st;
    int n = list_trace(out, room), dim = 0;
    for (int i = 0; i < mp.n && i < 30; ++i) {
        ui_row r = { 0 };
        m_row(0, i, &r);
        dim |= (r.flags & ROW_DIM ? 1 : 0) << i;
    }
    return n + snprintf(out + n, n < (int)room ? room - (size_t)n : 0, " dim=%d", dim);
}
static ui_page mp_page;

/* ---- plays ---- */
static int plays_said(void *ctx, const char *l) {
    (void)ctx;
    char v[16];
    if (l && !strncmp(l, "played ", 7)) {
        if (got.n < MP_TOP && api_field(l, "id", v, sizeof v)) {
            got.id[got.n] = atoi(v);
            got.plays[got.n++] = api_field(l, "plays", v, sizeof v) ? atoi(v) : 0;
        }
        return 0;
    }
    mp.asking = 0;
    if (!l || strcmp(l, "ok")) {
        notice_toast("Most Played unavailable");
        return 1;
    }
    mp.n = mp.away_at = mp.away_asking = 0, mp.gen = (mp.gen + 1) % 1000;
    for (int k = 0; k < got.n; ++k) {
        int song = lib_song_of(got.id[k]);
        if (song < 0) continue; /* not in q2ui's library: no title to show */
        int i = mp.n++;
        const char *artist = lib_artist(song);
        mp.id[i] = got.id[k], mp.song[i] = song, mp.plays[i] = got.plays[k], mp.away[i] = 0;
        /* library_lists.c most_played's detail: the artist, if tagged, and the play count */
        snprintf(mp.sub[i], sizeof mp.sub[i], *artist ? "%s \xc2\xb7 %d play%s" : "%s%d play%s", artist, mp.plays[i],
                 mp.plays[i] == 1 ? "" : "s");
    }
    ui_source src = { .count = m_count, .row = m_row, .chosen = m_chosen, .song = m_song, .row_h = 52 };
    if (!mp_page.step) mp_page = list_page, mp_page.trace = m_trace;
    ui_push(&mp_page, &src);
    if (lib_has("song")) ask_away();
    return 1;
}
void mostplayed_push(void) {
    if (mp.asking) return;
    got.n = 0;
    if (play_ask("plays", plays_said, 0)) {
        notice_toast("Most Played unavailable");
        return;
    }
    mp.asking = 1;
}
