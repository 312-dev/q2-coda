/* Settings > Display, the first of q2ui's own settings pages (docs/ui-rewrite.md, step 4): Brightness
 * first, as demo's page has it (an inline slider, demo's word on it its level: control_center.c
 * q2ui_cc_state's bright=, set as Control Center's slider sets it, "set bright N"), then Light
 * Mode (Off, On, Auto: light from 7:00 to 19:00), Reduce Motion, Night Shift and its Warmth, Home's layout
 * (Split or Full), and the song rows' Song Artist and Song Length, which q2ui itself draws by, then the rest of demo's Display page through
 * the gate. A setting's value is the file's
 * (ui/config.c reads demo's config.ini whenever it is written); a choice goes to demo, which owns
 * the file, down q2ui's own pipe ("set light N", "set motion N", "set songartist N", ui/player.c player_set,
 * patch/control_center.c q2ui_cc_set), and the row shows it at once until the file says so too. On Vamp OS the same
 * line goes to q2gate, which writes the file there (VampOS's docs/gate.md, The pipe).
 *
 * On Vamp OS there is no demo page for the rest, so the page is today's payload's Display with its Appearance and
 * Cover Flow sub-pages laid out in it, in their order (patch/nav/settings_display.c ringnav_display,
 * docs/ipod.md#display-settings): Brightness, Screen Off Time (stock's six times on a page of their own,
 * [SYSSET] LIGHTTIME 0 to 5, "set lighttime N"), Smart Awake ([IPOD] KEEPLIT, "set keeplit", awake.c), Night Shift and
 * its Warmth, Light Mode, Accent (Blue 10 or Arterial 11, [IPOD] OLED_ACCENT, "set accent"), Home, Battery (Icon or
 * Percent, [IPOD] BATTERY, "set battery"), Song Artist, Song Length, Track Time (Remaining or Total, [IPOD] NPTIME, "set
 * nptime"), Cover Flow's Fast Navigation ([Q2POD] BIGLIBRARY, "set biglib") and Position Bar (CFPOSITION, "set
 * cfposition"), Enlarged Album Art ([PLAYSET] COVERMODE, "set covermode") and Reduce Motion. A caption is today's only
 * where VampOS does what it says: Smart Awake's names the lyrics alone (q2ui has no full-screen art), and Fast
 * Navigation and Enlarged Album Art have none. ponytail: q2ui's Cover Flow has neither the letters nor the un-arched
 * row that Fast Navigation turns on (patch/coverflow_letters.c, coverflow_thumb.c th_arched), nor Now Playing the
 * full-screen art that Enlarged Album Art opens, so those two are saved and honoured by none until they are ported. */
#include <stdio.h>
#include <stdlib.h>

#include "../patch/night_scale.h"
#include "q2ui.h"

enum { D_LIGHT, D_MOTION, D_NIGHT, D_WARMTH, D_BRIGHT, D_HOME, D_ARTIST, D_LENGTH,
       D_LIGHTTIME, D_KEEPLIT, D_ACCENT, D_BATTERY, D_NPTIME, D_BIGLIB, D_CFPOS, D_COVER, D_MORE };
static int want[D_MORE]; /* a choice made here, until the file (or demo's word) has it; -1 none (display_push) */
/* the rows in their order: today's Vamp's, the rest of the page being demo's (More), and Vamp OS's, all q2ui's */
static const int today_rows[] = { D_BRIGHT, D_LIGHT, D_MOTION, D_NIGHT, D_WARMTH, D_HOME, D_ARTIST, D_LENGTH, D_MORE };
static const int vamp_rows[] = { D_BRIGHT,  D_LIGHTTIME, D_KEEPLIT, D_NIGHT,  D_WARMTH, D_LIGHT, D_ACCENT, D_HOME,
                                 D_BATTERY, D_ARTIST,    D_LENGTH,  D_NPTIME, D_BIGLIB, D_CFPOS, D_COVER,  D_MOTION };
#define ROWS_OF(a) ((int)(sizeof a / sizeof *a))
/* Screen Off Time's six rows, [SYSSET] LIGHTTIME 0 to 5: q2sysd's 15, 30, 60, 120, 300 and 1800 s (VampOS's
 * docs/sysd.md, The screen off time, as stock's setlight_time); a file without the key is 1 */
static const char *const light_times[] = { "15 seconds", "30 seconds", "1 minute", "2 minutes", "5 minutes", "30 minutes" };
static char warmth[12], bright[8];
static int told_bright(void) {
    char v[16];
    int b = status_told_value("bright", v, sizeof v) && *v ? atoi(v) : 0;
    return b < 0 ? 0 : b > 100 ? 100 : b;
}
static int now_of(int i) {
    switch (i) {
    case D_LIGHT: return config_light_setting();
    case D_MOTION: return config_motion_setting();
    case D_NIGHT: return config_night_setting();
    case D_BRIGHT: return told_bright();
    case D_HOME: return config_int("IPOD", "HOME", 0) == 1;
    case D_ARTIST: return config_song_artist();
    case D_LENGTH: return config_song_length();
    case D_LIGHTTIME: return config_int("SYSSET", "LIGHTTIME", 1); /* outside 0 to 5: never off, as q2sysd reads it */
    case D_KEEPLIT: return config_smart_awake();
    case D_ACCENT: return config_int("IPOD", UI_ACCENT_KEY, UI_ACCENT_DEFAULT) == 10 ? 10 : 11; /* else Arterial (theme.c) */
    case D_BATTERY: return config_battery_pct();
    case D_NPTIME: return config_np_total();
    case D_BIGLIB: return config_int("Q2POD", "BIGLIBRARY", 0) == 1;
    case D_CFPOS: return config_cf_position();
    case D_COVER: return config_int("PLAYSET", "COVERMODE", 0) == 1; /* rows_settings.c: on at 1 */
    default: return config_night_kelvin();
    }
}
static int value(int i) {
    int now = now_of(i);
    if (want[i] >= 0 && want[i] == now) want[i] = -1; /* demo has written it */
    return want[i] >= 0 ? want[i] : now;
}
static int count(void *ctx) {
    (void)ctx;
    return api_vamp ? ROWS_OF(vamp_rows) : ROWS_OF(today_rows);
}
/* the list's row i is which setting */
static int at(int i) {
    int n = count(0);
    i = i < 0 ? 0 : i >= n ? n - 1 : i;
    return api_vamp ? vamp_rows[i] : today_rows[i];
}
/* a choice down q2ui's pipe, shown at once */
static void choose(int i, int next) {
    static const char *const verb[D_MORE] = { [D_LIGHT] = "light",       [D_MOTION] = "motion",   [D_NIGHT] = "night",
                                              [D_HOME] = "home",         [D_ARTIST] = "songartist", [D_LENGTH] = "songlength",
                                              [D_LIGHTTIME] = "lighttime", [D_KEEPLIT] = "keeplit", [D_ACCENT] = "accent",
                                              [D_BATTERY] = "battery",   [D_NPTIME] = "nptime",   [D_BIGLIB] = "biglib",
                                              [D_CFPOS] = "cfposition",  [D_COVER] = "covermode" };
    if (!verb[i] || player_set(verb[i], next)) return;
    want[i] = next;
    list_rows_changed();
    ui_mark_all();
}

/* ---- Screen Off Time's page (stock's systemset_lighttime_page_init: its six rows, the one set ticked) ---- */
static int lt_count(void *ctx) {
    (void)ctx;
    return ROWS_OF(light_times);
}
static void lt_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    out->title = light_times[i], out->flags = i == value(D_LIGHTTIME) ? ROW_CHECK : 0;
}
static void lt_chosen(void *ctx, int i) {
    (void)ctx;
    if (i != value(D_LIGHTTIME)) choose(D_LIGHTTIME, i);
}
static int lt_trace(void *st, char *out, size_t room) {
    (void)st;
    int n = list_trace(out, room);
    return n + snprintf(out + n, n < (int)room ? room - (size_t)n : 0, " checked=%d", value(D_LIGHTTIME));
}
static ui_page lt_page;
static void light_time_push(void) {
    if (!lt_page.step) lt_page = list_page, lt_page.trace = lt_trace;
    ui_source src = { .count = lt_count, .row = lt_row, .chosen = lt_chosen, .name = "lighttime" };
    ui_push(&lt_page, &src);
    int v = value(D_LIGHTTIME);
    ui_select_top(v >= 0 && v < ROWS_OF(light_times) ? v : 0);
}
static void row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    static const char *const lights[] = { "Off", "On", "Auto" };
    i = at(i);
    if (i == D_BRIGHT) { /* inline_slider.c IS_BRIGHT: 0 to 100, its value as a percentage */
        int b = value(D_BRIGHT);
        snprintf(bright, sizeof bright, "%d%%", b);
        out->title = "Brightness", out->value = bright, out->level = (float)b / 100, out->flags = ROW_SLIDER;
    } else if (i == D_LIGHT) {
        int v = value(D_LIGHT);
        out->title = "Light Mode", out->value = lights[v >= 0 && v <= 2 ? v : 0];
    } else if (i == D_MOTION)
        out->title = "Reduce Motion", out->flags = ROW_SWITCH | (value(D_MOTION) ? ROW_ON : 0),
        out->caption = "Fades in place of slides, zooms and bounces"; /* patch/settings_pages.c reduce_motion_caption */
    else if (i == D_NIGHT) {
        int v = value(D_NIGHT);
        out->title = "Night Shift", out->value = lights[v >= 0 && v <= 2 ? v : 0];
    } else if (i == D_WARMTH) { /* its warmth in every mode, greyed while Off (docs/oled-design.md, the slider page) */
        int k = value(D_WARMTH);
        snprintf(warmth, sizeof warmth, "%d K", k);
        out->title = "Warmth", out->value = warmth, out->level = (float)(k - NS_WARM) / (NS_COOL - NS_WARM);
        out->flags = ROW_SLIDER | (value(D_NIGHT) ? 0 : ROW_GREY);
    } else if (i == D_HOME) { /* Home's layout: Split, or Full (any value but 1 is Split, docs/ipod.md#home) */
        out->title = "Home", out->value = value(D_HOME) ? "Full" : "Split";
    } else if (i == D_ARTIST) { /* the song rows' options, OLED's own on demo's page (theme.xml) */
        static const char *const how[] = { "Inline", "Selected Row", "Right", "Off" };
        int v = value(D_ARTIST);
        out->title = "Song Artist", out->value = how[v >= 0 && v <= SONG_ARTIST_OFF ? v : 0];
    } else if (i == D_LENGTH) {
        static const char *const lists[] = { "Albums", "All Lists", "Off" };
        int v = value(D_LENGTH);
        out->title = "Song Length", out->value = lists[v >= 0 && v <= SONG_LENGTH_OFF ? v : 0];
    } else if (i == D_LIGHTTIME) {
        int v = value(D_LIGHTTIME);
        out->title = "Screen Off Time", out->value = v >= 0 && v < ROWS_OF(light_times) ? light_times[v] : "Never";
        out->flags = ROW_CHEVRON;
    } else if (i == D_KEEPLIT) /* awake.c holds the lyrics and About lit; today's caption names the art too */
        out->title = "Smart Awake", out->flags = ROW_SWITCH | (value(D_KEEPLIT) ? ROW_ON : 0),
        out->caption = "Keeps the screen on for lyrics while playing";
    else if (i == D_ACCENT)
        out->title = "Accent", out->value = value(D_ACCENT) == 10 ? "Blue" : "Arterial";
    else if (i == D_BATTERY)
        out->title = "Battery", out->value = value(D_BATTERY) ? "Percent" : "Icon";
    else if (i == D_NPTIME)
        out->title = "Track Time", out->value = value(D_NPTIME) ? "Total" : "Remaining";
    else if (i == D_BIGLIB)
        out->title = "Fast Navigation", out->flags = ROW_SWITCH | (value(D_BIGLIB) ? ROW_ON : 0);
    else if (i == D_CFPOS) /* settings_pages.c pod_caption's POD_CF_POSITION */
        out->title = "Position Bar", out->flags = ROW_SWITCH | (value(D_CFPOS) ? ROW_ON : 0),
        out->caption = "Shows your place in the covers while you browse";
    else if (i == D_COVER)
        out->title = "Enlarged Album Art", out->flags = ROW_SWITCH | (value(D_COVER) ? ROW_ON : 0);
    else
        out->title = "More Display Settings", out->flags = ROW_CHEVRON;
}
static void chosen(void *ctx, int i) {
    (void)ctx;
    i = at(i);
    if (i == D_BRIGHT) return; /* Centre grabs it (list.c) */
    if (i == D_MORE) {
        ui_demo_page("systemset/display_page");
        return;
    }
    if (i == D_WARMTH) return; /* Centre grabs it (list.c) */
    if (i == D_LIGHTTIME) {
        light_time_push();
        return;
    }
    int next = i == D_LIGHT    ? (value(D_LIGHT) + 1) % 3
               : i == D_NIGHT  ? (value(D_NIGHT) + 1) % 3
               : i == D_ARTIST ? (value(D_ARTIST) + 1) % (SONG_ARTIST_OFF + 1)
               : i == D_LENGTH ? (value(D_LENGTH) + 1) % (SONG_LENGTH_OFF + 1)
               : i == D_ACCENT ? (value(D_ACCENT) == 10 ? 11 : 10)
                               : !value(i); /* a switch, or a choice of two */
    choose(i, next);
}
/* a grabbed slider turned, clockwise more, as demo's sliders (patch/inline_slider.c): Brightness by its steps,
 * Warmth NS_STEP kelvin a step */
static void adjust(void *ctx, int i, int steps) {
    (void)ctx;
    i = at(i);
    if (i == D_BRIGHT) { /* a step a tick, more on a fast spin (list.c), as demo's bright_wheel */
        int b = value(D_BRIGHT) + steps;
        b = b < 0 ? 0 : b > 100 ? 100 : b;
        if (b == value(D_BRIGHT) || player_set("bright", b)) return;
        want[D_BRIGHT] = b;
        list_rows_changed();
        return;
    }
    if (i != D_WARMTH) return;
    int k = value(D_WARMTH) + steps * NS_STEP;
    k = k < NS_WARM ? NS_WARM : k > NS_COOL ? NS_COOL : k;
    if (k == value(D_WARMTH) || player_set("nightk", k)) return;
    want[D_WARMTH] = k;
    list_rows_changed();
}
void display_push(void) {
    for (int i = 0; i < D_MORE; ++i) want[i] = -1;
    ui_source src = { .count = count, .row = row, .chosen = chosen, .adjust = adjust, .name = "display" };
    ui_push(&list_page, &src);
}
