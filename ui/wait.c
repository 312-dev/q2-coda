/* The loading wait and the empty note, q2ui's own of the payload's, for any page.
 *
 * The wait (docs/oled-design.md#loading; patch/list_marks.c load_draw, load_over): while a page's content is
 * fetched, the busy spinner is laid over the top page, which stays in sight with its selection: a 64 px square of
 * Raised (#1C1C1E) with 12 px corners centred on the whole screen, status row included (x 155 to 219, y 128 to
 * 192), eight 7 px dots in it 15 px out (11 on the diagonals), the lit one a step clockwise every WAIT_FRAME_MS and
 * each before it dimmer; with a caption, its words in Inter 15 px Text Secondary on a Raised plate 28 px tall, 8 px
 * under the square, 14 px of plate either side and 240 px at most. The same in every theme, as the payload's. It
 * shows only once the wait has lasted WAIT_SHOW_MS, so a quick answer never flashes it, but holds input from the
 * start: Centre, Return and a finger go to it and not to the page, so nothing is asked twice, while the wheel and
 * the side keys stay the page's; Return's release, or a finger lifted off the spinner, gives the wait up (its
 * cancel). The loop steps and draws it over the page (ui/ui.c); it marks only its own box, each lit dot's step.
 *
 * The note (docs/oled-design.md#empty-and-offline, the older note; patch/feedback.c feedback_empty): one line of
 * Inter 16 px in Text Secondary centred in the room under a page's rows down to the list's end (y 282), and an
 * optional hint in 15 px Text Tertiary 24 px lower; the form a card app's page with nothing in it takes. */
#include <stdio.h>
#include <string.h>

#include "q2ui.h"

#define WAIT_SHOW_MS 300 /* patch/ui_kit.h LOAD_SHOW_MS */
#define WAIT_FRAME_MS 100 /* patch/list_marks.c SPIN_FRAME_MS */
#define SPIN_BOX 64
#define SPIN_R 12
#define SPIN_X (SCREEN_W / 2 - SPIN_BOX / 2)
#define SPIN_Y (SCREEN_H / 2 - SPIN_BOX / 2)
#define DOT 7
#define DOT_OUT 15
#define DOT_DIAG 11
#define CAP_GAP 8
#define CAP_H 28
#define CAP_PAD 14
#define CAP_MAX 240
#define CAP_Y (SPIN_Y + SPIN_BOX + CAP_GAP)
#define CAP_PX TYPE(15)
#define NOTE_END 282
#define NOTE_H 24
#define NOTE_HINT_DY 24
#define NOTE_PX TYPE(16)
#define NOTE_HINT_PX TYPE(15)
#define NOTE_W (SCREEN_W - 48)

static struct {
    int on, frame; /* frame: the lit dot as last marked, -1 while it does not show */
    uint64_t since;
    char caption[64];
    void (*cancel)(void);
} wt;

static rect_t area(void) {
    if (!*wt.caption) return (rect_t){ SPIN_X, SPIN_Y, SPIN_BOX, SPIN_BOX };
    return (rect_t){ SCREEN_W / 2 - CAP_MAX / 2, SPIN_Y, CAP_MAX, CAP_Y + CAP_H - SPIN_Y };
}

/* A wait begun while one is on is the same work going on (a card app's open, then its first ask): its time and its
 * spinner go on, its caption and cancel are the new ones */
void wait_begin(const char *caption, void (*cancel)(void)) {
    if (wt.on && wt.frame >= 0) ui_mark(area());
    if (!wt.on) wt.frame = -1, wt.since = ui_time(), ui_wake_ms(WAIT_SHOW_MS);
    wt.on = 1, wt.cancel = cancel;
    snprintf(wt.caption, sizeof wt.caption, "%s", caption ? caption : "");
}
void wait_end(void) {
    if (wt.on && wt.frame >= 0) ui_mark(area());
    wt.on = 0, wt.frame = -1, wt.cancel = 0;
}
int wait_on(void) { return wt.on; }

static void give_up(void) {
    void (*cancel)(void) = wt.cancel;
    wait_end();
    if (cancel) cancel();
}
int wait_event(const input_t *e) {
    if (!wt.on) return 0;
    switch (e->type) {
    case IN_KEY_DOWN:
    case IN_KEY_UP:
    case IN_KEY_HOLD:
    case IN_KEY_LET:
        if (e->value != KEY_UI_CENTRE && e->value != KEY_UI_RETURN) return 0;
        if (e->type == IN_KEY_UP && e->value == KEY_UI_RETURN) give_up();
        return 1;
    case IN_TOUCH_DOWN:
    case IN_TOUCH_MOVE:
        return 1;
    case IN_TOUCH_UP:
        if (e->x < SPIN_X || e->x >= SPIN_X + SPIN_BOX || e->y < SPIN_Y || e->y >= SPIN_Y + SPIN_BOX) give_up();
        return 1;
    default:
        return 0;
    }
}

void wait_step(void) {
    if (!wt.on) return;
    uint64_t ms = (ui_time() - wt.since) / 1000u;
    if (ms < WAIT_SHOW_MS) {
        ui_wake_ms((unsigned)(WAIT_SHOW_MS - ms));
        return;
    }
    int frame = (int)((ms - WAIT_SHOW_MS) / WAIT_FRAME_MS % 8);
    if (frame != wt.frame) wt.frame = frame, ui_mark(area());
    ui_wake_ms((unsigned)(WAIT_FRAME_MS - (ms - WAIT_SHOW_MS) % WAIT_FRAME_MS));
}

void wait_draw(rect_t r) {
    static const signed char dots[8][2] = { { 0, -1 }, { 1, -1 }, { 1, 0 }, { 1, 1 }, { 0, 1 }, { -1, 1 }, { -1, 0 }, { -1, -1 } };
    static const unsigned char lit[8] = { 255, 200, 160, 128, 100, 80, 64, 56 }; /* list_marks.c load_draw's */
    rect_t a = area(), both;
    if (!wt.on || wt.frame < 0 || !rect_meet(r, a, &both)) return;
    fill_round((rectf_t){ SPIN_X, SPIN_Y, SPIN_BOX, SPIN_BOX }, SPIN_R, 0, RGB_RAISED, 1, 0);
    float cx = SPIN_X + SPIN_BOX / 2, cy = SPIN_Y + SPIN_BOX / 2;
    for (int k = 0; k < 8; ++k) {
        int out = dots[k][0] && dots[k][1] ? DOT_DIAG : DOT_OUT;
        unsigned g = lit[(wt.frame - k) & 7];
        /* the payload's dot is a 7 px box from (cx + out - 3): its centre half a pixel past cx + out */
        fill_disc(cx + (float)(dots[k][0] * out) + 0.5f, cy + (float)(dots[k][1] * out) + 0.5f, DOT / 2.0f, g << 16 | g << 8 | g, 1);
    }
    if (*wt.caption) {
        static run_t run;
        static char made[sizeof wt.caption];
        if (strcmp(made, wt.caption) || run_stale(&run)) {
            snprintf(made, sizeof made, "%s", wt.caption);
            run_make(&run, FACE_REGULAR, CAP_PX, made, CAP_MAX - 2 * CAP_PAD);
        }
        float w = run.w + 2 * CAP_PAD > CAP_MAX ? CAP_MAX : run.w + 2 * CAP_PAD;
        fill_round((rectf_t){ (float)(SCREEN_W / 2) - w / 2, CAP_Y, w, CAP_H }, SPIN_R, 0, RGB_RAISED, 1, 0);
        run_draw(&run, (float)(SCREEN_W / 2) - run.w / 2, CAP_Y + (CAP_H - CAP_PX) / 2.0f, RGB_SECONDARY, 256);
    }
}

void empty_note_draw(rect_t r, int free, const char *line, const char *hint) {
    static run_t runs[2];
    static char made[2][256];
    const char *text[2] = { line, hint };
    if (!line || !*line) return;
    int mid = (free + NOTE_END) / 2 - NOTE_H / 2;
    for (int k = 0; k < 2 && text[k] && *text[k]; ++k) {
        int px = k ? NOTE_HINT_PX : NOTE_PX;
        if (strncmp(made[k], text[k], sizeof made[k] - 1) || run_stale(&runs[k])) {
            snprintf(made[k], sizeof made[k], "%s", text[k]);
            run_make(&runs[k], FACE_REGULAR, px, made[k], NOTE_W);
        }
        rect_t box = { 0, mid + k * NOTE_HINT_DY, SCREEN_W, NOTE_H }, both;
        if (!rect_meet(r, box, &both)) continue;
        run_draw(&runs[k], (float)(SCREEN_W / 2) - runs[k].w / 2, (float)box.y + (NOTE_H - px) / 2.0f,
                 tok(k ? TOK_TERTIARY : TOK_SECONDARY), 256);
    }
}
