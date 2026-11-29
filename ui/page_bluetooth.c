/* Settings > Bluetooth, q2ui's own (docs/ui-rewrite.md, step 4): the switch, standing as demo says
 * (bton= in its status file, patch/control_center.c q2ui_cc_state) and set through demo down
 * q2ui's own pipe ("set bt 0|1", q2ui_cc_set: stock's switchBluetooth, as demo's own switch row
 * calls it; one while the stack is starting demo keeps and does once it is up, the row showing
 * the flip till then). Off, the switch is the page, as on demo's. On, the devices demo lists in
 * their own file (--bt-devices, patch/bt_ui.c bt_q2ui_devices: a line each, "PAIRED STATE MAC
 * NAME"), as demo's page has them: My Devices, the paired ones with their state after the name,
 * each leading with the Bluetooth rune (demo's list says no kind) and opening its own page
 * (Connect or Disconnect, Forget This Device, under the head dev_draw draws); Other Devices, the
 * ones a scan heard, Centre pairing and connecting one ("btlink MAC" down the pipe, stock's own row click
 * in demo). The page asks demo to scan as it opens and as Bluetooth comes on ("btscan"). Then
 * Guest Play while its service is there (Q2GUEST/1 has said a status line), its value Off, Ask or
 * Trusted, opening its settings (ui/guest_set.c); Quality and Bluetooth Headset Volume Control,
 * which open demo's pages, and More Bluetooth Settings, demo's page itself (the name, Resume on
 * Connect, Link Volume, Rename).
 *
 * On VampOS (api_vamp) the page is Q2BT/1's (docs/platform/bt.md, ui/api.c bt_api_line), as today's payload has it
 * (patch/bt_ui.c, patch/bt_detail.c, patch/bt_name.c): the switch sends `power on|off`; Name, the adapter's alias=,
 * follows it, and opens a text entry (entry_open, as Guest Play's Name) to send `alias NAME`; the devices are
 * `devices`' lines, asked again at each change of the status line and after each pair, connect, disconnect and forget,
 * a watch's `device` line for one that changed (a rename, its battery) taken over its row, a scan's `found` lines added
 * to Other Devices as they come, and a device connecting is the status line's device while its state is connecting.
 * The page asks for a `scan` as Bluetooth comes on; a found device's row sends `pair ADDR`. Each device row leads with
 * its kind's glyph (kind_glyph, from kind=). A paired device's page has the payload's head (dev_draw: "Q2 → name" and
 * the codec line) over the payload's rows: Battery (connected, when the headset sends one), Connect or Disconnect
 * (`connect ADDR`, `disconnect ADDR`), Volume Limit (an inline slider, 0 to No Limit, `limit ADDR N`), Volume Curve
 * (Even or Gentle, its picker, `curve ADDR even|gentle`), both read from the device's line (limit=, curve=), Rename (the
 * strip, `rename ADDR NAME`) and Forget This Device (ROW_DANGER: Negative, the gray platter when selected; at the
 * card's Forget Device the limit and curve set back, then `forget ADDR`). A name is held to today's rule before it is
 * sent (bt_name_valid) and the service's err is its toast. Guest Play follows the devices, then Relay to Computer
 * (`relay on|off`, its switch the status line's relay=; no question first, as the payload's switch asks none, though
 * the switch restarts the Bluetooth audio daemon and a connected headset's sound drops until it reconnects).
 *
 * A Q2BT/1 whose caps lack those later words (alias, rename, relay, limit, curve) is served as before them: Name and
 * Rename show the name grayed; Relay to Computer shows config.ini's [Q2POD] BTRELAY and Centre says it can't be
 * changed here; the Volume Limit and Volume Curve are today's file's, bt_limits_file (patch/bt_vol_limit.c's form,
 * docs/playd.md#bluetooth-volume-limit): one "AA:BB:CC:DD:EE:FF 60" line a device with a limit and one
 * "AA:BB:CC:DD:EE:FF gentle" a device with Gentle, which q2playd and q2btd read; this page rewrites its device's lines,
 * keeps every other line, and drops the device's at a Forget. With the words the page opens no such file.
 *
 * ponytail: Quality, Headset Volume and demo's More Bluetooth Settings are demo's pages, not on VampOS; Quality could
 * be built on Q2BT/1's `codec`. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "q2ui.h"

#define DEVS_MAX 32 /* demo's file holds what fits 2 KB (patch/q2ui_gate.c Q2UI_WIFI_ROOM) */

const char *bt_devices_file = "/tmp/q2ui.bt";
const char *bt_limits_file = "/mnt/data/q2-btvollimit"; /* today's Volume Limits and Curves (--bt-limits), for a
                                                        * Q2BT/1 without `limit` and `curve` */

#define LIMIT_NONE 100 /* a Volume Limit of No Limit */
struct dev {
    char mac[18], name[65], kind[12]; /* kind: Q2BT/1's kind=, "" when not said (demo's list) */
    int paired, state, battery; /* state 0 not connected, 1 connecting, 2 connected; battery -1 not said */
    int limit, gentle;          /* Q2BT/1's limit= (LIMIT_NONE when not said) and curve= (1 gentle) */
};
static struct dev devs[DEVS_MAX], next[DEVS_MAX]; /* next: `devices`' lines as they come, devs at their end */
static int n_devs, n_paired, n_next, scanning, want = -1; /* want: a flip made here, until demo or Q2BT/1 has it */
static int asking, again;   /* a `devices` asked and not ended; another wanted after it */
static char status_key[64]; /* the status line's power, state and device, last seen: a change asks for the devices */
static int was_on = -1; /* the switch as last seen, to scan as Bluetooth comes on */
static char picked[18]; /* the device whose own page is open */

static void changed(void);

/* Q2BT/1's last status line's field */
static const char *told(const char *key, char *out, size_t room) {
    if (!api_field(api_bt_status(), key, out, room)) *out = 0;
    return out;
}
/* each device's state by Q2BT/1: connected by its own line, connecting while the status line says so of it */
static void vamp_states(void) {
    char state[16], dev[18];
    told("state", state, sizeof state), told("device", dev, sizeof dev);
    scanning = !strcmp(state, "scanning");
    for (int k = 0; k < n_devs; ++k)
        if (devs[k].state != 2) devs[k].state = !strcmp(state, "connecting") && !strcasecmp(dev, devs[k].mac);
}
static void ask_devices(void) {
    if (asking)
        again = 1;
    else if (!api_bt_send("devices"))
        asking = 1, n_next = 0;
}
/* a `devices` or `found` line into d; 0 when it names no address */
static int dev_line(const char *line, struct dev *d) {
    char v[12];
    if (!api_field(line, "addr", d->mac, sizeof d->mac) || strlen(d->mac) != 17) return 0;
    if (!api_field(line, "name", d->name, sizeof d->name) || !*d->name) snprintf(d->name, sizeof d->name, "%s", d->mac);
    if (!api_field(line, "kind", d->kind, sizeof d->kind)) *d->kind = 0;
    d->paired = api_field(line, "paired", v, sizeof v) && atoi(v) == 1;
    d->state = api_field(line, "connected", v, sizeof v) && atoi(v) == 1 ? 2 : 0;
    d->battery = api_field(line, "battery", v, sizeof v) ? atoi(v) : -1;
    d->limit = api_field(line, "limit", v, sizeof v) ? atoi(v) : LIMIT_NONE;
    d->limit = d->limit < 0 ? 0 : d->limit > LIMIT_NONE ? LIMIT_NONE : d->limit;
    d->gentle = api_field(line, "curve", v, sizeof v) && !strcmp(v, "gentle");
    return 1;
}
/* the service's own words for the names, the relay and the limits (the file's comment: without them, as before) */
static int names_said(void) { return api_bt_has("alias") && api_bt_has("rename"); }
static int relay_said(void) { return api_bt_has("relay"); }
static int limits_said(void) { return api_bt_has("limit") && api_bt_has("curve"); }
static int relay_want = -1; /* a flip of Relay to Computer sent, until the status line has it */
static void limits_back(void);
/* a name's answer: Renamed, or the service's err as a toast */
static void name_answer(const char *line) {
    notice_toast(!strcmp(line, "ok") ? "Renamed" : !strcmp(line, "err name") ? "Can't use that name" : "Can't rename it now");
}
static void hold_selection(void);
void bt_api_line(char kind, const char *line) {
    if (kind != 'd') hold_selection();
    if (kind == 's') {
        char key[64], power[4], state[16], dev[18];
        if (!*line) n_devs = n_paired = asking = again = 0, *status_key = 0; /* the service gone */
        snprintf(key, sizeof key, "%s %s %s", told("power", power, sizeof power), told("state", state, sizeof state),
                 told("device", dev, sizeof dev));
        if (*line && strcmp(key, status_key)) snprintf(status_key, sizeof status_key, "%s", key), ask_devices();
    } else if (kind == 'd') { /* a device a watch also told meanwhile is one row, its later line */
        struct dev d;
        int k = 0;
        if (!dev_line(line, &d)) return;
        while (k < n_next && strcasecmp(next[k].mac, d.mac)) ++k;
        if (k < DEVS_MAX) next[k] = d, n_next += k == n_next;
        return;
    } else if (kind == 'u') { /* a watch's: the device's row, or the list again when it is new or its pairing changed */
        struct dev d;
        int k = 0;
        if (!dev_line(line, &d)) return;
        while (k < n_devs && strcasecmp(devs[k].mac, d.mac)) ++k;
        if (k < n_devs && devs[k].paired == d.paired)
            devs[k] = d;
        else
            ask_devices();
    } else if (kind == 'e') { /* the list whole: the paired ones first, each part in Q2BT/1's order */
        n_devs = n_paired = 0;
        for (int pass = 1; pass >= 0; --pass)
            for (int k = 0; k < n_next; ++k)
                if (next[k].paired == pass) devs[n_devs++] = next[k], n_paired += pass;
        asking = 0;
        if (again) again = 0, ask_devices();
    } else if (kind == 'f') { /* a scan heard it: an Other Device till the next list */
        struct dev d;
        if (n_devs == DEVS_MAX || !dev_line(line, &d)) return;
        for (int k = 0; k < n_devs; ++k)
            if (!strcasecmp(d.mac, devs[k].mac)) return;
        d.paired = 0, devs[n_devs++] = d;
    } else if (kind == 'w') {
        if (strcmp(line, "ok")) want = -1; /* refused: the switch as Q2BT/1 says */
    } else if (kind == 'p' || kind == 'c' || kind == 'x' || kind == 'g') {
        if (kind == 'g' && !strcmp(line, "ok")) notice_toast("Device Forgotten"); /* the payload's (bt_detail.c bt_forget) */
        else if (kind == 'p' && strcmp(line, "ok")) notice_toast("Couldn't Pair");
        else if (kind == 'c' && strcmp(line, "ok")) notice_toast("Couldn't Connect");
        ask_devices();
    } else if (kind == 'a' || kind == 'r')
        name_answer(line);
    else if (kind == 'y') {
        if (strcmp(line, "ok")) relay_want = -1, notice_toast("Couldn't Change"); /* the switch as the status line says */
    } else if (kind == 'l' || kind == 'v') {
        if (strcmp(line, "ok")) limits_back(), notice_toast("Couldn't Change");
    } else
        return;
    vamp_states();
    changed();
}

static int on(void) {
    char v[8];
    int now = status_told_value("bton", v, sizeof v) && atoi(v) == 1;
    if (want >= 0 && want == now) want = -1;
    return want >= 0 ? want : now;
}

/* demo's file read again: its "scan N" line, then a device a line, the paired ones first (the
 * name's \\ and \n undone) */
static void read_devices(void) {
    char line[200];
    if (api_vamp) return; /* Q2BT/1's lines fill the list (bt_api_line) */
    FILE *f = fopen(bt_devices_file, "r");
    n_devs = n_paired = scanning = 0;
    while (f && fgets(line, sizeof line, f)) {
        int paired, state, at = 0;
        struct dev *d = &devs[n_devs];
        if (sscanf(line, "scan %d", &scanning) == 1) continue;
        if (n_devs == DEVS_MAX || sscanf(line, "%d %d %17s %n", &paired, &state, d->mac, &at) < 3 ||
            !at)
            continue;
        unsigned k = 0;
        for (const char *s = line + at; *s && *s != '\n' && k < sizeof d->name - 1; ++s)
            d->name[k++] = *s == '\\' && s[1] ? (*++s == 'n' ? '\n' : *s) : *s;
        d->name[k] = 0;
        d->paired = paired, d->state = state, *d->kind = 0;
        n_paired += paired != 0;
        ++n_devs;
    }
    if (f) fclose(f);
}

/* The rows while on: the switch (on VampOS, then Name); My Devices and the paired ones; Other
 * Devices and the found ones (or one grey row saying why there are none); Guest Play (with its
 * service), then Quality, Headset Volume and demo's page, or on VampOS Relay to Computer. Off, the
 * switch (and on VampOS Name). */
enum { R_SWITCH, R_NAME }; /* R_NAME: VampOS's */
/* Relay to Computer's caption. A headset paired while the relay is on is not the one reconnected at startup: today's
 * payload holds the saved link at what it was as the relay came on (patch/bt_relay.c), and VampOS's q2btd holds the
 * device it pages at the start the same way (Relay to Computer in docs/btd.md on feat/vamp-os-btverbs). */
#define RELAY_CAPTION                                                                              \
    "Lets a computer receive the Q2's sound. A headset you pair while this is on won't reconnect " \
    "at startup until you turn this off and connect it again."
/* A device row's leading glyph by its kind (tools/art.py BT_ROW_GLYPHS, oled_btdev_<stem>_w.png), as the payload chooses
 * it from the device's Class (patch/bt_ui.c bt_kind): headphones and headsets the headphones, a car, a speaker, a
 * phone, anything else (a computer, another audio device, a kind not said) the Bluetooth rune. */
static const image_t *kind_glyph(const char *kind) {
    static const char *const kinds[][2] = { { "headphones", "btdev_headphones" }, { "headset", "btdev_headphones" },
                                            { "car", "btdev_car" },               { "speaker", "btdev_speaker" },
                                            { "phone", "btdev_phone" } };
    for (unsigned k = 0; k < sizeof kinds / sizeof kinds[0]; ++k)
        if (!strcmp(kind, kinds[k][0])) return icon(kinds[k][1]);
    return icon("btdev_bt");
}
static int r_mine(void) { return api_vamp ? 2 : 1; }
static int others(void) { return n_devs - n_paired ? n_devs - n_paired : 1; }
static int other_head(void) { return r_mine() + 1 + n_paired; }
static int tail(void) { return other_head() + 1 + others(); }
static int guest_row(void) { return *api_guest_status() != 0; } /* Guest Play's row, first in the tail */
static const char *const tails[] = { "Quality", "Bluetooth Headset Volume Control",
                                     "More Bluetooth Settings" };
static const char *const tail_pages[] = { "systemset/btquality_page", "systemset/btadjustvol_page",
                                          "systemset/bluetooth_page" };
static int tails_n(void) { return api_vamp ? 1 : 3; } /* VampOS: Relay to Computer alone */
/* Relay to Computer: a flip sent and not yet told, else the status line's relay=, else config.ini's [Q2POD] BTRELAY
 * (a Q2BT/1 without the word) */
static int relay_on(void) {
    char v[4];
    if (!api_field(api_bt_status(), "relay", v, sizeof v)) return config_int("Q2POD", "BTRELAY", 0) == 1;
    if (relay_want >= 0 && relay_want == atoi(v)) relay_want = -1;
    return relay_want >= 0 ? relay_want : atoi(v) == 1;
}
static int count(void *ctx) {
    (void)ctx;
    return on() ? tail() + guest_row() + tails_n() : r_mine();
}
static void row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    static const char *const states[] = { "Not Connected", "Connecting\xe2\x80\xa6", "Connected" };
    static char alias[65];
    int other = i - other_head() - 1;
    if (i == R_SWITCH)
        out->title = "Bluetooth", out->flags = ROW_SWITCH | (on() ? ROW_ON : 0);
    else if (api_vamp && i == R_NAME)
        out->title = "Name", out->value = api_bt_alias(alias, sizeof alias), out->flags = names_said() ? 0 : ROW_GREY;
    else if (i == r_mine())
        out->title = "My Devices", out->flags = ROW_HEADER;
    else if (i < other_head()) {
        const struct dev *d = &devs[i - r_mine() - 1];
        out->title = d->name, out->value = states[d->state >= 0 && d->state <= 2 ? d->state : 0];
        out->icon = kind_glyph(d->kind), out->flags = ROW_CHEVRON;
    } else if (i == other_head())
        out->title = "Other Devices", out->flags = ROW_HEADER;
    else if (other < others() && n_devs == n_paired)
        out->title = scanning ? "Searching\xe2\x80\xa6" : "No Devices", out->flags = ROW_GREY;
    else if (other < others()) {
        const struct dev *d = &devs[n_paired + other];
        out->title = d->name, out->value = d->state == 1 ? states[1] : 0, out->icon = kind_glyph(d->kind);
    } else if (i == tail() && guest_row())
        out->title = "Guest Play", out->value = guest_set_value(), out->flags = ROW_CHEVRON;
    else if (api_vamp)
        out->title = "Relay to Computer", out->caption = RELAY_CAPTION, out->flags = ROW_SWITCH | (relay_on() ? ROW_ON : 0);
    else
        out->title = tails[i - tail() - guest_row()], out->flags = ROW_CHEVRON;
}

/* A paired device's own page: Connect or Disconnect, then Forget This Device, which asks first on the
 * confirmation card (as demo's bt_detail.c forget_ask: destructive, on Cancel) and forgets only at Forget
 * Device. With demo, Connect or Disconnect acts and comes back, and so does a Forget. On VampOS the
 * payload's rows: Battery while connected (when the headset says it), Connect or Disconnect, which stays
 * on the page, Volume Limit, Volume Curve, Rename (grayed without the service's word) and Forget This Device. */
static const struct dev *picked_dev(void) {
    for (int k = 0; k < n_devs; ++k)
        if (!strcmp(devs[k].mac, picked)) return &devs[k];
    return 0;
}
enum { D_BATTERY, D_LINK, D_LIMIT, D_CURVE, D_RENAME, D_FORGET };
static int dev_rows(int *rows) {
    const struct dev *d = picked_dev();
    int n = 0;
    if (!d) return 0;
    if (api_vamp && d->state == 2 && d->battery >= 0) rows[n++] = D_BATTERY;
    rows[n++] = D_LINK;
    if (api_vamp) rows[n++] = D_LIMIT, rows[n++] = D_CURVE, rows[n++] = D_RENAME;
    rows[n++] = D_FORGET;
    return n;
}
static int dev_kind(int i) {
    int rows[6], n = dev_rows(rows);
    return i >= 0 && i < n ? rows[i] : -1;
}

/* The picked device's Volume Limit (0 to 99, LIMIT_NONE for No Limit) and Volume Curve (1 Gentle), read as its page
 * opens from its device line (limit=, curve=) or, from a service without those words, bt_limits_file, and kept here,
 * so a draw reads no file. */
static int limit = LIMIT_NONE, gentle;
static void limits_read(void) {
    char line[64];
    const struct dev *d = picked_dev();
    if (limits_said()) {
        limit = d ? d->limit : LIMIT_NONE, gentle = d && d->gentle;
        return;
    }
    FILE *f = fopen(bt_limits_file, "r");
    limit = LIMIT_NONE, gentle = 0;
    while (f && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        if (strlen(line) < 19 || line[17] != ' ' || strncasecmp(line, picked, 17)) continue;
        const char *v = line + 18;
        if (!strcmp(v, "gentle"))
            gentle = 1;
        else if (strspn(v, "0123456789") == strlen(v) && strlen(v) <= 3 && atoi(v) < LIMIT_NONE)
            limit = atoi(v);
    }
    if (f) fclose(f);
}
/* mac's lines in bt_limits_file made what lim and curve say (none for No Limit and Even), every other line kept as it
 * was; written whole under another name and renamed over it, as bt_vol_limit.c does. 0 written. */
static int limits_write(const char *mac, int lim, int curve) {
    char tmp[300], line[64], *text = calloc(1, 8192);
    size_t len = 0;
    if (!text) return -1;
    FILE *f = fopen(bt_limits_file, "r");
    while (f && fgets(line, sizeof line, f) && len + sizeof line < 8000) {
        int mine = strlen(line) > 18 && line[17] == ' ' && !strncasecmp(line, mac, 17);
        if (!mine) len += (size_t)snprintf(text + len, 8192 - len, "%s%s", line, strchr(line, '\n') ? "" : "\n");
    }
    if (f) fclose(f);
    if (lim < LIMIT_NONE) len += (size_t)snprintf(text + len, 8192 - len, "%s %d\n", mac, lim);
    if (curve) len += (size_t)snprintf(text + len, 8192 - len, "%s gentle\n", mac);
    snprintf(tmp, sizeof tmp, "%s.tmp", bt_limits_file);
    f = fopen(tmp, "w");
    int bad = !f || fwrite(text, 1, len, f) != len;
    if (f) bad |= fclose(f) != 0;
    free(text);
    return bad || rename(tmp, bt_limits_file) ? -1 : 0;
}

static int dev_count(void *ctx) {
    (void)ctx;
    int rows[6];
    return dev_rows(rows);
}
static void dev_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    static char battery[8], lim[12];
    const struct dev *d = picked_dev();
    switch (dev_kind(i)) {
    case D_BATTERY:
        snprintf(battery, sizeof battery, "%d%%", d->battery > 100 ? 100 : d->battery);
        out->title = "Battery", out->value = battery;
        break;
    case D_LINK: out->title = d && d->state ? "Disconnect" : "Connect"; break;
    case D_LIMIT:
        if (limit >= LIMIT_NONE)
            snprintf(lim, sizeof lim, "No Limit");
        else
            snprintf(lim, sizeof lim, "%d", limit);
        out->title = "Volume Limit", out->value = lim, out->level = (float)limit / LIMIT_NONE, out->flags = ROW_SLIDER;
        break;
    case D_CURVE: out->title = "Volume Curve", out->value = gentle ? "Gentle" : "Even", out->flags = ROW_CHEVRON; break;
    case D_RENAME: out->title = "Rename", out->value = d ? d->name : "", out->flags = names_said() ? 0 : ROW_GREY; break;
    case D_FORGET: out->title = "Forget This Device", out->flags = ROW_DANGER; break;
    }
}
/* the device's limit and curve to the service (`limit ADDR N`, `curve ADDR even|gentle`) or, without those words, into
 * today's file; 0 sent or written */
static int limits_put(const char *mac, int lim, int curve, int was_lim, int was_curve) {
    char verb[48];
    if (!limits_said()) return limits_write(mac, lim, curve);
    if (lim != was_lim && (snprintf(verb, sizeof verb, "limit %s %d", mac, lim), api_bt_send(verb))) return -1;
    if (curve != was_curve && (snprintf(verb, sizeof verb, "curve %s %s", mac, curve ? "gentle" : "even"), api_bt_send(verb)))
        return -1;
    return 0;
}
/* a limit or curve the service turned away: the page back to the device's line */
static void limits_back(void) {
    const struct dev *d = picked_dev();
    if (!d || !limits_said()) return;
    limit = d->limit, gentle = d->gentle;
    list_rows_changed();
}
/* the Volume Limit's slider turned: a step a tick, 0 to No Limit, sent at each step so q2playd pulls the volume down
 * to it at once (docs/playd.md#bluetooth-volume-limit), as the payload's slider page does */
static void dev_adjust(void *ctx, int i, int steps) {
    (void)ctx;
    if (dev_kind(i) != D_LIMIT) return;
    int v = limit + steps;
    v = v < 0 ? 0 : v > LIMIT_NONE ? LIMIT_NONE : v;
    if (v == limit || limits_put(picked, v, gentle, limit, gentle)) return;
    limit = v;
    list_rows_changed();
    ui_mark_all();
}
static char forgetting[18]; /* the device the card asks about: the page may have moved on by the answer */
static void forget_answered(int n) {
    if (n != 2) return; /* Cancel, Return, the screen off or the timeout: nothing is forgotten */
    if (api_vamp) {
        char verb[40];
        const struct dev *d = 0;
        for (int k = 0; k < n_devs; ++k)
            if (!strcmp(devs[k].mac, forgetting)) d = &devs[k];
        /* its limit and curve go with it (bt_vol_limit.c btlim_forget), set back while the service still knows it */
        if (limits_said())
            limits_put(forgetting, LIMIT_NONE, 0, d ? d->limit : -1, d ? d->gentle : -1);
        else
            limits_write(forgetting, LIMIT_NONE, 0);
        snprintf(verb, sizeof verb, "forget %s", forgetting);
        api_bt_send(verb);
    } else
        player_line("btforget", forgetting);
    if (!strcmp(picked, forgetting)) ui_pop();
}
static void curve_push(void);
/* ---- Name and Rename typed (ui/entry.c), as the payload's (patch/bt_name.c bt_name_done,
 * patch/bt_detail.c renamed): the edge spaces gone, then today's rule, then the verb; its answer is the toast ---- */
static const char *name_sent(const char *text, const char *head) {
    char name[BT_NAME_CHARS + 1], enc[3 * BT_NAME_CHARS + 1], verb[3 * BT_NAME_CHARS + 32];
    size_t a = 0, b = strlen(text);
    while (text[a] == ' ') ++a;
    while (b > a && text[b - 1] == ' ') --b;
    snprintf(name, sizeof name, "%.*s", (int)(b - a), text + a);
    if (!*name) return "Name can't be empty";
    if (bt_name_refusal(name)) return bt_name_refusal(name);
    api_pct(name, enc, sizeof enc);
    snprintf(verb, sizeof verb, "%s %s", head, enc);
    return api_bt_send(verb) ? "Can't rename it now" : 0;
}
static const char *alias_done(const char *text) { return name_sent(text, "alias"); }
static char renaming[18]; /* the device the entry renames */
static const char *rename_done(const char *text) {
    char head[32];
    snprintf(head, sizeof head, "rename %s", renaming);
    return name_sent(text, head);
}
/* the entry over the row the wheel is on: the Q2's name, phones' and cars' name for it, or the picked device's */
static void name_edit(int device) {
    char text[sizeof devs[0].name];
    const struct dev *d = picked_dev();
    entry_opts o = { .mode = ENTRY_NAME, .ret = ENTRY_SAVE, .max = BT_NAME_CHARS, .label = "Name", .note = "Phones and cars see this name",
                     .done = alias_done };
    if (device) {
        if (!d) return;
        o.label = "Rename", o.note = "Shows on this Q2", o.done = rename_done;
        snprintf(renaming, sizeof renaming, "%s", d->mac);
        snprintf(text, sizeof text, "%s", d->name);
    } else
        api_bt_alias(text, sizeof text);
    o.text = text;
    o.row_y = list_selected_y(list_page_list(ui_top()), &o.row_h);
    entry_open(&o);
}
static void dev_chosen(void *ctx, int i) {
    (void)ctx;
    const struct dev *d = picked_dev();
    char verb[40];
    switch (dev_kind(i)) {
    case D_LINK:
        if (!api_vamp) {
            player_line("btlink", picked);
            ui_pop();
            return;
        }
        snprintf(verb, sizeof verb, "%s %s", d && d->state ? "disconnect" : "connect", picked);
        api_bt_send(verb);
        return;
    case D_CURVE: curve_push(); return;
    case D_RENAME:
        if (names_said()) name_edit(1);
        return;
    case D_FORGET: break;
    default: return;
    }
    static const char *const rows[] = { "Cancel", "Forget Device" };
    char title[48];
    snprintf(title, sizeof title, "Forget %.30s?", d && *d->name ? d->name : "This Device");
    snprintf(forgetting, sizeof forgetting, "%s", picked);
    notice_ask_local(title, "You'll need to pair again to use it.", rows, 2, 0, 1, forget_answered);
}

/* The Volume Curve's picker (the payload's library_settings.c PICK_BT_CURVE): Even and Gentle, the device's checked;
 * a pick is saved at once and the page stays, as the payload's does. */
static int curve_count(void *ctx) { return (void)ctx, 2; }
static void curve_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    out->title = i ? "Gentle" : "Even", out->flags = i == gentle ? ROW_CHECK : 0;
}
static void curve_chosen(void *ctx, int i) {
    (void)ctx;
    if (i == gentle || limits_put(picked, limit, i, limit, gentle)) return;
    gentle = i;
    list_rows_changed();
    ui_mark_all();
}
/* The pages' traces for a script: the list's, then the Bluetooth page's Relay to Computer switch (relay=1 on), a device's
 * page's Volume Limit (limit=, 100 No Limit), Curve (gentle=1) and its head's codec line (head=, percent-encoded), and
 * the picker's checked row (checked=) */
static int bt_trace(void *st, char *out, size_t room) {
    (void)st;
    int n = list_trace(out, room);
    return n + snprintf(out + n, n < (int)room ? room - (size_t)n : 0, " relay=%d", relay_on());
}
static const char *codec_words(char *out, size_t room);
static int dev_trace(void *st, char *out, size_t room) {
    (void)st;
    char codec[64], head[3 * sizeof codec];
    int n = list_trace(out, room);
    api_pct(codec_words(codec, sizeof codec), head, sizeof head);
    return n + snprintf(out + n, n < (int)room ? room - (size_t)n : 0, " limit=%d gentle=%d head=%s", limit, gentle, head);
}
static int curve_trace(void *st, char *out, size_t room) {
    (void)st;
    int n = list_trace(out, room);
    return n + snprintf(out + n, n < (int)room ? room - (size_t)n : 0, " checked=%d", gentle);
}
/* The device page's head, as the payload's (patch/bt_detail.c fill): under the status row the path the sound takes,
 * "Q2 → name" in 17 px Text Primary, and under it the codec line in 14 px Text Tertiary: "Not Connected" while the
 * device is not connected; connected, the codec Q2BT/1's status line gives for it (codec=, aptX-HD written aptX HD as
 * the payload writes it), then as the payload's bt_codec_line the rate (rate=, "48 kHz", "44.1 kHz") and the bit rate
 * where the service knows it (kbps=, none when 0), "aptX HD · 48 kHz · 576 kbps"; or no line when no codec is said
 * (demo's list says none), never a guessed one. The rows start under the head and run on to the screen's foot. */
#define HEAD_TOP 58                 /* where a list page's first row rests (ui/list.c LIST_TOP) */
#define HEAD_H 64                   /* the head above the rows (bt_detail.c BD_HEAD) */
#define HEAD_PATH_MID (HEAD_TOP + 21) /* the path's line: its 22 px box 10 px into the head (BD_PATH_Y) */
#define HEAD_CODEC_MID (HEAD_TOP + 47) /* the codec line's, 36 px in (BD_CODEC_Y) */
#define HEAD_TEXT_X 26              /* a row's title's x (ui/list.c TEXT_X and TEXT_MARGIN) */
#define HEAD_TEXT_W (SCREEN_W - 2 * 24)
#define DEV_LIST_END 282 /* whole rows end here, as on a list page (ui/list.c LIST_END) */
#define DEV_FOOT 311     /* ... and the rows past it fade out by the screen's foot (ui/list.c FOOT_END) */
static const char *codec_words(char *out, size_t room) {
    const struct dev *d = picked_dev();
    char dev[18], state[16];
    *out = 0;
    if (!d || d->state != 2) return snprintf(out, room, "Not Connected"), out;
    if (!api_vamp || strcmp(told("state", state, sizeof state), "connected") ||
        strcasecmp(told("device", dev, sizeof dev), d->mac))
        return out;
    told("codec", out, room);
    if (!*out) return out;
    for (char *c = out; *c; ++c)
        if (*c == '-') *c = ' ';
    char v[16];
    unsigned hz = (unsigned)atoi(told("rate", v, sizeof v)), kbps = (unsigned)atoi(told("kbps", v, sizeof v));
    size_t at = strlen(out);
    if (hz && at < room) {
        if (hz % 1000)
            at += (size_t)snprintf(out + at, room - at, " \xc2\xb7 %u.%u kHz", hz / 1000, hz % 1000 / 100);
        else
            at += (size_t)snprintf(out + at, room - at, " \xc2\xb7 %u kHz", hz / 1000);
    }
    if (kbps && at < room) snprintf(out + at, room - at, " \xc2\xb7 %u kbps", kbps);
    return out;
}
static void head_line(const char *s, int px, float mid, uint32_t rgb) {
    run_t run;
    if (!*s) return;
    run_make(&run, FACE_REGULAR, TYPE(px), s, HEAD_TEXT_W);
    run_draw(&run, HEAD_TEXT_X, mid - TYPE(px) / 2.0f, rgb, 256);
}
static void dev_draw(void *st, rect_t r) {
    const struct dev *d = picked_dev();
    char path[96], codec[64];
    rect_t head;
    list_page.draw(st, r);
    if (!rect_meet(r, (rect_t){ 0, 0, SCREEN_W, HEAD_TOP + HEAD_H }, &head)) return;
    clip_set(head);
    fill(head, tok(TOK_CANVAS));
    snprintf(path, sizeof path, "Q2 \xe2\x86\x92 %s", d ? d->name : "");
    head_line(path, 17, HEAD_PATH_MID, tok(TOK_PRIMARY));
    head_line(codec_words(codec, sizeof codec), 14, HEAD_CODEC_MID, tok(TOK_TERTIARY));
    clip_set(r);
}
static ui_page curve_page, dev_page;
static void curve_push(void) {
    if (!curve_page.step) curve_page = list_page, curve_page.name = "btcurve", curve_page.trace = curve_trace;
    ui_source src = { .count = curve_count, .row = curve_row, .chosen = curve_chosen, .name = "btcurve" };
    ui_push(&curve_page, &src);
    ui_select_top(gentle);
}
int bluetooth_curve_push(void) { return picked_dev() ? curve_push(), 1 : 0; }

/* a paired device's page; on VampOS opened on Connect or Disconnect, past Battery, as the payload's */
static void device_push(int k) {
    snprintf(picked, sizeof picked, "%s", devs[k].mac);
    limits_read();
    if (!dev_page.step) dev_page = list_page, dev_page.trace = dev_trace, dev_page.draw = dev_draw;
    ui_source src = { .count = dev_count, .row = dev_row, .chosen = dev_chosen, .adjust = dev_adjust,
                      .box = { 0, HEAD_TOP + HEAD_H, SCREEN_W, DEV_LIST_END - HEAD_TOP - HEAD_H }, .fade_to = DEV_FOOT };
    ui_push(&dev_page, &src);
    if (dev_kind(0) == D_BATTERY) ui_select_top(1);
}
/* the first paired device's page, the list read first when the Bluetooth page has not (a route, the engine's walk) */
int bluetooth_device_push(void) {
    if (!n_devs) read_devices();
    return n_paired ? device_push(0), 1 : 0;
}

static void chosen(void *ctx, int i) {
    (void)ctx;
    int other = i - other_head() - 1;
    if (i == R_SWITCH) {
        int next = !on();
        if (api_vamp ? api_bt_send(next ? "power on" : "power off") : player_set("bt", next)) return;
        want = next;
        list_rows_changed();
        ui_mark_all();
    } else if (api_vamp && i == R_NAME) {
        if (names_said()) name_edit(0);
    } else if (i > r_mine() && i < other_head())
        device_push(i - r_mine() - 1);
    else if (other >= 0 && other < others() && n_devs > n_paired && api_vamp) {
        char verb[40];
        snprintf(verb, sizeof verb, "pair %s", devs[n_paired + other].mac);
        api_bt_send(verb);
    } else if (other >= 0 && other < others() && n_devs > n_paired)
        player_line("btlink", devs[n_paired + other].mac);
    else if (i == tail() && guest_row())
        guest_set_push();
    else if (i >= tail() && api_vamp && relay_said()) {
        int next = !relay_on();
        if (api_bt_send(next ? "relay on" : "relay off")) return;
        relay_want = next;
        list_rows_changed();
        ui_mark_all();
    } else if (i >= tail() && api_vamp)
        notice_toast("Can't change this on VampOS yet"); /* a Q2BT/1 without `relay` (the file's comment) */
    else if (i >= tail())
        ui_demo_page(tail_pages[i - tail() - guest_row()]);
}

/* The row a device is on, -1 for none. */
static int row_of(const char *mac) {
    for (int k = 0; k < n_devs; ++k)
        if (!strcmp(devs[k].mac, mac))
            return k < n_paired ? r_mine() + 1 + k : other_head() + 1 + (k - n_paired);
    return -1;
}
/* The device the Bluetooth page's selection is on, before its list changes ("" none, or another page on top) */
static char kept[18];
static void hold_selection(void) {
    int sel = !strcmp(ui_top_name(), "bluetooth") ? list_last_selected() : -1;
    *kept = 0;
    for (int k = 0; sel >= 0 && k < n_devs; ++k)
        if (row_of(devs[k].mac) == sel) snprintf(kept, sizeof kept, "%s", devs[k].mac);
}
/* ... and the list changed: the selection stays on that device */
static void changed(void) {
    if (*kept && row_of(kept) >= 0) ui_select_top(row_of(kept));
    *kept = 0;
    list_rows_changed();
    ui_mark_all();
}
/* now.c's watch: demo's devices changed. */
void bt_devices_changed(void) {
    hold_selection();
    read_devices();
    changed();
}

/* The page's step: a scan asked for as Bluetooth comes on (the page opened on, or switched on). */
static void bt_step(void *st) {
    int now = on();
    if (now && was_on != 1 && api_vamp)
        api_bt_send("scan");
    else if (now && was_on != 1)
        player_line("btscan", 0);
    was_on = now;
    list_page.step(st);
}
static ui_page bt_page;
void bluetooth_push(void) {
    want = -1, was_on = -1, relay_want = -1;
    read_devices();
    if (!bt_page.step) bt_page = list_page, bt_page.name = "bluetooth", bt_page.step = bt_step, bt_page.trace = bt_trace;
    ui_source src = { .count = count, .row = row, .chosen = chosen, .name = "bluetooth" };
    ui_push(&bt_page, &src);
}
