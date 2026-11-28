/* Buttons Lock's card on Vamp OS (docs/ui-rewrite.md#side-keys), as the payload's patch/keylock.c shows it
 * (docs/internals.md#buttons-lock): with the lock on ([SYSSET] LOCKFLAG not 0, LOCKMODE not 1, keylock.c locked) a
 * press it holds with the screen dark lights the screen for LOCK_MS with a card over the page dimmed: a padlock,
 * "Buttons Locked" and how to get past it. The lock is the dark screen's alone, so Centre is the wake the card names.
 *
 *  - The keys it holds are keylock.c key_bit's and locked's that q2ui reads: Play/Pause, Previous and Next show the
 *    card; Return is dropped and shows nothing, as the payload's wake_gate (patch/nav/input.c) drops a dark Return
 *    before keylock_gate sees it. Each held press is dropped whole, its hold and release too (keylock.c kl.eat).
 *  - The screen lights as keylock.c card_on lights it, painted first: the card's frame is drawn, then Q2SYS/1's
 *    `screen on` goes out (lock_lit, after the loop's frame).
 *  - While it is up another held press starts its LOCK_MS again, a touch and the wheel go nowhere (keylock.c
 *    keylock_gate, wheel_lock_gate), and Centre is the wake: the card goes, its press and release dropped, and the
 *    screen stays lit. Centre is the power key (116), q2sysd's: a press shorter than 3 s while the screen is lit is
 *    q2ui's and q2sysd leaves it, which the card's screen is, and any key restarts q2sysd's screen off time, as the
 *    payload's reset_poweroptions_timer does.
 *  - At its end q2ui asks `screen off`, as keylock.c card_end turns the screen off as stock's timeout does. The card is
 *    still drawn until Q2SYS/1 says the screen is dark (or LOCK_DARK_MS has passed), so the page is never shown lit
 *    without it, as stock's paint gate keeps the payload's page unpainted once the light is off.
 *
 * On today's Vamp (api_vamp 0) demo's own keylock.c shows the card, and nothing here runs.
 *
 * ponytail: the payload drops Centre's long press on the card with its press, so a held Centre there never reaches
 * stock's Shut Down; here q2sysd times the power key's 3 s hold itself, and a Centre held on the card powers off. A
 * Q2SYS/1 word to cancel the hold of a press q2ui has taken would match it. */
#include <stdio.h>

#include "q2ui.h"

#define LOCK_MS 1500    /* patch/keylock.c KEYLOCK_CARD_MS */
#define LOCK_KEEP 115   /* keylock.c KEYLOCK_DIM, 0x8c black over the page: 45% of its light left, of 255 */
#define LOCK_DARK_MS 300 /* the card's end with no word that the screen went dark: drawn away after this */
/* the card, in screen pixels (keylock.c's CARD_*): 185 x 140 with 22 px corners round the screen's middle, the 56 px
 * padlock centred on y 140, the title's line on y 192 and the hint's on y 212 */
#define CARD_X 95
#define CARD_Y 92
#define CARD_W 185
#define CARD_H 140
#define CARD_R 22
#define CARD_GLYPH 56
#define CARD_GLYPH_Y (140 - CARD_GLYPH / 2)
#define CARD_TITLE_Y 192
#define CARD_HINT_Y 212

void (*lock_changed)(void);
static void changed(void) {
    if (lock_changed) lock_changed();
}

/* shown: the card is up; ending: its time is up and `screen off` asked, still drawn until the screen is dark;
 * lit_owed: `screen on` goes out after the next frame; eat: the keys whose press was dropped here (key_bit), their hold
 * and release dropped too; the times are q2ui's clock (ui_time), us */
static struct {
    int shown, ending, lit_owed, made;
    unsigned eat, shows, ends, wakes;
    uint64_t shown_at, armed_at, until, ended_at;
    run_t title, hint;
} lk;

/* a key's bit in lk.eat: the ones Buttons Lock holds, and Centre; 0 for any other */
static unsigned key_bit(int key) {
    return key == KEY_UI_RETURN  ? 1u
           : key == KEY_UI_PLAY  ? 2u
           : key == KEY_UI_NEXT  ? 4u
           : key == KEY_UI_PREV  ? 8u
           : key == KEY_UI_CENTRE ? 16u
                                 : 0;
}

/* Buttons Lock is on: keylock.c locked for the buttons, for a mode keylock_boot has not made 2 yet */
static int locked(void) { return config_int("SYSSET", "LOCKFLAG", 0) != 0 && config_int("SYSSET", "LOCKMODE", 3) != 1; }

static void arm(void) {
    lk.armed_at = ui_time(), lk.until = lk.armed_at + LOCK_MS * 1000u;
    ui_wake_ms(LOCK_MS);
}

static void show(void) {
    /* the padlock read now, kept by icon(): the card's draw opens no file */
    icon("keylock_card_d."), icon("keylock_card_l.");
    lk.shown = 1, lk.ending = 0, lk.lit_owed = 1, lk.made = 0, ++lk.shows;
    arm();
    lk.shown_at = lk.armed_at;
    ui_mark_all();
}

int lock_input(input_t *in, int n, int dark) {
    if (!api_vamp) return n;
    ui_clock_read();
    int kept = 0;
    for (int i = 0; i < n; ++i) {
        const input_t *e = &in[i];
        int key = e->type >= IN_KEY_DOWN && e->type <= IN_KEY_LET ? e->value : 0;
        unsigned bit = key_bit(key);
        if (bit && (lk.eat & bit) && e->type != IN_KEY_DOWN) { /* a dropped press's hold and release */
            if (e->type == IN_KEY_UP || e->type == IN_KEY_LET) lk.eat &= ~bit;
            continue;
        }
        if (lk.shown) {
            if (e->type == IN_TICK || e->type == IN_TUG || e->type >= IN_TOUCH_DOWN) continue; /* the page out of reach */
            if (e->type == IN_KEY_DOWN && key == KEY_UI_CENTRE) { /* the wake: the card goes, the screen stays lit */
                lk.eat |= bit, lk.shown = 0, ++lk.wakes;
                ui_mark_all();
                changed();
                continue;
            }
            if (e->type == IN_KEY_DOWN && bit && locked()) {
                lk.eat |= bit;
                arm();
                changed();
                continue;
            }
        } else if (dark && e->type == IN_KEY_DOWN && bit && key != KEY_UI_CENTRE && locked()) {
            lk.eat |= bit;
            if (key != KEY_UI_RETURN) show();
            continue;
        }
        in[kept++] = *e;
    }
    return kept;
}

void lock_lit(void) {
    if (!lk.lit_owed) return;
    lk.lit_owed = 0;
    api_sys_send("screen on");
    changed();
}

void lock_step(void) {
    uint64_t now = ui_time();
    if (lk.ending) {
        if (ui_dark() == 1 || now >= lk.ended_at + LOCK_DARK_MS * 1000u)
            lk.ending = 0, ui_mark_all();
        else
            ui_wake_ms(LOCK_DARK_MS);
    }
    if (!lk.shown) return;
    if (now < lk.until) {
        ui_wake_ms((unsigned)((lk.until - now + 999) / 1000u));
        return;
    }
    /* always asked: the screen lit for the card is q2sysd's, and its `screen off` on a dark screen changes nothing */
    lk.shown = 0, lk.ending = 1, lk.ended_at = now, ++lk.ends;
    api_sys_send("screen off");
    ui_wake_ms(LOCK_DARK_MS);
    changed();
}

void lock_draw(rect_t r) {
    if (!lk.shown && !lk.ending) return;
    clip_set(r);
    shade_all(r, LOCK_KEEP); /* the page and its status row */
    if (!rect_meet(r, (rect_t){ CARD_X, CARD_Y, CARD_W, CARD_H }, 0)) return;
    if (!lk.made || run_stale(&lk.title) || run_stale(&lk.hint)) {
        run_make(&lk.title, FACE_MEDIUM, TYPE(16), "Buttons Locked", CARD_W);
        run_make(&lk.hint, FACE_REGULAR, TYPE(13), "Press Center to unlock", CARD_W);
        lk.made = 1;
    }
    fill_round((rectf_t){ CARD_X, CARD_Y, CARD_W, CARD_H }, CARD_R, 0, tok(TOK_RAISED), 1, 0);
    const image_t *glyph = icon(ui_light ? "keylock_card_l." : "keylock_card_d.");
    if (glyph)
        image_draw(glyph, (rectf_t){ CARD_X + (CARD_W - CARD_GLYPH) / 2, CARD_GLYPH_Y, (float)glyph->w, (float)glyph->h }, 0, 0,
                   256, -1);
    float mid = CARD_X + CARD_W / 2.0f;
    run_draw(&lk.title, mid - lk.title.w / 2, CARD_TITLE_Y - TYPE(16) / 2.0f, tok(TOK_PRIMARY), 256);
    run_draw(&lk.hint, mid - lk.hint.w / 2, CARD_HINT_Y - TYPE(13) / 2.0f, tok(TOK_SECONDARY), 256);
}

void lock_stats(char *out, size_t room) {
    snprintf(out, room,
             "\"lock_card\": %d, \"lock_shows\": %u, \"lock_ends\": %u, \"lock_wakes\": %u, \"lock_shown_ms\": %llu, "
             "\"lock_armed_ms\": %llu, \"lock_ended_ms\": %llu",
             lk.shown, lk.shows, lk.ends, lk.wakes, (unsigned long long)(lk.shown_at / 1000u),
             (unsigned long long)(lk.armed_at / 1000u), (unsigned long long)(lk.ended_at / 1000u));
}
