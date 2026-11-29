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
 * On Vamp OS there is no demo page for the rest, so the page is today's payload's whole, in its order
 * (patch/nav/rows_settings.c ringnav_audioset, playset_order; docs/ipod.md#settings), each value read from
 * config.ini where VampOS keeps it and each choice sent down the pipe to q2gate in VampOS's docs/gate.md words
 * (The pipe), which q2playd follows at once (VampOS's docs/playd.md, The Playback settings):
 *
 *  - EQ, q2ui's own page over Q2PLAY/1's eq words (ui/page_eq.c), then Library (below).
 *  - The choice rows (Play Mode, Memory Playback, ReplayGain, Digital Filters, DSD Output Mode) show no value on the
 *    list, as today's page: the choice is the tick on the row's own page.
 *  - Play Mode, its page of stock's four ([PLAYSET] PLAYMODE: 0 In Order, 1 Repeat One, 2 Shuffle, 3 Repeat All,
 *    "set playmode N"), q2playd reshuffling or unshuffling the queue playing.
 *  - Gapless and Smart Crossfade, as above; q2gate's "set xfade 1" turns Gapless on too, and "set xfade 0" leaves it.
 *  - Memory Playback, its page (MEMORYPLAY: 0 Off, 1 Track, 2 Location, "set memplay N").
 *  - Resume Songs ([Q2POD] RESUMEMIN, minutes: 0 Off, or 20 to 120 in fives, 30 when absent or out of range, as
 *    patch/crossfade.c resume_min reads it; "set resumemin N"): an inline slider, five a tick, Off below 20, where
 *    the payload opens its slider page (docs/oled-design.md#inline-sliders), as Controls' Wheel Sensitivity.
 *  - The Sleep Timer, stock's page as q2ui's own over Q2SYS/1's sleep words (page_sleep.c), as Battery's row opens it.
 *  - Max Volume ([PLAYSET] MAXVOLUME 0 to 100, 100 when absent, "set maxvol N") and Default Volume (BOOTVOLFLAG,
 *    "set bootvol 0|1") with its Level under it while on (BOOTVOLUME, "set bootlevel N"), inline sliders as
 *    today's (patch/inline_slider.c). q2playd brings a level over a new Max Volume down to it; Now Playing's
 *    volume stops there (ui/api.c tells it as volmax, page_now.c vol_top), its track still drawn to 100.
 *  - Gain ([PLAYSET] GAIN, "set gain 0|1"): its value High or Low, as the payload paints stock's switch
 *    (patch/nav/row_paint.c paint_gain), Centre flipping it, but only while the music goes to the DAC (Q2BT/1's
 *    status output=): stock's row changes nothing on another output and q2gate refuses the word there, so the row
 *    sends nothing, says nothing and keeps its value (VampOS's docs/playd.md, The player's and the DAC's settings).
 *  - ReplayGain (REPLAYGAIN: 0 Off, 1 Song, 2 Album, "set replaygain N"), Digital Filters (FILTER: 0 Fast Roll-off,
 *    1 Slow Roll-off, 2 Low Delay Fast Roll-off, 3 Low Delay Slow Roll-off, "set filter N") and DSD Output Mode
 *    (DSDMODE: 0 D2P, 1 DOP, 2 Native, "set dsdmode N"): each stock's page of its choices (the names as stock's
 *    pages show them, read from today's emulator), as Play Mode's.
 *  - Balance ([PLAYSET] BALANCE, -10 to 10, "set balance N"): an inline slider as today's (patch/inline_slider.c
 *    IS_BALANCE), one a tick, its value inline_value_text's words (Center, or a side and its tens), its track a mark
 *    at the centre with no fill (ROW_CENTRE).
 *    Each of the five reads a value outside its page's rows as 0, as q2playd does.
 *  - Mono Audio and Swap L/R ([Q2POD] MONO, SWAPLR, "set mono|swaplr 0|1"), switches.
 *  - USB Audio is hidden: stock's row (config_usbvolmode), which q2gate has no word for and which shows no value
 *    VampOS's docs name. q2gate's `set usbpick` is General > USB's picker, another row.
 *  - Headphones Required is hidden, as today's: always on.
 * ponytail: today's Volume row (the slider page on the volume) is not here; Now Playing's wheel sets the volume.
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
#define RS_MIN 20 /* Resume Songs' least and most minutes, its step, and its value when absent (patch/crossfade.c) */
#define RS_MAX 120
#define RS_STEP 5
#define RS_DEFAULT 30

enum { P_EQ, P_GAPLESS, P_XFADE, P_SLEEP, P_MORE, P_LIBRARY, /* P_MORE today's Vamp's alone, P_LIBRARY on */
       P_PLAYMODE, P_MEMPLAY, P_RESUME, P_MAXVOL, P_BOOTVOL, P_BOOTLVL, /* Vamp OS's alone */
       P_GAIN, P_RGAIN, P_BALANCE, P_MONO, P_SWAP, P_FILTER, P_DSD, P_KINDS };
static const char *const play_modes[] = { "In Order", "Repeat One", "Shuffle", "Repeat All" }; /* PLAYMODE 0 to 3 */
static const char *const mem_plays[] = { "Off", "Track", "Location" };                         /* MEMORYPLAY 0 to 2 */
/* REPLAYGAIN 0 to 2, stock's "Audio" as tools/build.py LABELS renames it; FILTER 0 to 3; DSDMODE 0 to 2 (VampOS's
 * docs/gate.md, The pipe) */
static const char *const replay_gains[] = { "Off", "Song", "Album" };
static const char *const filters[] = { "Fast Roll-off", "Slow Roll-off", "Low Delay Fast Roll-off", "Low Delay Slow Roll-off" };
static const char *const dsd_modes[] = { "D2P", "DOP", "Native" };
#define NO_WANT (-1000) /* want[]'s none: under every value, Balance's -10 too */
static int want[P_KINDS]; /* a choice made here, until the file has it; NO_WANT none (playback_push) */
static int clamp(int v, int lo, int hi, int def) { return v < lo || v > hi ? def : v; }
static int now_of(int k) {
    switch (k) {
    case P_GAPLESS: return config_int("PLAYSET", "GAPLESS", 0) == 1;
    case P_XFADE: return config_int("Q2POD", "XFADE", 0) == 1;
    case P_PLAYMODE: return clamp(config_int("PLAYSET", "PLAYMODE", 0), 0, 3, 0);
    case P_MEMPLAY: return clamp(config_int("PLAYSET", "MEMORYPLAY", 0), 0, 2, 0); /* q2playd keeps at 1 or 2 alone */
    case P_RESUME: {
        int m = config_int("Q2POD", "RESUMEMIN", RS_DEFAULT);
        return m == 0 || (m >= RS_MIN && m <= RS_MAX && !(m % RS_STEP)) ? m : RS_DEFAULT;
    }
    case P_MAXVOL: return clamp(config_int("PLAYSET", "MAXVOLUME", 100), 0, 100, 100);
    case P_BOOTVOL: return config_int("PLAYSET", "BOOTVOLFLAG", 0) != 0; /* stock's switch flips it (0x4b7334) */
    case P_BOOTLVL: /* absent (VampOS's docs leave it unsaid): VOLUME's level */
        return clamp(config_int("PLAYSET", "BOOTVOLUME", config_int("PLAYSET", "VOLUME", 50)), 0, 100, 50);
    case P_BALANCE: return clamp(config_int("PLAYSET", "BALANCE", 0), -10, 10, 0);
    /* a value outside the page's rows read as 0, as q2playd reads them (VampOS's docs/playd.md) */
    case P_GAIN: return clamp(config_int("PLAYSET", "GAIN", 0), 0, 1, 0);
    case P_RGAIN: return clamp(config_int("PLAYSET", "REPLAYGAIN", 0), 0, 2, 0);
    case P_FILTER: return clamp(config_int("PLAYSET", "FILTER", 0), 0, 3, 0);
    case P_DSD: return clamp(config_int("PLAYSET", "DSDMODE", 0), 0, 2, 0);
    case P_MONO: return config_int("Q2POD", "MONO", 0) == 1;
    case P_SWAP: return config_int("Q2POD", "SWAPLR", 0) == 1;
    default: return 0;
    }
}
static int value(int k) {
    int now = now_of(k);
    if (want[k] != NO_WANT && want[k] == now) want[k] = NO_WANT; /* the file has it */
    return want[k] != NO_WANT ? want[k] : now;
}
/* a choice down q2ui's pipe, shown at once: demo's on today's Vamp (gapless, xfade alone), q2gate's on Vamp OS */
static void choose(int k, int v) {
    static const char *const verb[P_KINDS] = { [P_GAPLESS] = "gapless",   [P_XFADE] = "xfade",   [P_PLAYMODE] = "playmode",
                                               [P_MEMPLAY] = "memplay",   [P_RESUME] = "resumemin", [P_MAXVOL] = "maxvol",
                                               [P_BOOTVOL] = "bootvol",   [P_BOOTLVL] = "bootlevel", [P_MONO] = "mono",
                                               [P_SWAP] = "swaplr",       [P_GAIN] = "gain",     [P_RGAIN] = "replaygain",
                                               [P_BALANCE] = "balance",   [P_FILTER] = "filter", [P_DSD] = "dsdmode" };
    if (!verb[k] || v == value(k) || player_set(verb[k], v)) return;
    want[k] = v;
    if (k == P_XFADE && v) want[P_GAPLESS] = 1; /* as xfade_set, and q2gate's set xfade 1 */
    list_rows_changed();
    ui_mark_all();
}

/* ---- the pages of stock's choices: Play Mode's, Memory Playback's, ReplayGain's, Digital Filters' and DSD Output's,
 * the one set ticked; a pick stays on the page ---- */
static const char *const *choices_of(int k, int *n) {
    static const char *const *const names[P_KINDS] = { [P_PLAYMODE] = play_modes, [P_MEMPLAY] = mem_plays,
                                                       [P_RGAIN] = replay_gains,  [P_FILTER] = filters,
                                                       [P_DSD] = dsd_modes };
    static const int counts[P_KINDS] = { [P_PLAYMODE] = 4, [P_MEMPLAY] = 3, [P_RGAIN] = 3, [P_FILTER] = 4, [P_DSD] = 3 };
    *n = counts[k];
    return names[k];
}
static int pick_kind; /* the page open: P_PLAYMODE, P_MEMPLAY, P_RGAIN, P_FILTER or P_DSD */
static int pick_count(void *ctx) {
    (void)ctx;
    int n;
    choices_of(pick_kind, &n);
    return n;
}
static void pick_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    int n;
    out->title = choices_of(pick_kind, &n)[i];
    out->flags = i == value(pick_kind) ? ROW_CHECK : 0;
}
static void pick_chosen(void *ctx, int i) {
    (void)ctx;
    choose(pick_kind, i);
}
/* its trace for a script: the list's, then the row ticked (checked=) */
static int pick_trace(void *st, char *out, size_t room) {
    (void)st;
    int n = list_trace(out, room);
    return n + snprintf(out + n, n < (int)room ? room - (size_t)n : 0, " checked=%d", value(pick_kind));
}
static ui_page pick_page;
static void pick_push(int k) {
    static const char *const names[P_KINDS] = { [P_PLAYMODE] = "playmode", [P_MEMPLAY] = "memplay",
                                                [P_RGAIN] = "replaygain",  [P_FILTER] = "filters", [P_DSD] = "dsdout" };
    if (!pick_page.step) pick_page = list_page, pick_page.trace = pick_trace;
    pick_kind = k;
    ui_source src = { .count = pick_count, .row = pick_row, .chosen = pick_chosen, .name = names[k] };
    ui_push(&pick_page, &src);
    ui_select_top(value(k));
}
void play_mode_push(void) { pick_push(P_PLAYMODE); }
void memory_play_push(void) { pick_push(P_MEMPLAY); }
void replay_gain_push(void) { pick_push(P_RGAIN); }
void filters_push(void) { pick_push(P_FILTER); }
void dsd_output_push(void) { pick_push(P_DSD); }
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
/* the rows in their order: today's Vamp's (the rest of the page being demo's, More), and Vamp OS's, today's payload's
 * (patch/nav/rows_settings.c playset_order) with no demo behind it; Level shows only while Default Volume is on */
static const int today_order[] = { P_EQ, P_GAPLESS, P_XFADE, P_SLEEP, P_MORE };
static const int vamp_order[] = { P_EQ,     P_LIBRARY, P_PLAYMODE, P_GAPLESS,    P_XFADE,   P_MEMPLAY,
                                  P_RESUME, P_SLEEP,   P_MAXVOL,   P_BOOTVOL,    P_BOOTLVL, P_GAIN,
                                  P_RGAIN,  P_BALANCE, P_MONO,     P_SWAP,       P_FILTER,  P_DSD };
#define ROWS_OF(a) ((int)(sizeof a / sizeof *a))
static int count(void *ctx) {
    (void)ctx;
    return api_vamp ? ROWS_OF(vamp_order) - !value(P_BOOTVOL) : ROWS_OF(today_order);
}
static int kind(int i) {
    if (!api_vamp) return today_order[i < 0 ? 0 : i >= ROWS_OF(today_order) ? ROWS_OF(today_order) - 1 : i];
    for (int k = 0, at = 0; k < ROWS_OF(vamp_order); ++k) {
        if (vamp_order[k] == P_BOOTLVL && !value(P_BOOTVOL)) continue;
        if (at++ == i) return vamp_order[k];
    }
    return P_DSD;
}
static void row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    static const char *const titles[P_KINDS] = {
        [P_EQ] = "EQ",           [P_GAPLESS] = "Gapless",         [P_XFADE] = "Smart Crossfade",
        [P_SLEEP] = "Sleep Timer", [P_MORE] = "More Playback Settings", [P_LIBRARY] = "Library",
        [P_PLAYMODE] = "Play Mode", [P_MEMPLAY] = "Memory Playback", [P_RESUME] = "Resume Songs",
        [P_MAXVOL] = "Max Volume", [P_BOOTVOL] = "Default Volume", [P_BOOTLVL] = "Level",
        [P_GAIN] = "Gain",       [P_RGAIN] = "ReplayGain",        [P_BALANCE] = "Balance",
        [P_MONO] = "Mono Audio", [P_SWAP] = "Swap L/R",           [P_FILTER] = "Digital Filters",
        [P_DSD] = "DSD Output Mode",
    };
    static char resume[12], maxvol[8], level[8], balance[12];
    int k = kind(i), v = value(k);
    out->title = titles[k];
    switch (k) {
    case P_GAPLESS:
    case P_XFADE:
    case P_BOOTVOL:
    case P_MONO:
    case P_SWAP: out->flags = ROW_SWITCH | (v ? ROW_ON : 0); break;
    case P_PLAYMODE: /* the choice rows show no value, as today's page: it is the tick on their page */
    case P_MEMPLAY:
    case P_RGAIN:
    case P_FILTER:
    case P_DSD: out->flags = ROW_CHEVRON; break;
    case P_RESUME: /* Off below the least, as the payload's slider page shows it (patch/crossfade.c value) */
        v ? snprintf(resume, sizeof resume, "%d min", v) : snprintf(resume, sizeof resume, "Off");
        out->value = resume, out->flags = ROW_SLIDER;
        out->level = (float)(v ? v - (RS_MIN - RS_STEP) : 0) / (RS_MAX - (RS_MIN - RS_STEP));
        break;
    case P_MAXVOL:
    case P_BOOTLVL:
        snprintf(k == P_MAXVOL ? maxvol : level, sizeof maxvol, "%d", v);
        out->value = k == P_MAXVOL ? maxvol : level, out->level = (float)v / 100, out->flags = ROW_SLIDER;
        break;
    case P_BALANCE: /* patch/inline_slider.c inline_value_text's words: Center, or a side and its tens */
        v ? snprintf(balance, sizeof balance, "%c %d%%", v < 0 ? 'L' : 'R', (v < 0 ? -v : v) * 10)
          : snprintf(balance, sizeof balance, "Center");
        out->value = balance, out->flags = ROW_SLIDER | ROW_CENTRE, out->level = (float)(v + 10) / 20;
        break;
    case P_GAIN: out->value = v ? "High" : "Low"; break; /* stock's switch read as its value (patch/nav/row_paint.c paint_gain) */
    default: out->flags = ROW_CHEVRON;
    }
}
/* the music goes to the Q2's own DAC: Q2BT/1's status output=, dac until it says otherwise (q2playd's start) */
static int on_dac(void) {
    char out[24] = "";
    api_field(api_bt_status(), "output", out, sizeof out);
    return !*out || !strcmp(out, "dac");
}
static void chosen(void *ctx, int i) {
    (void)ctx;
    static const char *const pages[P_KINDS] = { [P_EQ] = "playset/equalizer_page",
                                                [P_SLEEP] = "systemset/sleepshutdown_page",
                                                [P_MORE] = "playset/playset_page" };
    int k = kind(i);
    if (k == P_EQ && api_vamp)
        eq_push(); /* q2ui's own over Q2PLAY/1's eq words (page_eq.c) */
    else if (k == P_SLEEP && api_vamp)
        sleep_row(); /* q2ui's own over Q2SYS/1's sleep words (page_sleep.c) */
    else if (k == P_LIBRARY) {
        ui_source src = { .count = li_count, .row = li_row, .chosen = li_chosen };
        ui_push(&list_page, &src);
    } else if (pages[k])
        ui_demo_page(pages[k]); /* on Vamp OS a toast (ui/main.c) */
    else if (k == P_PLAYMODE || k == P_MEMPLAY || k == P_RGAIN || k == P_FILTER || k == P_DSD)
        pick_push(k);
    else if (k == P_GAIN) {
        if (on_dac()) choose(k, !value(k)); /* elsewhere stock's row changes nothing, and q2gate refuses the word */
    } else if (k != P_RESUME && k != P_MAXVOL && k != P_BOOTLVL && k != P_BALANCE) /* a slider's Centre grabs it (list.c) */
        choose(k, !value(k));
}
/* a grabbed slider turned, clockwise more: Resume Songs RS_STEP minutes a step, Off below RS_MIN (the payload's slider
 * page, patch/crossfade.c steps); Max Volume and Default Volume's Level 1 a step, as inline_slider.c's */
static void adjust(void *ctx, int i, int steps) {
    (void)ctx;
    int k = kind(i), v = value(k);
    if (k == P_RESUME) {
        int to = (v ? v : RS_MIN - RS_STEP) + steps * RS_STEP;
        choose(k, to < RS_MIN ? 0 : to > RS_MAX ? RS_MAX : to);
    } else if (k == P_MAXVOL || k == P_BOOTLVL)
        choose(k, v + steps < 0 ? 0 : v + steps > 100 ? 100 : v + steps);
    else if (k == P_BALANCE)
        choose(k, v + steps < -10 ? -10 : v + steps > 10 ? 10 : v + steps);
}
void playback_push(void) {
    for (int k = 0; k < P_KINDS; ++k) want[k] = NO_WANT;
    ui_source src = { .count = count, .row = row, .chosen = chosen, .adjust = adjust, .name = "playback" };
    ui_push(&list_page, &src);
}
