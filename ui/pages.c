/* Every page q2ui has, by name: the one list a route's segment is opened from (main.c state_restore) and the one the
 * engine check walks (test_engine.c pure_snapshots), so a page added here is both restored and checked. test/ui.py's
 * engine group fails on a page name in ui/*.c that this list lacks. */
#include <string.h>

#include "q2ui.h"

static int open_home(const char *n) { return (void)n, ui_push(&page_home, 0), 1; }
static int open_now(const char *n) { return (void)n, ui_push(&page_now, 0), 1; }
static int open_lyrics(const char *n) { return (void)n, ui_push_still(&page_lyrics, 0), 1; }
static int open_np_about(const char *n) { return (void)n, ui_push(&page_about, 0), 1; }
static int open_control(const char *n) { return (void)n, control_push(), 1; }
static int open_guest_np(const char *n) { return (void)n, guest_np_push(), 1; }
static int open_guest_fail(const char *n) { return (void)n, ui_push(&page_guest_fail, 0), 1; }
static int open_depth(const char *n) { return (void)n, ui_push(&page_depth, 0), 1; }
static int open_ring(const char *n) { return (void)n, ui_push(&page_ring, 0), 1; }
static int open_gallery(const char *n) { return (void)n, gallery_push(), 1; }
static int open_card(const char *n) { return (void)n, ui_push(&page_card, 0), 1; }
static int open_home_edit(const char *n) { return (void)n, home_edit_push(), 1; }
static int open_library_edit(const char *n) { return (void)n, library_edit_push(), 1; }
static int open_song_menu(const char *n) { return (void)n, lib_songs() > 0 ? song_menu(0), 1 : 0; }
static int open_bt_device(const char *n) { return (void)n, bluetooth_device_push(); }
static int open_bt_curve(const char *n) { return (void)n, bluetooth_curve_push(); }
static int open_guest_set(const char *n) { return (void)n, guest_set_push(), 1; }
static int open_guest_trust(const char *n) { return (void)n, guest_trust_push(0); }
static int open_hotspot(const char *n) { return (void)n, guest_hotspot_push(), 1; }
static int open_guest_connect(const char *n) { return (void)n, guest_connect_push(), 1; }
static int open_strip(const char *n) { return (void)n, guest_name_edit(), 1; }
static int open_car_phone(const char *n) { return (void)n, carremote_phone_push(0); }
static int open_car_pair(const char *n) { return (void)n, carremote_pair_push(); }
static int open_radio(const char *n) { return (void)n, radio_push(), 1; }
static int open_radio_list(const char *n) { return (void)n, radio_list_push(), 1; }
static int open_search(const char *n) { return (void)n, search_push(), 1; }
static int open_coverflow(const char *n) { return (void)n, coverflow_push(), 1; }
static int open_battery_history(const char *n) { return (void)n, battery_history_push(), 1; }
static int open_upnext(const char *n) { return (void)n, upnext_push(), 1; }
static int open_games(const char *n) { return (void)n, games_push(), 1; }
static int open_game(const char *n) { return (void)n, games_game_push(0); }

/* A name with a number in it ("playlist.0", "group.0.0") stands for its kind: the route opener reads the numbers */
const ui_named ui_pages[] = {
    { "home", open_home, 0, 0 },
    { "now", open_now, 1, 0 },
    { "lyrics", open_lyrics, 1, "now" },
    { "npabout", open_np_about, 1, "now" }, /* Now Playing More's About (page_about.c) */
    { "upnext", open_upnext, 0, "now" }, /* Now Playing More's Queue on Vamp OS (page_upnext.c) */
    { "settings", settings_route, 1, 0 },
    { "wifi", settings_route, 1, 0 },
    { "bluetooth", settings_route, 1, 0 },
    { "btdevice", open_bt_device, 0, "bluetooth" },
    { "btcurve", open_bt_curve, 0, "btdevice" },
    { "guestset", open_guest_set, 1, "bluetooth" },
    { "guesttrust", open_guest_trust, 0, "guestset" },
    { "hotspot", open_hotspot, 1, "guestset" },
    { "guestconnect", open_guest_connect, 0, "guestset" },
    { "strip", open_strip, 0, "guestset" }, /* a text entry (entry.c), as Guest Play's Name opens it */
    { "general", settings_route, 1, 0 },
    { "about", settings_route, 1, 0 },
    { "datetime", settings_route, 1, 0 },
    { "timezone", settings_route, 1, "datetime" },
    { "reset", settings_route, 1, 0 },
    { "usbpick", settings_route, 1, 0 }, /* General's USB */
    { "storage", settings_route, 1, "general" },   /* General's Storage on Vamp OS (page_storage.c) */
    { "downloads", settings_route, 1, "storage" }, /* ... and its Downloads */
    { "keyboard", settings_route, 1, "general" }, /* General's Keyboard (page_keyboard.c) */
    { "network", settings_route, 1, 0 },
    { "localsend", settings_route, 1, "network" },
    { "streaming", settings_route, 1, 0 }, /* Settings' Streaming on Vamp OS (page_stream.c) and its Configuration */
    { "streamconf", settings_route, 1, "streaming" },
    { "carremote", settings_route, 1, 0 }, /* Settings' Car Remote on Vamp OS (page_carremote.c) */
    { "carphone", open_car_phone, 0, "carremote" }, /* ... a phone's page, which no route reopens */
    { "carpair", open_car_pair, 0, "carremote" },   /* ... Pair a Phone, the same */
    { "playback", settings_route, 1, 0 },
    { "playmode", settings_route, 1, 0 }, /* Playback's Play Mode and Memory Playback, on Vamp OS */
    { "memplay", settings_route, 1, 0 },
    { "replaygain", settings_route, 1, 0 }, /* ... its ReplayGain, Digital Filters and DSD Output */
    { "filters", settings_route, 1, 0 },
    { "dsdout", settings_route, 1, 0 },
    { "display", settings_route, 1, 0 },
    { "lighttime", settings_route, 1, 0 }, /* Display's Screen Off Time */
    { "controls", settings_route, 1, 0 },
    { "buttonslock", settings_route, 1, 0 },
    { "battery", settings_route, 1, 0 },
    { "standby", settings_route, 1, 0 },
    { "sleep", settings_route, 1, 0 }, /* the Sleep Timer on Vamp OS, from Playback and Battery (page_sleep.c) */
    { "batteryhistory", open_battery_history, 0, "battery" }, /* no route segment: it has no where */
    { "library", library_route, 1, 0 },
    { "songs", library_route, 1, 0 },
    { "artists", library_route, 1, 0 },
    { "albums", library_route, 1, 0 },
    { "genres", library_route, 1, 0 },
    { "recent", library_route, 1, 0 },
    { "playlists", library_route, 1, 0 },
    { "playlist.0", library_route, 1, 0 },
    { "group.0.0", library_route, 1, 0 },
    { "edit.home", open_home_edit, 0, "home" },
    { "edit.library", open_library_edit, 0, "library" },
    { "menu.song", open_song_menu, 0, "songs" },
    { "control", open_control, 0, 0 },
    { "guestnp", open_guest_np, 0, 0 },
    { "guestfail", open_guest_fail, 0, 0 },
    { "depth", open_depth, 0, 0 },
    { "ring", open_ring, 0, 0 },
    { "gallery", open_gallery, 0, 0 },
    { "card", open_card, 0, 0 },
    { "radio", open_radio, 1, 0 },
    { "radiolist", open_radio_list, 0, "radio" },
    { "search", open_search, 0, "home" },
    { "coverflow", open_coverflow, 1, 0 },
    { "games", open_games, 0, "home" }, /* Games' chooser on Vamp OS (page_games.c) */
    { "game", open_game, 0, "games" },  /* ... and a game's page, its first game (the Evening Puzzle) */
    /* the EQ on Vamp OS (page_eq.c): not reopened by a route, as each opens over Q2PLAY/1's answer */
    { "eq", eq_open, 0, 0 },
    { "eqadvanced", eq_open, 0, 0 },
    { "eqband", eq_open, 0, 0 },
    { "eqtypes", eq_open, 0, 0 },
    { "eqpresets", eq_open, 0, 0 },
    { "eqpick", eq_open, 0, 0 },
    /* a card app's page (page_app.c), by its id: opened by --then app.ID until Streaming opens it; not reopened by a
     * route, as it opens only once the app answers */
    { "app.test", app_open_named, 0, "home" },
};
const unsigned ui_pages_n = sizeof ui_pages / sizeof *ui_pages;

/* demo's pages that q2ui's rows name (ui_demo_page) and q2ui has no page of its own for yet. On today's Vamp each
 * opens through the gate; on Vamp OS, which has no demo, a row naming one toasts and stays (ui/main.c ui_demo_page).
 * Every such name in ui/*.c is here or in ui_demo_today below: test/ui.py vampmissing fails on one left out. A page
 * that becomes q2ui's own on Vamp OS moves to ui_demo_today while today's Vamp still opens demo's, and leaves both
 * once its row stops naming demo's. */
const char *const ui_demo_missing[] = {
    "coverflow_page",
    "playermore_page", "searchstrip_page",
    "tuner_page", "systemset/bluetooth_page",
    "systemset/btadjustvol_page", "systemset/btquality_page", "systemset/display_page", "systemset/netservice_page",
    "systemset/wifi_page",
};
const unsigned ui_demo_missing_n = sizeof ui_demo_missing / sizeof *ui_demo_missing;
/* demo's pages a row opens on today's Vamp alone: on Vamp OS the same row opens q2ui's own page (test/ui.py
 * vampmissing opens each there and sees no toast) */
const char *const ui_demo_today[] = {
    "folder_page",     /* Home's Folders: page_folder.c */
    "podcasts_page",   /* the Library's Podcasts and Audiobooks: page_folder.c at media's folder */
    "audiobooks_page",
    "era_page", /* the Library's Years: page_years.c */
    "mostplayed_page", /* the Library's Most Played: page_mostplayed.c over Q2PLAY/1's plays */
    "ratings_page", /* the Library's Ratings: page_ratings.c over Q2PLAY/1's rated */
    "systemset/powermanager_page", /* Settings' Battery: page_battery.c (on today's Vamp demo's Power page, whose
                                   * settings demo's pipe does not take) */
    "controls_page", /* Settings' Controls: page_controls.c (on today's Vamp demo's page, its words not demo's pipe's) */
    "stream_page", /* Settings' Streaming: page_stream.c, the card apps over Q2PKG/1 and its Configuration */
    "playset/playset_page", /* Playback's More: on Vamp OS its rows are page_playback.c's own */
    "systemset/sysset_page", /* General's More General Settings: on Vamp OS General is today's rows, page_general.c */
    "usbpick_page", /* General's USB and Control Center's USB stop: page_usb.c */
    "carremote_page", /* Settings' Car Remote and Control Center's Car held: page_carremote.c over q2gate's car words */
    "playset/equalizer_page", /* Playback's EQ and Control Center's EQ held: page_eq.c over Q2PLAY/1's eq words */
    "systemset/sleepshutdown_page", /* Playback's and Battery's Sleep Timer: page_sleep.c over Q2SYS/1's sleep words */
    "games_page", /* Home's Games: page_games.c, the engine's games compiled in */
};
const unsigned ui_demo_today_n = sizeof ui_demo_today / sizeof *ui_demo_today;

/* the part of a name before its first '.': a page's kind */
static size_t kind_len(const char *name) { return strcspn(name, "."); }

int ui_open_route(const char *seg) {
    size_t n = kind_len(seg);
    for (unsigned i = 0; i < ui_pages_n; ++i)
        if (ui_pages[i].route && kind_len(ui_pages[i].name) == n && !strncmp(ui_pages[i].name, seg, n))
            return ui_pages[i].open(seg);
    return 0;
}
