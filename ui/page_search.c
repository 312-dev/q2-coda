/* Search on Vamp OS (docs/ipod.md#search): q2ui's own of today's payload's (patch/search_strip.c), Home's Search row
 * where Vamp OS has no demo to open it. The letter strip types the query on the page's first line (ui/strip.c, its
 * Search form); this file keeps what matches under it, asked of Q2LIB/1's `search TEXT count=N` on lib.sock
 * (docs/platform/library.md) as each character goes in, on a connection of its own read as it comes (ui_watch), so
 * the loop never waits on q2libd. While a new answer is on its way the last one stays.
 *
 * The results, as ss_filter lists them (ASCII case aside, none while the text is empty): the songs whose title,
 * artist or album holds the text, by title then id; then the artists, then the albums, whose name holds it, one row a
 * name, in the order their songs come. All lists GROUP of each; a group's own tab all of them, its artists or albums A
 * to Z. A song's row has its artist inline after the title, an artist's "Artist", an album's "Album" and its artist.
 * Nothing matching: No Matches, and "Try fewer letters" under it, between the results' top and their foot.
 *
 * The wheel (ss_submit, search_strip_key): the return key or Play/Pause hands it to the results (to the tabs while
 * the tab picked lists none, the query line when nothing matches). On the results it moves their bar; Centre plays a
 * song with the song results as the queue from it and opens Now Playing, opens an artist's songs or an album's
 * tracks (the Library's own pages); Centre held, or Play/Pause held, on a song opens its hold menu. A turn up from the
 * first result lands on the tabs (All, Songs, Artists, Albums, shown while the strip is shut), where the wheel moves
 * between them, each picked as it is reached, Next and Previous pick the next and the one before, and a turn down
 * past Albums or Centre goes back to the results; a turn up past All goes to the query line. Previous on the results
 * opens the strip again. The tab picked stays while the text changes.
 *
 * ponytail: q2libd's `search` gives songs alone (title, artist, album artist or album holding the text), so the
 * artists and albums are made here from the songs it sends, at most ASK of them, sorted by title here: a library with
 * more songs matching can miss an artist or album, and its first ASK songs in Q2LIB/1's album order are not its first
 * by title. Q2LIB/1 words for it would close that: `artists` and `albums` taking a text to hold (`name=TEXT`), and
 * `search` taking an order. A server song that cannot play now is not greyed (patch/search_strip.c's
 * catalogue_unavailable): a song line has no word saying so. */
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

#define GROUP 32 /* All's songs, artists and albums, at most (search_strip.c SS_GROUP) */
#define ASK 500  /* songs asked for, Q2LIB/1's most a page */
/* Where the results are (search_strip.c's sheet plus the 58 px status row): under the query line from BODY_Y; under
 * the tabs, a 30 px segmented control from x 16 to 359 on TABS_Y, from LIST_Y while the strip is shut; to the strip's
 * top (STRIP_TOP) while it shows, else to the screen's foot */
#define BODY_Y 98
#define TABS_X 16
#define TABS_Y 99
#define TABS_W (SCREEN_W - 2 * TABS_X)
#define TABS_H 30
#define LIST_Y 130
#define STRIP_TOP 254
/* the segments (slider_page.c SEG_*): the track's corners, the picked one 2 px in with its own, its words Inter
 * Medium 17 */
#define SEG_IN 2
#define SEG_TRACK_R 9
#define SEG_R 8

enum { K_SONG, K_ARTIST, K_ALBUM };
enum { TAB_ALL, TAB_SONGS, TAB_ARTISTS, TAB_ALBUMS, TABS };
enum { ON_TEXT, ON_TABS, ON_LIST }; /* what has the wheel: the strip or the query line (strip.c's), the tabs, the results */
static const char *const tab_names[TABS] = { "All", "Songs", "Artists", "Albums" };

typedef struct {
    int id;
    char *title, *artist, *album;
} hit_t;
typedef struct {
    int kind, hit; /* K_*, and the song in hit it names */
} res_t;
typedef struct {
    hit_t *at;
    int n, room;
} hits_t;

static struct {
    char text[STRIP_MAX + 1]; /* the text the results are for */
    hits_t hit, got;          /* the answer, its songs by title; the answer coming */
    res_t *row;
    int rows, row_room, songs, artists, albums;
    int *ids;          /* the song rows' ids, in their order: the queue Centre plays */
    int answered, tab, focus, open, list_y;
    ui_list *list;
    int fd; /* the question asked, -1 none */
    char buf[8192];
    size_t len;
    int asked; /* questions sent */
    char detail[200];
} se = { .fd = -1 };

static void hits_free(hits_t *h) {
    for (int i = 0; i < h->n; ++i) free(h->at[i].title), free(h->at[i].artist), free(h->at[i].album);
    h->n = 0;
}
static int has(const char *s) { return s && *s && strcasestr(s, se.text); }
static int by_title(const void *a, const void *b) {
    const hit_t *x = a, *y = b;
    int c = strcasecmp(x->title, y->title);
    return c ? c : (x->id > y->id) - (x->id < y->id);
}
static const char *name_of(const res_t *r) {
    const hit_t *h = &se.hit.at[r->hit];
    return r->kind == K_SONG ? h->title : r->kind == K_ARTIST ? h->artist : h->album;
}
static int by_name(const void *a, const void *b) { return strcasecmp(name_of(a), name_of(b)); }
static void push(int kind, int hit) {
    if (se.rows == se.row_room) {
        se.row_room = se.row_room ? se.row_room * 2 : 64;
        se.row = realloc(se.row, (size_t)se.row_room * sizeof *se.row);
        se.ids = realloc(se.ids, (size_t)se.row_room * sizeof *se.ids);
    }
    se.row[se.rows++] = (res_t){ kind, hit };
}

/* The tab's rows from the answer (the module's comment). */
static void build(void) {
    int all = se.tab == TAB_ALL;
    se.rows = se.songs = se.artists = se.albums = 0;
    for (int i = 0; i < se.hit.n && (all || se.tab == TAB_SONGS) && (!all || se.songs < GROUP); ++i) {
        const hit_t *h = &se.hit.at[i];
        if (!has(h->title) && !has(h->artist) && !has(h->album)) continue; /* an album artist's song alone */
        push(K_SONG, i);
        se.ids[se.songs++] = h->id;
    }
    for (int kind = K_ARTIST; kind <= K_ALBUM; ++kind) {
        if (!all && se.tab != TAB_SONGS + kind) continue;
        int from = se.rows;
        for (int i = 0; i < se.hit.n && (!all || se.rows - from < GROUP); ++i) {
            const char *name = kind == K_ARTIST ? se.hit.at[i].artist : se.hit.at[i].album;
            int seen = !has(name);
            for (int k = from; k < se.rows && !seen; ++k) seen = !strcasecmp(name_of(&se.row[k]), name);
            if (!seen) push(kind, i);
        }
        if (!all) qsort(se.row + from, (size_t)(se.rows - from), sizeof *se.row, by_name);
        *(kind == K_ARTIST ? &se.artists : &se.albums) = se.rows - from;
    }
}

/* ---- the results' list ---- */
static int r_count(void *ctx) { return (void)ctx, se.rows; }
static void r_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    const res_t *r = &se.row[i];
    const hit_t *h = &se.hit.at[r->hit];
    out->title = name_of(r);
    if (r->kind == K_SONG)
        out->detail = h->artist;
    else if (r->kind == K_ARTIST)
        out->detail = "Artist";
    else {
        snprintf(se.detail, sizeof se.detail, *h->artist ? "Album \xc2\xb7 %s" : "Album", h->artist);
        out->detail = se.detail;
    }
}
static void r_chosen(void *ctx, int i) {
    (void)ctx;
    const res_t *r = &se.row[i];
    if (r->kind == K_SONG) {
        if (!player_play(se.ids, se.songs, i, 0)) ui_push(&page_now, 0); /* the song rows lead the list: i is its place */
        return;
    }
    int kind = r->kind == K_ARTIST ? LIB_ARTIST : LIB_ALBUM, song = lib_song_of(se.hit.at[r->hit].id);
    int g = song >= 0 ? lib_group_of(kind, song) : -1;
    if (g >= 0)
        group_songs_push(kind, g);
    else
        notice_toast(kind == LIB_ARTIST ? "Artist not found" : "Album not found");
}
static void r_held(void *ctx, int i) {
    (void)ctx;
    int song = se.row[i].kind == K_SONG ? lib_song_of(se.hit.at[se.row[i].hit].id) : -1;
    if (song >= 0) song_menu(song);
}
static int r_song(void *ctx, int i) { return (void)ctx, se.row[i].kind == K_SONG ? se.hit.at[se.row[i].hit].id : 0; }

/* The list laid out for the strip shown or shut (open), the selection kept; made again when its place changes. */
static void place(int open) {
    int y = open ? BODY_Y : LIST_Y;
    if (se.list && y == se.list_y) return;
    int sel = se.list ? list_selected(se.list) : 0;
    if (se.list) list_free(se.list);
    ui_source src = { .count = r_count, .row = r_row, .chosen = r_chosen, .held = r_held, .song = r_song,
                      .box = { 0, y, SCREEN_W, (open ? STRIP_TOP : SCREEN_H) - y }, .fade_to = open ? STRIP_TOP : 0 };
    se.list = list_new(&src);
    se.list_y = y, se.open = open;
    if (se.rows) list_select(se.list, sel < se.rows ? sel : se.rows - 1, 0);
    list_unlit(se.list, se.focus != ON_LIST);
    ui_mark_all();
}
static void focus(int on) {
    se.focus = on;
    if (se.list) list_unlit(se.list, on != ON_LIST);
    ui_mark_all();
}
static void pick(int tab) {
    se.tab = (tab + TABS) % TABS;
    build();
    list_changed(se.list);
    if (se.rows) list_select(se.list, 0, 0); /* an empty list has no row to select */
    ui_mark_all();
}
/* the answer in: the rows built again, the selection back at the first */
static void answered(void) {
    se.answered = 1;
    build();
    if (se.list) list_changed(se.list);
    if (se.list && se.rows) list_select(se.list, 0, 0);
    ui_mark_all();
}

/* ---- Q2LIB/1's search ---- */
static void ask_end(void) {
    if (se.fd >= 0) ui_unwatch(se.fd), close(se.fd);
    se.fd = -1, se.len = 0;
}
static void take(const char *l) {
    char v[16];
    if (!strcmp(l, "Q2LIB/1 ok")) return;
    if (!strncmp(l, "song ", 5) && api_field(l, "id", v, sizeof v)) {
        hits_t *g = &se.got;
        if (g->n == g->room) g->room = g->room ? g->room * 2 : 64, g->at = realloc(g->at, (size_t)g->room * sizeof *g->at);
        size_t room = strlen(l) + 1; /* a field decoded is never longer than the line */
        hit_t h = { atoi(v), malloc(room), malloc(room), malloc(room) };
        if (!api_field(l, "title", h.title, room)) *h.title = 0;
        if (!api_field(l, "artist", h.artist, room)) *h.artist = 0;
        if (!api_field(l, "album", h.album, room)) *h.album = 0;
        g->at[g->n++] = h;
        return;
    }
    if (strcmp(l, "ok") && strncmp(l, "err", 3)) return;
    ask_end();
    hits_free(&se.hit);
    if (!strcmp(l, "ok")) { /* the new answer in place of the last; an err is none */
        hits_t t = se.hit;
        se.hit = se.got, se.got = t;
        qsort(se.hit.at, (size_t)se.hit.n, sizeof *se.hit.at, by_title);
    } else
        hits_free(&se.got);
    answered();
}
static void readable(void) {
    while (se.fd >= 0) {
        if (se.len == sizeof se.buf - 1) se.len = 0; /* a line past 8 KB: no song line is (its fields are cut by q2libd) */
        ssize_t r = recv(se.fd, se.buf + se.len, sizeof se.buf - 1 - se.len, MSG_DONTWAIT);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
        if (r <= 0) { /* q2libd went away: nothing matches */
            take("err gone");
            return;
        }
        se.len += (size_t)r;
        char *nl;
        while (se.fd >= 0 && (nl = memchr(se.buf, '\n', se.len))) {
            *nl = 0;
            take(se.buf);
            if (se.fd < 0) return;
            se.len -= (size_t)(nl + 1 - se.buf);
            memmove(se.buf, nl + 1, se.len);
        }
    }
}
/* The text asked about, the question before it dropped; none while it is empty */
static void ask(const char *text) {
    ask_end();
    hits_free(&se.got);
    snprintf(se.text, sizeof se.text, "%s", text);
    se.answered = 0;
    if (!*text) {
        hits_free(&se.hit);
        answered();
        return;
    }
    char path[300], enc[STRIP_MAX * 3 + 1], q[STRIP_MAX * 3 + 64];
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(path, sizeof path, "%s/lib.sock", api_dir);
    api_pct(text, enc, sizeof enc);
    int n = snprintf(q, sizeof q, "Q2LIB/1\nsearch %s count=%d\n", enc, ASK);
    int s = api_vamp && strlen(path) < sizeof a.sun_path ? socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0) : -1;
    if (s >= 0) strcpy(a.sun_path, path);
    if (s < 0 || connect(s, (struct sockaddr *)&a, sizeof a) || send(s, q, (size_t)n, MSG_NOSIGNAL) != n) {
        if (s >= 0) close(s);
        take("err none"); /* no library to ask: nothing matches */
        return;
    }
    se.fd = s, ++se.asked;
    ui_watch(s, readable);
}

/* ---- the strip's results (strip_body) ---- */
static void b_changed(const char *text) { ask(text); }
static int b_enter(int how) {
    if (how == 2) return 1; /* a finger: on what it is on (b_event) */
    if (how == 1) return focus(ON_TABS), 1;
    if (se.rows) {
        list_select(se.list, 0, 0);
        return focus(ON_LIST), 1;
    }
    if (se.answered && se.hit.n && *se.text) return focus(ON_TABS), 1; /* matches, none under this tab */
    return 0;
}
static int b_event(const input_t *e) {
    static int finger_tabs; /* the finger came down on the tabs */
    int up = e->type == IN_KEY_UP;
    if (e->type == IN_TOUCH_DOWN || e->type == IN_TOUCH_MOVE || e->type == IN_TOUCH_UP) {
        if (e->type == IN_TOUCH_DOWN) finger_tabs = !se.open && e->y < LIST_Y;
        if (finger_tabs) {
            if (e->type == IN_TOUCH_UP && e->x >= TABS_X && e->x < TABS_X + TABS_W) focus(ON_TABS), pick((e->x - TABS_X) * TABS / TABS_W);
            else if (e->type == IN_TOUCH_DOWN) focus(ON_TABS);
            return STRIP_KEEP;
        }
        if (e->type == IN_TOUCH_DOWN) focus(ON_LIST);
        list_event(se.list, e);
        return STRIP_KEEP;
    }
    if (up && e->value == KEY_UI_PREV && se.focus == ON_LIST) return focus(ON_TEXT), STRIP_TO_STRIP;
    if (se.focus == ON_TABS) {
        int to = e->type == IN_TICK ? se.tab + e->value : se.tab;
        if (e->type == IN_TICK && to < 0) return focus(ON_TEXT), STRIP_TO_FIELD;
        if (e->type == IN_TICK && to < TABS)
            pick(to), ui_click(0);
        else if ((e->type == IN_TICK || (up && e->value == KEY_UI_CENTRE)) && se.rows)
            list_select(se.list, 0, 0), focus(ON_LIST), ui_click(0);
        else if (up && (e->value == KEY_UI_NEXT || e->value == KEY_UI_PREV))
            pick(se.tab + (e->value == KEY_UI_NEXT ? 1 : -1));
        return STRIP_KEEP;
    }
    if (se.focus != ON_LIST) return STRIP_KEEP;
    if (e->type == IN_TICK && e->value < 0 && list_selected(se.list) <= 0) return focus(ON_TABS), ui_click(0), STRIP_KEEP;
    if (up && (e->value == KEY_UI_NEXT || e->value == KEY_UI_PREV || e->value == KEY_UI_PLAY)) return STRIP_KEEP;
    list_event(se.list, e);
    return STRIP_KEEP;
}
static void b_step(int open) {
    if (open && se.focus != ON_TEXT) focus(ON_TEXT); /* the strip opened again (a tap in the text) */
    place(open);
    list_step(se.list);
}
/* the tabs: the track in the raised grey, the picked tab on its own segment, the accent's while the wheel is on them */
static void tabs_draw(void) {
    int inner = TABS_W - 2 * SEG_IN, lit = se.focus == ON_TABS;
    fill_round((rectf_t){ TABS_X, TABS_Y, TABS_W, TABS_H }, SEG_TRACK_R, 0, ui_light ? 0xe5e5ea : tok(TOK_RAISED), 1, 0);
    for (int i = 0; i < TABS; ++i) {
        int sx = TABS_X + SEG_IN + i * inner / TABS, sw = (i + 1) * inner / TABS - i * inner / TABS, on = i == se.tab;
        if (on)
            fill_round((rectf_t){ (float)sx, TABS_Y + SEG_IN, (float)sw, TABS_H - 2 * SEG_IN }, SEG_R, 0,
                       lit ? RGB_ACCENT : ui_light ? 0xffffff : tok(TOK_OFF), 1, 0);
        run_t t;
        run_make(&t, FACE_MEDIUM, TYPE(17), tab_names[i], sw);
        run_draw(&t, sx + (sw - t.w) / 2, TABS_Y + TABS_H / 2.0f - TYPE(17) / 2.0f,
                 on && lit ? 0xffffff : on ? tok(TOK_PRIMARY) : tok(TOK_SECONDARY), 256);
    }
}
static void line_mid(const char *s, int face, int px, float y, uint32_t rgb) {
    run_t t;
    run_make(&t, face, px, s, SCREEN_W - 48);
    run_draw(&t, (SCREEN_W - t.w) / 2, y - px / 2.0f, rgb, 256);
}
static int empty(void) { return se.answered && *se.text && !se.rows; }
static void b_draw(rect_t r, int open) {
    if (!open) tabs_draw();
    list_draw(se.list, r);
    clip_set(r);
    if (empty()) { /* the compact empty state (docs/oled-design.md#empty-and-offline), in the room left */
        float mid = (se.list_y + (open ? STRIP_TOP : SCREEN_H)) / 2.0f;
        line_mid("No Matches", FACE_MEDIUM, TYPE(20), mid - 12, tok(TOK_PRIMARY));
        line_mid("Try fewer letters", FACE_REGULAR, TYPE(15), mid + 14, tok(TOK_SECONDARY));
    }
}
static int b_trace(char *out, size_t room) {
    return snprintf(out, room, "search=%d tab=%d results=%d songs=%d artists=%d albums=%d empty=%d asked=%d", se.focus, se.tab,
                    se.rows, se.songs, se.artists, se.albums, empty(), se.asked);
}
static void b_close(void) {
    ask_end();
    hits_free(&se.hit), hits_free(&se.got);
    if (se.list) list_free(se.list);
    se.list = 0, se.rows = se.songs = se.artists = se.albums = 0, se.text[0] = 0, se.answered = 0;
}

static const strip_body body = { "Search your music", b_changed, b_enter, b_event, b_step, b_draw, b_trace, b_close };

void search_push(void) {
    se.tab = TAB_ALL, se.focus = ON_TEXT, se.list = 0;
    place(1);
    strip_edit(&(strip_opts){ .ret = STRIP_GO, .body = &body });
}

/* Play/Pause held (ui/sidekeys.c, through list_song_hold): the selected result, when it is a song's, held */
int search_song_hold(int go) {
    int i = se.list && se.focus == ON_LIST ? list_selected(se.list) : -1;
    if (i < 0 || i >= se.rows || se.row[i].kind != K_SONG || lib_song_of(se.hit.at[se.row[i].hit].id) < 0) return 0;
    if (go) r_held(0, i);
    return 1;
}

void search_wait(unsigned ms) {
    for (uint64_t end = mono_us() + (uint64_t)ms * 1000u; se.fd >= 0 && mono_us() < end;) {
        struct pollfd p = { se.fd, POLLIN, 0 };
        if (poll(&p, 1, 5) > 0) readable();
    }
}
