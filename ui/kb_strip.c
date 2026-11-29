/* The letter strip (docs/oled-design.md#text-entry), the keyboard the wheel alone types on: q2ui's own of today's
 * payload's (patch/search_strip.c), one of the kinds a text entry opens (ui/kb.h, ui/entry.c).
 *
 * The strip is one loop the wheel walks, its stops: the set switcher docked at the pill's left (abc,
 * ABC, 123, #+=: every printable ASCII character between them), the set's characters and a space,
 * and the return key docked at its right, a circle as tall as the strip. The run of characters
 * starts at its first and scrolls only when the highlight comes within a cell of an edge, its
 * letters fading out where more of the set lies past that edge. One turn of the wheel (ticks closer
 * than the entry's GESTURE_MS, kb_turn_cont) stops at either end, the switcher or the return key; a new
 * turn goes on round to the other.
 *
 * A number (ENTRY_NUMBER, an EQ band's Frequency or Q): the 123 set alone, its digits and a point, with no
 * space and no switch (the switcher shows 123 and Centre on it does nothing).
 *
 * Centre types the highlighted character at the text's cursor, cycles the set on the switcher
 * (the highlight stays there) and submits on the return key.
 *
 * The key pop: when the wheel or a drag lands on a character, or a tap types one, its key grows a
 * bubble holding it large (the payload's images, tools/art.py pop_images, drawn again here with the
 * engine's shapes and text); it goes POP_MS after the last step, and a spin faster than POP_FAST_MS
 * a step shows none until it stops, then one.
 *
 * Search's strip can be thinned (--strip-thin on, off unless asked): the letters that cannot follow the text
 * typed (kb_follow, ui/kb_prior.c: the same answer the QWERTY prior takes) are left off the abc and ABC runs, and
 * the space with them where it cannot follow, so the wheel walks only what finds a song. The highlight stays on
 * the character it was on if that still follows, else goes to the next one that does. Where nothing is known (no
 * text yet, no answer yet, nothing follows) the run is whole.
 *
 * Touch: a tap on a character types it, on the switcher cycles the set and on the return key
 * submits; a drag along the strip moves the highlight a cell per CELL px and types nothing. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kb.h"

/* The strip on the screen (search_strip.c SS_*, its sheet's y plus the 58 px status row): a pill from
 * x 40 to 335 and y 254 to 288 with 17 px corners */
#define STRIP_X 40
#define STRIP_RX 335
#define STRIP_Y 254
#define STRIP_H 34
#define STRIP_R 17
#define CHIP_R 96                     /* the set switcher, docked at the pill's left, to x 96 */
#define RET_L (STRIP_RX - STRIP_H)    /* the return key, a circle docked at its right */
#define RUN_L 100                     /* the run of characters between them, its first cell PAD in */
#define RUN_R (RET_L - 4)
#define PAD 6
#define CELL 19                                   /* a character's cell, and a drag's step */
#define VISIBLE ((RUN_R - RUN_L - PAD) / CELL)    /* cells in the run: 10 */
#define KEY_IN 5    /* the lit key, 18 px wide, KEY_IN in from the strip's top and bottom, 5 px corners */
#define KEY_W 18
#define FADE 22     /* the run's letters fade out over this at an edge with more past it */
#define TAP 8       /* a touch that moves less than this is a tap */
#define MARK_PX 20  /* the return key's mark, on a 24-unit grid (tools/art.py RETURN_MARKS) drawn 20 px */
/* The key pop (tools/art.py POP_*): a 30 px head with 9 px corners, its sides running an S-curve over
 * POP_NECK px down to the key, 18 by 24 with 5 px corners, the lit key's own box; the big character
 * Inter Medium 24 white, its middle 2 px under the head's; the key's own character under it white at
 * 60%. */
#define POP_W 30
#define POP_H 66
#define POP_HEAD 30
#define POP_HEAD_R 9
#define POP_NECK 18
#define POP_KEY_H 24
#define POP_ECHO 154 /* 60% of 256 */
#define POP_MS 300      /* the pop goes this long after the wheel's last step */
#define POP_FAST_MS 125 /* steps closer than this, 8 a second, are a spin: no pop until it stops */

typedef struct {
    int numbers;                /* a number's run: KB_NUMBER_CHARS, no space, no switch */
    int ret;                    /* the return key's mark, ENTRY_GO or ENTRY_SAVE */
    int stop, set, off, halted; /* the highlight's stop, the set, the run's first cell shown; a turn stopped at an end */
    int pop;                    /* the pop: 0 none, 1 shown, 2 inside a spin, shown when it stops */
    uint64_t pop_due, pop_step_at;
    int touch, down_x, down_y, swiped; /* a finger on the strip: where it went down, cells it moved */
    /* --strip-thin: the letters of a set that can follow the text (thin), whether the space can (space), and what they were made for */
    int thinned, space, tmade, tcaret, tset;
    unsigned tgen;
    char thin[27], ttext[ENTRY_MAX + 1];
} strip_st;

static const char *run_chars(const strip_st *s) {
    return s->numbers ? KB_NUMBER_CHARS : s->thinned ? s->thin : kb_layer_chars[s->set];
}
/* the set's characters, then the space (none in a number, or where thinned and it cannot follow) */
static int run_len(const strip_st *s) { return (int)strlen(run_chars(s)) + (!s->numbers && (!s->thinned || s->space)); }
static int stops(const strip_st *s) { return run_len(s) + 2; } /* the switcher (0), the run's entries (1 on), the return key */
static int on_ret(const strip_st *s) { return s->stop == stops(s) - 1; }
static int in_run(const strip_st *s) { return s->stop > 0 && !on_ret(s); }
static char char_of(const strip_st *s, int e) { return e < (int)strlen(run_chars(s)) ? run_chars(s)[e] : ' '; }
static int cell_x(const strip_st *s, int e) { return RUN_L + PAD + (e - s->off) * CELL; }
static uint64_t ms_us(unsigned ms) { return (uint64_t)ms * 1000u; }

/* The run kept about the highlight: shown from its first entry, scrolled only to keep the highlight a
 * cell in from either edge. */
static void follow(strip_st *s) {
    if (!in_run(s)) return;
    int r = s->stop - 1, most = run_len(s) - VISIBLE;
    if (r < s->off + 1) s->off = r - 1 > 0 ? r - 1 : 0;
    if (r > s->off + VISIBLE - 2) s->off = r - VISIBLE + 2 < most ? r - VISIBLE + 2 : most;
    if (s->off < 0) s->off = 0;
}

/* A step of the highlight, by the wheel or a drag (or a tap's character): the pop at once, or, inside
 * a spin, once it stops. */
static void pop_step(strip_st *s) {
    uint64_t now = ui_time();
    int spin = s->pop_step_at && now - s->pop_step_at < ms_us(POP_FAST_MS);
    s->pop_step_at = now ? now : 1; /* 0 is none, and a stamp is never ahead of now */
    s->pop = spin ? 2 : 1;
    s->pop_due = now + ms_us(spin ? POP_FAST_MS : POP_MS);
}
/* the pop shows over a character the strip's highlight is on, not the space (it has no big form) */
static int popping(const strip_st *s, const kb_host *h) {
    return s->pop == 1 && kb_shown(h) && in_run(s) && char_of(s, s->stop - 1) != ' ';
}

/* The highlight a stop on round the loop, dir 1 or -1. A tick of the turn that stopped on the switcher
 * or the return key (cont: closer than a turn's gap to the one before) goes nowhere; a new turn goes on. */
static int turn(strip_st *s, int dir, int cont) {
    if (s->halted && cont) return 0;
    s->stop = ((s->stop + dir) % stops(s) + stops(s)) % stops(s);
    s->halted = !s->stop || on_ret(s);
    follow(s);
    if (in_run(s)) pop_step(s);
    return 1;
}

/* Centre on the strip: the switcher's next set, the highlight staying on it; the return key's submit
 * (KB_CLOSED: the page closed); the character typed. */
static int centre(strip_st *s, kb_host *h) {
    if (!s->stop) {
        if (!s->numbers) s->set = (s->set + 1) % KB_LAYERS, s->off = 0; /* a number's set stays */
    } else if (on_ret(s))
        return kb_submit(h) ? KB_CLOSED : KB_TOOK;
    else
        kb_type(h, char_of(s, s->stop - 1));
    return KB_TOOK;
}

/* A finger on the strip: a drag moves the highlight (CELL px a stop, as one turn), a tap types,
 * cycles the set or submits by where it went down. */
static int finger(strip_st *s, kb_host *h, const input_t *e) {
    if (e->type == IN_TOUCH_DOWN) {
        s->touch = 1, s->down_x = e->x, s->down_y = e->y, s->swiped = 0;
        return KB_TOOK;
    }
    if (!s->touch) return KB_IGNORED;
    int dx = e->x - s->down_x, dy = e->y - s->down_y, tap = abs(dx) < TAP && abs(dy) < TAP;
    if (e->type == IN_TOUCH_UP && e->value) return s->touch = 0, KB_TOOK; /* taken away: over, no tap */
    if (!tap) { /* the finger drags the run: to the left, on along it */
        int cells = -dx / CELL;
        for (int i = 0; i < abs(cells - s->swiped); ++i) turn(s, cells > s->swiped ? 1 : -1, s->swiped || i);
        s->swiped = cells;
    }
    if (e->type == IN_TOUCH_MOVE) return KB_TOOK;
    int x = s->down_x;
    s->touch = 0;
    if (!tap) return KB_TOOK;
    if (x < STRIP_X || x >= STRIP_RX) {
        /* off the pill */
    } else if (x < CHIP_R) { /* the switcher: the next set */
        s->stop = 0, s->halted = 1;
        centre(s, h);
    } else if (x >= RET_L) { /* the return key: submitted */
        s->stop = stops(s) - 1, s->halted = 1;
        return kb_submit(h) ? KB_CLOSED : KB_TOOK;
    } else if (x >= RUN_L + PAD && x < RUN_R) {
        int c = (x - RUN_L - PAD) / CELL + s->off;
        if (c < run_len(s) && c < s->off + VISIBLE) {
            s->stop = c + 1, s->halted = 0;
            follow(s);
            pop_step(s);
            kb_type(h, char_of(s, c));
        }
    }
    return KB_TOOK;
}

/* The thinned run for the text as it is (--strip-thin), made again when the text, its cursor, the set or q2libd's answer
 * is not what it was made for. The highlight is kept on its character, else moved to the next of the run that is after it. */
static void thin_step(strip_st *s, const kb_host *h) {
    if (!kb_strip_thin || s->numbers || kb_opts(h)->mode != ENTRY_SEARCH) return;
    int caret;
    const char *text = kb_text(h, &caret);
    if (s->tmade && caret == s->tcaret && s->tset == s->set && s->tgen == kb_prior_gen() && !strcmp(text, s->ttext)) return;
    snprintf(s->ttext, sizeof s->ttext, "%s", text);
    s->tmade = 1, s->tcaret = caret, s->tset = s->set, s->tgen = kb_prior_gen();
    char was = in_run(s) ? char_of(s, s->stop - 1) : 0;
    unsigned char can[KB_PRIOR_N];
    int thin = (s->set == KB_LOWER || s->set == KB_UPPER) && caret > 0 && kb_follow(text, caret, can), n = 0;
    if (thin) {
        for (const char *c = kb_layer_chars[s->set]; *c; ++c)
            if (can[*c - (s->set == KB_LOWER ? 'a' : 'A') + 1]) s->thin[n++] = *c;
        s->thin[n] = 0;
        thin = n > 0 || can[0]; /* a run of nothing is no answer */
    }
    s->thinned = thin, s->space = thin && can[0];
    if (!was) return;
    int len = run_len(s), at = -1;
    for (int i = 0; i < len && at < 0; ++i)
        if (char_of(s, i) == was) at = i;
    for (int i = 0; i < len && at < 0; ++i) /* it no longer follows: the next letter that does */
        if (char_of(s, i) != ' ' && char_of(s, i) >= was) at = i;
    s->stop = (at < 0 ? len - 1 : at) + 1;
    follow(s);
}

static int strip_event_(void *k, kb_host *h, const input_t *e);
static int strip_event(void *k, kb_host *h, const input_t *e) {
    strip_st *s = k;
    thin_step(s, h);
    int r = strip_event_(k, h, e);
    if (r != KB_CLOSED) thin_step(s, h); /* a character typed changes what follows */
    return r;
}
static int strip_event_(void *k, kb_host *h, const input_t *e) {
    strip_st *s = k;
    if (e->type == IN_TICK) {
        if (!turn(s, e->value, kb_turn_cont(h))) return KB_IGNORED;
        ui_click(0);
        return KB_TOOK;
    }
    if (e->type == IN_TOUCH_DOWN || e->type == IN_TOUCH_MOVE || e->type == IN_TOUCH_UP) return finger(s, h, e);
    if (e->type == IN_KEY_UP && e->value == KEY_UI_CENTRE) return centre(s, h);
    return KB_IGNORED;
}

/* shut: the pop and a finger on the strip end */
static void strip_shut(void *k) {
    strip_st *s = k;
    s->pop = 0, s->touch = 0;
}

/* the pop's coming and going */
static uint64_t strip_step(void *k, kb_host *h, uint64_t now) {
    strip_st *s = k;
    thin_step(s, h);
    if (!s->pop) return 0;
    if (now >= s->pop_due) {
        s->pop = s->pop == 2 ? 1 : 0;
        if (s->pop) s->pop_due = now + ms_us(POP_MS);
        kb_changed(h);
    }
    return s->pop ? s->pop_due : 0;
}

static void text_mid(const char *str, int face, int px, float x, float mid, int max, int centred, uint32_t rgb, unsigned alpha) {
    run_t r;
    run_make(&r, face, px, str, max);
    run_draw(&r, centred ? x - r.w / 2 : x, mid - px / 2.0f, rgb, alpha);
}

/* Run entry e in its cell from x: its character, or the space's open box under the line (the
 * keyboard's), at alpha; the space's box takes the fade by its middle, as the letters take it by the
 * column (fade_set). */
static void letter(const strip_st *s, int e, int x, uint32_t rgb, unsigned alpha) {
    char c[2] = { char_of(s, e), 0 };
    float cy = STRIP_Y + STRIP_H / 2.0f;
    if (*c == ' ') {
        int fl = s->off > 0, fr = s->off + VISIBLE < run_len(s), m = x + CELL / 2;
        float a = 1;
        if (fl && m < RUN_L + FADE) a = (float)(m - RUN_L) / FADE;
        if (fr && m > RUN_R - FADE) a = (float)(RUN_R - m) / FADE;
        a = clampf(a, 0, 1) * (float)alpha / 256;
        fill_round((rectf_t){ x + 4, cy + 4, 11, 2 }, 0, 0, rgb, a, 0);
        fill_round((rectf_t){ x + 4, cy, 2, 4 }, 0, 0, rgb, a, 0);
        fill_round((rectf_t){ x + 13, cy, 2, 4 }, 0, 0, rgb, a, 0);
        return;
    }
    text_mid(c, FACE_REGULAR, TYPE(17), x + CELL / 2.0f, cy, CELL, 1, rgb, alpha);
}

/* The return key's mark on the 24-unit grid at x, y, MARK_PX across: an arrow right (go), a check
 * (save); round caps, as the mock-up's strokes. */
static void ret_mark(int kind, float x, float y, uint32_t rgb) {
    float k = MARK_PX / 24.0f;
#define LINE(a, b, c, d, w) stroke_line(x + (a) * k, y + (b) * k, x + (c) * k, y + (d) * k, (w) * k, rgb, 1)
    if (kind == ENTRY_SAVE) {
        LINE(5.5f, 12.5f, 9.7f, 16.7f, 2.6f);
        LINE(9.7f, 16.7f, 18.5f, 7.8f, 2.6f);
    } else {
        LINE(5, 12, 19, 12, 2.4f);
        LINE(13.5f, 6.5f, 19, 12, 2.4f);
        LINE(19, 12, 13.5f, 17.5f, 2.4f);
    }
#undef LINE
}

/* The bubble over the lit cell: the head with the character large, the neck's S-curve a row at a time
 * (each row's half-width eased from the head's to the key's), the key, and its echo on the key. */
static void pop_draw(const strip_st *s, uint32_t accent) {
    int e = s->stop - 1, x = cell_x(s, e);
    float bx = x - (POP_W - KEY_W) / 2.0f, by = STRIP_Y + KEY_IN + POP_KEY_H - POP_H, cx = bx + POP_W / 2.0f;
    fill_round((rectf_t){ bx, by, POP_W, POP_HEAD }, POP_HEAD_R, 0, accent, 1, 0);
    for (int i = 0; i < POP_NECK; ++i) {
        float t = (i + 0.5f) / POP_NECK, hw = POP_W / 2.0f - (POP_W - KEY_W) / 2.0f * t * t * (3 - 2 * t);
        fill_round((rectf_t){ cx - hw, by + POP_HEAD + i, 2 * hw, 1 }, 0, 0, accent, 1, 0);
    }
    fill_round((rectf_t){ (float)x, STRIP_Y + KEY_IN, KEY_W, POP_KEY_H }, 5, 0, accent, 1, 0);
    char c[2] = { char_of(s, e), 0 };
    text_mid(c, FACE_MEDIUM, TYPE(24), cx, by + POP_HEAD / 2.0f + 2, POP_W, 1, tok(TOK_ON_ACCENT), 256);
    letter(s, e, x, tok(TOK_ON_ACCENT), POP_ECHO);
}

/* The strip: a pill in the raised grey; the set switcher, its set's name on a pill in the second
 * raised grey, the accent's while the highlight is on it; the return key, an accent circle with its
 * mark in white, turned to a white circle with the mark in the accent while the highlight is on it;
 * between them the run, the lit cell on an accent key (or under its pop). */
static void strip_draw(const void *k, const kb_host *h) {
    const strip_st *s = k;
    uint32_t accent = RGB_ACCENT, white = tok(TOK_ON_ACCENT), primary = tok(TOK_PRIMARY);
    fill_round((rectf_t){ STRIP_X, STRIP_Y, STRIP_RX - STRIP_X, STRIP_H }, STRIP_R, 0, tok(TOK_RAISED), 1, 0);
    int lit = in_run(s) ? s->stop - 1 : -1, pop = popping(s, h), run = run_len(s);
    fade_set(RUN_L, RUN_R, s->off > 0 ? FADE : 0, s->off + VISIBLE < run ? FADE : 0);
    for (int e = s->off; e < run && e < s->off + VISIBLE; ++e) {
        int x = cell_x(s, e);
        if (e == lit && pop) continue; /* pop_draw draws the cell */
        if (e == lit) fill_round((rectf_t){ (float)x, STRIP_Y + KEY_IN, KEY_W, STRIP_H - 2 * KEY_IN }, 5, 0, accent, 1, 0);
        letter(s, e, x, e == lit ? white : primary, 256);
    }
    fade_clear();
    int chip = !s->stop;
    fill_round((rectf_t){ STRIP_X, STRIP_Y, CHIP_R - STRIP_X, STRIP_H }, STRIP_R, 0, chip ? accent : tok(TOK_RAISED_2), 1, 0);
    text_mid(kb_layer_names[s->set], FACE_MEDIUM, TYPE(16), (STRIP_X + CHIP_R) / 2.0f, STRIP_Y + STRIP_H / 2.0f, CHIP_R - STRIP_X, 1,
             chip ? white : primary, 256);
    int ret = on_ret(s);
    fill_disc(RET_L + STRIP_H / 2.0f, STRIP_Y + STRIP_H / 2.0f, STRIP_H / 2.0f, ret ? white : accent, 1);
    ret_mark(s->ret, RET_L + (STRIP_H - MARK_PX) / 2.0f, STRIP_Y + (STRIP_H - MARK_PX) / 2.0f, ret ? accent : white);
    if (pop) pop_draw(s, accent);
}

/* the strip with the pop's room over it */
static rect_t strip_rect(const void *k) {
    (void)k;
    return (rect_t){ STRIP_X, STRIP_Y + KEY_IN + POP_KEY_H - POP_H, STRIP_RX - STRIP_X, POP_H - KEY_IN - POP_KEY_H + STRIP_H };
}

static void strip_place(int mode, kb_place *p) {
    (void)mode;
    *p = (kb_place){ .top = STRIP_Y, .tall = 0 };
}
static void *strip_open(kb_host *h) {
    strip_st *s = calloc(1, sizeof *s);
    if (!s) abort(); /* a few words: the entry has no keyboard without them */
    s->numbers = kb_opts(h)->mode == ENTRY_NUMBER, s->ret = kb_opts(h)->ret;
    s->stop = 1;
    if (s->numbers) s->set = KB_DIGITS; /* named 123 */
    return s;
}
/* "stop=N set=S off=O pop=P run=R": the highlight's stop, the set, the run's first cell shown, the pop up, the run's length */
static int strip_trace(const void *k, const kb_host *h, char *out, size_t room) {
    const strip_st *s = k;
    return snprintf(out, room, "stop=%d set=%d off=%d pop=%d run=%d", s->stop, s->set, s->off, popping(s, h), run_len(s));
}
const kb_kind kb_strip = { .word = "strip",
                           .id = KB_KIND_STRIP,
                           .place = strip_place,
                           .edge_swipe = 1,
                           .open = strip_open,
                           .event = strip_event,
                           .shut = strip_shut,
                           .step = strip_step,
                           .draw = strip_draw,
                           .rect = strip_rect,
                           .trace = strip_trace,
                           .close = free };
