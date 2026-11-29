/* The keyboards under a text entry (ui/entry.c, docs/ui-rewrite.md#text-entry). The entry owns the text: where it
 * shows, its cursor, a password's dots, the most bytes, the selection, the loupe, and the keys every keyboard shares
 * (Previous, Next, Play/Pause, Return). A keyboard is the part low in the glass that picks characters: it is given
 * the wheel's ticks (and the wheel raw, if it asks), Centre, and a finger that comes down at or under its top, and
 * it types through the calls below. One is open at a time, the Keyboard setting's (kb_current). */
#ifndef Q2UI_KB_H
#define Q2UI_KB_H

#include "q2ui.h"

/* The characters every keyboard can type, by layer: every printable ASCII character but the space, which each
 * keyboard has a key for. The symbols are all 32, those most used in passwords first (search_strip.c ss_sets, the
 * same order). A number (ENTRY_NUMBER) is typed from KB_NUMBER_CHARS alone. */
enum { KB_LOWER, KB_UPPER, KB_DIGITS, KB_SYMBOLS, KB_LAYERS };
extern const char *const kb_layer_chars[KB_LAYERS];
extern const char *const kb_layer_names[KB_LAYERS]; /* what a layer's switch says: abc, ABC, 123, #+= */
#define KB_NUMBER_CHARS "0123456789."

typedef struct entry_st kb_host; /* the entry a keyboard types for */
const entry_opts *kb_opts(const kb_host *h);
int kb_shown(const kb_host *h);     /* the keyboard shows and has the wheel */
int kb_turn_cont(const kb_host *h); /* the tick being handled came within a turn's gap of the one before */
void kb_type(kb_host *h, char c);   /* c at the cursor, in place of a selection; nothing past the most bytes */
int kb_submit(kb_host *h);          /* the text handed to the caller: 1 when the page closed (the keyboard's state is gone) */
void kb_changed(kb_host *h);        /* the keyboard changed what shows from its step: laid out again and marked */
void kb_erase(kb_host *h);          /* the character before the cursor taken off, or the selection */
void kb_retype(kb_host *h, char c); /* the character before the cursor, one the keyboard typed, changed to c */
/* The character before the cursor is pending from `from` (ui_time's) for ms: one the keyboard may still change
 * (kb_retype), shown over a line in the accent that runs out as its time does; ms 0: settled, no line. */
void kb_pending(kb_host *h, uint64_t from, unsigned ms);
const char *kb_text(const kb_host *h, int *caret); /* the text and the cursor's byte in it: for what is likely next, never kept or written */

/* Where a keyboard sits for a text of `mode`: its top on the screen (the text's forms and Search's results end above
 * it, a finger from it down is its), and tall: it takes most of the glass, so the text shows in the one box over it
 * and Search's line takes the status row's place (entry.c). */
typedef struct {
    int top, tall;
    int ring; /* 1: it is drawn round the glass's edge: the text and Search's results sit inside it, the status row hidden */
} kb_place;

enum { KB_IGNORED, KB_TOOK, KB_CLOSED }; /* an event's answer: nothing changed; something did; the page closed */
typedef struct kb_kind {
    const char *word; /* --keyboard's word for it */
    int id;           /* its KB_KIND_*, the Keyboard setting's number and a trace's kb= */
    void (*place)(int mode, kb_place *out);
    int edge_swipe;   /* 1: it keeps clear of the left edge, so the edge swipe that shuts it may start over it */
    void *(*open)(kb_host *h); /* its state, for the text and mode kb_opts tells */
    /* a tick (IN_TICK), the wheel raw (IN_RING, with .ring), Centre's key events, and a finger that came down on it
     * (its down, moves and lift; an IN_TOUCH_UP of value 1 is a touch taken away, no tap): KB_* */
    int (*event)(void *k, kb_host *h, const input_t *e);
    int (*hit)(const void *k, int x, int y); /* a finger down here is the keyboard's (0: from its top down) */
    void (*shut)(void *k); /* the keyboard was shut: what it was in the middle of ends (0: nothing to end) */
    uint64_t (*step)(void *k, kb_host *h, uint64_t now); /* its clock: when it is next due (ui_time's), 0 never */
    void (*draw)(const void *k, const kb_host *h);
    rect_t (*rect)(const void *k); /* everything it draws, for a change to mark */
    int (*trace)(const void *k, const kb_host *h, char *out, size_t room); /* its numbers in a script's trace */
    void (*close)(void *k);
    int ring; /* 1: it reads the wheel raw (IN_RING) */
    int sounds; /* 1: it sounds its own keys (ui_keytick), Centre's among them: the toolkit's click at Centre's press is left out */
} kb_kind;
extern const kb_kind kb_strip;  /* the letter strip (kb_strip.c) */
extern const kb_kind kb_qwerty; /* QWERTY (kb_qwerty.c) */
extern const kb_kind kb_groups; /* Groups, multi-tap (kb_groups.c) */
extern const kb_kind kb_ring;   /* the Ring: the wheel is the alphabet (kb_ring.c) */

/* ---- kb_decode.c: which key a touch meant ---- */
#define KD_KEYS 48
typedef struct {
    int n;
    float cx[KD_KEYS], cy[KD_KEYS], hw[KD_KEYS], hh[KD_KEYS]; /* each key's middle and half its width and height, px */
    float unit_hw, unit_hh; /* a letter key's: a larger key is a run of these */
} kd_layout;
typedef struct {
    float sx, sy;   /* the touch's spread about where it was aimed, px */
    float ox, oy;   /* where touches land from the key's middle to start with, px (down is more) */
    float core;     /* the middle share of a key's half-size where a touch is that key whatever the prior */
    float weight;   /* the prior's weight against the touch */
    float lx, ly;   /* the offset learnt since, added to ox, oy */
    int ln;         /* ... from this many touches */
} kd_model;
int kd_nearest(const kd_layout *L, float x, float y); /* plain hit testing: the key whose box holds the point, else the nearest */
int kd_decode(const kd_layout *L, const kd_model *m, float x, float y, const float *logp); /* logp: each key's log prior, 0 none */
void kd_start(kd_model *m); /* the model as a keyboard opens: its starting numbers and the offset learnt so far */
void kd_keep(const kd_model *m); /* ... and as it closes: the offset it learnt kept for the next */
void kd_learn(kd_model *m, const kd_layout *L, int key, float x, float y); /* a touch accepted as `key` teaches the offset */
/* ---- kb_prior.c: what is likely next ---- */
#define KB_PRIOR_N 27 /* the space (0) and a to z */
int kb_prior(int mode, const char *text, int caret, float logp[KB_PRIOR_N]); /* 0: this text has no prior */
unsigned kb_prior_gen(void); /* changes when an answer of Q2LIB/1's search-next lands (or the library under one changes): a prior made before is made again */
/* Search's characters that can follow text (before caret, which is above 0): can[c] 1 for each of the space (0) and a to z
 * (1 to 26) that does, from the same answer as the prior (kb_prior.c); 0 when none is known (nothing typed, no answer yet) */
int kb_follow(const char *text, int caret, unsigned char can[KB_PRIOR_N]);
/* ---- kb_qwerty.c, for a test of the decoder on its keys (test_engine.c --kbsim) ---- */
int kb_qwerty_layout(int mode, kd_layout *L, char chars[KD_KEYS], kd_model *m);
int kb_qwerty_prior(int mode, const char *text, int caret, const char *chars, int n, float logp[KD_KEYS]);
int kb_groups_layout(int mode, kd_layout *L, const char *chars[KD_KEYS]); /* ... and the Groups keyboard's keys (kb_groups.c) */
/* A key press's sound (kb.c): a letter's, the space's, the erase key's or the return key's; `key` varies a letter's
 * pitch a little from key to key. */
enum { UI_TICK_KEY, UI_TICK_SPACE, UI_TICK_ERASE, UI_TICK_RETURN };
void ui_keytick(int kind, int key);
const kb_kind *kb_current(void); /* the kind a text entry opens now: --keyboard's, else the Keyboard setting's */

#endif
