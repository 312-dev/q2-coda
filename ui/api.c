/* Vamp OS's services, spoken to directly: Vamp API 1 (docs/platform/README.md on feat/vamp-os-base), a line protocol
 * on a Unix socket per service in /run/vamp. Chosen at the start (--api auto|demo, api_open): with auto, the services
 * when their folder is there (a Vamp OS boot), else demo's pipe, queue and files as before (ui/player.c, ui/now.c).
 *
 * Q2PLAY/1 (q2playd, play.sock) is spoken here. Its hello, `caps` and `now` are read at the start with a short wait,
 * so the first page and verb already know what plays and which words the service has; then `watch` goes out, and every `now` line that
 * comes back is what plays (api_now_overlay, ui/now.c). A song's stars and like come from `rating 0`, asked when the
 * song changes and after a like. A verb whose first word caps does not name (today `queue` and `mode`) still goes
 * down q2playd's FIFO (ui/player.c player_send), which q2playd serves on Vamp OS as demo's shim does today; so does
 * the now file's shuffle and repeat while `now` has no such fields. A word the service gains later is used at once.
 *
 * Q2SYS/1's Battery History (`battery history`'s rows and the watch's `history` lines) and In-Vehicle Mode's countdown
 * (`carmode off left=N`, `carmode cancelled`) go to ui/page_battery.c, `about`'s answer to General's About
 * (ui/page_general.c general_about) and to Storage (ui/page_storage.c storage_about), and a `reset`'s ok or err to Reset
 * Settings (ui/page_reset.c).
 * Q2SYS/1 (the battery's cable and the jacks), Q2BT/1 and Q2NET/1 (their `status`) are watched for the status row's
 * and Control Center's states, which demo and q2gate write to /tmp/q2ui.status: api_told composes the same text from
 * them and config.ini, by q2gate's rules, and ui/status.c reads it in that file's place. Q2BT/1's status also names the
 * Q2's own Bluetooth name (alias=, api_bt_alias), the name Guest Play's pages show when Guest Play has none. Q2BT/1's lines are
 * also Settings > Bluetooth's (ui/page_bluetooth.c bt_api_line): every status line, `devices`' device lines and their
 * closing ok (asked by the page at each change of the status line), a watch's device line for a device that changed, a
 * scan's `found` lines, and each other answer with the verb it answers. Q2SYS/1's `screen` and its
 * `screen on`/`screen off` events say whether the screen is dark (api_screen_dark, for ui/ui.c ui_dark): the Q2 has
 * no backlight device to read, q2sysd lights it through stock's PWM. Centre is the power key (116 on md-gpio-keys):
 * q2sysd lights a dark screen at its release and powers off at a 3 s hold, and leaves a lit press to q2ui; any other
 * key pressed dark is sent on as `screen on`, and Now Playing's screen off as `screen off` (api_screen).
 *
 * Q2GUEST/1 (q2-guest, guest.sock) is watched for Guest Play (ui/guest.c): its status lines, its events and the
 * Trusted Guests (`trusted`, asked again at `trusted changed`); a guest playing is the status row's Bluetooth slot.
 *
 * Q2NET/1's lines are also Settings > Wi-Fi's (ui/page_wifi.c): every status line, a scan's `ap` lines, the saved
 * networks' `network` lines and a watch's `join failed` handed on as they come (wifi_net_line), and each answer's ok or
 * err with what it answers (wifi_net_answer); a password's `add` and a `join` are waited for (api_net_ask), so an err is
 * the letter strip's toast or the join's.
 *
 * Q2RADIO/1 (q2tuner, radio.sock: docs/platform/radio.md on feat/vamp-os-base) is the Radio page's (ui/page_radio.c):
 * its status lines (an answer or a watch's), `stations`' station lines and their end, the `list` events, `seek`'s
 * `tuned` and `place`'s answer, each handed on as it comes (radio_said); its status also says whether Radio is Now
 * Playing for Home and Control Center (page_radio.c radio_owner). It is connected at the start and then only when the
 * page speaks to it, not every second as the status row's services are.
 *
 * Q2PKG/1 (q2pkgd, pkg.sock: docs/platform/packages.md on feat/vamp-os-base) is the card apps': Streaming's row asks
 * `start ID` (api_pkg_start) where its caps have no `front`, and a card app's page `front ID` as it opens, `stop ID` for
 * its Retry on a running app whose socket is gone, and `front -` as it closes (api_pkg_front, api_pkg_stop,
 * ui/page_app.c); each answer, `ok` or an err, goes to stream_started, app_fronted or app_stopped in the order the
 * commands went; one connection dropped with commands out answers each with "". Storage's `start ID` (api_pkg_wake,
 * ui/page_storage.c: the app woken to read what was written to its storage.out) is answered to nobody. It is connected at the start and again
 * whenever it is gone, as the other services are: with `uicaps` in its caps it is sent the words of the card-app rows
 * q2ui draws (app_uicaps, ui/page_app.c) at each connect, so a q2pkgd started again is told again, and with `watch` it
 * is watched: its `status ID running|stopped` lines go to app_status (ui/page_app.c) and its `front ID|-` lines are
 * read and dropped, between the answers to its commands.
 *
 * Q2LIB/1 (q2libd, lib.sock: docs/platform/library.md on feat/vamp-os-base) is watched here for the library's changes
 * alone: its hello and caps, then `watch`; a `changed library` or `changed catalogue` line has ui/lib.c read the
 * library again (lib_reload, docs/ui-rewrite.md#reading-it-again), and so does a connection made again after one
 * lost, as a write may have come between. A `scan state=...` line (a card scan starting or ending) goes to Storage's
 * Update Library (ui/page_storage.c storage_scan_line). The watch's lyrics lines are ui/lyrics.c's, on its own connections, and
 * passed over here; every other ask of Q2LIB/1 is ui/libask.c's, page_search.c's or lyrics.c's.
 *
 * A service that goes away (runsv restarts it) is connected to again at the next verb or the next change of the now
 * file, at most once a second. Everything runs in the loop's thread: the socket is ui_watch'd. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "q2ui.h"

const char *api_dir = "/run/vamp", *api_choice = "auto";
int api_vamp; /* 1: Vamp API 1's services, 0: demo's pipe and files */

typedef struct {
    const char *proto, *sock;
    int fd;
    char buf[2048];
    size_t len;
    char caps[512];  /* the caps line's words, each between spaces: " play toggle ... " */
    int outstanding; /* commands sent whose answer has not come (api_wait) */
    int now_wait;    /* of those, `now`s: the next now line answers one */
    uint64_t tried_us;
    void (*line)(char *line);
} service;

static void play_line(char *line), sys_line(char *line), bt_line(char *line), net_line(char *line), guest_line(char *line),
    radio_line(char *line), pkg_line(char *line), lib_line(char *line);
static void pkg_hello(void);
static service play = { .proto = "Q2PLAY/1", .sock = "play.sock", .fd = -1, .line = play_line },
               sys = { .proto = "Q2SYS/1", .sock = "sys.sock", .fd = -1, .line = sys_line },
               bt = { .proto = "Q2BT/1", .sock = "bt.sock", .fd = -1, .line = bt_line },
               net = { .proto = "Q2NET/1", .sock = "net.sock", .fd = -1, .line = net_line },
               guest = { .proto = "Q2GUEST/1", .sock = "guest.sock", .fd = -1, .line = guest_line },
               radio = { .proto = "Q2RADIO/1", .sock = "radio.sock", .fd = -1, .line = radio_line },
               pkg = { .proto = "Q2PKG/1", .sock = "pkg.sock", .fd = -1, .line = pkg_line },
               lib = { .proto = "Q2LIB/1", .sock = "lib.sock", .fd = -1, .line = lib_line };
static service *const services[] = { &play, &sys, &bt, &net, &guest, &radio, &pkg, &lib };
static int lib_was; /* Q2LIB/1 has been watched before: a connection made again reads the library again */
#define SERVICES (int)(sizeof services / sizeof *services)

/* the status lines the system, Bluetooth and network services last said (their `battery`, `jack` and `status`).
 * Q2BT/1's is kept whole, as long as a line read can be: a connected device's name and the adapter's alias=, last on
 * the line, are each up to BlueZ's 248 bytes, three times that percent-encoded, about 1,620 bytes in all. */
static char sys_usb[16] = "adb"; /* Q2SYS/1's USB mode: adb, storage, dac or car (api_sys_usb) */
static char sys_battery[240], sys_jack[64], bt_status[sizeof bt.buf], net_status[400];
static char guest_status[1600]; /* Q2GUEST/1's last status line: its 36 fields, a name or a QR text percent-encoded */
/* Q2GUEST/1's commands whose answers have not come, oldest first: 't' trusted (its guest lines, then ok), 's' status
 * (a status line), anything else one line (ok, err, caps); so an ok is known for trusted's end, and a status line
 * for an answer or a watch's */
static char guest_owed[32];
static int guest_owing;
static void guest_owe(char kind) {
    if (guest_owing < (int)sizeof guest_owed) guest_owed[guest_owing++] = kind;
}
static char guest_paid(void) {
    char head = guest_owing ? guest_owed[0] : 0;
    if (guest_owing) memmove(guest_owed, guest_owed + 1, (size_t)--guest_owing);
    return head;
}
/* Q2NET/1's commands whose answers have not come, oldest first, as guest_owed: 's' status, 'a' scan (its ap lines,
 * then ok), 'n' networks (its network lines, then ok), 'w' one api_net_ask waits for, anything else 'o'; net_paid_n
 * counts the answers come, so a waiter knows its own */
static char net_owed[32];
static int net_owing;
static unsigned net_paid_n, net_waited; /* net_waited: the answer's count api_net_ask waits for, 0 none */
static char net_answer[64];            /* ... and its line once come */
static void net_owe(char kind) {
    if (net_owing < (int)sizeof net_owed) net_owed[net_owing++] = kind;
}
static char net_paid(void) {
    char head = net_owing ? net_owed[0] : 0;
    if (net_owing) memmove(net_owed, net_owed + 1, (size_t)--net_owing), ++net_paid_n;
    return head;
}
/* whether a Q2NET/1 line answers a command (and so counts for api_wait): not a scan's or the saved networks' lines, nor
 * a watch's events */
static int net_answers(const char *line) {
    if (!strncmp(line, "status ", 7)) return net_owing && net_owed[0] == 's';
    return strncmp(line, "ap ", 3) && strncmp(line, "network ", 8) && strncmp(line, "radio ", 6) && strncmp(line, "time ", 5) &&
           strncmp(line, "join ", 5);
}
/* Q2BT/1's commands whose answers have not come, oldest first, as guest_owed, each by its kind (bt_kind): 's' status,
 * 'd' devices (its device lines, then ok), the page hearing every other verb's answer with its kind */
static char bt_owed[32];
static int bt_owing;
static void bt_owe(char kind) {
    if (bt_owing < (int)sizeof bt_owed) bt_owed[bt_owing++] = kind;
}
static char bt_paid(void) {
    char head = bt_owing ? bt_owed[0] : 0;
    if (bt_owing) memmove(bt_owed, bt_owed + 1, (size_t)--bt_owing);
    return head;
}
/* a Q2BT/1 command's kind by its first word: 's' status, 'd' devices, 'p' pair, 'c' connect, 'x' disconnect, 'g' forget,
 * 'w' power, 'n' scan, 'a' alias, 'r' rename, 'y' relay, 'l' limit, 'v' curve, 'o' any other */
static char bt_kind(const char *cmd) {
    static const char *const words[] = { "status", "devices", "pair",   "connect", "disconnect", "forget", "power",
                                         "scan",   "alias",   "rename", "relay",   "limit",      "curve" };
    static const char kinds[] = "sdpcxgwnarylv";
    size_t n = strcspn(cmd, " ");
    for (unsigned i = 0; i < sizeof words / sizeof *words; ++i)
        if (strlen(words[i]) == n && !strncmp(cmd, words[i], n)) return kinds[i];
    return 'o';
}
/* whether a Q2BT/1 line answers a command (and so counts for api_wait): not a device line of `devices` (its ok does),
 * nor a watch's events */
static int bt_answers(const char *line) {
    if (!strncmp(line, "status ", 7)) return bt_owing && bt_owed[0] == 's';
    return strncmp(line, "device ", 7) && strncmp(line, "found ", 6) && strncmp(line, "pair-request ", 13);
}
/* Q2SYS/1's commands answered `ok` or `err` whose answers have not come, oldest first: 'h' `battery history` (its row
 * lines, then ok), 'r' a `reset` (its ok or err to page_reset.c), 's' a `sleep SECONDS` or `sleep off` (its ok or err
 * to page_sleep.c), 'k' any other; a command answered by a line of its own (`battery`, `jack`, `screen` and the rest,
 * whose words a watch's events share) is not kept, so an ok is known for the history's end */
static char sys_owed[32];
static int sys_owing;
static void sys_owe(const char *cmd) {
    static const char *const valued[] = { "battery", "jack", "screen", "usb", "heat", "time", "find state", "caps", "about", "sleep" };
    for (unsigned i = 0; i < sizeof valued / sizeof *valued; ++i)
        if (!strcmp(cmd, valued[i])) return;
    if (sys_owing < (int)sizeof sys_owed)
        sys_owed[sys_owing++] = !strcmp(cmd, "battery history") ? 'h' : !strncmp(cmd, "reset ", 6) ? 'r' : !strncmp(cmd, "sleep ", 6) ? 's' : 'k';
}
static char sys_paid(void) {
    char head = sys_owing ? sys_owed[0] : 0;
    if (sys_owing) memmove(sys_owed, sys_owed + 1, (size_t)--sys_owing);
    return head;
}
/* whether a Q2SYS/1 line answers a command: not a row of `battery history` (its ok does), nor a watch's history,
 * charge or In-Vehicle Mode events */
static int sys_answers(const char *line) {
    return strncmp(line, "row ", 4) && strncmp(line, "history ", 8) && strncmp(line, "charge ", 7) && strncmp(line, "carmode ", 8);
}
/* Q2RADIO/1's last status line, and its commands whose answers have not come, oldest first, as guest_owed: 's' status,
 * 'v' stations (its station lines, then ok or err none), 'k' seek (tuned, or err none), 'z' place, anything else 'o' */
static char radio_status[sizeof radio.buf];
static char radio_owed[32];
static int radio_owing;
static void radio_owe(char kind) {
    if (radio_owing < (int)sizeof radio_owed) radio_owed[radio_owing++] = kind;
}
static char radio_paid(void) {
    char head = radio_owing ? radio_owed[0] : 0;
    if (radio_owing) memmove(radio_owed, radio_owed + 1, (size_t)--radio_owing);
    return head;
}
/* whether a Q2RADIO/1 line answers a command: not a station line (stations' answer ends at its ok), a list event, or a
 * watch's status line */
/* the Q2PKG/1 commands out, oldest first, each the app it names after its kind ('s' `start ID`, 'k' Storage's `start
 * ID`, 'f' `front ID`, 'x' `stop ID`, '-' `front -`, 'u' `uicaps`, 'w' `watch`, 'z' `streaming stop`): their answers come
 * in that order, a start's and a streaming stop's to ui/page_stream.c, a front's and a stop's to ui/page_app.c, the
 * other four's nowhere */
#define PKG_PENDING 8
static char pkg_ids[PKG_PENDING][33];
static int pkg_n;
static void pkg_answered(const char *answer) {
    char id[sizeof *pkg_ids];
    snprintf(id, sizeof id, "%s", pkg_ids[0]);
    memmove(pkg_ids, pkg_ids + 1, (size_t)--pkg_n * sizeof *pkg_ids);
    if (*id == 's')
        stream_started(id + 1, answer);
    else if (*id == 'f')
        app_fronted(id + 1, answer);
    else if (*id == 'x')
        app_stopped(id + 1, answer);
    else if (*id == 'z')
        streaming_stopped(answer);
}
/* whether a Q2PKG/1 line answers a command: not a watch's `status ID ...` or `front ID` line */
static int pkg_answers(const char *line) {
    return strncmp(line, "status ", 7) && strncmp(line, "front ", 6);
}
static int radio_answers(const char *line) {
    if (!strncmp(line, "status ", 7)) return radio_owing && radio_owed[0] == 's';
    return strncmp(line, "station ", 8) && strncmp(line, "list ", 5);
}
static int sys_lit = -1; /* Q2SYS/1's screen: 1 on, 0 off, -1 not said (no q2sysd, or one with no `screen`) */
/* the Sleep Timer as Q2SYS/1 last said it (`sleep`'s answer, a watch's `sleep left=S`, `sleep off`, `sleep end`):
 * seconds left at sys_sleep_at, 0 none, -1 not said */
static long sys_sleep = -1;
static uint64_t sys_sleep_at;

/* what Q2PLAY/1 said plays: its own fields of ui_now, and whether a now line has come since the connection; speed,
 * `speed`'s last answer (mode=, -1 before one) */
static struct {
    int live, rated;
    char title[256], artist[256], album[256], reason[16], speaker[64];
    int state, pos, len, volume, id, shuffle, repeat, stars, liked, wait, down, stream, url, have, total, ab_a, ab_b;
    uint64_t at_us;
} pl;
static int pl_speed = -1;
static unsigned pl_nows; /* now lines taken: Up Next lists again at each (page_upnext.c) */

static int hex(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }
/* the value of key=... among line's space-separated fields, percent-decoded into out; 0 when absent */
int api_field(const char *line, const char *key, char *out, size_t room) {
    size_t k = strlen(key);
    for (const char *p = line; p && *p; p = strchr(p, ' '), p = p ? p + 1 : 0) {
        if (strncmp(p, key, k) || p[k] != '=') continue;
        size_t n = 0;
        for (const char *v = p + k + 1; *v && *v != ' ' && n + 1 < room; ++v) {
            if (*v == '%' && hex(v[1]) >= 0 && hex(v[2]) >= 0)
                out[n++] = (char)(hex(v[1]) << 4 | hex(v[2])), v += 2;
            else
                out[n++] = *v;
        }
        if (room) out[n] = 0;
        return 1;
    }
    return 0;
}
static int num(const char *line, const char *key, int dflt) {
    char v[24];
    return api_field(line, key, v, sizeof v) ? atoi(v) : dflt;
}

static void drop(service *s) {
    if (s->fd >= 0) ui_unwatch(s->fd), close(s->fd);
    s->fd = -1, s->len = 0, s->outstanding = s->now_wait = 0, *s->caps = 0;
    s->tried_us = mono_us(); /* not again within the second: now_read below asks for it */
    if (s == &play) pl.live = pl.rated = 0, now_read();
    if (s == &sys) *sys_battery = *sys_jack = 0, sys_lit = -1, sys_sleep = -1, sys_owing = 0, battery_history_done(0);
    if (s == &bt) *bt_status = 0, bt_owing = 0, bt_api_line('s', "");
    if (s == &net) *net_status = 0, net_owing = 0, net_waited = 0, wifi_net_line('s', "");
    if (s == &guest) *guest_status = 0, guest_owing = 0, guest_changed(guest_status);
    if (s == &radio) *radio_status = 0, radio_owing = 0, radio_said('s', "");
    while (s == &pkg && pkg_n) pkg_answered(""); /* each command still out: no answer will come */
    if (s != &play && s != &pkg && s != &lib) status_told_changed();
}
static int send_raw(service *s, const char *text, size_t n) {
    for (size_t at = 0; at < n;) {
        ssize_t w = send(s->fd, text + at, n - at, MSG_NOSIGNAL);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return drop(s), -1;
        at += (size_t)w;
    }
    return 0;
}
/* one command (its \n added), counted until its answer comes */
static int command(service *s, const char *cmd) {
    char line[520]; /* a client's line is at most 512 bytes */
    int n = snprintf(line, sizeof line, "%s\n", cmd);
    if (s->fd < 0 || n <= 0 || n > 512 || send_raw(s, line, (size_t)n)) return -1;
    ++s->outstanding;
    if (!strcmp(cmd, "now")) ++s->now_wait;
    if (s == &guest) guest_owe(!strcmp(cmd, "trusted") ? 't' : !strcmp(cmd, "status") ? 's' : 'o');
    if (s == &net) net_owe(!strcmp(cmd, "status") ? 's' : !strcmp(cmd, "scan") ? 'a' : !strcmp(cmd, "networks") ? 'n' : 'o');
    if (s == &bt) bt_owe(bt_kind(cmd));
    if (s == &sys) sys_owe(cmd);
    if (s == &radio)
        radio_owe(!strcmp(cmd, "status")        ? 's'
                  : !strcmp(cmd, "stations")    ? 'v'
                  : !strncmp(cmd, "seek ", 5)   ? 'k'
                  : !strncmp(cmd, "place ", 6) ? 'z'
                                                : 'o');
    return 0;
}
/* the lines that have come, each handed to the service's reader; 0 while the connection holds */
static int take(service *s) {
    for (;;) {
        ssize_t r = recv(s->fd, s->buf + s->len, sizeof s->buf - 1 - s->len, MSG_DONTWAIT);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
        if (r <= 0) return drop(s), -1;
        s->len += (size_t)r, s->buf[s->len] = 0;
        char *nl;
        while ((nl = memchr(s->buf, '\n', s->len))) {
            *nl = 0;
            char line[sizeof s->buf];
            memcpy(line, s->buf, (size_t)(nl - s->buf) + 1);
            s->len -= (size_t)(nl + 1 - s->buf);
            memmove(s->buf, nl + 1, s->len);
            int is_now = !strncmp(line, "now ", 4);
            /* an answer, not an event: a now line counts only for a `now` asked; a Trusted Guest's line is one of
             * `trusted`'s, whose answer is its closing ok */
            if (s->outstanding && (!is_now || s->now_wait) && strncmp(line, "focus lost", 10) && strncmp(line, "guest ", 6) &&
                strncmp(line, "event ", 6) && strcmp(line, "trusted changed") && (s != &net || net_answers(line)) &&
                (s != &bt || bt_answers(line)) && (s != &radio || radio_answers(line)) && (s != &sys || sys_answers(line)) && (s != &pkg || pkg_answers(line)))
                --s->outstanding, s->now_wait -= is_now;
            s->line(line);
        }
        if (s->len == sizeof s->buf - 1) s->len = 0; /* a line past any the protocol sends: dropped */
    }
}
static void play_ready(void) { take(&play); }
static void sys_ready(void) { take(&sys); }
static void bt_ready(void) { take(&bt); }
static void net_ready(void) { take(&net); }
static void guest_ready(void) { take(&guest); }
static void radio_ready(void) { take(&radio); }
static void pkg_ready(void) { take(&pkg); }
static void lib_ready(void) { take(&lib); }

/* connected, the hello, caps and the first state answered (within 500 ms), then `watch` asked; 0 done */
static int connect_to(service *s) {
    char path[300];
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    uint64_t t = mono_us();
    if (s->fd >= 0) return 0;
    if (s->tried_us && t - s->tried_us < 1000000u) return -1;
    s->tried_us = t;
    snprintf(path, sizeof path, "%s/%s", api_dir, s->sock);
    if (strlen(path) >= sizeof a.sun_path) return -1;
    strcpy(a.sun_path, path);
    s->fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s->fd < 0) return -1;
    if (connect(s->fd, (struct sockaddr *)&a, sizeof a)) return close(s->fd), s->fd = -1, -1;
    /* the hello, caps and the first state, all answered before the first page is drawn, so it starts as with demo */
    char hello[64];
    snprintf(hello, sizeof hello, "%s\ncaps\n%s", s->proto,
             s == &play ? "now\n" : s == &sys ? "battery\njack\nscreen\n" : s == &pkg || s == &lib ? "" : "status\n");
    if (send_raw(s, hello, strlen(hello))) return -1;
    if (s == &guest) guest_owing = 0, guest_owe('o'), guest_owe('o'), guest_owe('s'); /* the hello, caps, status */
    if (s == &net) net_owing = 0, net_owe('o'), net_owe('o'), net_owe('s');
    if (s == &bt) bt_owing = 0, bt_owe('o'), bt_owe('o'), bt_owe('s');
    if (s == &radio) radio_owing = 0, radio_owe('o'), radio_owe('o'), radio_owe('s');
    if (s == &sys) sys_owing = 0; /* the hello's and caps' answers are common()'s, the rest lines of their own */
    s->outstanding = s == &sys ? 5 : s == &pkg || s == &lib ? 2 : 3, s->now_wait = s == &play;
    for (uint64_t end = t + 500000u; s->fd >= 0 && s->outstanding && mono_us() < end;) {
        struct pollfd p = { s->fd, POLLIN, 0 };
        if (poll(&p, 1, (int)((end - mono_us()) / 1000u) + 1) > 0) take(s);
    }
    if (s->fd < 0 || (!*s->caps && s != &lib)) { /* Q2LIB/1's watch needs no caps: its other words are libask.c's */
        fprintf(stderr, "q2ui: %s/%s did not answer %s\n", api_dir, s->sock, s->proto);
        return drop(s), -1;
    }
    ui_watch(s->fd, s == &play    ? play_ready
                    : s == &sys   ? sys_ready
                    : s == &bt    ? bt_ready
                    : s == &net   ? net_ready
                    : s == &guest ? guest_ready
                    : s == &radio ? radio_ready
                    : s == &lib   ? lib_ready
                                  : pkg_ready);
    if (s == &pkg) pkg_hello();
    else command(s, "watch");
    if (s == &guest) command(s, "trusted");
    if (s != &play && s != &pkg && s != &lib) status_told_changed();
    if (s == &lib && lib_was++) lib_reload(); /* changes while it was away are not told again */
    return 0;
}

/* the lines every service sends alike: the hello's answer, caps and an err; 1 when line was one */
static int common(service *s, const char *line) {
    char want[16];
    snprintf(want, sizeof want, "%s ok", s->proto);
    if (!strcmp(line, want)) return 1;
    if (!strncmp(line, "caps ", 5)) {
        snprintf(s->caps, sizeof s->caps, "%s ", line + 4); /* " play toggle ... " */
        return 1;
    }
    if (!strncmp(line, "err", 3)) return fprintf(stderr, "q2ui: %s said %s\n", s->proto, line), 1;
    return 0;
}
static void play_line(char *line) {
    if (common(&play, line)) return;
    if (!strncmp(line, "now ", 4)) {
        int was = pl.live ? pl.id : -1;
        api_field(line, "title", pl.title, sizeof pl.title) || (*pl.title = 0);
        api_field(line, "artist", pl.artist, sizeof pl.artist) || (*pl.artist = 0);
        api_field(line, "album", pl.album, sizeof pl.album) || (*pl.album = 0);
        pl.state = num(line, "state", 0), pl.pos = num(line, "pos", 0), pl.len = num(line, "len", 0);
        pl.volume = num(line, "volume", -1), pl.id = num(line, "id", 0);
        pl.shuffle = num(line, "shuffle", -2), pl.repeat = num(line, "repeat", -2); /* -2: not in the line */
        pl.wait = num(line, "wait", 0), pl.down = num(line, "down", 0);
        pl.have = num(line, "have", 0), pl.total = num(line, "total", 0); /* the loading row's bytes */
        api_field(line, "reason", pl.reason, sizeof pl.reason) || (*pl.reason = 0);
        int ab = pl.ab_a * 100003 + pl.ab_b;
        pl.ab_a = num(line, "ab_a", -1), pl.ab_b = num(line, "ab_b", -1);
        api_field(line, "speaker", pl.speaker, sizeof pl.speaker) || (*pl.speaker = 0);
        if (ab != pl.ab_a * 100003 + pl.ab_b) list_rows_changed(); /* More's A-B Repeat row shows the points */
        char src[8];
        pl.stream = api_field(line, "source", src, sizeof src) && *src; /* a URL or the tuner: no scan */
        pl.url = pl.stream && !strcmp(src, "url");                      /* a stream's queue (Stop Streaming Services) */
        pl.at_us = mono_us(), pl.live = 1, ++pl_nows;
        if (pl.id != was) pl.rated = 0, command(&play, "rating 0");
        now_read();
        status_told_changed(); /* the volume Control Center shows */
        return;
    }
    if (!strncmp(line, "speed ", 6)) { /* `speed`'s answer: Now Playing's More shows it (page_now.c) */
        pl_speed = num(line, "mode", -1);
        list_rows_changed();
        return;
    }
    if (!strncmp(line, "rating ", 7)) {
        if (num(line, "id", -1) == pl.id) pl.stars = num(line, "stars", 0), pl.liked = num(line, "liked", -1), pl.rated = 1;
        now_read();
    }
}

/* Q2SYS/1: the battery's line (an answer or a watch event alike), the jacks' (asked again at a plug or an unplug) and
 * the screen's (`screen`'s answer and the watch's events have the same words) */
static void sys_line(char *line) {
    if (!strcmp(line, "ok") || !strncmp(line, "err", 3)) { /* a command's end: `battery history`'s, page_battery.c's */
        char paid = sys_paid();
        if (paid == 'h') battery_history_done(line[0] == 'o');
        else if (paid == 'r') reset_answered(line);
        else if (paid == 's') sleep_answered(line);
    } else if (!strncmp(line, "sleep ", 6)) { /* `sleep`'s answer or a watch's: the Sleep Timer's time left */
        sys_sleep = !strncmp(line, "sleep left=", 11) ? num(line, "left", 0) : 0, sys_sleep_at = mono_us();
        sleep_changed();
        return;
    } else if (!strncmp(line, "row ", 4)) {
        if (sys_owing && sys_owed[0] == 'h') battery_history_row(line);
        return;
    } else if (!strncmp(line, "history ", 8)) {
        battery_history_event(line);
        return;
    } else if (!strncmp(line, "carmode off ", 12)) {
        battery_carmode(num(line, "left", 10));
        return;
    } else if (!strcmp(line, "carmode cancelled")) {
        battery_carmode(-1);
        return;
    } else if (!strncmp(line, "about ", 6)) { /* `about`'s answer: About's system values, and Storage's card */
        general_about(line);
        storage_about(line);
        return;
    }
    if (common(&sys, line)) return;
    if (!strcmp(line, "screen on") || !strcmp(line, "screen off")) {
        sys_lit = line[8] == 'n';
        return;
    }
    if (!strncmp(line, "usb ", 4) && strcmp(line, "usb ask")) { /* `usb`'s answer or a watch's: the cable's mode */
        snprintf(sys_usb, sizeof sys_usb, "%s", line + 4);
        return;
    }
    if (!strncmp(line, "battery ", 8)) snprintf(sys_battery, sizeof sys_battery, "%s", line);
    else if (!strncmp(line, "jack po=", 8)) snprintf(sys_jack, sizeof sys_jack, "%s", line);
    else if (!strncmp(line, "jack ", 5)) command(&sys, "jack");
    else return;
    status_told_changed();
}
/* Q2BT/1 (docs/platform/bt.md): its status line kept (an answer or a watch's alike) and handed on with `devices`'
 * lines, a watch's `device` line for a paired device that changed ('u') and a scan's `found` ones; each answer to the
 * page with the verb it answers ('e' for the end of `devices`) */
static void bt_line(char *line) {
    char owed = bt_owing ? bt_owed[0] : 0;
    if (!strncmp(line, "status ", 7)) {
        if (owed == 's') bt_paid();
        snprintf(bt_status, sizeof bt_status, "%s", line);
        status_told_changed();
        bt_api_line('s', line);
    } else if (!strncmp(line, "device ", 7))
        bt_api_line(owed == 'd' ? 'd' : 'u', line); /* outside a `devices` answer, a watch's: that device's line changed */
    else if (!strncmp(line, "found ", 6))
        bt_api_line('f', line);
    else if (!strcmp(line, "ok") || !strncmp(line, "err", 3) || !strncmp(line, "caps ", 5) || !strncmp(line, "Q2BT/1 ", 7)) {
        char kind = bt_paid();
        if (kind == 'd')
            bt_api_line('e', line);
        else if (kind && kind != 'o' && kind != 's')
            bt_api_line(kind, line);
        common(&bt, line);
    }
}
/* Q2NET/1 (docs/platform/network.md): its status line kept (an answer or a watch's alike) and handed on with a scan's and
 * the saved networks' lines and a watch's `join failed`; an answer's ok or err to the page, or to api_net_ask's wait */
static void net_line(char *line) {
    char owed = net_owing ? net_owed[0] : 0;
    if (!strncmp(line, "status ", 7)) {
        if (owed == 's') net_paid();
        snprintf(net_status, sizeof net_status, "%s", line);
        status_told_changed();
        wifi_net_line('s', line);
        app_net_changed(); /* a card app's open waiting for the link (ui/page_app.c) */
    } else if (!strncmp(line, "ap ", 3) && owed == 'a')
        wifi_net_line('a', line);
    else if (!strncmp(line, "network ", 8) && owed == 'n')
        wifi_net_line('n', line);
    else if (!strncmp(line, "join failed ", 12))
        wifi_net_line('j', line);
    else if (!strcmp(line, "ok") || !strncmp(line, "err", 3) || !strncmp(line, "caps ", 5) || !strncmp(line, "Q2NET/1 ", 8)) {
        char kind = net_paid();
        if (kind == 'w' && net_paid_n == net_waited)
            snprintf(net_answer, sizeof net_answer, "%s", line);
        else if (kind && strncmp(line, "caps ", 5) && strncmp(line, "Q2NET/1 ", 8))
            wifi_net_answer(kind == 'w' ? 'o' : kind, line); /* a wait that gave up: its answer as any other's */
        common(&net, line);
    }
}

/* Q2GUEST/1 (docs/platform/guest.md): its status line kept for ui/guest.c, which acts on each one; an event and the
 * Trusted Guests' lines handed on as they come, `trusted changed` asking for them again */
static void guest_line(char *line) {
    int owed = guest_owing ? guest_owed[0] : 0;
    if (!strncmp(line, "status ", 7)) {
        if (owed == 's') guest_paid();
        snprintf(guest_status, sizeof guest_status, "%s", line);
        guest_changed(guest_status);
        status_told_changed(); /* the status row's guest */
    } else if (!strncmp(line, "event ", 6))
        guest_event(line);
    else if (!strcmp(line, "trusted changed"))
        command(&guest, "trusted");
    else if (!strncmp(line, "guest ", 6) && owed == 't')
        guest_trusted_line(line);
    else if (!strcmp(line, "ok") || !strncmp(line, "err", 3) || !strncmp(line, "caps ", 5) || !strncmp(line, "Q2GUEST/1 ", 10)) {
        if (guest_paid() == 't') guest_trusted_line(line); /* trusted's end: the list it gave is the list */
        common(&guest, line);
    }
}

/* Q2RADIO/1 (docs/platform/radio.md): each line to the Radio page as it comes, by what it answers: 's' a status line,
 * 't' a station line, 'v' the end of `stations` (ok, or err none before the first list), 'l' a list event, 'k' seek's
 * answer (tuned freq=F, or err none), 'z' place's (ok, or err zip) */
static void radio_line(char *line) {
    char owed = radio_owing ? radio_owed[0] : 0;
    if (!strncmp(line, "status ", 7)) {
        if (owed == 's') radio_paid();
        snprintf(radio_status, sizeof radio_status, "%s", line);
        radio_said('s', line);
    } else if (!strncmp(line, "station ", 8))
        radio_said('t', line);
    else if (!strncmp(line, "list ", 5))
        radio_said('l', line);
    else if (!strncmp(line, "tuned ", 6))
        radio_said(radio_paid() == 'k' ? 'k' : 'o', line);
    else if (!strcmp(line, "ok") || !strncmp(line, "err", 3) || !strncmp(line, "caps ", 5) || !strncmp(line, "Q2RADIO/1 ", 10)) {
        char kind = radio_paid();
        if (kind == 'v' || kind == 'k' || kind == 'z') radio_said(kind, line);
        common(&radio, line);
    }
}

/* The status row's and Control Center's states (ui/status.c read_told), in the file's form demo and q2gate write
 * (docs/gate.md, The files): from the services' last lines and config.ini, by q2gate's rules (gate/q2gate.c tick,
 * on feat/vamp-os-base). A slot no service knows yet says what q2gate says: none or 0. 1 when composed. */
/* Whether q2gate takes "tick HZ MS" down the pipe (a keyboard's key sounds, ui/kb.c): it says so by the word `tick`
 * in the file of its pipe's words (api_gate_words, /tmp/q2gate.words unless --gate-words: VampOS's docs/gate.md),
 * apart from its status file, whose text q2ui composes here and keeps to q2gate's byte for byte.
 * Read when first asked, and again a second apart while the answer is no, for a gate started after q2ui. */
const char *api_gate_words = "/tmp/q2gate.words";
int api_gate_ticks(void) {
    static int has;
    if (!api_vamp) return 0;
    static uint64_t looked;
    uint64_t now = mono_us();
    if (has || (looked && now - looked < 1000000u)) return has;
    looked = now ? now : 1;
    FILE *f = fopen(api_gate_words, "r");
    char word[32];
    while (f && fscanf(f, "%31s", word) == 1)
        if (!strcmp(word, "tick")) has = 1;
    if (f) fclose(f);
    return has;
}

int api_told(char *out, size_t room) {
    static const char *const picks[] = { "Automatic", "Charge Only", "Transfer Files", "USB Audio", "USB Debugging", "Ask Every Time" };
    char state[24] = "", kind[24] = "", output[24] = "", netstate[24] = "";
    if (!api_vamp) return 0;
    for (int i = 1; i < SERVICES; ++i) /* the radio's is the Radio page's to connect (api_radio_send) */
        if (services[i]->fd < 0 && services[i] != &radio) connect_to(services[i]);
    int jack = num(sys_jack, "po", 0) == 1 || num(sys_jack, "bal", 0) == 1;
    api_field(bt_status, "output", output, sizeof output);
    int wired = jack && strcmp(output, "bluetooth"), bton = num(bt_status, "power", 0) == 1;
    api_field(bt_status, "state", state, sizeof state), api_field(bt_status, "kind", kind, sizeof kind);
    /* the Bluetooth word by demo's rule (patch/status_row.c bt_slot) and q2gate's: nothing while off, on and idle, or
     * the wire takes the sound; a connected car its glyph, any other connected device the rune */
    char gstate[12] = "", gout[64] = "";
    api_field(guest_status, "state", gstate, sizeof gstate), api_field(guest_status, "out", gout, sizeof gout);
    /* a guest playing or paused is the slot whatever else is linked (patch/status_row.c bt_slot), relayed to the
     * device Bluetooth has when its sound does not go to the jack */
    int guesting = !strcmp(gstate, "playing") || !strcmp(gstate, "paused");
    const char *relay = !guesting || !*gout || !strcmp(gout, "jack") ? "none" : !strcmp(kind, "car") ? "car" : "headphones";
    const char *slot = guesting                        ? "guest"
                       : !bton || wired                ? "none"
                       : !strcmp(state, "connecting")  ? "connecting"
                       : strcmp(state, "connected")    ? "none"
                       : !strcmp(kind, "car")          ? "car"
                                                       : "rune";
    api_field(net_status, "state", netstate, sizeof netstate);
    int pick = config_int("Q2POD", "USBPICK", 0);
    snprintf(out, room,
             "out=%s\nbt=%s\nbtbatt=%d\nrelay=%s\nlock=0\nsync=0\nsyncpm=0\noffline=0\nnet=1\nclock24=%d\n"
             "wifi=%d\nbton=%d\nbtbusy=0\nairplay=0\ncar=%d\nsmart=%d\neq=0\nusb=%s\ncable=%d\nbright=%d\nvol=%d\nvolmax=%d\n",
             wired ? "wire" : "other", slot, -1, relay,
             config_int("SYSSET", "TIME24H", 1) != 0, *netstate && strcmp(netstate, "off"), bton,
             config_int("Q2POD", "CARREMOTE", 0) == 1, config_int("Q2POD", "SMARTWIFI", 0) == 1,
             picks[pick >= 0 && pick < 6 ? pick : 0], num(sys_battery, "cable", 0) == 1, config_int("SYSSET", "LIGHTNESS", 50),
             pl.live && pl.volume >= 0 ? pl.volume : 0, config_int("PLAYSET", "MAXVOLUME", 100));
    return 1;
}

/* whether Q2SYS/1 says the screen is dark: 1 dark, 0 lit, -1 no word from it (off Vamp OS, or not connected) */
int api_screen_dark(void) { return api_vamp && sys.fd >= 0 && sys_lit >= 0 ? !sys_lit : -1; }

/* the screen lit (on 1) or dark (on 0) by Q2SYS/1: a question's wake (ui/notice.c), Now Playing's screen off; 0 sent,
 * -1 off Vamp OS (demo's pipe is the caller's then) */
int api_screen(int on) { return api_sys_send(on ? "screen on" : "screen off"); }

/* Q2GUEST/1's last status line ("" with none), and a command to it (connected first if it is not; 0 sent) */
/* The adapter's Alias from Q2BT/1's last status, there with the radio off too; read from the line already held, so a
 * page's draw may ask */
const char *api_bt_alias(char *out, size_t room) {
    if (!api_field(bt_status, "alias", out, room)) *out = 0;
    return out;
}
/* Q2BT/1's last status line ("" with none; api_told connects to it), and a command to it (connected first if it is not;
 * 0 sent) */
const char *api_bt_status(void) { return bt_status; } /* read from the line held: a draw may ask */
int api_bt_send(const char *verb) {
    if (!api_vamp || (bt.fd < 0 && connect_to(&bt))) return -1;
    return command(&bt, verb);
}
/* the word w among Q2BT/1's caps: a verb it serves (`alias`, `rename`, `relay`, `limit` and `curve` came after the
 * first words). Read from the caps held, none while not connected, so a page's draw may ask */
int api_bt_has(const char *w) {
    char word[40];
    if (!api_vamp) return 0;
    snprintf(word, sizeof word, " %s ", w);
    return strstr(bt.caps, word) != 0;
}
const char *api_guest_status(void) {
    if (api_vamp && guest.fd < 0) connect_to(&guest);
    return guest_status;
}
int api_guest_send(const char *verb) {
    if (!api_vamp || (guest.fd < 0 && connect_to(&guest))) return -1;
    return command(&guest, verb);
}

/* Q2NET/1's last status line ("" with none; api_told connects to it), and a command to it (connected first if it is
 * not; 0 sent) */
const char *api_net_status(void) { return net_status; } /* read from the line held: a draw may ask */
int api_net_send(const char *verb) {
    if (!api_vamp || (net.fd < 0 && connect_to(&net))) return -1;
    return command(&net, verb);
}
/* the word w among Q2SYS/1's caps: a verb it serves */
int api_sys_has(const char *w) {
    char word[40];
    if (!api_vamp || (sys.fd < 0 && connect_to(&sys))) return 0;
    snprintf(word, sizeof word, " %s ", w);
    return strstr(sys.caps, word) != 0;
}
const char *api_sys_usb(void) { return sys_usb; }
/* the word w among Q2NET/1's caps: a verb it serves */
int api_net_has(const char *w) {
    char word[40];
    if (!api_vamp || (net.fd < 0 && connect_to(&net))) return 0;
    snprintf(word, sizeof word, " %s ", w);
    return strstr(net.caps, word) != 0;
}
/* A command to Q2NET/1 whose answer is waited for, up to ms (the lines before it handled as they come): its ok or err
 * line into out, "" when none came in time (it is then the page's as any answer is); 0 sent */
int api_net_ask(const char *verb, char *out, size_t room, unsigned ms) {
    if (room) *out = 0;
    if (!api_vamp || (net.fd < 0 && connect_to(&net))) return -1;
    unsigned mine = net_paid_n + (unsigned)net_owing + 1;
    if (command(&net, verb)) return -1;
    net_owed[net_owing - 1] = 'w', net_waited = mine, *net_answer = 0;
    for (uint64_t end = mono_us() + (uint64_t)ms * 1000u; net.fd >= 0 && net_paid_n < mine && mono_us() < end;) {
        struct pollfd p = { net.fd, POLLIN, 0 };
        if (poll(&p, 1, 5) > 0) take(&net);
    }
    if (net_paid_n >= mine && room) snprintf(out, room, "%s", net_answer);
    net_waited = 0;
    return 0;
}

/* text percent-encoded into out, as the services take free text (an SSID, a passphrase, a name): every byte but A-Z,
 * a-z, 0-9 and -._~ */
void api_pct(const char *s, char *out, size_t room) {
    size_t n = 0;
    for (; *s && n + 4 < room; ++s) {
        unsigned char c = (unsigned char)*s;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || strchr("-._~", c))
            out[n++] = (char)c;
        else
            n += (size_t)snprintf(out + n, room - n, "%%%02X", c);
    }
    if (room) out[n] = 0;
}

/* Q2RADIO/1's last status line ("" with none: read from the line held, so a draw may ask), and a command to it
 * (connected first if it is not; 0 sent) */
const char *api_radio_status(void) { return radio_status; }
int api_radio_send(const char *verb) {
    if (!api_vamp || (radio.fd < 0 && connect_to(&radio))) return -1;
    return command(&radio, verb);
}

/* Q2LIB/1's watch: either file written again reads the library again, a scan starting or ending is Storage's; the rest
 * (watch's ok, the lyrics lines) passed over */
static void lib_line(char *line) {
    if (!strcmp(line, "changed library") || !strcmp(line, "changed catalogue")) lib_reload();
    else if (!strncmp(line, "scan state=", 11)) storage_scan_line(line);
    else if (!strncmp(line, "offline ", 8)) offline_told(line); /* a Sync Offline request's outcome (page_upnext.c) */
    else common(&lib, line);
}
/* the Q2LIB/1 watch connected, and every line it has sent taken, for a script's wait (main.c's `library N`): its
 * reads waited on through ms of real time each */
void api_lib_wait(unsigned ms) {
    if (!api_vamp) return;
    if (lib.fd < 0) connect_to(&lib);
    for (uint64_t end = mono_us() + (uint64_t)ms * 1000u; lib.fd >= 0 && mono_us() < end;) {
        struct pollfd p = { lib.fd, POLLIN, 0 };
        if (poll(&p, 1, 5) <= 0) break;
        take(&lib);
    }
    lib_reload_wait(ms);
}
/* A command's ok (`streaming stop`'s `ok N` too) or err, handed on in the order the commands went (pkg_answered); any
 * other line is common()'s */
static void pkg_line(char *line) {
    if (!strncmp(line, "status ", 7)) { /* watch: `status ID running` or `status ID stopped` */
        char id[sizeof *pkg_ids], state[16];
        if (sscanf(line + 7, "%32s %15s", id, state) == 2) app_status(id, !strcmp(state, "running"));
        return;
    }
    if (!strncmp(line, "front ", 6)) return; /* watch: `front ID` or `front -`: nothing of q2ui's follows the front yet */
    if (pkg_n && (!strcmp(line, "ok") || !strncmp(line, "ok ", 3) || !strncmp(line, "err ", 4)))
        pkg_answered(line);
    else
        common(&pkg, line);
}
static int pkg_cmd(char kind, const char *id, const char *line) {
    if (pkg_n == PKG_PENDING || command(&pkg, line)) return -1;
    snprintf(pkg_ids[pkg_n++], sizeof *pkg_ids, "%c%s", kind, id);
    return 0;
}
/* what q2ui says to a q2pkgd it has connected to: the words of the rows it draws (app_uicaps, a bare `uicaps` for none),
 * then `watch`; each only if its caps name the word (a q2pkgd from before them is sent neither) */
static void pkg_hello(void) {
    char line[360];
    if (strstr(pkg.caps, " uicaps ")) {
        snprintf(line, sizeof line, "uicaps%s%s", *app_uicaps() ? " " : "", app_uicaps());
        pkg_cmd('u', "", line);
    }
    if (strstr(pkg.caps, " watch ")) pkg_cmd('w', "", "watch");
}
/* A Q2PKG/1 command of kind ('s', 'k', 'f', 'x' or '-', pkg_answered's) about id, connected first if it is not and only if its
 * caps name word: 0 sent */
static int pkg_send(char kind, const char *id, const char *word) {
    char cmd[48];
    if (!api_vamp || pkg_n == PKG_PENDING || strlen(id) >= sizeof *pkg_ids - 1 || (pkg.fd < 0 && connect_to(&pkg)) ||
        !api_pkg_has(word))
        return -1;
    snprintf(cmd, sizeof cmd, "%s %s", word, id);
    if (command(&pkg, cmd)) return -1;
    snprintf(pkg_ids[pkg_n++], sizeof *pkg_ids, "%c%s", kind, id);
    return 0;
}
/* Q2PKG/1 every frame (ui/page_app.c app_step): what it has sent taken (a script's frames do not wait on its socket), and
 * connected again within a second of its loss, so a q2pkgd started again is told the UI's words (pkg_hello) and watched
 * without waiting for a command */
void api_pkg_poll(void) {
    if (!api_vamp) return;
    if (pkg.fd >= 0) take(&pkg);
    else connect_to(&pkg);
}
/* the word w among Q2PKG/1's caps (connected first if it is not) */
int api_pkg_has(const char *w) {
    char word[40];
    if (!api_vamp || (pkg.fd < 0 && connect_to(&pkg))) return 0;
    snprintf(word, sizeof word, " %s ", w);
    return strstr(pkg.caps, word) != 0;
}
/* Q2PKG/1 `start ID`: its answer goes to ui/page_stream.c stream_started as it comes; 0 sent */
int api_pkg_start(const char *id) { return pkg_send('s', id, "start"); }
/* Q2PKG/1 `start ID` for Storage (ui/page_storage.c), today's addon_wake: its answer heard by nobody; 0 sent */
int api_pkg_wake(const char *id) { return pkg_send('k', id, "start"); }
/* Q2PKG/1 `stop ID` (docs/platform/packages.md), its answer to ui/page_app.c app_stopped; 0 sent */
int api_pkg_stop(const char *id) { return pkg_send('x', id, "stop"); }
/* Q2PKG/1 `streaming stop` (packages.md: Stop Streaming Services), its answer to ui/page_stream.c streaming_stopped;
 * 0 sent */
int api_pkg_streaming_stop(void) { return pkg_send('z', "stop", "streaming"); }
/* a stream's queue (now's source=url) playing or paused: the one Stop Streaming Services stops (packages.md) */
int api_play_url(void) { return pl.live && pl.url && (pl.state == 1 || pl.state == 2); }
/* Q2PKG/1 `front ID` (docs/platform/packages.md#the-app-in-front), its answer to ui/page_app.c app_fronted; "-" none
 * in front, its answer unheard; 0 sent */
int api_pkg_front(const char *id) { return pkg_send(*id == '-' ? '-' : 'f', id, "front"); }

/* Battery History's rows asked of Q2SYS/1, as its page opens (page_battery.c); 0 asked */
int api_sys_history(void) { return api_sys_has("battery-history") ? api_sys_send("battery history") : -1; }
/* the Sleep Timer's seconds left now, as Q2SYS/1 last said it and counted down since: 0 none, -1 not said */
long api_sys_sleep_left(void) {
    if (sys_sleep <= 0) return sys_sleep;
    long gone = (long)((mono_us() - sys_sleep_at) / 1000000u), left = sys_sleep - gone;
    return left > 0 ? left : 0;
}
/* a command to Q2SYS/1 (connected first if it is not); 0 sent */
int api_sys_send(const char *verb) {
    if (!api_vamp || (sys.fd < 0 && connect_to(&sys))) return -1;
    return command(&sys, verb);
}

void api_open(void) {
    struct stat st;
    api_vamp = !strcmp(api_choice, "vamp") || (!strcmp(api_choice, "auto") && !stat(api_dir, &st) && S_ISDIR(st.st_mode));
    for (int i = 0; api_vamp && i < SERVICES; ++i)
        connect_to(services[i]);
}

/* the word w among the playback service's caps: a verb it serves, so one to send it */
int api_play_has(const char *w) {
    char word[40];
    if (!api_vamp || (play.fd < 0 && connect_to(&play))) return 0;
    snprintf(word, sizeof word, " %s ", w);
    return strstr(play.caps, word) != 0;
}
/* a verb to Q2PLAY/1; 0 sent */
int api_play_send(const char *verb) {
    char head[40];
    snprintf(head, sizeof head, "%.*s", (int)strcspn(verb, " "), verb);
    if (!api_play_has(head)) return -1;
    if (!strcmp(head, "like")) { /* the heart's flip (page_now.c): Q2PLAY/1's like says which way */
        char line[40];
        snprintf(line, sizeof line, "like %d %s", pl.rated && pl.liked == 1 ? 0 : 1, verb + 5);
        return command(&play, line) || command(&play, "rating 0") ? -1 : 0;
    }
    return command(&play, verb);
}
/* a command whose N lines of song ids follow it (play, queue), sent as one write; 0 sent */
int api_play_list(const char *head, const int *ids, int n) {
    if (!api_play_has(strncmp(head, "play", 4) ? "queue" : "play")) return -1;
    size_t room = strlen(head) + 2 + (size_t)n * 12, len;
    char *text = malloc(room);
    if (!text) return -1;
    len = (size_t)sprintf(text, "%s\n", head);
    for (int i = 0; i < n; ++i) len += (size_t)sprintf(text + len, "%d\n", ids[i]);
    int bad = send_raw(&play, text, len);
    free(text);
    if (!bad) ++play.outstanding;
    return bad ? -1 : 0;
}

/* What plays as Q2PLAY/1 said it, over what the now file said (ui/now.c now_read): 1 when it said anything. The
 * position is the line's second, counted from when the line came. */
int api_now_overlay(ui_now *n) {
    if (api_vamp && play.fd < 0) connect_to(&play);
    if (api_vamp && lib.fd < 0) connect_to(&lib); /* the library's watch, again within the second of losing it */
    if (!pl.live) return 0;
    snprintf(n->title, sizeof n->title, "%s", pl.title);
    snprintf(n->artist, sizeof n->artist, "%s", pl.artist);
    snprintf(n->album, sizeof n->album, "%s", pl.album);
    n->playing = pl.state == 1, n->paused = pl.state == 2;
    n->pos_ms = pl.pos * 1000, n->len_s = pl.len, n->volume = pl.volume, n->id = pl.id;
    if (pl.shuffle != -2) n->shuffle = pl.shuffle;
    if (pl.repeat != -2) n->repeat = pl.repeat;
    n->hearts = pl.rated ? pl.stars : 0, n->liked = pl.rated ? pl.liked : -1;
    n->wait = pl.wait, n->down = pl.down, n->stream = pl.stream;
    n->have = pl.have, n->total = pl.total, n->ab_a = pl.ab_a, n->ab_b = pl.ab_b;
    snprintf(n->reason, sizeof n->reason, "%s", pl.reason);
    snprintf(n->speaker, sizeof n->speaker, "%s", pl.speaker);
    n->read_us = pl.at_us;
    return 1;
}
int api_play_live(void) { return play.fd >= 0; }
int api_play_speed(void) { return pl_speed; }
unsigned api_play_nows(void) { return pl_nows; }

/* A script's wait for the answers to everything sent (main.c's `api`): up to ms of real time; then every line a
 * service has already sent between answers (a watch's), as the loop's ui_watch would have read it by then */
void api_wait(unsigned ms) {
    for (uint64_t end = mono_us() + (uint64_t)ms * 1000u; mono_us() < end;) {
        int busy = 0;
        for (int i = 0; i < SERVICES; ++i) {
            service *s = services[i];
            if (s->fd < 0 || !s->outstanding) continue;
            struct pollfd p = { s->fd, POLLIN, 0 };
            busy = 1;
            if (poll(&p, 1, 5) > 0) take(s);
        }
        if (!busy) break;
    }
    for (int i = 0; i < SERVICES; ++i) {
        struct pollfd p = { services[i]->fd, POLLIN, 0 };
        if (services[i]->fd >= 0 && poll(&p, 1, 0) > 0) take(services[i]);
    }
}
