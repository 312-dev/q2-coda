/* The Sleep Timer on Vamp OS, q2ui's own (docs/ui-rewrite.md, step 4), opened from Settings > Playback and Settings >
 * Battery as today's rows open stock's systemset/sleepshutdown_page (patch/nav/rows_settings.c ringnav_audioset,
 * ringnav_powermanager). Today's page as the payload shows it (ringnav_sleeptimer, patch/nav/input.c fields): the
 * Sleep Timer switch alone while off; on, stock's two fields, hours 0 to 23 and minutes 0 to 59, which the wheel
 * sets one at a time, and OK. Here each field is an inline slider (Centre grabs it, the wheel sets it, Centre or
 * Return sets it down) and OK a row.
 *
 * The timer is q2sysd's, over Q2SYS/1 (VampOS's docs/platform/system.md, docs/sysd.md#the-sleep-timer): `sleep` asked
 * as the page opens, its answer and the watch's `sleep left=S`, `sleep off` and `sleep end` kept by ui/api.c, so the
 * switch is on while a timer runs and its fields show the time left in whole minutes, rounded down as today's page
 * shows it. OK sends `sleep SECONDS` (the fields as whole minutes, a new time replacing the one running, as stock's OK does) and closes the
 * page; 0:00, which stock's timer never ends, sends `sleep off`. The switch turned off sends `sleep off`; turned on
 * it sends nothing, the fields at 0:00, as stock's switch zeroes the time. Nothing is saved: stock and q2sysd keep the
 * timer in RAM. There is no warning before the power off, as stock shows none; at zero q2sysd itself powers off.
 * Q2SYS/1 rather than q2gate's `set sleep M`: the pipe answers nothing, so only Q2SYS/1 says whether a timer runs and
 * how long it has left, and refuses a time out loud (`err sleep`, "Couldn't set the Sleep Timer").
 *
 * A Q2SYS/1 whose caps lack `sleep` keeps today's toast on the rows, "Not on VampOS yet", and sends nothing
 * (sleep_row); a route opens the page whatever the caps, its switch off. */
#include <stdio.h>

#include "q2ui.h"

#define NOT_YET "Not on VampOS yet" /* ui/main.c ui_demo_page's */
#define HOURS_MAX 23                /* stock's selectors' */
#define MINUTES_MAX 59

enum { S_SWITCH, S_HOURS, S_MINUTES, S_OK, S_ROWS };
static struct {
    int on;      /* the switch as shown */
    int editing; /* turned on here and not yet set: the service's word does not move the fields */
    int hours, minutes;
} sl;

/* the switch and the fields from Q2SYS/1's word, unless a time is being set here */
static void from_service(void) {
    long left = api_sys_sleep_left();
    if (sl.editing) return;
    sl.on = left > 0;
    long m = left > 0 ? left / 60 : 0; /* whole minutes left, as today's page shows them */
    sl.hours = (int)(m / 60), sl.minutes = (int)(m % 60);
    if (sl.hours > HOURS_MAX) sl.hours = HOURS_MAX, sl.minutes = MINUTES_MAX;
}
void sleep_changed(void) {
    from_service();
    list_rows_changed();
    ui_mark_all();
}
void sleep_answered(const char *line) {
    if (line[0] == 'e') notice_toast("Couldn't set the Sleep Timer");
    api_sys_send("sleep"); /* what the timer is now, ok or not */
}
static int count(void *ctx) {
    (void)ctx;
    return sl.on ? S_ROWS : 1;
}
static void row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    static char hours[4], minutes[4];
    if (i == S_SWITCH)
        out->title = "Sleep Timer", out->flags = ROW_SWITCH | (sl.on ? ROW_ON : 0);
    else if (i == S_HOURS) {
        snprintf(hours, sizeof hours, "%d", sl.hours);
        out->title = "Hours", out->value = hours, out->flags = ROW_SLIDER, out->level = (float)sl.hours / HOURS_MAX;
    } else if (i == S_MINUTES) {
        snprintf(minutes, sizeof minutes, "%d", sl.minutes);
        out->title = "Minutes", out->value = minutes, out->flags = ROW_SLIDER, out->level = (float)sl.minutes / MINUTES_MAX;
    } else
        out->title = "OK", out->flags = ROW_ACCENT;
}
static void chosen(void *ctx, int i) {
    (void)ctx;
    if (i == S_SWITCH) {
        if (sl.on && api_sys_send("sleep off")) return;
        sl.on = !sl.on, sl.editing = sl.on, sl.hours = sl.minutes = 0;
    } else if (i == S_OK) {
        char cmd[24];
        int m = sl.hours * 60 + sl.minutes;
        m ? snprintf(cmd, sizeof cmd, "sleep %d", m * 60) : snprintf(cmd, sizeof cmd, "sleep off");
        if (api_sys_send(cmd)) return;
        sl.editing = 0;
        ui_pop();
        return;
    } /* the fields: Centre grabs them (list.c) */
    list_rows_changed();
    ui_mark_all();
}
/* a grabbed field turned, clockwise more, one a step, held to stock's range */
static void adjust(void *ctx, int i, int steps) {
    (void)ctx;
    int *v = i == S_HOURS ? &sl.hours : i == S_MINUTES ? &sl.minutes : 0, top = i == S_HOURS ? HOURS_MAX : MINUTES_MAX;
    if (!v) return;
    *v = *v + steps < 0 ? 0 : *v + steps > top ? top : *v + steps;
    sl.editing = 1;
    list_rows_changed();
    ui_mark_all();
}
void sleep_push(void) {
    sl.editing = 0;
    from_service();
    api_sys_send("sleep"); /* the time left, which the rows follow as it comes */
    ui_source src = { .count = count, .row = row, .chosen = chosen, .adjust = adjust, .name = "sleep" };
    ui_push(&list_page, &src);
}
/* Playback's and Battery's Sleep Timer row: the page, or today's toast where Q2SYS/1 has not the words */
void sleep_row(void) {
    if (api_sys_has("sleep")) sleep_push();
    else notice_toast(NOT_YET);
}
