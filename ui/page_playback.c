/* Settings > Playback, q2ui's own (docs/ui-rewrite.md, step 4): EQ first, as demo's Playback has
 * it, opening demo's EQ page through the gate (patch/peq_ui.c peq_page_init, at stock's
 * playset/equalizer_page), whose Enabled switch, as Control Center's EQ switch, turns it on and
 * off. Then Gapless and Smart
 * Crossfade as switches, as the file has them ([PLAYSET] GAPLESS, [Q2POD] XFADE, ui/config.c reads
 * demo's config.ini whenever it is written). A flip goes to demo down q2ui's own pipe ("set
 * gapless|xfade 0|1", ui/player.c player_set, patch/control_center.c q2ui_cc_set), which sets it
 * as demo's own row does, and the row shows it at once until demo says so too. Smart Crossfade on
 * turns Gapless on with it, as demo's row does (patch/crossfade.c xfade_set). Last, the Sleep Timer
 * and the rest of demo's Playback page through the gate.
 *
 * On Vamp OS Library is the second row, after EQ, as today's (patch/library_settings.c): its Folders, and their
 * Folder Root (docs/internals.md#folder-root), today's folder_root_row: "Card" or the saved folder ([Q2POD]
 * FOLDERROOT) as its value; Centre steps to the card's next top-level folder after it in name order, case aside
 * (patch/nav/rows_settings.c root_next), Card after the last, from Q2LIB/1's `folder /mnt/mmc` (its folder rows,
 * FR_CHUNK at a time), and sends it down the pipe as q2gate's `set folderroot NAME` (bare for the card; VampOS's
 * docs/gate.md), the row showing it at once until config.ini says so too. A dot-folder, a name with a space at
 * either end and one past FR_NAME_MAX are not offered, as q2gate refuses them, nor one with a backslash or a line
 * end, which the pipe's one line cannot carry. With no card (`err none`) it steps to Card, as today's root_next with
 * nothing to read; a listing that fails otherwise toasts "Can't open the folder" and sends nothing.
 * ponytail: today's Library page has On-The-Go, Sorting, Artists, Artist View, Playlists and Scan Song Durations
 * besides, and its Folders page Folder Skip and Folder Album Cover; q2gate has no word for them yet, so on Vamp OS
 * these pages hold only the rows it has. */
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "q2ui.h"

#define FR_CHUNK 500   /* Q2LIB/1's most a page */
#define FR_NAME_MAX 64 /* docs/gate.md: the pipe's 80 bytes, less "set folderroot " and its line end */

enum { P_EQ, P_GAPLESS, P_XFADE, P_SLEEP, P_MORE, P_LIBRARY, P_ROWS }; /* P_LIBRARY Vamp OS's alone */
static const int vamp_order[] = { P_EQ, P_LIBRARY, P_GAPLESS, P_XFADE, P_SLEEP, P_MORE };
static int kind(int i) { return api_vamp ? vamp_order[i] : i; }
static int want[3] = { -1, -1, -1 }; /* a flip made here, until demo has it (EQ's slot unused) */
static int value(int i) {
    int now = i == P_GAPLESS ? config_int("PLAYSET", "GAPLESS", 0) == 1 : config_int("Q2POD", "XFADE", 0) == 1;
    if (want[i] >= 0 && want[i] == now) want[i] = -1; /* demo has it */
    return want[i] >= 0 ? want[i] : now;
}
/* ---- Folder Root ---- */
static struct {
    int asking, from, got, wanting; /* from: the next page's first row; got: the rows the page being read has brought */
    char saved[256], next[256], want[256], shown[256];
} fr;
static const char *root_now(void) { /* the saved folder, or the one just sent until config.ini has it */
    char v[256] = "";
    config_text("Q2POD", "FOLDERROOT", v, sizeof v);
    if (fr.wanting && !strcmp(v, fr.want)) fr.wanting = 0;
    snprintf(fr.shown, sizeof fr.shown, "%s", fr.wanting ? fr.want : v);
    return fr.shown;
}
static int offered(const char *d) {
    size_t n = strlen(d);
    return n && n <= FR_NAME_MAX && d[0] != '.' && d[0] != ' ' && d[n - 1] != ' ' && !strpbrk(d, "/\\\n");
}
static void fr_ask(void);
static void fr_done(void) {
    if (player_set_word("folderroot", fr.next)) return;
    snprintf(fr.want, sizeof fr.want, "%s", fr.next), fr.wanting = 1;
    list_rows_changed();
    ui_mark_all();
}
static int fr_said(void *ctx, const char *l) {
    (void)ctx;
    char name[768];
    if (l && (!strncmp(l, "folder ", 7) || !strncmp(l, "m3u ", 4) || !strncmp(l, "song ", 5))) {
        ++fr.got;
        if (!strncmp(l, "folder ", 7) && api_field(l, "name", name, sizeof name) && offered(name) &&
            strcasecmp(name, fr.saved) > 0 && (!*fr.next || strcasecmp(name, fr.next) < 0))
            snprintf(fr.next, sizeof fr.next, "%s", name);
        return 0;
    }
    fr.asking = 0;
    if (l && !strcmp(l, "ok") && fr.got == FR_CHUNK) { /* a whole page: there may be more */
        fr.from += fr.got;
        fr_ask();
    } else if (l && (!strcmp(l, "ok") || !strcmp(l, "err none"))) /* err none: no card, so the card itself */
        fr_done();
    else
        notice_toast("Can't open the folder");
    return 1;
}
static void fr_ask(void) {
    char cmd[64];
    snprintf(cmd, sizeof cmd, "folder /mnt/mmc from=%d count=%d", fr.from, FR_CHUNK);
    fr.got = 0;
    if (lib_ask(cmd, fr_said, 0)) notice_toast("Can't open the folder");
    else fr.asking = 1;
}
static int fo_count(void *ctx) {
    (void)ctx;
    return 1;
}
static void fo_row(void *ctx, int i, ui_row *out) {
    (void)ctx, (void)i;
    const char *v = root_now();
    out->title = "Folder Root", out->value = *v ? v : "Card";
}
static void fo_chosen(void *ctx, int i) {
    (void)ctx, (void)i;
    if (fr.asking) return;
    snprintf(fr.saved, sizeof fr.saved, "%s", root_now());
    *fr.next = 0, fr.from = 0;
    fr_ask();
}
static void folders_push(void) {
    ui_source src = { .count = fo_count, .row = fo_row, .chosen = fo_chosen };
    ui_push(&list_page, &src);
}
static int li_count(void *ctx) {
    (void)ctx;
    return 1;
}
static void li_row(void *ctx, int i, ui_row *out) {
    (void)ctx, (void)i;
    out->title = "Folders", out->flags = ROW_CHEVRON;
}
static void li_chosen(void *ctx, int i) {
    (void)ctx, (void)i;
    folders_push();
}

/* ---- Playback ---- */
static int count(void *ctx) {
    (void)ctx;
    return api_vamp ? P_ROWS : P_ROWS - 1;
}
static void row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    static const char *const titles[] = { "EQ", "Gapless", "Smart Crossfade", "Sleep Timer", "More Playback Settings", "Library" };
    int k = kind(i);
    out->title = titles[k];
    out->flags = k > P_EQ && k < P_SLEEP ? ROW_SWITCH | (value(k) ? ROW_ON : 0) : ROW_CHEVRON;
}
static void chosen(void *ctx, int i) {
    (void)ctx;
    static const char *const names[] = { 0, "gapless", "xfade" };
    static const char *const pages[] = { "playset/equalizer_page", 0, 0, "systemset/sleepshutdown_page",
                                         "playset/playset_page" };
    int k = kind(i);
    if (k == P_LIBRARY) {
        ui_source src = { .count = li_count, .row = li_row, .chosen = li_chosen };
        ui_push(&list_page, &src);
        return;
    }
    if (pages[k]) {
        ui_demo_page(pages[k]);
        return;
    }
    int next = !value(k);
    if (player_set(names[k], next)) return;
    want[k] = next;
    if (k == P_XFADE && next) want[P_GAPLESS] = 1;
    list_rows_changed();
    ui_mark_all();
}
void playback_push(void) {
    want[0] = want[1] = want[2] = -1;
    ui_source src = { .count = count, .row = row, .chosen = chosen, .name = "playback" };
    ui_push(&list_page, &src);
}
