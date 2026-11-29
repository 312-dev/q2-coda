/* Up Next on Vamp OS: q2ui's own of today's Up Next (patch/upnext.c, docs/internals.md#queue-menu), opened by Now
 * Playing More's Queue row (page_now.c), over Q2PLAY/1's queue words (docs/platform/playback.md#up-next, q2playd's Up
 * Next in docs/playd.md on feat/vamp-os-base). Its rows are `queue list FROM N`'s places, asked on a connection of
 * their own (ui/libask.c play_ask) at the open and again at each `now` line the watch brings (api_play_nows), as
 * today's takes its rows again once a second, and after each action's answer.
 *
 * The rows, as today's in a list: the playing song first (its place P, `at=`), in the accent and never selected, as
 * today's header; then Playing Next (the K places after it, `next=`) under its heading, whose Clear is today's pill
 * (list.c ROW_PILL: UN_PILL_H tall, ending as the platter does, the heading's one wheel stop, lit alone); then the rest
 * of the queue under "From NAME", the NAME of `queue list`'s from=KIND:NAME (the last play's, which q2ui's lists name
 * through player_play), or "Next in Queue" when it names none, as today's "From <source>" (upnext_paint); under Repeat
 * All (`wrap=1`) the rest goes on with the lap, places 0 to P again (`again=1`, list places T to T+P), as today's
 * plain_upcoming; Repeat One lists no rest, as today's playback_upcoming has none. Each Playing Next song past the
 * first has today's bump arrow at the right (list.c ROW_BUMP). Under Shuffle the places before P are the
 * songs it played, most recent last, and stand above the playing song, the list opening on the first row after it. A
 * song row is the song's cover, its title over its artist, titled from q2ui's library by its id ("Unknown Song" for one
 * the library does not hold), and a song queued by its path (`id=0 path=PATH` in `queue list`: a card app's, playback.md's An
 * app's queue) by its file name without the extension, no artist, no cover, as the library has no row for it.
 *
 * Each action sends exactly one word on a connection of its own, then lists again:
 * - Centre on a song: `queue play POS`; on its ok the page closes onto Now Playing, as today's sheet falls away. An
 *   `err nooutput` leaves the page as it is and toasts nothing: q2playd itself shows "Connect headphones or Bluetooth
 *   to play" (playback.md, any start).
 * - Centre on Clear's pill: `queue clear`, no confirm, as today's Clear.
 * - Play/Pause held on a Playing Next song past the first (sidekeys.c through list_song_hold, upnext_hold), or a tap
 *   on its arrow (within UN_BUMP_ZONE of the right edge, upnext.c un_click's): the bump, `queue move K 0`; its ok
 *   lights the accent edge on Playing Next's first row for UN_FRESH_MS (list.c ROW_EDGE, upnext.c un_bump's). On any
 *   other row the hold is no bump and the release plays or pauses.
 * - Centre on a lap's row, and Remove on one, name its place in the queue, the one `queue play` takes.
 * - Centre or a finger held on a song (not the playing one): `rating ID` asked, then its menu sheet, today's rows for a
 *   payload page's song (patch/nav/hold_menu.c qm_open through qm_song_hold), as the pooled emulator shows them on
 *   today's Up Next: Play Next and Play Last (`queue next 1` or `queue last 1` and the id, toasting "Playing Next" or
 *   "Playing Last", "Queue unchanged" on an err); Add to On-The-Go while [Q2POD] OTG is on; Add to Playlist… (Now
 *   Playing More's picker of the Q2's playlists, Q2LIB/1's `playlist add`); Favorite, or Unfavorite when rating said
 *   liked=1 (`like 1 ID` or `like 0 ID`, toasting "Added to Favorites" or "Removed from Favorites"); Sync Offline for
 *   a server song; Go to Album and Go to Artist (the Library's pages of them); Go to Folder for a card song (Q2LIB/1's
 *   `about ID`, then Folder view of the folder its path is in); Move on a Playing Next song's; Remove from Queue last,
 *   the danger card's row. Add to On-The-Go sends Q2LIB/1 `playlist add otg ID`, toasting today's "Added to
 *   On-The-Go", "Already in On-The-Go" for `err had`, "Could not save playlist" for another err. A server song's row
 *   is Sync Offline or Stop Syncing Offline as its `song ID` line's sync= says (none: no row, as today's), sending
 *   `offline add|remove ID`; its outcome is the library watch's `offline` line (offline_told), an err "Couldn't reach
 *   the app". A song queued by its path, and any row whose word the service's caps do not name, toasts "Not on
 *   VampOS yet". Remove sends `queue remove POS`, its err toasting today's
 *   "Queue unchanged". Move lifts the row onto the raised card (list_lift, as Edit Library's): the wheel carries it
 *   among Playing Next's rows, Centre puts it down and sends `queue move FROM TO` (none when it did not move), Return
 *   puts it back. A finger meanwhile only scrolls the rows (list.c), as no finger drags today's lifted row.
 * Every other err is silent, as today's are; the rows listed again show what the queue holds.
 *
 * The places are asked UN_ASK at a time (playback.md caps N at 500): from P (under Shuffle up to UN_PAST places
 * before it), asked again from there when the answer's P says the guess missed; as the selection comes within
 * UN_NEAR rows of the last one listed, the next UN_ASK are asked and joined on, up to UN_ROWS, today's limit. A list
 * that cannot be asked (play.sock unreachable a moment) leaves the `now` it was for unanswered, and is asked again
 * UN_RETRY_MS later, "Up Next unavailable" toasted once while no rows are shown.
 *
 * The page's draw reads only what its open and step asked. Off Vamp OS (or without queue-list in Q2PLAY/1's caps) More
 * has no Queue row; the page opened anyway (a route, the engine's walk) asks nothing it cannot and lists nothing.
 * ponytail: no pending rows of a card app's session (Q2PLAY/1 lists none), and UN_PAST played songs at most. The hold menu has no gap before Remove from Queue (page_menu.c draws none),
 * and Go to Album, Go to Artist
 * and Go to Folder show even when that page is open beneath (today's leave them out). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "q2ui.h"

#define UN_ROWS 500 /* places kept at most: today's UN_ROWS, Q2PLAY/1's largest N */
#define UN_ASK 100  /* places a `queue list` asks for */
#define UN_NEAR 20  /* the next places asked once the selection is this near the last row */
#define UN_PAST 50  /* played songs listed above the playing one under Shuffle */
#define UN_NAME 64  /* bytes of a path song's file name kept */
#define UN_FROM 160 /* bytes of from='s NAME kept */
#define UN_RETRY_MS 1000  /* a list that could not be asked is asked again this long after */
#define UN_FRESH_MS 700   /* a bumped row's accent edge (upnext.c UN_FRESH_MS) */
#define UN_BUMP_ZONE 64   /* a tap this near the screen's right edge is on a row's arrow (upnext.c UN_BUMP_ZONE) */

#define NOT_YET "Not on VampOS yet" /* ui/main.c ui_demo_page's */

enum { K_PLAYED, K_NOW, K_CLEAR, K_NEXT, K_REST_HEAD, K_REST, K_EMPTY };
/* the hold menu's rows, in today's order (patch/nav/hold_menu.c qm_open for a payload page's song, qm_song_hold) */
enum { HM_NEXT, HM_LAST, HM_OTG, HM_PLAYLIST, HM_FAV, HM_OFFLINE, HM_ALBUM, HM_ARTIST, HM_FOLDER, HM_MOVE, HM_REMOVE,
       HM_KINDS };

static struct {
    ui_list *list;
    int open, asking, again, append, guessed; /* guessed: the answer's P said the FROM missed once already */
    int lo, n, at, total, next, wrap;        /* list places lo to lo+n-1 listed; at=, total=, next=, wrap= */
    char source[UN_FROM];                    /* from='s NAME, decoded: "" names nothing */
    char heading[UN_FROM + 8];               /* the rest's heading, "From NAME" or "Next in Queue" */
    int tap_x;                               /* a finger's lift being handled: its x, else -1 */
    uint64_t fresh_until;                    /* a bump's accent edge on Playing Next's first row until then; 0 none */
    int id[UN_ROWS];
    char name[UN_ROWS][UN_NAME]; /* a place whose id is 0 (a song queued by its path): its file name, no extension */
    int ask_from;
    unsigned nows;                           /* api_play_nows when last asked */
    uint64_t retry_at;                       /* an ask that could not be sent: the next not before then */
    int failed;                              /* ... and it toasted once already */
    int rows, kind[UN_ROWS + 4], place[UN_ROWS + 4];
    int lifted, lift_from, lift_ids[UN_ROWS]; /* the carried row's Playing Next place when lifted; the ids then */
    int menu_place, menu_id, menu_liked;      /* the place the hold menu was opened on, its song, rating's liked= */
    int menu_asking;                          /* its rating (or song line) asked, the menu not yet up */
    int menu_sync;                            /* a server song's sync= (Q2LIB/1 `song ID`): 0, 1, -1 no row */
    int menu_kind[HM_KINDS];
    menu_t menu, lists;
    menu_row menu_rows[HM_KINDS], to[1 + Q2LISTS_MAX];
    char menu_title[160], menu_line[330], now_sub[330];
} un;
/* the answer being read: kept apart until its ok, so a failed one leaves the rows */
static struct {
    int at, total, next, wrap, n, from;
    int id[UN_ROWS];
    char name[UN_ROWS][UN_NAME];
    char src[UN_FROM];
} got;

static int first_place(void) { return now_get()->shuffle == 1 ? (un.at > UN_PAST ? un.at - UN_PAST : 0) : un.at; }
/* the list's places: the queue's, then with wrap=1 Repeat All's lap, places 0 to at= once more (list places total= on) */
static int list_end(void) { return un.total + (un.wrap ? un.at + 1 : 0); }
/* a list place's place in the queue, the one the queue's words take: a lap's row is the place it plays again */
static int real_place(int p) { return p >= un.total ? p - un.total : p; }

/* the list's rows from the places: played, the playing song, Playing Next's heading and songs, the rest */
static void lay_out(void) {
    int k = 0, end = un.lo + un.n, repeat_one = now_get()->repeat == 1;
#define ROW(KIND, PLACE) (un.kind[k] = (KIND), un.place[k++] = (PLACE))
    if (!un.total) {
        ROW(K_EMPTY, -1);
        un.rows = k;
        return;
    }
    for (int p = un.lo; p < un.at && p < end; ++p) ROW(K_PLAYED, p);
    if (un.at >= un.lo && un.at < end) ROW(K_NOW, un.at);
    if (un.next > 0) ROW(K_CLEAR, -1);
    for (int p = un.at + 1; p <= un.at + un.next && p < end; ++p)
        if (p >= un.lo) ROW(K_NEXT, p);
    if (!repeat_one && un.at + un.next + 1 < end) { /* the rest, and Repeat All's lap after it, under one heading */
        ROW(K_REST_HEAD, -1);
        for (int p = un.at + un.next + 1 > un.lo ? un.at + un.next + 1 : un.lo; p < end; ++p) ROW(K_REST, p);
    }
#undef ROW
    un.rows = k;
}
/* a path song's file name at place p, "" for any other */
static const char *place_name(int p) { return p >= un.lo && p < un.lo + un.n ? un.name[p - un.lo] : ""; }
static int place_id(int p) { return p >= un.lo && p < un.lo + un.n ? un.id[p - un.lo] : 0; }
static int row_of_place(int p) {
    for (int i = 0; i < un.rows; ++i)
        if (un.place[i] == p && un.kind[i] != K_CLEAR && un.kind[i] != K_REST_HEAD) return i;
    return -1;
}

/* ---- the listing ---- */
static void ask(int from, int n, int append);
static int listed(void *ctx, const char *l) {
    (void)ctx;
    char v[16];
    if (l && !strncmp(l, "queue ", 6)) {
        char src[UN_FROM + 20], *colon;
        got.at = api_field(l, "at", v, sizeof v) ? atoi(v) : 0;
        got.total = api_field(l, "total", v, sizeof v) ? atoi(v) : 0;
        got.next = api_field(l, "next", v, sizeof v) ? atoi(v) : 0;
        got.wrap = api_field(l, "wrap", v, sizeof v) && !strcmp(v, "1"); /* an older q2playd's head has none: no lap */
        /* from=KIND:NAME, the last play's: NAME alone is said; an older head's none, a bare from=, names nothing */
        *got.src = 0;
        if (api_field(l, "from", src, sizeof src) && (colon = strchr(src, ':')))
            snprintf(got.src, sizeof got.src, "%s", colon + 1);
        return 0;
    }
    if (l && !strncmp(l, "song ", 5)) {
        /* a lap's row (`again=1`) says its place in the queue; its list place is past the queue's end */
        int again = api_field(l, "again", v, sizeof v) && !strcmp(v, "1");
        int pos = api_field(l, "pos", v, sizeof v) ? atoi(v) + (again ? got.total : 0) : -1, i = pos - got.from;
        if (i >= 0 && i < UN_ROWS && i == got.n) {
            char path[1024];
            *got.name[got.n] = 0;
            got.id[got.n] = api_field(l, "id", v, sizeof v) ? atoi(v) : 0;
            if (!got.id[got.n] && api_field(l, "path", path, sizeof path)) { /* `id=0 path=PATH` (playback.md, An app's queue) */
                char *slash = strrchr(path, '/'), *dot;
                snprintf(got.name[got.n], UN_NAME, "%s", slash ? slash + 1 : path);
                if ((dot = strrchr(got.name[got.n], '.')) && dot > got.name[got.n]) *dot = 0;
            }
            ++got.n;
        }
        return 0;
    }
    int append = un.append;
    un.asking = 0;
    if (!un.open) return 1; /* the page has gone */
    if (un.lifted) { /* a row is carried: its places stay until it is put down or back, which lists again */
        un.again = 0;
        return 1;
    }
    if (!l || strcmp(l, "ok")) {
        if (!un.rows) notice_toast("Up Next unavailable");
        if (un.again) un.again = 0, ask(un.ask_from, un.n > UN_ASK ? un.n : UN_ASK, 0);
        return 1;
    }
    if (append && got.at == un.at && got.total == un.total && got.next == un.next && got.wrap == un.wrap &&
        got.from == un.lo + un.n) {
        int room = UN_ROWS - un.n, take = got.n < room ? got.n : room;
        memcpy(un.id + un.n, got.id, (size_t)take * sizeof *got.id);
        memcpy(un.name + un.n, got.name, (size_t)take * sizeof *got.name);
        un.n += take;
    } else {
        un.at = got.at, un.total = got.total, un.next = got.next, un.wrap = got.wrap;
        snprintf(un.source, sizeof un.source, "%s", got.src);
        int want = first_place();
        if (!append && want != got.from && !un.guessed && got.total) { /* the guess of P missed: from where it is */
            un.guessed = 1;
            ask(want, un.n > UN_ASK ? un.n : UN_ASK, 0);
            return 1;
        }
        un.lo = got.from, un.n = got.n;
        memcpy(un.id, got.id, (size_t)got.n * sizeof *got.id);
        memcpy(un.name, got.name, (size_t)got.n * sizeof *got.name);
    }
    un.guessed = 0;
    int was = un.list ? list_selected(un.list) : -1, first = !un.rows;
    lay_out();
    if (un.list && !un.lifted) {
        list_changed(un.list);
        list_rows_changed();
        int sel = was;
        if (first) { /* opened on the first row after the playing song (today's header at the top) */
            int now = row_of_place(un.at);
            sel = now >= 0 && now + 1 < un.rows ? now + 1 : 0;
        }
#define STILL(i) (un.kind[i] == K_NOW || un.kind[i] == K_REST_HEAD) /* no stop: the next row on, else back */
        while (sel >= 0 && sel < un.rows && STILL(sel)) ++sel;
        if (sel >= un.rows)
            for (sel = un.rows - 1; sel > 0 && STILL(sel);) --sel;
#undef STILL
        if (sel >= 0 && sel != was) list_select(un.list, sel, 0);
    }
    if (un.again) un.again = 0, ask(first_place(), un.n > UN_ASK ? un.n : UN_ASK, 0);
    return 1;
}
static void ask(int from, int n, int append) {
    char cmd[40];
    if (un.asking) {
        if (!append) un.again = 1;
        return;
    }
    if (n > UN_ROWS) n = UN_ROWS;
    if (from < 0) from = 0;
    snprintf(cmd, sizeof cmd, "queue list %d %d", from, n);
    got.n = 0, got.from = from, got.at = got.total = got.next = got.wrap = 0, *got.src = 0;
    unsigned nows = api_play_nows();
    un.append = append, un.ask_from = from;
    if (!api_play_has("queue-list") || play_ask(cmd, listed, 0)) {
        /* not sent (play.sock unreachable a moment): the `now` it was for stays unanswered, so a step asks again
         * UN_RETRY_MS on, the toast once */
        un.retry_at = ui_time() + (uint64_t)UN_RETRY_MS * 1000u;
        if (!un.rows && !un.failed) notice_toast("Up Next unavailable");
        un.failed = 1;
        return;
    }
    un.nows = nows, un.asking = 1, un.failed = 0;
}
static void relist(void) { ask(first_place(), un.n > UN_ASK ? un.n : UN_ASK, 0); }

/* ---- the actions: one word each, then the rows again ---- */
enum { ACT_PLAY, ACT_CLEAR, ACT_MOVE, ACT_REMOVE, ACT_BUMP }; /* ACT_BUMP: queue move K 0, its ok lighting the edge */
static int acted(void *ctx, const char *l) {
    int what = (int)(long)ctx;
    if (!un.open) return 1;
    if (what == ACT_PLAY && l && !strcmp(l, "ok")) {
        if (!strcmp(ui_top_name(), "upnext")) ui_pop(); /* the song plays: back on Now Playing, as today's sheet falls */
        return 1;
    }
    if (what == ACT_REMOVE && (!l || strcmp(l, "ok"))) notice_toast("Queue unchanged"); /* upnext.c un_remove */
    if (what == ACT_BUMP && l && !strcmp(l, "ok")) /* the bumped song, now Playing Next's first, edged a moment */
        un.fresh_until = ui_time() + (uint64_t)UN_FRESH_MS * 1000u;
    /* err nooutput: q2playd shows its own toast; every other err is silent, as today's */
    relist();
    return 1;
}
static void act(int what, const char *word, int a, int b) {
    char cmd[48];
    if (what == ACT_CLEAR) snprintf(cmd, sizeof cmd, "%s", word);
    else if (what == ACT_MOVE || what == ACT_BUMP) snprintf(cmd, sizeof cmd, "%s %d %d", word, a, b);
    else snprintf(cmd, sizeof cmd, "%s %d", word, a);
    static const char *const caps[] = { "queue-play", "queue-clear", "queue-move", "queue-remove", "queue-move" };
    if (!api_play_has(caps[what]) || play_ask(cmd, acted, (void *)(long)what)) relist();
}

/* ---- the rows ---- */
static int u_count(void *ctx) {
    (void)ctx;
    return un.rows;
}
static void u_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    int k = un.kind[i];
    if (k == K_EMPTY) {
        out->title = "No Songs Up Next", out->flags = ROW_GREY;
        return;
    }
    if (k == K_CLEAR) {
        out->title = "Playing Next", out->value = "Clear", out->flags = ROW_PILL;
        return;
    }
    if (k == K_REST_HEAD) { /* upnext.c upnext_paint's "From <source>", today's "Next in Queue" with none */
        snprintf(un.heading, sizeof un.heading, *un.source ? "From %s" : "Next in Queue", un.source);
        out->title = un.heading, out->flags = ROW_HEADER;
        return;
    }
    int id = un.lifted && k == K_NEXT ? un.lift_ids[un.place[i] - un.at - 1] : place_id(un.place[i]);
    int song = id > 0 ? lib_song_of(id) : -1;
    if (k == K_NOW) { /* the playing song, as now says it: today's header, never selected */
        const ui_now *n = now_get();
        snprintf(un.now_sub, sizeof un.now_sub, *n->album ? "%s \xc2\xb7 %s" : "%s", n->artist, n->album);
        out->title = *n->title ? n->title : song >= 0 ? lib_title(song) : "Unknown Song";
        out->sub = un.now_sub, out->art = now_cover(), out->flags = ROW_PLAYING | ROW_STILL;
        return;
    }
    /* ponytail: a path song carried by a lift (Move) shows its place's name, not its own, until the listing after the move */
    out->title = song >= 0 ? lib_title(song) : !id && *place_name(un.place[i]) ? place_name(un.place[i]) : "Unknown Song";
    out->sub = song >= 0 ? lib_artist(song) : "";
    if (k == K_NEXT && !un.lifted && un.place[i] > un.at + 1 && api_play_has("queue-move")) out->flags |= ROW_BUMP;
    if (k == K_NEXT && un.place[i] == un.at + 1 && un.fresh_until) out->flags |= ROW_EDGE;
    if (song >= 0) {
        unsigned key = art_key(lib_artist(song), lib_album(song));
        out->art = art_cover(&key, 1);
    }
}
static void u_chosen(void *ctx, int i) {
    (void)ctx;
    if (un.lifted) { /* put down where it was carried */
        int to = un.place[i] - un.at - 1;
        list_lift(un.list, 0);
        un.lifted = 0;
        for (int p = 0; p < un.next; ++p) /* shown where it was put until the listing after the word says so */
            if (un.at + 1 + p >= un.lo && un.at + 1 + p < un.lo + un.n) un.id[un.at + 1 + p - un.lo] = un.lift_ids[p];
        if (to != un.lift_from) act(ACT_MOVE, "queue move", un.lift_from, to);
        else list_rows_changed(), relist();
        return;
    }
    int k = un.kind[i];
    if (k == K_NEXT && un.tap_x >= SCREEN_W - UN_BUMP_ZONE && un.place[i] > un.at + 1 && api_play_has("queue-move"))
        act(ACT_BUMP, "queue move", un.place[i] - un.at - 1, 0); /* a tap on its arrow: the bump, as upnext.c un_click */
    else if (k == K_CLEAR) act(ACT_CLEAR, "queue clear", 0, 0);
    else if (k == K_PLAYED || k == K_NEXT || k == K_REST) act(ACT_PLAY, "queue play", real_place(un.place[i]), 0);
}
static void lift(void) {
    int i = row_of_place(un.menu_place);
    if (i < 0 || un.kind[i] != K_NEXT) return;
    for (int p = 0; p < un.next; ++p) un.lift_ids[p] = place_id(un.at + 1 + p);
    un.lift_from = un.menu_place - un.at - 1, un.lifted = 1;
    list_select(un.list, i, 0);
    list_lift(un.list, 1);
}
/* ---- the hold menu's own words: each answer told, then the rows again where the queue changed ---- */
static int enqueued(void *ctx, const char *l) { /* Play Next (ctx 1) or Play Last: today's toasts (qm_run) */
    int next = (int)(long)ctx;
    if (!un.open) return 1;
    notice_toast(l && !strcmp(l, "ok") ? (next ? "Playing Next" : "Playing Last") : "Queue unchanged");
    relist();
    return 1;
}
static int liked_said(void *ctx, const char *l) { /* Favorite (ctx 1) or Unfavorite: today's toasts; an err is silent */
    if (l && !strcmp(l, "ok")) notice_toast(ctx ? "Added to Favorites" : "Removed from Favorites");
    return 1;
}
static int about_said(void *ctx, const char *l) { /* Go to Folder: Folder view of the folder about's path= is in */
    char path[1024];
    (void)ctx;
    if (!un.open || !l || strncmp(l, "about ", 6) || !api_field(l, "path", path, sizeof path)) return 1;
    char *slash = strrchr(path, '/');
    if (slash && slash > path) *slash = 0, folder_push(path, FOLDER_CARD);
    return 1;
}
static void list_picked(void *ctx, int i) {
    (void)ctx;
    q2lists_add(i - 1, un.menu_id); /* New Playlist first */
}
static void lists_ready(int ok) { /* Add to Playlist…'s picker, as Now Playing More's (page_now.c) */
    if (!ok) {
        notice_toast("Could not save playlist");
        return;
    }
    int k = 0;
    un.to[k++] = (menu_row){ "New Playlist", "menu_plus" };
    for (int i = 0; i < q2lists_count(); ++i) un.to[k++] = (menu_row){ q2lists_name(i), 0 };
    un.lists = (menu_t){ un.menu_title, un.menu_line, un.menu.cover, un.to, k, list_picked, 0, 0, 0 };
    menu_push(&un.lists);
}
/* Add to On-The-Go's answer: today's toasts (patch/nav/hold_menu.c QA_OTG) */
static int otg_said(void *ctx, const char *l) {
    (void)ctx;
    notice_toast(l && !strcmp(l, "added otg") ? "Added to On-The-Go"
                 : l && !strcmp(l, "err had") ? "Already in On-The-Go"
                                              : "Could not save playlist");
    return 1;
}
/* Sync Offline's ask: its ok says the app was asked, the outcome comes on the library's watch (offline_told); an err is
 * today's "Couldn't reach the app" (patch/offline.c) */
static int offline_said(void *ctx, const char *l) {
    (void)ctx;
    if (!l || strcmp(l, "ok")) notice_toast("Couldn't reach the app");
    return 1;
}
/* A Q2LIB/1 watch's `offline id=ID app=APP state=answered|noanswer|unreachable [text=T]` (library.md's Sync Offline,
 * api.c lib_line), the outcome of an offline request q2ui made: today's toasts (patch/addon.c offline_read): the app's
 * own words, "<name> didn't answer", "Couldn't reach the app" */
void offline_told(const char *line) {
    char state[16], text[200], app[32], name[64];
    if (!api_field(line, "state", state, sizeof state)) return;
    if (!strcmp(state, "answered") && api_field(line, "text", text, sizeof text) && *text)
        notice_toast(text);
    else if (!strcmp(state, "noanswer")) {
        if (!api_field(line, "app", app, sizeof app) || !card_app_name(app, name, sizeof name))
            snprintf(name, sizeof name, "%s", *app ? app : "The app");
        snprintf(text, sizeof text, "%s didn't answer", name);
        notice_toast(text);
    } else if (!strcmp(state, "unreachable"))
        notice_toast("Couldn't reach the app");
}
static void menu_picked(void *ctx, int i) {
    (void)ctx;
    char cmd[48];
    int id = un.menu_id, song = id > 0 ? lib_song_of(id) : -1, kind = un.menu_kind[i];
    if (kind == HM_NEXT || kind == HM_LAST) {
        /* playback.md: queue next|last N, then the N ids a line each */
        snprintf(cmd, sizeof cmd, "queue %s 1\n%d", kind == HM_NEXT ? "next" : "last", id);
        if (!api_play_has("queue")) notice_toast(NOT_YET);
        else if (play_ask(cmd, enqueued, (void *)(long)(kind == HM_NEXT))) notice_toast("Queue unchanged");
    } else if (kind == HM_PLAYLIST) {
        if (!lib_has("playlist-add")) notice_toast(NOT_YET);
        else if (q2lists_ask(lists_ready)) notice_toast("Could not save playlist");
    } else if (kind == HM_FAV) {
        int on = un.menu_liked != 1;
        snprintf(cmd, sizeof cmd, "like %d %d", on, id);
        if (!api_play_has("like")) notice_toast(NOT_YET);
        else play_ask(cmd, liked_said, (void *)(long)on);
    } else if (kind == HM_ALBUM || kind == HM_ARTIST) {
        int g = song >= 0 ? lib_group_of(kind == HM_ALBUM ? LIB_ALBUM : LIB_ARTIST, song) : -1;
        if (g >= 0) group_songs_push(kind == HM_ALBUM ? LIB_ALBUM : LIB_ARTIST, g);
    } else if (kind == HM_FOLDER) {
        snprintf(cmd, sizeof cmd, "about %d", id);
        if (!lib_has("about") || !lib_has("folder")) notice_toast(NOT_YET);
        else lib_ask(cmd, about_said, 0);
    } else if (kind == HM_MOVE)
        lift();
    else if (kind == HM_REMOVE)
        act(ACT_REMOVE, "queue remove", real_place(un.menu_place), 0);
    else if (kind == HM_OTG && id > 0 && lib_has("playlist-otg")) { /* library.md: playlist add otg ID */
        snprintf(cmd, sizeof cmd, "playlist add otg %d", id);
        if (lib_ask(cmd, otg_said, 0)) notice_toast("Could not save playlist");
    } else if (kind == HM_OFFLINE && un.menu_sync >= 0) { /* library.md: offline add|remove ID, its outcome a watch line */
        snprintf(cmd, sizeof cmd, "offline %s %d", un.menu_sync ? "remove" : "add", id);
        if (lib_ask(cmd, offline_said, 0)) notice_toast("Couldn't reach the app");
    } else /* a song queued by its path (no id), or a Q2LIB/1 without the word */
        notice_toast(NOT_YET);
}
static void menu_rowed(void *ctx, int i, ui_row *out) {
    (void)ctx;
    if (un.menu_kind[i] == HM_REMOVE) out->flags |= ROW_DANGER; /* today's red Remove, on the danger card's platter */
}
/* The song's menu at un.menu_place, its rows today's for that kind of song (qm_open): Add to On-The-Go while On-The-Go
 * is on ([Q2POD] OTG, today's Library switch, on unless set off), Favorite or Unfavorite as rating said, Sync Offline
 * for a server song, Go to Album and Go to Artist where q2ui's Library has them, Go to Folder for a card song, Move for
 * Playing Next's, Remove from Queue last */
static void menu_open(void) {
    int n = 0, id = un.menu_id, song = id > 0 ? lib_song_of(id) : -1, p = un.menu_place;
    int next = p > un.at && p <= un.at + un.next;
#define HM(K, TITLE, ICON) (un.menu_kind[n] = (K), un.menu_rows[n++] = (menu_row){ TITLE, ICON })
    HM(HM_NEXT, "Play Next", "menu_arrow-bend-down-right");
    HM(HM_LAST, "Play Last", "menu_queue");
    if (config_int("Q2POD", "OTG", 1)) HM(HM_OTG, "Add to On-The-Go", "menu_sneaker-move");
    HM(HM_PLAYLIST, "Add to Playlist\xe2\x80\xa6", "menu_list-plus");
    if (un.menu_liked == 1) HM(HM_FAV, "Unfavorite", "menu_heart-fill");
    else HM(HM_FAV, "Favorite", "menu_heart");
    if (id >= LIB_SERVER_ID && (un.menu_sync >= 0 || !lib_has("offline"))) /* sync= said, or no word: NOT_YET */
        HM(HM_OFFLINE, un.menu_sync == 1 ? "Stop Syncing Offline" : "Sync Offline", "menu_cloud-arrow-down");
    if (song >= 0 && lib_group_of(LIB_ALBUM, song) >= 0) HM(HM_ALBUM, "Go to Album", "menu_vinyl-record");
    if (song >= 0 && lib_group_of(LIB_ARTIST, song) >= 0) HM(HM_ARTIST, "Go to Artist", "menu_microphone-stage");
    if (id > 0 && id < LIB_SERVER_ID) HM(HM_FOLDER, "Go to Folder", "menu_folder");
    if (next && api_play_has("queue-move")) HM(HM_MOVE, "Move", "menu_grip");
    if (api_play_has("queue-remove")) HM(HM_REMOVE, "Remove from Queue", "menu_trash");
#undef HM
    snprintf(un.menu_title, sizeof un.menu_title, "%s", song >= 0 ? lib_title(song) : "Unknown Song");
    const char *artist = song >= 0 ? lib_artist(song) : "", *album = song >= 0 ? lib_album(song) : "";
    snprintf(un.menu_line, sizeof un.menu_line, *album ? "%s \xc2\xb7 %s" : "%s", artist, album);
    unsigned key = song >= 0 ? art_key(artist, album) : 0;
    un.menu = (menu_t){ un.menu_title, un.menu_line, song >= 0 ? art_cover(&key, 1) : 0, un.menu_rows, n, menu_picked,
                        0, menu_rowed, 0 };
    menu_push(&un.menu);
}
/* a server song's `song ID` answer, its one line (library.md: no ok after it) or an err: its sync= says Sync Offline
 * (0) or Stop Syncing Offline (1), none no row; then the menu */
static int song_said(void *ctx, const char *l) {
    char v[8];
    (void)ctx;
    if (l && !strncmp(l, "song ", 5))
        un.menu_sync = api_field(l, "sync", v, sizeof v) && (*v == '0' || *v == '1') && !v[1] ? *v - '0' : -1;
    un.menu_asking = 0;
    if (un.open && !un.lifted && !strcmp(ui_top_name(), "upnext")) menu_open();
    return 1;
}
/* rating ID's one line: its liked= says Favorite or Unfavorite; then a server song's line, then the menu */
static int rated(void *ctx, const char *l) {
    char v[8], cmd[32];
    (void)ctx;
    un.menu_asking = 0;
    un.menu_liked = l && !strncmp(l, "rating ", 7) && api_field(l, "liked", v, sizeof v) ? atoi(v) : -1;
    snprintf(cmd, sizeof cmd, "song %d", un.menu_id);
    if (un.menu_id >= LIB_SERVER_ID && lib_has("offline") && !lib_ask(cmd, song_said, 0)) {
        un.menu_asking = 1;
        return 1;
    }
    if (un.open && !un.lifted && !strcmp(ui_top_name(), "upnext")) menu_open();
    return 1;
}
/* Centre or a finger held on a song (not the playing one): its menu, once rating has said whether it is liked */
static void u_held(void *ctx, int i) {
    (void)ctx;
    char cmd[32];
    int k = un.kind[i];
    if (un.lifted || un.menu_asking || (k != K_PLAYED && k != K_NEXT && k != K_REST)) return;
    un.menu_place = un.place[i], un.menu_id = place_id(un.place[i]), un.menu_liked = -1, un.menu_sync = -1;
    snprintf(cmd, sizeof cmd, "rating %d", un.menu_id);
    if (un.menu_id > 0 && api_play_has("rating") && !play_ask(cmd, rated, 0)) un.menu_asking = 1;
    else rated(0, 0); /* no rating to ask: a server song's line still, then the menu */
}
/* the carried row a row on, among Playing Next's alone */
static void carry(int dir) {
    int a = list_selected(un.list), b = a + dir;
    if (b < 0 || b >= un.rows || un.kind[b] != K_NEXT) return;
    int pa = un.place[a] - un.at - 1, pb = un.place[b] - un.at - 1, t = un.lift_ids[pa];
    un.lift_ids[pa] = un.lift_ids[pb], un.lift_ids[pb] = t;
    list_moved_row(un.list, a, b);
    ui_click(0);
}

/* Play/Pause held on the selected row (sidekeys.c, through list.c list_song_hold): a Playing Next song past the first
 * is bumped to its top; 1 when the hold was the row's (with go, the word sent) */
int upnext_hold(int go) {
    if (!un.open || !un.list || un.lifted || strcmp(ui_top_name(), "upnext")) return 0;
    int i = list_selected(un.list);
    if (i < 0 || i >= un.rows || un.kind[i] != K_NEXT || un.place[i] == un.at + 1 || !api_play_has("queue-move")) return 0;
    if (go) act(ACT_BUMP, "queue move", un.place[i] - un.at - 1, 0);
    return 1;
}

static void *u_open(void *arg) {
    (void)arg;
    un.open = 1, un.rows = un.n = un.lo = un.total = un.at = un.next = un.wrap = 0, *un.source = 0;
    un.tap_x = -1, un.fresh_until = 0, un.retry_at = 0, un.failed = 0;
    un.asking = un.again = un.guessed = un.lifted = un.menu_asking = 0;
    ui_source src = { .count = u_count, .row = u_row, .chosen = u_chosen, .held = u_held, .row_h = 52 };
    un.list = list_new(&src);
    if (api_vamp && api_play_has("queue-list")) ask(0, UN_ASK, 0); /* the first guess of P: the queue's start */
    ui_mark_all();
    return &un;
}
static void u_event(void *st, const input_t *e) {
    (void)st;
    if (un.lifted && e->type == IN_TICK) {
        carry(e->value > 0 ? 1 : -1);
        return;
    }
    if (e->type == IN_KEY_UP && e->value == KEY_UI_RETURN) {
        if (!un.lifted) {
            ui_pop();
            return;
        }
        int at = list_selected(un.list), from = row_of_place(un.at + 1 + un.lift_from); /* put back */
        list_lift(un.list, 0);
        un.lifted = 0;
        if (from >= 0 && at != from) list_moved_row(un.list, at, from);
        list_rows_changed();
        relist();
        return;
    }
    un.tap_x = e->type == IN_TOUCH_UP ? e->x : -1; /* u_chosen, from this lift's tap */
    list_event(un.list, e);
    un.tap_x = -1;
}
static void u_step(void *st) {
    (void)st;
    if (!un.lifted && api_play_nows() != un.nows && api_play_has("queue-list")) { /* a watch's `now`: they moved */
        if (ui_time() >= un.retry_at) relist();
        else ui_wake_ms((unsigned)((un.retry_at - ui_time()) / 1000u) + 1); /* a failed ask's retry, due then */
    }
    if (un.fresh_until && ui_time() >= un.fresh_until) un.fresh_until = 0, list_rows_changed(); /* the edge's moment over */
    else if (un.fresh_until) ui_wake_ms((unsigned)((un.fresh_until - ui_time()) / 1000u) + 1);
    int sel = list_selected(un.list);
    if (!un.asking && !un.lifted && un.n && un.n < UN_ROWS && un.lo + un.n < list_end() && sel >= un.rows - UN_NEAR)
        ask(un.lo + un.n, UN_ASK, 1);
    list_step(un.list);
}
static void u_draw(void *st, rect_t r) {
    (void)st;
    list_draw(un.list, r);
}
static void u_close(void *st) {
    (void)st;
    list_free(un.list);
    un.list = 0, un.open = 0, un.rows = 0;
}
static void u_shown(void *st) {
    (void)st;
    ui_mark_all();
}
/* its trace for a script: the list's, then the first 30 rows with a bump arrow (bump=, a bit a row) and the row with
 * the accent edge (edge=, -1 none) */
static int u_trace(void *st, char *out, size_t room) {
    (void)st;
    int n = list_trace(out, room), bump = 0, edge = -1;
    for (int i = 0; i < un.rows && i < 30; ++i) {
        ui_row r = { 0 };
        u_row(0, i, &r);
        bump |= (r.flags & ROW_BUMP ? 1 : 0) << i;
        if (r.flags & ROW_EDGE) edge = i;
    }
    return n + snprintf(out + n, n < (int)room ? room - (size_t)n : 0, " bump=%d edge=%d", bump, edge);
}
static const ui_page page_upnext = { "upnext", u_open, u_event, u_step, u_draw, u_close, u_shown, 0, 0, u_trace };

void upnext_push(void) { ui_push(&page_upnext, 0); }
