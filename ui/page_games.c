/* Games on Vamp OS (docs/ui-rewrite.md#games, docs/internals.md#games): Home's Games row opens q2ui's own chooser,
 * and a row of it opens that game, the engine's game itself (patch/game_*.c) compiled in over ui/game_host.c, as the
 * payload's Games page (patch/games.c) runs it:
 *
 *  - The chooser, "Games": a two-line row a game (docs/oled-design.md#two-line-row), its icon (--games-icons,
 *    SLUG.png) at the text column, its name, and its kind on the second line; in patch/engine.c eng_games[]'s order,
 *    of the games compiled in here.
 *  - A game's page, "game": the whole screen for an ENG_FULL game, the status row hidden while it runs and shown while
 *    it is held. Every key is the game's (sidekeys.c keeps the side keys for it; a running game's Centre makes no
 *    click of the toolkit's and is Q2SYS/1 `hold drop`, so holding it powers nothing off), but for Return: let go, it
 *    holds the game under Games' Paused menu (Continue, Restart, Quit; the wheel picks, Centre takes it, Return or
 *    Play/Pause continues); held, it goes Home, as today's Return held does in a game, not to Control Center.
 *  - Held, the game is paused and its game in progress written (game_host.c eng_host_hold): when the screen goes dark
 *    (ui_dark), a question comes on the card (notice_up), a page is pushed over it (Control Center) or it closes. A
 *    pause the owner did not ask for shows "Paused" and "Play/Pause: resume"; Play/Pause or Centre resumes. A
 *    real-time game opened on its game in progress waits so; a turn-based one (ENG_STILL) runs at once.
 *  - An ENG_RAW game's wheel: the page asks for the raw wheel (ui_ring_ask) while the game runs and adds each IN_RING's
 *    travel into the game (eng_host_wheel); held, it stops asking at once (ring_ask) so the menu's wheel is ticks.
 *
 * ponytail: of the engine's games only the Evening Puzzle is compiled in (Pop Stall, Cabin Solitaire and Ember
 * Garden want their art files on the image and eng_text; Caller Ten the library and Q2PLAY/1's clips), and the
 * card's games (Q2PKG/1 start and stop, the screen handed over) are not listed; an ENG_OWN_PAUSE game's own held look
 * under the status row's band is not drawn. Light Mode leaves the pop-up's colours as the dark half's. */
#include <stdio.h>
#include <string.h>

#include "q2ui.h"
#include "../patch/engine.h"

const char *games_icons = "/usr/share/q2games/icons";

/* the engine's games compiled in, in patch/engine.c eng_games[]'s order */
static const struct eng_game *const games[] = { &eng_sudoku };
#define GAMES ((int)(sizeof games / sizeof *games))
static image_t *icons[GAMES]; /* read at the chooser's open: a draw opens no file */

/* ---- a game's page ---- */

enum { RUN, HELD, MENU }; /* patch/games.c: running, paused by the screen or a page, Return's menu */
static struct game_st {
    const struct eng_game *game;
    int paused, choice;
} gs;

static int full(void) { return (gs.game->flags & ENG_FULL) != 0; }
static void bar(void) {
    int hide = full() && gs.paused == RUN;
    if (hide != ui_status_hidden) ui_status_hidden = hide, ui_mark_all();
}
/* The ring is asked for while an ENG_RAW game runs, and at once not when it is held (its menu up, a question, the
 * screen dark, a page over it) so the menu's wheel is ticks alone again. Only while the game's page is on top. */
static void ring_ask(void) {
    if (gs.game && !strcmp(ui_top_name(), "game")) ui_ring_ask(gs.paused == RUN && (gs.game->flags & ENG_RAW) != 0);
}
static void hold(int paused) {
    eng_host_hold();
    gs.paused = paused;
    ring_ask();
    ui_mark_all();
    bar();
}
static void run(void) {
    gs.paused = RUN;
    eng_host_run();
    ring_ask();
    ui_mark_all();
    bar();
}

static void *g_open(void *arg) {
    gs.game = arg, gs.paused = RUN, gs.choice = 0;
    bar();
    return &gs;
}
static void g_close(void *st) {
    (void)st;
    eng_host_close();
    ui_status_hidden = 0;
    gs.game = 0;
}
static void g_covered(void *st) {
    (void)st;
    if (gs.paused == RUN) hold(HELD);
}

/* Return held: Home, every page over it closing (the game's writing its saves) */
static void home(void) {
    while (ui_depth() > 1 && strcmp(ui_top_name(), "home")) ui_pop_still();
}

static int g_own(void *st, const input_t *e) {
    (void)st;
    if (e->type == IN_KEY_HOLD && e->value == KEY_UI_RETURN) return 1;
    return gs.paused == RUN && ((e->type == IN_KEY_DOWN && e->value == KEY_UI_CENTRE) || e->type >= IN_TOUCH_DOWN);
}

/* Games' menu and pause (patch/games.c arcade_key), a key let go or a tick */
static void paused_key(const input_t *e) {
    int up = e->type == IN_KEY_UP || e->type == IN_KEY_LET, k = e->value;
    if (gs.paused == MENU) {
        if (e->type == IN_TICK) /* Continue, Restart, Quit, round */
            gs.choice = (gs.choice + (e->value > 0 ? 1 : 2)) % 3, ui_mark_all(), ui_click(0);
        else if (up && k == KEY_UI_CENTRE && gs.choice == 2)
            ui_pop_still();
        else if (up && k == KEY_UI_CENTRE && gs.choice == 1)
            eng_host_restart(), run();
        else if (up && (k == KEY_UI_CENTRE || k == KEY_UI_RETURN || k == KEY_UI_PLAY))
            run();
    } else if (up && k == KEY_UI_RETURN)
        gs.paused = MENU, gs.choice = 0, ui_mark_all();
    else if (up && (k == KEY_UI_PLAY || k == KEY_UI_CENTRE))
        run();
}

static void g_event(void *st, const input_t *e) {
    (void)st;
    if (e->type == IN_KEY_HOLD && e->value == KEY_UI_RETURN) {
        home();
        return;
    }
    if (gs.paused != RUN) {
        paused_key(e);
        return;
    }
    switch (e->type) {
    case IN_KEY_DOWN:
        if (e->value == KEY_UI_CENTRE && api_sys_has("hold")) api_sys_send("hold drop"); /* no Shut Down at a hold */
        eng_host_key(e->value, 1);
        break;
    case IN_KEY_UP:
    case IN_KEY_LET:
        if (e->value == KEY_UI_RETURN) {
            if (e->type == IN_KEY_UP) hold(MENU), gs.choice = 0;
        } else
            eng_host_key(e->value, 0);
        break;
    case IN_TICK: eng_host_tick(e->value, e->speed); break;
    case IN_RING: eng_host_wheel(e->y); break; /* clockwise positive, as ENG_RAW's wheel is: no sign to turn */
    case IN_TOUCH_DOWN:
    case IN_TOUCH_MOVE:
    case IN_TOUCH_UP: eng_host_touch(e->type, e->x, e->y); break;
    }
}

static void g_step(void *st) {
    (void)st;
    if (gs.paused != RUN) return;
    if (ui_dark() || notice_up()) { /* the screen off, or a question over it */
        hold(HELD);
        return;
    }
    if (eng_host_step()) ui_pop_still(); /* the game asked to end: the chooser */
}

/* patch/games.c popup: the theme's pop-up mid-sheet over the game dimmed by half, a title, then a hint (a) or the
 * three choices, the chosen one on the accent's bar */
#define POP_W 281
#define POP_ROW 32
static void centred(const char *s, int px, int y, int h, uint32_t rgb) {
    run_t r;
    run_make(&r, FACE_REGULAR, px, s, -1);
    run_draw(&r, (float)SCREEN_W / 2 - r.w / 2, (float)y + (float)(h - px) / 2, rgb, 256);
}
static void popup(rect_t r) {
    static const char *const row[3] = { "Continue", "Restart", "Quit" };
    int menu = gs.paused == MENU, top = POP_ROW + 6, h = menu ? top + 3 * POP_ROW + 8 : POP_ROW + 44;
    int x = (SCREEN_W - POP_W) / 2, y = (SCREEN_H - h) / 2;
    shade_all(r, 128);
    fill_round((rectf_t){ (float)x, (float)y, POP_W, (float)h }, 12, 0, 0x3a3a3a, 1, 0);
    fill_round((rectf_t){ (float)x + 2, (float)y + 2, POP_W - 4, (float)h - 4 }, 10, 0, 0x1c1c1c, 1, 0);
    centred("Paused", 20, y + 4, POP_ROW, 0xffffff);
    if (!menu) {
        centred("Play/Pause: resume", 16, y + POP_ROW + 2, 30, 0xaaaaaa);
        return;
    }
    for (int k = 0; k < 3; ++k) {
        int ry = y + top + k * POP_ROW, on = k == gs.choice;
        if (on) fill_round((rectf_t){ (float)x + 10, (float)ry + 1, POP_W - 20, POP_ROW - 2 }, 6, 0, RGB_ACCENT, 1, 0);
        centred(row[k], 18, ry, POP_ROW, on ? 0xffffff : 0xaaaaaa);
    }
}

static void g_draw(void *st, rect_t r) {
    (void)st;
    fill(r, 0); /* under a sheet shorter than the screen */
    eng_host_draw(r);
    if (gs.paused != RUN && (gs.paused == MENU || !(gs.game->flags & ENG_OWN_PAUSE))) popup(r);
}

static int g_trace(void *st, char *out, size_t room) {
    (void)st;
    int n = snprintf(out, room, "sel=%d game=%s paused=%d live=%d ring=%d", gs.choice, gs.game->slug, gs.paused,
                     eng_host_live(), ui_ring_wanted());
    if (gs.game == &eng_rawtest && n > 0 && (size_t)n < room) n += rawtest_trace(out + n, room - (size_t)n);
    return n;
}

static const ui_page page_game = { "game", g_open, g_event, g_step, g_draw, g_close, 0, 0, 0, g_trace,
                                   g_covered, g_own };

/* ---- the chooser ---- */

static int c_count(void *ctx) { return (void)ctx, GAMES; }
static void c_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    out->title = games[i]->name;
    out->sub = games[i]->kind;
    out->art = icons[i];
    out->flags = ROW_CHEVRON;
}
static void game_open(const struct eng_game *game) {
    int open = eng_host_open(game, game->flags & ENG_FULL ? SCREEN_H : SCREEN_H - status_rect().h);
    if (!open) return; /* no memory for its state: the list stays */
    ui_push_still(&page_game, (void *)game);
    ring_ask(); /* an ENG_RAW game's page opens asking, a page's own `ring` being fixed */
    if (open > 1 && !(game->flags & ENG_STILL)) hold(HELD); /* a real-time game resumed waits paused */
}

static void c_chosen(void *ctx, int i) { (void)ctx, game_open(games[i]); }

/* the test stand-in ENG_RAW game (game_rawtest.c), over Home as the chooser's row would open it: no game compiled in
 * is ENG_RAW yet, and the wheel's path wants one under test */
int games_raw_push(void) {
    game_open(&eng_rawtest);
    return !strcmp(ui_top_name(), "game");
}

int games_game_push(int k) {
    if (k < 0 || k >= GAMES) return 0;
    c_chosen(0, k);
    return !strcmp(ui_top_name(), "game");
}

void games_push(void) {
    for (int i = 0; i < GAMES; ++i)
        if (!icons[i]) {
            char path[256];
            snprintf(path, sizeof path, "%s/%s.png", games_icons, games[i]->slug);
            icons[i] = image_load(path);
        }
    ui_source src = { .count = c_count, .row = c_row, .chosen = c_chosen, .name = "games", .row_h = 52 };
    ui_push(&list_page, &src);
}
