/* Settings (docs/ipod.md, Home's Settings list in demo: tools/ipod.py HOME_SETS), in demo's order.
 * Each row opens demo's page for it through the gate (ui_demo_page): stock's settings pages by
 * their path, as stock's own rows open them, and Car Remote and Controls by the payload's openers
 * (patch/q2ui_gate.c openers). As q2ui gets pages of its own (docs/ui-rewrite.md, step 4), a row's
 * demo name gives way to its page: Wi-Fi (page_wifi.c), Bluetooth (page_bluetooth.c), General
 * (page_general.c), Playback (page_playback.c) and Display (page_display.c) are q2ui's, and on Vamp OS Battery
 * (page_battery.c), Controls (page_controls.c), Streaming (page_stream.c) and Car Remote (page_carremote.c), which
 * today's Vamp leaves to demo's Power, Controls, Streaming and Car Remote pages. */
#include <string.h>

#include "q2ui.h"

static const struct {
    const char *title, *demo; /* demo 0: a page of q2ui's, opened by push */
    void (*push)(void);
} rows[] = { { "Wi-Fi", 0, wifi_push },                 { "Bluetooth", 0, bluetooth_push },
             { "General", 0, general_push },     { "Playback", 0, playback_push },
             { "Streaming", "stream_page" },             { "Car Remote", "carremote_page" },
             { "Display", 0, display_push },    { "Controls", "controls_page" },
             { "Battery", "systemset/powermanager_page" } };
#define ROWS ((int)(sizeof rows / sizeof *rows))

static int count(void *ctx) {
    (void)ctx;
    return ROWS;
}
static void row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    out->title = rows[i].title, out->flags = ROW_CHEVRON;
}
static void chosen(void *ctx, int i) {
    (void)ctx;
    if (!rows[i].demo)
        rows[i].push();
    else if (api_vamp && !strcmp(rows[i].demo, "systemset/powermanager_page"))
        battery_push();
    else if (api_vamp && !strcmp(rows[i].demo, "controls_page"))
        controls_push();
    else if (api_vamp && !strcmp(rows[i].demo, "stream_page"))
        streaming_push();
    else if (api_vamp && !strcmp(rows[i].demo, "carremote_page"))
        carremote_push();
    else
        ui_demo_page(rows[i].demo);
}
/* A page of Settings' by its name in a route (pages.c ui_open_route, main.c state_restore): opened, 1; 0 a name not
 * Settings'. About, Date & Time, Network and Reset Settings are General's, LocalSend Network's, Time Zone Date &
 * Time's, Buttons Lock Controls', Screen Off Time (lighttime) Display's, Play Mode and Memory Playback (playmode,
 * memplay) Playback's, Configuration (streamconf) Streaming's; Car Remote (carremote) is Settings' own. */
int settings_route(const char *name) {
    static const struct {
        const char *name;
        void (*push)(void);
    } pages[] = { { "settings", settings_push }, { "wifi", wifi_push },         { "bluetooth", bluetooth_push },
                  { "general", general_push },   { "about", about_push },       { "playback", playback_push },
                  { "display", display_push },   { "battery", battery_push },   { "standby", standby_push },   { "sleep", sleep_push },
                  { "controls", controls_push }, { "buttonslock", buttons_lock_push }, { "lighttime", light_time_push },
                  { "playmode", play_mode_push }, { "memplay", memory_play_push },
                  { "replaygain", replay_gain_push }, { "filters", filters_push }, { "dsdout", dsd_output_push },
                  { "datetime", datetime_push }, { "timezone", timezone_push }, { "reset", reset_push }, { "usbpick", usb_push }, { "keyboard", keyboard_push },
                  { "network", network_push },   { "localsend", localsend_push }, { "streaming", streaming_push },
                  { "streamconf", stream_config_push }, { "carremote", carremote_push },
                  { "storage", storage_push }, { "downloads", downloads_push } };
    for (unsigned i = 0; i < sizeof pages / sizeof *pages; ++i)
        if (!strcmp(name, pages[i].name)) return pages[i].push(), 1;
    return 0;
}
void settings_push(void) {
    ui_source src = { .count = count, .row = row, .chosen = chosen, .name = "settings" };
    ui_push(&list_page, &src);
}
