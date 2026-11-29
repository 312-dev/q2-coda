/* The Library (docs/ipod.md#rows): its list, and the lists under it that are groups of songs
 * (Artists, Albums) and then a group's songs. Centre on a song plays its list from that song,
 * through the player (ui/player.c). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <sys/stat.h>

#include "q2ui.h"

/* ---- a group's songs (kind a LIB_ kind), a playlist's, or Recently Added's ---- */
enum { PLAYLIST = -1, RECENT = -2 };
struct songs_st {
    char name[32];
    char title[64]; /* a playlist's name, for Up Next's From heading */
    int kind, group, n;
    const int *songs; /* indices into the library's songs */
    int *ids;
    char lead[12], len[16];
};
static int s_count(void *ctx) { return ((struct songs_st *)ctx)->n; }
static void s_row(void *ctx, int i, ui_row *out) {
    struct songs_st *s = ctx;
    out->title = lib_title(s->songs[i]);
    if (s->kind == LIB_GENRE || s->kind == RECENT) out->detail = lib_artist(s->songs[i]); /* a mixed list's */
    if (s->kind == LIB_ALBUM) {
        /* an album's tracks: the number in its column, no artist */
        int track = lib_track(s->songs[i]);
        snprintf(s->lead, sizeof s->lead, "%d", track > 0 ? track : i + 1);
        out->lead = s->lead;
    }
    /* the length on the right column: an album's under Song Length's Albums or All Lists, an artist's under All Lists
     * (patch/song_rows.c song_row); a playlist's song has its artist there instead */
    int lengths = config_song_length();
    if (s->kind != PLAYLIST && (lengths == SONG_LENGTH_ALL || (lengths == SONG_LENGTH_ALBUMS && s->kind == LIB_ALBUM)))
        out->length = lib_length(s->songs[i], s->len, sizeof s->len);
    else if (s->kind == PLAYLIST)
        out->value = lib_artist(s->songs[i]); /* a playlist's: its artist on the right column */
}
/* the source Up Next names it by (player_play's kind and name): a group's name, a playlist's, Recently Added's page */
static void s_chosen(void *ctx, int i) {
    struct songs_st *s = ctx;
    const char *kind = s->kind == LIB_ALBUM    ? "album"
                       : s->kind == LIB_ARTIST ? "artist"
                       : s->kind == LIB_GENRE  ? "genre"
                       : s->kind == PLAYLIST   ? "playlist"
                                               : "page";
    const char *name = s->kind == RECENT ? "Recently Added"
                       : s->kind == PLAYLIST ? s->title
                       : s->group >= 0       ? lib_group_name(s->kind, s->group)
                                             : "";
    if (player_play(s->ids, s->n, i, 0, kind, name)) return;
    if (s->kind == PLAYLIST && s->group < 0) player_q2list = -1 - s->group; /* one of the Q2's own (q2_songs) */
    ui_push(&page_now, 0); /* as demo's Now Playing comes up for a song chosen */
}
static void s_held(void *ctx, int i) { song_menu(((struct songs_st *)ctx)->songs[i]); }
static int s_song(void *ctx, int i) { return ((struct songs_st *)ctx)->ids[i]; }
/* The library read again (docs/ui-rewrite.md#reading-it-again): the songs found again from the ids held. A group's
 * by its first song (an album's Q2LIB/1 `first`), else by the first of its songs still there, all its songs then the
 * group's as the new library has it; a group wholly gone, no rows. Recently Added's every song again, and a playlist's
 * songs each by its id, a song gone left out. */
static void s_relib(void *ctx) {
    struct songs_st *s = ctx;
    if (s->kind == RECENT) {
        s->n = lib_songs(), s->songs = lib_recent();
    } else if (s->kind == PLAYLIST) {
        int *songs = (int *)s->songs, n = 0;
        for (int i = 0; i < s->n; ++i) {
            int song = lib_song_of(s->ids[i]);
            if (song >= 0) songs[n] = song, s->ids[n++] = s->ids[i];
        }
        s->n = n;
        return;
    } else {
        int g = -1;
        for (int i = 0; i < s->n && g < 0; ++i) g = lib_group_by_first(s->kind, s->ids[i]);
        s->group = g;
        if (g >= 0) s->songs = lib_group_songs(s->kind, g, &s->n);
        else s->songs = 0, s->n = 0;
        snprintf(s->name, sizeof s->name, "group.%d.%d", s->kind, g);
    }
    int *ids = realloc(s->ids, (size_t)(s->n ? s->n : 1) * sizeof *ids);
    if (!ids) {
        s->n = 0;
        return;
    }
    s->ids = ids;
    for (int i = 0; i < s->n; ++i) s->ids[i] = lib_ids()[s->songs[i]];
}
void group_songs_push(int kind, int group) {
    /* the page keeps its source's context for as long as the program runs: a list is opened a
     * few times a session and each is a few words and its ids */
    struct songs_st *s = calloc(1, sizeof *s);
    s->kind = kind, s->group = group;
    s->songs = lib_group_songs(kind, group, &s->n);
    s->ids = malloc((size_t)(s->n ? s->n : 1) * sizeof *s->ids);
    for (int i = 0; i < s->n; ++i) s->ids[i] = lib_ids()[s->songs[i]];
    snprintf(s->name, sizeof s->name, "group.%d.%d", kind, group);
    ui_source src = { .count = s_count, .row = s_row, .chosen = s_chosen, .held = s_held, .song = s_song, .relib = s_relib, .ctx = s, .name = s->name };
    ui_push(&list_page, &src);
}

/* Recently Added: every song, the newest added first, each with its artist inline as Songs' (patch/song_rows.c: it
 * is on demo's Songs page) */
static void recent_push(void) {
    struct songs_st *s = calloc(1, sizeof *s);
    s->kind = RECENT, s->n = lib_songs(), s->songs = lib_recent();
    s->ids = malloc((size_t)(s->n ? s->n : 1) * sizeof *s->ids);
    for (int i = 0; i < s->n; ++i) s->ids[i] = lib_ids()[s->songs[i]];
    snprintf(s->name, sizeof s->name, "recent");
    ui_source src = { .count = s_count, .row = s_row, .chosen = s_chosen, .held = s_held, .song = s_song, .relib = s_relib, .ctx = s, .name = s->name };
    ui_push(&list_page, &src);
}

/* ---- Playlists, and a playlist's songs ---- */
#define PLAYLISTS_MAX 101 /* stock's ids 1 to 100, and On-The-Go */
#define PLAYLIST_SONGS 5000
static void playlist_title(int list, char *out, size_t room);
static void playlist_push(int list) {
    struct songs_st *s = calloc(1, sizeof *s);
    int *songs = malloc(PLAYLIST_SONGS * sizeof *songs);
    s->kind = PLAYLIST, s->group = list;
    s->n = lib_playlist_songs(list, songs, PLAYLIST_SONGS);
    s->songs = songs;
    s->ids = malloc((size_t)(s->n ? s->n : 1) * sizeof *s->ids);
    for (int i = 0; i < s->n; ++i) s->ids[i] = lib_ids()[songs[i]];
    snprintf(s->name, sizeof s->name, "playlist.%d", list);
    playlist_title(list, s->title, sizeof s->title);
    ui_source src = { .count = s_count, .row = s_row, .chosen = s_chosen, .held = s_held, .song = s_song, .relib = s_relib, .ctx = s, .name = s->name };
    ui_push(&list_page, &src);
}
/* On Vamp OS the Q2's own playlists (today's firmware's, ui/q2lists.c) follow the card's, as Q2LIB/1's `playlists`
 * lists them, when its answer comes: each held as -1 - N for q2=N, its songs asked with `playlist q2=N` as it is
 * opened and the page pushed once they have come (a song the Library has not got is left out) */
static struct {
    int n, ids[PLAYLISTS_MAX + Q2LISTS_MAX];
    char names[PLAYLISTS_MAX + Q2LISTS_MAX][64];
    int card; /* of n, the card's (lib_playlists) */
} pls;
static struct {
    int on, list, n, *songs;
    char name[64];
} q2open;
/* playlist list's name as Playlists lists it (a route's, opened with Playlists not yet read: the card's again), "" none */
static void playlist_title(int list, char *out, size_t room) {
    if (!pls.n) pls.n = pls.card = lib_playlists(pls.ids, pls.names, PLAYLISTS_MAX);
    *out = 0;
    for (int i = 0; i < pls.n; ++i)
        if (pls.ids[i] == list) snprintf(out, room, "%s", pls.names[i]);
}
static int q2_songs(void *ctx, const char *l) {
    (void)ctx;
    char v[16];
    if (l && !strncmp(l, "song ", 5) && api_field(l, "id", v, sizeof v) && q2open.n < PLAYLIST_SONGS) {
        int song = lib_song_of(atoi(v));
        if (song >= 0) q2open.songs[q2open.n++] = song;
        return 0;
    }
    q2open.on = 0;
    if (!l || strcmp(l, "ok")) {
        free(q2open.songs), q2open.songs = 0;
        notice_toast("Can't open the playlist");
        return 1;
    }
    struct songs_st *s = calloc(1, sizeof *s);
    s->kind = PLAYLIST, s->group = q2open.list, s->n = q2open.n, s->songs = q2open.songs, q2open.songs = 0;
    s->ids = malloc((size_t)(s->n ? s->n : 1) * sizeof *s->ids);
    for (int i = 0; i < s->n; ++i) s->ids[i] = lib_ids()[s->songs[i]];
    snprintf(s->name, sizeof s->name, "q2list.%d", -1 - q2open.list);
    playlist_title(q2open.list, s->title, sizeof s->title);
    ui_source src = { .count = s_count, .row = s_row, .chosen = s_chosen, .held = s_held, .song = s_song, .relib = s_relib, .ctx = s, .name = s->name };
    ui_push(&list_page, &src);
    return 1;
}
static void q2_playlist_push(int list) {
    char cmd[32];
    if (q2open.on) return;
    snprintf(cmd, sizeof cmd, "playlist q2=%d", -1 - list);
    q2open.songs = malloc(PLAYLIST_SONGS * sizeof *q2open.songs);
    q2open.n = 0, q2open.list = list;
    if (!q2open.songs || lib_ask(cmd, q2_songs, 0)) {
        free(q2open.songs), q2open.songs = 0;
        notice_toast("Can't open the playlist");
        return;
    }
    q2open.on = 1;
}
static void q2_listed(int ok) {
    if (!ok) return;
    pls.n = pls.card;
    for (int i = 0; i < q2lists_count() && pls.n < PLAYLISTS_MAX + Q2LISTS_MAX; ++i, ++pls.n) {
        pls.ids[pls.n] = -1 - q2lists_num(i);
        snprintf(pls.names[pls.n], sizeof pls.names[pls.n], "%s", q2lists_name(i));
    }
    list_rows_changed();
}
/* with none, one greyed row says so (demo's empty state, docs/oled-design.md#empty-and-offline, is a
 * glyph and words over the page: ponytail) */
static int p_count(void *ctx) {
    (void)ctx;
    return pls.n ? pls.n : 1;
}
static void p_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    if (!pls.n) out->title = "No Playlists", out->flags = ROW_GREY;
    else out->title = pls.names[i], out->flags = ROW_CHEVRON;
}
static void p_chosen(void *ctx, int i) {
    (void)ctx;
    if (pls.n && pls.ids[i] < 0) q2_playlist_push(pls.ids[i]);
    else if (pls.n) playlist_push(pls.ids[i]);
}
static void playlists_push(void) {
    pls.n = pls.card = lib_playlists(pls.ids, pls.names, PLAYLISTS_MAX); /* read again each time: demo edits them */
    if (api_vamp) q2lists_ask(q2_listed);
    ui_source src = { .count = p_count, .row = p_row, .chosen = p_chosen, .name = "playlists" };
    ui_push(&list_page, &src);
}

/* ---- Artists, Albums, Genres ---- */
static int g_count(void *ctx) { return lib_groups((int)(long)ctx); }
/* An album's cover, under each artist its songs name until one is there (ui/art.c) */
static const image_t *album_cover(int g) {
    int n, k = 0;
    const int *songs = lib_group_songs(LIB_ALBUM, g, &n);
    const char *seen[ART_TRIES];
    unsigned keys[ART_TRIES];
    const char *album = lib_album(songs[0]);
    for (int i = 0; i < n && k < ART_TRIES; ++i) {
        const char *artist = lib_artist(songs[i]);
        int dup = 0;
        for (int j = 0; j < k; ++j) dup |= !strcmp(seen[j], artist);
        if (!dup) seen[k] = artist, keys[k++] = art_key(artist, album);
    }
    return art_cover(keys, k);
}
static void g_row(void *ctx, int i, ui_row *out) {
    int kind = (int)(long)ctx;
    out->title = lib_group_name(kind, i);
    if (kind == LIB_ALBUM) out->sub = lib_group_artist(i), out->art = album_cover(i); /* two lines, the cover leading */
    out->flags = ROW_CHEVRON;
}
static void g_chosen(void *ctx, int i) { group_songs_push((int)(long)ctx, i); }
/* a group's row by its first song's id, which a reload keeps (list.c lp_relib), and the row that id names now */
static int g_key(void *ctx, int i) { return lib_group_first((int)(long)ctx, i); }
static int g_find(void *ctx, int key) { return lib_group_by_first((int)(long)ctx, key); }

/* ---- a song's hold menu (docs/oled-design.md#menus): Centre held on a song's row ---- */
/* On Vamp OS a card song's menu ends with Get Lyrics and, when it has an album, Get Album Lyrics: LRCLIB's lyrics
 * saved beside the song or each card song of the album (ui/lyrics.c, Q2LIB/1 `lyrics fetch`), today's Get Cover &
 * Lyrics and Get Album Lyrics on Now Playing's More (patch/onlinematch.c) with their symbols. The song's row says
 * Lyrics alone: q2libd fetches no cover. The album is asked for by its name alone, the songs q2ui's own Albums
 * group under it. A server song has neither: `lyrics fetch` saves only beside a card song (`err none` for a server
 * song), and today's More saves a server song's Get Cover & Lyrics into stock's .downpic in its place
 * (patch/onlinematch.c ringnav_lyric_save), which q2libd never reads, and has Get Album Lyrics for a card song
 * alone. Nor has any song off Vamp OS, where demo's More has them. */
enum { SM_NEXT, SM_LAST, SM_ALBUM, SM_ARTIST, SM_LYRICS, SM_ALBUM_LYRICS };
static const menu_row song_rows[] = { { "Play Next", "menu_arrow-bend-down-right" },
                                      { "Play Last", "menu_queue" },
                                      { "Go to Album", "menu_vinyl-record" },
                                      { "Go to Artist", "menu_microphone-stage" },
                                      { "Get Lyrics", "menu_download-simple" },
                                      { "Get Album Lyrics", "menu_cloud-arrow-down" } };
/* The song is held by its id and its words copied, so the sheet outlives a reload of the library under it
 * (docs/ui-rewrite.md#reading-it-again): a row picked looks the song up again, and one gone since opens nothing */
static struct {
    int id;
    char title[256], album[256], line[330];
    menu_t m;
} sm;
/* Play Next and Play Last go to demo's queue (player_enqueue) and say so, as demo's do; Go to Album and Go to Artist
 * open q2ui's own page of the song's album or artist, over the list it was held on */
static void sm_picked(void *ctx, int i) {
    (void)ctx;
    int id = sm.id, song = lib_song_of(id);
    if (i == SM_NEXT || i == SM_LAST) {
        if (!player_enqueue(&id, 1, i == SM_NEXT)) notice_toast(i == SM_NEXT ? "Playing Next" : "Playing Last");
        return;
    }
    if (i == SM_LYRICS || i == SM_ALBUM_LYRICS) {
        if (i == SM_LYRICS) lyrics_fetch(id);
        else lyrics_fetch_album(sm.album);
        return;
    }
    int kind = i == SM_ALBUM ? LIB_ALBUM : LIB_ARTIST, g = song >= 0 ? lib_group_of(kind, song) : -1;
    if (g >= 0) group_songs_push(kind, g);
}
void song_menu(int song) {
    if (song < 0 || song >= lib_songs()) return;
    int g = lib_group_of(LIB_ALBUM, song);
    sm.id = lib_ids()[song];
    snprintf(sm.title, sizeof sm.title, "%s", lib_title(song));
    snprintf(sm.album, sizeof sm.album, "%s", lib_album(song));
    snprintf(sm.line, sizeof sm.line, "%s \xc2\xb7 %s", lib_artist(song), lib_album(song));
    int card = api_vamp && sm.id > 0 && sm.id < LIB_SERVER_ID;
    int rows = card ? (*lib_album(song) ? 6 : 5) : 4;
    sm.m = (menu_t){ sm.title, sm.line, g >= 0 ? album_cover(g) : 0, song_rows, rows, sm_picked, 0, 0, 0 };
    menu_push(&sm.m);
}
static void groups_push(int kind) {
    ui_source src = { .count = g_count, .row = g_row, .chosen = g_chosen, .key = g_key, .find = g_find, .ctx = (void *)(long)kind,
                      .name = kind == LIB_ARTIST ? "artists" : kind == LIB_GENRE ? "genres" : "albums", .letters = 1,
                      .row_h = kind == LIB_ALBUM ? 52 : 0 };
    ui_push(&list_page, &src);
}

/* ---- the Library's own list ---- */
/* The rows q2ui has, each with its letter in demo's Edit Library file (patch/library_edit.c
 * lr_default: Shuffle h, Songs s, Playlists p, Artists a, Albums l, Genres g, Years e, Ratings r,
 * My Fav f, Recently Added n, Recent c, Most Played m, ...; the ones q2ui has not are left out),
 * in demo's default order. */
enum { LIB_SONGS, LIB_PLAYLISTS, LIB_ARTISTS, LIB_ALBUMS, LIB_GENRES, LIB_RECENT = 7, LIB_PODCASTS = 9, LIB_AUDIOBOOKS,
       LIB_ROWS };
static const struct {
    char letter;
    const char *title, *demo;
} lib_rows[LIB_ROWS] = { { 's', "Songs", 0 },           { 'p', "Playlists", 0 },          { 'a', "Artists", 0 },
                         { 'l', "Albums", 0 },          { 'g', "Genres", 0 },             { 'e', "Years", "era_page" },
                         { 'r', "Ratings", "ratings_page" }, { 'n', "Recently Added", 0 },  { 'm', "Most Played", "mostplayed_page" },
                         { 'P', "Podcasts", "podcasts_page" }, { 'A', "Audiobooks", "audiobooks_page" } };
/* Years, Ratings and Most Played are demo's pages, opened through the gate (page_home.c), and so are Podcasts and
 * Audiobooks, demo's folder page on the card's folder of that name, each row there only while the card has it; on
 * Vamp OS Podcasts and Audiobooks open q2ui's own Folder view (page_folder.c), Years its own page (page_years.c) and
 * Most Played its own (page_mostplayed.c).
 * Playlists, Genres and Recently Added are q2ui's own, read from stock's tables.
 * ponytail: My Favorites, Recent and Long Songs are reached through Home's Old Menus until each has
 * a page here or an opener the gate is seen to run; demo's Library has no Composers row. */

/* The user's order and choice of rows, as demo's Library shows them: Edit Library's file (written by demo's editor or
 * q2ui's, ui/page_edit.c) read against demo's default order (order_read). Each of q2ui's rows shows unless hidden:
 * demo's rule for them is shown. */
const char *library_order_file = "/mnt/data/ringnav-library-order";
static const char lr_default[] = "hspalgerfncmqiLPAvUu";
static int lib_shown[LIB_ROWS], lib_n; /* lib_rows' indexes in the order shown */
static edit_row lib_edit[LIB_ROWS];

/* Whether the card has a folder named as row k (Podcasts, Audiobooks) in any case, as the payload's media_find
 * (patch/nav/chapters_streams_folders.c) looks for it each time the Library is built; other rows always are.
 * On Vamp OS the card is Q2LIB/1's to look at: its `media` lists `media kind=podcasts|audiobooks path=P` for each
 * folder there, asked as the Library opens, and the two rows follow its answer (media_seen); before it, neither.
 * Centre on one there opens q2ui's Folder view at the path `media` gave (page_folder.c), as today's row opens Folder
 * view at its folder; one gone since toasts as today's does when it looks the folder up again. */
static int media_seen; /* on Vamp OS, the kinds `media` last listed: 1 podcasts, 2 audiobooks */
static char media_path[2][1024]; /* ... and the folder each named */
static int lib_present(int k) {
    if (k != LIB_PODCASTS && k != LIB_AUDIOBOOKS) return 1;
    if (api_vamp) return media_seen & (k == LIB_PODCASTS ? 1 : 2);
    DIR *dir = opendir(general_card);
    int found = 0;
    for (struct dirent *e; dir && !found && (e = readdir(dir));) {
        char path[512];
        struct stat sb;
        snprintf(path, sizeof path, "%s/%s", general_card, e->d_name);
        found = !strcasecmp(e->d_name, lib_rows[k].title) && !stat(path, &sb) && S_ISDIR(sb.st_mode);
    }
    if (dir) closedir(dir);
    return found;
}

static void lib_order(void) {
    char out[ORDER_MAX], marks[ORDER_MAX];
    int n = order_read(library_order_file, lr_default, out, marks), present[LIB_ROWS];
    for (int k = 0; k < LIB_ROWS; ++k) present[k] = lib_present(k);
    lib_n = 0;
    for (int i = 0; i < n; ++i)
        for (int k = 0; k < LIB_ROWS; ++k)
            if (present[k] && lib_rows[k].letter == out[i] && order_shows(marks[strchr(lr_default, out[i]) - lr_default], EDIT_SHOWN))
                lib_shown[lib_n++] = k;
}
/* Edit Library closed: the rows as it left them, every list asking its rows again */
static void lib_edited(void) {
    lib_order();
    list_rows_changed();
}
/* Centre held: Edit Library, on the rows q2ui has */
static void l_held(void *ctx, int i) {
    (void)ctx, (void)i;
    library_edit_push();
}
void library_edit_push(void) {
    int n = 0; /* the rows the Library can show now: Podcasts and Audiobooks only with their folders */
    for (int k = 0; k < LIB_ROWS; ++k)
        if (lib_present(k)) lib_edit[n++] = (edit_row){ lib_rows[k].letter, lib_rows[k].title, EDIT_SHOWN };
    edit_push(lr_default, library_order_file, lib_edit, n, lib_edited);
}
static int l_count(void *ctx) {
    (void)ctx;
    return lib_n;
}
static void l_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    out->title = lib_rows[lib_shown[i]].title, out->flags = ROW_CHEVRON;
}
static void l_chosen(void *ctx, int i) {
    (void)ctx;
    int k = lib_shown[i];
    if (api_vamp && lib_rows[k].letter == 'e' && lib_has("decades"))
        years_push(); /* Years q2ui's own over Q2LIB/1's decades (page_years.c) */
    else if (api_vamp && lib_rows[k].letter == 'm' && api_play_has("plays"))
        mostplayed_push(); /* Most Played q2ui's own over Q2PLAY/1's plays (page_mostplayed.c) */
    else if (api_vamp && lib_rows[k].letter == 'r' && api_play_has("rated"))
        ratings_push(); /* Ratings q2ui's own over Q2PLAY/1's rated (page_ratings.c) */
    else if (api_vamp && (k == LIB_PODCASTS || k == LIB_AUDIOBOOKS))
        folder_push(media_path[k - LIB_PODCASTS], k == LIB_PODCASTS ? FOLDER_PODCASTS : FOLDER_AUDIOBOOKS);
    else if (lib_rows[k].demo)
        ui_demo_page(lib_rows[k].demo);
    else if (k == LIB_SONGS)
        songs_push();
    else if (k == LIB_PLAYLISTS)
        playlists_push();
    else if (k == LIB_RECENT)
        recent_push();
    else
        groups_push(k == LIB_ARTISTS ? LIB_ARTIST : k == LIB_GENRES ? LIB_GENRE : LIB_ALBUM);
}
static int media_said(void *ctx, const char *l) {
    static int seen;
    static char path[2][1024];
    char kind[16];
    (void)ctx;
    if (l && !strncmp(l, "media ", 6) && api_field(l, "kind", kind, sizeof kind)) {
        int bit = !strcmp(kind, "podcasts") ? 1 : !strcmp(kind, "audiobooks") ? 2 : 0;
        if (bit && !(seen & bit) && !api_field(l, "path", path[bit - 1], sizeof path[0])) *path[bit - 1] = 0;
        seen |= bit; /* the first folder of a kind, as today's media_find takes the first */
        return 0;
    }
    if (l && !strcmp(l, "ok")) media_seen = seen, memcpy(media_path, path, sizeof path); /* a refusal or a lost answer keeps what was last listed */
    seen = 0;
    lib_order();
    list_rows_changed();
    return 1;
}
void library_push(void) {
    if (api_vamp && lib_has("media")) lib_ask("media", media_said, 0); /* the two rows once it answers */
    lib_order(); /* read at each open: demo's Edit Library may have changed it while q2ui was away */
    ui_source src = { .count = l_count, .row = l_row, .chosen = l_chosen, .held = l_held, .name = "library" };
    ui_push(&list_page, &src);
}

/* A route's page by its name (ui_route): 1 when it was one of the Library's and is now open. */
int library_route(const char *name) {
    int kind, group;
    if (!strcmp(name, "library"))
        library_push();
    else if (!strcmp(name, "songs"))
        songs_push();
    else if (!strcmp(name, "artists") || !strcmp(name, "albums") || !strcmp(name, "genres"))
        groups_push(name[1] == 'r' ? LIB_ARTIST : name[0] == 'g' ? LIB_GENRE : LIB_ALBUM);
    else if (!strcmp(name, "recent"))
        recent_push();
    else if (!strcmp(name, "playlists"))
        playlists_push();
    else if (sscanf(name, "playlist.%d", &group) == 1 && group >= 0 && group <= 100)
        playlist_push(group);
    else if (sscanf(name, "group.%d.%d", &kind, &group) == 2 && kind >= 0 && kind < LIB_KINDS && group >= 0 &&
             group < lib_groups(kind))
        group_songs_push(kind, group);
    else
        return 0;
    return 1;
}
