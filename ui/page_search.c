/* Search on Vamp OS (docs/ipod.md#search): q2ui's own of today's payload's (patch/search_strip.c), Home's Search row
 * where Vamp OS has no demo to open it. A text entry types the query on the page's first line (ui/entry.c, its
 * Search form); this file keeps what matches under it, asked of Q2LIB/1 on lib.sock (docs/platform/library.md,
 * docs/libd.md#search) as each character goes in: `search TEXT`, then `artists name=TEXT`, then `albums name=TEXT`,
 * each a page of ASK at a time to its end, on a connection of its own read as it comes (ui_watch), so the loop never
 * waits on q2libd. A new text closes the connection asking for the old, so no answer for older text lands; while the
 * new answer is on its way the last one stays.
 *
 * The results, as ss_filter lists them (ASCII case aside, none while the text is empty): the songs whose title,
 * artist or album holds the text, in the Library's title order as `search` sends them; then the artists (a song's own
 * artist) and the albums whose name holds it, one row a name, A to Z as `artists name=` and `albums name=` send them.
 * All lists the first GROUP of each; a group's own tab all of it. A song's row has its artist inline after the title,
 * an artist's "Artist", an album's "Album" and its artist (its first song's). Nothing matching: No Matches, and "Try
 * fewer letters" under it, between the results' top and their foot.
 *
 * A server song whose `song` line ends `away=1` (it cannot play now, today's greyed row, catalogue.c
 * catalogue_unavailable) is dimmed, still selectable; Centre on it toasts "Not available offline" and plays nothing,
 * as today's catalogue_load, and Centre on another song leaves the dimmed ones out of the queue, as today's offline
 * queue does (catalogue.c cat_offline). An artist or album row whose `artist` or `album` line ends ` away=1` (none
 * of its songs can play now: today's catalogue_artist_unavailable, catalogue_album_unavailable) is dimmed the same,
 * and Centre still opens its songs, as today's.
 *
 * The wheel (ss_submit, search_strip_key): the return key or Play/Pause hands it to the results (to the tabs while
 * the tab picked lists none, the query line when nothing matches). On the results it moves their bar; Centre plays a
 * song with the song results as the queue from it and opens Now Playing, opens an artist's songs or an album's
 * tracks (the Library's own pages); Centre held, or Play/Pause held, on a song opens its hold menu. A turn up from the
 * first result lands on the tabs (All, Songs, Artists, Albums, shown while the keyboard is shut), where the wheel moves
 * between them, each picked as it is reached, Next and Previous pick the next and the one before, and a turn down
 * past Albums or Centre goes back to the results; a turn up past All goes to the query line. Previous on the results
 * opens the keyboard again. The tab picked stays while the text changes.
 *
 * ponytail: today's All lists its artists and albums in the order their songs come; here they are the first GROUP of
 * the A to Z lists, as docs/libd.md#search reads All ("the first 32 of each, a page of these"). A dimmed row has no
 * offline mark at its right (today's catalogue_mark_paint): ui_row has no such mark yet. */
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
#define ASK 500  /* a page asked for, Q2LIB/1's most */
/* Where the results are (search_strip.c's sheet plus the 58 px status row): under the query line from BODY_Y; under
 * the tabs, a 30 px segmented control from x 16 to 359 on TABS_Y, from LIST_Y while the keyboard is shut; in the
 * room the entry gives while it shows (entry_room: to the keyboard's top, or inside a ring), else to the screen's foot */
#define BODY_Y 98
#define TABS_X 16
#define TABS_Y 99
#define TABS_W (SCREEN_W - 2 * TABS_X)
#define TABS_H 30
#define LIST_Y 130
/* the segments (slider_page.c SEG_*): the track's corners, the picked one 2 px in with its own, its words Inter
 * Medium 17 */
#define SEG_IN 2
#define SEG_TRACK_R 9
#define SEG_R 8

enum { K_SONG, K_ARTIST, K_ALBUM, KINDS };
enum { TAB_ALL, TAB_SONGS, TAB_ARTISTS, TAB_ALBUMS, TABS };
enum { ON_TEXT, ON_TABS, ON_LIST }; /* what has the wheel: the keyboard or the query line (entry.c's), the tabs, the results */
static const char *const tab_names[TABS] = { "All", "Songs", "Artists", "Albums" };
/* each kind's question and the line that answers it (library.md's `search`, `artists name=`, `albums name=`) */
static const char *const ask_word[KINDS] = { "search ", "artists name=", "albums name=" };
static const char *const line_word[KINDS] = { "song ", "artist ", "album " };

typedef struct {
    int id, away; /* a song's id, an album's first song; its line's away=1 */
    char *name, *artist, *album; /* a song's title, artist and album; an artist's or album's name, an album's artist */
} hit_t;
typedef struct {
    int kind, hit; /* K_*, and its place in that kind's hits */
} res_t;
typedef struct {
    hit_t *at;
    int n, room;
} hits_t;

static struct {
    char text[ENTRY_MAX + 1];     /* the text the results are for */
    char enc[ENTRY_MAX * 3 + 1];  /* ... percent-encoded, as asked */
    hits_t hit[KINDS], got[KINDS]; /* the answer, each kind's; the answer coming */
    res_t *row;
    int rows, row_room, songs, artists, albums;
    int *ids;          /* the queue Centre plays: the song rows' ids less the dimmed */
    int answered, tab, focus, open, list_y, kb_top, box_x;
    ui_list *list;
    int fd; /* the question asked, -1 none */
    int kind, from, paged; /* the kind being asked, its page's first row, and the lines of that page */
    char buf[8192];
    size_t len;
    int asked; /* questions sent */
    char detail[200];
} se = { .fd = -1 };

static void hits_free(hits_t *h) {
    for (int k = 0; k < KINDS; ++k) {
        for (int i = 0; i < h[k].n; ++i) free(h[k].at[i].name), free(h[k].at[i].artist), free(h[k].at[i].album);
        h[k].n = 0;
    }
}
static int any_hit(void) { return se.hit[K_SONG].n || se.hit[K_ARTIST].n || se.hit[K_ALBUM].n; }
static const hit_t *hit_of(const res_t *r) { return &se.hit[r->kind].at[r->hit]; }
static void push(int kind, int hit) {
    if (se.rows == se.row_room) {
        se.row_room = se.row_room ? se.row_room * 2 : 64;
        se.row = realloc(se.row, (size_t)se.row_room * sizeof *se.row);
        se.ids = realloc(se.ids, (size_t)se.row_room * sizeof *se.ids);
    }
    se.row[se.rows++] = (res_t){ kind, hit };
}

/* The tab's rows from the answer (the module's comment): each kind's in the order the service sent it. */
static void build(void) {
    int all = se.tab == TAB_ALL, *count[KINDS] = { &se.songs, &se.artists, &se.albums };
    se.rows = 0;
    for (int k = 0; k < KINDS; ++k) {
        int n = all || se.tab == TAB_SONGS + k ? se.hit[k].n : 0;
        if (all && n > GROUP) n = GROUP;
        for (int i = 0; i < n; ++i) push(k, i);
        *count[k] = n;
    }
}

/* ---- the results' list ---- */
static int r_count(void *ctx) { return (void)ctx, se.rows; }
static void r_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    const res_t *r = &se.row[i];
    const hit_t *h = hit_of(r);
    out->title = h->name;
    out->flags = h->away ? ROW_DIM : 0;
    if (r->kind == K_SONG)
        out->detail = h->artist;
    else if (r->kind == K_ARTIST)
        out->detail = "Artist";
    else {
        snprintf(se.detail, sizeof se.detail, *h->artist ? "Album \xc2\xb7 %s" : "Album", h->artist);
        out->detail = se.detail;
    }
}
/* the Library's artist or album group of that name, case aside (lib.c groups them so), -1 with none */
static int group_named(int kind, const char *name) {
    for (int g = 0, n = lib_groups(kind); g < n; ++g)
        if (!strcasecmp(lib_group_name(kind, g), name)) return g;
    return -1;
}
static void r_chosen(void *ctx, int i) {
    (void)ctx;
    const res_t *r = &se.row[i];
    if (r->kind == K_SONG) { /* the song rows lead the list: i is its place among them */
        if (hit_of(r)->away) {
            notice_toast("Not available offline");
            return;
        }
        int n = 0, at = 0;
        for (int k = 0; k < se.songs; ++k) {
            if (k == i) at = n;
            if (!se.hit[K_SONG].at[k].away) se.ids[n++] = se.hit[K_SONG].at[k].id;
        }
        if (!player_play(se.ids, n, at, 0, "search", "Search")) ui_push(&page_now, 0);
        return;
    }
    int kind = r->kind == K_ARTIST ? LIB_ARTIST : LIB_ALBUM, g = group_named(kind, hit_of(r)->name);
    if (g >= 0)
        group_songs_push(kind, g);
    else
        notice_toast(kind == LIB_ARTIST ? "Artist not found" : "Album not found");
}
static void r_held(void *ctx, int i) {
    (void)ctx;
    int song = se.row[i].kind == K_SONG ? lib_song_of(hit_of(&se.row[i])->id) : -1;
    if (song >= 0) song_menu(song);
}
static int r_song(void *ctx, int i) { return (void)ctx, se.row[i].kind == K_SONG ? hit_of(&se.row[i])->id : 0; }

/* The list laid out in the room the entry gives (the keyboard shown: its box; shut: under the tabs to the screen's
 * foot), the selection kept; made again when its place changes. */
static void place(const entry_room *room) {
    int open = room->open, y = open ? room->box.y : LIST_Y, kb_top = open ? room->box.y + room->box.h : 0;
    rect_t box = open ? room->box : (rect_t){ 0, y, SCREEN_W, SCREEN_H - y };
    if (se.list && y == se.list_y && kb_top == se.kb_top && box.x == se.box_x) return;
    int sel = se.list ? list_selected(se.list) : 0;
    if (se.list) list_free(se.list);
    ui_source src = { .count = r_count, .row = r_row, .chosen = r_chosen, .held = r_held, .song = r_song,
                      .box = box, .fade_to = kb_top };
    se.list = list_new(&src);
    se.list_y = y, se.open = open, se.kb_top = kb_top, se.box_x = box.x;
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

/* ---- Q2LIB/1's search, artists name= and albums name= ---- */
static void ask_end(void) {
    if (se.fd >= 0) ui_unwatch(se.fd), close(se.fd);
    se.fd = -1, se.len = 0;
}
/* the page of se.kind from se.from asked on the connection; 0 sent */
static int ask_page(void) {
    char q[ENTRY_MAX * 3 + 80], from[24] = "";
    if (se.from) snprintf(from, sizeof from, " from=%d", se.from);
    int n = snprintf(q, sizeof q, "%s%s%s count=%d\n", ask_word[se.kind], se.enc, from, ASK);
    se.paged = 0;
    return send(se.fd, q, (size_t)n, MSG_NOSIGNAL) == n ? 0 : -1;
}
static char *field(const char *l, const char *key, size_t room) {
    char *v = malloc(room);
    if (!api_field(l, key, v, room)) *v = 0;
    return v;
}
static void take(const char *l) {
    char v[16];
    if (!strcmp(l, "Q2LIB/1 ok")) return;
    if (!strncmp(l, line_word[se.kind], strlen(line_word[se.kind]))) {
        hits_t *g = &se.got[se.kind];
        if (g->n == g->room) g->room = g->room ? g->room * 2 : 64, g->at = realloc(g->at, (size_t)g->room * sizeof *g->at);
        size_t room = strlen(l) + 1; /* a field decoded is never longer than the line */
        hit_t h = { 0 };
        h.away = api_field(l, "away", v, sizeof v) && !strcmp(v, "1"); /* library.md: a song, artist or album line's */
        if (se.kind == K_SONG) {
            h.id = api_field(l, "id", v, sizeof v) ? atoi(v) : 0;
            h.name = field(l, "title", room), h.artist = field(l, "artist", room), h.album = field(l, "album", room);
        } else {
            h.id = se.kind == K_ALBUM && api_field(l, "first", v, sizeof v) ? atoi(v) : 0;
            h.name = field(l, "name", room), h.album = strdup("");
            h.artist = se.kind == K_ALBUM ? field(l, "artist", room) : strdup("");
        }
        g->at[g->n++] = h;
        ++se.paged;
        return;
    }
    int ok = !strcmp(l, "ok");
    if (!ok && strncmp(l, "err", 3)) return;
    /* an err is none of this kind (a Q2LIB/1 without name= answers its artists and albums err argument; caps cannot
     * tell), but the songs' err, or the service gone, is no answer at all: nothing matches */
    int none = !ok && (se.kind == K_SONG || !strcmp(l, "err gone"));
    if (ok && se.paged == ASK)
        se.from += ASK; /* a whole page: there may be more */
    else
        ++se.kind, se.from = 0;
    if (!none && se.kind < KINDS && !ask_page()) return;
    if (!none && se.kind < KINDS) none = 1; /* the next could not be asked */
    ask_end();
    hits_free(se.hit);
    if (!none) /* the new answer in place of the last */
        for (int k = 0; k < KINDS; ++k) {
            hits_t t = se.hit[k];
            se.hit[k] = se.got[k], se.got[k] = t;
        }
    else
        hits_free(se.got);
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
    hits_free(se.got);
    snprintf(se.text, sizeof se.text, "%s", text);
    se.answered = 0;
    if (!*text) {
        hits_free(se.hit);
        answered();
        return;
    }
    char path[300];
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(path, sizeof path, "%s/lib.sock", api_dir);
    api_pct(text, se.enc, sizeof se.enc);
    se.kind = K_SONG, se.from = 0;
    int s = api_vamp && strlen(path) < sizeof a.sun_path ? socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0) : -1;
    if (s >= 0) strcpy(a.sun_path, path);
    static const char hello[] = "Q2LIB/1\n";
    if (s < 0 || connect(s, (struct sockaddr *)&a, sizeof a) ||
        send(s, hello, sizeof hello - 1, MSG_NOSIGNAL) != (ssize_t)(sizeof hello - 1) || (se.fd = s, ask_page())) {
        if (s >= 0) close(s);
        se.fd = -1;
        se.kind = K_SONG, take("err none"); /* no library to ask: nothing matches */
        return;
    }
    ++se.asked;
    ui_watch(s, readable);
}

/* ---- the entry's results (entry_body) ---- */
static void b_changed(const char *text) { ask(text); }
static int b_enter(int how) {
    if (how == 2) return 1; /* a finger: on what it is on (b_event) */
    if (how == 1) return focus(ON_TABS), 1;
    if (se.rows) {
        list_select(se.list, 0, 0);
        return focus(ON_LIST), 1;
    }
    if (se.answered && any_hit() && *se.text) return focus(ON_TABS), 1; /* matches, none under this tab */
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
            return ENTRY_KEEP;
        }
        if (e->type == IN_TOUCH_DOWN) focus(ON_LIST);
        list_event(se.list, e);
        return ENTRY_KEEP;
    }
    if (up && e->value == KEY_UI_PREV && se.focus == ON_LIST) return focus(ON_TEXT), ENTRY_TO_KEYS;
    if (se.focus == ON_TABS) {
        int to = e->type == IN_TICK ? se.tab + e->value : se.tab;
        if (e->type == IN_TICK && to < 0) return focus(ON_TEXT), ENTRY_TO_FIELD;
        if (e->type == IN_TICK && to < TABS)
            pick(to), ui_click(0);
        else if ((e->type == IN_TICK || (up && e->value == KEY_UI_CENTRE)) && se.rows)
            list_select(se.list, 0, 0), focus(ON_LIST), ui_click(0);
        else if (up && (e->value == KEY_UI_NEXT || e->value == KEY_UI_PREV))
            pick(se.tab + (e->value == KEY_UI_NEXT ? 1 : -1));
        return ENTRY_KEEP;
    }
    if (se.focus != ON_LIST) return ENTRY_KEEP;
    if (e->type == IN_TICK && e->value < 0 && list_selected(se.list) <= 0) return focus(ON_TABS), ui_click(0), ENTRY_KEEP;
    if (up && (e->value == KEY_UI_NEXT || e->value == KEY_UI_PREV || e->value == KEY_UI_PLAY)) return ENTRY_KEEP;
    list_event(se.list, e);
    return ENTRY_KEEP;
}
static void b_step(const entry_room *room) {
    if (room->open && se.focus != ON_TEXT) focus(ON_TEXT); /* the keyboard opened again (a tap in the text) */
    place(room);
    list_step(se.list);
}
/* A segmented control (slider_page.c segments_paint): the track in the raised grey, the open segment on its own
 * raised one, the accent's while lit (the wheel is on them); Search's tabs and the EQ's (page_eq.c) */
void segments_draw(int x, int y, int w, int h, const char *const *names, int n, int open, int lit) {
    int inner = w - 2 * SEG_IN;
    fill_round((rectf_t){ (float)x, (float)y, (float)w, (float)h }, SEG_TRACK_R, 0, ui_light ? 0xe5e5ea : tok(TOK_RAISED), 1, 0);
    for (int i = 0; i < n; ++i) {
        int sx = x + SEG_IN + i * inner / n, sw = (i + 1) * inner / n - i * inner / n, on = i == open;
        if (on)
            fill_round((rectf_t){ (float)sx, (float)(y + SEG_IN), (float)sw, (float)(h - 2 * SEG_IN) }, SEG_R, 0,
                       lit ? RGB_ACCENT : ui_light ? 0xffffff : tok(TOK_OFF), 1, 0);
        run_t t;
        run_make(&t, FACE_MEDIUM, TYPE(17), names[i], sw);
        run_draw(&t, sx + (sw - t.w) / 2, y + h / 2.0f - TYPE(17) / 2.0f,
                 on && lit ? 0xffffff : on ? tok(TOK_PRIMARY) : tok(TOK_SECONDARY), 256);
    }
}
/* the tabs, lit while the wheel is on them */
static void tabs_draw(void) { segments_draw(TABS_X, TABS_Y, TABS_W, TABS_H, tab_names, TABS, se.tab, se.focus == ON_TABS); }
static void line_mid(const char *s, int face, int px, float y, uint32_t rgb) {
    run_t t;
    run_make(&t, face, px, s, SCREEN_W - 48);
    run_draw(&t, (SCREEN_W - t.w) / 2, y - px / 2.0f, rgb, 256);
}
static int empty(void) { return se.answered && *se.text && !se.rows; }
static void b_draw(rect_t r, const entry_room *room) {
    int kb_top = room->open ? room->box.y + room->box.h : 0;
    if (!room->open) tabs_draw();
    list_draw(se.list, r);
    clip_set(r);
    if (empty()) { /* the compact empty state (docs/oled-design.md#empty-and-offline), in the room left */
        float mid = (se.list_y + (kb_top ? kb_top : SCREEN_H)) / 2.0f;
        line_mid("No Matches", FACE_MEDIUM, TYPE(20), mid - 12, tok(TOK_PRIMARY));
        line_mid("Try fewer letters", FACE_REGULAR, TYPE(15), mid + 14, tok(TOK_SECONDARY));
    }
}
/* its trace for a script; dim: the dimmed rows of the first 30, a bit a row (page_mostplayed.c's) */
static int b_trace(char *out, size_t room) {
    int dim = 0;
    for (int i = 0; i < se.rows && i < 30; ++i) dim |= hit_of(&se.row[i])->away << i;
    return snprintf(out, room, "search=%d tab=%d results=%d songs=%d artists=%d albums=%d empty=%d asked=%d dim=%d", se.focus,
                    se.tab, se.rows, se.songs, se.artists, se.albums, empty(), se.asked, dim);
}
static void b_close(void) {
    ask_end();
    hits_free(se.hit), hits_free(se.got);
    if (se.list) list_free(se.list);
    se.list = 0, se.rows = se.songs = se.artists = se.albums = 0, se.text[0] = 0, se.answered = 0;
}

static const entry_body body = { "Search your music", b_changed, b_enter, b_event, b_step, b_draw, b_trace, b_close };

void search_push(void) {
    se.tab = TAB_ALL, se.focus = ON_TEXT, se.list = 0;
    entry_room room;
    entry_search_room(&room); /* until the entry's first step says where */
    place(&room);
    entry_open(&(entry_opts){ .mode = ENTRY_SEARCH, .ret = ENTRY_GO, .body = &body });
}

/* Play/Pause held (ui/sidekeys.c, through list_song_hold): the selected result, when it is a song's, held */
int search_song_hold(int go) {
    int i = se.list && se.focus == ON_LIST ? list_selected(se.list) : -1;
    if (i < 0 || i >= se.rows || se.row[i].kind != K_SONG || lib_song_of(hit_of(&se.row[i])->id) < 0) return 0;
    if (go) r_held(0, i);
    return 1;
}

void search_wait(unsigned ms) {
    for (uint64_t end = mono_us() + (uint64_t)ms * 1000u; se.fd >= 0 && mono_us() < end;) {
        struct pollfd p = { se.fd, POLLIN, 0 };
        if (poll(&p, 1, 5) > 0) readable();
    }
}
