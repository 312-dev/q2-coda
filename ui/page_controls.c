/* Settings > Controls on Vamp OS, q2ui's own (docs/ui-rewrite.md, step 4), as today's payload's page
 * (patch/nav/settings_display.c ringnav_display, DISPLAY_CONTROLS; docs/ipod.md#display-settings), in its order:
 *
 *  - Wheel Sensitivity, [Q2POD] WHEELSENSITIVITY, 10% to 200% in tens, 50% unless set (config.c
 *    config_wheel_pct): an inline slider, ten a tick, where the payload opens its slider page
 *    (docs/oled-design.md#inline-sliders). q2ui's wheel ticks by it (input.c), as the payload's does
 *    (patch/playback.c wheel_apply).
 *  - Hold Return, the payload's Recent or Home (HOLDRETURN). q2ui's Return held opens Control Center
 *    (main.c), so the setting never fires here: the row shows its Off, Recent, with its caption, and
 *    Centre changes nothing (VampOS's pipe has no word for it).
 *  - The Clicker, Key Tone's row (patch/clicker.c): Off ([SYSSET] KEYTONE not 1), else [IPOD] CLICKER's
 *    Speaker (1), Headphones (2) or Both (0, and any other value), Centre stepping Off, Speaker,
 *    Headphones, Both. q2gate sounds the click by these keys (ui/player.c player_click).
 *  - Buttons Lock, its page: Off and On ([SYSSET] LOCKFLAG; On is LOCKMODE 2, patch/nav/rows_settings.c
 *    lock_set), opened on its choice, a pick staying on the page. The dark screen's lock is
 *    ui/lockcard.c's and sidekeys.c's.
 *  - Wake, Any Button or Double Press ([Q2POD] WAKEDOUBLE; ui/sidekeys.c wake_any for the side keys,
 *    q2sysd for Centre's), with the payload's caption.
 *
 * A choice goes down q2ui's own pipe to q2gate ("set wheel N", "set clicker 0..3" in the row's order, "set lock
 * 0|1", "set wake 0|1": VampOS's docs/gate.md, The pipe; ui/player.c player_set), which writes the keys as the
 * payload's rows do; the row shows it at once until the file says so too. Today's Vamp opens demo's page
 * (page_settings.c), whose pipe takes none of these words. */
#include <stdio.h>

#include "q2ui.h"

enum { C_WHEEL, C_HOLD, C_CLICKER, C_LOCK, C_WAKE, C_ROWS };
enum { CLICK_OFF, CLICK_SPEAKER, CLICK_HEADPHONES, CLICK_BOTH }; /* the Clicker's values, in its cycle's order */
static int want[C_ROWS] = { -1, -1, -1, -1, -1 };               /* a choice made here, until the file has it */
static char pct[8];

static int now(int i) {
    if (i == C_WHEEL) return config_wheel_pct();
    if (i == C_LOCK) return config_int("SYSSET", "LOCKFLAG", 0) != 0;
    if (i == C_WAKE) return !wake_any();
    if (i == C_HOLD) return 0;
    if (config_int("SYSSET", "KEYTONE", 0) != 1) return CLICK_OFF; /* gate.md's Key Tone: anything but 1 is silent */
    int c = config_int("IPOD", "CLICKER", 0); /* clicker.c: 1 Speaker, 2 Headphones, else Both */
    return c == 1 ? CLICK_SPEAKER : c == 2 ? CLICK_HEADPHONES : CLICK_BOTH;
}
static int value(int i) {
    int v = now(i);
    if (want[i] >= 0 && want[i] == v) want[i] = -1; /* the file has it */
    return want[i] >= 0 ? want[i] : v;
}
static int choose(int i, int v) {
    static const char *const verb[] = { "wheel", 0, "clicker", "lock", "wake" };
    if (!verb[i] || v == value(i) || player_set(verb[i], v)) return -1;
    want[i] = v;
    list_rows_changed();
    ui_mark_all();
    return 0;
}

/* ---- Buttons Lock's page ---- */
static int lock_count(void *ctx) {
    (void)ctx;
    return 2;
}
static void lock_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    out->title = i ? "On" : "Off", out->flags = i == value(C_LOCK) ? ROW_CHECK : 0;
}
static void lock_chosen(void *ctx, int i) {
    (void)ctx;
    choose(C_LOCK, i);
}
/* its trace for a script: the list's, then the row ticked (checked=) */
static int lock_trace(void *st, char *out, size_t room) {
    (void)st;
    int n = list_trace(out, room);
    return n + snprintf(out + n, n < (int)room ? room - (size_t)n : 0, " checked=%d", value(C_LOCK));
}
static ui_page lock_page;
void buttons_lock_push(void) {
    if (!lock_page.step) lock_page = list_page, lock_page.trace = lock_trace;
    ui_source src = { .count = lock_count, .row = lock_row, .chosen = lock_chosen, .name = "buttonslock" };
    ui_push(&lock_page, &src);
    ui_select_top(value(C_LOCK));
}

/* ---- Controls ---- */
static int count(void *ctx) {
    (void)ctx;
    return C_ROWS;
}
static void row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    static const char *const clicker[] = { "Off", "Speaker", "Headphones", "Both" };
    if (i == C_WHEEL) {
        int p = value(C_WHEEL);
        snprintf(pct, sizeof pct, "%d%%", p);
        out->title = "Wheel Sensitivity", out->value = pct, out->flags = ROW_SLIDER;
        out->level = (float)(p - WHEEL_PCT_MIN) / (WHEEL_PCT_MAX - WHEEL_PCT_MIN);
    } else if (i == C_HOLD) { /* patch/nav/rows_settings.c pod_text, settings_pages.c pod_caption's POD_HOLD_HOME */
        out->title = "Hold Return", out->value = "Recent";
        out->caption = "What holding Return opens: Now Playing or Home";
    } else if (i == C_CLICKER) {
        int v = value(C_CLICKER);
        out->title = "Clicker", out->value = clicker[v >= 0 && v <= CLICK_BOTH ? v : CLICK_BOTH];
    } else if (i == C_LOCK)
        out->title = "Buttons Lock", out->flags = ROW_CHEVRON;
    else { /* settings_pages.c pod_caption's POD_WAKE */
        out->title = "Wake", out->value = value(C_WAKE) ? "Double Press" : "Any Button";
        out->caption = "Any Button: every button wakes it. Double Press: Center twice";
    }
}
static void chosen(void *ctx, int i) {
    (void)ctx;
    if (i == C_WHEEL || i == C_HOLD) return; /* Centre grabs the slider (list.c); Hold Return has no word */
    if (i == C_LOCK)
        buttons_lock_push();
    else
        choose(i, i == C_CLICKER ? (value(C_CLICKER) + 1) % (CLICK_BOTH + 1) : !value(i));
}
/* the grabbed slider turned, clockwise more: WHEEL_PCT_STEP a step, as the payload's slider page */
static void adjust(void *ctx, int i, int steps) {
    (void)ctx;
    if (i != C_WHEEL) return;
    int p = value(C_WHEEL) + steps * WHEEL_PCT_STEP;
    choose(C_WHEEL, p < WHEEL_PCT_MIN ? WHEEL_PCT_MIN : p > WHEEL_PCT_MAX ? WHEEL_PCT_MAX : p);
}
void controls_push(void) {
    for (int i = 0; i < C_ROWS; ++i) want[i] = -1;
    ui_source src = { .count = count, .row = row, .chosen = chosen, .adjust = adjust, .name = "controls" };
    ui_push(&list_page, &src);
}
