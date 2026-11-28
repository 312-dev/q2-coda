/* The Q2's side keys, Play/Pause, Previous and Next, as q2ui's on Vamp OS (docs/ui-rewrite.md#side-keys), where
 * they are the UI's like the wheel and Centre (VampOS's docs/vamp-os.md, Inventory: "Wheel, keys, touch"). They do
 * what today's payload has them do (docs/ipod.md#previous-and-next, docs/internals.md#scan, patch/seek.c), from
 * every page but one that keeps them for itself:
 *
 *  - Play/Pause toggles at its release, held or not (stock's playpause_quick_click, on_wm_keyup_fun).
 *  - Previous and Next let go before SIDE_HOLD_MS skip at their release: Q2PLAY/1's `previous` (which starts the
 *    song again past its first 3 s) and `next`. Held SIDE_HOLD_MS with a song playing or paused they scan instead:
 *    `scan 1` (Next) or `scan -1` (Previous) at the hold, the same word every SIDE_AGAIN_MS while the key stays down
 *    (Q2PLAY/1 takes 2 s without one as a release lost) and `scan 0` at the release, which then skips nothing. With
 *    nothing loaded the hold is no scan, and the release skips, as seek.c's seek_allowed leaves it to stock's skip.
 *    The other button pressed while one is down is dropped whole, its release too.
 *  - Each press clicks as it goes down while the screen is lit (stock's on_wm_keydown_before_fun); a dark press makes
 *    no click.
 *  - Dark (ui_dark), docs/internals.md#wake: under Wake: Any Button ([Q2POD] WAKEDOUBLE 0, the default) the press
 *    lights the screen and acts, so a hold from dark scans lit; under Double Press (WAKEDOUBLE not 0) it acts and
 *    leaves the screen dark. Buttons Lock ([SYSSET] LOCKFLAG not 0, LOCKMODE not 1: patch/keylock.c locked) drops a
 *    dark press whole, its hold and release with it, and wakes nothing. ui.c's loop asks side_wakes whether a dark
 *    press lights the screen and keeps these keys through the quiet after a wake (side_dark_keep).
 *
 * The pages that keep them: the letter strip (ui/strip.c: Previous and Next move its cursor, Play/Pause submits),
 * the guest's Now Playing (ui/guest.c: the three go to the guest's phone), a list's editor (ui/page_edit.c:
 * Play/Pause shows or hides a row) and Radio (ui/page_radio.c: Play/Pause pauses the tuner, Previous and Next seek or
 * move the ZIP entry's digit; its stations list keeps them too). They are named here (keeps), as a page's event handler returns nothing.
 *
 * On today's Vamp demo acts on these keys itself: its gate (patch/q2ui_gate.c q2ui_input) hands q2ui the wheel,
 * Centre, Return and touch, and keeps Play/Pause (but while the editor asks for it, "playkey 1") and the side
 * buttons, so q2ui acting too would act twice. q2ui reads every key from evdev either way, so it is told apart by
 * api_vamp, which is 1 only when the services' folder (/run/vamp) is there or --api vamp says so (ui/api.c
 * api_open). VampOS's rcS makes that folder and its image has no demo; on today's Vamp nothing makes it (no file
 * in patch/, tools/ or assets/ names it) and demo's gate starts q2ui with --ctl and --then alone, so --api is
 * auto and finds no folder. ponytail: VampOS's plan has stages with demo still running beside the services (its
 * M3 and M6); none is built, and one that hands a service to demo while demo keeps the side keys needs its own
 * word to q2ui here, as api_vamp would then be 1 with demo acting on them too.
 *
 * Play/Pause held SIDE_MENU_MS on a song's row (a list's selection with a song and a hold) opens that row's hold menu,
 * as the payload's does (docs/internals.md#queue-menu, patch/nav/hold_menu.c ringnav_keylong), and its release plays
 * nothing; elsewhere it toggles at the release. ponytail: the payload's Play/Pause hold also takes other rows (a saved
 * network's Forget card, a Bluetooth device's, Internet Radio's favourite); here those are Centre held alone. The payload's Buttons Lock
 * lights the screen with its Hold card for a dark press it drops (patch/keylock.c card_on); here it stays dark. A
 * stream or a source holding the player, where the payload's hold skips, sends the scan, which Q2PLAY/1 refuses. */
#include <stdio.h>
#include <string.h>

#include "q2ui.h"

#define SIDE_HOLD_MS 500   /* patch/seek.c SEEK_HOLD_MS: a press held this long scans instead of skipping */
#define SIDE_MENU_MS 700   /* patch/nav/hold_menu.c KEY_HOLD_MS: Play/Pause held this long on a song's row opens its menu */
#define SIDE_AGAIN_MS 1000 /* the scan's word again this often while held: Q2PLAY/1's lost-release time is 2 s */

void (*side_said)(const char *what);

/* key: the side key down that is q2ui's (0 none), at its press (ui_time); can: a song was loaded at the press, so
 * a hold scans; scanning once `scan` went out, sent when it last did; eat: a key dropped whole until its release */
static struct {
    int key, can, scanning, eat, menu; /* menu: Play/Pause went down on a song's row, its hold the row's menu */
    uint64_t at, sent;
} sk;

static int side_key(int key) { return key == KEY_UI_PLAY || key == KEY_UI_NEXT || key == KEY_UI_PREV; }

/* the page on top keeps key for itself */
static int keeps(int key) {
    const char *top = ui_top_name();
    /* Search keeps Previous and Next (its cursor, its results' and tabs'), and Play/Pause while the strip shows */
    if (!strcmp(top, "search")) return key != KEY_UI_PLAY || strip_typing();
    return !strcmp(top, "strip") || !strcmp(top, "guestnp") || !strcmp(top, "radio") || !strcmp(top, "radiolist") ||
           (key == KEY_UI_PLAY && !strcmp(top, "edit"));
}

int side_takes(int key) { return api_vamp && side_key(key) && !keeps(key); }

/* Buttons Lock holds the side buttons dark: patch/keylock.c locked, for a mode keylock_boot has not made 2 yet */
static int locked(void) { return config_int("SYSSET", "LOCKFLAG", 0) != 0 && config_int("SYSSET", "LOCKMODE", 3) != 1; }

/* Under Double Press the payload's wake_gate (patch/nav/input.c) drops a dark Return whole: it neither wakes nor acts */
int wake_any(void) { return !config_int("Q2POD", "WAKEDOUBLE", 0); }
int side_wakes(void) { return wake_any() && !locked(); }

int side_dark_keep(input_t *in, int n) {
    int kept = 0;
    for (int i = 0; i < n; ++i)
        if (in[i].type >= IN_KEY_DOWN && in[i].type <= IN_KEY_LET && side_takes(in[i].value)) in[kept++] = in[i];
    return kept;
}

static void said(const char *what, const char *arg) {
    char line[48];
    snprintf(line, sizeof line, "%s %s", what, arg);
    if (side_said) side_said(line);
}
static void send(const char *verb) {
    said("sent", verb);
    player_send(verb);
}

int side_event(const input_t *e) {
    if (e->type < IN_KEY_DOWN || e->type > IN_KEY_LET || !side_key(e->value)) return 0;
    int gone = e->type == IN_KEY_UP || e->type == IN_KEY_LET;
    if (sk.eat && e->value == sk.eat && e->type != IN_KEY_DOWN) {
        if (gone) sk.eat = 0;
        return 1;
    }
    if (sk.key && e->value == sk.key && e->type != IN_KEY_DOWN) {
        if (!gone) return 1; /* input.c's own hold (KEY_HOLD_MS): the scan is timed here */
        if (sk.scanning) send("scan 0");
        else send(sk.key == KEY_UI_PLAY ? "toggle" : sk.key == KEY_UI_NEXT ? "next" : "previous");
        sk.key = 0;
        return 1;
    }
    if (e->type != IN_KEY_DOWN || !side_takes(e->value)) return 0;
    int dark = ui_dark() == 1;
    if (sk.key || (dark && locked())) { /* the other button while one is down, or a press the lock holds */
        sk.eat = e->value;
        return 1;
    }
    if (!dark) ui_click(1);
    said("down", e->value == KEY_UI_PLAY ? "play" : e->value == KEY_UI_NEXT ? "next" : "prev");
    sk.key = e->value, sk.at = ui_time(), sk.scanning = 0;
    sk.can = now_get()->playing || now_get()->paused;
    sk.menu = sk.key == KEY_UI_PLAY && !dark && list_song_hold(0);
    if (sk.key != KEY_UI_PLAY && sk.can) ui_wake_ms(SIDE_HOLD_MS);
    if (sk.menu) ui_wake_ms(SIDE_MENU_MS);
    return 1;
}

void side_step(void) {
    if (sk.key == KEY_UI_PLAY && sk.menu) {
        uint64_t due = sk.at + SIDE_MENU_MS * 1000u, now = ui_time();
        if (now < due) {
            ui_wake_ms((unsigned)((due - now + 999) / 1000u));
            return;
        }
        sk.menu = 0;
        if (list_song_hold(1)) { /* the menu opened: the release is the hold's, as the payload latches it */
            said("hold", "menu");
            sk.eat = sk.key, sk.key = 0;
        }
        return;
    }
    if (!sk.key || sk.key == KEY_UI_PLAY || !sk.can) return;
    uint64_t now = ui_time(), due = sk.scanning ? sk.sent + SIDE_AGAIN_MS * 1000u : sk.at + SIDE_HOLD_MS * 1000u;
    if (now >= due) {
        send(sk.key == KEY_UI_NEXT ? "scan 1" : "scan -1");
        sk.scanning = 1, sk.sent = now, due = now + SIDE_AGAIN_MS * 1000u;
    }
    ui_wake_ms((unsigned)((due - now + 999) / 1000u));
}
