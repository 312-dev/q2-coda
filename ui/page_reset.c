/* General > Reset Settings on Vamp OS, q2ui's own (docs/ui-rewrite.md, step 4): stock's
 * reset_page's three rows, each asked first on the danger card as today's confirm dresses them
 * (patch/feedback.c asks[]: the title, the verb, the body), then sent as Q2SYS/1 `reset settings`,
 * `reset database` or `reset all` (VampOS's docs/platform/system.md, docs/sysd.md#reset). The card
 * opens on Cancel, its lit answer on the gray platter whichever it is and red marking only the verb
 * (ui/notice.c's destructive kind), so Centre at once resets nothing.
 *
 * `ok` is followed by the Q2's restart (q2sysd removes the files once the services have stopped);
 * `err reset card`, q2sysd's refusal while VampOS runs from the card (whose /mnt/data is the
 * installed system's), is the toast "Can't reset while running from the card", and any other err
 * "Couldn't reset". A Q2SYS/1 without `reset` among its caps toasts "Not on VampOS yet" and sends
 * nothing. The bodies are today's where VampOS removes the same files; Reset Database's drops
 * today's "and rescans": VampOS's own index stays (sysd.md), so the songs are not scanned again. */
#include <stdio.h>
#include <string.h>

#include "q2ui.h"

#define NOT_YET "Not on VampOS yet" /* ui/main.c ui_demo_page's */

static const struct {
    const char *row, *title, *verb, *body, *word;
} kinds[] = {
    { "Reset Settings Only", "Reset Settings?", "Reset Settings",
      "Forgets Wi-Fi, Bluetooth, EQ;\nmusic and playlists stay.", "reset settings" },
    { "Reset Database", "Reset the Database?", "Reset Database",
      "Erases playlists, Favorites;\nthen restarts.", "reset database" },
    { "Full Factory Reset", "Full Factory Reset?", "Reset All",
      "Erases settings, playlists\nand Favorites. Music stays.", "reset all" },
};
#define KINDS ((int)(sizeof kinds / sizeof *kinds))
static int asked = -1; /* the kind on the card */

static void answered(int n) {
    if (n != 2 || asked < 0)
        return; /* Cancel, Return, the screen off or the timeout: nothing is reset */
    if (!api_sys_has("reset") || api_sys_send(kinds[asked].word)) notice_toast(NOT_YET);
}
/* Q2SYS/1's ok or err to a `reset` (api.c) */
void reset_answered(const char *line) {
    if (!strncmp(line, "err", 3))
        notice_toast(!strcmp(line, "err reset card") ? "Can't reset while running from the card"
                                                     : "Couldn't reset");
}
static int count(void *ctx) {
    (void)ctx;
    return KINDS;
}
static void row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    out->title = kinds[i].row, out->flags = ROW_DANGER;
}
static void chosen(void *ctx, int i) {
    (void)ctx;
    static const char *choices[2];
    choices[0] = "Cancel", choices[1] = kinds[i].verb;
    asked = i;
    notice_ask_local(kinds[i].title, kinds[i].body, choices, 2, 0, 1, answered);
}
void reset_push(void) {
    ui_source src = { .count = count, .row = row, .chosen = chosen, .name = "reset" };
    ui_push(&list_page, &src);
}
