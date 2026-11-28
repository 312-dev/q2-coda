/* The Bluetooth relay's hold on the saved device (docs/bt-relay.md#the-relay-as-a-feature).
 *
 * Stock writes the device the Q2 last connected into [SYSSET] BTLINKMAC, in config.ini and in
 * demo's copy (BR_LINK_MAC), and boot and Bluetooth on page it
 * (docs/internals.md#bluetooth-boot-reconnect). With the relay on ([Q2POD] BTRELAY=1) the Q2 connects to a computer as an A2DP
 * source, and stock saved that computer at every connection (measured nine times in one run), so the
 * owner's headphones stopped being the device the Q2 reconnects to. While the relay is on, the
 * saved device is held at what it was when the relay came on (or at the first poll of a boot with
 * the relay on): every BR_MS from the UI loop (system.c power_poll) a change is written back to both
 * copies and logged, an empty one too.
 *
 * ponytail: every change is written back, the owner's own headset's as well as the computer's: a
 * headset paired while the relay is on becomes the saved device only once it is off. Lifted by
 * telling the relay's computer apart (its Class of Device, which only the Bluetooth page fetches
 * today, bt_ui.c class_fetch).
 *
 * The setting is read once and then kept here; bt_relay_set is its only writer.
 *
 * The row, Relay to Computer, sits in the Bluetooth page's Audio section after Guest Play (bt_ui.c
 * bt_page), only in a build with Vamp's bluealsa (BR_OWN): the launcher (patch/bt_launch.sh) starts
 * that one in the A2DP source role alone while BTRELAY=1, which stock's cannot be. A switch ends
 * the main bluealsa and starts it again through bluealsa2 (BR_RESTART), as Guest Play's does.
 *
 * ponytail: Guest Play's sink daemon (-B sink), when it runs, is not started again, so until Guest
 * Play next starts it it is the other daemon than the one the ALSA plugins follow; lifted by
 * BR_RESTART ending it too and q2-guest starting it, as it does at Bluetooth on. */
#include "navigation.h"

int access(const char *, int);

#define BR_KEY "BTRELAY"
#define BR_MS 500
#define BR_LINK_MAC ((char *)0xa4c0d8) /* as bt_detail.c's BD_LINK_MAC */
#define BR_LINK_MAC_N 32
#define BR_OWN "/usr/lib/vamp-bluealsa/bluealsa"
#define BR_TITLE "Relay to Computer"
#define BR_CAPTION "Offers only the Q2's source role, so a computer can receive its sound"
/* The main bluealsa (no -B) ended and bluealsa2 run again, only while bluetoothd runs. Vamp's runs
 * under a bt-watch, which starts it again after any end but SIGKILL's: -9 for that one. */
#define BR_RESTART                                                                                 \
    "pidof bluetoothd >/dev/null || exit 0; R=; for p in $(pidof bluealsa); do "                   \
    "a=\"$(tr '\\0' ' ' </proc/$p/cmdline) \"; case \"$a\" in *' -B '*) continue;; esac; "         \
    "q=$(awk '{print $4}' /proc/$p/stat); "                                                        \
    "if [ \"$(cat /proc/$q/comm 2>/dev/null)\" = bt-watch ]; then kill -9 $p; else kill $p; fi; "    \
    "for i in 1 2 3 4 5; do kill -0 $p 2>/dev/null || break; sleep 1; done; R=1; done; "          \
    "[ \"$R\" ] && (/usr/bin/bluealsa2 &); exit 0"

static struct {
    unsigned at;
    int known, on; /* the setting, read once */
    int held;      /* keep holds the saved device */
    char keep[BR_LINK_MAC_N];
} br __attribute__((section(".scratch")));
static bt_job br_job __attribute__((section(".scratch")));

static int relay_on(void) {
    if (!br.known) br.on = config_value("Q2POD", BR_KEY, 2, 0), br.known = 1;
    return br.on;
}

static void hold_now(void) {
    memcpy(br.keep, BR_LINK_MAC, BR_LINK_MAC_N);
    br.keep[BR_LINK_MAC_N - 1] = 0;
    br.held = 1;
}

/* The relay switched (the Bluetooth page's row): saved, and the device saved now is the one held. */
void bt_relay_set(int on) {
    toolsWriteConfig("/mnt/data/config.ini", "Q2POD", BR_KEY, on ? "1" : "0");
    br.known = 1, br.on = on, br.held = 0;
    if (on) hold_now();
}

void bt_relay_poll(void) {
    unsigned now = time_now_ms();
    if (br.at && now - br.at < BR_MS) return;
    br.at = now;
    if (!relay_on()) {
        br.held = 0;
        return;
    }
    if (!br.held) {
        hold_now();
        return;
    }
    if (!strncmp(BR_LINK_MAC, br.keep, BR_LINK_MAC_N)) return;
    char was[BR_LINK_MAC_N], line[96];
    memcpy(was, BR_LINK_MAC, BR_LINK_MAC_N);
    was[BR_LINK_MAC_N - 1] = 0;
    tk_snprintf(line, sizeof line, "relay: saved device %s written back over %s", *br.keep ? br.keep : "-",
                *was ? was : "-");
    memcpy(BR_LINK_MAC, br.keep, BR_LINK_MAC_N);
    toolsWriteConfig("/mnt/data/config.ini", "SYSSET", "BTLINKMAC", br.keep);
    ulog('W', "bt", line);
}

/* The row's switch: the setting flipped and the main bluealsa started again in its new role. */
void bt_relay_toggle(void) {
    bt_relay_set(!relay_on());
    bt_shell(&br_job, BR_RESTART);
}

static int relay_click(void *label, void *event) {
    (void)event;
    bt_relay_toggle();
    list_toggle(label, BR_TITLE, relay_on());
    return 0;
}

/* Relay to Computer, added to the page's view: its item for bt_page to place, or 0 in a build
 * without Vamp's bluealsa. */
void *bt_relay_row(void *view) {
    if (access(BR_OWN, 1)) return 0;
    void *label = list_row(view, 0, 0, 0), *b = P(label, W_PARENT);
    widget_on(b, EVT_CLICK, relay_click, label);
    list_toggle(label, BR_TITLE, relay_on());
    caption_row(label, BR_CAPTION);
    return P(b, W_PARENT);
}
