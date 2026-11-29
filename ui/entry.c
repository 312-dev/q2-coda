/* Text entry: one page for every text typed on the Q2 (docs/ui-rewrite.md#text-entry, docs/oled-design.md#text-entry),
 * q2ui's own of today's payload's (patch/search_strip.c) for a name's or a box's page, and for Search. The text is
 * typed where it lives, on the page it is for, and a keyboard sits low in the glass under it. This file is the text:
 * where it shows, its cursor, a password's dots, a pending character's line, the selection and the loupe, the keys
 * every keyboard shares, and
 * Search's form. The keyboard is one of several kinds behind one interface (ui/kb.h; kb_current picks it from the
 * Keyboard setting): it has the wheel, Centre and a finger on its own part of the screen, and types through
 * kb_type, kb_submit and the rest. Search's results and tabs are not here (ui/page_search.c): its form
 * (entry_opts.body) types the query and hands them the wheel.
 *
 * What is typed (entry_opts.mode): a text; a name (ENTRY_NAME); a password (ENTRY_PASSWORD: dots, the character just
 * typed shown a second); a number (ENTRY_NUMBER, an EQ band's Frequency or Q: digits and a point alone, the text
 * selected as it opens so the first key replaces it, as the payload's keyboard opens on its 123 page, patch/peq_ui.c
 * numbers); Search's query (ENTRY_SEARCH), each change told to its results.
 *
 * Keys, whatever the keyboard: Centre is the keyboard's (it types, switches or submits); Play/Pause submits from
 * anywhere. Return shuts the keyboard, never a submit: the keyboard goes, the text and its cursor stay, the wheel
 * does nothing, Centre or a tap in the text opens it again, and the next Return leaves with nothing changed
 * (entry_opts.cancel is told). A finger that comes down within SWIPE_EDGE of the left edge, off a keyboard whose
 * keys reach that edge, and drags right shuts it the same way (the payload's search_strip_close); q2ui has no swipe
 * back, so on the shut keyboard that swipe does nothing. Previous and Next move the cursor; Previous held erases the
 * character before it, again and again, sooner each time (ERASE_*). Submitting hands the text to the caller's done,
 * which closes the page (0) or names what is wrong, shown as a toast with the keyboard left open.
 *
 * Return held (the payload's ss_hold_*): from HOLD_SHOW_MS into the hold the screen dims and a card
 * says "Keep holding to go back", its ring filling in the accent, and at HOLD_MS the page closes with
 * nothing changed; let go before, the card goes and the release is Return's press. The hold is the
 * entry's, never Control Center's (entry_hold, from main.c's hold of Return).
 *
 * Touch in the text (the payload's ss_grab): a press puts the cursor at the nearest character boundary; held
 * LOUPE_HOLD_MS or moved TAP, the loupe shows over the cursor, the text at 1.6 times, and the cursor
 * follows the finger; held at an edge that cuts the text, the finger nudges it a character every
 * NUDGE_MS. The release leaves the cursor. A double tap selects a word and a triple tap the text,
 * the accent behind it and a handle at either end; a drag on from the double tap, or on a handle,
 * moves an end. Typing replaces a selection, Previous held deletes it, Previous or Next collapses
 * it. With the keyboard shut, a tap in the text opens it, the cursor there.
 *
 * Where the text shows (the payload's ss_place): given the row it was opened from, a box over that
 * row, the page under as it was above it, the text the row's whole width, or after the caller's label
 * at the right column (a cell); else a field of its own under its label (a password's "Password"). Under a
 * keyboard that takes most of the glass (kb_place.tall: QWERTY, Groups) the row's own place would be under the keys,
 * so the same box sits in the one slot over them, BOX_Y under the status row, its label before the text, and a note
 * is left out when it has no room.
 *
 * Search's form (the payload's SS_FORM_QUERY, the page named "search"): the text on a query line at
 * the top after a magnifier, the hint before anything is typed, a rule under it, and the results
 * under that, to the keyboard's top while it is open and to the screen's foot while it is shut. Under a tall
 * keyboard, while it shows, the query line takes the status row's place (QUERY_UP higher, the row hidden) so the
 * results keep what is left over the keys. Each
 * change of the text is told to the results (changed). A submit and Play/Pause hand the wheel
 * to them, the keyboard shutting; Return shuts the keyboard and puts the wheel on the query line, where
 * the line takes the selection bar, a turn down goes on to the results, Centre or a tap in the text
 * opens the keyboard again and Return leaves. While the results have the wheel every input but Return
 * is theirs; they give it back to the query line (a turn up past their top) or to the keyboard
 * (Previous). A finger on the results hands them the wheel. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kb.h"
#include "q2ui.h"

#define TAP 8 /* a touch that moves less than this is a tap */
/* A row's or a cell's box: the row's own place, x 16 to 359, an accent line 2 px in round the raised
 * grey with 8 px corners; the label from x 24 in Text Secondary, the text from x 24 (a row) or
 * CELL_GAP past the label and not left of CELL_MIN (a cell), to the right column. The page under
 * shows down to UNDER_GAP above the keyboard, or to the box with a note under it. */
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
#define BOX_Y 62   /* the box's one slot over a tall keyboard, BOX_H high */
#define BOX_H 36
#define QUERY_UP 40 /* Search's query line and results this much higher while a tall keyboard shows, the status row hidden */
/* Inside a ring (kb_place.ring), which is drawn round the glass's edge: a text on a line of its own in the middle,
 * from RING_X0 to RING_X1 on RING_Y in the field's face, centred, a 1 px rule under it, its label centred RING_LABEL
 * and its note RING_NOTE; Search's query line RING_UP higher and RING_IN in from either side, its results in
 * RING_BODY, all clear of the ring's characters. */
#define RING_X0 84
#define RING_X1 291
#define RING_Y 156
#define RING_LABEL 126
#define RING_RULE 174
#define RING_NOTE 196
#define RING_UP 10
#define RING_IN 30
#define RING_BODY ((rect_t){ 50, 88, SCREEN_W - 100, 188 })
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
#define PEND_MIN 12 /* a pending character's line is at least this wide, 2 px high, 1 px under the cursor's foot */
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
 * page closing, is the entry's too (entry_hold). */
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
#define GESTURE_MS 250 /* ticks of the wheel closer than this are one turn (kb_turn_cont) */
/* Previous held: the first erase this long into the hold, the next ERASE_GAP_MS after it, and each
 * after that 15% sooner than the one before, down to ERASE_MIN_MS */
#define ERASE_HOLD_MS 450
#define ERASE_GAP_MS 500
#define ERASE_MIN_MS 110

enum { FORM_ROW, FORM_CELL, FORM_FIELD, FORM_QUERY, FORM_RING }; /* where the text shows */

typedef struct entry_st {
    entry_opts o;
    const kb_kind *kb; /* the keyboard, its state, and where it sits for this text */
    void *k;
    kb_place place;
    char text[ENTRY_MAX + 1];
    int cur, max;  /* the cursor's byte in text, always a character's first; the bytes typed at most */
    int open;      /* the keyboard shows and has the wheel; 0: shut */
    uint64_t turn_at;           /* the wheel's last tick */
    int cont;                   /* ... which came within GESTURE_MS of the one before */
    int committed;              /* done took the text: the close is no cancel */
    /* a pending character (kb_pending), the one before the cursor: from when, for how long (0: none), and the share
     * of its time left as last stepped */
    uint64_t pend_at;
    unsigned pend_ms;
    float pend_left;
    int prev_down, erased;      /* Previous held: down, and erasing */
    unsigned gap;               /* ... the last erase's gap, ms */
    uint64_t erase_at;
    uint64_t typed_at;          /* a password's last character typed (its peek); 0: none */
    uint64_t blink_at;          /* the cursor's blink, lit from here */
    int lit;                    /* ... lit as last drawn */
    int on_body;                /* Search's: its results have the wheel (the keyboard shut) */
    int body_touch;             /* ... a finger on them, theirs until it lifts */
    char said[ENTRY_MAX + 1];   /* ... the text as last told to them */
    /* a finger: 1 on the keyboard (its own to read), 2 in the text (grab), 3 in the text of the shut keyboard (a
     * tap opens it); where it went down */
    int touch, down_x, down_y;
    int from_edge; /* ... it came down within SWIPE_EDGE of the left edge with the keyboard open: maybe the edge swipe */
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
    uint32_t *under;            /* the page under as the entry opened over it (a row's or a cell's form) */
    int form, row_y, row_h;
    /* the text as laid out (lay): what shows, each character boundary's x, the text's room and line;
     * with the loupe up, each boundary's x at 1.6 times from the text's start, and the loupe's box whole */
    char shown[ENTRY_MAX * 3 + 1];
    int n;
    float edge[ENTRY_MAX + 1], zedge[ENTRY_MAX + 1];
    float scroll, label_w;
    int x0, x1, y, face, px, ch, cut_l, cut_r;
    rect_t lbox;
} entry_st;

static uint64_t ms_us(unsigned ms) { return (uint64_t)ms * 1000u; }
/* when Return's hold closed the page, for that hold's IN_KEY_HOLD (entry_hold); 0 none. Never the
 * time | 1, which is a microsecond after an even time: the same frame's time less it would wrap. */
static uint64_t hold_closed;
/* the hold card's ring, its middle 44 px under the card's top, and its box with the line's width */
#define RING_CY (HOLD_MID - HOLD_CARD_H / 2 + 44)
static rect_t ring_rect(void) { return (rect_t){ SCREEN_W / 2 - HOLD_RING - 4, RING_CY - HOLD_RING - 4, 2 * HOLD_RING + 8, 2 * HOLD_RING + 8 }; }

/* A byte inside a character (UTF-8 typed elsewhere, a name the service holds): stepped over whole. A
 * password shows a dot a byte, so it steps a byte at a time. */
static int secret(const entry_st *s) { return s->o.mode == ENTRY_PASSWORD; }
/* Search's query line and results moved up into the status row's place: while a tall keyboard shows */
static int up(const entry_st *s) {
    return s->form != FORM_QUERY || !s->open ? 0 : s->place.ring ? RING_UP : s->place.tall ? QUERY_UP : 0;
}
/* ... and in from either side: inside a ring */
static int in(const entry_st *s) { return s->form == FORM_QUERY && s->open && s->place.ring ? RING_IN : 0; }
/* the keyboard has the status row's place: Search's line moved up into it, or a ring round the glass */
static int full(const entry_st *s) { return s->open && (s->place.ring || up(s)); }
/* the room Search's results have */
static entry_room room_of(const entry_st *s) {
    int y = BODY_Y - up(s);
    if (!s->open) return (entry_room){ 0, { 0, BODY_Y, SCREEN_W, SCREEN_H - BODY_Y } };
    if (s->place.ring) return (entry_room){ 1, RING_BODY };
    return (entry_room){ 1, { 0, y, SCREEN_W, s->place.top - y } };
}
/* a finger down at x, y is the keyboard's */
static int on_keys(const entry_st *s, int x, int y) {
    return s->open && (s->kb->hit ? s->kb->hit(s->k, x, y) : y >= s->place.top);
}
/* The status row is the loop's to draw unless the loupe or the hold's card reaches over it or Search's line has its
 * place: set whenever one of those changes, the screen marked when it does. */
static void status_sync(entry_st *s) {
    int hidden = s->loupe || s->held || full(s);
    if (hidden != ui_status_hidden) ui_status_hidden = hidden, ui_mark_all();
}
static int mid(const entry_st *s, int at) { return !secret(s) && (s->text[at] & 0xc0) == 0x80; }
static int next_at(const entry_st *s, int at, int dir) {
    if (dir < 0 && at > 0) do
            --at;
        while (at > 0 && mid(s, at));
    if (dir > 0 && s->text[at]) do
            ++at;
        while (mid(s, at));
    return at;
}
static int chars_before(const entry_st *s, int at) {
    int k = 0;
    for (int i = 0; i < at && s->text[i]; ++i) k += !mid(s, i);
    return k;
}
static int byte_of(const entry_st *s, int k) {
    int at = 0;
    for (; k > 0 && s->text[at]; --k) at = next_at(s, at, 1);
    return at;
}

/* The text laid out where it shows: what shows (a password's dots, the character just typed for
 * PEEK_MS), its room and line by form, each boundary's x, and the scroll keeping the cursor KEEP px in.
 * Run after every change, so the draw lays nothing out. */
static void lay(entry_st *s) {
    uint64_t now = ui_time();
    int peek = secret(s) && s->typed_at && now - s->typed_at < ms_us(PEEK_MS) && s->cur > 0;
    int at[ENTRY_MAX + 1], len = 0, k = 0;
    for (int i = 0; s->text[i]; i = next_at(s, i, 1), ++k) {
        int next = next_at(s, i, 1);
        at[k] = len;
        if (secret(s) && !(peek && i == s->cur - 1))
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
        s->x0 = QUERY_X + in(s), s->x1 = QUERY_R - 2 * in(s), s->y = QUERY_Y - up(s);
        s->face = FACE_REGULAR, s->px = TYPE(20), s->ch = 25;
    } else if (s->form == FORM_RING) {
        s->x0 = RING_X0, s->x1 = RING_X1, s->y = RING_Y;
        s->face = FACE_MEDIUM, s->px = TYPE(22), s->ch = 26;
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
        left = s->form == FORM_CELL ? s->x1 - full : s->form == FORM_RING ? s->x0 + (room - full) / 2 : s->x0;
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
 * selection's handles, whose dots reach past a row's box) and the keyboard with whatever it raises over itself. */
static rect_t text_rect(const entry_st *s) {
    if (s->form == FORM_QUERY) return (rect_t){ 0, QUERY_Y - up(s) - 16 - DOT, SCREEN_W, 32 + 2 * DOT };
    if (s->form == FORM_FIELD) return (rect_t){ 0, LABEL_Y - 16, SCREEN_W, FIELD_NOTE_Y + 12 - (LABEL_Y - 16) };
    if (s->form == FORM_RING) return (rect_t){ RING_X0 - 24, RING_LABEL - 12, RING_X1 - RING_X0 + 48, RING_NOTE + 12 - (RING_LABEL - 12) };
    return (rect_t){ 0, s->row_y - DOT, SCREEN_W, s->row_h + NOTE_DY + 12 + DOT };
}
/* Search's results follow the text: told when it is not what they were last told, but not while its last character
 * is pending (a Groups key going round its letters would ask the library for each): when that settles. */
static void tell(entry_st *s) {
    if (!s->o.body || s->pend_ms || !strcmp(s->text, s->said)) return;
    memcpy(s->said, s->text, sizeof s->said);
    s->o.body->changed(s->text);
}
static void marks(entry_st *s) {
    if (s->loupe) ui_mark(s->lbox); /* where the loupe was */
    tell(s);
    status_sync(s);
    lay(s);
    if (s->loupe) ui_mark(s->lbox);
    ui_mark(text_rect(s));
    ui_mark(s->kb->rect(s->k));
}
/* ... after a key or a finger: the cursor lit, its blink starting over, as a text field's stays lit while it moves */
static void dirty(entry_st *s) {
    s->blink_at = ui_time();
    marks(s);
}

/* The selection's bytes, a to b; 0 while there is only the cursor. */
static int sel(const entry_st *s, int *a, int *b) {
    int m = s->mark - 1;
    if (!s->mark || m == s->cur) return 0;
    *a = m < s->cur ? m : s->cur, *b = m < s->cur ? s->cur : m;
    return 1;
}
/* The selection taken out, the cursor where it began. A space it leaves doubled stays: a keyboard
 * types a space anywhere, as a box does. */
static void cut_sel(entry_st *s) {
    int a, b;
    if (!sel(s, &a, &b)) return;
    memmove(s->text + a, s->text + b, strlen(s->text + b) + 1);
    s->cur = a, s->mark = 0;
    s->typed_at = 0;
}
/* The word around byte at (spaces end it; the one a boundary ends, else the one it starts), or the
 * run of spaces it is in: a double tap's. A password's words don't show, so its word is all of it. */
static void word(entry_st *s, int at) {
    int a = at, b = at, sp;
    if (secret(s)) {
        s->word_a = 0, s->word_b = (int)strlen(s->text);
        return;
    }
    if ((!s->text[a] || s->text[a] == ' ') && a > 0 && s->text[a - 1] != ' ') --a; /* the word it ends */
    sp = s->text[a] == ' ';
    while (a > 0 && (s->text[a - 1] == ' ') == sp) --a;
    while (s->text[b] && (s->text[b] == ' ') == sp) ++b;
    s->word_a = a, s->word_b = b;
}

/* c typed at the cursor, in place of a selection; nothing past the most bytes. What a keyboard
 * types is ASCII, a byte each. A space goes in anywhere, as a box's does: a password may hold
 * them. */
static void type(entry_st *s, char c) {
    cut_sel(s);
    s->mark = 0;
    int n = (int)strlen(s->text);
    if (n >= s->max) return;
    memmove(s->text + s->cur + 1, s->text + s->cur, (size_t)(n - s->cur + 1));
    s->text[s->cur++] = c;
    s->typed_at = secret(s) ? (ui_time() ? ui_time() : 1) : 0; /* 0 is none: a stamp never ahead of now */
}
/* The character before the cursor taken off (Previous held), or the selection; nothing at the text's
 * start. */
static void erase(entry_st *s) {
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
static void move(entry_st *s, int dir) {
    int a, b;
    if (sel(s, &a, &b))
        s->cur = dir < 0 ? a : b;
    else
        s->cur = next_at(s, s->cur, dir);
    s->mark = 0;
    s->typed_at = 0; /* a password's peek is the character just typed alone */
}

/* Submitted, by the keyboard's return key or Play/Pause: the text to done, and the page closed when it
 * takes it (1: the state is gone), else its words as a toast and the keyboard as it was. */
static void shut(entry_st *s);
static int submit(entry_st *s) {
    if (s->pend_ms) s->pend_ms = 0, s->pend_left = 0, tell(s); /* a pending character is settled by the submit */
    if (s->o.body) { /* Search's: the keyboard shuts and the results take the wheel, or the query line does */
        shut(s);
        s->on_body = s->o.body->enter(0);
        return 0;
    }
    const char *why = s->o.done ? s->o.done(s->text) : 0;
    if (why) {
        notice_toast(why);
        return 0;
    }
    s->committed = 1;
    ui_pop_still();
    return 1;
}

/* The finger in the text let go, or the keyboard shut: the loupe and the nudge stop, the cursor where it
 * is. The loop's status row is drawn by the loop again (the loupe may reach over it: entry_draw draws
 * it under the loupe meanwhile). */
static void ungrab(entry_st *s) {
    if (s->loupe) ui_mark(s->lbox), ui_status_hidden = s->held || full(s);
    s->grab = s->loupe = s->nudge = 0;
}

/* Return's hold over, its card gone (the status row the loop's again but under a loupe). */
static void hold_end(entry_st *s) {
    s->hold_at = 0;
    if (s->held) s->held = 0, ui_status_hidden = s->loupe || full(s), ui_mark_all();
}

/* the keyboard shut: the text and its cursor stay where they are; Previous's hold, what the keyboard was in the
 * middle of (its shut) and a finger in the text end */
static void shut(entry_st *s) {
    s->open = 0, s->prev_down = s->erased = 0, s->touch = s->from_edge = 0;
    if (s->kb->shut) s->kb->shut(s->k);
    ungrab(s);
    if (s->o.body) status_sync(s), lay(s), ui_mark_all(); /* Search's results run on to the screen's foot */
}
/* Search's query line has the wheel: the keyboard shut and the results not holding it */
static int on_field(const entry_st *s) { return s->o.body && !s->open && !s->on_body; }

/* The cursor at the boundary nearest x, in characters, as laid out. */
static int nearest(const entry_st *s, int x) {
    int best = 0;
    for (int k = 1; k <= s->n; ++k)
        if ((s->edge[k] - (float)x) * (s->edge[k] - (float)x) < (s->edge[best] - (float)x) * (s->edge[best] - (float)x)) best = k;
    return best;
}
static int in_text(const entry_st *s, int x, int y) {
    return x >= s->x0 - GRAB_DX && x <= s->x1 + GRAB_DX && y >= s->y - GRAB_DY && y <= s->y + GRAB_DY;
}

/* Whether the text is cut at its left (dir -1) or right (1), as laid out. */
static int cut(const entry_st *s, int dir) { return dir < 0 ? s->cut_l : s->cut_r; }

/* The loupe up, at half its size (whole under Reduce Motion), the loop's status row left to
 * entry_draw so the loupe can reach over it. */
static void loupe_show(entry_st *s) {
    s->loupe = 1, s->loupe_at = ui_time();
    s->grown = ui_reduce_motion ? 1 : 0;
    ui_status_hidden = 1;
    ui_mark(status_rect());
}

/* The finger at byte at: the cursor there; a selection's moving end there (a handle's, kept off the
 * other end), or, on from a double tap, the word and on to there. */
static void reach(entry_st *s, int at) {
    if (s->drag == DRAG_WORD) {
        int out = at < s->word_a || at > s->word_b;
        s->mark = (at < s->word_a ? s->word_b : s->word_a) + 1;
        s->cur = out ? at : s->word_b;
    } else if (s->drag != DRAG_HANDLE || at != s->mark - 1)
        s->cur = at;
}

/* What the finger holds (reach) where it is: at the boundary nearest it, or, with the loupe up and the
 * finger held KEEP from an edge that cuts the text, there and then a character on toward the edge, at
 * once and every NUDGE_MS after (entry_step). */
static void aim(entry_st *s) {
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

/* A finger in the text: its press puts the cursor at the boundary nearest it; held (entry_step) or
 * moved, the loupe shows and the cursor follows it; the release leaves the cursor where it is. A
 * second press soon after a tap and near it selects the word there, a third the text, a fourth puts
 * the cursor back; a press on a selection's handle takes that end. */
static void grab_down(entry_st *s, int x) {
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
static void grab_up(entry_st *s) {
    if (s->loupe || s->drag == DRAG_HANDLE)
        s->taps = 0;
    else
        s->tap_at = ui_time(), s->tap_x = s->down_x;
    ungrab(s);
}
static void grab_move(entry_st *s, int x, int tap) {
    s->grab_x = x;
    if (!s->loupe && !tap) loupe_show(s), lay(s);
    aim(s);
}

/* A finger: on the keyboard (from its top down) it is the keyboard's to read, down, moves and lift; in the text
 * it is grab_down's, and a tap in the shut keyboard's text opens it with the cursor there. From the left edge its
 * swipe right shuts the open keyboard once claimed, whatever it was doing till then: wherever it lands over a
 * keyboard that keeps clear of that edge (kb_kind.edge_swipe), else only above the keyboard, whose keys there are
 * keys. 1: the page closed. */
static int finger(entry_st *s, const input_t *e) {
    if (e->type == IN_TOUCH_DOWN) {
        s->touch = on_keys(s, e->x, e->y) ? 1 : !in_text(s, e->x, e->y) ? 0 : s->open ? 2 : 3;
        s->down_x = e->x, s->down_y = e->y;
        s->from_edge = s->open && e->x < SWIPE_EDGE && (s->kb->edge_swipe || s->touch != 1);
        if (s->touch == 2) grab_down(s, e->x);
        /* a keyboard that acts as the finger lands may have committed: the page is gone then */
        if (s->touch == 1 && s->kb->event(s->k, s, e) == KB_CLOSED) return 1;
        return 0;
    }
    int dx = e->x - s->down_x, dy = e->y - s->down_y, tap = abs(dx) < TAP && abs(dy) < TAP;
    if (e->type == IN_TOUCH_UP && e->value) { /* Control Center's pull took the touch (ui.c pulled): over, no tap */
        ungrab(s);
        if (s->touch == 1) s->kb->event(s->k, s, e);
        s->touch = s->from_edge = 0;
        return 0;
    }
    if (s->from_edge && !tap) { /* the edge swipe's claim shuts the keyboard, the page kept; a drag first another way is the page's */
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
    if (s->touch == 3) { /* the shut keyboard's text: a drag from it is no tap */
        if (!tap)
            s->touch = 0;
        else if (e->type == IN_TOUCH_UP) {
            s->touch = 0, s->open = 1, s->on_body = 0;
            if (s->o.body) ui_mark_all(); /* Search's results end above the keyboard again */
            grab_down(s, s->down_x);
            grab_up(s);
        }
        return 0;
    }
    if (e->type == IN_TOUCH_UP) s->touch = 0;
    return s->kb->event(s->k, s, e) == KB_CLOSED;
}

/* Search's: a finger on the results, the results' inputs while they have the wheel, and a turn down off the query
 * line; 1 when the input was theirs. Return stays the page's: its press leaves, its hold is the entry's card. */
static int body_event(entry_st *s, const input_t *e) {
    const entry_body *b = s->o.body;
    int touch = e->type == IN_TOUCH_DOWN || e->type == IN_TOUCH_MOVE || e->type == IN_TOUCH_UP;
    entry_room room = room_of(s);
    int in_room = e->x >= room.box.x && e->x < room.box.x + room.box.w && e->y >= room.box.y &&
                  e->y < room.box.y + room.box.h - (s->open && !s->place.ring ? UNDER_GAP : 0);
    if (e->type == IN_TOUCH_DOWN && in_room && !on_keys(s, e->x, e->y) && b->enter(2)) {
        if (s->open) shut(s);
        s->on_body = 1, s->body_touch = 1;
        status_sync(s), lay(s);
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
    if (to != ENTRY_KEEP && s->on_body) {
        s->on_body = 0, s->open = to == ENTRY_TO_KEYS;
        s->blink_at = ui_time();
        status_sync(s), lay(s);
        ui_mark_all();
    }
    return 1;
}

static void entry_event(void *st, const input_t *e) {
    entry_st *s = st;
    uint64_t now = ui_time();
    if (s->o.body && body_event(s, e)) return;
    if (e->type == IN_TICK) {
        s->cont = s->turn_at && now - s->turn_at < ms_us(GESTURE_MS);
        s->turn_at = now ? now : 1;
        if (!s->open || s->kb->event(s->k, s, e) != KB_TOOK) return; /* the wheel is the keyboard's */
    } else if (e->type == IN_RING || (e->type == IN_KEY_HOLD && e->value == KEY_UI_CENTRE)) { /* the keyboard's too */
        if (!s->open) return;
        int did = s->kb->event(s->k, s, e);
        if (did != KB_TOOK) return;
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
        if (!s->hold_at) s->hold_at = now ? now : 1, s->held = 0; /* the hold's clock (entry_step) */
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
            s->open = 1; /* Centre opens the keyboard again */
        } else if (e->value == KEY_UI_CENTRE) { /* the keyboard's: a character, its switch, its return key */
            if (s->kb->event(s->k, s, e) == KB_CLOSED) return;
        } else if (e->value == KEY_UI_NEXT || (e->value == KEY_UI_PREV && !erased))
            move(s, e->value == KEY_UI_NEXT ? 1 : -1);
        else
            return;
    } else
        return;
    dirty(s);
}

/* The clock's work: Return held's card and the page's close, Previous held's erases as they fall due,
 * the loupe's hold and growth, the finger's nudge, the keyboard's own clock, a password's peek
 * ending and the cursor's blink, each marked when it changes and woken for when it is due (the card's
 * ring and the loupe's growth a frame at a time). */
static void entry_step(void *st) {
    entry_st *s = st;
    ui_ring_ask(s->open && s->kb->ring); /* the wheel raw, for a keyboard that reads it, while it shows */
    if (s->o.body) {
        entry_room room = room_of(s);
        s->o.body->step(&room);
    }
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
    if (s->pend_ms) { /* a pending character's line, a frame at a time */
        float left = clampf(1 - (float)(now - s->pend_at) / (float)ms_us(s->pend_ms), 0, 1);
        if (left != s->pend_left) s->pend_left = left, ui_mark(text_rect(s));
        if (left > 0) ui_again();
    }
    if (s->kb->step) { /* the keyboard's own clock (a key's pop, a pending letter): when it is next due */
        uint64_t due = s->kb->step(s->k, s, now);
        if (due) DUE(due);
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

/* The text in its room, faded at an edge that cuts it and clipped to it, and the cursor after the
 * characters before it while the keyboard is open and the blink lit; or a selection: the accent at
 * SEL_ALPHA behind it, the cursor's height, and at either end in the room a handle, a 2 px accent line
 * with a DOT dot over the start and under the end, and no cursor. */
static void field_paint(const entry_st *s, rect_t r) {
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
        if (s->pend_ms && s->cur > 0 && s->pend_left > 0) { /* a pending character's line, running out from its right */
            int k = chars_before(s, s->cur);
            float x0 = s->edge[k - 1], x1 = s->edge[k];
            if (x1 - x0 < PEND_MIN) x0 = (x0 + x1 - PEND_MIN) / 2, x1 = x0 + PEND_MIN;
            fill_round((rectf_t){ x0, (float)(top + s->ch + 1), (x1 - x0) * s->pend_left, 2 }, 1, 0, RGB_ACCENT, 1, 0);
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
static void loupe_draw(const entry_st *s, rect_t r) {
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
    int a = 0, b = 0, selected = sel(s, &a, &b);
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
static void hold_draw(const entry_st *s, rect_t r) {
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
static void query_paint(const entry_st *s, rect_t r) {
    int lit = on_field(s);
    int dy = up(s), dx = in(s);
    entry_room room = room_of(s);
    s->o.body->draw(r, &room);
    clip_set(r);
    if (dx) /* inside a ring: the ground over the line alone, the ring's characters round it left be */
        fill((rect_t){ room.box.x, QUERY_Y - dy - 18, room.box.w, BODY_Y - QUERY_Y + 18 }, tok(TOK_CANVAS));
    else
        fill((rect_t){ 0, 0, SCREEN_W, BODY_Y - dy }, tok(TOK_CANVAS));
    if (lit) fill_round((rectf_t){ ROW_X, QUERY_Y - 16, ROW_W, 32 }, ROW_R, 0, RGB_ACCENT, 1, 0);
    glass(GLASS_X + dx, QUERY_Y - dy - 2, lit ? 0xffffff : tok(TOK_SECONDARY), lit ? RGB_ACCENT : tok(TOK_CANVAS));
    if (!s->text[0] && s->o.body->hint)
        text_mid(s->o.body->hint, FACE_REGULAR, TYPE(20), QUERY_X + dx, QUERY_Y - dy, QUERY_R - QUERY_X - 3 * dx, 0, lit ? 0xffffff : tok(TOK_TERTIARY), 256);
    fill((rect_t){ 24 + dx, RULE_Y - dy, 327 - 2 * dx, 1 }, tok(TOK_RAISED));
}

static void entry_draw(void *st, rect_t r) {
    const entry_st *s = st;
    fill(r, tok(TOK_CANVAS));
    if (s->form == FORM_QUERY) {
        query_paint(s, r);
    } else if (s->form == FORM_RING) {
        if (s->o.label) text_mid(s->o.label, FACE_REGULAR, TYPE(15), SCREEN_W / 2.0f, RING_LABEL, RING_X1 - RING_X0, 1, tok(TOK_TERTIARY), 256);
        fill((rect_t){ RING_X0, RING_RULE, RING_X1 - RING_X0, 1 }, tok(TOK_RAISED));
    } else if (s->form == FORM_FIELD) {
        if (s->o.label) text_mid(s->o.label, FACE_REGULAR, TYPE(15), FIELD_X, LABEL_Y, FIELD_W, 0, tok(TOK_TERTIARY), 256);
        fill_round((rectf_t){ FIELD_X, FIELD_Y, FIELD_W, FIELD_H }, FIELD_R, 0, tok(TOK_RAISED), 1, 0);
    } else {
        int end = s->o.note ? s->row_y + s->row_h : s->place.top - UNDER_GAP;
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
                 s->form == FORM_RING ? RING_NOTE : s->form == FORM_FIELD ? FIELD_NOTE_Y : (float)(s->row_y + s->row_h + NOTE_DY),
                 s->form == FORM_RING ? RING_X1 - RING_X0 + 24 : SCREEN_W - 2 * ROW_X, 1, tok(TOK_TERTIARY), 256);
    if (s->open) s->kb->draw(s->k, s);
    if (!s->loupe && !s->held) return;
    /* the loop leaves the status row to this draw while either is up (loupe_show, entry_step); Search's line in its
     * place is the row's stand-in */
    if (!full(s)) status_draw(r);
    clip_set(r);
    if (s->loupe) loupe_draw(s, r);
    if (s->held) hold_draw(s, r);
}

/* ---- what a keyboard asks of the entry (ui/kb.h) ---- */
const entry_opts *kb_opts(const kb_host *h) { return &h->o; }
int kb_shown(const kb_host *h) { return h->open; }
int kb_turn_cont(const kb_host *h) { return h->cont; }
void kb_type(kb_host *h, char c) { type(h, c); }
int kb_submit(kb_host *h) { return submit(h); }
void kb_changed(kb_host *h) { marks(h); }
void kb_erase(kb_host *h) { erase(h); }
void kb_pending(kb_host *h, uint64_t from, unsigned ms) {
    h->pend_at = from, h->pend_ms = ms, h->pend_left = ms ? 1 : 0;
    tell(h); /* settled: Search's results hear of it now, a submit may follow at once */
    ui_mark(text_rect(h));
}
const char *kb_text(const kb_host *h, int *caret) {
    if (caret) *caret = h->cur;
    return h->text;
}
/* the character before the cursor changed to c (a keyboard's own second thought about what it just typed): one it
 * typed, so a byte; nothing with a selection or at the text's start */
void kb_retype(kb_host *h, char c) {
    int a, b;
    if (!h->cur || sel(h, &a, &b) || (h->text[h->cur - 1] & 0x80)) return;
    h->text[h->cur - 1] = c;
    if (secret(h)) h->typed_at = ui_time() ? ui_time() : 1;
}

void entry_search_room(entry_room *room) {
    kb_place p;
    kb_current()->place(ENTRY_SEARCH, &p);
    int y = BODY_Y - (p.ring ? RING_UP : p.tall ? QUERY_UP : 0);
    *room = p.ring ? (entry_room){ 1, RING_BODY } : (entry_room){ 1, { 0, y, SCREEN_W, p.top - y } };
}

/* what entry_open hands the page: the caller's options and the page under as it was */
struct entry_take {
    entry_opts o;
    uint32_t *under;
};
static void *page_open(void *arg) {
    const struct entry_take *t = arg;
    const entry_opts *o = &t->o;
    entry_st *s = calloc(1, sizeof *s);
    if (!s) return free(t->under), (void *)0;
    s->o = *o;
    s->max = o->max > 0 && o->max < ENTRY_MAX ? o->max : ENTRY_MAX;
    snprintf(s->text, (size_t)s->max + 1, "%s", o->text ? o->text : "");
    s->cur = (int)strlen(s->text);
    s->open = 1, s->lit = 1;
    if (o->mode == ENTRY_NUMBER) s->mark = *s->text ? 1 : 0; /* the text selected: the first key replaces it */
    s->form = o->body ? FORM_QUERY : o->row_h <= 0 ? FORM_FIELD : o->label ? FORM_CELL : FORM_ROW;
    memcpy(s->said, s->text, sizeof s->said);
    s->row_y = o->row_y, s->row_h = o->row_h, s->under = t->under;
    if (s->form == FORM_FIELD && !s->o.label && o->mode == ENTRY_PASSWORD) s->o.label = "Password";
    s->card_w = (int)(text_width(FACE_MEDIUM, TYPE(16), HOLD_LINE) + 0.5f) + 48;
    s->kb = kb_current();
    s->kb->place(o->mode, &s->place);
    if (s->place.ring && s->form != FORM_QUERY) { /* a line of its own inside the ring */
        if (s->form == FORM_FIELD && !s->o.label && o->mode == ENTRY_PASSWORD) s->o.label = "Password";
        s->form = FORM_RING;
        free(s->under), s->under = 0;
    } else if (s->place.tall && s->form != FORM_QUERY) { /* the box in its slot over the keys, nothing of the page under */
        s->form = s->o.label ? FORM_CELL : FORM_ROW;
        s->row_y = BOX_Y, s->row_h = BOX_H;
        free(s->under), s->under = 0;
        if (BOX_Y + BOX_H + NOTE_DY + 10 > s->place.top) s->o.note = 0;
    }
    s->k = s->kb->open(s);
    status_sync(s);
    lay(s);
    s->blink_at = ui_time();
    ui_mark_all();
    return s;
}
static void page_close(void *st) {
    entry_st *s = st;
    if (!s->committed && s->o.cancel) s->o.cancel();
    if (s->o.body && s->o.body->close) s->o.body->close();
    if (ui_status_hidden) ui_status_hidden = 0, ui_mark_all();
    if (s->kb->close) s->kb->close(s->k);
    free(s->under);
    free(s);
}
/* "sel=0 strip=OPEN KEYBOARD cur=C len=L lit=B loupe=G nudge=D scroll=X mark=M held=H peek=P kb=KIND", KEYBOARD
 * the keyboard's own numbers (the letter strip's "stop=N set=S off=O pop=P run=R"): numbers alone, the text never (a
 * password's would reach the stats' input log); a script reads the text from what done sent. strip is whether the
 * keyboard shows, whichever kind it is, and kb its kind (KB_KIND_*); loupe is its growth in percent, -1 while it is not up; mark the
 * selection's other end in characters, -1 with none; held the hold card's ring filled in percent, -1
 * while it is not up. */
static int page_trace(void *st, char *out, size_t room) {
    const entry_st *s = st;
    int a, b, n = snprintf(out, room, "sel=0 strip=%d ", s->open);
    if (n > 0 && (size_t)n < room && s->kb->trace) n += s->kb->trace(s->k, s, out + n, room - (size_t)n);
    if (n > 0 && (size_t)n < room)
        n += snprintf(out + n, room - (size_t)n, " cur=%d len=%d lit=%d loupe=%d nudge=%d scroll=%d mark=%d held=%d peek=%d kb=%d",
                      chars_before(s, s->cur), (int)strlen(s->text), s->lit, s->loupe ? (int)(s->grown * 100 + 0.5f) : -1, s->nudge,
                      (int)(s->scroll + 0.5f), sel(s, &a, &b) ? chars_before(s, s->mark - 1) : -1,
                      s->held ? (int)(s->ring * 100 + 0.5f) : -1, s->typed_at != 0, s->kb->id);
    if (s->o.body && n > 0 && (size_t)n + 1 < room) out[n++] = ' ', n += s->o.body->trace(out + n, room - (size_t)n);
    return n;
}
/* The page keeps the name the letter strip's had, "strip", under every keyboard: a route's segment and a script's
 * trace know it by that. */
static const ui_page entry_page = { .name = "strip",
                                    .open = page_open,
                                    .event = entry_event,
                                    .step = entry_step,
                                    .draw = entry_draw,
                                    .close = page_close,
                                    .trace = page_trace };
/* the same page for Search's form, by its own name in a route and a trace */
static const ui_page search_page = { .name = "search",
                                     .open = page_open,
                                     .event = entry_event,
                                     .step = entry_step,
                                     .draw = entry_draw,
                                     .close = page_close,
                                     .trace = page_trace };
static int on_entry_page(void) {
    const char *top = ui_top_name();
    return top && (!strcmp(top, "strip") || !strcmp(top, "search"));
}
int entry_typing(void) { return on_entry_page() && ((entry_st *)ui_top())->open; }
int entry_key_sounds(void) { return entry_typing() && ((entry_st *)ui_top())->kb->sounds; }

/* Return held on any page (main.c, before Control Center): 1 when the hold is the entry's. On its page
 * its own clock closes the page (entry_step); a hold whose press it never saw closes it at once. Just
 * after that clock closed it, the same hold's IN_KEY_HOLD (input.c's clock, from the same press) opens
 * nothing on the page under it. */
int entry_hold(void) {
    uint64_t closed = hold_closed;
    int on = on_entry_page();
    hold_closed = 0;
    if (!on) return closed && ui_time() - closed < ms_us(HOLD_LATE_MS);
    if (!((entry_st *)ui_top())->hold_at) ui_pop_still();
    return 1;
}

void entry_open(const entry_opts *o) {
    /* the page under as it is now, for a row's or a cell's form to show above the box (the page's
     * close frees it) */
    struct entry_take t = { *o, o->row_h > 0 && !o->body ? ui_snapshot_screen() : 0 };
    if (o->body)
        ui_push(&search_page, &t); /* Search is a page of its own, sliding in as a list's */
    else
        ui_push_still(&entry_page, &t);
}
