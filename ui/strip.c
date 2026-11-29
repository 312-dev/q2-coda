/* The letter strip: a text typed with the wheel, q2ui's own of today's payload's (patch/search_strip.c,
 * docs/oled-design.md#text-entry) for a name's or a box's page, and for Search. The text is typed where it
 * lives, on the page it is for, and the strip sits low in the glass under it. Search's results and
 * tabs are not here (ui/page_search.c): its form (strip_opts.body) types the query and hands them
 * the wheel.
 *
 * The strip is one loop the wheel walks, its stops: the set switcher docked at the pill's left (abc,
 * ABC, 123, #+=: every printable ASCII character between them), the set's characters and a space,
 * and the return key docked at its right, a circle as tall as the strip. The run of characters
 * starts at its first and scrolls only when the highlight comes within a cell of an edge, its
 * letters fading out where more of the set lies past that edge. One turn of the wheel (ticks closer
 * than GESTURE_MS) stops at either end, the switcher or the return key; a new turn goes on round to
 * the other.
 *
 * A number (strip_opts.numbers, an EQ band's Frequency or Q): the 123 set alone, its digits and a point, with no
 * space and no switch (the switcher shows 123 and Centre on it does nothing), the text selected as it opens so the
 * first key replaces it, as the payload's keyboard opens on its 123 page (patch/peq_ui.c numbers).
 *
 * Keys: Centre types the highlighted character at the text's cursor, cycles the set on the switcher
 * (the highlight stays there) and submits on the return key; Play/Pause submits from anywhere.
 * Return shuts the strip, never a submit: the strip goes, the text and its cursor stay, the wheel
 * does nothing, Centre or a tap in the text opens it again, and the next Return leaves with nothing
 * changed. A finger that comes down within SWIPE_EDGE of the left edge and drags right shuts it the
 * same way (the payload's search_strip_close); q2ui has no swipe back, so on the shut strip that
 * swipe does nothing. Previous and Next move the cursor; Previous held erases the character before it, again
 * and again, sooner each time (ERASE_*). Submitting hands the text to the caller's done, which
 * closes the page (0) or names what is wrong, shown as a toast with the strip left open.
 *
 * Return held (the payload's ss_hold_*): from HOLD_SHOW_MS into the hold the screen dims and a card
 * says "Keep holding to go back", its ring filling in the accent, and at HOLD_MS the page closes with
 * nothing changed; let go before, the card goes and the release is Return's press. The hold is the
 * strip's, never Control Center's (strip_hold, from main.c's hold of Return).
 *
 * The key pop: when the wheel or a drag lands on a character, or a tap types one, its key grows a
 * bubble holding it large (the payload's images, tools/art.py pop_images, drawn again here with the
 * engine's shapes and text); it goes POP_MS after the last step, and a spin faster than POP_FAST_MS
 * a step shows none until it stops, then one.
 *
 * Touch: a tap on a character types it, on the switcher cycles the set and on the return key
 * submits; a drag along the strip moves the highlight a cell per CELL px and types nothing. In the
 * text (the payload's ss_grab), a press puts the cursor at the nearest character boundary; held
 * LOUPE_HOLD_MS or moved TAP, the loupe shows over the cursor, the text at 1.6 times, and the cursor
 * follows the finger; held at an edge that cuts the text, the finger nudges it a character every
 * NUDGE_MS. The release leaves the cursor. A double tap selects a word and a triple tap the text,
 * the accent behind it and a handle at either end; a drag on from the double tap, or on a handle,
 * moves an end. Typing replaces a selection, Previous held deletes it, Previous or Next collapses
 * it. With the strip shut, a tap in the text opens it, the cursor there.
 *
 * Where the text shows (the payload's ss_place): given the row it was opened from, a box over that
 * row, the page under as it was above it, the text the row's whole width, or after the caller's label
 * at the right column (a cell); else a field of its own under its label (a password's "Password").
 * A password shows as dots, the character just typed for a second.
 *
 * Search's form (the payload's SS_FORM_QUERY, the page named "search"): the text on a query line at
 * the top after a magnifier, the hint before anything is typed, a rule under it, and the results
 * under that, to the strip's top while it is open and to the screen's foot while it is shut. Each
 * change of the text is told to the results (changed). The return key and Play/Pause hand the wheel
 * to them, the strip shutting; Return shuts the strip and puts the wheel on the query line, where
 * the line takes the selection bar, a turn down goes on to the results, Centre or a tap in the text
 * opens the strip again and Return leaves. While the results have the wheel every input but Return
 * is theirs; they give it back to the query line (a turn up past their top) or to the strip
 * (Previous). A finger on the results hands them the wheel. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "q2ui.h"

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
/* A row's or a cell's box: the row's own place, x 16 to 359, an accent line 2 px in round the raised
 * grey with 8 px corners; the label from x 24 in Text Secondary, the text from x 24 (a row) or
 * CELL_GAP past the label and not left of CELL_MIN (a cell), to the right column. The page under
 * shows down to UNDER_GAP above the strip, or to the box with a note under it. */
#define ROW_X 16
#define ROW_W (SCREEN_W - 2 * ROW_X)
#define ROW_R 8
#define ROW_LINE 2
#define ROW_TEXT 24
#define CELL_GAP 36
#define CELL_MIN 165
#define RIGHT 347
#define UNDER_GAP 8
#define NOTE_DY 24 /* a note's middle under its box */
/* A field: its label in 15 px Text Tertiary from x 40 on y 92, the field a raised pill from x 40 to
 * 335 and y 106 to 150 with 12 px corners, its text in Inter Medium 22 FIELD_IN in from either end;
 * a note on y 176 */
#define FIELD_X 40
#define FIELD_W 295
#define FIELD_Y 106
#define FIELD_H 44
#define FIELD_R 12
#define FIELD_IN 16
#define LABEL_Y 92
#define FIELD_NOTE_Y 176
/* The text in its place: the cursor kept KEEP px in from either edge while the text is wider than
 * its room, which fades it out over EDGE px at an edge that cuts it; the cursor, 2 px wide, blinks
 * BLINK_MS on and off, steady under Reduce Motion. A press within GRAB_DX of the text's ends and
 * GRAB_DY of its line is in the text. */
#define KEEP 10
#define EDGE 16
#define BLINK_MS 530
#define GRAB_DX 12
#define GRAB_DY 22
/* A finger in the text (search_strip.c SS_LOUPE_*): held LOUPE_HOLD_MS, or moved TAP, it shows the
 * loupe, a lens LOUPE_W by LOUPE_H with LOUPE_R corners and a 1 px LOUPE_LINE outline, its foot the
 * text's size and LOUPE_GAP over its line, centred on the cursor and kept LOUPE_IN inside the screen;
 * in it the text at 1.6 times (ZOOM) kept LOUPE_PAD in from its sides. It grows in from half its size
 * about its foot over LOUPE_GROW_MS, a frame at a time, and shows whole at once under Reduce Motion.
 * Held within KEEP of an edge that cuts the text, the finger nudges the cursor a character toward it
 * every NUDGE_MS. */
#define LOUPE_HOLD_MS 250
#define LOUPE_W 104
#define LOUPE_H 46
#define LOUPE_R 14
#define LOUPE_GAP 10
#define LOUPE_IN 4
#define LOUPE_PAD 4
#define LOUPE_LINE RGB_TERTIARY_L /* the mock-up's #6E6E6E, in either half */
#define LOUPE_GROW_MS 100
#define ZOOM(v) (((v) * 8 + 2) / 5)
#define NUDGE_MS 150
/* A selection (search_strip.c ss_sel): a second tap within MULTI_MS of a tap's release and MULTI_DX of
 * it selects the word there, a third all of the text, a fourth puts the cursor back. The highlight is
 * the accent at SEL_ALPHA behind the selected characters, the cursor's height; each end has a 2 px line
 * in the accent and a DOT px dot, over the start and under the end, which a press within HANDLE_DX of
 * grabs. */
#define MULTI_MS 350
#define MULTI_DX 20
#define SEL_ALPHA 0.4f
#define DOT 8
#define HANDLE_DX 12
enum { DRAG_CARET, DRAG_WORD, DRAG_HANDLE }; /* what a finger in the text moves (reach) */
/* Return held (search_strip.c ss_hold_*, search_strip_overlay): the card shows HOLD_SHOW_MS into the
 * hold and the page closes at HOLD_MS, input.c's KEY_HOLD_MS, the ring filling between a frame at a
 * time. The screen dims by black at 55% (HOLD_SCRIM of 255), the status row too, and over it, centred
 * on y HOLD_MID, a #1C1C1E card with 22 px corners, sized to its line with 24 px sides and 20 px above
 * and below: a 44 px ring (a 4 px #3A3A3C track, the accent filling it clockwise from the top over the
 * hold) round Phosphor's arrow-u-up-left (bold, 20 px, white), and 14 px under it HOLD_LINE in Inter
 * Medium 16 white, in either half. The hold's own IN_KEY_HOLD, if it comes within HOLD_LATE_MS of the
 * page closing, is the strip's too (strip_hold). */
#define HOLD_SHOW_MS 200
#define HOLD_MS KEY_HOLD_MS
#define HOLD_LATE_MS 400
#define HOLD_SCRIM 140
#define HOLD_MID 160
#define HOLD_CARD_H 122
#define HOLD_RING 22 /* the ring's radius to its line's middle */
#define HOLD_LINE "Keep holding to go back"
/* Search's query line (search_strip.c SS_QUERY_*, its sheet's y plus 58): the text from QUERY_X to QUERY_R on y
 * QUERY_Y, the magnifier's lens a GLASS_R px ring centred GLASS_X, QUERY_Y - 2 with its handle down to the right, a
 * 1 px rule in the raised grey from x 24 to 351 on RULE_Y, and the results from BODY_Y; the line's selection bar,
 * while the wheel is on it, a row's from y 58 */
#define QUERY_Y 74
#define QUERY_X 48
#define QUERY_R 351
#define GLASS_X 31
#define GLASS_R 6
#define RULE_Y 93
#define BODY_Y 98
/* The edge swipe (patch/swipe_back.c SB_*): a finger down within SWIPE_EDGE of the left edge, claimed
 * once it has moved SWIPE_CLAIM right and more right than up or down */
#define SWIPE_EDGE 24
#define SWIPE_CLAIM 10
#define PEEK_MS 1000 /* a password's last character typed shows this long */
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
#define GESTURE_MS 250  /* ticks of the wheel closer than this are one turn */
/* Previous held: the first erase this long into the hold, the next ERASE_GAP_MS after it, and each
 * after that 15% sooner than the one before, down to ERASE_MIN_MS */
#define ERASE_HOLD_MS 450
#define ERASE_GAP_MS 500
#define ERASE_MIN_MS 110

/* The sets the switcher cycles: every printable ASCII character but the space, which ends each; #+=
 * the 32 symbols, those most used in passwords first (search_strip.c ss_sets, the same order). */
enum { SET_LOWER, SET_UPPER, SET_DIGITS, SET_SYMBOLS, SETS };
static const char *const sets[SETS] = { "abcdefghijklmnopqrstuvwxyz", "ABCDEFGHIJKLMNOPQRSTUVWXYZ", "0123456789",
                                        "!@#$%&*-_.?/+=:;,'\"()[]{}<>^~`\\|" };
static const char *const set_names[SETS] = { "abc", "ABC", "123", "#+=" };
#define NUMBER_SET "0123456789." /* a number's run (strip_opts.numbers), named 123 */
enum { FORM_ROW, FORM_CELL, FORM_FIELD, FORM_QUERY }; /* where the text shows */

typedef struct {
    strip_opts o;
    char text[STRIP_MAX + 1];
    int cur, max;  /* the cursor's byte in text, always a character's first; the bytes typed at most */
    int open;      /* the strip shows and has the wheel; 0: shut */
    int stop, set, off, halted; /* the highlight's stop, the set, the run's first cell shown; a turn stopped at an end */
    uint64_t turn_at;           /* the wheel's last tick */
    int pop;                    /* the pop: 0 none, 1 shown, 2 inside a spin, shown when it stops */
    uint64_t pop_due, pop_step_at;
    int prev_down, erased;      /* Previous held: down, and erasing */
    unsigned gap;               /* ... the last erase's gap, ms */
    uint64_t erase_at;
    uint64_t typed_at;          /* a password's last character typed (its peek); 0: none */
    uint64_t blink_at;          /* the cursor's blink, lit from here */
    int lit;                    /* ... lit as last drawn */
    int on_body;                /* Search's: its results have the wheel (the strip shut) */
    int body_touch;             /* ... a finger on them, theirs until it lifts */
    char said[STRIP_MAX + 1];   /* ... the text as last told to them */
    /* a finger: 1 on the strip, 2 in the text (grab), 3 in the text of the shut strip (a tap opens it);
     * where it went down, cells it moved */
    int touch, down_x, down_y, swiped;
    int from_edge; /* ... it came down within SWIPE_EDGE of the left edge on the open strip: maybe the edge swipe */
    /* ... in the text: the loupe shows, the edge it nudges toward (-1, 1; 0 none), where it is */
    int grab, loupe, nudge, grab_x;
    uint64_t grab_at, loupe_at, nudge_at; /* its press; the loupe shown; the next nudge */
    float grown;                          /* the loupe's growth as last stepped, 0 (half size) to 1 */
    /* The selection: from the byte mark - 1 (0: none) to the cursor, either way round (sel); a double
     * tap's word, which a drag on from it keeps; the last tap's x and release, and how many came in a
     * row; what the finger in the text moves, DRAG_* */
    int mark, word_a, word_b, tap_x, taps, drag;
    uint64_t tap_at;
    uint64_t hold_at; /* Return's press (0 none) */
    int held, card_w; /* the hold's card shows; its width, set by its line */
    float ring;       /* ... its ring's share filled, as last stepped */
    uint32_t *under;            /* the page under as the strip opened over it (a row's or a cell's form) */
    int form, row_y, row_h;
    /* the text as laid out (lay): what shows, each character boundary's x, the text's room and line;
     * with the loupe up, each boundary's x at 1.6 times from the text's start, and the loupe's box whole */
    char shown[STRIP_MAX * 3 + 1];
    int n;
    float edge[STRIP_MAX + 1], zedge[STRIP_MAX + 1];
    float scroll, label_w;
    int x0, x1, y, face, px, ch, cut_l, cut_r;
    rect_t lbox;
} strip_st;

static const char *run_chars(const strip_st *s) { return s->o.numbers ? NUMBER_SET : sets[s->set]; }
/* the set's characters, then the space (none in a number) */
static int run_len(const strip_st *s) { return (int)strlen(run_chars(s)) + !s->o.numbers; }
static int stops(const strip_st *s) { return run_len(s) + 2; } /* the switcher (0), the run's entries (1 on), the return key */
static int on_ret(const strip_st *s) { return s->stop == stops(s) - 1; }
static int in_run(const strip_st *s) { return s->stop > 0 && !on_ret(s); }
static char char_of(const strip_st *s, int e) { return e < (int)strlen(run_chars(s)) ? run_chars(s)[e] : ' '; }
static int cell_x(const strip_st *s, int e) { return RUN_L + PAD + (e - s->off) * CELL; }
static uint64_t ms_us(unsigned ms) { return (uint64_t)ms * 1000u; }
/* when Return's hold closed the strip, for that hold's IN_KEY_HOLD (strip_hold); 0 none. Never the
 * time | 1, which is a microsecond after an even time: the same frame's time less it would wrap. */
static uint64_t hold_closed;
/* the hold card's ring, its middle 44 px under the card's top, and its box with the line's width */
#define RING_CY (HOLD_MID - HOLD_CARD_H / 2 + 44)
static rect_t ring_rect(void) { return (rect_t){ SCREEN_W / 2 - HOLD_RING - 4, RING_CY - HOLD_RING - 4, 2 * HOLD_RING + 8, 2 * HOLD_RING + 8 }; }

/* The run kept about the highlight: shown from its first entry, scrolled only to keep the highlight a
 * cell in from either edge. */
static void follow(strip_st *s) {
    if (!in_run(s)) return;
    int r = s->stop - 1, most = run_len(s) - VISIBLE;
    if (r < s->off + 1) s->off = r - 1 > 0 ? r - 1 : 0;
    if (r > s->off + VISIBLE - 2) s->off = r - VISIBLE + 2 < most ? r - VISIBLE + 2 : most;
    if (s->off < 0) s->off = 0;
}

/* A byte inside a character (UTF-8 typed elsewhere, a name the service holds): stepped over whole. A
 * password shows a dot a byte, so it steps a byte at a time. */
static int mid(const strip_st *s, int at) { return !s->o.secret && (s->text[at] & 0xc0) == 0x80; }
static int next_at(const strip_st *s, int at, int dir) {
    if (dir < 0 && at > 0) do
            --at;
        while (at > 0 && mid(s, at));
    if (dir > 0 && s->text[at]) do
            ++at;
        while (mid(s, at));
    return at;
}
static int chars_before(const strip_st *s, int at) {
    int k = 0;
    for (int i = 0; i < at && s->text[i]; ++i) k += !mid(s, i);
    return k;
}
static int byte_of(const strip_st *s, int k) {
    int at = 0;
    for (; k > 0 && s->text[at]; --k) at = next_at(s, at, 1);
    return at;
}

/* The text laid out where it shows: what shows (a password's dots, the character just typed for
 * PEEK_MS), its room and line by form, each boundary's x, and the scroll keeping the cursor KEEP px in.
 * Run after every change, so the draw lays nothing out. */
static void lay(strip_st *s) {
    uint64_t now = ui_time();
    int peek = s->o.secret && s->typed_at && now - s->typed_at < ms_us(PEEK_MS) && s->cur > 0;
    int at[STRIP_MAX + 1], len = 0, k = 0;
    for (int i = 0; s->text[i]; i = next_at(s, i, 1), ++k) {
        int next = next_at(s, i, 1);
        at[k] = len;
        if (s->o.secret && !(peek && i == s->cur - 1))
            memcpy(s->shown + len, "\xe2\x80\xa2", 3), len += 3; /* U+2022, a bullet */
        else
            memcpy(s->shown + len, s->text + i, (size_t)(next - i)), len += next - i;
    }
    at[k] = len;
    s->shown[len] = 0, s->n = k;
    if (s->form == FORM_FIELD) {
        s->x0 = FIELD_X + FIELD_IN, s->x1 = FIELD_X + FIELD_W - FIELD_IN, s->y = FIELD_Y + FIELD_H / 2;
        s->face = FACE_MEDIUM, s->px = TYPE(22), s->ch = 26;
    } else if (s->form == FORM_QUERY) {
        s->x0 = QUERY_X, s->x1 = QUERY_R, s->y = QUERY_Y;
        s->face = FACE_REGULAR, s->px = TYPE(20), s->ch = 25;
    } else {
        s->x0 = ROW_TEXT, s->x1 = RIGHT, s->y = s->row_y + s->row_h / 2;
        s->face = FACE_REGULAR, s->px = TYPE(20), s->ch = 25;
        if (s->form == FORM_CELL) {
            s->label_w = text_width(FACE_REGULAR, TYPE(20), s->o.label);
            s->x0 = ROW_TEXT + (int)(s->label_w + 0.5f) + CELL_GAP;
            if (s->x0 < CELL_MIN) s->x0 = CELL_MIN;
        }
    }
    char part[sizeof s->shown];
    for (int j = 0; j <= k; ++j) {
        memcpy(part, s->shown, (size_t)at[j]), part[at[j]] = 0;
        s->edge[j] = j ? text_width(s->face, s->px, part) : 0;
    }
    float room = (float)(s->x1 - s->x0), full = s->edge[k] + 3, cx = s->edge[chars_before(s, s->cur)], left;
    if (full <= room) {
        left = s->form == FORM_CELL ? s->x1 - full : s->x0;
        s->scroll = 0;
    } else {
        float sc = s->scroll;
        if (sc < cx - room + KEEP) sc = cx - room + KEEP;
        if (sc > cx - KEEP) sc = cx - KEEP;
        if (sc > full - room) sc = full - room;
        if (sc < 0) sc = 0;
        s->scroll = sc;
        left = s->x0 - sc;
    }
    for (int j = 0; j <= k; ++j) s->edge[j] += left;
    s->cut_l = left < s->x0, s->cut_r = left + full > s->x1;
    if (!s->loupe) return;
    /* the loupe: centred on the cursor, kept LOUPE_IN inside the screen; its foot the text's size (AWTK's px
     * back to the design's) and LOUPE_GAP over the text's line, at least LOUPE_IN from the screen's top */
    for (int j = 0; j <= k; ++j) {
        memcpy(part, s->shown, (size_t)at[j]), part[at[j]] = 0;
        s->zedge[j] = j ? text_width(s->face, ZOOM(s->px), part) : 0;
    }
    int c = (int)(s->edge[chars_before(s, s->cur)] + 0.5f), half = LOUPE_W / 2,
        top = s->y - (s->px * 100 + 60) / 121 - LOUPE_GAP - LOUPE_H;
    c = c < LOUPE_IN + half ? LOUPE_IN + half : c > SCREEN_W - LOUPE_IN - half ? SCREEN_W - LOUPE_IN - half : c;
    s->lbox = (rect_t){ c - half, top < LOUPE_IN ? LOUPE_IN : top, LOUPE_W, LOUPE_H };
}

/* What a change touches, marked: the text's place (its box or field, the label, the note, and a
 * selection's handles, whose dots reach past a row's box) and the strip with the pop's room over it. */
static rect_t text_rect(const strip_st *s) {
    if (s->form == FORM_QUERY) return (rect_t){ 0, QUERY_Y - 16 - DOT, SCREEN_W, 32 + 2 * DOT };
    if (s->form == FORM_FIELD) return (rect_t){ 0, LABEL_Y - 16, SCREEN_W, FIELD_NOTE_Y + 12 - (LABEL_Y - 16) };
    return (rect_t){ 0, s->row_y - DOT, SCREEN_W, s->row_h + NOTE_DY + 12 + DOT };
}
static void marks(strip_st *s) {
    if (s->loupe) ui_mark(s->lbox); /* where the loupe was */
    if (s->o.body && strcmp(s->text, s->said)) { /* Search's results follow the text */
        memcpy(s->said, s->text, sizeof s->said);
        s->o.body->changed(s->text);
    }
    lay(s);
    if (s->loupe) ui_mark(s->lbox);
    ui_mark(text_rect(s));
    ui_mark((rect_t){ STRIP_X, STRIP_Y + KEY_IN + POP_KEY_H - POP_H, STRIP_RX - STRIP_X, POP_H - KEY_IN - POP_KEY_H + STRIP_H });
}
/* ... after a key or a finger: the cursor lit, its blink starting over, as a text field's stays lit while it moves */
static void dirty(strip_st *s) {
    s->blink_at = ui_time();
    marks(s);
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
static int popping(const strip_st *s) { return s->pop == 1 && s->open && in_run(s) && char_of(s, s->stop - 1) != ' '; }

/* The highlight a stop on round the loop, dir 1 or -1. A tick of the turn that stopped on the switcher
 * or the return key (cont: closer than GESTURE_MS to the one before) goes nowhere; a new turn goes on. */
static int turn(strip_st *s, int dir, int cont) {
    if (s->halted && cont) return 0;
    s->stop = ((s->stop + dir) % stops(s) + stops(s)) % stops(s);
    s->halted = !s->stop || on_ret(s);
    follow(s);
    if (in_run(s)) pop_step(s);
    return 1;
}

/* The selection's bytes, a to b; 0 while there is only the cursor. */
static int sel(const strip_st *s, int *a, int *b) {
    int m = s->mark - 1;
    if (!s->mark || m == s->cur) return 0;
    *a = m < s->cur ? m : s->cur, *b = m < s->cur ? s->cur : m;
    return 1;
}
/* The selection taken out, the cursor where it began. A space it leaves doubled stays: the strip
 * types a space anywhere, as a box does. */
static void cut_sel(strip_st *s) {
    int a, b;
    if (!sel(s, &a, &b)) return;
    memmove(s->text + a, s->text + b, strlen(s->text + b) + 1);
    s->cur = a, s->mark = 0;
    s->typed_at = 0;
}
/* The word around byte at (spaces end it; the one a boundary ends, else the one it starts), or the
 * run of spaces it is in: a double tap's. A password's words don't show, so its word is all of it. */
static void word(strip_st *s, int at) {
    int a = at, b = at, sp;
    if (s->o.secret) {
        s->word_a = 0, s->word_b = (int)strlen(s->text);
        return;
    }
    if ((!s->text[a] || s->text[a] == ' ') && a > 0 && s->text[a - 1] != ' ') --a; /* the word it ends */
    sp = s->text[a] == ' ';
    while (a > 0 && (s->text[a - 1] == ' ') == sp) --a;
    while (s->text[b] && (s->text[b] == ' ') == sp) ++b;
    s->word_a = a, s->word_b = b;
}

/* Run entry e typed at the cursor, in place of a selection; nothing past the most bytes. What the
 * strip types is ASCII, a byte each. A space goes in anywhere, as a box's does: a password may hold
 * them. */
static void type(strip_st *s, int e) {
    cut_sel(s);
    s->mark = 0;
    int n = (int)strlen(s->text);
    if (n >= s->max) return;
    memmove(s->text + s->cur + 1, s->text + s->cur, (size_t)(n - s->cur + 1));
    s->text[s->cur++] = char_of(s, e);
    s->typed_at = s->o.secret ? (ui_time() ? ui_time() : 1) : 0; /* 0 is none: a stamp never ahead of now */
}
/* The character before the cursor taken off (Previous held), or the selection; nothing at the text's
 * start. */
static void erase(strip_st *s) {
    int at = s->cur, a, b;
    if (sel(s, &a, &b)) {
        cut_sel(s);
        return;
    }
    s->mark = 0;
    if (!at) return;
    s->cur = next_at(s, at, -1);
    memmove(s->text + s->cur, s->text + at, strlen(s->text + at) + 1);
    s->typed_at = 0; /* the peek went with it */
}
/* Previous or Next pressed: a selection collapsed to its start or end, else the cursor stepped. */
static void move(strip_st *s, int dir) {
    int a, b;
    if (sel(s, &a, &b))
        s->cur = dir < 0 ? a : b;
    else
        s->cur = next_at(s, s->cur, dir);
    s->mark = 0;
    s->typed_at = 0; /* a password's peek is the character just typed alone */
}

/* Submitted, by the return key, its tap or Play/Pause: the text to done, and the page closed when it
 * takes it (1: the state is gone), else its words as a toast and the strip as it was. */
static void shut(strip_st *s);
static int submit(strip_st *s) {
    if (s->o.body) { /* Search's: the strip shuts and the results take the wheel, or the query line does */
        shut(s);
        s->on_body = s->o.body->enter(0);
        return 0;
    }
    const char *why = s->o.done ? s->o.done(s->text) : 0;
    if (why) {
        notice_toast(why);
        return 0;
    }
    ui_pop_still();
    return 1;
}

/* Centre on the strip: the switcher's next set, the highlight staying on it; the return key's submit
 * (1: the page closed); the character typed. */
static int centre(strip_st *s) {
    if (!s->stop) {
        if (!s->o.numbers) s->set = (s->set + 1) % SETS, s->off = 0; /* a number's set stays */
    }
    else if (on_ret(s))
        return submit(s);
    else
        type(s, s->stop - 1);
    return 0;
}

/* The finger in the text let go, or the strip shut: the loupe and the nudge stop, the cursor where it
 * is. The loop's status row is drawn by the loop again (the loupe may reach over it: strip_draw draws
 * it under the loupe meanwhile). */
static void ungrab(strip_st *s) {
    if (s->loupe) ui_mark(s->lbox), ui_status_hidden = s->held;
    s->grab = s->loupe = s->nudge = 0;
}

/* Return's hold over, its card gone (the status row the loop's again but under a loupe). */
static void hold_end(strip_st *s) {
    s->hold_at = 0;
    if (s->held) s->held = 0, ui_status_hidden = s->loupe, ui_mark_all();
}

/* the strip shut: the text and its cursor stay where they are; Previous's hold, the pop and a finger in the text end */
static void shut(strip_st *s) {
    s->open = 0, s->prev_down = s->erased = 0, s->pop = 0, s->touch = s->from_edge = 0;
    ungrab(s);
    if (s->o.body) ui_mark_all(); /* Search's results run on to the screen's foot */
}
/* Search's query line has the wheel: the strip shut and the results not holding it */
static int on_field(const strip_st *s) { return s->o.body && !s->open && !s->on_body; }

/* The cursor at the boundary nearest x, in characters, as laid out. */
static int nearest(const strip_st *s, int x) {
    int best = 0;
    for (int k = 1; k <= s->n; ++k)
        if ((s->edge[k] - (float)x) * (s->edge[k] - (float)x) < (s->edge[best] - (float)x) * (s->edge[best] - (float)x)) best = k;
    return best;
}
static int in_text(const strip_st *s, int x, int y) {
    return x >= s->x0 - GRAB_DX && x <= s->x1 + GRAB_DX && y >= s->y - GRAB_DY && y <= s->y + GRAB_DY;
}

/* Whether the text is cut at its left (dir -1) or right (1), as laid out. */
static int cut(const strip_st *s, int dir) { return dir < 0 ? s->cut_l : s->cut_r; }

/* The loupe up, at half its size (whole under Reduce Motion), the loop's status row left to
 * strip_draw so the loupe can reach over it. */
static void loupe_show(strip_st *s) {
    s->loupe = 1, s->loupe_at = ui_time();
    s->grown = ui_reduce_motion ? 1 : 0;
    ui_status_hidden = 1;
    ui_mark(status_rect());
}

/* The finger at byte at: the cursor there; a selection's moving end there (a handle's, kept off the
 * other end), or, on from a double tap, the word and on to there. */
static void reach(strip_st *s, int at) {
    if (s->drag == DRAG_WORD) {
        int out = at < s->word_a || at > s->word_b;
        s->mark = (at < s->word_a ? s->word_b : s->word_a) + 1;
        s->cur = out ? at : s->word_b;
    } else if (s->drag != DRAG_HANDLE || at != s->mark - 1)
        s->cur = at;
}

/* What the finger holds (reach) where it is: at the boundary nearest it, or, with the loupe up and the
 * finger held KEEP from an edge that cuts the text, there and then a character on toward the edge, at
 * once and every NUDGE_MS after (strip_step). */
static void aim(strip_st *s) {
    int x = s->grab_x, dir = !s->loupe                         ? 0
                             : x < s->x0 + KEEP && cut(s, -1) ? -1
                             : x > s->x1 - KEEP && cut(s, 1)  ? 1
                                                              : 0;
    if (dir && dir == s->nudge) return; /* nudging already */
    s->nudge = dir;
    s->typed_at = 0;
    reach(s, next_at(s, byte_of(s, nearest(s, x)), dir));
    if (dir) s->nudge_at = ui_time() + ms_us(NUDGE_MS);
}

/* A finger in the text: its press puts the cursor at the boundary nearest it; held (strip_step) or
 * moved, the loupe shows and the cursor follows it; the release leaves the cursor where it is. A
 * second press soon after a tap and near it selects the word there, a third the text, a fourth puts
 * the cursor back; a press on a selection's handle takes that end. */
static void grab_down(strip_st *s, int x) {
    uint64_t now = ui_time();
    int again = s->taps && now - s->tap_at < ms_us(MULTI_MS) && abs(x - s->tap_x) < MULTI_DX, a, b, end = -1;
    s->grab = 1, s->loupe = 0, s->nudge = 0, s->grab_x = x, s->grab_at = now;
    s->taps = again && s->taps < 3 ? s->taps + 1 : 1;
    s->drag = DRAG_CARET;
    if (s->taps == 1 && sel(s, &a, &b)) { /* on a handle: the nearer end's */
        int da = abs((int)(s->edge[chars_before(s, a)] + 0.5f) - x), db = abs((int)(s->edge[chars_before(s, b)] + 0.5f) - x);
        end = db <= da && db < HANDLE_DX ? b : da < HANDLE_DX ? a : -1;
    }
    if (end >= 0) {
        if (end == s->mark - 1) s->mark = s->cur + 1; /* the anchor's: the two swap */
        s->cur = end, s->taps = 0, s->drag = DRAG_HANDLE;
    } else if (s->taps == 1) {
        s->mark = 0;
        aim(s);
    } else { /* the word there, or all of it */
        word(s, byte_of(s, nearest(s, x)));
        if (s->taps == 3) s->word_a = 0, s->word_b = (int)strlen(s->text);
        s->drag = DRAG_WORD;
        reach(s, s->word_b);
        s->typed_at = 0;
    }
}
/* ... let go: a tap's release starts the next tap's clock; a hold or a handle's drag counts no tap */
static void grab_up(strip_st *s) {
    if (s->loupe || s->drag == DRAG_HANDLE)
        s->taps = 0;
    else
        s->tap_at = ui_time(), s->tap_x = s->down_x;
    ungrab(s);
}
static void grab_move(strip_st *s, int x, int tap) {
    s->grab_x = x;
    if (!s->loupe && !tap) loupe_show(s), lay(s);
    aim(s);
}

/* A finger: on the strip a drag moves the highlight (CELL px a stop, as one turn), a tap types,
 * cycles the set or submits by where it went down; in the text it is grab_down's, and a tap in the
 * shut strip's text opens it with the cursor there. From the left edge, wherever it lands, its swipe
 * right shuts the open strip once claimed, whatever it was doing till then. 1: the page closed. */
static int finger(strip_st *s, const input_t *e) {
    if (e->type == IN_TOUCH_DOWN) {
        s->touch = s->open && e->y >= STRIP_Y ? 1 : !in_text(s, e->x, e->y) ? 0 : s->open ? 2 : 3;
        s->down_x = e->x, s->down_y = e->y, s->swiped = 0;
        s->from_edge = s->open && e->x < SWIPE_EDGE;
        if (s->touch == 2) grab_down(s, e->x);
        return 0;
    }
    int dx = e->x - s->down_x, dy = e->y - s->down_y, tap = abs(dx) < TAP && abs(dy) < TAP;
    if (e->type == IN_TOUCH_UP && e->value) { /* Control Center's pull took the touch (ui.c pulled): over, no tap */
        ungrab(s);
        s->touch = s->from_edge = 0;
        return 0;
    }
    if (s->from_edge && !tap) { /* the edge swipe's claim shuts the strip, the page kept; a drag first another way is the page's */
        if (dx >= SWIPE_CLAIM && dx > abs(dy)) return shut(s), 0;
        if (abs(dx) >= SWIPE_CLAIM || abs(dy) >= SWIPE_CLAIM) s->from_edge = 0;
    }
    if (e->type == IN_TOUCH_UP) s->from_edge = 0;
    if (!s->touch) return 0;
    if (s->touch == 2) {
        if (e->type == IN_TOUCH_MOVE)
            grab_move(s, e->x, tap);
        else
            grab_up(s), s->touch = 0;
        return 0;
    }
    if (s->touch == 3) { /* the shut strip's text: a drag from it is no tap */
        if (!tap)
            s->touch = 0;
        else if (e->type == IN_TOUCH_UP) {
            s->touch = 0, s->open = 1, s->on_body = 0;
            if (s->o.body) ui_mark_all(); /* Search's results end above the strip again */
            grab_down(s, s->down_x);
            grab_up(s);
        }
        return 0;
    }
    if (s->touch == 1 && !tap) { /* the finger drags the run: to the left, on along it */
        int cells = -dx / CELL;
        for (int i = 0; i < abs(cells - s->swiped); ++i) turn(s, cells > s->swiped ? 1 : -1, s->swiped || i);
        s->swiped = cells;
    }
    if (e->type == IN_TOUCH_MOVE) return 0;
    int x = s->down_x;
    s->touch = 0;
    if (!tap) return 0;
    if (x < STRIP_X || x >= STRIP_RX) {
        /* off the pill */
    } else if (x < CHIP_R) { /* the switcher: the next set */
        s->stop = 0, s->halted = 1;
        centre(s);
    } else if (x >= RET_L) { /* the return key: submitted */
        s->stop = stops(s) - 1, s->halted = 1;
        return submit(s);
    } else if (x >= RUN_L + PAD && x < RUN_R) {
        int c = (x - RUN_L - PAD) / CELL + s->off;
        if (c < run_len(s) && c < s->off + VISIBLE) {
            s->stop = c + 1, s->halted = 0;
            follow(s);
            pop_step(s);
            type(s, c);
        }
    }
    return 0;
}

/* Search's: a finger on the results, the results' inputs while they have the wheel, and a turn down off the query
 * line; 1 when the input was theirs. Return stays the page's: its press leaves, its hold is the strip's card. */
static int body_event(strip_st *s, const input_t *e) {
    const strip_body *b = s->o.body;
    int touch = e->type == IN_TOUCH_DOWN || e->type == IN_TOUCH_MOVE || e->type == IN_TOUCH_UP;
    if (e->type == IN_TOUCH_DOWN && e->y >= BODY_Y && (!s->open || e->y < STRIP_Y - UNDER_GAP) && b->enter(2)) {
        if (s->open) shut(s);
        s->on_body = 1, s->body_touch = 1;
        ui_mark_all();
    }
    if (touch && s->body_touch) {
        if (e->type == IN_TOUCH_UP) s->body_touch = 0;
        b->event(e);
        return 1;
    }
    if (!s->on_body) {
        if (!on_field(s) || e->type != IN_TICK || e->value < 0 || !b->enter(1)) return 0;
        s->on_body = 1;
        ui_click(0);
        ui_mark_all();
        return 1;
    }
    if ((e->type == IN_KEY_DOWN || e->type == IN_KEY_UP) && e->value == KEY_UI_RETURN) return 0;
    int to = b->event(e);
    if (to != STRIP_KEEP && s->on_body) {
        s->on_body = 0, s->open = to == STRIP_TO_STRIP;
        s->blink_at = ui_time();
        ui_mark_all();
    }
    return 1;
}

static void strip_event(void *st, const input_t *e) {
    strip_st *s = st;
    uint64_t now = ui_time();
    if (s->o.body && body_event(s, e)) return;
    if (e->type == IN_TICK) {
        int cont = s->turn_at && now - s->turn_at < ms_us(GESTURE_MS);
        s->turn_at = now ? now : 1;
        if (!s->open || !turn(s, e->value, cont)) return;
        ui_click(0);
    } else if (e->type == IN_TOUCH_DOWN || e->type == IN_TOUCH_MOVE || e->type == IN_TOUCH_UP) {
        if (finger(s, e)) return;
    } else if (e->type == IN_KEY_DOWN && e->value == KEY_UI_PREV) {
        if (!s->open || s->prev_down) return;
        s->prev_down = 1, s->erased = 0, s->gap = 0;
        s->erase_at = now + ms_us(ERASE_HOLD_MS);
        return;
    } else if (e->type == IN_KEY_LET && e->value == KEY_UI_PREV) {
        s->prev_down = s->erased = 0; /* a hold's release (IN_KEY_LET, not a key up): the erasing ends, nothing moves */
        return;
    } else if (e->type == IN_KEY_DOWN && e->value == KEY_UI_RETURN) {
        if (!s->hold_at) s->hold_at = now ? now : 1, s->held = 0; /* the hold's clock (strip_step) */
        return;
    } else if (e->type == IN_KEY_UP) {
        int erased = s->erased;
        if (e->value == KEY_UI_RETURN && s->hold_at) hold_end(s); /* let go before the page closed: a press */
        if (e->value == KEY_UI_PREV) s->prev_down = s->erased = 0;
        if (e->value == KEY_UI_PLAY) {
            if (submit(s)) return;
        } else if (e->value == KEY_UI_RETURN) {
            if (!s->open) {
                ui_pop_still(); /* shut already: Return leaves, nothing changed */
                return;
            }
            shut(s);
        } else if (!s->open) {
            if (e->value != KEY_UI_CENTRE) return;
            s->open = 1; /* Centre opens it again */
        } else if (e->value == KEY_UI_CENTRE) {
            if (centre(s)) return;
        } else if (e->value == KEY_UI_NEXT || (e->value == KEY_UI_PREV && !erased))
            move(s, e->value == KEY_UI_NEXT ? 1 : -1);
        else
            return;
    } else
        return;
    dirty(s);
}

/* The clock's work: Return held's card and the page's close, Previous held's erases as they fall due,
 * the loupe's hold and growth, the finger's nudge, the pop's coming and going, a password's peek
 * ending and the cursor's blink, each marked when it changes and woken for when it is due (the card's
 * ring and the loupe's growth a frame at a time). */
static void strip_step(void *st) {
    strip_st *s = st;
    if (s->o.body) s->o.body->step(s->open);
    uint64_t now = ui_time(), next = 0;
#define DUE(t) (next = !next || (t) < next ? (t) : next)
    if (s->hold_at) { /* Return held: the card from HOLD_SHOW_MS, its ring a frame at a time, and the page closed at HOLD_MS */
        uint64_t t = now - s->hold_at;
        if (t >= ms_us(HOLD_MS)) {
            hold_closed = now ? now : 1;
            ui_pop_still(); /* the state is gone */
            return;
        }
        if (t >= ms_us(HOLD_SHOW_MS)) {
            if (!s->held)
                s->held = 1, ui_status_hidden = 1, ui_mark_all(); /* the scrim over all of it */
            else
                ui_mark(ring_rect());
            s->ring = (float)(t - ms_us(HOLD_SHOW_MS)) / (float)ms_us(HOLD_MS - HOLD_SHOW_MS);
            ui_again();
        } else
            DUE(s->hold_at + ms_us(HOLD_SHOW_MS));
    }
    if (s->prev_down && s->open) {
        while (now >= s->erase_at) {
            erase(s);
            s->erased = 1;
            s->gap = s->gap ? s->gap * 85 / 100 : ERASE_GAP_MS;
            if (s->gap < ERASE_MIN_MS) s->gap = ERASE_MIN_MS;
            s->erase_at += ms_us(s->gap);
            dirty(s);
        }
        DUE(s->erase_at);
    }
    if (s->grab && !s->loupe) { /* a finger held still in the text: the loupe */
        if (now >= s->grab_at + ms_us(LOUPE_HOLD_MS))
            loupe_show(s), marks(s);
        else
            DUE(s->grab_at + ms_us(LOUPE_HOLD_MS));
    }
    if (s->loupe) { /* growing in, a frame at a time */
        float g = ui_reduce_motion ? 1 : clampf((float)(now - s->loupe_at) / (float)ms_us(LOUPE_GROW_MS), 0, 1);
        if (g != s->grown) s->grown = g, ui_mark(s->lbox);
        if (g < 1) ui_again();
    }
    if (s->grab && s->nudge) { /* the finger held at an edge that cuts the text: a character on toward it */
        if (now >= s->nudge_at) {
            if (!cut(s, s->nudge))
                s->nudge = 0, aim(s); /* that end is in view: the cursor follows the finger again */
            else
                reach(s, next_at(s, s->cur, s->nudge)), s->typed_at = 0, s->nudge_at += ms_us(NUDGE_MS);
            dirty(s);
        }
        if (s->nudge) DUE(s->nudge_at);
    }
    if (s->pop) {
        if (now >= s->pop_due) {
            s->pop = s->pop == 2 ? 1 : 0;
            if (s->pop) s->pop_due = now + ms_us(POP_MS);
            marks(s);
        }
        if (s->pop) DUE(s->pop_due);
    }
    if (s->typed_at) {
        if (now - s->typed_at >= ms_us(PEEK_MS))
            s->typed_at = 0, lay(s), ui_mark(text_rect(s));
        else
            DUE(s->typed_at + ms_us(PEEK_MS));
    }
    if (s->open && !ui_reduce_motion) {
        uint64_t phase = (now - s->blink_at) / ms_us(BLINK_MS);
        int lit = phase % 2 == 0;
        if (lit != s->lit) s->lit = lit, ui_mark(text_rect(s));
        DUE(s->blink_at + (phase + 1) * ms_us(BLINK_MS));
    } else if (!s->lit)
        s->lit = 1, ui_mark(text_rect(s));
#undef DUE
    if (next) ui_wake_ms((unsigned)((next - now + 999) / 1000));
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
    if (kind == STRIP_SAVE) {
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
static void strip_paint(const strip_st *s) {
    uint32_t accent = RGB_ACCENT, white = tok(TOK_ON_ACCENT), primary = tok(TOK_PRIMARY);
    fill_round((rectf_t){ STRIP_X, STRIP_Y, STRIP_RX - STRIP_X, STRIP_H }, STRIP_R, 0, tok(TOK_RAISED), 1, 0);
    int lit = in_run(s) ? s->stop - 1 : -1, pop = popping(s), run = run_len(s);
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
    text_mid(set_names[s->set], FACE_MEDIUM, TYPE(16), (STRIP_X + CHIP_R) / 2.0f, STRIP_Y + STRIP_H / 2.0f, CHIP_R - STRIP_X, 1,
             chip ? white : primary, 256);
    int ret = on_ret(s);
    fill_disc(RET_L + STRIP_H / 2.0f, STRIP_Y + STRIP_H / 2.0f, STRIP_H / 2.0f, ret ? white : accent, 1);
    ret_mark(s->o.ret, RET_L + (STRIP_H - MARK_PX) / 2.0f, STRIP_Y + (STRIP_H - MARK_PX) / 2.0f, ret ? accent : white);
    if (pop) pop_draw(s, accent);
}

/* The text in its room, faded at an edge that cuts it and clipped to it, and the cursor after the
 * characters before it while the strip is open and the blink lit; or a selection: the accent at
 * SEL_ALPHA behind it, the cursor's height, and at either end in the room a handle, a 2 px accent line
 * with a DOT dot over the start and under the end, and no cursor. */
static void field_paint(const strip_st *s, rect_t r) {
    rect_t room = { s->x0 - 2, s->y - 16, s->x1 - s->x0 + 4, 32 }, on;
    int a, b, selected = sel(s, &a, &b), top = s->y - 13;
    if (rect_meet(r, room, &on)) {
        clip_set(on);
        if (selected) { /* the highlight, under the text and inside its room */
            float h0 = s->edge[chars_before(s, a)], h1 = s->edge[chars_before(s, b)];
            h0 = h0 < s->x0 ? s->x0 : h0, h1 = h1 > s->x1 ? s->x1 : h1;
            if (h0 < h1) fill_round((rectf_t){ h0, (float)top, h1 - h0, (float)s->ch }, 0, 0, RGB_ACCENT, SEL_ALPHA, 0);
        }
        fade_set(s->x0, s->x1, s->cut_l ? EDGE : 0, s->cut_r ? EDGE : 0);
        if (s->n) {
            run_t t;
            run_make(&t, s->face, s->px, s->shown, -1);
            run_draw(&t, s->edge[0], s->y - s->px / 2.0f, on_field(s) ? 0xffffff : tok(TOK_PRIMARY), 256);
        }
        fade_clear();
        if (!selected && s->open && (s->lit || ui_reduce_motion)) {
            int k = chars_before(s, s->cur);
            float cx = k ? s->edge[k] + 1 : s->edge[0];
            fill_round((rectf_t){ cx, (float)top, 2, (float)s->ch }, 0, 0, tok(TOK_PRIMARY), 1, 0);
        }
        clip_set(r);
    }
    for (int end = 0; selected && end < 2; ++end) { /* a handle at either end in view, over the text */
        float hx = s->edge[chars_before(s, end ? b : a)];
        if (hx < s->x0 - 1 || hx > s->x1 + 1) continue;
        fill_round((rectf_t){ hx - 1, (float)top, 2, (float)s->ch }, 0, 0, RGB_ACCENT, 1, 0);
        fill_disc(hx, end ? top + s->ch - 2 + DOT / 2.0f : top - DOT + 2 + DOT / 2.0f, DOT / 2.0f, RGB_ACCENT, 1);
    }
}

/* The loupe (the payload's ss_loupe_paint): a LOUPE_LINE outline round a lens in the raised grey, the
 * box's own ground, grown about its foot; in it the text drawn again by the same renderer at 1.6
 * times, the cursor's boundary at its middle, kept LOUPE_PAD in from its sides and inside the
 * field's ends as zoomed, faded where the field cuts the text, under a steady 3 px cursor; a
 * selection's highlight under the text too, and the cursor in the accent, its moving end's handle. */
static void loupe_draw(const strip_st *s, rect_t r) {
    float lw = LOUPE_W * (1 + s->grown) / 2, lh = LOUPE_H * (1 + s->grown) / 2, cx = s->lbox.x + LOUPE_W / 2.0f;
    rectf_t box = { cx - lw / 2, s->lbox.y + LOUPE_H - lh, lw, lh };
    fill_round(box, LOUPE_R, 0, LOUPE_LINE, 1, 0);
    fill_round((rectf_t){ box.x + 1, box.y + 1, lw - 2, lh - 2 }, LOUPE_R - 1, 0, tok(TOK_RAISED), 1, 0);
    int k = chars_before(s, s->cur), zpx = ZOOM(s->px);
    float at = s->edge[k], lx = cx - s->zedge[k], mid = s->lbox.y + LOUPE_H / 2.0f, zh = ZOOM((float)s->ch),
          f0 = cx - ZOOM(at - s->x0), f1 = cx + ZOOM(s->x1 - at), c0 = box.x + LOUPE_PAD, c1 = box.x + lw - LOUPE_PAD;
    int fl = s->cut_l && f0 >= c0, fr = s->cut_r && f1 <= c1;
    if (f0 > c0) c0 = f0;
    if (f1 < c1) c1 = f1;
    rect_t room = { (int)c0, (int)(box.y + 1), (int)(c1 - c0), (int)(lh - 2) }, on;
    int a, b, selected = sel(s, &a, &b);
    if (s->n && c0 < c1 && rect_meet(r, room, &on)) {
        clip_set(on);
        if (selected) { /* the selection's highlight, as the text's, at 1.6 times */
            float h0 = lx + s->zedge[chars_before(s, a)], h1 = lx + s->zedge[chars_before(s, b)];
            h0 = h0 < c0 ? c0 : h0, h1 = h1 > c1 ? c1 : h1;
            if (h0 < h1) fill_round((rectf_t){ h0, mid - zh / 2, h1 - h0, zh }, 0, 0, RGB_ACCENT, SEL_ALPHA, 0);
        }
        fade_set((int)c0, (int)c1, fl ? ZOOM(EDGE) : 0, fr ? ZOOM(EDGE) : 0);
        run_t t;
        run_make(&t, s->face, zpx, s->shown, -1);
        run_draw(&t, lx, mid - zpx / 2.0f, tok(TOK_PRIMARY), 256);
        fade_clear();
        clip_set(r);
    }
    /* the cursor, or the moving end's handle line in the accent */
    fill_round((rectf_t){ cx - 1, mid - zh / 2, 3, zh }, 0, 0, selected ? RGB_ACCENT : tok(TOK_PRIMARY), 1, 0);
}

/* Phosphor's arrow-u-up-left, bold, on its 256-unit grid drawn 20 px from x, y: the head, the shaft and
 * the U turned back under it, round caps as the glyph's. */
static void back_mark(float x, float y, uint32_t rgb) {
    const float k = 20 / 256.0f, w = 24 * k, pi = 3.14159265f;
#define LINE(a, b, c, d) stroke_line(x + (a) * k, y + (b) * k, x + (c) * k, y + (d) * k, w, rgb, 1)
    LINE(88, 136, 40, 88);
    LINE(40, 88, 88, 40);
    LINE(40, 88, 168, 88);
    LINE(168, 200, 80, 200);
    for (int i = 0; i < 16; ++i) { /* the U: centre 168, 144, radius 56, from the top round the right to the bottom */
        float a0 = -pi / 2 + pi * i / 16, a1 = -pi / 2 + pi * (i + 1) / 16;
        LINE(168 + 56 * cosf(a0), 144 + 56 * sinf(a0), 168 + 56 * cosf(a1), 144 + 56 * sinf(a1));
    }
#undef LINE
}

/* Return held's card (the payload's search_strip_overlay) over the dimmed screen. */
static void hold_draw(const strip_st *s, rect_t r) {
    const float pi = 3.14159265f;
    shade_all(r, 255 - HOLD_SCRIM);
    float cw = (float)s->card_w, y0 = HOLD_MID - HOLD_CARD_H / 2.0f, cx = SCREEN_W / 2.0f, cy = RING_CY;
    fill_round((rectf_t){ (SCREEN_W - cw) / 2, y0, cw, HOLD_CARD_H }, 22, 0, RGB_RAISED, 1, 0);
    fill_disc(cx, cy, HOLD_RING + 2, RGB_OFF, 1); /* the track */
    fill_disc(cx, cy, HOLD_RING - 2, RGB_RAISED, 1);
    int n = (int)(s->ring * 64) + 1; /* the accent's arc, clockwise from the top, a 4 px stroke in short steps */
    for (int i = 0; s->ring > 0 && i < n; ++i) {
        float a0 = -pi / 2 + 2 * pi * s->ring * i / n, a1 = -pi / 2 + 2 * pi * s->ring * (i + 1) / n;
        stroke_line(cx + HOLD_RING * cosf(a0), cy + HOLD_RING * sinf(a0), cx + HOLD_RING * cosf(a1), cy + HOLD_RING * sinf(a1), 4,
                    RGB_ACCENT, 1);
    }
    back_mark(cx - 10, cy - 10, 0xffffff);
    text_mid(HOLD_LINE, FACE_MEDIUM, TYPE(16), cx, y0 + 92, s->card_w, 1, 0xffffff, 256);
}

/* Search's magnifier: a ring and its handle in rgb, over bg */
static void glass(float cx, float cy, uint32_t rgb, uint32_t bg) {
    fill_disc(cx, cy, GLASS_R + 0.9f, rgb, 1);
    fill_disc(cx, cy, GLASS_R - 0.9f, bg, 1);
    stroke_line(cx + 4.5f, cy + 4.5f, cx + 9, cy + 9, 1.8f, rgb, 1);
}
/* Search's query line: the selection bar while the wheel is on it, white on it; the magnifier in Text Secondary; the
 * hint in Text Tertiary while nothing is typed; the rule under it. The results under it first, so nothing of theirs
 * reaches over the line. */
static void query_paint(const strip_st *s, rect_t r) {
    int lit = on_field(s);
    s->o.body->draw(r, s->open);
    clip_set(r);
    fill((rect_t){ 0, 0, SCREEN_W, BODY_Y }, tok(TOK_CANVAS));
    if (lit) fill_round((rectf_t){ ROW_X, QUERY_Y - 16, ROW_W, 32 }, ROW_R, 0, RGB_ACCENT, 1, 0);
    glass(GLASS_X, QUERY_Y - 2, lit ? 0xffffff : tok(TOK_SECONDARY), lit ? RGB_ACCENT : tok(TOK_CANVAS));
    if (!s->text[0] && s->o.body->hint)
        text_mid(s->o.body->hint, FACE_REGULAR, TYPE(20), QUERY_X, QUERY_Y, QUERY_R - QUERY_X, 0, lit ? 0xffffff : tok(TOK_TERTIARY), 256);
    fill((rect_t){ 24, RULE_Y, 327, 1 }, tok(TOK_RAISED));
}

static void strip_draw(void *st, rect_t r) {
    const strip_st *s = st;
    fill(r, tok(TOK_CANVAS));
    if (s->form == FORM_QUERY) {
        query_paint(s, r);
    } else if (s->form == FORM_FIELD) {
        if (s->o.label) text_mid(s->o.label, FACE_REGULAR, TYPE(15), FIELD_X, LABEL_Y, FIELD_W, 0, tok(TOK_TERTIARY), 256);
        fill_round((rectf_t){ FIELD_X, FIELD_Y, FIELD_W, FIELD_H }, FIELD_R, 0, tok(TOK_RAISED), 1, 0);
    } else {
        int end = s->o.note ? s->row_y + s->row_h : STRIP_Y - UNDER_GAP;
        for (int y = r.y; s->under && y < r.y + r.h && y < end; ++y) /* the page under, as it was */
            memcpy(canvas + y * SCREEN_W + r.x, s->under + y * SCREEN_W + r.x, (size_t)r.w * sizeof *canvas);
        fill_round((rectf_t){ ROW_X, (float)s->row_y, ROW_W, (float)s->row_h }, ROW_R, 0, RGB_ACCENT, 1, 0);
        fill_round((rectf_t){ ROW_X + ROW_LINE, (float)(s->row_y + ROW_LINE), ROW_W - 2 * ROW_LINE, (float)(s->row_h - 2 * ROW_LINE) },
                   ROW_R - ROW_LINE, 0, tok(TOK_RAISED), 1, 0);
        if (s->form == FORM_CELL)
            text_mid(s->o.label, FACE_REGULAR, TYPE(20), ROW_TEXT, (float)s->y, ROW_W / 2, 0, tok(TOK_SECONDARY), 256);
    }
    field_paint(s, r);
    if (s->o.note)
        text_mid(s->o.note, FACE_REGULAR, TYPE(13), SCREEN_W / 2.0f,
                 s->form == FORM_FIELD ? FIELD_NOTE_Y : (float)(s->row_y + s->row_h + NOTE_DY), SCREEN_W - 2 * ROW_X, 1,
                 tok(TOK_TERTIARY), 256);
    if (s->open) strip_paint(s);
    if (!s->loupe && !s->held) return;
    status_draw(r); /* the loop leaves the status row to this draw while either is up (loupe_show, strip_step) */
    clip_set(r);
    if (s->loupe) loupe_draw(s, r);
    if (s->held) hold_draw(s, r);
}

/* what strip_edit hands the page: the caller's options and the page under as it was */
struct strip_take {
    strip_opts o;
    uint32_t *under;
};
static void *strip_open(void *arg) {
    const struct strip_take *t = arg;
    const strip_opts *o = &t->o;
    strip_st *s = calloc(1, sizeof *s);
    if (!s) return free(t->under), (void *)0;
    s->o = *o;
    s->max = o->max > 0 && o->max < STRIP_MAX ? o->max : STRIP_MAX;
    snprintf(s->text, (size_t)s->max + 1, "%s", o->text ? o->text : "");
    s->cur = (int)strlen(s->text);
    s->open = 1, s->stop = 1, s->lit = 1;
    if (o->numbers) s->set = SET_DIGITS, s->mark = *s->text ? 1 : 0; /* 123, the text selected: the first key replaces it */
    s->form = o->body ? FORM_QUERY : o->row_h <= 0 ? FORM_FIELD : o->label ? FORM_CELL : FORM_ROW;
    memcpy(s->said, s->text, sizeof s->said);
    s->row_y = o->row_y, s->row_h = o->row_h, s->under = t->under;
    if (s->form == FORM_FIELD && !s->o.label && o->secret) s->o.label = "Password";
    s->card_w = (int)(text_width(FACE_MEDIUM, TYPE(16), HOLD_LINE) + 0.5f) + 48;
    lay(s);
    s->blink_at = ui_time();
    ui_mark_all();
    return s;
}
static void strip_close(void *st) {
    strip_st *s = st;
    if (s->o.body && s->o.body->close) s->o.body->close();
    if (s->loupe || s->held) ui_status_hidden = 0;
    free(s->under);
    free(s);
}
/* "sel=0 strip=OPEN stop=N set=S off=O cur=C len=L pop=P lit=B loupe=G nudge=D scroll=X mark=M held=H":
 * numbers alone, the text never (a password's would reach the stats' input log); a script reads the
 * text from what done sent. loupe is its growth in percent, -1 while it is not up; mark the
 * selection's other end in characters, -1 with none; held the hold card's ring filled in percent, -1
 * while it is not up. */
static int strip_trace(void *st, char *out, size_t room) {
    const strip_st *s = st;
    int a, b, n;
    n = snprintf(out, room,
                    "sel=0 strip=%d stop=%d set=%d off=%d cur=%d len=%d pop=%d lit=%d loupe=%d nudge=%d scroll=%d mark=%d held=%d peek=%d",
                    s->open, s->stop, s->set, s->off, chars_before(s, s->cur), (int)strlen(s->text), popping(s), s->lit,
                    s->loupe ? (int)(s->grown * 100 + 0.5f) : -1, s->nudge, (int)(s->scroll + 0.5f),
                    sel(s, &a, &b) ? chars_before(s, s->mark - 1) : -1, s->held ? (int)(s->ring * 100 + 0.5f) : -1, s->typed_at != 0);
    if (s->o.body && n > 0 && (size_t)n + 1 < room) out[n++] = ' ', n += s->o.body->trace(out + n, room - (size_t)n);
    return n;
}
static const ui_page strip_page = { .name = "strip",
                                    .open = strip_open,
                                    .event = strip_event,
                                    .step = strip_step,
                                    .draw = strip_draw,
                                    .close = strip_close,
                                    .trace = strip_trace };
/* the same page for Search's form, by its own name in a route and a trace */
static const ui_page search_page = { .name = "search",
                                     .open = strip_open,
                                     .event = strip_event,
                                     .step = strip_step,
                                     .draw = strip_draw,
                                     .close = strip_close,
                                     .trace = strip_trace };
static int on_strip_page(void) {
    const char *top = ui_top_name();
    return top && (!strcmp(top, "strip") || !strcmp(top, "search"));
}
int strip_typing(void) { return on_strip_page() && ((strip_st *)ui_top())->open; }

/* Return held on any page (main.c, before Control Center): 1 when the hold is the strip's. On the strip
 * its own clock closes the page (strip_step); a hold whose press it never saw closes it at once. Just
 * after that clock closed it, the same hold's IN_KEY_HOLD (input.c's clock, from the same press) opens
 * nothing on the page under it. */
int strip_hold(void) {
    uint64_t closed = hold_closed;
    int on = on_strip_page();
    hold_closed = 0;
    if (!on) return closed && ui_time() - closed < ms_us(HOLD_LATE_MS);
    if (!((strip_st *)ui_top())->hold_at) ui_pop_still();
    return 1;
}

void strip_edit(const strip_opts *o) {
    /* the page under as it is now, for a row's or a cell's form to show above the box (the strip's
     * close frees it) */
    struct strip_take t = { *o, o->row_h > 0 && !o->body ? ui_snapshot_screen() : 0 };
    if (o->body)
        ui_push(&search_page, &t); /* Search is a page of its own, sliding in as a list's */
    else
        ui_push_still(&strip_page, &t);
}
