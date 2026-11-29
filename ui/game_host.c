/* The game engine's host in q2ui (docs/ui-rewrite.md#games): patch/engine.h implemented over the toolkit, so a game
 * written on the engine (patch/game_*.c, docs/games-engine.md) compiles into q2ui as it is and its saves stay byte for
 * byte the payload's. What patch/engine.c does on stock's timers and canvas this does on q2ui's frame clock and canvas:
 *
 *  - Steps: 60 a second (ENG_HZ), taken in the page's step at ui_time() by engine.c's rule (eng_frame): a frame a
 *    refresh or more after the last is that many refreshes to the nearest, ENG_MAX_STEPS at most; a sooner one adds its
 *    time to what is owed; the first after an input or a start is one step whenever it comes. An ENG_STILL game stops
 *    stepping when a step says nothing moves; an ENG_CLOCK one then steps once every ENG_SECOND_MS with no input until
 *    ENG_REST_MS past the last input. Between, the loop is asked for another frame (ui_again) or woken (ui_wake_ms).
 *  - Input: the frame's ticks, fast ticks (wheel_steps, the volume's curve as engine.c's accel), keys and a finger as
 *    one record, given to the frame's first step (raw travel, ENG_RAW's: eng_host_wheel, from the page's IN_RING events).
 *  - Drawing: the game's draw straight into the canvas (the same 0xffRRGGBB words as stock's lcd_mem), clipped to the
 *    rect being drawn; a step's eng_dirty rects are ui_mark'd, ENG_RECTS a frame with more joined to the last.
 *    eng_fill, eng_disc and eng_round are engine.c's, line for line.
 *  - Saves: /mnt/data/game-NAME (--games), the magic first and the FNV-1a of the rest last (patch/hash.c's hash_bytes,
 *    compiled in), written to NAME.tmp, synced and renamed over, as coverflow.c's blob_io; quick resume's
 *    game-SLUG.run the same (RUN1, keep, the state's first keep bytes). Held by test/ui.py games against the files
 *    the payload's own code writes (test/fixtures/games/, test/fw/test_game_sudoku.py).
 *  - Sound: the Clicker's three, as q2gate's `click 0`, `1` and `2` down the settings pipe (ui_clicker).
 *  - The screen kept lit: Q2SYS/1 `awake`, at most once a second.
 *
 * ponytail: eng_text and the angle tables (eng_sin, eng_cos, eng_atan2, eng_sqrt) are not here: the Evening Puzzle
 * uses none, and a game that does links only once they are (Pop Stall, Cabin Solitaire and Ember Garden's port). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "q2ui.h"
#include "../patch/engine.h"

unsigned hash_bytes(unsigned h, const unsigned char *s, unsigned n); /* patch/hash.c */
#define FNV_SEED 2166136261u                                         /* patch/peq.h */
#define GLASS_R 80 /* the glass's round corners (patch/offsets.inc) */

const char *games_dir = "/mnt/data";

static struct eng {
    const struct eng_game *game;
    int running, quit, h, live, first; /* live: stepping each frame (engine.c's frame timer); first: its first step */
    unsigned at, acc;                  /* the last frame's step (ms), the time owed (ENG_STEP) */
    unsigned second;                   /* ENG_CLOCK at rest: when its next step is due (ms), 0 none */
    unsigned keys, pressed, released;  /* ENG_* held, and the edges since the last frame */
    int ticks, fast, wheel, tx, ty;
    int rects, rect[ENG_RECTS][4];    /* x0 y0 x1 y1 on the sheet */
    unsigned play, play_at, input_at; /* play time (ms), when it was last counted, the last input */
    unsigned awake_at;                /* when Q2SYS/1 last heard `awake` (ms) */
    int awake_sent;
    long long state[]; /* the game's, aligned for anything */
} *en;

static unsigned now_ms(void) { return (unsigned)(ui_time() / 1000u); }

int eng_host_live(void) { return en && en->running && (en->live || en->second); }
void *eng_host_state(void) { return en ? en->state : 0; }

/* ---- engine.h, for a game's step ---- */

void eng_dirty(int x, int y, int w, int h) {
    struct eng *e = en;
    int x1 = x + w, y1 = y + h;
    x = x < 0 ? 0 : x, y = y < 0 ? 0 : y;
    x1 = x1 > ENG_W ? ENG_W : x1, y1 = y1 > e->h ? e->h : y1;
    if (x1 <= x || y1 <= y) return;
    if (e->rects < ENG_RECTS) {
        int *r = e->rect[e->rects++];
        r[0] = x, r[1] = y, r[2] = x1, r[3] = y1;
        return;
    }
    int *r = e->rect[ENG_RECTS - 1];
    r[0] = x < r[0] ? x : r[0], r[1] = y < r[1] ? y : r[1];
    r[2] = x1 > r[2] ? x1 : r[2], r[3] = y1 > r[3] ? y1 : r[3];
}
void eng_dirty_all(void) {
    en->rects = 0;
    eng_dirty(0, 0, ENG_W, en->h);
}
void eng_quit(void) { en->quit = 1; }

/* Q2SYS/1 `awake`, a use as a key press is, at most once a second (Vamp OS's; today's Vamp has no Q2SYS/1) */
void eng_awake(void) {
    struct eng *e = en;
    unsigned now = now_ms();
    if (e->awake_sent && now - e->awake_at < 1000) return;
    if (!api_sys_has("awake") || api_sys_send("awake")) return;
    e->awake_sent = 1, e->awake_at = now;
}

int eng_inset(int y) {
    int row = y + 320 - en->h, d = row < GLASS_R ? GLASS_R - row : row - (319 - GLASS_R);
    if (d <= 0) return 0;
    unsigned n = (unsigned)(GLASS_R * GLASS_R - d * d), r = 0;
    while ((r + 1) * (r + 1) <= n) ++r;
    return GLASS_R - (int)r;
}

/* The Clicker's tick, tap and alert: q2gate's `click 0`, `1` and `2` (VampOS's docs/gate.md, Key Tone) */
void eng_sfx(int kind) {
    if (ui_clicker) ui_clicker(kind == ENG_SFX_TICK ? 0 : kind == ENG_SFX_TAP ? 1 : 2);
}

/* engine.c's play time: counted while the game runs, at most ENG_REST_MS past the last input */
static void count_play(struct eng *e, unsigned now) {
    unsigned cap = e->input_at + ENG_REST_MS, to = (int)(now - cap) < 0 ? now : cap;
    if (e->running && (int)(to - e->play_at) > 0) e->play += to - e->play_at;
    e->play_at = now;
}
unsigned eng_play_ms(void) {
    count_play(en, now_ms());
    return en->play;
}

/* ---- saves: the payload's bytes (games.c games_ok, games_seal; coverflow.c blob_io; engine.c eng_load, eng_save) ---- */

static int sealed(const void *b, unsigned n, unsigned magic) {
    unsigned head, tail;
    memcpy(&head, b, 4);
    memcpy(&tail, (const char *)b + n - 4, 4);
    return head == magic && tail == hash_bytes(FNV_SEED, b, n - 4);
}
static void seal(void *b, unsigned n, unsigned magic) {
    memcpy(b, &magic, 4);
    unsigned h = hash_bytes(FNV_SEED, b, n - 4);
    memcpy((char *)b + n - 4, &h, 4);
}
static int blob_io(const char *path, const char *tmp, void *buf, unsigned size, int write) {
    FILE *f = fopen(write ? tmp : path, write ? "wb" : "rb");
    if (!f) return 0;
    int ok = write ? fwrite(buf, size, 1, f) == 1 : fread(buf, size, 1, f) == 1;
    if (write && (fflush(f) || fsync(fileno(f)))) ok = 0;
    if (fclose(f) || !ok) {
        if (!write) memset(buf, 0, size);
        return 0;
    }
    return !write || !rename(tmp, path);
}
static void save_path(char *path, size_t room, char *tmp, const char *name) {
    snprintf(path, room, "%s/game-%s", games_dir, name);
    snprintf(tmp, room + 4, "%s.tmp", path);
}
int eng_load(const char *name, void *buf, unsigned size, unsigned magic) {
    char path[256], tmp[260];
    save_path(path, sizeof path, tmp, name);
    if (blob_io(path, tmp, buf, size, 0) && sealed(buf, size, magic)) return 1;
    memset(buf, 0, size);
    return 0;
}
int eng_save(const char *name, void *buf, unsigned size, unsigned magic) {
    char path[256], tmp[260];
    save_path(path, sizeof path, tmp, name);
    seal(buf, size, magic);
    if (blob_io(path, tmp, buf, size, 1)) return 1;
    notice_toast("Couldn't save");
    return 0;
}

#define RUN_MAGIC 0x314e5552 /* "RUN1" (engine.c) */
/* Held: the game in progress written, or its file removed when it has none (engine.c keep) */
static void keep(struct eng *e) {
    const struct eng_game *game = e->game;
    char name[40], path[256], tmp[260];
    unsigned *b;
    if (!game->keep) return;
    snprintf(name, sizeof name, "%s.run", game->slug);
    if (!game->resume(e->state, ENG_KEEP)) {
        save_path(path, sizeof path, tmp, name);
        unlink(path);
    } else if ((b = calloc(1, game->keep + 12))) {
        b[1] = game->keep;
        memcpy(b + 2, e->state, game->keep);
        eng_save(name, b, game->keep + 12, RUN_MAGIC);
        free(b);
    }
}
/* At the open: the game in progress read over the fresh state, if its file is whole (engine.c resumed) */
static int resumed(struct eng *e) {
    const struct eng_game *game = e->game;
    char name[40];
    unsigned *b = game->keep ? calloc(1, game->keep + 12) : 0;
    int ok = 0;
    if (b) {
        snprintf(name, sizeof name, "%s.run", game->slug);
        ok = eng_load(name, b, game->keep + 12, RUN_MAGIC) && b[1] == game->keep;
        if (ok) memcpy(e->state, b + 2, game->keep), game->resume(e->state, ENG_LOAD);
        free(b);
    }
    return ok;
}

/* ---- the page's side (ui/page_games.c) ---- */

/* the rects a step marked, to the screen: the sheet is the screen's last h rows */
static void flush(struct eng *e) {
    for (int k = 0; k < e->rects; ++k) {
        int *r = e->rect[k];
        ui_mark((rect_t){ r[0], r[1] + SCREEN_H - e->h, r[2] - r[0], r[3] - r[1] });
    }
    e->rects = 0;
}

/* stepping again from the next frame, its first a step (engine.c arm) */
static void arm(struct eng *e) {
    if (e->live || !e->running) return;
    e->second = 0;
    e->at = now_ms();
    e->first = 1;
    e->live = 1;
}

void eng_host_run(void) {
    struct eng *e = en;
    if (!e || e->running) return;
    e->running = 1;
    e->play_at = e->input_at = now_ms(); /* back from a pause: as an input */
    e->acc = 0;
    e->keys = e->pressed = e->released = 0;
    e->ticks = e->fast = e->wheel = 0;
    arm(e);
}

void eng_host_hold(void) {
    struct eng *e = en;
    if (!e || !e->running) return;
    count_play(e, now_ms());
    e->running = 0;
    e->live = 0, e->second = 0;
    if (e->game->pause) e->game->pause(e->state);
    keep(e);
    flush(e);
}

void eng_host_restart(void) {
    struct eng *e = en;
    if (!e->game->resume) return;
    e->game->resume(e->state, ENG_RESTART);
    keep(e); /* the game it replaces is not resumed after a power loss */
    flush(e);
}

int eng_host_open(const struct eng_game *game, int h) {
    struct eng *e = en ? (void *)0 : calloc(1, sizeof *e + game->size);
    if (!e) return 0;
    e->game = game, e->h = h;
    en = e;
    if (game->init) game->init(e->state, h);
    int again = resumed(e);
    eng_host_run();
    return 1 + again;
}

void eng_host_close(void) {
    if (!en) return;
    eng_host_hold();
    free(en);
    en = 0;
}

/* a key of the running game's, KEY_UI_*: a press or a release; 1 when it is one the game takes */
int eng_host_key(int key, int down) {
    struct eng *e = en;
    if (!e || !e->running) return 0;
    unsigned bit = key == KEY_UI_CENTRE ? ENG_CENTRE
                   : key == KEY_UI_PLAY ? ENG_PLAY
                   : key == KEY_UI_PREV ? ENG_PREV
                   : key == KEY_UI_NEXT ? ENG_NEXT
                                        : 0;
    if (!bit) return 0;
    if (!(e->keys & bit)) e->pressed |= bit; /* a release whose press went elsewhere is both */
    if (down)
        e->keys |= bit;
    else
        e->keys &= ~bit, e->released |= bit;
    arm(e);
    return 1;
}

/* a wheel tick, +1 clockwise, at speed (the wheel's, degrees a second); none reach an ENG_RAW game */
void eng_host_tick(int dir, int speed) {
    struct eng *e = en;
    if (!e || !e->running || e->game->flags & ENG_RAW) return;
    e->ticks += dir, e->fast += dir * wheel_steps(speed);
    arm(e);
}

/* an ENG_RAW game's travel, 200 a turn, clockwise positive: the page adds each IN_RING's y (ui/page_games.c), so a
 * frame's reports are one sum for its first step. ponytail: no game compiled in is ENG_RAW yet; test/ui.py `games`
 * runs a stand-in (game_rawtest.c) */
void eng_host_wheel(int units) {
    struct eng *e = en;
    if (!e || !e->running || !(e->game->flags & ENG_RAW)) return;
    e->wheel += units;
    arm(e);
}

/* a finger on the upright screen (IN_TOUCH_*), placed on the sheet */
void eng_host_touch(int type, int x, int y) {
    struct eng *e = en;
    if (!e || !e->running || (type != IN_TOUCH_DOWN && !(e->keys & ENG_TOUCH))) return;
    e->tx = x, e->ty = y - (SCREEN_H - e->h);
    if (type == IN_TOUCH_DOWN)
        e->keys |= ENG_TOUCH, e->pressed |= ENG_TOUCH;
    else if (type == IN_TOUCH_UP)
        e->keys &= ~ENG_TOUCH, e->released |= ENG_TOUCH;
    arm(e);
}

/* The frame's steps at ui_time (engine.c eng_frame and eng_second), then another frame asked for or a wake set.
 * Returns 1 when the game asked to end (eng_quit). */
int eng_host_step(void) {
    struct eng *e = en;
    if (!e || !e->running) return 0;
    unsigned now = now_ms();
    if (!e->live && e->second && (int)(now - e->second) >= 0) { /* ENG_CLOCK's second at rest */
        struct eng_input in = { 0 };
        int moving = e->game->step(e->state, &in);
        flush(e);
        e->second = moving || (int)(now - e->input_at) >= ENG_REST_MS ? 0 : e->second + ENG_SECOND_MS;
        if (moving) arm(e);
    }
    if (e->live) {
        unsigned gap = now - e->at;
        int n, moving = 0;
        e->at = now;
        if (e->first)
            n = 1, e->first = 0;
        else if (gap < ENG_SNAP_LO) { /* a pass that painted nothing: the time is owed */
            e->acc += gap * ENG_HZ;
            n = (int)(e->acc / ENG_STEP);
            e->acc -= (unsigned)n * ENG_STEP;
        } else {
            n = (int)(((gap > 1000 ? 1000 : gap) * ENG_HZ + ENG_STEP / 2) / ENG_STEP);
            n = n > ENG_MAX_STEPS ? ENG_MAX_STEPS : n;
        }
        if (n) {
            struct eng_input in = { e->wheel, e->ticks, e->fast, e->keys, e->pressed, e->released, e->tx, e->ty };
            e->wheel = e->ticks = e->fast = 0;
            e->pressed = e->released = 0;
            if (in.wheel || in.ticks || in.pressed || in.released) {
                eng_awake();
                count_play(e, now); /* the rest before this input is counted to its cap, then starts over */
                e->input_at = now;
            }
            for (int k = 0; k < n && !e->quit; ++k) {
                moving = e->game->step(e->state, &in);
                in.wheel = in.ticks = in.fast = 0;
                in.pressed = in.released = 0;
            }
            flush(e);
            if (e->quit || ((e->game->flags & ENG_STILL) && !moving)) {
                e->live = 0;
                if (!e->quit && e->game->flags & ENG_CLOCK) e->second = now + ENG_SECOND_MS; /* at rest: its clock */
            }
        }
    }
    if (e->quit) return 1;
    if (e->live)
        ui_again();
    else if (e->second)
        ui_wake_ms(e->second - now);
    return 0;
}

/* ---- drawing: engine.c's, onto the canvas ---- */

/* the game's draw over r, the screen's rect, its sheet the screen's last h rows */
void eng_host_draw(rect_t r) {
    struct eng *e = en;
    int oy = SCREEN_H - e->h;
    struct eng_surface s = { canvas, SCREEN_W, 0, oy, ENG_W, e->h, 0, 0, 0, 0, 0 };
    s.x0 = r.x < 0 ? 0 : r.x, s.y0 = r.y - oy < 0 ? 0 : r.y - oy;
    s.x1 = r.x + r.w > ENG_W ? ENG_W : r.x + r.w, s.y1 = r.y + r.h - oy > e->h ? e->h : r.y + r.h - oy;
    if (s.x1 > s.x0 && s.y1 > s.y0) e->game->draw(e->state, &s);
}

static inline unsigned blend1(unsigned dst, unsigned rgb, unsigned a) { /* a of 256 */
    unsigned rb = ((rgb & 0xff00ff) * a + (dst & 0xff00ff) * (256 - a)) >> 8 & 0xff00ff;
    unsigned g = ((rgb & 0xff00) * a + (dst & 0xff00) * (256 - a)) >> 8 & 0xff00;
    return 0xff000000 | rb | g;
}

static inline unsigned *row(const struct eng_surface *s, int x, int y) {
    return s->px + (y + s->oy) * s->stride + x + s->ox;
}

void eng_fill(struct eng_surface *s, int x, int y, int w, int h, unsigned rgb) {
    int c[4];
    if (!eng_clip(s, x, y, w, h, c)) return;
    rgb |= 0xff000000;
    for (int j = c[1]; j < c[3]; ++j)
        for (unsigned *p = row(s, c[0], j), *end = p + (c[2] - c[0]); p < end; ++p) *p = rgb;
}

static unsigned root(unsigned n) {
    unsigned r = 0, bit = 1u << 30;
    while (bit > n) bit >>= 2;
    for (; bit; bit >>= 2)
        if (n >= r + bit)
            n -= r + bit, r = (r >> 1) + bit;
        else
            r >>= 1;
    return r;
}

static inline unsigned cover(int dx, int dy, int r) {
    unsigned d2 = (unsigned)(dx * dx + dy * dy);
    int in = r - 8, out = r + 8;
    if (in > 0 && d2 <= (unsigned)(in * in)) return 256;
    if (d2 >= (unsigned)(out * out)) return 0;
    return (unsigned)(out - (int)root(d2)) * 16;
}

void eng_disc(struct eng_surface *s, fx cx, fx cy, fx r, unsigned rgb) {
    int x16 = cx >> 12, y16 = cy >> 12, r16 = r >> 12, c[4];
    int x = (x16 - r16 - 8) >> 4, y = (y16 - r16 - 8) >> 4, d = ((r16 + 8) >> 3) + 2;
    if (r16 <= 0 || !eng_clip(s, x, y, d, d, c)) return;
    for (int j = c[1]; j < c[3]; ++j) {
        int dy = j * 16 + 8 - y16;
        unsigned *p = row(s, c[0], j);
        for (int i = c[0]; i < c[2]; ++i, ++p) {
            unsigned a = cover(i * 16 + 8 - x16, dy, r16);
            if (a) *p = a == 256 ? 0xff000000 | rgb : blend1(*p, rgb, a);
        }
    }
}

void eng_round(struct eng_surface *s, int x, int y, int w, int h, int r, unsigned rgb) {
    int c[4];
    r = 2 * r > w ? w / 2 : r, r = 2 * r > h ? h / 2 : r;
    if (!eng_clip(s, x, y, w, h, c)) return;
    for (int j = c[1]; j < c[3]; ++j) {
        int v = j - y, cyr = v < r ? r : v >= h - r ? h - r : -1;
        unsigned *p = row(s, c[0], j);
        for (int i = c[0]; i < c[2]; ++i, ++p) {
            int u = i - x, cxr = u < r ? r : u >= w - r ? w - r : -1;
            unsigned a = 256;
            if (cyr >= 0 && cxr >= 0) a = cover(u * 16 + 8 - cxr * 16, v * 16 + 8 - cyr * 16, r * 16);
            if (a) *p = a == 256 ? 0xff000000 | rgb : blend1(*p, rgb, a);
        }
    }
}

/* playback.c's shared generator for a game's seeds: xorshift32, seeded from the clock at the first call, or from
 * games_seed when a script fixed it (--games-seed) */
unsigned games_seed;
unsigned rand_below(unsigned n) {
    if (!games_seed) games_seed = (unsigned)mono_us() | 1;
    games_seed ^= games_seed << 13;
    games_seed ^= games_seed >> 17;
    games_seed ^= games_seed << 5;
    return n ? games_seed % n : 0;
}
