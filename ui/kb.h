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

enum { KB_IGNORED, KB_TOOK, KB_CLOSED }; /* an event's answer: nothing changed; something did; the page closed */
typedef struct kb_kind {
    const char *word; /* --keyboard's word for it */
    int id;           /* its KB_KIND_*, the Keyboard setting's number and a trace's kb= */
    int top;          /* its top on the screen: the text's forms and Search's results end above it, a finger from it down is its */
    int edge_swipe;   /* 1: it keeps clear of the left edge, so the edge swipe that shuts it may start over it */
    void *(*open)(kb_host *h); /* its state, for the text and mode kb_opts tells */
    /* a tick (IN_TICK), the wheel raw (IN_RING, with .ring), Centre's key events, and a finger that came down on it
     * (its down, moves and lift; an IN_TOUCH_UP of value 1 is a touch taken away, no tap): KB_* */
    int (*event)(void *k, kb_host *h, const input_t *e);
    void (*shut)(void *k); /* the keyboard was shut: what it was in the middle of ends (0: nothing to end) */
    uint64_t (*step)(void *k, kb_host *h, uint64_t now); /* its clock: when it is next due (ui_time's), 0 never */
    void (*draw)(const void *k, const kb_host *h);
    rect_t (*rect)(const void *k); /* everything it draws, for a change to mark */
    int (*trace)(const void *k, const kb_host *h, char *out, size_t room); /* its numbers in a script's trace */
    void (*close)(void *k);
    int ring; /* 1: it reads the wheel raw (IN_RING) */
} kb_kind;
extern const kb_kind kb_strip; /* the letter strip (kb_strip.c) */
const kb_kind *kb_current(void); /* the kind a text entry opens now: --keyboard's, else the Keyboard setting's */

#endif
