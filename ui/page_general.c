/* Settings > General, q2ui's own (docs/ui-rewrite.md, step 4): About first, q2ui's page, then Keyboard, q2ui's too
 * (page_keyboard.c: a text entry's keyboard and its key sounds), then the
 * rest of demo's General page through the gate (Software Update, Storage, USB, Date & Time, App
 * Store, Network, Restart, Shut Down, Reset). On Vamp OS, which has no demo page behind it, the
 * page is today's rows in their order but Software Update, which no VampOS service serves, with Keyboard after Date &
 * Time: Storage (page_storage.c), USB (page_usb.c), Date & Time (page_datetime.c), Keyboard, Network (page_network.c)
 * and Reset Settings (page_reset.c) are q2ui's, and a row VampOS has no words for toasts "Not on VampOS yet".
 *
 * Restart and Shut Down are Q2SYS/1's `reboot` and `power off` (VampOS's docs/platform/system.md,
 * docs/sysd.md#restart-and-shut-down), each asked first as today's (patch/power_rows.c power_ask, the card
 * patch/feedback.c asks[] dresses): "Restart?" or "Shut Down?", Cancel and the verb, the consequential kind (neither
 * loses anything, so no red and no danger card), opening on Cancel, so Centre at once sends nothing, with no body and
 * no asker's name above the title (notice_ask_unnamed), as today's cards. The verb sends
 * the word once; the Q2 then restarts or powers off (with a cable in, q2sysd's charge wait), so its `ok` is left
 * unanswered. Only while Q2SYS/1's caps name `reboot` or `power-off`; else each keeps the toast and sends nothing.
 *
 * About lists what demo's lists (patch/nav/chapters_streams_folders.c ringnav_about): the product
 * and this build's version and the stock firmware's, as demo says them (product=, version=,
 * firmware= in its status file, patch/q2ui_gate.c tell: they are demo's build's constants), the Wi-Fi Address (the
 * adapter's MAC, empty until Wi-Fi first connects, as stock's row is) and the Serial Number as demo says them (mac=,
 * serial=: stock's own values, the device's identifiers, kept in this page's rows alone and never logged), and what
 * q2ui reads itself: the Model (the Q2's own name), the card's capacity and room left (statvfs of --card, in
 * GB of 10^9 bytes, two decimals) and wlan0's IPv4 address as IP Address, "Not connected" without one; the rows are today's
 * About's in its order (Model, Firmware, the product's version, Capacity, Available, Wi-Fi Address, IP Address, Serial
 * Number). Read as the page opens; its rows choose nothing.
 *
 * On Vamp OS the system's values are Q2SYS/1 `about`'s (VampOS's docs/platform/system.md, docs/sysd.md#about), asked
 * as the page opens and shown as its answer comes (general_about): the product and this build's version, the stock
 * firmware its vendor set is checked against, the commit the image was built from (Build, its first 12 digits), and
 * the room on the card and on /mnt/data (Internal), each "Unknown" where the image says none and the card's "No Card"
 * while none is mounted (0 and 0). The songs are the Library's; the Wi-Fi Address is the adapter's MAC, Q2NET/1 status's
 * mac= (network.md: upper-case hex with colons), "Unknown" for `mac=-` (no interface), none or another shape (a device's
 * identifier: never logged), and the IP Address after it (today's About's order) Q2NET/1 status's ip=, "Not
 * connected" without one (the payload's wording for 0.0.0.0). Stock's
 * Serial Number is the last row, as today's About ends, `about`'s serial=. It is the device's own: it is shown and
 * kept in this page's rows alone, never written to a trace, a stats file or a log (the `rows` dump is a test script's). */
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>

#include "q2ui.h"

const char *general_card = "/mnt/mmc";

/* today's About's rows in its order (patch/nav/chapters_streams_folders.c ringnav_about) */
enum { A_MODEL, A_FIRMWARE, A_PRODUCT, A_CAPACITY, A_AVAILABLE, A_WIFI, A_IP, A_SERIAL, A_ROWS };
#define MODEL "Shanling Q2" /* stock's Model row's literal (systemset_about_row_build), which ringnav_about leaves as it is */
/* Vamp OS's rows, in their order */
enum { V_PRODUCT, V_FIRMWARE, V_BUILD, V_SONGS, V_CAPACITY, V_AVAILABLE, V_DATA_CAP, V_DATA_FREE, V_WIFI, V_IP, V_SERIAL, V_ROWS };
static struct {
    char product[32], value[V_ROWS][64];
    int vamp; /* the rows are Vamp OS's (V_*), from `about` */
} about;

static void gb(char *out, size_t room, unsigned long long bytes) {
    snprintf(out, room, "%llu.%02llu GB", bytes / 1000000000ull, bytes % 1000000000ull / 10000000ull);
}
static void ip_address(char *out, size_t room) {
    struct ifaddrs *all = 0;
    snprintf(out, room, "Not connected");
    if (getifaddrs(&all)) return;
    for (struct ifaddrs *a = all; a; a = a->ifa_next)
        if (a->ifa_addr && a->ifa_addr->sa_family == AF_INET && !strcmp(a->ifa_name, "wlan0")) {
            inet_ntop(AF_INET, &((struct sockaddr_in *)(void *)a->ifa_addr)->sin_addr, out, (socklen_t)room);
            break;
        }
    freeifaddrs(all);
}
/* `about`'s field key into out: percent-decoded, "Unknown" for the image's none */
static void about_field(const char *line, const char *key, char *out, size_t room) {
    if (!api_field(line, key, out, room) || !strcmp(out, "none")) snprintf(out, room, "Unknown");
}
static void about_room(const char *line, const char *total, const char *free_, char *cap, char *avail, size_t room) {
    char t[24] = "", f[24] = "";
    api_field(line, total, t, sizeof t), api_field(line, free_, f, sizeof f);
    unsigned long long tb = strtoull(t, 0, 10), fb = strtoull(f, 0, 10);
    if (!tb) { /* a card not mounted: 0 and 0 (sysd.md) */
        snprintf(cap, room, "No Card"), snprintf(avail, room, "No Card");
        return;
    }
    gb(cap, room, tb), gb(avail, room, fb);
}
void general_about(const char *line) {
    if (!about.vamp) return;
    about_field(line, "product", about.product, sizeof about.product);
    if (!strcmp(about.product, "Unknown")) snprintf(about.product, sizeof about.product, "Vamp");
    about_field(line, "version", about.value[V_PRODUCT], sizeof about.value[V_PRODUCT]);
    about_field(line, "firmware", about.value[V_FIRMWARE], sizeof about.value[V_FIRMWARE]);
    about_field(line, "commit", about.value[V_BUILD], sizeof about.value[V_BUILD]);
    if (strcmp(about.value[V_BUILD], "Unknown")) about.value[V_BUILD][12] = 0; /* a commit's first 12 digits */
    about_room(line, "card_total", "card_free", about.value[V_CAPACITY], about.value[V_AVAILABLE], sizeof about.value[0]);
    /* sysd.md says no "no card" for /mnt/data: 0 there is the image's own say */
    about_room(line, "data_total", "data_free", about.value[V_DATA_CAP], about.value[V_DATA_FREE], sizeof about.value[0]);
    about_field(line, "serial", about.value[V_SERIAL], sizeof about.value[V_SERIAL]);
    list_rows_changed();
    ui_mark_all();
}
/* network.md's mac=: six upper-case hex pairs with colons between (`-`, none or another shape is no address) */
static int mac_ok(const char *m) {
    if (strlen(m) != 17) return 0;
    for (int i = 0; i < 17; ++i)
        if (i % 3 == 2 ? m[i] != ':' : !strchr("0123456789ABCDEF", m[i]) || !m[i]) return 0;
    return 1;
}
static void about_read(void) {
    struct statvfs fs;
    memset(&about, 0, sizeof about);
    if (api_vamp && api_sys_has("about")) {
        char ip[48] = "";
        about.vamp = 1;
        snprintf(about.product, sizeof about.product, "Vamp");
        snprintf(about.value[V_SONGS], sizeof about.value[V_SONGS], "%d", lib_songs());
        api_field(api_net_status(), "ip", ip, sizeof ip);
        /* the Wi-Fi Address is the MAC as q2netd says it (not read from /sys: services own the hardware) */
        char mac[24] = "";
        api_field(api_net_status(), "mac", mac, sizeof mac);
        snprintf(about.value[V_WIFI], sizeof about.value[V_WIFI], "%s", mac_ok(mac) ? mac : "Unknown");
        snprintf(about.value[V_IP], sizeof about.value[V_IP], "%s", *ip ? ip : "Not connected"); /* "Not connected" for 0.0.0.0, as the payload's about_words */
        api_sys_send("about");
        return;
    }
    if (!status_told_value("product", about.product, sizeof about.product) || !*about.product)
        snprintf(about.product, sizeof about.product, "Vamp");
    status_told_value("version", about.value[A_PRODUCT], sizeof about.value[A_PRODUCT]);
    status_told_value("firmware", about.value[A_FIRMWARE], sizeof about.value[A_FIRMWARE]);
    snprintf(about.value[A_MODEL], sizeof about.value[A_MODEL], MODEL);
    if (!statvfs(general_card, &fs)) {
        gb(about.value[A_CAPACITY], sizeof about.value[A_CAPACITY], (unsigned long long)fs.f_blocks * fs.f_frsize);
        gb(about.value[A_AVAILABLE], sizeof about.value[A_AVAILABLE], (unsigned long long)fs.f_bavail * fs.f_frsize);
    }
    status_told_value("mac", about.value[A_WIFI], sizeof about.value[A_WIFI]);
    ip_address(about.value[A_IP], sizeof about.value[A_IP]);
    status_told_value("serial", about.value[A_SERIAL], sizeof about.value[A_SERIAL]);
}
static int about_count(void *ctx) {
    (void)ctx;
    return about.vamp ? V_ROWS : A_ROWS;
}
static void about_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    static const char *const titles[] = { "Model", "Firmware", 0, "Capacity", "Available", "Wi-Fi Address", "IP Address", "Serial Number" };
    static const char *const vamp[] = { 0,           "Firmware",          "Build",          "Songs",        "Capacity",
                                        "Available", "Internal Capacity", "Internal Available", "Wi-Fi Address", "IP Address", "Serial Number" };
    out->title = about.vamp ? (!i ? about.product : vamp[i]) : i == A_PRODUCT ? about.product : titles[i];
    out->value = about.value[i];
}
static void about_chosen(void *ctx, int i) { (void)ctx, (void)i; }
void about_push(void) {
    about_read();
    ui_source src = { .count = about_count, .row = about_row, .chosen = about_chosen, .name = "about" };
    ui_push(&list_page, &src);
}

/* ---- General: today's Vamp's About and demo's page; Vamp OS's, today's rows (patch/nav/rows_settings.c sysset_order,
 * then power_rows' Restart, Shut Down and Reset Settings, docs/ipod.md#settings) but Software Update, each a page of
 * q2ui's where VampOS has the words for it and else a toast ---- */
#define NOT_YET "Not on VampOS yet" /* ui/main.c ui_demo_page's */
enum { G_ABOUT, G_UPDATE, G_STORAGE, G_USB, G_DATETIME, G_KEYBOARD, G_APPS, G_NETWORK, G_RESTART, G_SHUTDOWN, G_RESET, G_ROWS };
static int power_asked; /* G_RESTART or G_SHUTDOWN: the one on the card */
static void power_answered(int n) {
    if (n != 2) return; /* Cancel, Return, the screen off or the timeout: nothing */
    if (api_sys_send(power_asked == G_RESTART ? "reboot" : "power off")) notice_toast(NOT_YET);
}
/* Restart's or Shut Down's Centre: today's question, or the toast where Q2SYS/1 has not the word */
static void power_ask(int row) {
    static const char *const restart[] = { "Cancel", "Restart" }, *const off[] = { "Cancel", "Shut Down" };
    if (!api_sys_has(row == G_RESTART ? "reboot" : "power-off")) {
        notice_toast(NOT_YET);
        return;
    }
    power_asked = row;
    notice_ask_unnamed(row == G_RESTART ? "Restart?" : "Shut Down?", "", row == G_RESTART ? restart : off, 2, 0, -1,
                       power_answered);
}
static int count(void *ctx) {
    (void)ctx;
    return api_vamp ? G_ROWS - 1 : 3;
}
/* Vamp OS's row i: today's but Software Update, which no VampOS service serves (its docs/platform has no update word) */
static int vamp_row(int i) { return i >= G_UPDATE ? i + 1 : i; }
static void row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    static const char *const titles[] = { "About",    "Software Update", "Storage", "USB",     "Date & Time", "Keyboard",
                                          "App Store", "Network",        "Restart", "Shut Down", "Reset Settings" };
    if (!api_vamp) { /* today's Vamp: About, q2ui's own Keyboard (page_keyboard.c), and demo's page for the rest */
        out->title = i == 2 ? "More General Settings" : i ? "Keyboard" : "About", out->flags = ROW_CHEVRON;
        return;
    }
    /* Reset Settings in Negative as today's destructive row (power_rows); selected, the danger card's gray */
    i = vamp_row(i);
    out->title = titles[i], out->flags = i == G_RESET ? ROW_DANGER : ROW_CHEVRON;
}
static void chosen(void *ctx, int i) {
    (void)ctx;
    if (!api_vamp) {
        if (i == 2)
            ui_demo_page("systemset/sysset_page");
        else if (i)
            keyboard_push();
        else
            about_push();
        return;
    }
    i = vamp_row(i);
    if (i == G_ABOUT)
        about_push();
    else if (i == G_DATETIME)
        datetime_push();
    else if (i == G_KEYBOARD)
        keyboard_push();
    else if (i == G_RESET)
        reset_push();
    else if (i == G_NETWORK)
        network_push();
    else if (i == G_USB)
        usb_push();
    else if (i == G_STORAGE)
        storage_push();
    else if (i == G_RESTART || i == G_SHUTDOWN)
        power_ask(i);
    else
        notice_toast(NOT_YET);
}
void general_push(void) {
    ui_source src = { .count = count, .row = row, .chosen = chosen, .name = "general" };
    ui_push(&list_page, &src);
}
