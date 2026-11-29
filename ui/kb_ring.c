/* The Ring keyboard (docs/ui-rewrite.md#text-entry, docs/oled-design.md#text-entry): the wheel is the alphabet. The
 * characters are drawn as a ring round the glass's edge, and the thumb's place on the wheel, not its travel, is the
 * character lit: touch the wheel anywhere and the character there is the one, with nothing to count and nothing to
 * scroll. One of the kinds a text entry opens (ui/kb.h, ui/entry.c); it reads the wheel raw (IN_RING, input.c).
 *
 * The ring: SLOTS stops, a to z and then the space, the erase key, the switch and the return key, clockwise from the
 * top, so a stop is 12 degrees of the wheel, 6.67 of its 200 places. They are drawn where the glass has room, along
 * a track a rounded rectangle TRACK_IN in from the edge (its corners following the glass's), a stop every 37 px or
 * so; the wheel's angle, not the track's, picks the stop, and the track's order is the wheel's. The text is inside
 * the ring (the entry's ring form), and Search's results too.
 *
 * The thumb: its place on the wheel lights the stop it is nearest, and the light stays on a stop until the thumb is
 * STICK of a stop past its middle, so a thumb resting between two does not flicker. Lifting types nothing and leaves
 * the light where the thumb was LIFT_MS before it left, since a thumb drags a little as it lifts. Centre types the
 * lit character (held, a letter's capital), erases on the erase key, switches on the switch (abc, 123, #+=, round)
 * and commits on the return key. A name's words start with a capital by themselves.
 *
 * Which place of the wheel is the top is the device's to say (the code does not hold it): ring_top, --ring-top N,
 * the place (1 to 200) at twelve o'clock, 1 unless given; `--page ring` reads it off a Q2. Places fall clockwise.
 *
 * With no raw report coming (a script's ticks, the emulator, a wheel that sends none), a tick moves the light a
 * stop, so the keyboard is never dead. By touch: a tap on a stop's drawing types it, read by the nearest stop.
 *
 * A number (ENTRY_NUMBER): thirteen stops, the digits, a point, the erase key and the return key, 27.7 degrees each. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kb.h"

#define SLOTS 30
#define TRACK_IN 22  /* the track, this far in from the glass's edge */
#define TRACK_R 58   /* ... its corners' radius (the glass's 80 less TRACK_IN) */
#define BAND 44      /* a finger within this of the edge is on the ring */
#define STICK 0.65f  /* of a stop: how far past a stop's middle the thumb goes before the light leaves it */
#define LIFT_MS 40   /* the light goes back to where the thumb was this long before it lifted */
#define RAW_MS 500   /* a tick steps the light only when no raw report came in this long */
#define TAP 10
#define HISTORY 8

enum { R_CHAR, R_SPACE, R_ERASE, R_MODE, R_RETURN, R_NONE };
enum { L_LETTERS, L_NUM, L_SYM, L_PAD };
static const char *const layer_chars[] = { "abcdefghijklmnopqrstuvwxyz", "0123456789-/:;()$&@\".,?!'[", "]{}#%^*+=_\\|~<>`", "0123456789." };
int ring_top = 1; /* --ring-top: the wheel's place at twelve o'clock */

typedef struct {
    int mode, ret, layer, n; /* n: the stops, SLOTS or a number's 13 */
    float x[SLOTS], y[SLOTS]; /* each stop's middle on the screen */
    int sel;                  /* the lit stop */
    int on;                   /* a thumb is on the wheel */
    uint64_t raw_at;          /* the last raw report */
    struct {
        unsigned ms;
        int slot;
    } was[HISTORY]; /* the light's last changes, for the lift */
    int was_n;
    int touch, down_x, down_y;
    rect_t dirty;
} ring_st;

static uint64_t ms_us(unsigned ms) { return (uint64_t)ms * 1000u; }

/* what stop i is: a character's, or the last four */
static int kind_of(const ring_st *s, int i, char *ch) {
    const char *chars = layer_chars[s->layer];
    int n = (int)strlen(chars), tail = s->layer == L_PAD ? 2 : 4;
    if (i >= s->n - tail) {
        int t = i - (s->n - tail);
        return s->layer == L_PAD ? (t ? R_RETURN : R_ERASE) : t == 0 ? R_SPACE : t == 1 ? R_ERASE : t == 2 ? R_MODE : R_RETURN;
    }
    if (i >= n) return R_NONE; /* a layer with fewer characters than stops */
    *ch = chars[i];
    return R_CHAR;
}

/* The point d px along the track from its top middle, clockwise: a rounded rectangle TRACK_IN in from the screen. */
static void along(float d, float *px, float *py) {
    const float pi = 3.14159265f, l = TRACK_IN, t = TRACK_IN, r = SCREEN_W - TRACK_IN, b = SCREEN_H - TRACK_IN, c = TRACK_R;
    const float top = r - l - 2 * c, side = b - t - 2 * c, arc = pi * c / 2, whole = 2 * top + 2 * side + 4 * arc;
    float seg[] = { top / 2, arc, side, arc, top, arc, side, arc, top / 2 };
    d = fmodf(fmodf(d, whole) + whole, whole);
    int k = 0;
    while (k < 8 && d > seg[k]) d -= seg[k++];
    float a = d / c;
    switch (k) {
    case 0: *px = SCREEN_W / 2.0f + d, *py = t; break;
    case 1: *px = r - c + c * sinf(a), *py = t + c - c * cosf(a); break;
    case 2: *px = r, *py = t + c + d; break;
    case 3: *px = r - c + c * cosf(a), *py = b - c + c * sinf(a); break;
    case 4: *px = r - c - d, *py = b; break;
    case 5: *px = l + c - c * sinf(a), *py = b - c + c * cosf(a); break;
    case 6: *px = l, *py = b - c - d; break;
    case 7: *px = l + c - c * cosf(a), *py = t + c - c * sinf(a); break;
    default: *px = l + c + d, *py = t; break;
    }
}
static float track_len(void) {
    return 2 * (SCREEN_W - 2 * TRACK_IN - 2 * TRACK_R) + 2 * (SCREEN_H - 2 * TRACK_IN - 2 * TRACK_R) + 2 * 3.14159265f * TRACK_R;
}
static rect_t slot_rect(const ring_st *s, int i) { return (rect_t){ (int)s->x[i] - 20, (int)s->y[i] - 20, 40, 40 }; }
static void touched(ring_st *s, int i) {
    if (i < 0 || i >= s->n) return;
    s->dirty = s->dirty.w ? rect_union(s->dirty, slot_rect(s, i)) : slot_rect(s, i);
}
static rect_t whole(void) { return (rect_t){ 0, 0, SCREEN_W, SCREEN_H }; }
static void build(ring_st *s) {
    s->n = s->layer == L_PAD ? 13 : SLOTS;
    for (int i = 0; i < s->n; ++i) along(track_len() * i / s->n, &s->x[i], &s->y[i]);
    if (s->sel >= s->n) s->sel = 0;
    s->dirty = whole();
}

/* The stop under the wheel's place x (1 to WHEEL_TURN, falling clockwise from ring_top), the light staying on `cur`
 * until the thumb is STICK of a stop past its middle. */
static int slot_at(const ring_st *s, int x, int cur) {
    float unit = (float)WHEEL_TURN / s->n, a = (float)(((ring_top - x) % WHEEL_TURN + WHEEL_TURN) % WHEEL_TURN);
    if (cur >= 0) {
        float off = a - cur * unit;
        off = off > WHEEL_TURN / 2 ? off - WHEEL_TURN : off < -WHEEL_TURN / 2 ? off + WHEEL_TURN : off;
        if (fabsf(off) <= STICK * unit) return cur;
    }
    return (int)(a / unit + 0.5f) % s->n;
}
/* the same, for a test and the entry's notes: how many of the wheel's places a stop is */
float kb_ring_unit(int number) { return (float)WHEEL_TURN / (number ? 13 : SLOTS); }

static void light(ring_st *s, int slot, unsigned ms) {
    if (slot == s->sel) return;
    touched(s, s->sel), touched(s, slot);
    s->sel = slot;
    if (s->was_n == HISTORY) memmove(s->was, s->was + 1, sizeof s->was - sizeof *s->was), --s->was_n;
    s->was[s->was_n].ms = ms, s->was[s->was_n++].slot = slot;
}

static int word_start(const ring_st *s, const kb_host *h) {
    int caret;
    const char *text = kb_text(h, &caret);
    return s->mode == ENTRY_NAME && (!caret || text[caret - 1] == ' ');
}
/* The lit stop pressed (held: a letter's capital): KB_*. */
static int act(ring_st *s, kb_host *h, int i, int held) {
    char c = 0;
    int kind = kind_of(s, i, &c);
    ui_keytick(kind == R_SPACE ? UI_TICK_SPACE : kind == R_ERASE ? UI_TICK_ERASE : kind == R_RETURN ? UI_TICK_RETURN : UI_TICK_KEY, i);
    switch (kind) {
    case R_CHAR:
        if (c >= 'a' && c <= 'z' && (held || word_start(s, h))) c -= 32;
        kb_type(h, c);
        break;
    case R_SPACE:
        kb_type(h, ' ');
        break;
    case R_ERASE:
        kb_erase(h);
        break;
    case R_MODE:
        s->layer = (s->layer + 1) % L_PAD;
        build(s);
        break;
    case R_RETURN:
        return kb_submit(h) ? KB_CLOSED : KB_TOOK;
    default:
        break;
    }
    return KB_TOOK;
}

static int ring_hit(const void *k_, int x, int y) {
    (void)k_;
    return x < BAND || x >= SCREEN_W - BAND || y < BAND || y >= SCREEN_H - BAND;
}
static int nearest(const ring_st *s, int x, int y) {
    int best = 0;
    float least = 1e9f;
    for (int i = 0; i < s->n; ++i) {
        float d = (s->x[i] - x) * (s->x[i] - x) + (s->y[i] - y) * (s->y[i] - y);
        if (d < least) least = d, best = i;
    }
    return best;
}

static int ring_event(void *k_, kb_host *h, const input_t *e) {
    ring_st *s = k_;
    uint64_t now = ui_time();
    s->dirty = (rect_t){ 0, 0, 0, 0 };
    if (e->type == IN_RING) {
        s->raw_at = now ? now : 1;
        if (!e->value) { /* lifted: the light where the thumb was LIFT_MS ago, and nothing typed */
            int back = s->sel;
            for (int i = s->was_n - 1; i >= 0 && e->ms - s->was[i].ms < LIFT_MS; --i) back = i ? s->was[i - 1].slot : s->was[i].slot;
            if (back != s->sel) touched(s, s->sel), touched(s, back), s->sel = back;
            s->on = 0, s->was_n = 0;
            return KB_TOOK;
        }
        if (!s->on) s->on = 1, s->was_n = 0, light(s, slot_at(s, e->x, -1), e->ms); /* landing: the stop under it, at once */
        else light(s, slot_at(s, e->x, s->sel), e->ms);
        return s->dirty.w ? KB_TOOK : KB_IGNORED;
    }
    if (e->type == IN_TICK) { /* the wheel's ticks come with its raw reports: they step the light only without them */
        if (s->raw_at && now - s->raw_at < ms_us(RAW_MS)) return KB_IGNORED;
        light(s, ((s->sel + e->value) % s->n + s->n) % s->n, e->ms);
        ui_click(0);
        return KB_TOOK;
    }
    if (e->type == IN_TOUCH_DOWN) {
        s->touch = 1, s->down_x = e->x, s->down_y = e->y;
        light(s, nearest(s, e->x, e->y), e->ms);
        return KB_TOOK;
    }
    if (e->type == IN_TOUCH_MOVE) return s->touch ? KB_TOOK : KB_IGNORED;
    if (e->type == IN_TOUCH_UP) {
        if (!s->touch) return KB_IGNORED;
        s->touch = 0;
        if (e->value || abs(e->x - s->down_x) >= TAP || abs(e->y - s->down_y) >= TAP) return KB_TOOK; /* taken away, or a drag: no tap */
        return act(s, h, s->sel, 0);
    }
    if (e->value != KEY_UI_CENTRE) return KB_IGNORED;
    if (e->type == IN_KEY_UP) return act(s, h, s->sel, 0);
    if (e->type == IN_KEY_HOLD) {
        char c = 0;
        return kind_of(s, s->sel, &c) == R_CHAR ? act(s, h, s->sel, 1) : KB_IGNORED;
    }
    return KB_IGNORED;
}
static void ring_shut(void *k_) {
    ring_st *s = k_;
    s->touch = 0, s->on = 0, s->was_n = 0;
    s->dirty = whole();
}

/* ---- drawing ---- */
static void label(const char *str, int face, int px, float cx, float mid, uint32_t rgb) {
    run_t r;
    run_make(&r, face, px, str, -1);
    run_draw(&r, cx - r.w / 2, mid - px / 2.0f, rgb, 256);
}
static void mark(int kind, int ret, float cx, float cy, float px, uint32_t rgb) {
    float k = px / 24.0f, x = cx - px / 2, y = cy - px / 2;
#define LINE(a, b, c, d, w) stroke_line(x + (a) * k, y + (b) * k, x + (c) * k, y + (d) * k, (w) * k, rgb, 1)
    if (kind == R_ERASE) {
        LINE(8, 6, 21, 6, 2), LINE(21, 6, 21, 18, 2), LINE(21, 18, 8, 18, 2), LINE(8, 18, 2.5f, 12, 2), LINE(2.5f, 12, 8, 6, 2);
        LINE(11.5f, 9.5f, 16.5f, 14.5f, 2), LINE(16.5f, 9.5f, 11.5f, 14.5f, 2);
    } else if (kind == R_SPACE) {
        LINE(4, 10, 4, 15, 2), LINE(4, 15, 20, 15, 2), LINE(20, 15, 20, 10, 2);
    } else if (ret == ENTRY_SAVE) {
        LINE(5.5f, 12.5f, 9.7f, 16.7f, 2.6f), LINE(9.7f, 16.7f, 18.5f, 7.8f, 2.6f);
    } else {
        LINE(5, 12, 19, 12, 2.4f), LINE(13.5f, 6.5f, 19, 12, 2.4f), LINE(19, 12, 13.5f, 17.5f, 2.4f);
    }
#undef LINE
}
/* A stop: its character in Text Secondary (Inter Regular 19), the marks the same, the return key's on a disc in the
 * accent; the lit stop on a disc in the accent with white ink and its character Inter Medium 22 (the return key's
 * turned white with the mark in the accent, as the strip's). */
static void slot_draw(const ring_st *s, int i) {
    char c[2] = { 0, 0 };
    int kind = kind_of(s, i, c), lit = i == s->sel;
    float x = s->x[i], y = s->y[i];
    if (kind == R_NONE) return;
    uint32_t ink = lit ? tok(TOK_ON_ACCENT) : tok(TOK_SECONDARY);
    if (kind == R_RETURN) {
        fill_disc(x, y, 16, lit ? tok(TOK_ON_ACCENT) : RGB_ACCENT, 1);
        mark(kind, s->ret, x, y, 18, lit ? RGB_ACCENT : tok(TOK_ON_ACCENT));
        return;
    }
    if (lit) fill_disc(x, y, 17, RGB_ACCENT, 1);
    if (kind == R_CHAR)
        label(c, lit ? FACE_MEDIUM : FACE_REGULAR, TYPE(lit ? 22 : 19), x, y, ink);
    else if (kind == R_MODE)
        label(kb_layer_names[s->layer == L_LETTERS ? KB_DIGITS : s->layer == L_NUM ? KB_SYMBOLS : KB_LOWER], FACE_MEDIUM, TYPE(13), x, y, ink);
    else
        mark(kind, s->ret, x, y, 18, ink);
}
static void ring_draw(const void *k_, const kb_host *h) {
    const ring_st *s = k_;
    rect_t clip = clip_get(), on;
    (void)h;
    for (int i = 0; i < s->n; ++i)
        if (rect_meet(clip, slot_rect(s, i), &on)) slot_draw(s, i);
}
static rect_t ring_rect(const void *k_) { return ((const ring_st *)k_)->dirty; }
static void ring_place(int mode, kb_place *p) {
    (void)mode;
    *p = (kb_place){ .top = SCREEN_H, .tall = 0, .ring = 1 };
}
static void *ring_open(kb_host *h) {
    ring_st *s = calloc(1, sizeof *s);
    if (!s) abort(); /* a few hundred bytes: the entry has no keyboard without them */
    s->mode = kb_opts(h)->mode, s->ret = kb_opts(h)->ret, s->layer = s->mode == ENTRY_NUMBER ? L_PAD : L_LETTERS;
    build(s);
    return s;
}
/* "rlayer=L rsel=I thumb=B stops=N": the layer, the lit stop, a thumb on the wheel, the stops. Numbers alone. */
static int ring_trace(const void *k_, const kb_host *h, char *out, size_t room) {
    const ring_st *s = k_;
    (void)h;
    return snprintf(out, room, "rlayer=%d rsel=%d thumb=%d stops=%d", s->layer, s->sel, s->on, s->n);
}
const kb_kind kb_ring = { .word = "ring",
                          .id = KB_KIND_RING,
                          .place = ring_place,
                          .open = ring_open,
                          .event = ring_event,
                          .hit = ring_hit,
                          .shut = ring_shut,
                          .draw = ring_draw,
                          .rect = ring_rect,
                          .trace = ring_trace,
                          .close = free,
                          .ring = 1,
                          .sounds = 1 };
