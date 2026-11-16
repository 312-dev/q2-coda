/* Sudoku (docs/games-engine.md#sudoku): a 9 x 9 grid made on the device for one of three levels,
 * entered with the wheel through a ring of the digits each cell can take. The generator fills a
 * grid by randomized backtracking, then empties it in symmetric pairs while the level's test still
 * finds one solution, a slice of work a step so no frame is late. */
#include "engine.h"

#define S_MAGIC 0x314b4453 /* "SDK1" */
#define S_WORK                                                                                     \
    7200 /* the generator's work a step (gen_run): at most 20 MIPS instructions a unit             \
          */
/* the work of each piece, in units of about the same cost on MIPS (test/patch.py) */
#define W_LOAD 200 /* a grid loaded into the solver */
#define W_MOVE 6   /* a digit tried, or taken back */
#define W_DRAW 40  /* and the random pick of a filling grid's digit */
#define W_PASS 160 /* a pass of naked singles */
#define W_UNIT 20  /* a unit's hidden singles */
#define S_TRIES 9  /* grids a level's last test may try before one is kept */
#define S_LATE                                                                                     \
    (135 * S_WORK) /* and no fresh grid after this much work: the last is kept, in 3 s             \
                    */
#define S_HOLD 45  /* steps Play is held on the board to open the levels */
#define S_SEQ 6    /* steps between the sounds of a run */
#define S_ROWS 3   /* changed rows marked apart; more, as one rect (refresh) */
#define S_TIME_MAX (99u * 3600 * ENG_HZ) /* elapsed and bests stop at 99 hours */

/* The look, all of it here and in the draw functions below, so a restyle changes nothing else:
 * the geometry the steps also use (the ring's and the levels' rows, for their changed rects and a
 * finger's place), then the colours (0xRRGGBB) and type sizes the drawing uses. */
#define S_RING                                                                                     \
    44 /* the ring: its digits' circle (ring_x, ring_y), a digit's disc, the whole disc */
#define S_DISC 13
#define S_RR 64
#define S_ROW 36 /* the levels' rows */
static const struct style {
    unsigned back, rule, box, clue, entry, clash, cursor, on_cursor, same, note;
    unsigned ring, pick, can, cannot; /* the ring: its disc, the picked digit's, digits */
    unsigned head, name, best, bar, track,
        fill; /* the levels; bar: the picked one's; the progress rule */
    unsigned char digit_px, digit_big_px, ring_px; /* digit_big_px: at a pitch of 29 or more */
    unsigned char head_px, name_px, best_px, bar_r;
} sty = { 0x000000, 0x222222, 0x858585, 0xababab, 0xffffff, 0xff453a, 0x2160d8, 0xffffff, 0x333333,
          0x858585, 0x000000, 0x2160d8, 0xffffff, 0x333333, 0x858585, 0xffffff, 0xababab, 0x2160d8,
          0x333333, 0x2160d8, 18,       20,       18,       15,       20,       16,       10 };

enum { GENTLE, STEADY, SHARP, LEVELS };
enum { CHOOSE, MAKE, PLAY, DONE };
enum { G_FILL, G_PICK, G_TEST, G_FINAL, G_DONE };
static const char *const names[LEVELS] = { "Gentle", "Steady", "Sharp" };
static const unsigned char target[LEVELS] = { 36, 30, 24 }; /* the clues a level stops at */
/* each digit's place on the ring from its centre, clockwise from the top, S_RING out */
static const signed char ring_x[9] = { 0, 28, 43, 38, 15, -15, -38, -43, -28 },
                         ring_y[9] = { -44, -34, -8, 22, 41, 41, 22, -8, -34 };

/* A grid being searched or tested: its digits, the digits each unit holds, and the search's
 * stack, so a search stops when its work runs out and goes on from there. */
struct solver {
    unsigned char g[81], at[81];       /* at: the cell placed at each depth */
    unsigned short used[27], left[81]; /* left: its digits not yet tried */
    int depth, down, found, want, n;   /* down: the next move picks a cell; n: cells filled */
};

/* What is saved: the puzzle in progress and the best time of each level. */
struct save {
    unsigned magic;
    unsigned char clue[81], sol[81], ent[81]; /* 0, or a digit; a clue cell has no entry */
    unsigned char level, done, cur, pad;
    unsigned short note[81];        /* bit d - 1: d noted */
    unsigned elapsed, best[LEVELS]; /* steps; a best of 0 is none */
    unsigned sum;
};

struct sudoku {
    struct save v;
    int h, p, x0, y0, mode, sel, ring, pick, rx, ry, hold, last, dirty, record;
    int seq, runs, wait;
    unsigned key[81];                                 /* each cell as last painted (look) */
    struct solver sv;                                 /* the generator's */
    unsigned rng;                                     /* its xorshift */
    int glevel, gphase, gpair, gclues, gtries, gdeep; /* gdeep: Sharp's test past its singles */
    unsigned gwork;                                   /* the work this puzzle has taken */
    unsigned char order[41], puz[81], gsol[81];
    unsigned char cells[27][9],
        of[81][3]; /* the units (rows, columns, boxes): their cells; a cell's */
};

static int bit(int d) { return d ? 1 << (d - 1) : 0; }
static int low(unsigned m) { return __builtin_ctz(m) + 1; } /* the lowest digit of a mask */
static int bits(unsigned m) {                               /* the digits in a mask */
    int n = 0;
    for (; m; m &= m - 1) ++n;
    return n;
}

static unsigned rng(unsigned *x) {
    *x ^= *x << 13, *x ^= *x >> 17, *x ^= *x << 5;
    return *x;
}

/* ---- the solver ---- */

static void sv_flip(struct sudoku *s, int i, int d) {
    for (int u = 0; u < 3; ++u) s->sv.used[s->of[i][u]] ^= (unsigned short)bit(d);
}
static void sv_put(struct sudoku *s, int i, int d) {
    s->sv.g[i] = (unsigned char)d, ++s->sv.n, sv_flip(s, i, d);
}
static void sv_take(struct sudoku *s, int i) {
    sv_flip(s, i, s->sv.g[i]), s->sv.g[i] = 0, --s->sv.n;
}
static unsigned sv_cand(const struct sudoku *s, int i) {
    const unsigned char *u = s->of[i];
    return ~(unsigned)(s->sv.used[u[0]] | s->sv.used[u[1]] | s->sv.used[u[2]]) & 0x1ff;
}
/* the solver on grid, to search for want solutions */
static void sv_load(struct sudoku *s, const unsigned char *grid, int want, int *work) {
    struct solver *v = &s->sv;
    for (int k = 0; k < 27; ++k) v->used[k] = 0;
    v->n = v->depth = v->found = 0, v->down = 1, v->want = want;
    for (int i = 0; i < 81; ++i)
        if ((v->g[i] = 0, grid[i])) sv_put(s, i, grid[i]);
    *work -= W_LOAD;
}

/* Depth first, the cell with fewest digits left next, until want solutions are found (1) or the
 * search is over (1, fewer found) or work runs out (0: call again to go on). seed set: each cell's
 * digits are tried in a random order, else lowest first. Work: a cell looked at is 1 and half a
 * unit for each of its digits counted, a move W_MOVE. */
static int sv_search(struct sudoku *s, int *work, unsigned *seed) {
    struct solver *v = &s->sv;
    while (*work > 0) {
        if (v->down) {
            int best = -1, bn = 10, i = 0, cost = 0;
            unsigned bm = 0;
            for (; i < 81 && bn > 1; ++i) {
                if (v->g[i]) continue;
                unsigned m = sv_cand(s, i), t = m;
                int n = 0;
                while (t && n < bn) t &= t - 1, ++n;
                if (n < bn) bn = n, bm = m, best = i;
                cost += n;
            }
            *work -= i + cost / 2;
            v->down = 0;
            if (best < 0) { /* full: a solution */
                if (++v->found >= v->want) return 1;
            } else if (bn) /* a dead end has nothing to push */
                v->at[v->depth] = (unsigned char)best, v->left[v->depth++] = (unsigned short)bm;
            continue;
        }
        *work -= W_MOVE;
        if (!v->depth) return 1;
        int k = v->depth - 1, i = v->at[k];
        unsigned m = v->left[k];
        if (v->g[i]) sv_take(s, i);
        if (!m) {
            --v->depth;
            continue;
        }
        if (seed) {
            *work -= W_DRAW;
            for (int j = (int)(rng(seed) % (unsigned)bits(m)); j--;) m &= m - 1;
        }
        v->left[k] &= (unsigned short)~(m & -m);
        sv_put(s, i, low(m));
        v->down = 1;
    }
    return 0;
}

/* One pass of singles: every cell with one digit left takes it and, with hidden, every digit
 * with one place left in a unit goes there. 1: solved; -1: stuck or a cell or a digit with no
 * place; 0: something placed, pass again. Work W_PASS, and W_UNIT a unit with hidden. */
static int sv_pass(struct sudoku *s, int hidden, int *work) {
    struct solver *v = &s->sv;
    int placed = 0;
    *work -= W_PASS;
    for (int i = 0; i < 81; ++i)
        if (!v->g[i]) {
            unsigned m = sv_cand(s, i);
            if (!m) return -1;
            if (!(m & (m - 1))) sv_put(s, i, low(m)), ++placed;
        }
    for (int u = 0; hidden && v->n < 81 && u < 27; ++u) {
        unsigned once = 0, twice = 0;
        *work -= W_UNIT;
        for (int k = 0; k < 9; ++k) { /* a placed digit as its bit above the nine */
            int i = s->cells[u][k];
            unsigned m = v->g[i] ? (unsigned)bit(v->g[i]) << 9 : sv_cand(s, i);
            twice |= once & m, once |= m;
        }
        if (((once | once >> 9) & 0x1ff) != 0x1ff) return -1;
        for (unsigned h = once & ~twice & ~(once >> 9) & 0x1ff; h; h &= h - 1)
            for (int k = 0; k < 9; ++k) {
                int i = s->cells[u][k];
                if (!v->g[i] && sv_cand(s, i) & (h & -h)) {
                    sv_put(s, i, low(h)), ++placed;
                    break;
                }
            }
    }
    return v->n == 81 ? 1 : placed ? 0 : -1;
}

/* ---- the generator ---- */

static void gen_fill(struct sudoku *s) {
    static const unsigned char none[81];
    int work = 0;
    sv_load(s, none, 1, &work);
    s->gphase = G_FILL, s->gpair = 0;
}

/* The generator's next work, at most work of it: a full grid, then its pairs (i, 80 - i) emptied
 * in a random order while the level's test holds, until the level's clues are reached or no pair
 * is left; then the level's last test, which may ask for a fresh grid (S_TRIES, S_LATE). The work
 * left, under 0 by what the last piece overran; the puzzle is in puz and its solution in gsol at
 * G_DONE. */
static int gen_run(struct sudoku *s, int work) {
    struct solver *v = &s->sv;
    int lv = s->glevel, given = work;
    while (work > 0 && s->gphase != G_DONE) {
        int a = s->order[s->gpair < 41 ? s->gpair : 0], r;
        if (s->gphase == G_FILL) {
            if (!sv_search(s, &work, &s->rng)) break;
            for (int i = 0; i < 81; ++i) s->gsol[i] = s->puz[i] = v->g[i];
            for (int k = 0; k < 41; ++k) { /* 0-40 shuffled as they go in */
                int j = (int)(rng(&s->rng) % (unsigned)(k + 1));
                s->order[k] = s->order[j], s->order[j] = (unsigned char)k;
            }
            s->gclues = 81, s->gphase = G_PICK;
        } else if (s->gphase == G_PICK) {
            if (s->gpair == 41 || s->gclues <= target[lv]) {
                sv_load(s, s->puz, 1, &work);
                s->gphase = G_FINAL;
                continue;
            }
            s->puz[a] = s->puz[80 - a] = 0;
            s->gclues -= a == 40 ? 1 : 2;
            sv_load(s, s->puz, 2, &work);
            s->gphase = G_TEST, s->gdeep = 0;
        } else if (s->gphase == G_TEST) {
            /* Gentle: naked singles solve it; Steady: singles. Sharp: singles first, which keep its
             * solutions as they are, then the count to two from where they stopped. */
            if (s->gdeep)
                r = sv_search(s, &work, 0);
            else if ((r = sv_pass(s, lv != GENTLE, &work)) < 0 && lv == SHARP)
                r = 0, s->gdeep = 1;
            else if (r > 0 && lv == SHARP)
                v->found = 1;
            if (!r) continue;
            if (lv == SHARP ? v->found != 1 : r < 0) { /* not this pair: put it back */
                s->puz[a] = s->gsol[a], s->puz[80 - a] = s->gsol[80 - a];
                s->gclues += a == 40 ? 1 : 2;
            }
            ++s->gpair;
            s->gphase = G_PICK;
        } else if (lv == GENTLE)
            s->gphase = G_DONE;
        else if ((r = sv_pass(s, lv == SHARP,
                              &work))) { /* Steady must need hidden singles, Sharp more */
            s->gphase = G_DONE;
            if (r > 0 && ++s->gtries < S_TRIES && s->gwork + (unsigned)(given - work) < S_LATE)
                gen_fill(s);
        }
    }
    s->gwork += (unsigned)(given - work);
    return work;
}

/* ---- the board ---- */

static int digit(const struct sudoku *s, int i) {
    return s->v.clue[i] ? s->v.clue[i] : s->v.ent[i];
}

/* The digits (bit d - 1) in cell i's row, column and box but i, the clues' alone with clues. */
static unsigned seen(const struct sudoku *s, int i, int clues) {
    unsigned m = 0;
    for (int u = 0; u < 3; ++u)
        for (int k = 0; k < 9; ++k) {
            int j = s->cells[s->of[i][u]][k];
            if (j != i) m |= (unsigned)bit(clues ? s->v.clue[j] : digit(s, j));
        }
    return m;
}
static int clash(const struct sudoku *s, int i) {
    return (unsigned)bit(digit(s, i)) & seen(s, i, 0);
}

enum { BG_NONE, BG_SAME, BG_CUR };
enum { K_CLUE = 1, K_ENTRY, K_CLASH };
/* How cell i looks: its box (BG_*) in bits 0-1, its digit's kind (K_*) in 2-3, the digit in 4-7,
 * its notes in 8-16 when it has no digit. */
static unsigned look(const struct sudoku *s, int i) {
    int d = digit(s, i), cd = digit(s, s->v.cur), bg = i == s->v.cur ? BG_CUR : cd && d == cd;
    int kind = !d ? 0 : s->v.clue[i] ? K_CLUE : clash(s, i) ? K_CLASH : K_ENTRY;
    return (unsigned)(bg | kind << 2 | d << 4 | (d ? 0 : s->v.note[i] << 8));
}

/* Each cell's look again; with mark, the changed cells marked: a row's as one rect, or past
 * S_ROWS rows their span as one, since each rect costs its own pass of the page's paint (about
 * 25,000 MIPS instructions, test/patch.py) over and above its pixels. */
static void refresh(struct sudoku *s, int mark) {
    int span[9][2], n = 0, lo = 9, hi = -1, top = 9, end = -1;
    for (int r = 0; r < 9; ++r) {
        int a = 9, b = -1;
        for (int c = 0; c < 9; ++c) {
            unsigned k = look(s, r * 9 + c);
            if (k != s->key[r * 9 + c]) s->key[r * 9 + c] = k, a = a < c ? a : c, b = c;
        }
        if (b < 0) continue;
        span[n][0] = r * 16 + a, span[n++][1] = b; /* the row and its first cell, its last */
        lo = lo < a ? lo : a, hi = hi > b ? hi : b, top = top < r ? top : r, end = r;
    }
    for (int k = 0; mark && k < n; ++k) {
        int r = span[k][0] >> 4, a = span[k][0] & 15, b = span[k][1];
        if (n > S_ROWS) r = top, a = lo, b = hi, k = n; /* one rect for them all */
        eng_dirty(s->x0 + a * s->p, s->y0 + r * s->p, (b - a + 1) * s->p + 1,
                  ((n > S_ROWS ? end : r) - r + 1) * s->p + 1);
    }
}

static void ring_dirty(const struct sudoku *s) {
    eng_dirty(s->rx - S_RR - 1, s->ry - S_RR - 1, 2 * S_RR + 3, 2 * S_RR + 3);
}
static void pick_dirty(const struct sudoku *s, int d) {
    if (d)
        eng_dirty(s->rx + ring_x[d - 1] - S_DISC - 1, s->ry + ring_y[d - 1] - S_DISC - 1,
                  2 * S_DISC + 3, 2 * S_DISC + 3);
}

/* A run of n of one sound, S_SEQ steps apart: the first now. */
static void sound(struct sudoku *s, int kind, int n) {
    eng_sfx(kind);
    s->seq = kind, s->runs = n - 1, s->wait = S_SEQ;
}

/* a puzzle on the board and not yet solved (a solution's first cell is never 0) */
static int started(const struct sudoku *s) { return s->v.sol[0] && !s->v.done; }

static void to(struct sudoku *s, int mode) {
    s->mode = mode, s->ring = 0, s->hold = 0;
    eng_dirty_all();
    refresh(s, 0);
}

/* The ring opened on the cursor's cell, its centre moved in until the whole disc is on the sheet
 * and inside the glass (the centre in the panel's middle, 80 px in from each corner's edges); the
 * cell's entry picked, or the last digit placed, or the first the clues leave. */
static void open_ring(struct sudoku *s) {
    unsigned ok = ~seen(s, s->v.cur, 1) & 0x1ff;
    int d = s->v.ent[s->v.cur] ? s->v.ent[s->v.cur] : s->last;
    int x = s->x0 + s->v.cur % 9 * s->p + s->p / 2, y = s->y0 + s->v.cur / 9 * s->p + s->p / 2;
    int top = 80 - (320 - s->h), bottom = s->h - 80;
    top = top > S_RR + 1 ? top : S_RR + 1,
    bottom = bottom < s->h - S_RR - 1 ? bottom : s->h - S_RR - 1;
    s->rx = x < 80 ? 80 : x > ENG_W - 80 ? ENG_W - 80 : x;
    s->ry = y < top ? top : y > bottom ? bottom : y;
    s->ring = 1;
    s->pick = (unsigned)bit(d) & ok ? d : ok ? low(ok) : 0;
    ring_dirty(s);
}

static void finished(struct sudoku *s) {
    unsigned *best = &s->v.best[s->v.level];
    s->record = !*best || s->v.elapsed < *best;
    if (s->record) *best = s->v.elapsed;
    s->v.done = 1;
    to(s, DONE);
    sound(s, ENG_SFX_TAP, 3);
    /* the puzzle's end, not a frame of entry: the time reaches the card now */
    s->dirty = !eng_save("sudoku", &s->v, sizeof s->v, S_MAGIC);
}

/* d into the cursor's cell, the ring shut: a tap, the alert for a clash, three taps to finish. */
static void place(struct sudoku *s, int d) {
    int i = s->v.cur, k = 0;
    s->ring = 0;
    ring_dirty(s);
    if (!d || s->v.ent[i] == d) return;
    s->v.ent[i] = (unsigned char)d, s->last = d;
    while (k < 81 && digit(s, k) == s->v.sol[k]) ++k;
    if (k == 81)
        finished(s);
    else
        sound(s, clash(s, i) ? ENG_SFX_ALERT : ENG_SFX_TAP, 1);
}

static void play(struct sudoku *s, const struct eng_input *in) {
    int i = s->v.cur;
    if (s->ring) {
        unsigned ok = ~seen(s, i, 1) & 0x1ff;
        int pick = s->pick, dx = in->tx - s->rx, dy = in->ty - s->ry, hit = 0;
        for (int n = in->ticks < 0 ? -in->ticks : in->ticks; n-- && ok;) /* the next it can take */
            do pick = (pick + (in->ticks < 0 ? 7 : 0)) % 9 + 1;
            while (!(bit(pick) & ok));
        if (pick != s->pick) pick_dirty(s, s->pick), pick_dirty(s, pick), s->pick = pick;
        for (int d = 1; d <= 9; ++d) { /* the ring's digit under the finger */
            int x = dx - ring_x[d - 1], y = dy - ring_y[d - 1];
            if (x * x + y * y <= (S_DISC + 3) * (S_DISC + 3)) hit = d;
        }
        if (in->pressed & ENG_TOUCH) {
            if (bit(hit) & ok)
                place(s, hit);
            else if (!hit && dx * dx + dy * dy > S_RR * S_RR)
                s->ring = 0, ring_dirty(s);
        } else if (in->pressed & ENG_CENTRE)
            place(s, s->pick);
        else if (in->pressed & (ENG_PREV | ENG_NEXT)) /* shut, nothing placed */
            s->ring = 0, ring_dirty(s);
        else if (in->pressed & ENG_PLAY && s->pick) {
            s->v.note[i] ^= (unsigned short)bit(s->pick);
            pick_dirty(s, s->pick);
            eng_sfx(ENG_SFX_TICK);
        }
        return;
    }
    if (in->fast) i = ((i + in->fast) % 81 + 81) % 81;
    if (in->pressed & (ENG_PREV | ENG_NEXT)) { /* a box along, its place in the box kept */
        int b = (s->of[i][2] - 18 + (in->pressed & ENG_NEXT ? 1 : 8)) % 9;
        i = s->cells[18 + b][i / 9 % 3 * 3 + i % 3];
    }
    int c = (in->tx - s->x0) / s->p, r = (in->ty - s->y0) / s->p, tap = in->pressed & ENG_TOUCH;
    tap = tap && in->tx >= s->x0 && in->ty >= s->y0 && c < 9 && r < 9; /* on a cell */
    if (tap) i = r * 9 + c;
    s->v.cur = (unsigned char)i;
    if (!s->v.clue[i] && (in->pressed & ENG_CENTRE || tap)) open_ring(s);
    if (in->pressed & ENG_PLAY) s->hold = 1;
    if (s->hold && in->held & ENG_PLAY && !(in->released & ENG_PLAY) && ++s->hold >= S_HOLD)
        to(s, CHOOSE); /* held: the levels, the puzzle kept */
    else if (s->hold &&
             in->released & ENG_PLAY) { /* a short press: the entry, else the notes, cleared */
        s->hold = 0;
        if (s->v.ent[i])
            s->v.ent[i] = 0;
        else
            s->v.note[i] = 0;
    }
}

static int rows_y(const struct sudoku *s) { return s->h / 2 - (3 * S_ROW + 24) / 2; }

static int step(void *state, const struct eng_input *in) {
    struct sudoku *s = state;
    int y = rows_y(s) + 24;
    if (s->runs && !--s->wait) eng_sfx(s->seq), s->wait = S_SEQ, --s->runs;
    if (s->mode == PLAY) {
        unsigned t = s->v.elapsed + 1 + (unsigned)in->rested;
        s->v.elapsed = t > S_TIME_MAX ? S_TIME_MAX : t;
        s->dirty = 1;
        play(s, in);
        if (s->mode == PLAY) refresh(s, 1);
    } else if (s->mode == CHOOSE) {
        int sel = s->sel + in->ticks,
            tap = in->pressed & ENG_TOUCH && in->ty >= y && in->ty < y + 3 * S_ROW;
        sel = tap ? (in->ty - y) / S_ROW : sel < 0 ? 0 : sel > SHARP ? SHARP : sel;
        if (sel != s->sel) eng_dirty(0, y, ENG_W, 3 * S_ROW), s->sel = sel;
        if (in->pressed & ENG_CENTRE || tap) { /* a puzzle of that level, made in slices from now */
            s->mode = MAKE, s->glevel = sel, s->gtries = 0, s->gwork = 0;
            s->rng = rand_below(~0u) | 1;
            gen_fill(s);
            eng_dirty_all();
        } else if (in->pressed & ENG_PLAY && started(s))
            to(s, PLAY);
    } else if (s->mode == MAKE) {
        gen_run(s, S_WORK);
        eng_dirty(40, y + 3 * S_ROW + 8, ENG_W - 80, 2); /* the progress rule */
        if (s->gphase == G_DONE) {                       /* the new puzzle in place of the last */
            for (int i = 0; i < 81; ++i)
                s->v.clue[i] = s->puz[i], s->v.sol[i] = s->gsol[i], s->v.ent[i] = 0,
                s->v.note[i] = 0;
            s->v.level = (unsigned char)s->glevel, s->v.done = 0, s->v.cur = 40, s->v.elapsed = 0;
            s->dirty = 1, s->last = 0;
            to(s, PLAY);
        }
    } else if (in->pressed & (ENG_CENTRE | ENG_TOUCH)) {
        s->sel = s->v.level;
        to(s, CHOOSE);
    }
    return s->mode == MAKE || s->runs || s->hold;
}

/* A saved puzzle whose solution is a whole grid and whose clues, entries and notes fit it. */
static int sane(const struct sudoku *s) {
    const struct save *v = &s->v;
    int bad = v->level >= LEVELS || v->done > 1 || v->cur > 80 || v->elapsed > S_TIME_MAX;
    for (int k = 0; k < LEVELS; ++k) bad |= v->best[k] > S_TIME_MAX;
    for (int u = 0; u < 27; ++u) {
        unsigned all = 0;
        for (int k = 0; k < 9; ++k) all |= 1u << v->sol[s->cells[u][k]];
        bad |= all != 0x3fe;
    }
    for (int i = 0; i < 81; ++i)
        bad |= (v->clue[i] && (v->clue[i] != v->sol[i] || v->ent[i])) || v->ent[i] > 9 ||
               v->note[i] > 0x1ff;
    return !bad;
}

static void init(void *state, int h) {
    struct sudoku *s = state;
    s->h = h, s->p = (h - 10) / 9 > 30 ? 30 : (h - 10) / 9;
    s->x0 = (ENG_W - 9 * s->p - 1) / 2, s->y0 = (h - 9 * s->p - 1) / 2;
    for (int i = 0; i < 81; ++i) {
        int r = i / 9, c = i % 9, b = r / 3 * 3 + c / 3;
        s->of[i][0] = (unsigned char)r, s->of[i][1] = (unsigned char)(9 + c),
        s->of[i][2] = (unsigned char)(18 + b);
        s->cells[r][c] = s->cells[9 + c][r] = s->cells[18 + b][r % 3 * 3 + c % 3] =
            (unsigned char)i;
    }
    if (eng_load("sudoku", &s->v, sizeof s->v, S_MAGIC) && !sane(s)) /* a save that no game made */
        for (unsigned k = 0; k < sizeof s->v; ++k) ((unsigned char *)&s->v)[k] = 0;
    s->sel = s->v.level;
    to(s, started(s) ? PLAY : CHOOSE);
}

/* steps as m:ss, the minutes as many as there are */
static char *clock(char *out, unsigned steps) {
    unsigned t = steps / ENG_HZ;
    char d[12], *p = d + sizeof d;
    *--p = 0, *--p = (char)('0' + t % 10), *--p = (char)('0' + t / 10 % 6), *--p = ':';
    t /= 60;
    do *--p = (char)('0' + t % 10);
    while (t /= 10);
    while ((*out = *p++)) ++out;
    return out;
}
static char *word(char *out, const char *w) {
    while ((*out = *w++)) ++out;
    return out;
}
static void text(struct eng_surface *sf, const char *t, int x, int y, int h, int px, unsigned rgb,
                 int align) {
    eng_text(sf, t, x, y, h, (unsigned)px, rgb, align);
}

static void board(const struct sudoku *s, struct eng_surface *sf) {
    int p = s->p, g = 9 * p + 1, q = (p - 1) / 3; /* q: a note's third of a cell */
    for (int i = 0; i < 81; ++i) {
        unsigned k = s->key[i];
        int x = s->x0 + (s->of[i][1] - 9) * p + 1, y = s->y0 + s->of[i][0] * p + 1, bg = k & 3,
            kind = k >> 2 & 3;
        char t[2] = { (char)('0' + (k >> 4 & 15)), 0 };
        if (x >= sf->x1 || y >= sf->y1 || x + p <= sf->x0 || y + p <= sf->y0) continue;
        if (bg) eng_fill(sf, x, y, p - 1, p - 1, bg == BG_CUR ? sty.cursor : sty.same);
        if (kind)
            text(sf, t, x + (p - 1) / 2, y, p - 1, p >= 29 ? sty.digit_big_px : sty.digit_px,
                 bg == BG_CUR      ? sty.on_cursor
                 : kind == K_ENTRY ? sty.entry
                 : kind == K_CLUE  ? sty.clue
                                   : sty.clash,
                 1);
        for (int j = 0; j < 9; ++j) /* a note: a 2 px dot of a 3 x 3 */
            if (k >> (8 + j) & 1)
                eng_fill(sf, x + (j % 3) * q + q / 2, y + (j / 3) * q + q / 2, 2, 2,
                         bg == BG_CUR ? sty.on_cursor : sty.note);
    }
    for (int k = 0; k <= 9; ++k) { /* the cells' rules; every third, the boxes' */
        unsigned ink = k % 3 ? sty.rule : sty.box;
        eng_fill(sf, s->x0 + k * p, s->y0, 1, g, ink);
        eng_fill(sf, s->x0, s->y0 + k * p, g, 1, ink);
    }
    for (int k = 0; k <= 9; k += 3) /* the boxes' over the crossings */
        eng_fill(sf, s->x0 + k * p, s->y0, 1, g, sty.box);
}

static void ring(const struct sudoku *s, struct eng_surface *sf) {
    unsigned no = seen(s, s->v.cur, 1), notes = s->v.note[s->v.cur];
    /* the disc a row of pixels at a time, the rows being painted only: eng_disc smooths every pixel
     * of its box, which for this one cost more than the rest of a frame (test/patch.py) */
    int lo = sf->y0 - s->ry, hi = sf->y1 - 1 - s->ry;
    for (int dy = lo < -S_RR ? -S_RR : lo; dy <= (hi > S_RR ? S_RR : hi); ++dy) {
        int w = (int)eng_sqrt((unsigned long long)(S_RR * S_RR - dy * dy));
        eng_fill(sf, s->rx - w, s->ry + dy, 2 * w + 1, 1, sty.ring);
    }
    for (int d = 1; d <= 9; ++d) {
        int x = s->rx + ring_x[d - 1], y = s->ry + ring_y[d - 1];
        char t[2] = { (char)('0' + d), 0 };
        if (d == s->pick) eng_disc(sf, FX(x) + FX(1) / 2, FX(y) + FX(1) / 2, FX(S_DISC), sty.pick);
        text(sf, t, x + 1, y - S_DISC, 2 * S_DISC + 1, sty.ring_px,
             (unsigned)bit(d) & no ? sty.cannot : sty.can, 1);
        if ((unsigned)bit(d) & notes) /* noted: a dot inside the ring, toward its centre */
            eng_fill(sf, s->rx + ring_x[d - 1] * 5 / 8 - 1, s->ry + ring_y[d - 1] * 5 / 8 - 1, 2, 2,
                     sty.note);
    }
}

static void levels(const struct sudoku *s, struct eng_surface *sf) {
    char t[24];
    int y = rows_y(s);
    text(sf, "New puzzle", 56, y, 24, sty.head_px, sty.head, 0);
    for (int k = 0; k < LEVELS; ++k) {
        int ry = y + 24 + k * S_ROW, on = k == s->sel;
        if (on) eng_round(sf, 40, ry, ENG_W - 80, S_ROW, sty.bar_r, sty.bar);
        text(sf, names[k], 56, ry, S_ROW, sty.name_px, sty.name, 0);
        if (s->v.best[k])
            clock(word(t, "Best "), s->v.best[k]),
                text(sf, t, ENG_W - 56, ry, S_ROW, sty.best_px, on ? sty.name : sty.best, 2);
    }
    y += 24 + 3 * S_ROW + 8;
    if (s->mode == MAKE) { /* the progress rule: the pairs tried */
        eng_fill(sf, 40, y, ENG_W - 80, 2, sty.track);
        eng_fill(sf, 40, y, (ENG_W - 80) * s->gpair / 41, 2, sty.fill);
    }
    text(sf,
         s->mode == MAKE ? "Making a puzzle"
         : started(s)    ? "Play: back to the puzzle"
                         : "Centre to start",
         ENG_W / 2, y + 8, 24, sty.head_px, sty.head, 1);
}

/* The finish: the time, the best or "New best", the level, and the way on; its lines' places,
 * sizes and colours. */
static void finish(const struct sudoku *s, struct eng_surface *sf) {
    static const struct {
        unsigned char dy, h, px;
        unsigned rgb;
    } line[4] = { { 0, 30, 22, 0xffffff },
                  { 32, 24, 18, 0xababab },
                  { 58, 22, 15, 0x858585 },
                  { 84, 22, 15, 0x858585 } };
    char a[16], b[24];
    const char *t[4] = { a, b, names[s->v.level], "Centre: new puzzle" };
    clock(a, s->v.elapsed);
    if (s->record)
        word(b, "New best");
    else
        clock(word(b, "Best "), s->v.best[s->v.level]);
    for (int k = 0; k < 4; ++k)
        text(sf, t[k], ENG_W / 2, s->h / 2 - 60 + line[k].dy, line[k].h, line[k].px, line[k].rgb,
             1);
}

static void draw(const void *state, struct eng_surface *sf) {
    const struct sudoku *s = state;
    eng_fill(sf, sf->x0, sf->y0, sf->x1 - sf->x0, sf->y1 - sf->y0, sty.back);
    if (s->mode == PLAY) {
        board(s, sf);
        if (s->ring) ring(s, sf);
    } else if (s->mode == DONE)
        finish(s, sf);
    else
        levels(s, sf);
}

/* The puzzle in progress and the bests, when anything changed since they were last written. */
static void pause(void *state) {
    struct sudoku *s = state;
    if (s->dirty && s->v.sol[0]) s->dirty = !eng_save("sudoku", &s->v, sizeof s->v, S_MAGIC);
}

const struct eng_game eng_sudoku = { "Sudoku", sizeof(struct sudoku), ENG_STILL, init, step, draw,
                                     pause };
