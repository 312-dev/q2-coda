/* The Groups keyboard (docs/ui-rewrite.md#text-entry, docs/oled-design.md#text-entry): the alphabet on eight large
 * keys, typed as a phone's keypad was (multi-tap), one of the kinds a text entry opens (ui/kb.h, ui/entry.c). A
 * key is a quarter of the panel wide, about 10 mm, so a thumb does not miss it; the cost is presses, not errors.
 *
 * Typing: a press on a group types its first character as a pending one, shown in the text over a line that runs
 * out (the entry's kb_pending); another press on the same group before PENDING_MS is up changes it to the group's
 * next character, round and round; the time running out, or a press on anything else, settles it and the next press
 * starts a new character. PENDING_MS is 900 ms, in the range phones used (about a second). A group of one character
 * (a number's pad) types it outright.
 *
 * By touch or by the wheel alone, and the wheel never picks a letter: a tap on a key presses it (as it lands, as a
 * keypad's did); a tick moves the highlight a key on, through the groups and then the switch, the space, the erase key
 * and the return key, and Centre presses the lit key, so Centre again on a group is its next character. A press held
 * HOLD_MS, a finger's or Centre's, makes the pending character a capital; a name's words start with one by
 * themselves. The erase key takes the pending character, or the one before the cursor, and held goes on erasing.
 *
 * Layers, by the switch (abc, 123, #+=, round): the letters in eight groups; the digits and fifteen symbols in
 * eight; the other seventeen symbols in eight: every printable ASCII character. A number (ENTRY_NUMBER) has the
 * digits and a point a key each, typed outright, and no switch.
 *
 * A touch is read by the same touch model QWERTY's is (kb_decode.c: where the thumb lands from where it aims, learnt
 * as typing goes and shared between the keyboards), with no prior: on keys this large the offset is all there is to
 * correct, and it halves what is left, which test/ui.py kbdecode measures on these keys beside QWERTY's. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kb.h"

#define GR_TOP 104 /* the keyboard's top under a box or a field, and under Search's results; its foot */
#define GR_TOP_SEARCH 148
#define GR_FOOT 312
#define COLS 4
#define FOOT_H 52 /* the bottom row: the switch, the space, the erase key and the return key */
#define FOOT_H_SEARCH 44
#define GAP 3
#define CAP_R 10
#define FOOT_L 40 /* the bottom row's caps, inside the glass's corners */
#define FOOT_R (SCREEN_W - FOOT_L)
#define FOOT_SIDE 62
#define PENDING_MS 900
#define HOLD_MS 380
#define ERASE_HOLD_MS 450 /* the erase key held: as Previous held erases (entry.c ERASE_*) */
#define ERASE_GAP_MS 500
#define ERASE_MIN_MS 110
#define GROUP_MAX 8 /* a group's characters, at most */

enum { G_GROUP, G_SPACE, G_ERASE, G_MODE, G_RETURN };
enum { L_LETTERS, L_NUM, L_SYM, L_PAD, LAYERS };
static const char *const layer_groups[LAYERS][12] = {
    [L_LETTERS] = { "abc", "def", "ghi", "jkl", "mno", "pqrs", "tuv", "wxyz" },
    [L_NUM] = { "123", "456", "789", "0.,", "?!'", "-/:", ";()", "$&@\"" },
    [L_SYM] = { "[]", "{}", "#%", "^*", "+=", "_\\", "|~", "<>`" },
    [L_PAD] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "." },
};
typedef struct {
    unsigned char kind;
    const char *chars; /* a group's characters */
    float x, y, w, h;  /* its box */
    float cx, cw;      /* its cap's left and width where not the box less GAP (the bottom row's): cw 0 the box's */
} gkey;

typedef struct {
    int mode, ret, top, layer;
    gkey key[16];
    int n;
    kd_layout lay;
    kd_model model;
    /* the pending character: its key (-1 none), which of the group's it is, a capital, and when it settles */
    int pend, idx, cap;
    uint64_t until;
    int pcaret, plen; /* ... and the cursor and the text's length as it was typed: changed by anyone else, it is settled */
    int touch, press; /* a finger down, on which key (-1 off them) */
    uint64_t down_at, erase_at;
    unsigned gap; /* the erase key held: the last erase's gap, ms */
    int sel;      /* the wheel's highlight, -1 before the wheel has moved */
    rect_t dirty;
} gr_st;

static uint64_t ms_us(unsigned ms) { return (uint64_t)ms * 1000u; }
static rect_t whole(const gr_st *s) { return (rect_t){ 0, s->top, SCREEN_W, SCREEN_H - s->top }; }
static void touched(gr_st *s, int k) {
    if (k < 0 || k >= s->n) return;
    const gkey *q = &s->key[k];
    rect_t r = { (int)q->x, (int)q->y, (int)q->w + 1, (int)q->h + 1 };
    s->dirty = s->dirty.w ? rect_union(s->dirty, r) : r;
}

static void put(gr_st *s, int kind, const char *chars, float x, float y, float w, float h, float cx, float cw) {
    s->key[s->n++] = (gkey){ (unsigned char)kind, chars, x, y, w, h, cx, cw };
}
static void build(gr_st *s) {
    const char *const *groups = layer_groups[s->layer];
    int n = 0, search = s->mode == ENTRY_SEARCH;
    while (n < 12 && groups[n]) ++n;
    int rows = (n + COLS - 1) / COLS;
    float foot_h = search ? FOOT_H_SEARCH : FOOT_H, y0 = (float)s->top, gh = (GR_FOOT - y0 - foot_h) / rows, gw = (float)SCREEN_W / COLS;
    s->n = 0;
    for (int i = 0; i < n; ++i) put(s, G_GROUP, groups[i], (i % COLS) * gw, y0 + (i / COLS) * gh, gw, gh, 0, 0);
    /* the bottom row: its boxes the panel's width between them, its caps inside the corners; a number's has the
     * erase key and the return key alone */
    float fy = GR_FOOT - foot_h, c = FOOT_R - FOOT_SIDE - 3;
    if (s->layer == L_PAD) {
        put(s, G_ERASE, 0, 0, fy, c, foot_h, FOOT_L, c - FOOT_L - 3);
    } else {
        float a = FOOT_L + FOOT_SIDE + 3, b = c - FOOT_SIDE - 6;
        put(s, G_MODE, 0, 0, fy, a, foot_h, FOOT_L, FOOT_SIDE);
        put(s, G_SPACE, " ", a, fy, b - a, foot_h, a + 3, b - a - 6);
        put(s, G_ERASE, 0, b, fy, c - b, foot_h, b + 3, c - b - 6);
    }
    put(s, G_RETURN, 0, c, fy, SCREEN_W - c, foot_h, FOOT_R - FOOT_SIDE, FOOT_SIDE);
    kd_layout *L = &s->lay;
    L->n = s->n, L->unit_hw = gw / 2, L->unit_hh = gh / 2;
    for (int k = 0; k < s->n; ++k) {
        const gkey *q = &s->key[k];
        L->cx[k] = q->x + q->w / 2, L->cy[k] = q->y + q->h / 2, L->hw[k] = q->w / 2, L->hh[k] = q->h / 2;
    }
    s->pend = -1, s->sel = s->sel >= s->n ? s->n - 1 : s->sel;
    s->dirty = whole(s);
}

static void gr_place(int mode, kb_place *p) { *p = (kb_place){ .top = mode == ENTRY_SEARCH ? GR_TOP_SEARCH : GR_TOP, .tall = 1 }; }

/* The letters' keys as a touch reads them, for a test (test_engine.c --kbsim): each key's characters, "" for one
 * that types none. */
int kb_groups_layout(int mode, kd_layout *L, const char *chars[KD_KEYS]) {
    static gr_st s;
    memset(&s, 0, sizeof s);
    kb_place p;
    gr_place(mode, &p);
    s.mode = mode, s.top = p.top, s.layer = mode == ENTRY_NUMBER ? L_PAD : L_LETTERS, s.sel = -1;
    build(&s);
    *L = s.lay;
    for (int k = 0; k < s.n; ++k) chars[k] = s.key[k].chars ? s.key[k].chars : "";
    return s.n;
}

/* a name's word starts with a capital: where the pending character would start one */
static int word_start(const gr_st *s, const kb_host *h) {
    int caret;
    const char *text = kb_text(h, &caret);
    return s->mode == ENTRY_NAME && (!caret || text[caret - 1] == ' ');
}
static char shown(const gr_st *s) {
    char c = s->key[s->pend].chars[s->idx];
    return s->cap && c >= 'a' && c <= 'z' ? (char)(c - 32) : c;
}
/* the pending character settled: the next press starts another */
static void settle(gr_st *s, kb_host *h) {
    if (s->pend < 0) return;
    touched(s, s->pend);
    s->pend = -1;
    kb_pending(h, 0, 0);
}
/* where the text stands: its cursor and length */
static void stand(const kb_host *h, int *caret, int *len) {
    *len = (int)strlen(kb_text(h, caret));
}
/* the pending character is no longer the keyboard's once the entry moved the cursor or erased (Previous, Next, a
 * finger in the text) */
static void sync(gr_st *s, kb_host *h) {
    int caret, len;
    if (s->pend < 0) return;
    stand(h, &caret, &len);
    if (caret != s->pcaret || len != s->plen) settle(s, h);
}
static int tick_of(int kind) { return kind == G_SPACE ? UI_TICK_SPACE : kind == G_ERASE ? UI_TICK_ERASE : kind == G_RETURN ? UI_TICK_RETURN : UI_TICK_KEY; }

/* Key k pressed, by a finger landing or by Centre: KB_*. */
static int press(gr_st *s, kb_host *h, int k) {
    const gkey *q = &s->key[k];
    uint64_t now = ui_time();
    ui_keytick(tick_of(q->kind), k);
    touched(s, k);
    if (q->kind == G_GROUP && s->pend == k) { /* the same group again: its next character */
        s->idx = (s->idx + 1) % (int)strlen(q->chars);
        kb_retype(h, shown(s));
        s->until = now + ms_us(PENDING_MS);
        kb_pending(h, now, PENDING_MS);
        return KB_TOOK;
    }
    settle(s, h);
    switch (q->kind) {
    case G_GROUP:
        s->cap = word_start(s, h);
        if (!q->chars[1]) { /* a group of one: typed outright */
            kb_type(h, q->chars[0]);
            break;
        }
        {
            int caret, len, after;
            stand(h, &caret, &len);
            s->pend = k, s->idx = 0;
            kb_type(h, shown(s));
            stand(h, &s->pcaret, &after);
            s->plen = after;
            if (after == len) { /* the text is full: nothing typed, nothing pending */
                s->pend = -1;
                break;
            }
        }
        s->until = now + ms_us(PENDING_MS);
        kb_pending(h, now, PENDING_MS);
        break;
    case G_SPACE:
        kb_type(h, ' ');
        break;
    case G_ERASE:
        kb_erase(h);
        break;
    case G_MODE:
        s->layer = (s->layer + 1) % L_PAD;
        build(s);
        for (int i = 0; i < s->n; ++i)
            if (s->key[i].kind == G_MODE && s->sel >= 0) s->sel = i;
        break;
    case G_RETURN:
        return kb_submit(h) ? KB_CLOSED : KB_TOOK;
    }
    return KB_TOOK;
}
/* a press held: the pending character a capital */
static void capital(gr_st *s, kb_host *h) {
    if (s->pend < 0 || s->cap) return;
    s->cap = 1;
    kb_retype(h, shown(s));
}

static int gr_event(void *k_, kb_host *h, const input_t *e) {
    gr_st *s = k_;
    s->dirty = (rect_t){ 0, 0, 0, 0 };
    sync(s, h);
    if (e->type == IN_TICK) { /* the highlight a key on, round them all: a letter is never the wheel's to pick */
        touched(s, s->sel);
        s->sel = s->sel < 0 ? (e->value > 0 ? 0 : s->n - 1) : ((s->sel + e->value) % s->n + s->n) % s->n;
        touched(s, s->sel);
        ui_click(0);
        return KB_TOOK;
    }
    if (e->type == IN_TOUCH_DOWN) {
        uint64_t now = ui_time();
        s->touch = 1, s->down_at = now ? now : 1, s->gap = 0, s->erase_at = now + ms_us(ERASE_HOLD_MS);
        s->press = kd_decode(&s->lay, &s->model, (float)e->x, (float)e->y, 0);
        kd_learn(&s->model, &s->lay, s->press, (float)e->x, (float)e->y);
        return press(s, h, s->press);
    }
    if (e->type == IN_TOUCH_UP) {
        if (!s->touch) return KB_IGNORED;
        touched(s, s->press);
        s->touch = 0, s->press = -1;
        return KB_TOOK;
    }
    if (e->type == IN_TOUCH_MOVE) return s->touch ? KB_TOOK : KB_IGNORED;
    if (e->value != KEY_UI_CENTRE || s->sel < 0) return KB_IGNORED;
    if (e->type == IN_KEY_UP) return press(s, h, s->sel);
    if (e->type == IN_KEY_HOLD && s->key[s->sel].kind == G_GROUP) { /* held: the group's character, a capital */
        int did = s->pend == s->sel ? KB_TOOK : press(s, h, s->sel);
        capital(s, h);
        return did;
    }
    return KB_IGNORED;
}

static void gr_shut(void *k_) {
    gr_st *s = k_;
    s->touch = 0, s->press = -1, s->pend = -1;
    s->dirty = whole(s);
}

/* The clock: the pending character settling when its time is up; a finger held on its group making it a capital;
 * the erase key held erasing. */
static uint64_t gr_step(void *k_, kb_host *h, uint64_t now) {
    gr_st *s = k_;
    uint64_t due = 0;
#define DUE(t) (due = !due || (t) < due ? (t) : due)
    if (s->pend >= 0) {
        int was = s->pend;
        sync(s, h);
        if (s->pend < 0) s->dirty = (rect_t){ 0, 0, 0, 0 }, touched(s, was), kb_changed(h);
    }
    if (s->pend >= 0) {
        if (now >= s->until) {
            s->dirty = (rect_t){ 0, 0, 0, 0 };
            settle(s, h);
            kb_changed(h);
        } else
            DUE(s->until);
    }
    if (s->touch && s->press >= 0) {
        const gkey *q = &s->key[s->press];
        if (q->kind == G_GROUP && s->pend == s->press && !s->cap) {
            if (now >= s->down_at + ms_us(HOLD_MS)) {
                s->dirty = (rect_t){ 0, 0, 0, 0 };
                capital(s, h);
                kb_changed(h);
            } else
                DUE(s->down_at + ms_us(HOLD_MS));
        }
        if (q->kind == G_ERASE) {
            while (now >= s->erase_at) {
                kb_erase(h);
                ui_keytick(UI_TICK_ERASE, s->press);
                s->gap = s->gap ? s->gap * 85 / 100 : ERASE_GAP_MS;
                if (s->gap < ERASE_MIN_MS) s->gap = ERASE_MIN_MS;
                s->erase_at += ms_us(s->gap);
                kb_changed(h);
            }
            DUE(s->erase_at);
        }
    }
#undef DUE
    return due;
}

/* ---- drawing ---- */
static void label(const char *str, int face, int px, float cx, float mid, uint32_t rgb, unsigned alpha) {
    run_t r;
    run_make(&r, face, px, str, -1);
    run_draw(&r, cx - r.w / 2, mid - px / 2.0f, rgb, alpha);
}
static void mark(int kind, int ret, float cx, float cy, float px, uint32_t rgb) {
    float k = px / 24.0f, x = cx - px / 2, y = cy - px / 2;
#define LINE(a, b, c, d, w) stroke_line(x + (a) * k, y + (b) * k, x + (c) * k, y + (d) * k, (w) * k, rgb, 1)
    if (kind == G_ERASE) { /* a tag pointing left with a cross in it */
        LINE(8, 6, 21, 6, 2), LINE(21, 6, 21, 18, 2), LINE(21, 18, 8, 18, 2), LINE(8, 18, 2.5f, 12, 2), LINE(2.5f, 12, 8, 6, 2);
        LINE(11.5f, 9.5f, 16.5f, 14.5f, 2), LINE(16.5f, 9.5f, 11.5f, 14.5f, 2);
    } else if (ret == ENTRY_SAVE) {
        LINE(5.5f, 12.5f, 9.7f, 16.7f, 2.6f), LINE(9.7f, 16.7f, 18.5f, 7.8f, 2.6f);
    } else {
        LINE(5, 12, 19, 12, 2.4f), LINE(13.5f, 6.5f, 19, 12, 2.4f), LINE(19, 12, 13.5f, 17.5f, 2.4f);
    }
#undef LINE
}
/* A key: its cap in the raised grey (the switch and the erase key in the second, the return key in the accent), the
 * accent's under a finger or the wheel's highlight. A group's characters are spaced along it, Inter Medium 22; while
 * one of them is pending it alone is at full strength and the others at 40%, so the key says which the next press
 * gives. */
static void key_draw(const gr_st *s, int k) {
    const gkey *q = &s->key[k];
    float x = q->cw ? q->cx : q->x + GAP, w = q->cw ? q->cw : q->w - 2 * GAP, y = q->y + GAP, hgt = q->h - 2 * GAP;
    int lit = (s->touch && s->press == k) || s->sel == k, plain = q->kind == G_GROUP || q->kind == G_SPACE;
    uint32_t cap = lit ? RGB_ACCENT : q->kind == G_RETURN ? RGB_ACCENT : plain ? tok(TOK_RAISED) : tok(TOK_RAISED_2);
    uint32_t ink = lit || q->kind == G_RETURN ? tok(TOK_ON_ACCENT) : tok(TOK_PRIMARY);
    float cx = x + w / 2, cy = y + hgt / 2;
    if (q->kind == G_RETURN && lit) cap = tok(TOK_ON_ACCENT), ink = RGB_ACCENT;
    fill_round((rectf_t){ x, y, w, hgt }, CAP_R, 0, cap, 1, 0);
    if (q->kind == G_GROUP) {
        int n = (int)strlen(q->chars);
        float step = n > 1 ? (w - 28) / n : 0, x0 = cx - step * (n - 1) / 2;
        if (step > 22) step = 22, x0 = cx - step * (n - 1) / 2;
        for (int i = 0; i < n; ++i) {
            char c[2] = { q->chars[i], 0 };
            unsigned alpha = s->pend == k && i != s->idx ? 102 : 256;
            if (s->pend == k && i == s->idx && s->cap && c[0] >= 'a' && c[0] <= 'z') c[0] -= 32;
            label(c, FACE_MEDIUM, TYPE(n == 1 ? 26 : 22), x0 + i * step, cy, ink, alpha);
        }
    } else if (q->kind == G_SPACE) {
        fill_round((rectf_t){ cx - 18, cy + 5, 36, 2 }, 0, 0, ink, 0.7f, 0);
        fill_round((rectf_t){ cx - 18, cy + 1, 2, 4 }, 0, 0, ink, 0.7f, 0);
        fill_round((rectf_t){ cx + 16, cy + 1, 2, 4 }, 0, 0, ink, 0.7f, 0);
    } else if (q->kind == G_MODE)
        label(kb_layer_names[s->layer == L_LETTERS ? KB_DIGITS : s->layer == L_NUM ? KB_SYMBOLS : KB_LOWER], FACE_MEDIUM, TYPE(16), cx, cy, ink, 256);
    else
        mark(q->kind, s->ret, cx, cy, 22, ink);
}
static void gr_draw(const void *k_, const kb_host *h) {
    const gr_st *s = k_;
    rect_t clip = clip_get(), on;
    (void)h;
    for (int k = 0; k < s->n; ++k) {
        const gkey *q = &s->key[k];
        if (rect_meet(clip, (rect_t){ (int)q->x - 1, (int)q->y - 1, (int)q->w + 3, (int)q->h + 3 }, &on)) key_draw(s, k);
    }
}
static rect_t gr_rect(const void *k_) { return ((const gr_st *)k_)->dirty; }

static void *gr_open(kb_host *h) {
    gr_st *s = calloc(1, sizeof *s);
    if (!s) abort(); /* a kilobyte: the entry has no keyboard without it */
    const entry_opts *o = kb_opts(h);
    kb_place p;
    gr_place(o->mode, &p);
    s->mode = o->mode, s->ret = o->ret, s->top = p.top, s->layer = o->mode == ENTRY_NUMBER ? L_PAD : L_LETTERS;
    s->press = s->sel = -1;
    kd_start(&s->model);
    build(s);
    return s;
}
static void gr_close(void *k_) {
    gr_st *s = k_;
    kd_keep(&s->model);
    free(s);
}
/* "glayer=L gsel=K pend=K idx=I cap=B gpress=K keys=N": the layer, the wheel's key, the pending character's key and
 * which of its group it is (-1 none), whether it is a capital, the key under a finger, the keys. Numbers alone. */
static int gr_trace(const void *k_, const kb_host *h, char *out, size_t room) {
    const gr_st *s = k_;
    (void)h;
    return snprintf(out, room, "glayer=%d gsel=%d pend=%d idx=%d cap=%d gpress=%d keys=%d", s->layer, s->sel, s->pend,
                    s->pend >= 0 ? s->idx : -1, s->pend >= 0 && s->cap, s->touch ? s->press : -1, s->n);
}
const kb_kind kb_groups = { .word = "groups",
                            .id = KB_KIND_GROUPS,
                            .place = gr_place,
                            .open = gr_open,
                            .event = gr_event,
                            .shut = gr_shut,
                            .step = gr_step,
                            .draw = gr_draw,
                            .rect = gr_rect,
                            .trace = gr_trace,
                            .close = gr_close,
                            .sounds = 1 };
