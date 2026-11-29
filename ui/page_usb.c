/* General > USB on Vamp OS, q2ui's own: today's USB picker (patch/usb_ui.c usb_pick_open) with
 * its six rows in its order (usb_pick_order: Automatic, Transfer Files, USB Audio, Charge Only, Ask
 * Every Time, USB Debugging), the remembered choice ticked and selected as the page opens, and
 * under the rows that choice's note (usb_notes). Today's shows USB Debugging in a --dev build alone
 * (USB_PICK_ROWS, Q2POD_DEV); VampOS has no release and dev images (no word says which this is)
 * and its q2sysd makes adb's gadget at any cable (docs/sysd.md, The cable), so the row is always
 * shown. A pick goes down q2ui's pipe as VampOS's docs/gate.md (The pipe) words it,
 * `set usbpick N` (0 Automatic, 1 Charge Only, 2 Transfer Files, 3 USB Audio, 4 USB Debugging,
 * 5 Ask Every Time); q2gate remembers it and, with a cable in, makes it that cable's mode at once,
 * as usb_pick_set's usb_switch does. The tick is the status file's `usb` (the remembered choice's
 * name, api.c api_told from [Q2POD] USBPICK), or the pick made here until the file has it. The page
 * stays after a pick, as the other pickers do.
 *
 * Leaving Transfer Files while the computer has the card asks first on the confirmation card, as
 * usb_pick_click does (a pick that switches the cable now, while its mode is storage), so a copy in
 * progress is not cut off unasked. The cable's mode is Q2SYS/1's `usb` (asked as the page opens,
 * then its watch's `usb` events; api.c api_sys_usb). Today's also asks nothing once the computer
 * has ejected the card; VampOS says nothing of an eject, so the card asks whenever the mode is
 * storage. */
#include <stdio.h>
#include <string.h>

#include "q2ui.h"

enum { U_AUTO, U_CHARGE, U_FILES, U_AUDIO, U_DEBUG, U_ASK, U_CHOICES }; /* usbpick's values */
static const char *const names[U_CHOICES] = { "Automatic", "Charge Only",   "Transfer Files",
                                              "USB Audio", "USB Debugging", "Ask Every Time" };
static const unsigned char order[] = { U_AUTO, U_FILES, U_AUDIO,
                                       U_CHARGE, U_ASK, U_DEBUG }; /* usb_pick_order */
#define ROWS ((int)sizeof order)
/* usb_notes: each choice's, a line each */
static const char *const notes[U_CHOICES] = {
    "A car plays the Q2 through its speakers.\nA computer opens the SD card.",
    "Every cable only charges, a computer's too.",
    "A computer opens the SD card on every cable.\nStop on its page goes back to Automatic.",
    "A computer plays its sound here on every cable.\nStop on its page goes back to Automatic.",
    "A computer gets adb on every cable.\nStop on its page goes back to Automatic.",
    "Plug into a computer to choose.",
};
static int want = -1;    /* a pick made here, until the status file has it; -1 none */
static int pending = -1; /* the pick the card asks about */

static int told(void) {
    char v[32] = "";
    status_told_value("usb", v, sizeof v);
    for (int i = 0; i < U_CHOICES; ++i)
        if (!strcmp(v, names[i])) return i;
    return U_AUTO;
}
static int value(void) {
    int t = told();
    if (want == t) want = -1;
    return want >= 0 ? want : t;
}
/* the cable's mode now as a choice (usb_now): storage Transfer Files, a DAC USB Audio, else -1 */
static int mode_now(void) {
    const char *m = api_sys_usb();
    return !strcmp(m, "storage") ? U_FILES : !strcmp(m, "dac") ? U_AUDIO : -1;
}
static int cable(void) {
    char v[8] = "";
    return status_told_value("cable", v, sizeof v) && !strcmp(v, "1");
}
static void pick(int p) {
    if (player_set("usbpick", p)) return;
    want = p;
    list_rows_changed();
    ui_mark_all();
}
static void answered(int n) {
    int p = pending;
    pending = -1;
    if (n == 2 && p >= 0)
        pick(p); /* Switch; Cancel, Return or the card withdrawn leave the cable as it is */
}
static int count(void *ctx) {
    (void)ctx;
    return ROWS + 1;
}
static void row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    if (i == ROWS) {
        out->title = notes[value()], out->flags = ROW_NOTE;
        return;
    }
    out->title = names[order[i]], out->flags = order[i] == value() ? ROW_CHECK : 0;
}
static void chosen(void *ctx, int i) {
    (void)ctx;
    if (i < 0 || i >= ROWS) return;
    int p = order[i], now = value(), mode = mode_now();
    /* the choice already, and the cable's mode too (or no cable): nothing to do (usb_pick_click) */
    if (p == now && (!cable() || mode < 0 || mode == p)) return;
    if (cable() && mode == U_FILES && p != U_FILES && p != U_AUTO && p != U_ASK) {
        static const char *const choices[] = { "Cancel", "Switch" };
        static char title[48];
        snprintf(title, sizeof title, "Switch to %s?", names[p]);
        pending = p;
        if (notice_ask_local(
                title, "Eject the SD card on your computer first,\nor a copy in progress stops.",
                choices, 2, 0, 0, answered) < 0)
            pending = -1;
        return;
    }
    pick(p);
}
static int trace(void *st, char *out, size_t room) {
    (void)st;
    int n = list_trace(out, room);
    return n + snprintf(out + n, n < (int)room ? room - (size_t)n : 0, " checked=%d", value());
}
static ui_page page;
void usb_push(void) {
    if (!page.step) page = list_page, page.trace = trace;
    want = pending = -1;
    if (api_sys_has("usb")) api_sys_send("usb"); /* the cable's mode, for the card */
    ui_source src = { .count = count, .row = row, .chosen = chosen, .name = "usbpick" };
    ui_push(&page, &src);
    int v = value(), at = 0;
    for (int i = 0; i < ROWS; ++i)
        if (order[i] == v) at = i;
    ui_select_top(at);
}
