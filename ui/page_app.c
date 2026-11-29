/* A card app's page on Vamp OS, drawn by q2ui from the app's Q2SPOT/1 replies (ui/q2spot.c; docs/ui-rewrite.md
 * #card-app-pages), as today's patch/addon.c draws it through demo. Today's behaviour is the model wherever this
 * page has it; what is not built yet is listed at the end.
 *
 * A level is an op and its arguments and the reply to them; each is a page of its own on q2ui's stack, so it slides
 * in and Return slides it off. A press that opens a level asks first, with the loading wait over the page pressed
 * (ui/wait.c), and the level opens once the answer is there: its rows, or its error page. Return during the wait
 * gives it up and the page stays as it was. The first level is the op `menu` with no arguments, asked the same way
 * over the page the app was opened from (app_push). Back waits on nothing: the level under comes back at once as it
 * was left, and is asked again behind the scenes; a reply the same as the one shown (its fields hashed) changes
 * nothing and draws nothing.
 *
 * Rows, from a reply's six fields (docs/librespot.md, Rows): the title, and the subtitle as the second line of a
 * two-line row when any row of the level has one (inferred: today mixes 32 and 52 px rows in one list, which
 * ui/list.c's one row height per list does not; ponytail, until list.c takes a height a row).
 *  - list, sort: a chevron; Centre opens the level `uri` with `context` as its argument, the row's title its title.
 *    A level's op is cut to 15 bytes and its arguments are 400 bytes at most, an argument past them sending nothing,
 *    as today's level holds them (APP_OP, TAIL_MAX), so each request is today's byte for byte.
 *  - action, needslib: Centre sends `uri` with `context`, unless an action is out already (a toggle pressed twice
 *    would undo itself); the row reads "Working…" from BUSY_MS on, its second line or else its title. The reply's
 *    message is a toast, or with none a failed one says the app's error; then the level is asked again in place, the
 *    wait over it. An `ok` answer to `stop` means the app ended, and its levels close.
 *  - info: selectable, Centre does nothing. A level of info rows alone and no cursor (an empty artist's "No albums")
 *    is the empty note (wait.c), its first info row's title the line and subtitle the hint, as addon.c empty_view.
 *  - local: a card path, refused (greyed, never opened) when q2spot_card_path says it is not on the card.
 *  - a cursor (any message but `refresh`, `sections`, which are not built): a trailing More… row, which opens the
 *    level's op with its arguments before the cursor and the cursor last, titled as the level.
 * The error page (a reply whose status is not `ok`, none in Q2SPOT_WAIT_MS, a malformed one, or no socket): Retry,
 * which asks the level again in place under the wait, and Cancel, which leaves as Return does; the note under them
 * (the reply's message, or "NAME isn't running" with no socket, else "NAME didn't answer"), in the empty note's form
 * (inferred: today puts it in the page's title, which OLED does not draw).
 *
 * Not built here (docs/ui-rewrite.md#card-app-pages, steps 3 on): the open from Streaming (Q2NET/1's wake, Q2PKG/1's
 * `start` and `front`, the start's socket wait and Stop NAME), refresh, pages and sections, progress, search and field
 * on the strip, the QR page, a local row's play, page windows, the hold menu, covers, the status and artist views.
 * Those rows are drawn with their title and subtitle; Centre on a search, field, remote, page or card local row
 * toasts NOT_YET, on any other does nothing. q2ui names no `uicaps` to q2pkgd while none is pinned. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "q2ui.h"

#define APP_DEPTH 6         /* levels open at once: patch/addon.c ADDON_DEPTH */
#define BUSY_MS 400         /* an action unanswered this long shows Working… (addon.c BUSY_MS) */
#define APP_OP 16      /* a level's op, cut to 15 bytes, and its arguments' room: patch/addon.c lv_t op[16], args[400], */
#define TAIL_MAX 400   /* so what is sent is today's byte for byte; an argument past it sends nothing, as today's put */
#define APP_TITLE 256
#define APP_NOTE 184
#define ROW_H 32
#define ROW_H2 52
#define LIST_TOP 58         /* docs/oled-design.md#spacing: the list's first row */
#define NOT_YET "Not on VampOS yet"
#define WORKING "Working\xe2\x80\xa6"
#define MORE "More\xe2\x80\xa6"
/* the open (app_open): today's waits (patch/smart_wifi.c SMART_CONNECT_MS, patch/addon.c ADDON_START_MS and its 500 ms
 * look again) and the link held while the page is open, a minute at a time (docs/ui-rewrite.md#card-app-pages) */
#define NET_WAIT_MS 15000
#define START_MS 10000
#define START_POLL_MS 500
#define HOLD_S 60
#define CONNECTING "Connecting to Wi-Fi\xe2\x80\xa6"

enum { A_NONE, A_PUSH, A_RELOAD, A_QUIET, A_ACTION };
enum { L_READY, L_ERROR, L_EMPTY };

struct level;
struct app {
    char id[28], name[48];
    int levels;        /* level pages open */
    q2spot_ask *ask;   /* the one ask out, 0 none */
    int kind;          /* A_*: what it is for */
    struct level *at;  /* the level it asks for (A_RELOAD, A_QUIET), is an action of, or opens a level over (A_PUSH) */
    int row, busy;     /* A_ACTION: its row, and whether it reads Working… */
    uint64_t sent;
    char aop[APP_OP];
    char op[APP_OP], title[APP_TITLE]; /* A_PUSH: the level to open */
    char *tail;
    size_t base;
    /* opened by app_open: put in front (`front -` as it goes); no socket before start_until is looked for again at
     * retry_at (its ask's kind and level kept meanwhile); the link held again at hold_at */
    int fronted;
    int gone;    /* Q2PKG/1's watch said it stopped (app_status): nothing to hold the link for, nothing for Retry to stop */
    int restart; /* Retry's `stop ID` is out: `front ID` goes once it answers (app_stopped) */
    uint64_t start_until, retry_at, hold_at;
};
static struct app *live; /* the app app_open opened, while it has a level or its first is being asked for */
struct level {
    struct app *app;
    char op[APP_OP], title[APP_TITLE], note[APP_NOTE];
    char *tail; /* its arguments, q2spot_put's, TAIL_MAX; base: those before a More…'s cursor */
    size_t base;
    int state, nosock; /* nosock: its error is no socket */
    q2spot_reply rep; /* L_READY's and L_EMPTY's; rep.buf owned */
    uint32_t hash;
    int empty_row;    /* L_EMPTY: the info row whose words are the note */
    ui_list *list;
    int row_h;
};
static void ask(struct app *a, int kind, struct level *at, const char *op, const char *tail);

static void app_free(struct app *a) {
    if (a == live) live = 0;
    if (a->fronted) api_pkg_front("-"); /* none in front: q2pkgd stops the app unless it may run on (packages.md) */
    free(a->tail);
    free(a);
}

/* ---- a level's rows ---- */
static int more(const struct level *l) { return l->state == L_READY && *l->rep.cursor; }
static int l_count(void *ctx) {
    struct level *l = ctx;
    return l->state == L_ERROR ? 2 : l->state == L_EMPTY ? 0 : l->rep.n + more(l);
}
static int opens(const q2spot_row *r) {
    size_t n = strlen(r->uri);
    return !strcmp(r->kind, "list") || !strcmp(r->kind, "sort") || !strcmp(r->kind, "remote") ||
           (!strcmp(r->kind, "local") && n && r->uri[n - 1] == '/');
}
static void l_row(void *ctx, int i, ui_row *out) {
    struct level *l = ctx;
    struct app *a = l->app;
    if (l->state == L_ERROR) {
        out->title = i ? "Cancel" : "Retry";
        return;
    }
    if (i >= l->rep.n) {
        out->title = MORE;
        return;
    }
    const q2spot_row *r = &l->rep.row[i];
    out->title = r->title;
    if (l->row_h == ROW_H2 && *r->sub) out->sub = r->sub;
    if (opens(r)) out->flags |= ROW_CHEVRON;
    if (!strcmp(r->kind, "local") && !q2spot_card_path(r->uri)) out->flags |= ROW_GREY;
    if (a->kind == A_ACTION && a->at == l && a->row == i && a->busy) {
        if (out->sub)
            out->sub = WORKING;
        else
            out->title = WORKING;
    }
}
static void l_chosen(void *ctx, int i);

static uint32_t rep_hash(const q2spot_reply *r) {
    uint32_t h = 0;
    const char *head[3] = { r->status, r->message, r->cursor };
    for (int k = 0; k < 3; ++k) h = h * 31 + q2spot_hash(head[k], strlen(head[k]) + 1);
    for (int i = 0; i < r->n; ++i) {
        const char *f[6] = { r->row[i].kind, r->row[i].uri, r->row[i].title, r->row[i].sub, r->row[i].context, r->row[i].position };
        for (int k = 0; k < 6; ++k) h = h * 31 + q2spot_hash(f[k], strlen(f[k]) + 1);
    }
    return h * 31 + (uint32_t)r->n;
}
/* addon.c empty_view: info rows alone (not an artist's "about"), and no cursor */
static int empty_info(const q2spot_reply *r) {
    int info = -1;
    if (*r->cursor) return -1;
    for (int i = 0; i < r->n; ++i) {
        if (strcmp(r->row[i].kind, "info") || !strcmp(r->row[i].uri, "about")) return -1;
        if (info < 0) info = i;
    }
    return info;
}

/* The level's list made again from its state, its selection kept (clamped) */
static void l_layout(struct level *l, int sel) {
    int h = ROW_H;
    for (int i = 0; l->state == L_READY && i < l->rep.n; ++i)
        if (*l->rep.row[i].sub) h = ROW_H2;
    ui_source src = { .count = l_count, .row = l_row, .chosen = l_chosen, .ctx = l, .row_h = h };
    if (l->list && h == l->row_h) {
        list_changed(l->list);
    } else {
        if (l->list) list_free(l->list);
        l->row_h = h;
        l->list = list_new(&src);
    }
    int n = l_count(l);
    list_select(l->list, sel < n ? sel : n ? n - 1 : 0, 0);
    ui_mark_all();
}
/* r (or none: how) taken as the level's state */
static void l_take(struct level *l, int how, q2spot_reply *r) {
    struct app *a = l->app;
    free(l->rep.buf);
    memset(&l->rep, 0, sizeof l->rep);
    if (how == Q2SPOT_OK && !strcmp(r->status, "ok")) {
        l->rep = *r, l->hash = rep_hash(r);
        l->empty_row = empty_info(r);
        l->state = l->empty_row >= 0 ? L_EMPTY : L_READY;
        return;
    }
    l->state = L_ERROR, l->hash = 0, l->nosock = how == Q2SPOT_NOSOCK;
    if (how == Q2SPOT_OK && *r->message)
        snprintf(l->note, sizeof l->note, "%s", r->message);
    else
        snprintf(l->note, sizeof l->note, how == Q2SPOT_NOSOCK ? "%s isn't running" : "%s didn't answer", a->name);
    if (r) free(r->buf);
}

/* ---- the asks ---- */
static void push_cancel(void);
static struct app *waiting; /* the app whose ask the loading wait is over (the wait has one cancel) */
static void wait_for(struct app *a) {
    waiting = a;
    wait_begin(0, push_cancel);
}
static void wait_done(struct app *a) {
    if (waiting == a) waiting = 0, wait_end();
}

struct opening {
    struct app *app;
    int how;
    q2spot_reply *r;
};
static void done(void *ctx, int how, q2spot_reply *r) {
    struct app *a = ctx;
    int kind = a->kind;
    struct level *l = a->at;
    a->ask = 0, a->kind = A_NONE, a->at = 0;
    /* no socket while the app starts: the same ask again in START_POLL_MS, the wait kept (addon.c got's K_WAIT) */
    if (how == Q2SPOT_NOSOCK && ui_time() < a->start_until && ((kind == A_PUSH && !a->levels) || kind == A_RELOAD)) {
        a->kind = kind, a->at = l, a->retry_at = ui_time() + START_POLL_MS * 1000ull;
        return;
    }
    wait_done(a);
    if (kind == A_PUSH) {
        struct opening o = { a, how, r };
        if (a->levels < APP_DEPTH && ui_depth() < 15)
            ui_push(&page_app, &o);
        else if (r)
            free(r->buf);
        if (!a->levels) app_free(a); /* nothing opened: no level holds it */
        return;
    }
    if (kind == A_ACTION) {
        int busy = a->busy;
        a->busy = 0;
        if (busy) list_reload(l->list);
        char why[96];
        snprintf(why, sizeof why, how == Q2SPOT_NOSOCK ? "%s isn't running" : "%s didn't answer", a->name);
        int ok = how == Q2SPOT_OK && !strcmp(r->status, "ok");
        if (how == Q2SPOT_OK && *r->message)
            notice_toast(r->message);
        else if (!ok)
            notice_toast(why);
        if (r) free(r->buf);
        if (ok && !strcmp(a->aop, "stop")) { /* the app ended: its levels leave (addon.c got) */
            for (int k = a->levels; k > 0 && !strcmp(ui_top_name(), "app"); --k) ui_pop();
            return;
        }
        wait_for(a);
        ask(a, A_RELOAD, l, l->op, l->tail); /* the level as the action left it, in place */
        return;
    }
    /* A_RELOAD, A_QUIET: the level's own reply; the same as shown changes nothing, draws nothing */
    if (how == Q2SPOT_OK && !strcmp(r->status, "ok") && l->state != L_ERROR && rep_hash(r) == l->hash) {
        free(r->buf);
        return;
    }
    int sel = list_selected(l->list);
    l_take(l, how, r);
    l_layout(l, l->state == L_ERROR ? 0 : sel);
}
static void ask(struct app *a, int kind, struct level *at, const char *op, const char *tail) {
    a->kind = kind, a->at = at, a->sent = ui_time();
    q2spot_ask *k = q2spot_send(a->id, op, tail, done, a);
    if (k) a->ask = k; /* else done was told already, and may have asked again */
}
static void push_cancel(void) { /* the wait given up: what it asked for is dropped, the page as it was */
    struct app *a = waiting;
    waiting = 0;
    if (!a) return;
    q2spot_cancel(a->ask);
    a->ask = 0, a->kind = A_NONE, a->at = 0, a->retry_at = 0, a->restart = 0;
    if (!a->levels) app_free(a);
}
/* a level op with tail asked over the top page, titled title once it opens */
static void ask_level(struct app *a, struct level *from, const char *op, const char *tail, size_t base, const char *title) {
    if (a->kind != A_NONE) return;
    if (!a->tail && !(a->tail = calloc(1, TAIL_MAX))) return;
    snprintf(a->op, sizeof a->op, "%s", op);
    snprintf(a->title, sizeof a->title, "%s", title);
    memcpy(a->tail, tail, strlen(tail) + 1);
    a->base = base;
    wait_for(a);
    ask(a, A_PUSH, from, a->op, a->tail);
}

static void l_chosen(void *ctx, int i) {
    struct level *l = ctx;
    struct app *a = l->app;
    if (l->state == L_ERROR) {
        if (i == 1) {
            ui_pop(); /* Cancel, as Return */
        } else if (a->kind == A_NONE) {
            /* an app opened in front whose first level found no socket: stopped, then put in front again once the stop
             * has answered (today's app_stop(restart) and launch), and looked for as at the open; a q2pkgd that takes no
             * `stop` is asked `front ID` alone */
            if (a->fronted && l->nosock && a->levels == 1) {
                wait_for(a);
                if (!a->gone && !api_pkg_stop(a->id)) {
                    a->restart = 1, a->at = l;
                    return;
                }
                api_pkg_front(a->id), a->start_until = ui_time() + START_MS * 1000ull;
            } else
                wait_for(a);
            ask(a, A_RELOAD, l, l->op, l->tail);
        }
        return;
    }
    if (l->state != L_READY || i < 0 || i > l->rep.n) return;
    char tail[TAIL_MAX];
    if (i == l->rep.n) { /* More…: the level's op, its arguments before the cursor, the cursor last */
        memcpy(tail, l->tail, l->base), tail[l->base] = 0;
        if (q2spot_put(tail, sizeof tail, l->rep.cursor)) ask_level(a, l, l->op, tail, l->base, l->title);
        return;
    }
    const q2spot_row *r = &l->rep.row[i];
    *tail = 0;
    if (!strcmp(r->kind, "list") || !strcmp(r->kind, "sort")) {
        if (!*r->context || q2spot_put(tail, sizeof tail, r->context)) ask_level(a, l, r->uri, tail, strlen(tail), r->title);
    } else if (!strcmp(r->kind, "action") || !strcmp(r->kind, "needslib")) {
        if (a->kind != A_NONE || (*r->context && !q2spot_put(tail, sizeof tail, r->context))) return;
        snprintf(a->aop, sizeof a->aop, "%s", r->uri);
        a->row = i, a->busy = 0;
        ask(a, A_ACTION, l, r->uri, tail);
    } else if (!strcmp(r->kind, "local")) {
        if (!q2spot_card_path(r->uri)) return;
        size_t n = strlen(r->uri);
        if (n && r->uri[n - 1] == '/') app_local_open(a->id, r->uri, !strcmp(r->context, "album"));
        else app_local_play(a->id, r->uri, !strcmp(r->context, "album"));
    } else if (!strcmp(r->kind, "search") || !strcmp(r->kind, "field") || !strcmp(r->kind, "remote") ||
               !strcmp(r->kind, "page"))
        notice_toast(NOT_YET);
}

/* ---- the level's page ---- */
static void *l_open(void *arg) {
    const struct opening *o = arg;
    struct app *a = o->app;
    struct level *l = calloc(1, sizeof *l);
    char *tail = l ? calloc(1, TAIL_MAX) : 0;
    if (!l || !tail) { /* no room: an empty error page that frees what it can */
        free(l), free(tail);
        if (o->r) free(o->r->buf);
        return 0;
    }
    ++a->levels;
    l->app = a, l->tail = tail;
    snprintf(l->op, sizeof l->op, "%s", a->op);
    snprintf(l->title, sizeof l->title, "%s", a->title);
    memcpy(l->tail, a->tail, strlen(a->tail) + 1);
    l->base = a->base;
    l_take(l, o->how, o->r);
    l_layout(l, 0);
    return l;
}
static void l_close(void *st) {
    struct level *l = st;
    if (!l) return;
    struct app *a = l->app;
    if (a->kind != A_NONE && a->at == l) { /* its ask, or one waiting to be asked again */
        q2spot_cancel(a->ask);
        wait_done(a);
        a->ask = 0, a->kind = A_NONE, a->at = 0, a->retry_at = 0;
    }
    if (l->list) list_free(l->list);
    free(l->rep.buf), free(l->tail), free(l);
    if (!--a->levels && a->kind == A_NONE) app_free(a);
}
static void l_event(void *st, const input_t *e) {
    struct level *l = st;
    if (!l) {
        if (e->type == IN_KEY_UP && e->value == KEY_UI_RETURN) ui_pop();
        return;
    }
    if (e->type == IN_KEY_UP && e->value == KEY_UI_RETURN) {
        ui_pop(); /* an action or a reload of this level out: l_close drops it */
        return;
    }
    list_event(l->list, e);
}
static void l_step(void *st) {
    struct level *l = st;
    if (!l) return;
    struct app *a = l->app;
    if (a->kind == A_ACTION && a->at == l && !a->busy) {
        uint64_t ms = (ui_time() - a->sent) / 1000u;
        if (ms >= BUSY_MS)
            a->busy = 1, list_reload(l->list);
        else
            ui_wake_ms((unsigned)(BUSY_MS - ms));
    }
    list_step(l->list);
}
static void l_draw(void *st, rect_t r) {
    struct level *l = st;
    if (!l) {
        fill(r, tok(TOK_CANVAS));
        return;
    }
    list_draw(l->list, r);
    if (l->state == L_ERROR)
        empty_note_draw(r, LIST_TOP + 2 * ROW_H, l->note, 0);
    else if (l->state == L_EMPTY)
        empty_note_draw(r, 0, l->rep.row[l->empty_row].title, l->rep.row[l->empty_row].sub);
}
static void l_shown(void *st) { /* back on top: shown as left, and asked again behind the scenes */
    struct level *l = st;
    ui_mark_all();
    if (l && l->app->kind == A_NONE) ask(l->app, A_QUIET, l, l->op, l->tail);
}
static int l_trace(void *st, char *out, size_t room) {
    struct level *l = st;
    int n = list_trace(out, room);
    if (l && n >= 0 && (size_t)n < room) {
        char note[sizeof l->note * 3];
        api_pct(l->state == L_ERROR ? l->note : "", note, sizeof note);
        n += snprintf(out + n, room - (size_t)n, " app_state=%s app_levels=%d app_ask=%d app_busy=%d wait=%d app_note=%s",
                      l->state == L_ERROR ? "error" : l->state == L_EMPTY ? "empty" : "ready", l->app->levels, l->app->kind,
                      l->app->busy, wait_on(), note);
    }
    return n;
}
const ui_page page_app = { "app", l_open, l_event, l_step, l_draw, l_close, l_shown, 0, 0, l_trace };

int app_push(const char *id, const char *op, const char *tail, const char *title) {
    struct app *a = calloc(1, sizeof *a);
    char *room = a ? calloc(1, TAIL_MAX) : 0;
    if (!room || strlen(tail) >= TAIL_MAX) {
        free(room), free(a);
        return 0;
    }
    snprintf(a->id, sizeof a->id, "%s", id);
    snprintf(a->name, sizeof a->name, "%s", title);
    a->tail = room;
    ask_level(a, 0, op, tail, strlen(tail), title); /* a may be gone after it: an answer at once that opened nothing */
    return 1;
}

int app_open_named(const char *name) {
    char app[48];
    if (strncmp(name, "app.", 4) || !card_app_name(name + 4, app, sizeof app)) return 0;
    return app_push(name + 4, "menu", "", app);
}

/* ---- the open from Streaming (docs/ui-rewrite.md#card-app-pages, the open; patch/addon.c addon_open, page_at) ----
 * Q2NET/1 `wake` (the radio up, held 30 minutes), and while its status is not connected the toast "Connecting to
 * Wi-Fi…" and a wait for a status line saying so, NET_WAIT_MS at most, then on anyway so the app's own error shows
 * (today's smart_hold); then Q2PKG/1 `front ID`, which starts the app as `start` does; once it answers ok, the page's
 * first level asked, a missing socket looked for again every START_POLL_MS for START_MS (the app starting) before
 * "NAME isn't running". The loading wait is over the page pressed throughout, and Return there gives the open up (an
 * app put in front then leaves it again, `front -`). An err from `front` is today's start toast. While the page is
 * open the link is held a minute more each minute (`hold 60`); as its last level closes, `front -`. app_open_at is the
 * same open at another first level than `menu` (today's addon_open_at: Storage's Stream Cache row, the app's
 * `settings`, and a download's own page). */
enum { O_NONE, O_NET, O_FRONT, O_GONE };
static struct {
    int stage;
    char id[28], name[48];
    char first[APP_OP], title[APP_TITLE], tail[TAIL_MAX]; /* the first level: its op, title and arguments */
    uint64_t until;
} op;

static int net_connected(void) {
    char state[24];
    return api_field(api_net_status(), "state", state, sizeof state) && !strcmp(state, "connected");
}
static void open_end(void) {
    op.stage = O_NONE;
    wait_end();
}
static void open_front(void) {
    op.stage = O_FRONT;
    if (api_pkg_front(op.id)) {
        char text[80];
        snprintf(text, sizeof text, "Couldn't start %s", op.name);
        open_end();
        notice_toast(text);
    }
}
static void open_cancel(void) { /* Return on the wait: a front still out is taken back once it answers */
    op.stage = op.stage == O_FRONT ? O_GONE : O_NONE;
}
int app_open(const char *id, const char *name) { return app_open_at(id, name, "menu", "", name); }
int app_open_at(const char *id, const char *name, const char *first, const char *arg, const char *title) {
    char tail[TAIL_MAX] = "";
    if (op.stage == O_NET || op.stage == O_FRONT || live || (*arg && !q2spot_put(tail, sizeof tail, arg))) return 0;
    op.stage = O_NET;
    snprintf(op.id, sizeof op.id, "%s", id);
    snprintf(op.name, sizeof op.name, "%s", name);
    snprintf(op.first, sizeof op.first, "%s", first);
    snprintf(op.title, sizeof op.title, "%s", title && *title ? title : name);
    memcpy(op.tail, tail, sizeof tail);
    wait_begin(0, open_cancel);
    if (!api_net_send("wake") && !net_connected()) {
        op.until = ui_time() + NET_WAIT_MS * 1000ull;
        notice_toast(CONNECTING);
    } else
        open_front();
    return 1;
}
void app_net_changed(void) {
    if (op.stage == O_NET && net_connected()) open_front();
}
void app_fronted(const char *id, const char *answer) {
    int ok = !strcmp(answer, "ok");
    if (op.stage == O_GONE && !strcmp(id, op.id)) {
        if (ok) api_pkg_front("-");
        op.stage = O_NONE;
        return;
    }
    if (op.stage != O_FRONT || strcmp(id, op.id)) return;
    op.stage = O_NONE;
    if (!ok) {
        char text[80];
        snprintf(text, sizeof text, !strcmp(answer, "err not-added") ? "%s is not installed" : "Couldn't start %s", op.name);
        wait_end();
        notice_toast(text);
        return;
    }
    struct app *a = calloc(1, sizeof *a);
    char *room = a ? calloc(1, TAIL_MAX) : 0;
    if (!room) {
        free(room), free(a);
        wait_end();
        api_pkg_front("-");
        return;
    }
    snprintf(a->id, sizeof a->id, "%s", op.id);
    snprintf(a->name, sizeof a->name, "%s", op.name);
    a->tail = room, a->fronted = 1, live = a;
    a->start_until = ui_time() + START_MS * 1000ull;
    a->hold_at = ui_time() + HOLD_S * 1000000ull;
    ask_level(a, 0, op.first, op.tail, strlen(op.tail), op.title); /* the wait goes on, now the ask's */
}
void app_stopped(const char *id, const char *answer) {
    struct app *a = live;
    (void)answer; /* an err stop (the app would not end) is followed by `front ID` all the same, as today's start after 20 s */
    if (!a || !a->restart || strcmp(id, a->id)) return;
    struct level *l = a->at;
    a->restart = 0, a->at = 0;
    api_pkg_front(a->id), a->start_until = ui_time() + START_MS * 1000ull;
    ask(a, A_RELOAD, l, l->op, l->tail);
}
const char *app_uicaps(void) { return "sort"; }
void app_status(const char *id, int running) {
    if (live && !strcmp(id, live->id)) live->gone = !running;
}
void app_step(void) {
    uint64_t now = ui_time(), next = 0;
    api_pkg_poll();
    if (op.stage == O_NET) {
        if (now >= op.until)
            open_front();
        else
            next = op.until;
    }
    struct app *a = live;
    if (a && a->retry_at) {
        if (now >= a->retry_at) {
            int kind = a->kind;
            struct level *l = a->at;
            a->retry_at = 0, a->kind = A_NONE, a->at = 0;
            ask(a, kind, l, kind == A_PUSH ? a->op : l->op, kind == A_PUSH ? a->tail : l->tail);
        } else if (!next || a->retry_at < next)
            next = a->retry_at;
    }
    if (a && a->levels) {
        if (now >= a->hold_at) {
            char cmd[16];
            snprintf(cmd, sizeof cmd, "hold %d", HOLD_S);
            if (!a->gone) api_net_send(cmd);
            a->hold_at = now + HOLD_S * 1000000ull;
        }
        if (!next || a->hold_at < next) next = a->hold_at;
    }
    if (next) ui_wake_ms((unsigned)((next - now) / 1000u) + 1);
}
