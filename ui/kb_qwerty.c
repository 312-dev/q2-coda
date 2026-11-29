/* The QWERTY keyboard (docs/ui-rewrite.md#text-entry, docs/oled-design.md#text-entry), the keyboard a finger types
 * on and the default kind (ui/kb.h, ui/entry.c). The panel is 375 px, about 40 mm, across, so ten keys a row are
 * 37.5 px, 4 mm, each: smaller than a thumb's spread. What makes it accurate is not the keys' size but how a touch is
 * read:
 *
 * - The decoder (ui/kb_decode.c, ui/kb_prior.c) picks the key a touch meant from where thumbs land (an offset and a
 *   spread) and what is likely next (Search's from the library, a name's from English; a password or a number has
 *   no prior and is read by the touch alone). A touch in a key's core is always that key.
 * - Nothing is typed until the finger lifts. While it is down the key it reads as is lit and a bubble over it shows
 *   its character large, clear of the thumb; a finger that slides SLIDE px off where it came down picks by where it
 *   is from then on (no prior: the eye is on the bubble), and lifting types what the bubble shows. Sliding up off
 *   the keyboard types nothing.
 * - A password's dots hide what was typed, so there the bubble stays ECHO_MS after the finger lifts, over the key it
 *   typed: the one look at a character that will not be seen again.
 * - The wheel corrects: after a tap the key typed stays ringed, a tick steps the character just typed to the key
 *   beside it (on along the row, then the next row), and Centre, or the next touch, accepts it.
 *
 * The wheel alone types too: a tick moves the highlight a key at a time through the keys in reading order and Centre
 * presses the lit one (held, a letter's capital).
 *
 * Layers: the letters, with a shift key (a tap: the next letter a capital; two taps: capitals until the third) and a
 * letter held HOLD_MS for its capital; 123 (the digits and fifteen symbols) and #+= (the other seventeen), so every
 * printable ASCII character is two taps away at most. A name starts its words with a capital (the shift lit by
 * itself at the start and after a space; a tap on it takes it back). A number (ENTRY_NUMBER) has a pad of its own:
 * the digits and a point on keys a quarter of the panel wide.
 *
 * The keys: three rows and a bottom row of the switch (123, abc), the space and the return key, with the erase key
 * at the third row's right, held to go on erasing, sooner each time. The rows are as tall as the screen under the
 * text allows: 52 px under a field or a box, 41 px under Search, whose results keep the rows above (kb_place). The
 * bottom row's keys are drawn inside the glass's round corners, which hide the panel's own. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kb.h"

/* The keyboard's box: from its top (QW_TOP under a field, QW_TOP_SEARCH under Search's results) to QW_FOOT, the panel's
 * whole width; four rows. */
#define QW_TOP 104
#define QW_TOP_SEARCH 148
#define QW_FOOT 312
#define ROWS 4
#define COLS 10
#define UNIT_W ((float)SCREEN_W / COLS) /* a letter key's width: 37.5 px, 4.0 mm */
#define GAP 2                           /* a key's cap is drawn GAP in from its box on every side */
#define CAP_R 8
/* the bottom row's caps, inside the glass's corners (80 px radius: at the keys' foot the corner hides x under 35) */
#define FOOT_L 40
#define FOOT_R (SCREEN_W - FOOT_L)
#define FOOT_SIDE 62 /* the switch's and the return key's width */
#define SLIDE 10      /* px off the press: from here the finger picks by where it is */
#define STICK 0.30f   /* ... and stays on its key until it is this share of a key past its edge */
#define CANCEL_UP 56  /* px above the keyboard's top: let go here and nothing is typed */
#define HOLD_MS 380   /* a letter held this long types its capital */
#define ECHO_MS 450   /* a password's character stays in its bubble this long after the finger lifts */
#define DOUBLE_MS 350 /* a second tap on the shift within this locks capitals */
/* the erase key held: as Previous held erases (entry.c ERASE_*) */
#define ERASE_HOLD_MS 450
#define ERASE_GAP_MS 500
#define ERASE_MIN_MS 110
/* The bubble over a pressed key: a head POP_W by POP_H with POP_R corners, its foot on the key's top, the character
 * Inter Medium 30; kept inside the screen and under the status row. */
#define POP_W 50
#define POP_H 44
#define POP_R 12
enum { K_CHAR, K_SPACE, K_SHIFT, K_ERASE, K_MODE, K_SYM, K_RETURN };
enum { L_LETTERS, L_NUM, L_SYM, L_PAD }; /* the letters; 123; #+=; a number's pad */
typedef struct {
    unsigned char kind, ch; /* K_*; a K_CHAR's character (a letter's lower case) */
    float x, y, w, h;       /* its box: where a touch is its, plainly */
    float cx, cw;           /* its cap's left and width when not the box less GAP (the bottom row's): cw 0 the box's */
} qkey;

typedef struct {
    int mode, ret, top; /* what is typed (ENTRY_*), the return key's mark, the keyboard's top */
    float rh;           /* a row's height */
    int layer, shift;   /* L_*; the shift: 0 off, 1 the next letter, 2 locked */
    int auto_shift;     /* ... lit by itself (a name's word starts), not by a tap */
    uint64_t shift_at;  /* the last tap on the shift */
    qkey key[KD_KEYS];
    int n;
    kd_layout lay; /* the keys as the decoder reads them */
    kd_model model;
    float logp[KD_KEYS]; /* each key's prior, for the text as it is */
    int prior;           /* ... there is one */
    unsigned pgen;       /* kb_prior_gen when it was made */
    char ptext[ENTRY_MAX + 1]; /* the text and cursor the prior was made for */
    int pcaret, pmade;
    /* a finger: the key it reads as (-1 none: off the keyboard), where it came down, whether it has slid, and the
     * capital its hold has turned the letter to */
    int touch, press, down_x, down_y, slid, held;
    uint64_t down_at, erase_at;
    unsigned gap; /* the erase key held: the last erase's gap, ms; 0 before the first */
    int echo, echo_ch; /* a password's key just typed, its bubble still up (-1 none), and the character in it */
    uint64_t echo_until;
    /* the wheel: the lit key (-1 none), and whether it rings the key a tap just typed (a tick then steps that
     * character) or is the highlight the wheel walks */
    int sel, adjust;
    rect_t dirty; /* what the last event or step changed, for the entry to mark (qw_rect) */
} qw_st;

static uint64_t ms_us(unsigned ms) { return (uint64_t)ms * 1000u; }
static rect_t whole(const qw_st *s) { return (rect_t){ 0, s->top - POP_H - 2, SCREEN_W, SCREEN_H - s->top + POP_H + 2 }; }
static rect_t key_rect(const qw_st *s, int k) {
    const qkey *q = &s->key[k];
    /* the key and its bubble's room over it */
    rect_t r = { (int)q->x - POP_W / 2, (int)q->y - POP_H - 2, (int)q->w + POP_W + 1, (int)q->h + POP_H + 3 };
    return r;
}
static void touched(qw_st *s, int k) {
    if (k < 0 || k >= s->n) return;
    s->dirty = s->dirty.w ? rect_union(s->dirty, key_rect(s, k)) : key_rect(s, k);
}

/* ---- the layers' keys ---- */
static const char *const rows_letters[3] = { "qwertyuiop", "asdfghjkl", "zxcvbnm" };
static const char *const rows_num[3] = { "1234567890", "-/:;()$&@\"", ".,?!'" };
static const char *const rows_sym[3] = { "[]{}#%^*+=", "_\\|~<>`", ".,?!'" };

static void put(qw_st *s, int kind, int ch, float x, float y, float w, float h) {
    if (s->n >= KD_KEYS) return;
    s->key[s->n++] = (qkey){ (unsigned char)kind, (unsigned char)ch, x, y, w, h, 0, 0 };
}
/* a row of characters, each w wide, centred in the span from x0 to x1 */
static void put_row(qw_st *s, const char *chars, float x0, float x1, float y, float w) {
    int n = (int)strlen(chars);
    float x = (x0 + x1 - n * w) / 2;
    for (int i = 0; i < n; ++i) put(s, K_CHAR, chars[i], x + i * w, y, w, s->rh);
}
static void build(qw_st *s) {
    float y0 = (float)s->top, rh = s->rh, side = 1.5f * UNIT_W;
    s->n = 0;
    if (s->layer == L_PAD) { /* 1 2 3 erase / 4 5 6 / 7 8 9 return / . 0, the erase and return keys two rows tall */
        float x0 = 20, w = (SCREEN_W - 2 * x0) / 4;
        static const char *const pad[4] = { "123", "456", "789", ".0" };
        for (int r = 0; r < 4; ++r)
            for (int c = 0; pad[r][c]; ++c) put(s, K_CHAR, pad[r][c], x0 + c * w, y0 + r * rh, w, rh);
        put(s, K_ERASE, 0, x0 + 3 * w, y0, w, 2 * rh);
        put(s, K_RETURN, 0, x0 + 3 * w, y0 + 2 * rh, w, 2 * rh);
    } else {
        const char *const *rows = s->layer == L_LETTERS ? rows_letters : s->layer == L_NUM ? rows_num : rows_sym;
        put_row(s, rows[0], 0, SCREEN_W, y0, UNIT_W);
        put_row(s, rows[1], 0, SCREEN_W, y0 + rh, s->layer == L_SYM ? (float)SCREEN_W / 7 : UNIT_W);
        put(s, s->layer == L_LETTERS ? K_SHIFT : K_SYM, 0, 0, y0 + 2 * rh, side, rh);
        put_row(s, rows[2], side, SCREEN_W - side, y0 + 2 * rh, s->layer == L_LETTERS ? UNIT_W : (SCREEN_W - 2 * side) / 5);
        put(s, K_ERASE, 0, SCREEN_W - side, y0 + 2 * rh, side, rh);
        /* the bottom row: its boxes the panel's width, its caps inside the corners */
        float sl = FOOT_L + FOOT_SIDE + 3, sr = FOOT_R - FOOT_SIDE - 3;
        put(s, K_MODE, 0, 0, y0 + 3 * rh, sl, rh);
        s->key[s->n - 1].cx = FOOT_L, s->key[s->n - 1].cw = FOOT_SIDE;
        put(s, K_SPACE, ' ', sl, y0 + 3 * rh, sr - sl, rh);
        s->key[s->n - 1].cx = sl + 3, s->key[s->n - 1].cw = sr - sl - 6;
        put(s, K_RETURN, 0, sr, y0 + 3 * rh, SCREEN_W - sr, rh);
        s->key[s->n - 1].cx = FOOT_R - FOOT_SIDE, s->key[s->n - 1].cw = FOOT_SIDE;
    }
    kd_layout *L = &s->lay;
    L->n = s->n, L->unit_hw = (s->layer == L_PAD ? s->key[0].w : UNIT_W) / 2, L->unit_hh = rh / 2;
    for (int k = 0; k < s->n; ++k) {
        const qkey *q = &s->key[k];
        L->cx[k] = q->x + q->w / 2, L->cy[k] = q->y + q->h / 2, L->hw[k] = q->w / 2, L->hh[k] = q->h / 2;
    }
    s->pmade = 0; /* the prior is by key: made again for these */
    s->dirty = whole(s);
}

/* The keys of the letters as the decoder reads them, for a test (test_engine.c --kbsim): each key's character, 0
 * for one that types none. */
int kb_qwerty_layout(int mode, kd_layout *L, char chars[KD_KEYS], kd_model *m) {
    static qw_st s;
    memset(&s, 0, sizeof s);
    s.mode = mode, s.top = mode == ENTRY_SEARCH ? QW_TOP_SEARCH : QW_TOP, s.rh = (float)(QW_FOOT - s.top) / ROWS;
    s.layer = mode == ENTRY_NUMBER ? L_PAD : L_LETTERS;
    build(&s);
    *L = s.lay;
    for (int k = 0; k < s.n; ++k) chars[k] = s.key[k].kind == K_CHAR || s.key[k].kind == K_SPACE ? (char)s.key[k].ch : 0;
    kd_start(m);
    m->lx = m->ly = 0, m->ln = 0; /* a test's model starts with nothing learnt */
    return s.n;
}

/* Each key's prior from the characters' (kb_prior): a letter's or the space's own; a key that types no letter is
 * as likely as an average one. 0: the text has none. */
int kb_qwerty_prior(int mode, const char *text, int caret, const char *chars, int n, float logp[KD_KEYS]) {
    float by_char[KB_PRIOR_N];
    if (!kb_prior(mode, text, caret, by_char)) return 0;
    for (int k = 0; k < n; ++k) {
        int c = chars[k];
        logp[k] = c == ' ' ? by_char[0] : c >= 'a' && c <= 'z' ? by_char[c - 'a' + 1] : logf(1.0f / KB_PRIOR_N);
    }
    return 1;
}

/* the prior made again when the text or its cursor is not what it was made for (the entry moves the cursor too), or
 * an answer of q2libd's has landed since (kb_prior_gen) */
static void prior_step(qw_st *s, const kb_host *h) {
    int caret;
    const char *text = kb_text(h, &caret);
    if (s->pmade && caret == s->pcaret && !strcmp(text, s->ptext) && s->pgen == kb_prior_gen()) return;
    snprintf(s->ptext, sizeof s->ptext, "%s", text);
    s->pcaret = caret, s->pmade = 1, s->prior = 0, s->pgen = kb_prior_gen();
    if (s->layer != L_LETTERS) return;
    char chars[KD_KEYS];
    for (int k = 0; k < s->n; ++k) chars[k] = s->key[k].kind == K_CHAR || s->key[k].kind == K_SPACE ? (char)s->key[k].ch : 0;
    s->prior = kb_qwerty_prior(s->mode, text, caret, chars, s->n, s->logp);
}

/* A name's words start with a capital: the shift lit by itself where one starts, and put out by itself when the
 * cursor is elsewhere, unless a tap chose it. */
static int auto_shift(qw_st *s, const kb_host *h) {
    if (s->mode != ENTRY_NAME || s->layer != L_LETTERS || s->shift == 2) return 0;
    int caret, was = s->shift;
    const char *text = kb_text(h, &caret);
    int start = !caret || text[caret - 1] == ' ';
    if (start && !s->shift) s->shift = 1, s->auto_shift = 1;
    if (!start && s->shift == 1 && s->auto_shift) s->shift = 0, s->auto_shift = 0;
    if (s->shift != was) s->dirty = whole(s);
    return s->shift != was;
}

static int upper(const qw_st *s, int k, int held) {
    int c = s->key[k].ch;
    return s->layer == L_LETTERS && c >= 'a' && c <= 'z' && (s->shift || held) ? c - 32 : c;
}

static void layer_to(qw_st *s, int layer) {
    s->layer = layer, s->sel = -1, s->adjust = 0, s->echo = -1;
    build(s);
}

/* --kb-trace FILE: a line a touch committed, for tuning the touch model from real taps: where it came down, the
 * key read, and the character, never while a password is typed (nothing of one is written anywhere). */
static void trace_tap(const qw_st *s, int k, int ch) {
    if (!kb_trace_file || s->mode == ENTRY_PASSWORD) return;
    FILE *f = fopen(kb_trace_file, "a");
    if (!f) return;
    fprintf(f, "tap mode=%d layer=%d x=%d y=%d key=%d kx=%.1f ky=%.1f ch=%d slid=%d\n", s->mode, s->layer, s->down_x, s->down_y, k,
            s->lay.cx[k], s->lay.cy[k], ch, s->slid);
    fclose(f);
}

/* Key k pressed: what it types or does. from_touch: a tap's (the wheel may then step what it typed). KB_*. */
static int act(qw_st *s, kb_host *h, int k, int held, int from_touch) {
    const qkey *q = &s->key[k];
    s->adjust = 0;
    switch (q->kind) {
    case K_CHAR:
    case K_SPACE:
        kb_type(h, (char)upper(s, k, held));
        if (s->shift == 1) s->shift = 0, s->auto_shift = 0, s->dirty = whole(s);
        if (from_touch && q->kind == K_CHAR) s->sel = k, s->adjust = 1;
        break;
    case K_ERASE:
        kb_erase(h);
        break;
    case K_SHIFT: {
        uint64_t now = ui_time();
        int twice = s->shift == 1 && !s->auto_shift && s->shift_at && now - s->shift_at < ms_us(DOUBLE_MS);
        s->shift = twice ? 2 : s->shift ? 0 : 1, s->auto_shift = 0;
        s->shift_at = twice ? 0 : now ? now : 1;
        s->dirty = whole(s);
        break;
    }
    case K_MODE:
        layer_to(s, s->layer == L_LETTERS ? L_NUM : L_LETTERS);
        break;
    case K_SYM:
        layer_to(s, s->layer == L_NUM ? L_SYM : L_NUM);
        break;
    case K_RETURN:
        return kb_submit(h) ? KB_CLOSED : KB_TOOK;
    }
    auto_shift(s, h);
    return KB_TOOK;
}

static int tick_of(int kind) { return kind == K_SPACE ? UI_TICK_SPACE : kind == K_ERASE ? UI_TICK_ERASE : kind == K_RETURN ? UI_TICK_RETURN : UI_TICK_KEY; }

/* the finger's key while it slides: by where it is, the offset taken off, staying on its key until STICK past it */
static int slide_key(const qw_st *s, int x, int y) {
    float tx = (float)x - s->model.ox - s->model.lx, ty = (float)y - s->model.oy - s->model.ly;
    if (y < s->top - CANCEL_UP) return -1;
    if (s->press >= 0) {
        const kd_layout *L = &s->lay;
        int k = s->press;
        if (fabsf(tx - L->cx[k]) <= L->hw[k] + STICK * L->unit_hw && fabsf(ty - L->cy[k]) <= L->hh[k] + STICK * L->unit_hh) return k;
    }
    return kd_nearest(&s->lay, tx, ty);
}

static int finger(qw_st *s, kb_host *h, const input_t *e) {
    uint64_t now = ui_time();
    if (e->type == IN_TOUCH_DOWN) {
        prior_step(s, h);
        touched(s, s->sel), touched(s, s->press), touched(s, s->echo);
        s->echo = -1;
        s->touch = 1, s->down_x = e->x, s->down_y = e->y, s->slid = s->held = 0, s->down_at = now ? now : 1;
        s->adjust = 0, s->sel = -1;
        s->press = kd_decode(&s->lay, &s->model, (float)e->x, (float)e->y, s->prior ? s->logp : 0);
        s->gap = 0, s->erase_at = now + ms_us(ERASE_HOLD_MS);
        touched(s, s->press);
        return KB_TOOK;
    }
    if (!s->touch) return KB_IGNORED;
    if (e->type == IN_TOUCH_UP && e->value) { /* taken away: nothing typed */
        touched(s, s->press);
        s->touch = 0, s->press = -1;
        return KB_TOOK;
    }
    if (!s->slid && (abs(e->x - s->down_x) >= SLIDE || abs(e->y - s->down_y) >= SLIDE)) s->slid = 1, s->held = 0;
    if (s->slid) {
        int k = slide_key(s, e->x, e->y);
        if (k != s->press) touched(s, s->press), s->press = k, touched(s, k), s->gap = 0, s->erase_at = now + ms_us(ERASE_HOLD_MS);
    }
    if (e->type == IN_TOUCH_MOVE) return KB_TOOK;
    int k = s->press, held = s->held, erased = s->gap != 0;
    touched(s, k);
    s->touch = 0, s->press = -1;
    if (k < 0 || (s->key[k].kind == K_ERASE && erased)) return KB_TOOK; /* let go off the keys, or of an erase that ran */
    /* the touch teaches the offset when it was no slide and the key it typed is the one it came down on or beside */
    if (!s->slid && fabsf((float)s->down_x - s->lay.cx[k]) < 2 * s->lay.unit_hw) kd_learn(&s->model, &s->lay, k, (float)s->down_x, (float)s->down_y);
    trace_tap(s, k, s->key[k].kind == K_CHAR ? upper(s, k, held) : 0);
    if (s->mode == ENTRY_PASSWORD && s->key[k].kind == K_CHAR)
        s->echo = k, s->echo_ch = upper(s, k, held), s->echo_until = now + ms_us(ECHO_MS);
    ui_keytick(tick_of(s->key[k].kind), k);
    int did = act(s, h, k, held, 1);
    if (did != KB_CLOSED) touched(s, s->sel);
    return did;
}

/* the wheel: the highlight a key on, round the keys in reading order; ringing a tap's key, the character it typed
 * steps with it */
static int tick(qw_st *s, kb_host *h, int dir) {
    int was = s->sel;
    if (s->sel < 0) s->sel = dir > 0 ? 0 : s->n - 1;
    else if (s->adjust) { /* on to the next key that types a character, along the row and then the next */
        int k = s->sel;
        do k = ((k + dir) % s->n + s->n) % s->n;
        while (s->key[k].kind != K_CHAR && k != s->sel);
        s->sel = k;
        kb_retype(h, (char)upper(s, k, s->held));
    } else
        s->sel = ((s->sel + dir) % s->n + s->n) % s->n;
    touched(s, was), touched(s, s->sel);
    ui_click(0);
    return KB_TOOK;
}

static int qw_event(void *k_, kb_host *h, const input_t *e) {
    qw_st *s = k_;
    s->dirty = (rect_t){ 0, 0, 0, 0 };
    if (e->type == IN_TICK) return tick(s, h, e->value);
    if (e->type == IN_TOUCH_DOWN || e->type == IN_TOUCH_MOVE || e->type == IN_TOUCH_UP) return finger(s, h, e);
    if (e->value != KEY_UI_CENTRE) return KB_IGNORED;
    if (e->type == IN_KEY_UP || e->type == IN_KEY_HOLD) { /* Centre: the ring's character accepted, else the lit key pressed (held: its capital) */
        if (s->adjust) {
            touched(s, s->sel);
            s->adjust = 0, s->sel = -1;
            return KB_TOOK;
        }
        if (s->sel < 0) return KB_IGNORED;
        if (e->type == IN_KEY_HOLD && (s->layer != L_LETTERS || s->key[s->sel].kind != K_CHAR)) return KB_IGNORED;
        int sel = s->sel, kind = s->key[sel].kind, did;
        ui_keytick(tick_of(kind), sel);
        did = act(s, h, sel, e->type == IN_KEY_HOLD, 0);
        if (did != KB_CLOSED && s->sel < 0) { /* a switch changed the keys: the highlight on the switch that leads back */
            for (int k = 0; k < s->n; ++k)
                if (s->key[k].kind == kind || (kind == K_SYM && s->key[k].kind == K_SHIFT) || (kind == K_SHIFT && s->key[k].kind == K_SYM)) s->sel = k;
            if (s->sel < 0) s->sel = 0;
        }
        return did;
    }
    return KB_IGNORED;
}

static void qw_shut(void *k_) {
    qw_st *s = k_;
    s->touch = 0, s->press = -1, s->adjust = 0;
    s->dirty = whole(s);
}

/* The clock: the prior kept to the text; a letter held turning to its capital; the erase key held erasing. */
static uint64_t qw_step(void *k_, kb_host *h, uint64_t now) {
    qw_st *s = k_;
    uint64_t due = 0;
    prior_step(s, h);
    if (auto_shift(s, h)) kb_changed(h);
    if (s->echo >= 0) { /* a password's bubble going */
        if (now >= s->echo_until || s->echo >= s->n) {
            s->dirty = (rect_t){ 0, 0, 0, 0 };
            touched(s, s->echo);
            s->echo = -1;
            kb_changed(h);
        } else
            due = s->echo_until;
    }
    if (!s->touch || s->press < 0 || s->slid) return due;
    const qkey *q = &s->key[s->press];
    if (q->kind == K_CHAR && s->layer == L_LETTERS && !s->held) {
        if (now >= s->down_at + ms_us(HOLD_MS)) {
            s->held = 1, s->dirty = key_rect(s, s->press);
            kb_changed(h);
        } else
            due = s->down_at + ms_us(HOLD_MS);
    }
    if (q->kind == K_ERASE) {
        while (now >= s->erase_at) {
            kb_erase(h);
            ui_keytick(UI_TICK_ERASE, s->press);
            s->gap = s->gap ? s->gap * 85 / 100 : ERASE_GAP_MS;
            if (s->gap < ERASE_MIN_MS) s->gap = ERASE_MIN_MS;
            s->erase_at += ms_us(s->gap);
            s->dirty = key_rect(s, s->press);
            kb_changed(h);
        }
        due = s->erase_at;
    }
    return due;
}

/* ---- drawing ---- */
static void label(const char *str, int face, int px, float cx, float mid, uint32_t rgb) {
    run_t r;
    run_make(&r, face, px, str, -1);
    run_draw(&r, cx - r.w / 2, mid - px / 2.0f, rgb, 256);
}
/* the marks, on a 24-unit grid drawn px across about cx, cy: the shift's arrow, the erase key's, the return key's */
static void mark(int kind, int ret, float cx, float cy, float px, uint32_t rgb, int filled) {
    float k = px / 24.0f, x = cx - px / 2, y = cy - px / 2;
#define LINE(a, b, c, d, w) stroke_line(x + (a) * k, y + (b) * k, x + (c) * k, y + (d) * k, (w) * k, rgb, 1)
    if (kind == K_SHIFT) { /* an arrow up: outlined, or solid while the shift is on */
        LINE(12, 4, 4, 12, 2), LINE(12, 4, 20, 12, 2), LINE(4, 12, 9, 12, 2), LINE(20, 12, 15, 12, 2);
        LINE(9, 12, 9, 19, 2), LINE(15, 12, 15, 19, 2), LINE(9, 19, 15, 19, 2);
        if (filled)
            for (int i = 0; i < 8; ++i) LINE(12, 6 + i, 12 - i * 0.9f, 6 + i, 2), LINE(12, 6 + i, 12 + i * 0.9f, 6 + i, 2), LINE(10, 12 + i * 0.8f, 14, 12 + i * 0.8f, 2);
    } else if (kind == K_ERASE) { /* a tag pointing left with a cross in it */
        LINE(8, 6, 21, 6, 2), LINE(21, 6, 21, 18, 2), LINE(21, 18, 8, 18, 2), LINE(8, 18, 2.5f, 12, 2), LINE(2.5f, 12, 8, 6, 2);
        LINE(11.5f, 9.5f, 16.5f, 14.5f, 2), LINE(16.5f, 9.5f, 11.5f, 14.5f, 2);
    } else if (ret == ENTRY_SAVE) { /* the return key's: a check where a name or a value is saved */
        LINE(5.5f, 12.5f, 9.7f, 16.7f, 2.6f), LINE(9.7f, 16.7f, 18.5f, 7.8f, 2.6f);
    } else { /* ... else an arrow right */
        LINE(5, 12, 19, 12, 2.4f), LINE(13.5f, 6.5f, 19, 12, 2.4f), LINE(19, 12, 13.5f, 17.5f, 2.4f);
    }
#undef LINE
}

/* A key: its cap in the raised grey (a key that types nothing in the second raised grey; the return key in the
 * accent), the accent's while a finger is on it or the wheel's highlight is, with the accent's line round it while
 * it rings a tap's key; its character or its mark. */
static void key_draw(const qw_st *s, int k) {
    const qkey *q = &s->key[k];
    float x = q->cw ? q->cx : q->x + GAP, w = q->cw ? q->cw : q->w - 2 * GAP, y = q->y + GAP + 1, hgt = q->h - 2 * GAP - 2;
    int pressed = (s->touch && s->press == k) || (!s->touch && s->echo == k), lit = pressed || (s->sel == k && !s->adjust),
        ring = s->sel == k && s->adjust && !pressed;
    int plain = q->kind == K_CHAR || q->kind == K_SPACE, on = q->kind == K_SHIFT && s->shift;
    uint32_t cap = lit ? RGB_ACCENT : q->kind == K_RETURN ? RGB_ACCENT : on ? tok(TOK_PRIMARY) : plain ? tok(TOK_RAISED) : tok(TOK_RAISED_2);
    uint32_t ink = lit || q->kind == K_RETURN ? tok(TOK_ON_ACCENT) : on ? tok(TOK_CANVAS) : tok(TOK_PRIMARY);
    float cx = x + w / 2, cy = y + hgt / 2;
    if (ring) fill_round((rectf_t){ x - 1, y - 1, w + 2, hgt + 2 }, CAP_R + 1, 0, RGB_ACCENT, 1, 0);
    if (q->kind == K_RETURN && lit) cap = tok(TOK_ON_ACCENT), ink = RGB_ACCENT; /* as the strip's return key turns */
    fill_round((rectf_t){ x + (ring ? 1 : 0), y + (ring ? 1 : 0), w - (ring ? 2 : 0), hgt - (ring ? 2 : 0) }, CAP_R, 0, cap, 1, 0);
    if (q->kind == K_CHAR) {
        char c[2] = { (char)upper(s, k, pressed && s->held), 0 };
        label(c, FACE_REGULAR, TYPE(s->layer == L_PAD ? 26 : 22), cx, cy, ink);
    } else if (q->kind == K_SPACE) { /* the space's open box, as the strip's */
        fill_round((rectf_t){ cx - 22, cy + 5, 44, 2 }, 0, 0, ink, 0.7f, 0);
        fill_round((rectf_t){ cx - 22, cy + 1, 2, 4 }, 0, 0, ink, 0.7f, 0);
        fill_round((rectf_t){ cx + 20, cy + 1, 2, 4 }, 0, 0, ink, 0.7f, 0);
    } else if (q->kind == K_MODE)
        label(kb_layer_names[s->layer == L_LETTERS ? KB_DIGITS : KB_LOWER], FACE_MEDIUM, TYPE(16), cx, cy, ink);
    else if (q->kind == K_SYM)
        label(s->layer == L_NUM ? kb_layer_names[KB_SYMBOLS] : kb_layer_names[KB_DIGITS], FACE_MEDIUM, TYPE(16), cx, cy, ink);
    else
        mark(q->kind, s->ret, cx, cy, 22, ink, s->shift == 2);
}

/* the bubble over the pressed key, a character's alone: the accent's head joined to the lit key under it */
static void pop_draw(const qw_st *s) {
    int k = s->touch ? s->press : s->echo;
    if (k < 0 || k >= s->n || s->key[k].kind != K_CHAR) return;
    const qkey *q = &s->key[k];
    float cx = q->x + q->w / 2, x = cx - POP_W / 2.0f, y = q->y - POP_H + GAP + 1;
    x = x < 2 ? 2 : x > SCREEN_W - POP_W - 2 ? SCREEN_W - POP_W - 2 : x;
    fill_round((rectf_t){ x, y, POP_W, POP_H }, POP_R, 0, RGB_ACCENT, 1, 0);
    fill_round((rectf_t){ q->x + GAP, y + POP_H - POP_R, q->w - 2 * GAP, POP_R + 4 }, 0, 0, RGB_ACCENT, 1, 0); /* the neck */
    char c[2] = { s->touch ? (char)upper(s, k, s->held) : (char)s->echo_ch, 0 };
    label(c, FACE_MEDIUM, TYPE(30), x + POP_W / 2.0f, y + POP_H / 2.0f, tok(TOK_ON_ACCENT));
}

static void qw_draw(const void *k_, const kb_host *h) {
    const qw_st *s = k_;
    rect_t clip = clip_get(), on;
    (void)h;
    for (int k = 0; k < s->n; ++k) {
        const qkey *q = &s->key[k];
        if (rect_meet(clip, (rect_t){ (int)q->x - 1, (int)q->y - 1, (int)q->w + 3, (int)q->h + 3 }, &on)) key_draw(s, k);
    }
    pop_draw(s);
}
static rect_t qw_rect(const void *k_) { return ((const qw_st *)k_)->dirty; }


static void qw_place(int mode, kb_place *p) {
    *p = (kb_place){ .top = mode == ENTRY_SEARCH ? QW_TOP_SEARCH : QW_TOP, .tall = 1 };
}
static void *qw_open(kb_host *h) {
    qw_st *s = calloc(1, sizeof *s);
    if (!s) abort(); /* a few kilobytes: the entry has no keyboard without them */
    const entry_opts *o = kb_opts(h);
    kb_place p;
    qw_place(o->mode, &p);
    s->mode = o->mode, s->ret = o->ret, s->top = p.top, s->rh = (float)(QW_FOOT - p.top) / ROWS;
    s->layer = o->mode == ENTRY_NUMBER ? L_PAD : L_LETTERS;
    s->press = s->sel = s->echo = -1;
    kd_start(&s->model);
    build(s);
    auto_shift(s, h);
    return s;
}
static void qw_close(void *k_) {
    qw_st *s = k_;
    kd_keep(&s->model);
    free(s);
}
/* "qlayer=L shift=S press=K qsel=K adjust=B cap=B keys=N prior=B echo=K": the layer (L_*), the shift, the key a
 * finger is on and the wheel's (-1 none), whether that rings a tap's key, a held letter's capital, the keys, whether
 * the text has a prior, and the key a password's bubble is still up over. Key numbers, never characters. */
static int qw_trace(const void *k_, const kb_host *h, char *out, size_t room) {
    const qw_st *s = k_;
    (void)h;
    return snprintf(out, room, "qlayer=%d shift=%d press=%d qsel=%d adjust=%d cap=%d keys=%d prior=%d echo=%d", s->layer, s->shift,
                    s->touch ? s->press : -1, s->sel, s->adjust, s->held, s->n, s->prior, s->echo);
}
const kb_kind kb_qwerty = { .word = "qwerty",
                            .id = KB_KIND_QWERTY,
                            .place = qw_place,
                            .open = qw_open,
                            .event = qw_event,
                            .shut = qw_shut,
                            .step = qw_step,
                            .draw = qw_draw,
                            .rect = qw_rect,
                            .trace = qw_trace,
                            .close = qw_close,
                            .sounds = 1 };
