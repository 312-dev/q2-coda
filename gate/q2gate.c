/* q2gate: VampOS's side of q2ui's pipe and its three files, which demo's gate keeps on today's Vamp
 * (patch/q2ui_gate.c on feat/render-engine; docs/gate.md). q2ui takes settings and verbs down a pipe it is handed
 * (--ctl FD) and reads what demo says in three files; with no demo, q2gate reads the pipe (a FIFO the q2ui service
 * opens for it, /run/vamp/ui.ctl) and turns each line into Vamp API 1's words, and writes the files from what the
 * services answer, once a second and when a line changes something:
 *   /tmp/q2ui.status  the status row's states and Control Center's switches (status_row.c status_row_state,
 *                     control_center.c q2ui_cc_state), key=value a line
 *   /tmp/q2ui.wifi    "scan N", then "LEVEL LOCK STATE NAME" a network (wifi_flows.c wifi_flows_networks)
 *   /tmp/q2ui.bt      "scan N", then "PAIRED STATE MAC NAME" a device, the paired first (bt_ui.c bt_q2ui_devices)
 * Each is written whole beside itself and renamed, only when it changes. At its start it writes /tmp/q2gate.words,
 * the words it takes beyond demo's gate's ("tick", a keyboard's key tick on the buzzer), and lets the buzzer's PWM
 * channel go. Usage:
 *   q2gate [--root DIR] [--sv PATH] [--tick-slow N] */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "q2ini.h" /* ini/: config.ini's one way of writing */

#define LINE 80          /* a pipe line, its '\n' included (q2ui_gate.c Q2UI_CTL_LINE); a longer one is dropped */
#define TICK_MS 1000     /* the services asked again this often */
#define JOIN_MS 30000    /* a join not connected by then: "Couldn't connect" */
#define ROOM 2048        /* each list file at most (q2ui_gate.c Q2UI_WIFI_ROOM) */
#define NETS 40

static char root[256], sv_cmd[256] = "/usr/bin/sv"; /* runit's sv, --sv for the tests' stand-in */
/* rel under --root, in one of four buffers in turn: the main thread's alone */
static const char *path(const char *rel) {
    static char b[4][700];
    static int k;
    k = (k + 1) % 4;
    snprintf(b[k], sizeof b[k], "%s%s", root, rel);
    return b[k];
}
static unsigned long long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (unsigned long long)t.tv_sec * 1000 + (unsigned long long)t.tv_nsec / 1000000;
}
/* A line in the log. The services append to one log (/run/vamp/services.log), where each write(2) lands
 * whole, so the line is made whole first, name and newline included, and written in one: a line written in pieces
 * can have another service's line land inside it. A message longer than the buffer is cut, its newline kept. */
static void say(const char *fmt, ...) {
    static const char name[] = "q2gate: ";
    char b[4096];
    memcpy(b, name, sizeof name - 1);
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b + sizeof name - 1, sizeof b - sizeof name, fmt, ap);
    va_end(ap);
    size_t len = sizeof name - 1 + (n < 0 ? 0 : n < (int)(sizeof b - sizeof name) ? (size_t)n : sizeof b - sizeof name - 1);
    b[len++] = '\n';
    (void)!write(2, b, len);
}

/* test/gate.py's race test builds with ASK_HOOK a wait between naming a service's socket and connecting to it, the
 * window in which another thread's path() used to overwrite the name */
#ifndef ASK_HOOK
#define ASK_HOOK()
#endif

/* ---- the services: one exchange each, its answer's lines into out (up to the "ok" of a list), 0; -1 when the
 * service is not there or does not greet ---- */
static int ask(const char *sock, const char *hello, const char *cmd, char *out, size_t room, int secs) {
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    if ((size_t)snprintf(a.sun_path, sizeof a.sun_path, "%.*s%s", (int)(sizeof a.sun_path - 1), root, sock) >= sizeof a.sun_path)
        return -1; /* not path(): its buffers are the main thread's, and ask runs on the scans' and links' threads too */
    ASK_HOOK();
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct timeval tv = {secs, 0};
    char req[300], b[4096];
    size_t n = 0;
    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv), setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    int len = snprintf(req, sizeof req, "%s\n%s\n", hello, cmd);
    if (len >= (int)sizeof req || connect(fd, (struct sockaddr *)&a, sizeof a) || send(fd, req, (size_t)len, MSG_NOSIGNAL) != len)
        return close(fd), -1;
    /* the greeting, then lines until a single answer (not a listing's line) or a listing's ok */
    for (;;) {
        ssize_t k = recv(fd, b + n, sizeof b - 1 - n, 0);
        if (k <= 0) break;
        n += (size_t)k, b[n] = 0;
        char *first = strchr(b, '\n');
        if (!first) continue;
        char *last = b + n - 1;
        if (*last != '\n') continue;
        char *tail = last; /* the last whole line's start */
        while (tail > first + 1 && tail[-1] != '\n') --tail;
        if (tail <= first) continue;
        if (!strncmp(tail, "ok\n", 3) || !strncmp(tail, "err", 3)) break;
        /* a single answer: a line that is not a listing's (ap, network, device) */
        if (strncmp(tail, "ap ", 3) && strncmp(tail, "network ", 8) && strncmp(tail, "device ", 7)) break;
    }
    close(fd);
    b[n] = 0;
    size_t hl = strlen(hello);
    if (strncmp(b, hello, hl) || strncmp(b + hl, " ok\n", 4)) return -1;
    snprintf(out, room, "%s", b + hl + 4);
    return 0;
}
static int ask_ok(const char *sock, const char *hello, const char *cmd, int secs) {
    char r[256];
    return ask(sock, hello, cmd, r, sizeof r, secs) || strncmp(r, "ok", 2) ? -1 : 0;
}
#define SYS "/run/vamp/sys.sock", "Q2SYS/1"
#define NET "/run/vamp/net.sock", "Q2NET/1"
#define BT "/run/vamp/bt.sock", "Q2BT/1"
#define PLAY "/run/vamp/play.sock", "Q2PLAY/1"

/* the value of key= in a line of fields (key=value, space apart; values percent-encoded), decoded */
static int field(const char *line, const char *key, char *out, size_t room) {
    size_t k = strlen(key);
    *out = 0;
    for (const char *p = line; (p = strstr(p, key));) {
        if ((p == line || p[-1] == ' ') && p[k] == '=') {
            size_t j = 0;
            for (p += k + 1; *p && *p != ' ' && *p != '\n' && j + 1 < room; ++p) {
                unsigned v;
                if (*p == '%' && sscanf(p + 1, "%2x", &v) == 1) out[j++] = (char)v, p += 2;
                else out[j++] = *p;
            }
            out[j] = 0;
            return 1;
        }
        p += k;
    }
    return 0;
}
static int field_int(const char *line, const char *key, int fallback) {
    char v[32];
    return field(line, key, v, sizeof v) && *v ? atoi(v) : fallback;
}
static void encode(char *out, size_t room, const char *in) { /* a free-text argument, percent-encoded */
    static const char hex[] = "0123456789ABCDEF";
    size_t j = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && j + 4 < room; ++p)
        if (*p < 0x21 || *p == '%' || *p == '"' || *p == '=' || *p == 0x7f) out[j++] = '%', out[j++] = hex[*p >> 4], out[j++] = hex[*p & 15];
        else out[j++] = (char)*p;
    out[j] = 0;
}

/* ---- config.ini: one key read; one key written through ini/q2ini.h ---- */
static char *read_all(const char *p) {
    FILE *f = fopen(p, "rb");
    if (!f) return 0;
    char *b = 0;
    size_t n = 0, cap = 0;
    for (size_t k; (cap - n > 1 || (b = realloc(b, cap += 4096))) && (k = fread(b + n, 1, cap - n - 1, f)) > 0;) n += k;
    fclose(f);
    if (b) b[n] = 0;
    return b;
}
static int ini_get(const char *section, const char *key, int fallback) {
    char *t = read_all(path("/mnt/data/config.ini")), head[64];
    int v = fallback, in = 0;
    snprintf(head, sizeof head, "[%s]", section);
    for (char *l = t; l && *l;) {
        char *nl = strchr(l, '\n');
        size_t len = nl ? (size_t)(nl - l) : strlen(l);
        if (*l == '[') in = !strncmp(l, head, strlen(head));
        else if (in && !strncmp(l, key, strlen(key)) && l[strlen(key)] == '=') v = atoi(l + strlen(key) + 1);
        l += len + (nl != 0);
    }
    free(t);
    return v;
}
/* KEY=v under [SECTION], every other byte as it was, under the lock every writer of the file takes (ini/q2ini.h,
 * docs/vamp-os.md#user-data): q2btd and q2playd write it too. 0 when written or already so. */
static int ini_set(const char *section, const char *key, int v) {
    return q2ini_set_int(path("/mnt/data/config.ini"), section, key, v) < 0 ? -1 : 0;
}
/* the zone page's zones: the lines of the image's table, the one q2sysd reads an index against (docs/sysd.md#the-clock);
 * 0 without it, so no index is taken */
static int zones(void) {
    FILE *f = fopen(path("/usr/share/vamp/timezones"), "r");
    int n = 0, c, last = '\n';
    while (f && (c = getc(f)) != EOF) n += c == '\n', last = c;
    if (f) fclose(f);
    return n + (last != '\n');
}

/* ---- the files ---- */
static void put(const char *rel, const char *text, char *last, size_t room) {
    if (!strcmp(text, last)) return;
    char tmp[720];
    snprintf(tmp, sizeof tmp, "%s.q2gate", path(rel));
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fputs(text, f);
    if (fclose(f) || rename(tmp, path(rel))) {
        unlink(tmp);
        return;
    }
    snprintf(last, room, "%s", text);
}

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static struct net { char ssid[33]; int level, lock, state; } nets[NETS];
static int n_nets, wifi_scanning;
static int bt_scanning;
static struct { char ssid[33]; unsigned long long at; int state; } join; /* the join q2ui asked for */
static int want_tick = 1;

static void escaped(char *out, size_t room, const char *s) { /* a name's \ and newline as \\ and \n */
    size_t j = 0;
    for (; *s && j + 3 < room; ++s) {
        if (*s == '\\' || *s == '\n') out[j++] = '\\';
        out[j++] = *s == '\n' ? 'n' : *s;
    }
    out[j] = 0;
}

/* ---- the pipe's verbs ---- */
static void *wifi_scan(void *unused) { /* Q2NET/1 scan: its ap lines, the levels as stock's steps */
    (void)unused;
    char *r = malloc(4096);
    if (r && !ask(NET, "scan", r, 4096, 15)) {
        struct net got[NETS];
        int n = 0;
        for (char *l = r; l && *l && n < NETS; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : 0) {
            if (strncmp(l, "ap ", 3)) continue;
            struct net *w = &got[n];
            if (!field(l, "ssid", w->ssid, sizeof w->ssid) || !*w->ssid) continue;
            int dbm = field_int(l, "signal", -100);
            w->level = dbm >= -65 ? 4 : dbm >= -75 ? 3 : dbm >= -80 ? 2 : 1; /* wifi_flows.c level_of */
            w->lock = field_int(l, "secure", 0) != 0, w->state = 0, ++n;
        }
        pthread_mutex_lock(&mu);
        memcpy(nets, got, sizeof got), n_nets = n;
        pthread_mutex_unlock(&mu);
    } else
        say("Wi-Fi's search: q2netd did not answer");
    free(r);
    pthread_mutex_lock(&mu);
    wifi_scanning = 0, want_tick = 1;
    pthread_mutex_unlock(&mu);
    return 0;
}
static void *bt_scan(void *unused) {
    (void)unused;
    if (ask_ok(BT, "scan", 5)) say("Bluetooth's scan: q2btd refused it");
    sleep(60); /* q2btd's discovery runs 60 s */
    pthread_mutex_lock(&mu);
    bt_scanning = 0, want_tick = 1;
    pthread_mutex_unlock(&mu);
    return 0;
}
static void *bt_link(void *arg) { /* stock's row click: the connected one disconnected, a paired one connected, a found one paired */
    char *mac = arg, cmd[40], *r = malloc(4096);
    int paired = 0, connected = 0;
    if (r && !ask(BT, "devices", r, 4096, 3))
        for (char *l = r; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : 0) {
            char a[18];
            if (!strncmp(l, "device ", 7) && field(l, "addr", a, sizeof a) && !strcasecmp(a, mac))
                paired = field_int(l, "paired", 0), connected = field_int(l, "connected", 0);
        }
    snprintf(cmd, sizeof cmd, "%s %s", connected ? "disconnect" : paired ? "connect" : "pair", mac);
    if (ask_ok(BT, cmd, 40)) say("Bluetooth: %s refused", cmd);
    free(r), free(mac);
    pthread_mutex_lock(&mu);
    want_tick = 1;
    pthread_mutex_unlock(&mu);
    return 0;
}
static void spawn(void *(*f)(void *), void *arg) {
    pthread_t t;
    if (pthread_create(&t, 0, f, arg)) return free(arg), (void)0;
    pthread_detach(t);
}

static int mac_ok(const char *m) {
    for (int i = 0; i < 17; ++i)
        if (i % 3 == 2 ? m[i] != ':' : !((m[i] >= '0' && m[i] <= '9') || ((m[i] | 32) >= 'a' && (m[i] | 32) <= 'f'))) return 0;
    return !m[17];
}

/* "join NAME": a saved network is q2netd's to join; an open one heard is saved (add) and joined; a secured one not
 * saved needs its password typed, which q2ui has no entry for yet (demo's kbwifipass_dialog): "Couldn't connect" */
static void wifi_join(const char *ssid) {
    char r[4096], enc[120], cmd[160];
    int saved = 0, lock = -1;
    if (!ask(NET, "networks", r, sizeof r, 3))
        for (char *l = r; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : 0) {
            char s[33];
            if (!strncmp(l, "network ", 8) && field(l, "ssid", s, sizeof s) && !strcmp(s, ssid)) saved = 1;
        }
    pthread_mutex_lock(&mu);
    for (int i = 0; i < n_nets; ++i)
        if (!strcmp(nets[i].ssid, ssid)) lock = nets[i].lock;
    snprintf(join.ssid, sizeof join.ssid, "%s", ssid), join.at = now_ms(), join.state = 1;
    pthread_mutex_unlock(&mu);
    encode(enc, sizeof enc, ssid);
    snprintf(cmd, sizeof cmd, "add %s", enc);
    if (!saved && lock == 0 && ask_ok(NET, cmd, 3)) say("Wi-Fi: the open network could not be saved");
    if (!saved && lock != 0) {
        say("Wi-Fi: a password for a new network is typed on a page q2ui does not have yet");
        pthread_mutex_lock(&mu);
        join.state = 3;
        pthread_mutex_unlock(&mu);
    }
    ask_ok(NET, "wake", 3);
}

/* "set NAME V": Control Center's and Settings' switches, as control_center.c q2ui_cc_set sets them */
static int set(const char *name, int v) {
    char cmd[40];
    if (!strcmp(name, "wifi")) return ask_ok(NET, v ? "wake" : "off", 3);
    if (!strcmp(name, "bt")) return ask_ok(BT, v ? "power on" : "power off", 10);
    if (!strcmp(name, "car")) return ini_set("Q2POD", "CARREMOTE", !!v); /* q2carrd follows it within 1 s */
    if (!strcmp(name, "smart")) return ini_set("Q2POD", "SMARTWIFI", !!v) | ask_ok(NET, v ? "smart on" : "smart off", 3);
    if (!strcmp(name, "light") && v >= 0 && v <= 2) return ini_set("IPOD", "LIGHT", v);
    if (!strcmp(name, "motion")) return ini_set("IPOD", "REDUCEMOTION", !!v);
    if (!strcmp(name, "home") && v >= 0 && v <= 1) return ini_set("IPOD", "HOME", v);
    if (!strcmp(name, "songartist") && v >= 0 && v <= 3) return ini_set("IPOD", "SONGARTIST", v);
    if (!strcmp(name, "songlength") && v >= 0 && v <= 2) return ini_set("IPOD", "SONGLENGTH", v);
    if (!strcmp(name, "night") && v >= 0 && v <= 2) return ini_set("Q2POD", "NIGHTSHIFT", v);
    if (!strcmp(name, "nightk") && v >= 2000 && v <= 5000 && !(v % 100)) return ini_set("Q2POD", "NIGHTK", v);
    if (!strcmp(name, "gapless")) return ini_set("PLAYSET", "GAPLESS", !!v); /* q2playd reads it again */
    if (!strcmp(name, "eq")) return ask_ok(PLAY, v ? "eq on" : "eq off", 3); /* q2playd's switch, EQFLAG too */
    /* Smart Crossfade on turns Gapless on with it (crossfade.c xfade_set); off leaves Gapless */
    if (!strcmp(name, "xfade")) return ini_set("Q2POD", "XFADE", !!v) | (v && ini_get("PLAYSET", "GAPLESS", 0) != 1 ? ini_set("PLAYSET", "GAPLESS", 1) : 0);
    /* Settings > Playback (rows_settings.c ringnav_audioset), each q2playd's to read again when config.ini changes
     * (docs/playd.md#the-playback-settings): stock's Play Mode page writes PLAYMODE alone (config_playmode), Memory
     * Playback MEMORYPLAY, Resume Songs RESUMEMIN (crossfade.c: 0 Off, or 20 to 120 in fives), Mono Audio and Swap L/R,
     * Max Volume (inline_slider.c IS_MAXVOL) and Default Volume's switch and level (BOOTVOLFLAG, BOOTVOLUME); the
     * player's and the DAC's own rows after them */
    if (!strcmp(name, "playmode") && v >= 0 && v <= 3) return ini_set("PLAYSET", "PLAYMODE", v);
    if (!strcmp(name, "memplay") && v >= 0 && v <= 2) return ini_set("PLAYSET", "MEMORYPLAY", v);
    if (!strcmp(name, "resumemin") && (v == 0 || (v >= 20 && v <= 120 && !(v % 5)))) return ini_set("Q2POD", "RESUMEMIN", v);
    if (!strcmp(name, "mono") && v >= 0 && v <= 1) return ini_set("Q2POD", "MONO", v);
    if (!strcmp(name, "swaplr") && v >= 0 && v <= 1) return ini_set("Q2POD", "SWAPLR", v);
    if (!strcmp(name, "maxvol") && v >= 0 && v <= 100) return ini_set("PLAYSET", "MAXVOLUME", v);
    if (!strcmp(name, "bootvol") && v >= 0 && v <= 1) return ini_set("PLAYSET", "BOOTVOLFLAG", v);
    if (!strcmp(name, "bootlevel") && v >= 0 && v <= 100) return ini_set("PLAYSET", "BOOTVOLUME", v);
    /* ReplayGain and DSD Output as stock's pages save them (config_replaygain, config_dsdoutputmode), each page's three
     * rows: REPLAYGAIN 0 Off, 1 Song (stock's "Audio"), 2 Album; DSDMODE 0 D2P, 1 DoP, 2 Native. q2playd sends the
     * player its word for each when config.ini changes (docs/playd.md#the-players-and-the-dacs-settings) */
    if (!strcmp(name, "replaygain") && v >= 0 && v <= 2) return ini_set("PLAYSET", "REPLAYGAIN", v);
    if (!strcmp(name, "dsdmode") && v >= 0 && v <= 2) return ini_set("PLAYSET", "DSDMODE", v);
    /* the DAC's three, as config_balance, config_gainmode and config_filtermode save them: BALANCE -10 to 10 (its
     * page's slider), GAIN 0 Low, 1 High, a change taken only while the music goes to the DAC, as stock's row does
     * nothing on another output; FILTER 0 Fast Roll-off, 1 Slow, 2 Low Delay Fast, 3 Low Delay Slow, its page's
     * four rows. q2playd hands each to the player, which sets the DAC (docs/playd.md#the-players-and-the-dacs-settings) */
    if (!strcmp(name, "balance") && v >= -10 && v <= 10) return ini_set("PLAYSET", "BALANCE", v);
    if (!strcmp(name, "gain") && v >= 0 && v <= 1) {
        char o[64];
        if (ask(PLAY, "output", o, sizeof o, 2) || strncmp(o, "output dac", 10) || (o[10] && o[10] != '\n')) return -1;
        return ini_set("PLAYSET", "GAIN", v);
    }
    if (!strcmp(name, "filter") && v >= 0 && v <= 3) return ini_set("PLAYSET", "FILTER", v);
    /* Settings > Battery (today's Power page): q2sysd reads these again at a change of config.ini (docs/sysd.md),
     * q2playd CARMODE for its kept queue (docs/playd.md) */
    if (!strcmp(name, "chargelimit") && v >= 0 && v <= 1) return ini_set("Q2POD", "CHARGELIMIT", v);
    if (!strcmp(name, "standby") && v >= 0 && v <= 1) return ini_set("SYSSET", "STANDBYMODE", v);
    if (!strcmp(name, "autooff") && v >= 0 && v <= 4) return ini_set("SYSSET", "SAVEPOWERMODE", v);
    if (!strcmp(name, "carmode") && v >= 0 && v <= 1) return ini_set("SYSSET", "CARMODE", v);
    if (!strcmp(name, "ahead") && v >= 0 && v <= 3) return ini_set("Q2POD", "AHEAD", v); /* Download Ahead: q2playd's */
    if (!strcmp(name, "standbylimit") && v >= 0 && v <= 3) return ini_set("Q2POD", "STANDBYLIMIT", v); /* 1, 8, 24 h */
    /* the Sleep Timer, stock's sleepshutdown_page: its hours and minutes as minutes, 0 off, up to 23:59; q2sysd's to
     * count, in RAM as stock keeps it (docs/sysd.md#the-sleep-timer) */
    if (!strcmp(name, "sleep") && v >= 0 && v <= 23 * 60 + 59) {
        if (v) snprintf(cmd, sizeof cmd, "sleep %d", v * 60);
        return ask_ok(SYS, v ? cmd : "sleep off", 3);
    }
    /* USB DAC Charging, as usb_charge.c dac_click writes it, with dac_default's mark that the choice is the owner's
     * (written first, so q2sysd never reads the choice without it) */
    if (!strcmp(name, "dacharge") && v >= 0 && v <= 1) return ini_set("Q2POD", "DACCHARGEOWN", 1) | ini_set("PLAYSET", "USBDAC_CHARGE", v);
    /* Settings > Controls: Wake (q2sysd's Centre, q2ui's other keys); Buttons Lock as rows_settings.c lock_set saves
     * it, stock's LOCKMODE 2 (the buttons) and then LOCKFLAG, so no reader sees the flag on with another mode (q2ui's
     * sidekeys.c honours it at each dark press); the Clicker as clicker.c clicker_step saves its row's four values,
     * 0 Off (Key Tone off, the output left), 1 Speaker, 2 Headphones, 3 Both, which click() below reads at each
     * click; Wheel Sensitivity (playback.c wheel_pct: 10 to 200 in tens), for whoever reads the wheel (q2ui) */
    if (!strcmp(name, "wake") && v >= 0 && v <= 1) return ini_set("Q2POD", "WAKEDOUBLE", v);
    if (!strcmp(name, "lock") && v >= 0 && v <= 1) return ini_set("SYSSET", "LOCKMODE", 2) | ini_set("SYSSET", "LOCKFLAG", v);
    if (!strcmp(name, "clicker") && v >= 0 && v <= 3) {
        static const int stored[] = {0, 1, 2, 0}; /* the row's Off, Speaker, Headphones, Both as [IPOD] CLICKER */
        return ini_set("SYSSET", "KEYTONE", v != 0) | (v ? ini_set("IPOD", "CLICKER", stored[v]) : 0);
    }
    if (!strcmp(name, "wheel") && v >= 10 && v <= 200 && !(v % 10)) return ini_set("Q2POD", "WHEELSENSITIVITY", v);
    if (!strcmp(name, "bright") && v >= 0 && v <= 100) {
        snprintf(cmd, sizeof cmd, "brightness %d", v);
        return ask_ok(SYS, cmd, 3) | ini_set("SYSSET", "LIGHTNESS", v);
    }
    /* Settings > Display's other rows (patch/nav/settings_display.c ringnav_display): stock's Screen Off Time, its
     * page's six rows (systemset_lighttime_page_init's 0 to 5), which q2sysd reads again (docs/sysd.md#the-screen-off-
     * time); Smart Awake, Appearance's Accent (the theme's own values, assets/themes/oled/theme.xml: after the ACCENTS
     * rows, Blue 10 and Arterial 11), Battery (the theme offers icon 0 and percent 1) and Track Time, stock's Enlarged
     * Album Art and Cover Flow's Fast Navigation and Position, all q2ui's to read */
    if (!strcmp(name, "lighttime") && v >= 0 && v <= 5) return ini_set("SYSSET", "LIGHTTIME", v);
    if (!strcmp(name, "keeplit") && v >= 0 && v <= 1) return ini_set("IPOD", "KEEPLIT", v);
    if (!strcmp(name, "accent") && v >= 10 && v <= 11) return ini_set("IPOD", "OLED_ACCENT", v);
    if (!strcmp(name, "battery") && v >= 0 && v <= 1) return ini_set("IPOD", "BATTERY", v);
    if (!strcmp(name, "nptime") && v >= 0 && v <= 1) return ini_set("IPOD", "NPTIME", v);
    if (!strcmp(name, "covermode") && v >= 0 && v <= 1) return ini_set("PLAYSET", "COVERMODE", v);
    if (!strcmp(name, "biglib") && v >= 0 && v <= 1) return ini_set("Q2POD", "BIGLIBRARY", v);
    if (!strcmp(name, "cfposition") && v >= 0 && v <= 1) return ini_set("Q2POD", "CFPOSITION", v);
    /* General > Date & Time: stock's Set Time Automatically (q2netd's, docs/netd.md#network-time), 24-Hour Time and
     * Time Zone, the zone page's index into the image's table (q2sysd's, docs/sysd.md#the-clock), and today's Automatic
     * Time Zone, which a zone picked by hand turns off first, as patch/nav/rows_settings.c autozone_off does */
    if (!strcmp(name, "autotime") && v >= 0 && v <= 1) return ini_set("SYSSET", "AUTOSYNCTIME", v);
    if (!strcmp(name, "clock24") && v >= 0 && v <= 1) return ini_set("SYSSET", "TIME24H", v);
    /* ponytail: nothing on VampOS reads AUTOZONE, so the switch is saved and honoured by none. Today's patch/autozone.c
     * looks the zone up after a Wi-Fi join (ipinfo.io/timezone, then ipapi.co/timezone/, plain-text IANA names over
     * HTTPS with no key, at most once a day, a failure retried at a new link 10 min on) and saves the table's entry
     * that matches it (its own name, else the one agreeing with its offsets over the next year). A q2netd lookup on
     * the image's libcurl and /etc/scrobble-ca.pem, writing TIMEZONE under config.ini's lock, would lift it; the
     * switch is on unless chosen, so it would send every VampOS Q2's public address to those two services. */
    if (!strcmp(name, "autozone") && v >= 0 && v <= 1) return ini_set("Q2POD", "AUTOZONE", v);
    if (!strcmp(name, "timezone") && v >= 0 && v < zones()) return ini_set("Q2POD", "AUTOZONE", 0) | ini_set("SYSSET", "TIMEZONE", v);
    /* General > USB, today's USB picker (patch/usb_ui.c): [Q2POD] USBPICK as usb_remember saves it, 0 Automatic, 1 Charge
     * Only, 2 Transfer Files, 3 USB Audio, 4 USB Debugging, 5 Ask Every Time, Transfer Files and USB Audio with stock's
     * own [SYSSET] USBMODE (2 storage, 1 the DAC) after it. With a cable in, a mode picked is that cable's at once, as
     * usb_pick_set's usb_switch makes it: Q2SYS/1 usb storage, usb dac, or usb adb for Charge Only and USB Debugging
     * (docs/sysd.md#the-cable); Automatic and Ask Every Time are the next cable's */
    if (!strcmp(name, "usbpick") && v >= 0 && v <= 5) {
        int r = ini_set("Q2POD", "USBPICK", v);
        if (v == 2 || v == 3) r |= ini_set("SYSSET", "USBMODE", v == 3 ? 1 : 2);
        char bat[200];
        if (!r && v >= 1 && v <= 4 && !ask(SYS, "battery", bat, sizeof bat, 2) && field_int(bat, "cable", 0) == 1)
            r = ask_ok(SYS, v == 2 ? "usb storage" : v == 3 ? "usb dac" : "usb adb", 5);
        return r;
    }
    /* General > Network: stock's DLNA switch, which q2dlnad reads every 5 s (docs/dlnad.md#on-and-off) */
    if (!strcmp(name, "dlna") && v >= 0 && v <= 1) return ini_set("SYSSET", "DLNA", v);
    /* General > Keyboard (ui/page_keyboard.c): the kind, 0 QWERTY, 1 Groups, 2 Ring, 3 Strip, and Key Sounds, the
     * keys' ticks (q2ui reads both back: a KEYBOARD absent or out of range is QWERTY, a KEYSOUND absent on) */
    if (!strcmp(name, "keyboard") && v >= 0 && v <= 3) return ini_set("Q2POD", "KEYBOARD", v);
    if (!strcmp(name, "keysound") && v >= 0 && v <= 1) return ini_set("Q2POD", "KEYSOUND", v);
    return -1; /* a name not known, or a value out of its range */
}

/* "localsend 1|0": General > Network's Wi-Fi Transfer, today's LocalSend page, which starts q2send while it is open:
 * the q2sendd service up as the page opens and down as it closes (docs/vamp-os-services.md#localsend), by runit's
 * sv, which waits for nothing (no -w) */
static int localsend(int on) {
    pid_t pid = fork();
    if (pid == 0) {
        execl(sv_cmd, sv_cmd, on ? "up" : "down", "/etc/sv/q2sendd", (char *)0);
        _exit(127);
    }
    int status = 0;
    if (pid < 0 || waitpid(pid, &status, 0) < 0) return -1;
    return WIFEXITED(status) && !WEXITSTATUS(status) ? 0 : -1;
}

/* ---- Settings > Car Remote (patch/carremote_page.c, docs/gate.md#car-remote) ----
 * What the page shows is coda-rc's files, read as the payload's page reads them: the peers file (a phone's id, its
 * key, its name and when it paired: 76 bytes a phone), /tmp/coda-rc.online (the phones connected: id and link, 0
 * Wi-Fi, 1 Bluetooth), the seen file (id and when each was last connected), /tmp/coda-rc.ble (while a Bluetooth scan
 * finds the Q2), /tmp/coda-rc.iroh (q2-iroh's "id HEX" and "relay URL") and /tmp/coda-rc.qr (the code Pair a Phone
 * shows, which the daemon takes for the next pairing). /tmp/q2ui.car carries them without the keys; Rename and Forget
 * rewrite the peers file whole as the page does, and the daemon follows it within a second. */
#define CR_PEERS "/mnt/data/coda-rc/peers"
#define CR_SEEN "/mnt/data/coda-rc/seen"
#define CR_ONLINE "/tmp/coda-rc.online"
#define CR_BLE "/tmp/coda-rc.ble"
#define CR_IROH "/tmp/coda-rc.iroh"
#define CR_QR "/tmp/coda-rc.qr"
#define CR_REC 76 /* coda_rc.c crc_peers_save: id[8] ltk[32] name[32] created[4], little-endian */
#define CR_MAX 8
static int car_pairing; /* between carpair and carpairend: Pair a Phone is up, so a spent code is made again */

static int read_bytes(const char *rel, void *buf, size_t room) {
    FILE *f = fopen(path(rel), "rb");
    if (!f) return 0;
    int n = (int)fread(buf, 1, room, f);
    fclose(f);
    return n;
}
static unsigned le32(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (unsigned)p[3] << 24; }

/* A new code in CR_QR, drawn as the page draws it (carremote_page.c cr_qr_code): six digits from /dev/urandom, a
 * draw past the last whole million taken again; none without randomness */
static void car_code(void) {
    unsigned v = 0xffffffffu;
    FILE *r = fopen(path("/dev/urandom"), "rb");
    for (int i = 0; r && i < 8 && v >= 4294000000u; ++i)
        if (fread(&v, sizeof v, 1, r) != 1) v = 0xffffffffu, i = 8;
    if (r) fclose(r);
    if (v >= 4294000000u) return;
    char line[8], tmp[720];
    snprintf(line, sizeof line, "%06u\n", v % 1000000);
    snprintf(tmp, sizeof tmp, "%s.new", path(CR_QR));
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    int ok = fputs(line, f) >= 0;
    if (fclose(f) || !ok || rename(tmp, path(CR_QR))) unlink(tmp);
}

/* The peers file with phone hex's record renamed (name) or taken out (name 0: Forget), written whole beside itself and
 * renamed, as carremote_page.c cr_rewrite does; -1 when it could not be */
static int car_rewrite(const char *hex, const char *name) {
    unsigned char b[CR_MAX * CR_REC], id[8];
    for (int i = 0; i < 8; ++i)
        if (sscanf(hex + 2 * i, "%2hhx", &id[i]) != 1) return -1;
    int n = read_bytes(CR_PEERS, b, sizeof b) / CR_REC, i = 0, r = -1; /* -1: no such phone */
    while (i < n && memcmp(b + i * CR_REC, id, 8)) ++i;
    if (i < n) {
        unsigned char *rec = b + i * CR_REC;
        if (name) memset(rec + 40, 0, 32), snprintf((char *)rec + 40, 32, "%s", name);
        else memmove(rec, rec + CR_REC, (size_t)(n - i - 1) * CR_REC), --n;
        char tmp[720];
        snprintf(tmp, sizeof tmp, "%s.new", path(CR_PEERS));
        int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600); /* the keys': the owner's alone */
        FILE *f = fd < 0 ? 0 : fdopen(fd, "wb");
        if (fd >= 0 && !f) close(fd);
        if (f) {
            int ok = fwrite(b, CR_REC, (size_t)n, f) == (size_t)n;
            if (fflush(f) || fsync(fileno(f))) ok = 0;
            if (fclose(f)) ok = 0;
            r = ok && !rename(tmp, path(CR_PEERS)) ? 0 : -1;
            if (r) unlink(tmp);
        }
    }
    memset(b, 0, sizeof b); /* the keys were in it */
    return r;
}

/* /tmp/q2ui.car: "on N" (the switch), "ble N", "code CODE" (- with none), "iroh ID" and "relay URL" (- unknown),
 * "addr A.B.C.D" (the Wi-Fi address, - with none), then "ID ONLINE LINK CREATED SEEN NAME" a phone in the peers
 * file's order: ID 16 hex digits, CREATED and SEEN seconds since 1970 (0 unknown), NAME escaped as the lists' */
static char last_car[ROOM];
static void car_tick(const char *net) {
    unsigned char b[CR_MAX * CR_REC], on[(CR_MAX + 1) * 9], seen[CR_MAX * 12];
    char out[ROOM], raw[400] = "", id[72] = "-", relay[200] = "-", code[8] = "-", addr[40], e[80], one[200];
    if (car_pairing && access(path(CR_QR), F_OK)) car_code(); /* a pairing on its code ended: a new one shown */
    int k = read_bytes(CR_QR, raw, 7);
    if (k >= 6 && strspn(raw, "0123456789") == 6) snprintf(code, sizeof code, "%.6s", raw);
    raw[read_bytes(CR_IROH, raw, sizeof raw - 1)] = 0;
    for (char *l = raw; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : 0) {
        if (!strncmp(l, "id ", 3)) snprintf(id, sizeof id, "%.*s", (int)strcspn(l + 3, "\n"), l + 3);
        if (!strncmp(l, "relay ", 6)) snprintf(relay, sizeof relay, "%.*s", (int)strcspn(l + 6, "\n"), l + 6);
    }
    if (!field(net, "ip", addr, sizeof addr) || !*addr) snprintf(addr, sizeof addr, "-");
    size_t len = (size_t)snprintf(out, sizeof out, "on %d\nble %d\ncode %s\niroh %s\nrelay %s\naddr %s\n",
                                  ini_get("Q2POD", "CARREMOTE", 0) == 1, !access(path(CR_BLE), F_OK), code, id, relay, addr);
    int n = read_bytes(CR_PEERS, b, sizeof b) / CR_REC, m = read_bytes(CR_ONLINE, on, sizeof on) / 9,
        s = read_bytes(CR_SEEN, seen, sizeof seen) / 12;
    for (int i = 0; i < n; ++i) {
        const unsigned char *r = b + i * CR_REC;
        int online = 0, link = 0;
        unsigned when = 0;
        char name[33], hex[17];
        for (int j = 0; j < m; ++j)
            if (!memcmp(on + j * 9, r, 8)) online = 1, link = on[j * 9 + 8];
        for (int j = 0; j < s; ++j)
            if (!memcmp(seen + j * 12, r, 8)) when = le32(seen + j * 12 + 8);
        for (int j = 0; j < 8; ++j) snprintf(hex + 2 * j, 3, "%02x", r[j]);
        memcpy(name, r + 40, 32), name[32] = 0, escaped(e, sizeof e, name);
        int w = snprintf(one, sizeof one, "%s %d %d %u %u %s\n", hex, online, link, le32(r + 72), when, e);
        if (len + (size_t)w >= sizeof out) break;
        memcpy(out + len, one, (size_t)w + 1), len += (size_t)w;
    }
    memset(b, 0, sizeof b); /* the keys were in it */
    put("/tmp/q2ui.car", out, last_car, sizeof last_car);
}

static int hex16(const char *s) { return strspn(s, "0123456789abcdefABCDEF") == 16 && (!s[16] || s[16] == ' '); }

/* Key Tone (clicker.c clicker_route, docs/gate.md#key-tone): Off ([SYSSET] KEYTONE not 1) nothing; [IPOD] CLICKER 0
 * Both, the click mixed into what q2player plays (Q2PLAY/1 click) and the buzzer (Q2SYS/1 click); 1 Speaker, the
 * buzzer alone and only while nothing listens (no jack plugged and the music on the DAC); 2 Headphones, the player's
 * alone. kind 0 is a turn's (the wheel's click), 1 a press's (a button's), 2 a game's alert (engine.c eng_sfx's
 * ENG_SFX_ALERT, clicker.c's beep); the buzzer has one sound, its click, for all three. */
static int listening; /* a jack plugged or another output: the tick's */
static unsigned long long clicked; /* when the buzzer's last click was sent to q2sysd */
static void click(int kind) {
    static const char *const sound[] = {"click wheel", "click button", "click beep"};
    if (ini_get("SYSSET", "KEYTONE", 0) != 1) return;
    int mode = ini_get("IPOD", "CLICKER", 0);
    if (mode == 0 || mode == 2) ask_ok(PLAY, sound[kind], 1);
    if ((mode == 0 || (mode == 1 && !listening)) && !ask_ok(SYS, "click", 1)) clicked = now_ms();
}

/* ---- a keyboard's key tick (docs/gate.md#a-keys-tick) ----
 * "tick HZ MS" (ui/kb.c ui_keytick): a key's short pitched tick by a press's route above, the buzzer's part played
 * on the buzzer itself through stock's PWM driver as Find My Vamp's jingle is (patch/findmy_tune.h: channel 1, pin
 * PC01), at 15% duty, never the MCU's fixed click. The player cannot pitch one, so Headphones and Both send it
 * Q2PLAY/1 "click button" in its place. The buzzer's thread sounds it and ends it MS later on a timed wait, so the
 * loop never waits on it; one asked for while one sounds, or within CLICK_MS of a click sent to the MCU, is dropped.
 * The channel is always given back: at the end of each tick, at TERM, and at q2gate's start, so a start after a
 * death mid-tick silences a buzzer left sounding. Find My Vamp (q2sysd's jingle, how a lost Q2 is found) is never
 * cut: its worker holds the buzzer's mark, an exclusive flock(2) on BUZZER_LOCK, while it plays, and a tick, and
 * the start's release, take the mark without waiting first and touch nothing when it is held. The driver cannot be
 * asked who has the channel (its four ioctls set, none reads back), and the kernel lets a flock go when its holder
 * dies, so the mark is never stale. A tick holds it while it sounds, which the jingle's start waits out. */
#define PWM_RELEASE 0x80045016u /* soc_pwm.ko's ioctls, as findmy_tune.h names them */
#define PWM_REQUEST 0x8001500bu
#define PWM_CONFIG 0x80185021u
#define PWM_LEVEL 0xc004502cu
#define PWM_CH 1 /* the buzzer's channel, pin PC01 */
#define TICK_DUTY 15
#define TICK_HZ_MIN 800
#define TICK_HZ_MAX 4000
#define TICK_MS_MAX 20
/* ponytail: the MCU's click was never timed on the Q2, so a tick is kept off the buzzer this long after a click is
 * sent to q2sysd, a guess at its length; a scope on the buzzer's pin would set it. */
#define CLICK_MS 30
#define BUZZER_LOCK "/run/vamp/buzzer.lock"
static int bz_lock = -1; /* the mark's fd, -1 without one: then nothing can be told, and a tick plays */
static char pwm_dev[300];  /* the driver's node under --root: the buzzer's thread cannot use path() */
static int tick_slow = 1;  /* --tick-slow N: each tick lasts N times its MS, for test/gate.py to act while one sounds */
static struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    unsigned hz, ms;   /* the tick asked for, hz 0 none */
    int sounding, quit; /* from the ask until the channel is given back; TERM's */
} bz = {.mu = PTHREAD_MUTEX_INITIALIZER};

static int pwm_level(int fd, int ch, unsigned duty) {
    unsigned a[2] = {(unsigned)ch, duty};
    return ioctl(fd, PWM_LEVEL, a);
}
/* the pin driven low and the channel given back, whoever had it */
static void pwm_quiet(int fd, int ch) {
    pwm_level(fd, ch, 0);
    ioctl(fd, PWM_RELEASE, (unsigned long)ch);
}
static void *buzzer(void *unused) {
    (void)unused;
    pthread_mutex_lock(&bz.mu);
    for (;;) {
        while (!bz.hz && !bz.quit) pthread_cond_wait(&bz.cv, &bz.mu);
        if (bz.quit) break;
        unsigned hz = bz.hz, ms = bz.ms;
        bz.hz = 0;
        pthread_mutex_unlock(&bz.mu);
        /* as fm_take and fm_note: let go of the channel the MCU's click leaves marked as working, take it, its pitch,
         * then the level */
        char pin[12] = "PC01";
        int marked = bz_lock < 0 || !flock(bz_lock, LOCK_EX | LOCK_NB); /* else the jingle plays: dropped */
        int fd = marked ? open(pwm_dev, O_RDWR | O_CLOEXEC) : -1, ch = -1;
        if (fd >= 0 && (ioctl(fd, PWM_RELEASE, (unsigned long)PWM_CH), (ch = ioctl(fd, PWM_REQUEST, pin)) >= 0)) {
            unsigned c[6] = {1, 0, 0, hz, 100, (unsigned)ch};
            if (ioctl(fd, PWM_CONFIG, c) < 0 || pwm_level(fd, ch, TICK_DUTY) < 0) ms = 0;
        } else
            ms = 0;
        struct timespec end;
        clock_gettime(CLOCK_MONOTONIC, &end);
        end.tv_sec += ms / 1000, end.tv_nsec += (long)(ms % 1000) * 1000000;
        if (end.tv_nsec >= 1000000000) ++end.tv_sec, end.tv_nsec -= 1000000000;
        pthread_mutex_lock(&bz.mu);
        while (!bz.quit && pthread_cond_timedwait(&bz.cv, &bz.mu, &end) != ETIMEDOUT) {}
        pthread_mutex_unlock(&bz.mu);
        if (ch >= 0) pwm_quiet(fd, ch);
        if (fd >= 0) close(fd);
        if (marked && bz_lock >= 0) flock(bz_lock, LOCK_UN);
        pthread_mutex_lock(&bz.mu);
        bz.sounding = 0;
    }
    pthread_mutex_unlock(&bz.mu);
    return 0;
}
/* the buzzer's part of a tick: dropped while one sounds or a click may */
static void buzz(unsigned hz, unsigned ms) {
    if (now_ms() < clicked + CLICK_MS) return;
    pthread_mutex_lock(&bz.mu);
    if (!bz.sounding) bz.hz = hz, bz.ms = ms * (unsigned)tick_slow, bz.sounding = 1, pthread_cond_signal(&bz.cv);
    pthread_mutex_unlock(&bz.mu);
}
/* click 1's route, the buzzer's part pitched */
static void key_tick(unsigned hz, unsigned ms) {
    if (ini_get("SYSSET", "KEYTONE", 0) != 1) return;
    int mode = ini_get("IPOD", "CLICKER", 0);
    if (mode == 0 || mode == 2) ask_ok(PLAY, "click button", 1);
    if (mode == 0 || (mode == 1 && !listening)) buzz(hz, ms);
}
/* "tick HZ MS", each a plain decimal of at most six digits, one space apart and nothing after, in range: 1 and the
 * two; 0 for anything else, which is dropped, never clamped */
static int decimal(const char **s, unsigned *v) {
    int n = 0;
    for (*v = 0; **s >= '0' && **s <= '9' && n < 7; ++n) *v = *v * 10 + (unsigned)(*(*s)++ - '0');
    return n > 0 && n < 7;
}
static int tick_words(const char *l, unsigned *hz, unsigned *ms) {
    const char *s = l + 5;
    return !strncmp(l, "tick ", 5) && decimal(&s, hz) && *s++ == ' ' && decimal(&s, ms) && !*s &&
           *hz >= TICK_HZ_MIN && *hz <= TICK_HZ_MAX && *ms >= 1 && *ms <= TICK_MS_MAX;
}
static unsigned tick_hz, tick_ms; /* the pass's last tick, played at the pass's end */

/* Streaming > Configuration's Show in Streaming (patch/stream_config.c svc_toggle): [Q2POD] STREAMHIDE, the hidden
 * services' keys comma separated (a fixed row's upper case TIDAL, SPOTIFY, DOWNLOADS, RADIO, AIRPLAY, or a card app's
 * lower case id), key taken out (hide 0) or added at the end (hide 1) as csv_toggle does, within SVC_LINE (200) bytes,
 * stock's config line. The read and the write are two steps, as the payload's are; the write is q2ini_set's. */
#define SVC_LINE 200
static int stream_hide(const char *key, int hide) {
    char list[SVC_LINE + 1] = "", head[] = "[Q2POD]", out[SVC_LINE + 1];
    char *t = read_all(path("/mnt/data/config.ini"));
    int in = 0;
    for (char *l = t; l && *l;) {
        size_t len = strcspn(l, "\n");
        if (*l == '[') in = !strncmp(l, head, strlen(head));
        else if (in && !strncmp(l, "STREAMHIDE=", 11)) snprintf(list, sizeof list, "%.*s", (int)(len - 11), l + 11);
        l += len + (l[len] == '\n');
    }
    free(t);
    size_t n = strlen(key), k = 0, found = 0;
    *out = 0;
    for (char *p = list, *e; *p; p = e + (*e == ',')) {
        e = p + strcspn(p, ",");
        if ((size_t)(e - p) == n && !strncmp(p, key, n)) { found = 1; continue; }
        k += (size_t)snprintf(out + k, sizeof out - k, "%s%.*s", k ? "," : "", (int)(e - p), p);
    }
    if (found == (size_t)hide) return 0; /* already so */
    if (hide) {
        if (k + !!k + n >= SVC_LINE) return -1;
        snprintf(out + k, sizeof out - k, "%s%s", k ? "," : "", key);
    }
    return q2ini_set(path("/mnt/data/config.ini"), "Q2POD", "STREAMHIDE", out) < 0 ? -1 : 0;
}

/* "set folderroot NAME": Playback > Library > Folders' Folder Root, [Q2POD] FOLDERROOT, as patch/nav/rows_settings.c
 * offers it (root_next, root_dir): a folder at the card's top that is there, not a dot-name, with no '/' and no space
 * at either end, at most ROOT_MAX bytes (stock's config.ini line could not keep more); "" the card itself. q2libd
 * reads it back (Q2LIB/1 media kind=root). A pipe line is 80 bytes, so a name here is at most 64. */
#define ROOT_MAX 200
static int folder_root(const char *name) {
    size_t n = strlen(name);
    struct stat sb;
    char rel[220];
    if (n && (n > ROOT_MAX || name[0] == '.' || name[0] == ' ' || name[n - 1] == ' ' || strchr(name, '/'))) return -1;
    snprintf(rel, sizeof rel, "/mnt/mmc/%s", name);
    if (n && (stat(path(rel), &sb) || !S_ISDIR(sb.st_mode))) return -1;
    return q2ini_set(path("/mnt/data/config.ini"), "Q2POD", "FOLDERROOT", name) < 0 ? -1 : 0;
}

static void line(char *l) {
    char word[16], mac[18], word40[41];
    int v;
    if (!strcmp(l, "set folderroot") || !strncmp(l, "set folderroot ", 15)) {
        if (folder_root(l[14] ? l + 15 : "")) say("set folderroot %s refused", l[14] ? l + 15 : "");
    } else if (sscanf(l, "set %15s %d", word, &v) == 2) {
        if (set(word, v)) say("set %s %d refused", word, v);
    } else if (sscanf(l, "click %d", &v) == 1) {
        click(v == 2 ? 2 : v != 0);
    } else if (!strncmp(l, "tick ", 5)) {
        unsigned hz, ms;
        if (tick_words(l, &hz, &ms)) tick_hz = hz, tick_ms = ms; /* the last of the pass wins */
        return;                                                    /* nothing for the files */
    } else if (!strcmp(l, "scan")) {
        pthread_mutex_lock(&mu);
        int start = !wifi_scanning;
        wifi_scanning = 1, want_tick = 1;
        pthread_mutex_unlock(&mu);
        if (start) spawn(wifi_scan, 0);
    } else if (!strncmp(l, "join ", 5)) {
        char ssid[33];
        size_t k = 0;
        for (const char *s = l + 5; *s && k < sizeof ssid - 1; ++s) ssid[k++] = *s == '\\' && s[1] ? (*++s == 'n' ? '\n' : *s) : *s;
        ssid[k] = 0;
        if (*ssid) wifi_join(ssid);
    } else if (!strcmp(l, "btscan")) {
        pthread_mutex_lock(&mu);
        int start = !bt_scanning;
        bt_scanning = 1, want_tick = 1;
        pthread_mutex_unlock(&mu);
        if (start) spawn(bt_scan, 0);
    } else if (sscanf(l, "btlink %17s", mac) == 1 && mac_ok(mac)) {
        spawn(bt_link, strdup(mac));
    } else if (sscanf(l, "btforget %17s", mac) == 1 && mac_ok(mac)) {
        char cmd[40];
        snprintf(cmd, sizeof cmd, "forget %s", mac);
        if (ask_ok(BT, cmd, 5)) say("Bluetooth: %s refused", cmd);
    } else if (sscanf(l, "streamhide %40s %d", word40, &v) == 2 && (v == 0 || v == 1) && strspn(word40, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-") == strlen(word40)) {
        if (stream_hide(word40, v)) say("streamhide %s %d refused", word40, v);
    } else if (!strcmp(l, "carpair")) { /* Pair a Phone opened: a code for the daemon's next pairing */
        car_pairing = 1;
        car_code();
    } else if (!strcmp(l, "carpairend")) { /* and closed: no code stands */
        car_pairing = 0;
        unlink(path(CR_QR));
    } else if (!strncmp(l, "carforget ", 10) && hex16(l + 10) && !l[26]) {
        if (car_rewrite(l + 10, 0)) say("Car Remote: %s not forgotten", l + 10);
    } else if (!strncmp(l, "carrename ", 10) && hex16(l + 10) && l[26] == ' ' && l[27]) {
        char name[32], hex[17];
        size_t k = 0;
        for (const char *s = l + 27; *s && k < sizeof name - 1; ++s) name[k++] = *s == '\\' && s[1] ? (*++s == 'n' ? '\n' : *s) : *s;
        name[k] = 0;
        snprintf(hex, sizeof hex, "%.16s", l + 10);
        if (car_rewrite(hex, name)) say("Car Remote: %s not renamed", hex);
    } else if (sscanf(l, "localsend %d", &v) == 1 && (v == 0 || v == 1)) {
        if (localsend(v)) say("localsend %d: sv failed", v);
    } else if (!strcmp(l, "screenoff")) {
        ask_ok(SYS, "screen off", 3);
    } else if (!strcmp(l, "wake")) {
        ask_ok(SYS, "screen on", 3);
    } else if (sscanf(l, "playkey %d", &v) == 1) {
    } else
        return;
    pthread_mutex_lock(&mu);
    want_tick = 1;
    pthread_mutex_unlock(&mu);
}

/* ---- once a second: the services asked, the files written when they changed ---- */
static char last_status[2048], last_wifi[ROOM], last_bt[ROOM];
static void tick(void) {
    char sys_jack[160] = "", sys_bat[200] = "", net[400] = "", bt[600] = "", play[2800] = "", out[160] = "", *devl = malloc(8192);
    int have_net = !ask(NET, "status", net, sizeof net, 2), have_bt = !ask(BT, "status", bt, sizeof bt, 2);
    ask(SYS, "jack", sys_jack, sizeof sys_jack, 2), ask(SYS, "battery", sys_bat, sizeof sys_bat, 2);
    char eq[60] = "";
    ask(PLAY, "now", play, sizeof play, 2), ask(PLAY, "output", out, sizeof out, 2), ask(PLAY, "eq", eq, sizeof eq, 2);
    char state[24] = "", kind[24] = "", ssid[33] = "";
    int jack = field_int(sys_jack, "po", 0) == 1 || field_int(sys_jack, "bal", 0) == 1, wired = jack && !strncmp(out, "output dac", 10);
    listening = jack || (*out && strncmp(out, "output dac", 10));
    int bton = have_bt && field_int(bt, "power", 0) == 1;
    field(bt, "state", state, sizeof state), field(bt, "kind", kind, sizeof kind);
    /* status_row.c bt_slot: nothing while the sound goes to the wire or Bluetooth is off or idle, the
     * rune dim while a device connects, the rune for a connected headset, the car's glyph for a car */
    const char *slot = wired || !bton                  ? "none"
                       : !strcmp(state, "connecting") ? "connecting"
                       : strcmp(state, "connected")   ? "none"
                       : !strcmp(kind, "car")         ? "car"
                                                      : "rune";
    char netstate[24] = "";
    field(net, "state", netstate, sizeof netstate), field(net, "ssid", ssid, sizeof ssid);
    int wifi = have_net && strcmp(netstate, "off") && *netstate;
    static const char *const picks[] = {"Automatic", "Charge Only", "Transfer Files", "USB Audio", "USB Debugging", "Ask Every Time"};
    int pick = ini_get("Q2POD", "USBPICK", 0);
    char s[2048];
    snprintf(s, sizeof s,
             "out=%s\nbt=%s\nbtbatt=%d\nrelay=none\nlock=0\nsync=0\nsyncpm=0\noffline=0\nnet=1\nclock24=%d\n"
             "wifi=%d\nbton=%d\nbtbusy=0\nairplay=0\ncar=%d\nsmart=%d\neq=%d\nusb=%s\ncable=%d\nbright=%d\nvol=%d\nvolmax=%d\n",
             wired ? "wire" : "other", slot, -1, /* demo tells no battery: the rune alone */
             ini_get("SYSSET", "TIME24H", 1) != 0, wifi, bton, ini_get("Q2POD", "CARREMOTE", 0) == 1,
             ini_get("Q2POD", "SMARTWIFI", 0) == 1, field_int(eq, "on", 0) == 1, picks[pick >= 0 && pick < 6 ? pick : 0], field_int(sys_bat, "cable", 0) == 1,
             ini_get("SYSSET", "LIGHTNESS", 50), field_int(play, "volume", 0), ini_get("PLAYSET", "MAXVOLUME", 100));
    put("/tmp/q2ui.status", s, last_status, sizeof last_status);

    pthread_mutex_lock(&mu);
    if (join.state == 1 && wifi && !strcmp(ssid, join.ssid) && !strcmp(netstate, "connected")) join.state = 2;
    if (join.state == 1 && now_ms() >= join.at + JOIN_MS) join.state = 3;
    char w[ROOM], b[ROOM], e[80], one[160];
    size_t n = (size_t)snprintf(w, sizeof w, "scan %d\n", wifi_scanning);
    for (int pass = 0; wifi && pass < 2; ++pass)
        for (int i = 0; i < n_nets; ++i) {
            int st = !strcmp(nets[i].ssid, join.ssid) ? join.state : !strcmp(nets[i].ssid, ssid) && !strcmp(netstate, "connected") ? 2 : 0;
            if ((pass == 0) != (st != 0)) continue;
            escaped(e, sizeof e, nets[i].ssid);
            int k = snprintf(one, sizeof one, "%d %d %d %s\n", nets[i].level, nets[i].lock, st, e);
            if (n + (size_t)k >= sizeof w) break;
            memcpy(w + n, one, (size_t)k + 1), n += (size_t)k;
        }
    int scanning = bt_scanning;
    want_tick = 0;
    pthread_mutex_unlock(&mu);
    put("/tmp/q2ui.wifi", w, last_wifi, sizeof last_wifi);

    n = (size_t)snprintf(b, sizeof b, "scan %d\n", scanning);
    if (devl && bton && !ask(BT, "devices", devl, 8192, 2))
        for (int pass = 0; pass < 2; ++pass) /* the paired first, as stock lists them */
            for (char *l = devl; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : 0) {
                char mac[18], name[65], en[140];
                if (strncmp(l, "device ", 7) || !field(l, "addr", mac, sizeof mac) || !mac_ok(mac)) continue;
                int paired = field_int(l, "paired", 0) == 1;
                if ((pass == 0) != paired) continue;
                field(l, "name", name, sizeof name), escaped(en, sizeof en, name);
                int k = snprintf(one, sizeof one, "%d %d %s %s\n", paired, field_int(l, "connected", 0) == 1 ? 2 : 0, mac, en);
                if (k <= 0 || n + (size_t)k >= sizeof b) break;
                memcpy(b + n, one, (size_t)k + 1), n += (size_t)k;
            }
    free(devl);
    put("/tmp/q2ui.bt", b, last_bt, sizeof last_bt);
    car_tick(net);
}

static volatile sig_atomic_t stopping;
static void on_term(int s) { (void)s, stopping = 1; }

int main(int argc, char **argv) {
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--root") && i + 1 < argc) snprintf(root, sizeof root, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--sv") && i + 1 < argc) snprintf(sv_cmd, sizeof sv_cmd, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--tick-slow") && i + 1 < argc && atoi(argv[i + 1]) >= 1 && atoi(argv[i + 1]) <= 1000) tick_slow = atoi(argv[++i]);
        else return fprintf(stderr, "usage: q2gate [--root DIR] [--sv PATH] [--tick-slow N]\n"), 2;
    }
    /* the buzzer let go first: a q2gate that died mid-tick may have left it sounding; not while Find My Vamp holds
     * the mark, which only the jingle's worker can then hold, the dead q2gate's flock gone with it */
    mkdir(path("/run"), 0755), mkdir(path("/run/vamp"), 0755);
    snprintf(pwm_dev, sizeof pwm_dev, "%s", path("/dev/jz_pwm"));
    bz_lock = open(path(BUZZER_LOCK), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (bz_lock >= 0 && flock(bz_lock, LOCK_EX | LOCK_NB)) say("Find My Vamp plays: the buzzer left to it");
    else {
        int pwm = open(pwm_dev, O_RDWR | O_CLOEXEC);
        if (pwm >= 0) pwm_quiet(pwm, PWM_CH), close(pwm);
        if (bz_lock >= 0) flock(bz_lock, LOCK_UN);
    }
    signal(SIGPIPE, SIG_IGN), signal(SIGTERM, on_term), signal(SIGINT, on_term);
    /* the buzzer's thread, TERM and INT kept from it so they wake the loop's poll */
    pthread_condattr_t ca;
    pthread_condattr_init(&ca), pthread_condattr_setclock(&ca, CLOCK_MONOTONIC), pthread_cond_init(&bz.cv, &ca);
    sigset_t mask, old;
    sigemptyset(&mask), sigaddset(&mask, SIGTERM), sigaddset(&mask, SIGINT);
    pthread_sigmask(SIG_BLOCK, &mask, &old);
    pthread_t buzz_th;
    int buzzing = !pthread_create(&buzz_th, 0, buzzer, 0);
    pthread_sigmask(SIG_SETMASK, &old, 0);
    /* the words q2ui may send beyond demo's gate's: /tmp/q2gate.words, written whole and renamed */
    static char last_words[16];
    put("/tmp/q2gate.words", "tick\n", last_words, sizeof last_words);
    if (mkfifo(path("/run/vamp/ui.ctl"), 0600) && errno != EEXIST) say("%s: %s", path("/run/vamp/ui.ctl"), strerror(errno));
    int ctl = open(path("/run/vamp/ui.ctl"), O_RDWR | O_NONBLOCK | O_CLOEXEC); /* RDWR: no EOF when q2ui goes */
    if (ctl < 0) return say("cannot open the pipe: %s", strerror(errno)), 1;
    char in[LINE + 1];
    size_t got = 0;
    unsigned long long ticked = 0;
    say("serving q2ui's pipe");
    while (!stopping) {
        struct pollfd p = {.fd = ctl, .events = POLLIN};
        unsigned long long t = now_ms();
        int wait = want_tick ? 0 : (int)(ticked + TICK_MS > t ? ticked + TICK_MS - t : 0);
        if (poll(&p, 1, wait) < 0 && errno != EINTR) break;
        if (p.revents & POLLIN) {
            ssize_t k = read(ctl, in + got, sizeof in - 1 - got);
            if (k > 0) got += (size_t)k;
            in[got] = 0;
            char *s = in;
            for (char *nl; (nl = strchr(s, '\n'));) *nl = 0, line(s), s = nl + 1;
            got -= (size_t)(s - in);
            memmove(in, s, got + 1);
            if (got == sizeof in - 1) got = 0; /* no line is this long: dropped */
            if (tick_hz && buzzing) key_tick(tick_hz, tick_ms);
            tick_hz = 0;
        }
        t = now_ms();
        if (want_tick || t >= ticked + TICK_MS) tick(), ticked = t;
    }
    if (buzzing) { /* TERM: a tick sounding ended now, the channel given back */
        pthread_mutex_lock(&bz.mu);
        bz.quit = 1;
        pthread_cond_broadcast(&bz.cv);
        pthread_mutex_unlock(&bz.mu);
        pthread_join(buzz_th, 0);
    }
    return 0;
}
