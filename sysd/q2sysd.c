/* q2sysd: VampOS's system service (docs/vamp-os.md#who-owns-what, docs/sysd.md), its first slice: the power key,
 * the screen's light, and the battery.
 *
 *   - The power key (KEY_POWER on any input device: md-gpio-keys' power button, the PMIC's key, and the touchscreen's
 *     double tap, which hyn_touch reports as KEY_POWER while its gesture mode is on). It is the Q2's Centre button, so a
 *     press shorter than HOLD_MS lights a dark screen and leaves a lit one to q2ui (its select; q2ui asks for the screen
 *     off itself); held HOLD_MS it powers the Q2 off (POWEROFF, init's shutdown: the services stopped,
 *     the file systems unmounted), unless q2ui has taken that press (Q2SYS/1 hold drop: Buttons Lock's card's wake).
 *   - The screen: off is the light out and the touchscreen's gesture mode on, as stock's screen_action does
 *     (docs/internals.md#screen-off-and-wake); on is the light back and gestures off. The light is a backlight
 *     device's bl_power (4, FB_BLANK_POWERDOWN, then 0) where the kernel has one, else stock's PWM on PC00 through
 *     /dev/jz_pwm, which is what the Q2 has (docs/sysd.md#the-backlight). q2ui reads bl_power and drops input while
 *     it is dark (ui/ui.c dark); with the PWM there is none, and the screen events say it. Lit, it goes off once
 *     nothing has used the Q2 for stock's Screen Off Time ([SYSSET] LIGHTTIME, docs/sysd.md#the-screen-off-time): any input
 *     device's key, touch or wheel, or Q2SYS/1 awake.
 *   - The battery: the CW2015's level and voltage, the charger's state, read every BATTERY_S and at each change of
 *     the screen, written to /run/vamp/battery and told to watchers.
 *
 *   - Charge Limit (Q2POD CHARGELIMIT in config.ini, as the payload's charge_poll): charging stopped at 80% and handed
 *     back at 75% through the charger's active-low enable line, PE22.
 *   - USB modes: adb (q2adb's gadget, the default), storage (the card to the computer: the player stopped, the card
 *     unmounted, a mass-storage gadget as stock's storage_config.sh makes it) and dac (the Q2 a USB Audio 2.0 DAC for
 *     the computer: the player stopped, a UAC2 gadget as stock's uac_device_config.sh makes it, and the q2dacloop
 *     service up to carry its audio to the DAC, docs/dacloop.md) and car (Car Audio: today's Vamp's q2car shows the
 *     host an iPhone and q2-iap decides whether it is a car, docs/car-audio-os.md; anything else is back to adb), and
 *     back.
 *   - The cable (docs/sysd.md#the-cable): ac/online read every CABLE_MS; a cable in starts the mode the USB setting
 *     ([Q2POD] USBPICK, the payload's, patch/usb_ui.c) names, Automatic's iPhone ending in storage for a computer,
 *     and a cable out is adb again.
 *   - Standby: the screen off, the music paused, Wi-Fi off, then the kernel's suspend (/sys/power/state mem) until a
 *     wake source (the power key) resumes it; then the screen on. Stock's Auto Standby and Auto Power Off
 *     ([SYSSET] STANDBYMODE, SAVEPOWERMODE, docs/sysd.md#auto-standby-and-auto-power-off): Standby, or the power off,
 *     once the Q2 is unused that long, counted as stock's check_to_poweroption counts (music, Car Audio and USB
 *     storage hold both, any cable holds Standby); Auto Power Off with a cable in waits on the charge first. A running
 *     card app whose /tmp/q2-<id>.state says hold=1 makes both times whole again (docs/sysd.md#a-card-apps-hold).
 *   - The Sleep Timer (docs/sysd.md#the-sleep-timer): stock's timed power off, held in RAM as stock holds it, ending
 *     as Auto Power Off ends whatever plays.
 *   - The jacks (docs/sysd.md#the-jacks): PA07 and PA08 read each second, an unplug counted once it lasts and pausing
 *     music that plays.
 *   - Heat (docs/sysd.md#heat): today's Vamp's overheat guardian, its core and PMIC reader linked in from patch/, its
 *     warnings told and shown through Q2UI/1, its power-off done here; not on a card boot, where today's q2guard runs.
 *   - A low battery (docs/sysd.md#a-low-battery): stock's warning under 16% and its power off after five readings at
 *     3400 mV or 0% with no cable.
 *   - The watchdog (docs/sysd.md#the-watchdog): /dev/jz_watchdog started at 60 s and fed each second, stopped across
 *     Standby and at a clean end.
 *
 * Q2SYS/1 on /run/vamp/sys.sock (docs/platform/system.md): screen on|off|toggle, brightness P, battery, usb, usb adb|storage|dac|car,
 * standby, power off, reboot, sleep, sleep SECONDS|off, heat, heat cancel, jack, hold drop, watch, caps.
 * --root prefixes every path, --poweroff and --reboot name the commands, --heat-file F gives the temperature in place of the PMIC and --time-scale N runs Auto Standby's, Auto Power Off's
 * and the Sleep Timer's times N times faster, and --app-uid UID names the owner of an API 0 app's files (root, 0, on a
 * Q2), for test/sysd.py. */
#define _GNU_SOURCE
#include <dirent.h>
#include <ftw.h>
#include <pthread.h>
#include <sys/wait.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "q2perm.h" /* perm/: the permission check */
/* patch/: the overheat guardian's decisions and the PMIC's reader (Q2GUARD_HOST). Its header also declares q2guard.c's
 * own helpers, which q2sysd has its own of: renamed out of the way, as the core uses none of them. */
#define now_ms q2guard_now_ms
#define read_int q2guard_read_int
#define slurp q2guard_slurp
#include "q2guard.h"
#undef now_ms
#undef read_int
#undef slurp

#define HOLD_MS 3000    /* the power key held this long powers off */
#define BATTERY_S 30    /* the battery read this often */
#define INPUTS 8        /* input devices watched */
#define CLIENTS 8       /* Q2SYS/1 connections */
#define RESCAN_MS 10000 /* input devices looked for again this often while none has the power key */
#define CHARGE_STOP 80   /* Charge Limit's stop and resume levels (the payload's CHARGE_STOP, CHARGE_RESUME) */
#define CHARGE_RESUME 75
#define PE22 150         /* the charger's active-low enable: port E (gpiochip4, base 128) line 22 */
#define CABLE_MS 1000    /* ac/online read this often: the cable's in and out (no event reaches userspace, docs/usb.md);
                          * config.ini's Screen Off Time and the idle time looked at as often */

static char root[256], poweroff_cmd[256] = "/sbin/poweroff", reboot_cmd[256] = "/sbin/reboot";

static char *path(const char *rel) {
    static char b[4][400];
    static int i;
    i = (i + 1) & 3;
    snprintf(b[i], sizeof b[i], "%s%s", root, rel);
    return b[i];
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
    static const char name[] = "q2sysd: ";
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

static int read_int(const char *p, int *v) {
    char b[32];
    FILE *f = fopen(p, "r");
    int ok = f && fgets(b, sizeof b, f);
    if (f) fclose(f);
    if (ok) *v = atoi(b);
    return ok ? 0 : -1;
}

static void read_word(const char *p, char *out, size_t room) {
    FILE *f = fopen(p, "r");
    out[0] = 0;
    if (f && fgets(out, (int)room, f)) out[strcspn(out, "\r\n")] = 0;
    if (f) fclose(f);
}

static int write_text(const char *p, const char *text) {
    int fd = open(p, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    int ok = write(fd, text, strlen(text)) == (ssize_t)strlen(text);
    close(fd);
    return ok ? 0 : -1;
}

/* ---- the screen ---- */

static char backlight[300]; /* the first /sys/class/backlight device, "" with none */
static int screen_on = 1;
static unsigned long long used_at; /* the last use: an input event, Q2SYS/1 awake, the screen lit, the setting changed */
static int power_fresh = 1; /* a use or a cable change since the last tick: Auto Standby's and Auto Power Off's times
                             * whole again, as stock's reset_poweroptions_timer(1, 1, 1) */

static void use_now(void) { used_at = now_ms(), power_fresh = 1; }

/* heat's (below): the guardian's state, its Cancel asked, a suspend since its last step, whether it watches */
static struct guard guard;
static int heat_cancel, heat_slept, heat_on;
static int jack_in[2]; /* the jacks' (below) */
static int wake_double; /* Wake: Double Press (the power key's, below) */
static int standby_limit; /* Standby Limit's choice, 0 to 3 (Standby's, below) */
static int car_mode; /* In-Vehicle Mode, [SYSSET] CARMODE (below) */
static int dac_charge = 1; /* USB DAC Charging's choice (charge_poll's, below) */

/* The backlight. A /sys/class/backlight device where the kernel has one (bl_power, brightness over max_brightness).
 * The Q2 has none: stock's toolSetBackLight, for the model its demo is built for (23, the constant main passes to
 * initToolsModule), drives the panel's light from PWM pin PC00 through /dev/jz_pwm, as libhardware2.so's pwm_request,
 * pwm_config and pwm_set_level send it: 10 kHz over BL_STEPS steps, lit at [SYSSET] LIGHTNESS (0 to 100) + 1 + 10, dark
 * at 0 (docs/sysd.md#the-backlight). On a card boot the channel is taken at its first use, not at the start, so the
 * light today's Vamp's demo set stays until it is asked to change it; a boot from flash lights it at the start. */
static int config_int(const char *section, const char *key, int fallback);
#define BL_PIN "PC00"
#define BL_STEPS 111 /* pwm_config's fifth word: LIGHTNESS 100 + 1 + 10 is the whole period */
#define BL_HZ 10000
#define BL_LIT(l) ((l) + 1 + 10)
#define BL_CH_STOCK 0 /* the channel stock's demo holds PC00 on (read from its handle on the owner's Q2) */
#define FB_BLANK 0x4611 /* FBIOBLANK */
#define BL_PWM_RELEASE 0x80045016 /* soc_pwm.ko's ioctls, as findmy_tune.h names them */
#define BL_PWM_REQUEST 0x8001500b
#define BL_PWM_CONFIG 0x80185021
#define BL_PWM_LEVEL 0xc004502c
static int bl_fd = -1, bl_ch = -1, bl_lightness = -1; /* the PWM's: its fd and channel once taken; LIGHTNESS in use */

static void find_backlight(void) {
    DIR *d = opendir(path("/sys/class/backlight"));
    backlight[0] = 0;
    for (struct dirent *e; d && (e = readdir(d));)
        if (e->d_name[0] != '.' && !backlight[0]) snprintf(backlight, sizeof backlight, "%s/%.60s", path("/sys/class/backlight"), e->d_name);
    if (d) closedir(d);
    int v;
    char p[340];
    snprintf(p, sizeof p, "%s/bl_power", backlight);
    if (backlight[0] && !read_int(p, &v)) screen_on = v == 0;
}

/* PC00's channel taken and configured, once: 0, or -1 with no PWM driver or a channel it will not give. A request
 * refused (the pin still held as demo left it) lets stock's channel go and asks again, and the level goes to 0
 * before CONFIG, which the driver refuses while a channel runs (findmy_tune.h). */
static int bl_take(void) {
    if (bl_ch >= 0) return 0;
    if (bl_fd < 0 && (bl_fd = open(path("/dev/jz_pwm"), O_RDWR | O_CLOEXEC)) < 0) return -1;
    char pin[12] = BL_PIN;
    int ch = ioctl(bl_fd, BL_PWM_REQUEST, pin);
    if (ch < 0) ioctl(bl_fd, BL_PWM_RELEASE, BL_CH_STOCK), ch = ioctl(bl_fd, BL_PWM_REQUEST, pin);
    if (ch < 0) return say("backlight: %s refused (%s)", BL_PIN, strerror(errno)), -1;
    unsigned zero[2] = {(unsigned)ch, 0}, c[6] = {1, 0, 0, BL_HZ, BL_STEPS, (unsigned)ch};
    ioctl(bl_fd, BL_PWM_LEVEL, zero);
    if (ioctl(bl_fd, BL_PWM_CONFIG, c) < 0) return say("backlight: config refused (%s)", strerror(errno)), ioctl(bl_fd, BL_PWM_RELEASE, ch), -1;
    bl_ch = ch;
    say("backlight: %s on channel %d", BL_PIN, ch);
    return 0;
}

static int bl_level(unsigned level) {
    if (bl_take()) return -1;
    unsigned a[2] = {(unsigned)bl_ch, level};
    return ioctl(bl_fd, BL_PWM_LEVEL, a) < 0 ? -1 : 0;
}

/* the framebuffer blanked while dark (FB_BLANK_POWERDOWN), as stock's disable_fb, and unblanked to light it */
static void fb_blank(int blank) {
    int fd = open(path("/dev/fb0"), O_RDWR | O_CLOEXEC);
    if (fd >= 0) ioctl(fd, FB_BLANK, blank ? 4 : 0), close(fd);
}

static void tell(const char *fmt, ...);
static void charge_poll(void);
static void history_tick(void);

static int set_screen(int on) {
    char p[340];
    if (backlight[0]) {
        snprintf(p, sizeof p, "%s/bl_power", backlight);
        if (write_text(p, on ? "0" : "4")) return say("cannot write %s", p), -1;
    } else if (on) { /* stock's screen_action(1): toolSetBackLight(LIGHTNESS + 1) */
        if (bl_lightness < 0) bl_lightness = config_int("SYSSET", "LIGHTNESS", 100);
        if (bl_lightness > 100) bl_lightness = 100;
        fb_blank(0);
        if (bl_level(BL_LIT(bl_lightness))) return -1;
    } else { /* screen_action(0): toolSetBackLight(0), 50 ms, disable_fb */
        if (bl_level(0)) return -1;
        usleep(50000);
        fb_blank(1);
    }
    /* the touchscreen's gestures (a double tap as KEY_POWER) while dark, as stock's double_onclick_wake */
    write_text(path("/sys/hynitron_debug/hyngescontrol"), on ? "0" : "1");
    screen_on = on;
    if (on) use_now();
    say("screen %s", on ? "on" : "off");
    tell("screen %s", on ? "on" : "off");
    return 0;
}

/* brightness 0 to 100: over a sysfs device's max_brightness, linearly; on the PWM, stock's LIGHTNESS itself (its own
 * 0 to 100 scale, so P is what Settings saves), shown at once while the screen is lit */
static int set_brightness(int pct) {
    char p[340], v[16];
    int max;
    if (pct < 0 || pct > 100) return -1;
    if (!backlight[0]) {
        if (bl_take()) return -1;
        bl_lightness = pct;
        return screen_on ? bl_level(BL_LIT(pct)) : 0;
    }
    snprintf(p, sizeof p, "%s/max_brightness", backlight);
    if (read_int(p, &max) || max <= 0) return -1;
    snprintf(v, sizeof v, "%d", (pct * max + 50) / 100);
    snprintf(p, sizeof p, "%s/brightness", backlight);
    return write_text(p, v);
}

/* ---- the battery ---- */

struct battery { int level, mv, cable; char status[24]; };
static struct battery bat = {-1, -1, -1, ""};

/* The charger's status is the kernel's text ("Not charging" has a space): on Q2SYS/1 percent-encoded as Q2PLAY/1's
 * free-text fields are (docs/platform/README.md#the-common-shape), every byte below 0x21, '%', '"', '=' and 0x7f as %XX; in the file, one
 * key=value a line, as it is. */
static void battery_text(char *out, size_t room, const char *sep, int encode) {
    static const char hex[] = "0123456789ABCDEF";
    char st[80];
    size_t j = 0;
    for (const unsigned char *p = (const unsigned char *)(bat.status[0] ? bat.status : "unknown"); *p && j + 4 < sizeof st; ++p)
        if (encode && (*p < 0x21 || *p == '%' || *p == '"' || *p == '=' || *p == 0x7f))
            st[j++] = '%', st[j++] = hex[*p >> 4], st[j++] = hex[*p & 15];
        else st[j++] = (char)*p;
    st[j] = 0;
    snprintf(out, room, "level=%d%smv=%d%sstatus=%s%scable=%d", bat.level, sep, bat.mv, sep, st, sep, bat.cable);
}

static void read_battery(void) {
    int v;
    struct battery was = bat;
    bat.level = read_int(path("/sys/devices/i2c-0/0-0062/cw2015_capacity"), &v) ? -1 : v;
    bat.mv = read_int(path("/sys/devices/i2c-0/0-0062/cw2015_voltage"), &v) ? -1 : v;
    read_word(path("/sys/class/power_supply/battery/status"), bat.status, sizeof bat.status);
    bat.cable = read_int(path("/sys/class/power_supply/ac/online"), &v) ? -1 : v;
    if (memcmp(&was, &bat, sizeof bat)) {
        char text[160], tmp[420];
        battery_text(text, sizeof text, "\n", 0);
        snprintf(tmp, sizeof tmp, "%s.q2sysd", path("/run/vamp/battery"));
        FILE *f = fopen(tmp, "w");
        if (f) {
            fprintf(f, "%s\n", text);
            if (!fclose(f)) rename(tmp, path("/run/vamp/battery"));
        }
        battery_text(text, sizeof text, " ", 1);
        tell("battery %s", text);
    }
    charge_poll();
    history_tick();
}

/* ---- a line to another service's socket (Q2PLAY/1, Q2NET/1): sent, its answer read; -1 when it is not there ---- */

static int ask(const char *sock, const char *hello, const char *line) {
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    const char *p = path(sock);
    if (strlen(p) >= sizeof a.sun_path) return -1;
    memcpy(a.sun_path, p, strlen(p) + 1);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof a)) return fd >= 0 ? close(fd), -1 : -1;
    char out[256], in[256];
    int n = snprintf(out, sizeof out, "%s\n%s\n", hello, line), ok = write(fd, out, (size_t)n) == n;
    struct pollfd pf = {.fd = fd, .events = POLLIN};
    size_t got = 0;
    while (ok && got < sizeof in - 1 && poll(&pf, 1, 2000) > 0) { /* the greeting and the answer: two lines */
        ssize_t r = read(fd, in + got, sizeof in - 1 - got);
        if (r <= 0) break;
        got += (size_t)r;
        in[got] = 0;
        char *nl = strchr(in, '\n');
        if (nl && strchr(nl + 1, '\n')) break;
    }
    close(fd);
    return ok ? 0 : -1;
}

/* a command of the system's, its path under --root (the tests' stand-ins) */
static int run_tool(const char *fmt, ...) {
    char cmd[900], rel[600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(rel, sizeof rel, fmt, ap);
    va_end(ap);
    snprintf(cmd, sizeof cmd, "%s%s", root, rel);
    int r = system(cmd);
    return WIFEXITED(r) ? WEXITSTATUS(r) : -1;
}

/* ---- Charge Limit ---- */

static int charge_limit, charge_held; /* held: charging stopped by the limit */

static int config_int(const char *section, const char *key, int fallback) {
    char line[256], head[64];
    int in = 0, v = fallback;
    snprintf(head, sizeof head, "[%s]", section);
    FILE *f = fopen(path("/mnt/data/config.ini"), "r");
    size_t k = strlen(key);
    while (f && fgets(line, sizeof line, f)) {
        if (line[0] == '[') in = !strncmp(line, head, strlen(head));
        else if (in && !strncmp(line, key, k) && line[k] == '=') v = atoi(line + k + 1);
    }
    if (f) fclose(f);
    return v;
}

/* ---- the screen off time (docs/sysd.md#the-screen-off-time) ----
 * Stock's Screen Off Time, [SYSSET] LIGHTTIME: its six choices are setlight_time's table in demo, 15 s, 30 s, 1, 2, 5
 * and 30 minutes; any other value gives 0 there, never off. Stock's file says 1; a file without the key reads as
 * that. Read again when config.ini changes, and a change starts the time again, as config_lighttime does. */
static const int LIGHT_S[] = {15, 30, 60, 120, 300, 1800};
static int light_s = 30;
static long long light_stamp = -1;
/* Auto Standby (STANDBYMODE 1: setstandby_time's 300 s, else off) and Auto Power Off (SAVEPOWERMODE 1 to 4:
 * setsavepower_time's table, 1, 3, 5 and 10 minutes, else off), read with LIGHTTIME */
static const int SAVEPOWER_S[] = {60, 180, 300, 600};
static int standby_s, savepower_s, time_scale = 1;

/* ---- the time zone (docs/sysd.md#the-clock) ----
 * Stock's [SYSSET] TIMEZONE, the zone page's index: config_init reads it with atoi and takes a value past the list as
 * 22 (Shanghai); a file without the key is a fresh /mnt/data, read as Vamp's default, UTC (tools/build.py
 * DEFAULT_TIMEZONE). The index's zone name is line index of ZONES (one name a line, made from tools/build.py's
 * TIMEZONES by tools/vampos.py zones). The zone is /run/vamp/localtime, a link to its zoneinfo file, and /etc/localtime
 * in the image a link to that, so every program's localtime() follows it (glibc reads /etc/localtime again when it
 * changes), with no TZ in anyone's environment. Set again whenever config.ini changes. */
#define ZONES "/usr/share/vamp/timezones"
#define ZONE_STOCK 22   /* config_init's for an index past the list */
#define ZONE_DEFAULT 43 /* tools/build.py DEFAULT_TIMEZONE, GMT+0 UTC */
static char zone_now[80];

static int zone_name(int index, char *out, size_t room) {
    char line[80];
    FILE *f = fopen(path(ZONES), "r");
    int i = 0, n = 0, found = -1;
    while (f && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        if (i == index) snprintf(out, room, "%s", line), found = 0;
        ++i, ++n;
    }
    if (f) fclose(f);
    if (index >= n) return -2; /* past the list */
    return found;
}

static void zone_apply(void) {
    char name[80] = "", target[120], tmp[400];
    int v = config_int("SYSSET", "TIMEZONE", ZONE_DEFAULT);
    if (v < 0 || zone_name(v, name, sizeof name) == -2) v = ZONE_STOCK, zone_name(v, name, sizeof name);
    if (!*name || strchr(name, '.') || name[0] == '/') { say("time zone %d: no zone in %s", v, ZONES); return; }
    if (!strcmp(name, zone_now)) return;
    snprintf(target, sizeof target, "/usr/share/zoneinfo/%s", name);
    if (access(path(target), R_OK)) say("time zone %s: no %s", name, target);
    snprintf(tmp, sizeof tmp, "%s", path("/run/vamp/localtime.new"));
    unlink(tmp);
    if (symlink(target, tmp) || rename(tmp, path("/run/vamp/localtime"))) { say("time zone %s: %s", name, strerror(errno)); return; }
    snprintf(zone_now, sizeof zone_now, "%s", name);
    say("time zone %d: %s", v, name);
    tell("time zone=%s", name);
}

/* The RTC holds UTC: the kernel reads it as UTC at boot (hctosys). Stock writes it after every time set, by hand or
 * from the network (toolsSetRtcTime: date -s, then hwclock -w, which today's Vamp makes -wu, docs/internals.md#clock). */
static int rtc_save(void) {
    int r = run_tool("/sbin/hwclock -w -u");
    say(r ? "rtc: hwclock failed (%d)" : "rtc: written", r);
    return r;
}
static int time_set(long long s) {
    if (run_tool("/bin/date -u -s @%lld >/dev/null", s)) return say("time set %lld: date failed", s), -1;
    say("time set %lld", s);
    tell("time set");
    rtc_save();
    return 0;
}

static void light_poll(void) {
    struct stat st;
    /* the file's inode too: q2ini_set renames a new file into place, so an on then off within a second (the same
     * size, the same second) is still another file */
    long long stamp = stat(path("/mnt/data/config.ini"), &st)
                          ? 0
                          : ((long long)st.st_mtime * 1000003 + st.st_mtim.tv_nsec) * 31 + (long long)st.st_size * 7919 + (long long)st.st_ino;
    if (stamp == light_stamp) return;
    light_stamp = stamp;
    int v = config_int("SYSSET", "LIGHTTIME", 1);
    light_s = v >= 0 && v < (int)(sizeof LIGHT_S / sizeof *LIGHT_S) ? LIGHT_S[v] : 0;
    standby_s = config_int("SYSSET", "STANDBYMODE", 0) == 1 ? 300 : 0;
    v = config_int("SYSSET", "SAVEPOWERMODE", 0);
    savepower_s = v >= 1 && v <= 4 ? SAVEPOWER_S[v - 1] : 0;
    /* Charge Limit too: the Power page's switch (q2gate's set chargelimit) takes at once, as the payload's charge_poll
     * takes a new value at its next pass */
    wake_double = config_int("Q2POD", "WAKEDOUBLE", 0) == 1; /* the power key's (below) */
    car_mode = config_int("SYSSET", "CARMODE", 0) != 0;
    dac_charge = config_int("Q2POD", "DACCHARGEOWN", 0) != 1 || config_int("PLAYSET", "USBDAC_CHARGE", 1) != 0;
    v = config_int("Q2POD", "STANDBYLIMIT", 0);
    standby_limit = v >= 0 && v <= 3 ? v : 0; /* Standby's (below) */
    int limit = config_int("Q2POD", "CHARGELIMIT", 0) == 1;
    if (limit != charge_limit) charge_limit = limit, say("charge limit %s", limit ? "on" : "off"), charge_poll();
    use_now();
    say("screen off time %d s, auto standby %d s, auto power off %d s (0: never)", light_s, standby_s, savepower_s);
    zone_apply();
}

/* the charger on (allow) or held off, through PE22 (active low: 1 holds it off) as the kernel's GPIO class gives it */
static int charger(int allow) {
    char p[300], n[16];
    snprintf(n, sizeof n, "%d", PE22);
    snprintf(p, sizeof p, "%s/gpio%d/value", path("/sys/class/gpio"), PE22);
    if (access(p, F_OK)) {
        write_text(path("/sys/class/gpio/export"), n);
        snprintf(p, sizeof p, "%s/gpio%d/direction", path("/sys/class/gpio"), PE22);
        write_text(p, "out");
        snprintf(p, sizeof p, "%s/gpio%d/value", path("/sys/class/gpio"), PE22);
    }
    if (write_text(p, allow ? "0" : "1")) return say("cannot write %s", p), -1;
    say("charging %s", allow ? "allowed" : "held at the limit");
    return 0;
}

/* USB DAC Charging ([PLAYSET] USBDAC_CHARGE; Settings > Battery; patch/usb_charge.c charge_apply): off, the charger is
 * held off while the Q2 is a USB DAC (usb dac) and handed back as it leaves, unless Charge Limit holds it. Stock's file
 * says USBDAC_CHARGE=0 though nobody chose it, so until [Q2POD] DACCHARGEOWN marks the key as the owner's the choice is
 * On, as the payload's dac_default makes it. Read with the screen off time's settings; applied on the 1 s tick. */
static int dac_held; /* charging held off for USB DAC mode */
static void dac_charge_poll(void);

static void charge_poll(void) {
    if (!charge_limit) {
        if (charge_held && (dac_held || !charger(1))) charge_held = 0;
        return;
    }
    if (bat.level < 0) return;
    if (!charge_held && bat.level >= CHARGE_STOP && !charger(0)) charge_held = 1, tell("charge held level=%d", bat.level);
    else if (charge_held && bat.level <= CHARGE_RESUME && (dac_held || !charger(1))) charge_held = 0, tell("charge allowed level=%d", bat.level);
}

/* ---- Battery History (docs/sysd.md#battery-history) ----
 * Today's Vamp's (patch/battery.c battery_tick, docs/internals.md#battery-history), in its record and its place, so a
 * history carries across the two systems. At each battery read with the cable out, the first reading starts a history
 * and a level under the last row's is a row (the time, the level); a level more than BH_REBOUND over the last row's
 * starts again (charged while powered off), and the first read after the cable comes out does too. The record is
 * battery.c's: magic, count, then (seconds since 1970, level) a row, 32-bit words, written as far as its rows go to the
 * card's .q2pod/q2-battery (temp, sync, rename). With no card copy the flash's /mnt/data/q2-battery of a release
 * before is read and copied to the card once, never written; with the card away the rows are kept here and written
 * at the first read once it is back (card_store.c's blob). A record that is short, of another magic, holding more
 * rows than it can or whose levels do not fall row by row is dropped. Within a history the level only falls, from
 * 100 at most to 1, so BH_ROWS rows always hold it. Rows are stamped at q2sysd's reads (every BATTERY_S, each second
 * under LOW_FLOOR), so a row's time is up to BATTERY_S late where the payload's charge_poll reads every 5 s. */
#define BH_CARD "/mnt/mmc/.q2pod/q2-battery"
#define BH_FLASH "/mnt/data/q2-battery" /* before today's Vamp kept it on the card */
#define BH_MAGIC 0x31484251u            /* "QBH1" */
#define BH_ROWS 100
#define BH_REBOUND 3
static struct {
    unsigned magic, n;
    struct { unsigned at, pct; } row[BH_ROWS];
} bh;
#define BH_LEN(n) ((size_t)((char *)&bh.row[n] - (char *)&bh))
static int bh_read, bh_cable, bh_held; /* held: rows newer than the card's file */

static int card_up(void) { /* the card's mount line in /proc/mounts, as q2playd and q2libd read it */
    char line[600];
    int on = 0;
    FILE *f = fopen(path("/proc/mounts"), "r");
    while (f && !on && fgets(line, sizeof line, f)) on = strstr(line, " /mnt/mmc ") != 0;
    if (f) fclose(f);
    return on;
}
static int bh_file(const char *rel, void *buf, size_t room) { /* the file's bytes into buf: its length, -1 for none */
    FILE *f = fopen(path(rel), "rb");
    if (!f) return -1;
    int n = (int)fread(buf, 1, room, f);
    fclose(f);
    return n;
}
static int bh_save(const void *buf, size_t n) { /* to the card whole: 1 when it took it */
    char tmp[420];
    mkdir(path("/mnt/mmc/.q2pod"), 0755);
    snprintf(tmp, sizeof tmp, "%s.tmp", path(BH_CARD));
    FILE *f = fopen(tmp, "wb");
    if (!f) return 0;
    int ok = fwrite(buf, 1, n, f) == n;
    if (fflush(f) || fsync(fileno(f))) ok = 0;
    if (fclose(f) || !ok || rename(tmp, path(BH_CARD))) return unlink(tmp), 0;
    return 1;
}
static void bh_load(void) {
    if (bh_read) return;
    bh_read = 1;
    int card = card_up(), len = card ? bh_file(BH_CARD, &bh, sizeof bh) : -1;
    if (len < 0 && (len = bh_file(BH_FLASH, &bh, sizeof bh)) >= 0 && card) bh_save(&bh, (size_t)len); /* copied once */
    int ok = len >= (int)BH_LEN(0) && bh.magic == BH_MAGIC && bh.n <= BH_ROWS && len >= (int)BH_LEN(bh.n);
    for (unsigned i = 0; ok && i < bh.n; ++i) ok = bh.row[i].pct && (i ? bh.row[i].pct < bh.row[i - 1].pct : bh.row[i].pct <= 100);
    if (!ok) memset(&bh, 0, sizeof bh);
}
static void history_tick(void) {
    int level = bat.level, cable = bat.cable == 1;
    if (level <= 0 || level > 100) return; /* not read */
    bh_load();
    if (bh_held && card_up() && bh_save(&bh, BH_LEN(bh.n))) bh_held = 0; /* rows kept while the card was away */
    unsigned n = bh.n;
    int unplugged = bh_cable && !cable;
    bh_cable = cable;
    if (cable) return;
    if (unplugged || !n || level > (int)bh.row[n - 1].pct + BH_REBOUND) n = 0;
    else if (level >= (int)bh.row[n - 1].pct) return;
    time_t t = time(0);
    bh.magic = BH_MAGIC;
    bh.row[n].at = t == (time_t)-1 ? 0 : (unsigned)t, bh.row[n].pct = (unsigned)level;
    bh.n = n + 1;
    if (!card_up()) bh_held = 1; /* written once the card is back; a card that refuses it takes the next row's */
    else if (bh_save(&bh, BH_LEN(bh.n))) bh_held = 0;
    tell("history at=%u level=%u rows=%u", bh.row[n].at, bh.row[n].pct, bh.n);
}

/* ---- USB modes ---- */

enum { USB_ADB, USB_STORAGE, USB_DAC, USB_CAR };
static int usb_mode;      /* USB_ADB, or the card the computer's, the Q2 its DAC, or an iPhone for a car */
static const char *const USB_NAMES[] = {"adb", "storage", "dac", "car"};
static int car_told;      /* the car's verdict told to watchers */
static int car_auto;      /* the iPhone shown for Automatic at a cable: a computer then gets the card, not adb */
static char card_dev[64]; /* the card's block device while it is shared, as /proc/mounts named it */

static int find_card(char *dev, size_t room) {
    char line[600];
    FILE *f = fopen(path("/proc/mounts"), "r");
    dev[0] = 0;
    while (f && fgets(line, sizeof line, f))
        if (strstr(line, " /mnt/mmc ")) snprintf(dev, room, "%.*s", (int)strcspn(line, " "), line);
    if (f) fclose(f);
    return dev[0] ? 0 : -1;
}

/* a gadget's attribute: configfs makes them with each directory; opened O_CREAT too, so a test's plain directory takes it */
static int gadget_write(const char *p, const char *text) {
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    int ok = write(fd, text, strlen(text)) == (ssize_t)strlen(text);
    close(fd);
    return ok ? 0 : -1;
}

static int bind_udc(const char *g);

/* stock's storage_config.sh's gadget: mass storage of one LUN, the card's block device, writable and removable */
static int storage_gadget(const char *dev) {
    char g[300], p[400];
    snprintf(g, sizeof g, "%s/usb_gadget/q2storage", path("/sys/kernel/config"));
    if (mkdir(g, 0755) && errno != EEXIST) return -1;
    static const char *const files[][2] = {{"idVendor", "0x0525"}, {"idProduct", "0xa4a5"}, {"bcdUSB", "0x0200"},
                                          {"bcdDevice", "0x0100"}, {"bDeviceClass", "0x00"}};
    for (unsigned i = 0; i < sizeof files / sizeof *files; ++i) snprintf(p, sizeof p, "%s/%s", g, files[i][0]), gadget_write(p, files[i][1]);
    /* configfs makes these three with the gadget; made here too, for a test's plain directory (EEXIST otherwise) */
    snprintf(p, sizeof p, "%s/strings", g), mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/configs", g), mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/functions", g), mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/strings/0x409", g), mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/strings/0x409/product", g), gadget_write(p, "Vamp");
    snprintf(p, sizeof p, "%s/configs/c.1", g), mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/configs/c.1/MaxPower", g), gadget_write(p, "20");
    snprintf(p, sizeof p, "%s/functions/mass_storage.msg", g), mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/functions/mass_storage.msg/lun.0", g), mkdir(p, 0755);
    static const char *const lun[][2] = {{"ro", "0"}, {"removable", "1"}, {"nofua", "0"}, {"cdrom", "0"}};
    for (unsigned i = 0; i < sizeof lun / sizeof *lun; ++i)
        snprintf(p, sizeof p, "%s/functions/mass_storage.msg/lun.0/%s", g, lun[i][0]), gadget_write(p, lun[i][1]);
    snprintf(p, sizeof p, "%s/functions/mass_storage.msg/lun.0/file", g);
    if (gadget_write(p, dev)) return -1;
    char link[400], target[400];
    snprintf(link, sizeof link, "%s/configs/c.1/mass_storage.msg", g);
    snprintf(target, sizeof target, "%s/functions/mass_storage.msg", g);
    if (symlink(target, link) && errno != EEXIST) return -1;
    return bind_udc(g);
}

static void storage_gadget_remove(void) {
    char g[300], p[400];
    snprintf(g, sizeof g, "%s/usb_gadget/q2storage", path("/sys/kernel/config"));
    snprintf(p, sizeof p, "%s/UDC", g), gadget_write(p, "\n");
    snprintf(p, sizeof p, "%s/configs/c.1/mass_storage.msg", g), unlink(p);
    static const char *const dirs[] = {"functions/mass_storage.msg/lun.0", "functions/mass_storage.msg", "configs/c.1",
                                       "strings/0x409", ""};
    for (unsigned i = 0; i < sizeof dirs / sizeof *dirs; ++i) snprintf(p, sizeof p, "%s/%s", g, dirs[i]), rmdir(p);
}

static int bind_udc(const char *g) {
    char udc[256] = "", p[400];
    DIR *d = opendir(path("/sys/class/udc"));
    for (struct dirent *e; d && (e = readdir(d));)
        if (e->d_name[0] != '.') snprintf(udc, sizeof udc, "%s", e->d_name);
    if (d) closedir(d);
    snprintf(p, sizeof p, "%s/UDC", g);
    return *udc && !gadget_write(p, udc) ? 0 : -1;
}

/* USB DAC mode's gadget, with stock's uac_device_config.sh's descriptors, so a computer that knew the Q2 as a DAC
 * knows it again: one UAC2 function, capture only (the computer plays into it), stereo, 32-bit, the rates stock
 * offers, asynchronous, no mute or volume control (the Q2's own volume stays the DAC's) */
static int dac_gadget(void) {
    char g[300], p[400];
    snprintf(g, sizeof g, "%s/usb_gadget/q2dac", path("/sys/kernel/config"));
    if (mkdir(g, 0755) && errno != EEXIST) return -1;
    static const char *const top[][2] = {{"idVendor", "0x20B1"}, {"idProduct", "0x301F"}, {"bcdUSB", "0x200"},
                                        {"bcdDevice", "0x100"}, {"bDeviceClass", "0x00"}, {"bDeviceSubClass", "0x00"},
                                        {"bDeviceProtocol", "0x00"}};
    for (unsigned i = 0; i < sizeof top / sizeof *top; ++i) snprintf(p, sizeof p, "%s/%s", g, top[i][0]), gadget_write(p, top[i][1]);
    static const char *const dirs[] = {"strings", "configs", "functions", "strings/0x409", "configs/c.1", "configs/c.1/strings",
                                       "configs/c.1/strings/0x409", "functions/uac2.a"};
    for (unsigned i = 0; i < sizeof dirs / sizeof *dirs; ++i) snprintf(p, sizeof p, "%s/%s", g, dirs[i]), mkdir(p, 0755);
    static const char *const attrs[][2] = {
        {"strings/0x409/manufacturer", "Shanling"}, {"strings/0x409/product", "Q2"}, {"configs/c.1/MaxPower", "20"},
        {"configs/c.1/bmAttributes", "0x80"}, {"configs/c.1/strings/0x409/configuration", "uac2"},
        {"functions/uac2.a/if_ctrl_name", "Q2"}, {"functions/uac2.a/c_chmask", "0x03"}, {"functions/uac2.a/c_ssize", "4"},
        {"functions/uac2.a/c_srate", "32000,44100,48000,64000,88200,96000,128000,176400,192000,352800,384000"},
        {"functions/uac2.a/c_hs_bint", "2"}, {"functions/uac2.a/req_number", "32"}, {"functions/uac2.a/p_chmask", "0"},
        {"functions/uac2.a/c_sync", "async"}, {"functions/uac2.a/c_mute_present", "0"}, {"functions/uac2.a/c_volume_present", "0"},
        {"functions/uac2.a/p_mute_present", "0"}, {"functions/uac2.a/p_volume_present", "0"}};
    for (unsigned i = 0; i < sizeof attrs / sizeof *attrs; ++i)
        if (snprintf(p, sizeof p, "%s/%s", g, attrs[i][0]), gadget_write(p, attrs[i][1])) return -1;
    char link[400], target[400];
    snprintf(link, sizeof link, "%s/configs/c.1/uac2.a", g);
    snprintf(target, sizeof target, "%s/functions/uac2.a", g);
    if (symlink(target, link) && errno != EEXIST) return -1;
    return bind_udc(g);
}

static void dac_gadget_remove(void) {
    char g[300], p[400];
    snprintf(g, sizeof g, "%s/usb_gadget/q2dac", path("/sys/kernel/config"));
    snprintf(p, sizeof p, "%s/UDC", g), gadget_write(p, "\n");
    snprintf(p, sizeof p, "%s/configs/c.1/uac2.a", g), unlink(p);
    static const char *const dirs[] = {"functions/uac2.a", "configs/c.1/strings/0x409", "configs/c.1", "strings/0x409", ""};
    for (unsigned i = 0; i < sizeof dirs / sizeof *dirs; ++i) snprintf(p, sizeof p, "%s/%s", g, dirs[i]), rmdir(p);
}

/* the card to the computer: nothing may hold it, so the player is stopped and the card unmounted first; adb's gadget
 * parked (it has the controller otherwise). Any step that fails puts back what was done. */
static int usb_set_adb(void);

static int usb_set_storage(void) {
    if (usb_mode == USB_STORAGE) return 0;
    if (usb_mode != USB_ADB) usb_set_adb();
    if (find_card(card_dev, sizeof card_dev)) return say("no card mounted"), -1;
    ask("/run/vamp/play.sock", "Q2PLAY/1", "stop");
    run_tool("/bin/sync");
    if (run_tool("/bin/umount /mnt/mmc")) return say("the card is busy"), -1;
    run_tool("/usr/bin/q2adb-gadget park");
    if (storage_gadget(card_dev)) {
        storage_gadget_remove();
        run_tool("/bin/mount %s /mnt/mmc", card_dev), run_tool("/usr/bin/q2adb-gadget unpark");
        return say("the storage gadget failed"), -1;
    }
    usb_mode = USB_STORAGE;
    say("USB: the card is the computer's (%s)", card_dev);
    tell("usb storage");
    return 0;
}

/* the Q2 the computer's DAC: the player stopped (the DAC is the loop's), adb's gadget parked, the UAC2 gadget bound and
 * the loop's service up. Any step that fails puts back what was done. */
static int usb_set_dac(void) {
    if (usb_mode == USB_DAC) return 0;
    if (usb_mode != USB_ADB) usb_set_adb();
    ask("/run/vamp/play.sock", "Q2PLAY/1", "stop");
    run_tool("/usr/bin/q2adb-gadget park");
    if (dac_gadget()) {
        dac_gadget_remove();
        run_tool("/usr/bin/q2adb-gadget unpark");
        return say("the USB DAC gadget failed"), -1;
    }
    run_tool("/usr/bin/sv up /etc/sv/q2dacloop");
    usb_mode = USB_DAC;
    say("USB: the Q2 is the computer's DAC");
    tell("usb dac");
    return 0;
}

/* Car Audio (docs/car-audio-os.md): q2car makes the iPhone gadget and starts q2-iap, which parks and unparks adb's
 * gadget itself and writes what it decided to /tmp/q2car.state (verdict=car|computer|silent|failed, then down=1 once
 * its gadget is gone). car_poll follows it. */
static int usb_set_car(void) {
    if (usb_mode == USB_CAR) return 0;
    if (usb_mode != USB_ADB) usb_set_adb();
    ask("/run/vamp/play.sock", "Q2PLAY/1", "pause"); /* the song moves to the car's PCM itself if it is a car; nothing jumps */
    if (run_tool("/usr/bin/q2car start")) return say("q2car did not start"), -1;
    usb_mode = USB_CAR, car_told = 0, car_auto = 0;
    say("USB: shown as an iPhone, waiting for q2-iap's verdict");
    tell("usb car");
    return 0;
}

/* while the iPhone is shown, twice a second: a car stays; anything else, once q2car has removed its gadget, is adb,
 * except a computer while it was shown for Automatic, which gets the card (Transfer Files) as the payload's does */
static void car_poll(void) {
    char raw[512] = "", *v;
    FILE *f = fopen(path("/tmp/q2car.state"), "r");
    size_t n = f ? fread(raw, 1, sizeof raw - 1, f) : 0;
    if (f) fclose(f);
    raw[n] = 0;
    if (!(v = strstr(raw, "verdict="))) return;
    v += 8;
    if (!strncmp(v, "car", 3) && (v[3] == '\n' || !v[3])) {
        if (!car_told) say("USB: a car"), tell("car"), car_told = 1;
    } else if (strstr(raw, "down=1")) {
        say("USB: not a car (%.*s)", (int)strcspn(v, "\n"), v);
        usb_mode = USB_ADB;
        if (car_auto && !strncmp(v, "computer", 8) && !usb_set_storage()) return;
        say("USB: adb");
        tell("usb adb");
    }
}

static int usb_set_adb(void) {
    if (usb_mode == USB_ADB) return 0;
    if (usb_mode == USB_CAR) {
        run_tool("/usr/bin/q2car stop"); /* q2-iap ended, the gadget gone, adb's unparked */
        usb_mode = USB_ADB;
        say("USB: adb");
        tell("usb adb");
        return 0;
    }
    if (usb_mode == USB_DAC) {
        run_tool("/usr/bin/sv down /etc/sv/q2dacloop"); /* the loop closes the gadget's PCM before the gadget goes */
        dac_gadget_remove();
    } else {
        storage_gadget_remove();
        if (run_tool("/bin/mount %s /mnt/mmc", card_dev)) say("the card did not mount again");
    }
    run_tool("/usr/bin/q2adb-gadget unpark");
    usb_mode = USB_ADB;
    say("USB: adb");
    tell("usb adb");
    return 0;
}

/* ---- the cable ---- */

/* The USB setting's values, [Q2POD] USBPICK as the payload's USB picker saves them (patch/usb_ui.c); anything else is
 * Automatic. USB Debugging is adb, which is the mode with no cable already. */
enum { PICK_AUTO, PICK_CHARGE, PICK_FILES, PICK_AUDIO, PICK_DEBUG, PICK_ASK, PICKS };
static int cable_in = -1; /* ac/online at the last read: -1 before the first, so a cable in at the start is a plug */

static void cable_poll(void) {
    int v;
    if (read_int(path("/sys/class/power_supply/ac/online"), &v)) return;
    v = v != 0;
    if (v == cable_in) return;
    cable_in = v;
    power_fresh = 1; /* stock's get_battery_capacity at a change of usb_detect, in or out */
    read_battery(); /* cable= told at once */
    if (!v) {
        say("cable out");
        usb_set_adb();
        return;
    }
    int pick = config_int("Q2POD", "USBPICK", PICK_AUTO);
    if (pick < 0 || pick >= PICKS) pick = PICK_AUTO;
    say("cable in, USBPICK %d", pick);
    if (pick == PICK_AUTO) {
        if (!usb_set_car()) car_auto = 1;
    } else if (pick == PICK_FILES) usb_set_storage();
    else if (pick == PICK_AUDIO) usb_set_dac();
    else if (pick == PICK_ASK) tell("usb ask"); /* the chooser is the UI's; until it answers, Charge Only */
}

/* ---- the watchdog (docs/sysd.md#the-watchdog) ----
 *
 * The X2000's watchdog (soc_watchdog.ko's /dev/jz_watchdog), which stock never starts, through the driver's own ioctls
 * as today's Vamp drives it (patch/system.c, docs/internals.md#watchdog): started at WDT_MS, fed each second from this
 * loop, so a kernel or a q2sysd stalled that long restarts the Q2. Its count runs through a suspend, so it is stopped
 * across Standby; its close is a no-op, so a clean end (a power off, a restart, SIGTERM) stops it first. */
#define WDT_DEV "/dev/jz_watchdog"
#define WDT_START 0x8004570d /* an int of milliseconds, by pointer */
#define WDT_STOP 0x2000570e
#define WDT_FEED 0x2000570f
#define WDT_MS 60000
static int wdt_fd = -1, wdt_on, wdt_said;

static void wdt_start(void) {
    if (wdt_fd < 0 && (wdt_fd = open(path(WDT_DEV), O_RDWR | O_CLOEXEC)) < 0) {
        if (!wdt_said++) say("no watchdog (%s: %s)", WDT_DEV, strerror(errno));
        return;
    }
    int ms = WDT_MS;
    if (ioctl(wdt_fd, WDT_START, &ms)) {
        if (!wdt_said++) say("the watchdog refused its start (%s)", strerror(errno));
        return;
    }
    if (!wdt_said++) say("watchdog: %d s", WDT_MS / 1000);
    wdt_on = 1;
}

static void wdt_feed(void) {
    if (wdt_on) ioctl(wdt_fd, WDT_FEED);
}

static void wdt_stop(void) {
    if (wdt_on) ioctl(wdt_fd, WDT_STOP);
    wdt_on = 0;
}

/* ---- Standby ---- */

static int card_boot;

/* The screen off, the music paused, Wi-Fi off (not on a card boot, where it is the developer's way in), and the
 * kernel's suspend: the write to /sys/power/state returns when a wake source has resumed it. Then the screen on and Wi-Fi
 * woken. */
/* Standby Limit ([Q2POD] STANDBYLIMIT 1, 2, 3: 1, 8, 24 hours; Settings > Battery; patch/system.c ringnav_standby and
 * standby_poll): the RTC's wake alarm is set that far ahead before the suspend (cleared first: one already set refuses
 * another) and cleared after. A resume at or past it is the alarm's, and with no cable in and nothing playing the Q2
 * powers off, as Auto Power Off does with no cable; a key or anything else that resumes it sooner leaves it on, and the
 * next Standby counts from zero. Without the RTC's time, or with an alarm it refuses, Standby is as before. */
#define RTC_NOW "/sys/class/rtc/rtc0/since_epoch"
#define RTC_ALARM "/sys/class/rtc/rtc0/wakealarm"
static const int STANDBY_LIMIT_H[] = {0, 1, 8, 24}; /* patch/offsets.inc STANDBY_LIMIT_1 to _3 */
static long long rtc_now(void) {                     /* the RTC's seconds since 1970 (UTC); 0 unreadable */
    int v;
    return read_int(path(RTC_NOW), &v) || v <= 0 ? 0 : (long long)(unsigned)v;
}
static int rtc_alarm(long long at) { /* 0 clears it; written as system.c's rtc_alarm writes it (fopen "w") */
    FILE *f = fopen(path(RTC_ALARM), "w");
    if (!f) return 0;
    int ok = fprintf(f, "%lld", at) > 0;
    return !fclose(f) && ok;
}
static int music_playing(void);
static void power_off(const char *why);
static long long sleep_left; /* the Sleep Timer's ms left, already scaled; 0 none (docs/sysd.md#the-sleep-timer) */
static void sleep_set(int s);
static int charge_wait; /* a power off (Auto Power Off, the Sleep Timer, Q2SYS/1 power off) with a cable in: waiting
                         * on the charge, as stock's poweroff_page does */
static void poweroff_page(const char *why);
static int sleep_secs(const char *v);

static int standby(void) {
    long long start = standby_limit ? rtc_now() : 0, alarm = start + STANDBY_LIMIT_H[standby_limit] * 3600LL;
    int armed = start && rtc_alarm(0) && rtc_alarm(alarm);
    int was_on = screen_on;
    if (screen_on) set_screen(0);
    ask("/run/vamp/play.sock", "Q2PLAY/1", "pause");
    if (!card_boot) ask("/run/vamp/net.sock", "Q2NET/1", "off");
    run_tool("/bin/sync");
    say("standby");
    tell("standby");
    int dog = wdt_on;
    wdt_stop(); /* it would count through the suspend */
    int r = write_text(path("/sys/power/state"), "mem");
    if (dog) wdt_start();
    say(r ? "standby refused by the kernel" : "resumed");
    if (was_on || !r) set_screen(1);
    if (!card_boot) ask("/run/vamp/net.sock", "Q2NET/1", "wake");
    heat_slept = 1; /* the die's last reading is too old to hold the next to (q2guard_core.c) */
    tell("resumed");
    if (armed) {
        long long now = rtc_now();
        rtc_alarm(0);
        int v;
        int cable = !read_int(path("/sys/class/power_supply/ac/online"), &v) && v == 1;
        if (now >= alarm && !cable && !music_playing()) say("standby limit: %d h", STANDBY_LIMIT_H[standby_limit]), power_off("standby limit");
    }
    return r;
}

/* ---- the power key ---- */

static int in_fd[INPUTS], n_in, n_power; /* every input device (its use holds the screen lit); n_power of them have the power key */
static unsigned long long pressed_at; /* 0: not held, or held and taken */
/* The press down now is q2ui's (Q2SYS/1 `hold drop`: Buttons Lock's card took it as its wake), so it has no hold: no
 * power off, no charge wait's restart. Cleared at its release, so the next press is timed afresh whoever sent it,
 * and a second device's copy of the same press arms nothing. */
static int press_taken;
/* Wake: Double Press ([Q2POD] WAKEDOUBLE 1, Settings > Controls; patch/nav/input.c wake_gate), the pocket guard: with
 * the screen dark, a Centre press more than WAKE_MS after the one before is dropped whole, its release lighting
 * nothing and its hold powering nothing off; one within WAKE_MS of it passes, so it lights the screen at its release
 * and its hold still powers off. Wake: Any Button (0, the default) lights at the first. Read with the screen off
 * time's settings. The other keys' wake is q2ui's (ui/ui.c, ui/sidekeys.c side_wakes). */
#define WAKE_MS 500
static int press_lone;                 /* the press down now is the dropped one */
static unsigned long long lone_at;     /* the dropped press's down, which a second within WAKE_MS follows */

static int has_power_key(int fd) {
    unsigned char bits[KEY_MAX / 8 + 1] = {0};
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof bits), bits) < 0) return 1; /* a stand-in that answers no ioctl: watched */
    return (bits[KEY_POWER / 8] >> (KEY_POWER % 8)) & 1;
}

static void open_inputs(void) {
    for (int i = 0; i < n_in; ++i) close(in_fd[i]);
    n_in = n_power = 0;
    DIR *d = opendir(path("/dev/input"));
    for (struct dirent *e; d && (e = readdir(d)) && n_in < INPUTS;) {
        if (strncmp(e->d_name, "event", 5)) continue;
        char p[440];
        snprintf(p, sizeof p, "%s/%s", path("/dev/input"), e->d_name);
        int fd = open(p, O_RDWR | O_NONBLOCK | O_CLOEXEC); /* RDWR: a test's FIFO stays open */
        if (fd < 0) fd = open(p, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        n_power += has_power_key(fd);
        in_fd[n_in++] = fd;
    }
    if (d) closedir(d);
}

static void shut(const char *cmd) {
    pressed_at = 0;
    wdt_stop(); /* a clean end: the shutdown is not a stall */
    pid_t p = fork();
    if (p == 0) {
        execl("/bin/sh", "sh", "-c", cmd, (char *)0);
        _exit(127);
    }
    /* not waited for: the system goes down (SIGCHLD stays default, which system()'s own wait needs) */
}

static void power_off(const char *why) {
    say("%s: powering off", why);
    tell("power off");
    shut(poweroff_cmd);
}

/* init's reboot (rcK: the services stopped, q2playd keeping its queue, then the file systems), told first; on a card
 * boot the image's reboot reaches stock's init, and with boot-once spent the Q2 comes back in today's Vamp */
static void reboot_now(const char *why) {
    say("%s: restarting", why);
    tell("reboot");
    shut(reboot_cmd);
}

/* ---- Find My Vamp (docs/sysd.md#find-my-vamp) ----
 * Today's Vamp's (patch/findmy.c, docs/internals.md#find-my-vamp): findmy_tune.h's jingle on the internal buzzer
 * through stock's PWM driver, /dev/jz_pwm, over and over on a thread of its own, its waits in FM_SLICE_MS slices so a
 * stop is heard within one; the screen lit and kept lit (a use each second, as Smart Awake keeps it), and the toast
 * "Find My Vamp". It stops at any key, a wheel turn or a touch, at "find stop", or after FM_MAX_MS; a "find" while it
 * plays starts the minute again. While it plays /run/vamp/finding is there, for q2playd's now file (find=1).
 * The worker holds the buzzer's mark, an exclusive flock(2) on BUZZER_LOCK, from before its first call on the channel
 * until after its release: q2gate's key ticks keep off the channel while it is held (docs/gate.md#a-keys-tick), so a
 * tick never cuts the jingle, and a tick holding it first (at most 20 ms) is waited out. The kernel lets it go when
 * q2sysd dies, so a mark is never left behind. */
#define BUZZER_LOCK "/run/vamp/buzzer.lock"
#define FM_MAX_MS 60000
#define FM_SLICE_MS 10
#define FM_IOCTL(fd, request, arg) ioctl(fd, request, arg)
#define FM_WAIT(ms) fm_wait(ms)
static int fm_wait(unsigned ms);
#include "findmy_tune.h"
static struct {
    volatile int run, live; /* run: play on; live: from the start until the worker has let the buzzer go */
    volatile unsigned long long at;
    int fd, lock; /* the driver's; the buzzer's mark, -1 without one */
} fm;

static int fm_wait(unsigned ms) {
    for (;;) {
        if (!fm.run || now_ms() - fm.at >= FM_MAX_MS / (unsigned)time_scale) return 1;
        if (!ms) return 0;
        unsigned slice = ms < FM_SLICE_MS ? ms : FM_SLICE_MS;
        usleep(slice * 1000);
        ms -= slice;
    }
}

static void *fm_worker(void *unused) {
    (void)unused;
    if (fm.lock >= 0) flock(fm.lock, LOCK_EX);
    int ch = fm_take(fm.fd);
    while (!fm_phrase(fm.fd, &ch)) {
    }
    fm_done(fm.fd, ch);
    close(fm.fd);
    if (fm.lock >= 0) close(fm.lock); /* the mark let go */
    fm.run = 0, fm.live = 0;
    return 0;
}

/* ---- Key Tone's buzzer and the MCU (docs/sysd.md#key-tone) ----
 * The click is the MCU's, as stock's: buzzeer_switch runs `cmd_mcu write_str buzzer` and the MCU sounds its own click
 * on the buzzer. The MCU runs nothing until its firmware is loaded, which demo's buzzer_init does at its start (cmd_mcu
 * write_firmware /usr/data/libmcu-bare.bin, then bootup, then reset); VampOS has no demo, so mcu_up does the same at
 * q2sysd's start from the image's copy, through the driver's ioctls on /dev/mcu as libhardware2.so's mcu_* send them.
 * With the MCU not up (no node, no firmware, a refusal) a click is silent: never a tone on the PWM. A click is the
 * write on a thread (the driver may wait up to its timeout); a click while one is with the MCU, or while the jingle
 * plays, is dropped. */
#define MCU_DEV "/dev/mcu"
#define MCU_FIRMWARE "/vendor/mcu/libmcu-bare.bin" /* stock's /usr/data/libmcu-bare.bin (os/vendor/V1.36.tsv) */
#define MCU_RESET 0x20004d71u                      /* _IO('M', 0x71): mcu_reset */
#define MCU_BOOTUP 0x20004d72u                     /* _IO('M', 0x72): mcu_bootup */
#define MCU_WRITE_MEM 0x80044d73u                  /* mcu_write_mem: {offset, data, length} */
#define MCU_WRITE_DATA 0x80044d76u                 /* mcu_write_data_timeout: {data, length, timeout} */
#define MCU_PIECE 4096                             /* mcu_write_firmware2's fread size */
#define MCU_TIMEOUT 300000                         /* cmd_mcu's for write_str */
struct mcu_mem { unsigned off; const void *data; unsigned len; };
struct mcu_data { const void *data; unsigned len, timeout; };
static int mcu_ok;
static void mcu_up(void) {
    int fd = open(path(MCU_DEV), O_RDWR | O_CLOEXEC);
    if (fd < 0) return (void)say("mcu: %s: %s", path(MCU_DEV), strerror(errno));
    FILE *f = fopen(path(MCU_FIRMWARE), "rb");
    if (!f) return (void)(say("mcu: %s: %s", path(MCU_FIRMWARE), strerror(errno)), close(fd));
    static unsigned char piece[MCU_PIECE];
    unsigned off = 0;
    size_t n;
    int bad = 0;
    while (!bad && (n = fread(piece, 1, sizeof piece, f)) > 0) {
        struct mcu_mem m = {off, piece, (unsigned)n};
        if (ioctl(fd, MCU_WRITE_MEM, &m) < 0) bad = 1;
        off += (unsigned)n;
    }
    fclose(f);
    if (bad || !off || ioctl(fd, MCU_BOOTUP, 0) < 0 || ioctl(fd, MCU_RESET, 0) < 0) say("mcu: not up (%u bytes: %s)", off, strerror(errno));
    else say("mcu: up (%u bytes of firmware)", off), mcu_ok = 1;
    close(fd);
}
static volatile int click_busy;
static void *click_worker(void *arg) {
    int fd = (int)(long)arg;
    static const char word[] = "buzzer";
    struct mcu_data d = {word, sizeof word, MCU_TIMEOUT}; /* the text and its NUL, as cmd_mcu's strlen + 1 */
    ioctl(fd, MCU_WRITE_DATA, &d);
    close(fd);
    click_busy = 0;
    return 0;
}
/* 0 sent to the MCU, -1 dropped (one with the MCU, the jingle's, or the MCU not up) */
static int click_buzz(void) {
    if (!mcu_ok || click_busy || fm.live) return -1;
    int fd = open(path(MCU_DEV), O_RDWR | O_CLOEXEC);
    pthread_t th;
    if (fd < 0) return -1;
    click_busy = 1;
    if (pthread_create(&th, 0, click_worker, (void *)(long)fd)) return close(fd), click_busy = 0, -1;
    pthread_detach(th);
    return 0;
}

static void ui_say(const char *line);
/* 0 playing (or its minute started again), -1 when the buzzer's driver cannot be opened or the worker cannot start */
static int find_start(void) {
    if (fm.live && fm.run) return fm.at = now_ms(), 0;
    if (fm.live) return -1; /* stopping: its worker still holds the buzzer */
    for (int i = 0; i < 50 && click_busy; ++i) usleep(10000); /* a click sounding ends first (findmy.c's tone_busy wait) */
    int fd = open(path("/dev/jz_pwm"), O_RDWR | O_CLOEXEC);
    if (fd < 0) return say("find: %s: %s", path("/dev/jz_pwm"), strerror(errno)), -1;
    pthread_t th;
    fm.lock = open(path(BUZZER_LOCK), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    fm.fd = fd, fm.at = now_ms(), fm.run = fm.live = 1;
    if (pthread_create(&th, 0, fm_worker, 0)) {
        close(fd), fm.run = fm.live = 0;
        if (fm.lock >= 0) close(fm.lock);
        return -1;
    }
    pthread_detach(th);
    FILE *mark = fopen(path("/run/vamp/finding"), "w");
    if (mark) fputs("1\n", mark), fclose(mark);
    if (!screen_on) set_screen(1);
    use_now();
    ui_say("toast Find%20My%20Vamp");
    tell("find on");
    say("find: playing");
    return 0;
}

static void find_stop(const char *why) {
    if (!fm.run) return;
    fm.run = 0;
    say("find: stopped (%s)", why);
}

/* the main loop's: the screen kept lit while it plays, and its end told */
static void find_poll(unsigned long long t) {
    static unsigned long long lit_at;
    static int was;
    if (fm.live && t >= lit_at + 1000) use_now(), lit_at = t;
    if (was && !fm.live) unlink(path("/run/vamp/finding")), tell("find off");
    was = fm.live;
}

static void read_input(int fd) {
    struct input_event e[16];
    ssize_t got;
    while ((got = read(fd, e, sizeof e)) > 0)
        for (unsigned i = 0; i < (size_t)got / sizeof *e; ++i) {
            if (e[i].type == EV_KEY || e[i].type == EV_ABS || e[i].type == EV_REL) use_now(); /* any use */
            if (fm.run && ((e[i].type == EV_KEY && e[i].value == 1) || e[i].type == EV_REL || e[i].type == EV_ABS))
                find_stop("a key, the wheel or a touch"); /* the press itself is q2ui's to drop */
            if (e[i].type != EV_KEY || e[i].code != KEY_POWER) continue;
            /* the hold from the first device's press: one press can come on md-gpio-keys and the PMIC's key both */
            if (e[i].value == 1 && !pressed_at && !press_taken && !press_lone) {
                unsigned long long t = now_ms();
                if (!screen_on && wake_double && !(lone_at && t - lone_at < WAKE_MS)) lone_at = t, press_lone = 1;
                else lone_at = 0, pressed_at = t | 1;
            } else if (e[i].value == 0 && press_lone) press_lone = 0; /* dropped: its release lights nothing */
            else if (e[i].value == 0 && (pressed_at || press_taken)) {
                /* Centre is KEY_POWER on the Q2 (md-gpio-keys has no other power key), so a short press while lit is
                 * q2ui's select, and q2ui asks for the screen off itself; only a dark screen is lit here */
                pressed_at = 0, press_taken = 0;
                if (!screen_on) set_screen(1), read_battery();
            }
        }
}

/* ---- Q2SYS/1 ---- */

static struct client { int fd, hello, watch; char in[256]; size_t n; } cl[CLIENTS];
static int api_fd = -1;

static void client_say(struct client *c, const char *fmt, ...) {
    char line[320];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof line - 2) n = (int)sizeof line - 2;
    line[n++] = '\n';
    if (send(c->fd, line, (size_t)n, MSG_NOSIGNAL | MSG_DONTWAIT) != n) close(c->fd), c->fd = -1;
}

static void tell(const char *fmt, ...) {
    char line[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    for (int i = 0; i < CLIENTS; ++i)
        if (cl[i].fd >= 0 && cl[i].watch) client_say(&cl[i], "%s", line);
}

/* ---- About (docs/sysd.md#about) ----
 * General > About's values that are the system's: the release the image was built from (/etc/vamp-release, written by
 * os/board/q2/post-build.sh: VERSION, tools/build.py's with its beta; FIRMWARE, the stock version the vendor set is
 * checked against; VAMP_COMMIT) and the room on the card and on /mnt/data. Free text percent-encoded as Vamp API 1's
 * fields are; a key the file lacks is "none". The card counts only while it is mounted (/proc/mounts), so a missing
 * card is not read as the root's file system. */
static void pct(char *out, size_t room, const char *s) {
    size_t n = 0;
    for (; *s && n + 4 < room; ++s) {
        unsigned char b = (unsigned char)*s;
        if (b < 0x21 || b == '%' || b == '"' || b == '=' || b == 0x7f) n += (size_t)snprintf(out + n, room - n, "%%%02X", b);
        else out[n++] = (char)b;
    }
    out[n] = 0;
}
static void release_value(const char *key, char *out, size_t room) {
    char line[200];
    size_t k = strlen(key);
    snprintf(out, room, "none");
    FILE *f = fopen(path("/etc/vamp-release"), "r");
    while (f && fgets(line, sizeof line, f))
        if (!strncmp(line, key, k) && line[k] == '=') {
            line[strcspn(line, "\r\n")] = 0;
            if (line[k + 1]) pct(out, room, line + k + 1);
            break;
        }
    if (f) fclose(f);
}
static void room_of(const char *rel, int mounted, unsigned long long *total, unsigned long long *free_) {
    struct statvfs fs;
    *total = *free_ = 0;
    if (mounted && !statvfs(path(rel), &fs))
        *total = (unsigned long long)fs.f_blocks * fs.f_frsize, *free_ = (unsigned long long)fs.f_bavail * fs.f_frsize;
}
/* General > About's Serial Number: the first 64 bytes of the MTD partition /proc/mtd names "userid", read-only, never
 * written and through no file. Fewer than 25 bytes before a NUL is no serial; else the serial is the 14 bytes at offset
 * 24 when they are printable ASCII, "none" otherwise. ponytail: stock also checks the block's genuineness and VampOS
 * does not, so a block stock would refuse still shows its serial here. */
static void serial_of(char *out, size_t room) {
    char line[160], dev[64] = "", b[65] = "";
    snprintf(out, room, "none");
    FILE *f = fopen(path("/proc/mtd"), "r");
    int n = -1;
    while (f && fgets(line, sizeof line, f))
        if (strstr(line, "\"userid\"") && sscanf(line, "mtd%d:", &n) == 1) break;
        else n = -1;
    if (f) fclose(f);
    if (n < 0) return;
    snprintf(dev, sizeof dev, "/dev/mtd%d", n);
    int fd = open(path(dev), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    ssize_t got = pread(fd, b, 64, 0);
    close(fd);
    if (got != 64 || strlen(b) < 25) return;
    char sn[15];
    for (int i = 0; i < 14; ++i)
        if ((unsigned char)b[0x18 + i] < 0x20 || (unsigned char)b[0x18 + i] > 0x7e) return;
    memcpy(sn, b + 0x18, 14), sn[14] = 0;
    pct(out, room, sn);
}
static void about_say(struct client *c) {
    char version[96], firmware[48], commit[96], serial[48];
    unsigned long long ct, cf, dt, df;
    release_value("VERSION", version, sizeof version), release_value("FIRMWARE", firmware, sizeof firmware);
    release_value("VAMP_COMMIT", commit, sizeof commit);
    room_of("/mnt/mmc", card_up(), &ct, &cf), room_of("/mnt/data", 1, &dt, &df);
    serial_of(serial, sizeof serial);
    client_say(c, "about product=Vamp version=%s firmware=%s commit=%s card_total=%llu card_free=%llu data_total=%llu data_free=%llu serial=%s",
               version, firmware, commit, ct, cf, dt, df, serial);
}

/* ---- Reset (docs/sysd.md#reset) ----
 * General > Reset Settings' three rows as stock's reset_page row click runs them (systemset_powermanager_page_init,
 * 0x4ce558 on): Reset Settings Only is init_usersetting (0x501c28), Reset Database init_database (0x501ed4), Full
 * Factory Reset both, each then device_reboot. Today's Vamp runs stock's, unhooked. Its files are removed here only
 * once every service has stopped, so none writes one back on its way down (q2playd's volume into config.ini, BlueZ's
 * pairings): "reset KIND" leaves the kind in /run/vamp/reset and restarts, and rcK, after stopping the services and
 * before unmounting, runs "q2sysd reset-files KIND". A config.ini gone is today's too: stock copies its default at
 * the next start, and VampOS reads a missing key as that default (docs/vamp-os.md#user-data). */
static const char *const RESET_SETTINGS[] = { /* init_usersetting's rm -rf, in its order */
    "/mnt/mmc/.sldp", "/mnt/data/musichistory", "/mnt/data/tidalhistory", "/mnt/data/memoryfile", "/mnt/data/bluetooth",
    "/mnt/data/config.ini", "/mnt/data/wpa_supplicant.conf", "/mnt/data/userequalizer", "/mnt/data/bta2dpfile",
    "/mnt/data/repeatinfo", "/mnt/data/service.ini"};
static const char *const RESET_DATABASE[] = {"/mnt/data/database.db"}; /* init_database's */
static int reset_kind(const char *k) { /* 1 settings, 2 database, 3 all; 0 another word */
    return !strcmp(k, "settings") ? 1 : !strcmp(k, "database") ? 2 : !strcmp(k, "all") ? 3 : 0;
}
static int rm_one(const char *p, const struct stat *sb, int flag, struct FTW *ftw) {
    (void)sb, (void)flag, (void)ftw;
    if (remove(p)) say("reset: %s: %s", p, strerror(errno));
    return 0;
}
static void rm_tree(const char *rel) {
    struct stat sb;
    if (!lstat(path(rel), &sb)) nftw(path(rel), rm_one, 16, FTW_DEPTH | FTW_PHYS);
}
/* Whether this root is run from the card (patch/q2vampos.sh mounts the image by a loop device, or squashfuse_ll over
 * FUSE where the kernel has none) rather than installed on flash: the root's own mount, as the kernel lists it in
 * /proc/self/mountinfo (the last "/" line: one mounted over another hides it), not a file a script could leave. On a
 * card boot /mnt/data is the installed system's (today's Vamp's settings, networks, pairings and stock's database),
 * so a reset there would empty that system's: refused. No mountinfo to read is taken as a card boot. */
static int root_on_card(void) {
    char line[1024], fs[64] = "", src[256] = "";
    int seen = 0;
    FILE *f = fopen(path("/proc/self/mountinfo"), "r");
    while (f && fgets(line, sizeof line, f)) {
        char mp[512], *dash = strstr(line, " - ");
        if (!dash || sscanf(line, "%*s %*s %*s %*s %511s", mp) != 1 || strcmp(mp, "/")) continue;
        if (sscanf(dash + 3, "%63s %255s", fs, src) == 2) seen = 1;
    }
    if (f) fclose(f);
    return !seen || !strncmp(fs, "fuse", 4) || !strncmp(src, "/dev/loop", 9);
}

static int reset_files(const char *k) {
    int kind = reset_kind(k);
    if (!kind) return fprintf(stderr, "q2sysd reset-files: settings, database or all\n"), 2;
    if (root_on_card()) return fprintf(stderr, "q2sysd reset-files: run from the card: /mnt/data is the installed system's, nothing removed\n"), 1;
    for (size_t i = 0; kind & 1 && i < sizeof RESET_SETTINGS / sizeof *RESET_SETTINGS; ++i) rm_tree(RESET_SETTINGS[i]);
    if (kind & 2) rm_tree(RESET_DATABASE[0]);
    unlink(path("/run/vamp/reset"));
    say("reset: %s removed", k);
    return 0;
}
static int reset_ask(const char *k) {
    if (!reset_kind(k)) return -1;
    FILE *f = fopen(path("/run/vamp/reset"), "w");
    if (!f) return -1;
    int bad = fprintf(f, "%s\n", k) < 0;
    if (fclose(f) || bad) return -1;
    tell("reset %s", k);
    reboot_now(k[0] == 's' ? "reset settings" : k[0] == 'd' ? "reset database" : "reset all");
    return 0;
}

static void client_line(struct client *c, const char *line) {
    int v;
    if (!c->hello) {
        if (strcmp(line, "Q2SYS/1")) { client_say(c, "err version"); close(c->fd), c->fd = -1; return; }
        char who[100];
        if (!q2perm_allowed(c->fd, path("/etc/passwd"), path("/etc/group"), "settings", who, sizeof who)) {
            say("refused %s: no settings permission", who); /* docs/platform/packages.md#users-and-groups */
            client_say(c, "err permission");
            close(c->fd), c->fd = -1;
            return;
        }
        c->hello = 1;
        client_say(c, "Q2SYS/1 ok");
    } else if (!strcmp(line, "caps")) { /* Vamp API 1's capability words (docs/platform/README.md#capabilities) */
        client_say(c, "caps screen awake brightness usb usb-dac usb-car standby power-off reboot sleep heat jack battery battery-history time find click hold about reset watch");
    } else if (!strcmp(line, "battery")) {
        char text[160];
        read_battery();
        battery_text(text, sizeof text, " ", 1);
        client_say(c, "battery %s", text);
    } else if (!strcmp(line, "battery history")) { /* Battery History's rows, the oldest first (docs/sysd.md#battery-history) */
        bh_load();
        for (unsigned i = 0; i < bh.n && c->fd >= 0; ++i) client_say(c, "row at=%u level=%u", bh.row[i].at, bh.row[i].pct);
        if (c->fd >= 0) client_say(c, "ok");
    } else if (!strcmp(line, "screen")) {
        client_say(c, "screen %s", screen_on ? "on" : "off");
    } else if (!strcmp(line, "screen on") || !strcmp(line, "screen off") || !strcmp(line, "screen toggle")) {
        int on = line[7] == 't' ? !screen_on : line[8] == 'n';
        client_say(c, on == screen_on || !set_screen(on) ? "ok" : "err screen");
    } else if (!strcmp(line, "jack")) { /* the two jacks, 1 plugged, 0 not, -1 not read (docs/sysd.md#the-jacks) */
        client_say(c, "jack po=%d bal=%d", jack_in[0], jack_in[1]);
    } else if (!strcmp(line, "heat")) { /* the guardian's state (docs/sysd.md#heat) */
        client_say(c, "heat %s", heat_on ? guard_state(&guard) : "off");
    } else if (!strcmp(line, "heat cancel")) { /* the load warning's Cancel, from a UI that is not Q2UI/1's */
        heat_cancel = 1;
        client_say(c, "ok");
    } else if (!strcmp(line, "find")) { /* Find My Vamp's jingle (docs/sysd.md#find-my-vamp) */
        client_say(c, find_start() ? "err find" : "ok");
    } else if (!strcmp(line, "click")) { /* Key Tone's buzzer: one click (docs/sysd.md#key-tone) */
        client_say(c, click_buzz() ? "err click" : "ok");
    } else if (!strcmp(line, "find stop")) {
        find_stop("asked");
        client_say(c, "ok");
    } else if (!strcmp(line, "find state")) {
        client_say(c, "find %d", fm.live);
    } else if (!strcmp(line, "hold drop")) { /* the Centre press down now is the UI's: no power off from its hold */
        /* q2ui reads the press from the same evdev queue, so it is queued here already: read before judging */
        for (int i = 0; i < n_in; ++i) read_input(in_fd[i]);
        if (!pressed_at) { client_say(c, "err hold"); return; }
        pressed_at = 0, press_taken = 1;
        say("the power key's press taken by the UI: no hold");
        client_say(c, "ok");
    } else if (!strcmp(line, "awake")) { /* a use, as a key is: the screen off time starts again */
        use_now();
        client_say(c, "ok");
    } else if (sscanf(line, "brightness %d", &v) == 1) {
        client_say(c, set_brightness(v) ? "err brightness" : "ok");
    } else if (!strcmp(line, "usb")) {
        client_say(c, "usb %s", USB_NAMES[usb_mode]);
    } else if (!strcmp(line, "usb storage") || !strcmp(line, "usb adb") || !strcmp(line, "usb dac") || !strcmp(line, "usb car")) {
        int r = line[4] == 's' ? usb_set_storage() : line[4] == 'd' ? usb_set_dac() : line[4] == 'c' ? usb_set_car() : usb_set_adb();
        client_say(c, r ? "err usb" : "ok");
    } else if (!strcmp(line, "time")) { /* the time zone in effect (docs/sysd.md#the-clock) */
        client_say(c, "time zone=%s", *zone_now ? zone_now : "none");
    } else if (!strcmp(line, "time save")) { /* the system clock into the RTC, after a network sync (q2netd) */
        client_say(c, rtc_save() ? "err time" : "ok");
    } else if (!strncmp(line, "time set", 8) && (!line[8] || line[8] == ' ')) { /* by hand: seconds since 1970, UTC */
        char *end;
        long long s = line[8] ? strtoll(line + 9, &end, 10) : 0;
        if (!line[8] || *end || end == line + 9 || s <= 0) { client_say(c, "err time"); return; }
        client_say(c, time_set(s) ? "err time" : "ok");
    } else if (!strcmp(line, "about")) { /* General > About's system values (docs/sysd.md#about) */
        about_say(c);
    } else if (!strncmp(line, "reset ", 6) && reset_kind(line + 6) && (card_boot || root_on_card())) {
        say("reset %s: refused, run from the card (docs/sysd.md#reset)", line + 6);
        client_say(c, "err reset card");
    } else if (!strncmp(line, "reset ", 6) && reset_kind(line + 6)) { /* Reset Settings' three (docs/sysd.md#reset) */
        client_say(c, "ok"); /* answered first: the restart follows */
        if (reset_ask(line + 6)) say("reset %s: /run/vamp/reset not written", line + 6);
    } else if (!strncmp(line, "reset", 5) && (!line[5] || line[5] == ' ')) {
        client_say(c, "err reset");
    } else if (!strcmp(line, "sleep")) { /* the Sleep Timer: the seconds left, whole ones rounded up, or off */
        if (sleep_left > 0) client_say(c, "sleep left=%lld", (sleep_left + 999) / 1000);
        else client_say(c, "sleep off");
    } else if (!strcmp(line, "sleep off")) {
        sleep_set(0);
        client_say(c, "ok");
    } else if (!strncmp(line, "sleep ", 6)) { /* a new time replaces the one running, as the page's OK does */
        int s = sleep_secs(line + 6);
        if (s > 0) sleep_set(s);
        client_say(c, s > 0 ? "ok" : "err sleep");
    } else if (!strcmp(line, "power off")) { /* General's Shut Down: stock's poweroff_page, as the row opens it */
        client_say(c, "ok"); /* answered first: the power goes, or the charge wait starts */
        if (!charge_wait) poweroff_page("asked");
    } else if (!strcmp(line, "reboot")) { /* General's Restart */
        client_say(c, "ok");
        reboot_now("asked");
    } else if (!strcmp(line, "standby")) {
        client_say(c, "ok"); /* answered first: the write that suspends returns only at the resume */
        standby();
    } else if (!strcmp(line, "watch")) {
        c->watch = 1;
        client_say(c, "ok");
    } else {
        client_say(c, "err %s", line);
    }
}

static void client_read(struct client *c) {
    ssize_t got = recv(c->fd, c->in + c->n, sizeof c->in - 1 - c->n, 0);
    if (got <= 0) { close(c->fd), c->fd = -1; return; }
    c->n += (size_t)got;
    char *p = c->in, *nl;
    while (c->fd >= 0 && (nl = memchr(p, '\n', c->n - (size_t)(p - c->in)))) {
        *nl = 0;
        if (nl > p && nl[-1] == '\r') nl[-1] = 0;
        client_line(c, p);
        p = nl + 1;
    }
    if (c->fd < 0) return;
    c->n -= (size_t)(p - c->in);
    memmove(c->in, p, c->n);
    if (c->n >= sizeof c->in - 1) close(c->fd), c->fd = -1;
}

/* ---- a low battery (docs/sysd.md#a-low-battery) ----
 *
 * Stock's check_lowbattery_state (0x4f3b38, once a second from on_wm_idle_status) on the latest reading: with no cable,
 * LOW_SECONDS readings in a row at LOW_MV or under, or at 0%, power the Q2 off ("Shutdown", 0x4f1a54, then
 * poweroff_page); a first reading under LOW_WARN lights the screen and says "Low Battery" (on_wm_timer_dialog), once
 * until a reading is LOW_WARN again. Any other reading starts the count again. Below LOW_FLOOR the battery is read each
 * second, as today's Vamp reads it there (BATT_DARK_FLOOR, docs/internals.md#battery). */
#define LOW_MV 3400
#define LOW_WARN 16
#define LOW_FLOOR 20
#define LOW_SECONDS 5
static int low_count, low_warned;
static void ui_say(const char *line);

static void low_poll(void) {
    if (bat.level < 0 || bat.mv < 0) return; /* a read that failed: nothing to go by */
    if (cable_in != 1) {
        if (bat.mv <= LOW_MV || bat.level == 0) {
            if (++low_count < LOW_SECONDS) return;
            low_count = 0;
            say("battery %d%% %d mV: shutting down", bat.level, bat.mv);
            tell("lowbattery off");
            ui_say("toast Shutdown");
            power_off("the battery is empty");
            return;
        }
        if (!low_warned) {
            if (bat.level < LOW_WARN) {
                low_warned = 1;
                say("battery %d%%: low", bat.level);
                tell("lowbattery warn");
                if (!screen_on) set_screen(1);
                ui_say("toast Low%20Battery");
            }
            low_count = 0;
            return;
        }
    }
    if (low_warned && bat.level >= LOW_WARN) low_warned = 0;
    low_count = 0;
}

static void dac_charge_poll(void) {
    int hold = usb_mode == USB_DAC && !dac_charge;
    if (hold == dac_held) return;
    if (hold ? !charger(0) : charge_held || !charger(1)) dac_held = hold, tell(hold ? "charge held dac" : "charge allowed dac");
}

/* ---- In-Vehicle Mode (docs/sysd.md#in-vehicle-mode) ----
 * Stock's tie to the car's power, which the payload leaves alone (docs/internals.md, In-Vehicle Mode): with [SYSSET]
 * CARMODE on and no cable, check_cardmode (0x4f3c24, every idle pass) starts it, on_wm_timer_dialog wakes the screen
 * (awake_screen) and opens autoshutdown_dialog ("Shutdown"), whose one-second timer (0x498f04) closes it once the
 * cable is back and otherwise counts down from CAR_OFF_S and opens poweroff_page. Here on the 1 s tick: the screen
 * lit, Q2UI/1's "Shutdown" toast, "carmode off left=10" told, the power off at 0; the cable back (or the mode off)
 * ends it, "carmode cancelled" told. Car mode also skips Auto Standby and Auto Power Off (power_held). */
#define CAR_OFF_S 10
static int car_left = -1; /* the countdown's seconds; -1 none */
static void car_power_poll(void) {
    if (!car_mode || cable_in == 1) {
        if (car_left >= 0) car_left = -1, say("in-vehicle mode: the power is back"), tell("carmode cancelled");
        return;
    }
    if (cable_in != 0) return; /* not read yet */
    if (car_left < 0) {
        car_left = CAR_OFF_S;
        say("in-vehicle mode: no power, shutting down in %d s", CAR_OFF_S);
        if (!screen_on) set_screen(1);
        tell("carmode off left=%d", car_left);
        ui_say("toast Shutdown");
        return;
    }
    if (--car_left <= 0) car_left = -1, power_off("in-vehicle mode: the car's power went");
}

/* ---- Auto Standby and Auto Power Off (docs/sysd.md#auto-standby-and-auto-power-off) ---- */

/* q2playd's now file says a song is playing (state=1) */
static int music_playing(void) {
    char b[2700];
    FILE *f = fopen(path("/tmp/coda-rc.now"), "r");
    size_t n = f ? fread(b, 1, sizeof b - 1, f) : 0;
    if (f) fclose(f);
    b[n] = 0;
    return !strncmp(b, "state=1\n", 8) || strstr(b, "\nstate=1\n") != 0;
}

/* What stock's check_to_poweroption (0x4f3c90) waits on, each second: neither counts while music plays (Q2PLAY/1's
 * now file, which an AirPlay or DLNA song also reaches) or while Car Audio or USB storage has the cable, and Standby not
 * while a cable is in at all (g_charge_state is usb_detect's cable, not the charge). A hold stops a count where it is;
 * only a use or a cable change makes it whole again. */
static long long standby_left, savepower_left; /* ms, already scaled */
static unsigned long long ticked_at;

static int power_held(void) { return music_playing() || car_mode || usb_mode == USB_CAR || usb_mode == USB_STORAGE; }

/* A card app's hold (docs/sysd.md#a-card-apps-hold): today's patch/addon.c poll_one reads each running card app's
 * /tmp/q2-<id>.state, and hold=1 there (files moving, a phone using its page) makes Auto Standby's and Auto Power Off's
 * times whole (reset_poweroptions_timer(1, 1, 0)); the screen still goes off. Here at idle_poll's tick, for each app
 * q2pkgd has started (its runit service, /run/vamp/sv/<id>) whose loop lives (the pid in /tmp/q2-<id>, q2pkgd's own
 * test of an API 0 app running). Only a file owned as an API 0 app's are, root's (--app-uid for a test), counts: an
 * API 1 app runs as its own user and gains nothing, and a file another user made before the app's is passed over. Read
 * as today's app_state and spotify.c field read it, at most STATE_SCAN bytes and no further than a NUL, the first
 * hold= line deciding; never through a link, only a regular file, and opened without waiting (a FIFO's open would). */
#define STATE_SCAN (16 << 10) /* addon.c's: a version-40 qr= (7,965 bytes) and the lines after it */
static long app_uid;          /* the owner of an API 0 app's files: root */
static char app_held[64];     /* the app holding at the last tick, "" for none: logged as it changes */

/* rel's bytes into b, at most room - 1 and NUL-terminated, when it is a regular file app_uid owns and not a link: its
 * length, else -1 */
static long app_file(const char *rel, char *b, size_t room) {
    struct stat st;
    int fd = open(path(rel), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || (long)st.st_uid != app_uid) return close(fd), -1;
    size_t n = 0;
    for (ssize_t r; n < room - 1 && (r = read(fd, b + n, room - 1 - n)) > 0;) n += (size_t)r;
    close(fd);
    b[n] = 0;
    return (long)n;
}

/* pid is a process that has not ended (a zombie has) */
static int app_alive(long pid) {
    char p[40], b[160] = "";
    if (pid <= 1 || (kill((pid_t)pid, 0) && errno != EPERM)) return 0;
    snprintf(p, sizeof p, "/proc/%ld/stat", pid);
    FILE *f = fopen(p, "r");
    if (f) {
        if (!fgets(b, sizeof b, f)) *b = 0;
        fclose(f);
    }
    const char *s = strrchr(b, ')'); /* "pid (comm) S ...": the state after the name, which may hold anything */
    return !(s && s[1] == ' ' && s[2] == 'Z');
}

/* the state's first hold= line says 1 (spotify.c number: its digits, so "hold=1" and "hold=01") */
static int says_hold(const char *b) {
    for (const char *l = b; l; l = strchr(l, '\n'), l = l ? l + 1 : 0) {
        if (strncmp(l, "hold=", 5)) continue;
        unsigned x = 0;
        for (const char *c = l + 5; *c >= '0' && *c <= '9' && x < 10; ++c) x = x * 10 + (unsigned)(*c - '0');
        return x == 1;
    }
    return 0;
}

static int app_holds(void) {
    static char b[STATE_SCAN + 1];
    char rel[96], pid[32], who[64] = "";
    DIR *d = opendir(path("/run/vamp/sv"));
    for (struct dirent *e; d && !*who && (e = readdir(d));) {
        const char *id = e->d_name;
        size_t k = 0;
        while (id[k] && ((id[k] >= 'a' && id[k] <= 'z') || (id[k] >= '0' && id[k] <= '9') || id[k] == '-')) ++k;
        if (!k || id[k] || k > 63) continue; /* q2pkgd's valid_id */
        snprintf(rel, sizeof rel, "/tmp/q2-%.63s", id);
        if (app_file(rel, pid, sizeof pid) <= 0 || !app_alive(strtol(pid, 0, 10))) continue;
        snprintf(rel, sizeof rel, "/tmp/q2-%.63s.state", id);
        if (app_file(rel, b, sizeof b) > 0 && says_hold(b)) snprintf(who, sizeof who, "%.63s", id);
    }
    if (d) closedir(d);
    if (strcmp(who, app_held)) {
        if (*who) say("%s holds Auto Standby and Auto Power Off (hold=1)", who);
        else say("%s's hold let go", app_held);
        snprintf(app_held, sizeof app_held, "%s", who);
    }
    return *who != 0;
}

/* Stock's poweroff_page, where Auto Power Off, the Sleep Timer and General's Shut Down end: into_poweroff (0x501a48),
 * which also clears the Sleep Timer, then with no cable the power off, and with one the charge wait */
static void poweroff_page(const char *why) {
    power_fresh = 1;
    sleep_left = 0;
    if (cable_in != 1) {
        power_off(why);
        return;
    }
    /* stock's into_poweroff, then the page's own wait: the music and the radios stopped, on until Full or the
     * cable out; a press still lights the screen and a hold restarts (device_reboot) */
    say("%s with a cable in: the charge wait", why);
    ask("/run/vamp/play.sock", "Q2PLAY/1", "pause");
    if (!card_boot) ask("/run/vamp/net.sock", "Q2NET/1", "off");
    charge_wait = 1;
    tell("charge wait");
}

static void idle_poll(unsigned long long t) {
    long long dt = ticked_at ? (long long)(t - ticked_at) * time_scale : 0;
    ticked_at = t;
    if (charge_wait) {
        read_battery();
        if (cable_in != 1 || !strcmp(bat.status, "Full")) charge_wait = 0, power_off(cable_in != 1 ? "the charge wait's cable out" : "the charge wait's Full");
        return;
    }
    if (power_fresh) standby_left = standby_s * 1000ll, savepower_left = savepower_s * 1000ll, power_fresh = 0;
    if (!standby_s && !savepower_s) return;
    if (app_holds()) { /* whole again at the next tick, as each of today's reads makes them */
        power_fresh = 1;
        return;
    }
    if (power_held()) return;
    if (savepower_s && (savepower_left -= dt) <= 0) {
        poweroff_page("unused, auto power off");
        return;
    }
    if (standby_s && cable_in != 1 && (standby_left -= dt) <= 0) {
        say("unused %d s: auto standby", standby_s);
        standby();
        use_now(); /* stock's device_standby: the times whole from the resume */
    }
}

/* ---- the Sleep Timer (docs/sysd.md#the-sleep-timer) ----
 * Stock's sleepshutdown_page (systemset_sleepshutdown_page_init, 0x4d1224): its hours (0 to 23) and minutes (0 to
 * 59) become g_sleep_time (0xa4cb84), seconds, with g_sleepflag (0xa4cb88) its switch, both in RAM alone.
 * check_to_poweroption takes a second off each second whatever plays or is plugged in, and at zero opens
 * poweroff_page. Here Q2SYS/1 sleep SECONDS, whole minutes from 1 to 23:59 (0:00 never ends on stock), counted on
 * the 1 s tick by the monotonic clock, which a Standby's suspend stops as it stops demo; at zero "sleep end" told,
 * q2ui's "Shutdown" toast, and Auto Power Off's end (poweroff_page above). Nothing is saved: a restart forgets it,
 * as demo's does. */
#define SLEEP_MAX_S (23 * 3600 + 59 * 60)
static unsigned long long sleep_ticked;

static void sleep_set(int s) {
    if (!s && !sleep_left) return;
    sleep_left = s * 1000ll, sleep_ticked = now_ms();
    if (s) say("sleep timer: %d s", s), tell("sleep left=%d", s);
    else say("sleep timer off"), tell("sleep off");
}

/* "sleep SECONDS"'s number: 1 to 5 digits with no leading 0, a whole minute within the page's range; else -1 */
static int sleep_secs(const char *v) {
    size_t n = strspn(v, "0123456789");
    if (!n || n > 5 || v[n] || *v == '0') return -1;
    int s = atoi(v);
    return s >= 60 && s <= SLEEP_MAX_S && !(s % 60) ? s : -1;
}

static void sleep_poll(unsigned long long t) {
    if (!sleep_left) return;
    sleep_left -= (long long)(t - sleep_ticked) * time_scale, sleep_ticked = t;
    if (sleep_left > 0) return;
    sleep_left = 0;
    tell("sleep end");
    ui_say("toast Shutdown");
    poweroff_page("the sleep timer");
}

/* ---- the jacks (docs/sysd.md#the-jacks) ----
 * Stock's check_headset_status (0x4f335c, once a second): PA07 the 3.5 mm jack, PA08 the 4.4 mm, 0 plugged, read here
 * through the kernel's GPIO class (port A's base is 0). A plug counts at once; an unplug only when a read at least
 * JACK_UNPLUG_MS after the first unplugged one still says so (today's Vamp's jack_detect.c: powering the DAC up reads
 * PA07 unplugged for about 120 ms with a cable in). At an unplug that counts, music playing is paused, as stock's
 * config_po_output and config_bal_output do whatever the output. */
#define JACK_UNPLUG_MS 300
static const int JACK_GPIO[2] = {7, 8};
static const char *const JACK_WORD[2] = {"po", "bal"}, *const JACK_NAME[2] = {"3.5 mm", "4.4 mm"};
static int jack_in[2] = {-1, -1};              /* 1 plugged, 0 not, -1 not read yet */
static unsigned long long jack_out_at[2];      /* the first unplugged read not yet counted, 0 none */

static int gpio_in(int n, int *v) {
    char p[300];
    snprintf(p, sizeof p, "%s/gpio%d/value", path("/sys/class/gpio"), n);
    if (!read_int(p, v)) return 0;
    char num[8];
    snprintf(num, sizeof num, "%d", n);
    write_text(path("/sys/class/gpio/export"), num); /* not exported yet: it stays an input, as it comes */
    return read_int(p, v);
}

/* /run/vamp/jack, "po=N bal=N" (1 plugged), written whole at each change: q2playd's, for the output it readies at a
 * song's start (docs/playd.md#the-dacs-output) */
static void jack_write(void) {
    char tmp[320], dst[300];
    snprintf(dst, sizeof dst, "%s", path("/run/vamp/jack")), snprintf(tmp, sizeof tmp, "%s.tmp", dst);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "po=%d bal=%d\n", jack_in[0], jack_in[1]);
    if (fclose(f) || rename(tmp, dst)) unlink(tmp);
}

static void jack_poll(unsigned long long t) {
    int was[2] = {jack_in[0], jack_in[1]};
    for (int i = 0; i < 2; ++i) {
        int raw;
        if (gpio_in(JACK_GPIO[i], &raw)) continue;
        int plugged = raw == 0;
        if (jack_in[i] < 0) {
            jack_in[i] = plugged;
            say("%s jack %s", JACK_NAME[i], plugged ? "plugged" : "unplugged");
        } else if (plugged) {
            if (jack_out_at[i]) say("%s jack: an unplugged read that did not last, ignored", JACK_NAME[i]);
            jack_out_at[i] = 0;
            if (!jack_in[i]) jack_in[i] = 1, say("%s jack plugged", JACK_NAME[i]), tell("jack %s 1", JACK_WORD[i]);
        } else if (jack_in[i] && !jack_out_at[i]) {
            jack_out_at[i] = t | 1;
        } else if (jack_in[i] && t >= jack_out_at[i] + JACK_UNPLUG_MS) {
            jack_in[i] = 0, jack_out_at[i] = 0;
            say("%s jack unplugged", JACK_NAME[i]);
            tell("jack %s 0", JACK_WORD[i]);
            if (music_playing()) ask("/run/vamp/play.sock", "Q2PLAY/1", "pause");
        }
    }
    if (was[0] != jack_in[0] || was[1] != jack_in[1]) jack_write();
}

/* ---- heat (docs/sysd.md#heat): today's Vamp's overheat guardian (patch/q2guard_core.c, q2guard_pmic.c), its
 * device side and demo's side in one. A sample every GUARD_TICK_MS: the AXP2101's die through its I2C window (on a
 * thread of its own, as each window waits 1 s), the CPU's busy share, the charger's state; guard_step decides. Its
 * events are told to watchers (heat warn|nosensor|ok|loadwarn left=S|cancelled|off) and shown through Q2UI/1 when
 * q2ui serves it; a power-off pauses the music and powers off GUARD_CARD_MS later, as demo's card does. On a card
 * boot today's Vamp's own q2guard runs beside us and owns the PMIC's window: nothing here then. */
#define GUARD_TICK_MS 5000
#define PMIC_DEV "/dev/i2c-6"
#define PMIC_ADDR 0x34
#define I2C_SLAVE_FORCE 0x0706
#define I2C_SMBUS 0x0720
#define I2C_SMBUS_BYTE_DATA 2
int card_mounted(void) { return 0; } /* card_store.c's question: q2sysd keeps no heat log */
static char heat_file[128];          /* --heat-file: a temperature in tenths, or "none", in place of the PMIC */
static struct guard guard;
static struct pmic pmic;
static int pmic_fd = -1, heat_die = GUARD_NONE, heat_cancel, heat_slept, heat_on;
static pthread_mutex_t heat_mu = PTHREAD_MUTEX_INITIALIZER;
static unsigned long long heat_at, heat_off_ms;
static unsigned long long cpu_all, cpu_idle;

struct smbus_args { char read_write; unsigned char command; unsigned size; unsigned char *data; };
static int smbus(int rw, int reg, unsigned char *d) {
    struct smbus_args a = {(char)rw, (unsigned char)reg, I2C_SMBUS_BYTE_DATA, d};
    return ioctl(pmic_fd, I2C_SMBUS, &a);
}
static int bus_rd(void *c, int reg) { (void)c; unsigned char d[34]; return smbus(1, reg, d) < 0 ? -1 : d[0]; }
static int bus_wr(void *c, int reg, int v) { (void)c; unsigned char d[34] = {(unsigned char)v}; return smbus(0, reg, d) < 0 ? -1 : 0; }
static void bus_sleep(void *c, int ms) { (void)c, usleep((unsigned)ms * 1000u); }
static const struct pmic_bus pmic_bus = {bus_rd, bus_wr, bus_sleep, 0};

static void *pmic_thread(void *arg) {
    (void)arg;
    for (;;) {
        int adc = -1, t = pmic_sample(&pmic_bus, &pmic, &adc);
        if (pmic.note[0]) say("%s", pmic.note), pmic.note[0] = 0;
        pthread_mutex_lock(&heat_mu);
        heat_die = t;
        pthread_mutex_unlock(&heat_mu);
        if (pmic.state == PMIC_OFF) return 0;
        usleep((GUARD_TICK_MS - PMIC_WINDOW_MS) * 1000u / (unsigned)time_scale);
    }
}

static void heat_start(void) {
    if (heat_file[0]) { heat_on = 1; return; }
    if (card_boot) { say("heat: a card boot, today's Vamp's q2guard guards"); return; }
    pmic_fd = open(path(PMIC_DEV), O_RDWR | O_CLOEXEC);
    if (pmic_fd < 0 || ioctl(pmic_fd, I2C_SLAVE_FORCE, PMIC_ADDR) < 0) {
        say("heat: %s %s: the CPU's load watched instead", PMIC_DEV, pmic_fd < 0 ? "does not open" : "refuses 0x34");
        pmic.state = PMIC_OFF;
    } else {
        pthread_t th;
        if (pthread_create(&th, 0, pmic_thread, 0)) pmic.state = PMIC_OFF; else pthread_detach(th);
    }
    heat_on = 1;
}

static int busy_now(void) {
    char b[512];
    FILE *f = fopen(path("/proc/stat"), "r");
    size_t n = f ? fread(b, 1, sizeof b - 1, f) : 0;
    if (f) fclose(f);
    b[n] = 0;
    unsigned long long v[8] = {0}, all = 0;
    if (strncmp(b, "cpu ", 4)) return -1;
    const char *p = b + 4;
    for (int i = 0; i < 8; ++i) { while (*p == ' ') ++p; while (*p >= '0' && *p <= '9') v[i] = v[i] * 10 + (unsigned)(*p++ - '0'); }
    for (int i = 0; i < 8; ++i) all += v[i];
    unsigned long long idle = v[3] + v[4], da = all - cpu_all, di = idle - cpu_idle;
    int first = !cpu_all;
    cpu_all = all, cpu_idle = idle;
    return first || !da ? -1 : (int)(100 - di * 100 / da);
}

static void ui_say(const char *line); /* Q2UI/1 to q2ui (ui/notice.c), kept a while when q2ui is not up */

static void heat_poll(unsigned long long t) {
    if (!heat_on || t < heat_at + GUARD_TICK_MS / (unsigned)time_scale) return;
    heat_at = t;
    int temp = GUARD_NONE;
    if (heat_file[0]) {
        char b[16] = "";
        FILE *f = fopen(path(heat_file), "r");
        if (f && fgets(b, sizeof b, f)) temp = b[0] == '-' || (b[0] >= '0' && b[0] <= '9') ? atoi(b) : GUARD_NONE;
        if (f) fclose(f);
    } else {
        pthread_mutex_lock(&heat_mu);
        temp = heat_die;
        pthread_mutex_unlock(&heat_mu);
    }
    struct guard_in in = {(unsigned)(t * (unsigned)time_scale), temp, busy_now(), heat_cancel, guard.off, 1,
                          (cable_in == 1 ? GUARD_CHARGE_CABLE : 0) | (!strcmp(bat.status, "Charging") ? GUARD_CHARGE_CHARGING : 0),
                          heat_slept};
    heat_cancel = heat_slept = 0;
    struct guard_out o;
    guard_step(&guard, &in, &o);
    switch (o.event) {
    case EV_WARN: say("heat: warm (%d.%d C)", temp / 10, temp % 10), tell("heat warn"), ui_say("toast Q2%20is%20getting%20hot"); break;
    case EV_SENSOR_DOWN:
        say("heat: no sensor usable: %s", guard_why(&guard)), tell("heat nosensor");
        ui_say("ask heat-sensor No%20Temperature%20Sensor Overheat%20protection%20watches%20the%20load%20instead OK");
        break;
    case EV_SENSOR_OK: say("heat: the sensor is back"), tell("heat ok"), ui_say("withdraw heat-sensor"); break;
    case EV_LOAD_WARN:
        say("heat: working hard with no sensor"), tell("heat loadwarn left=%d", GUARD_LOAD_MS / 1000);
        ui_say("ask heat-load Q2%20has%20been%20working%20hard It%20shuts%20down%20in%2060%20s%20to%20cool%20off Cancel Shut%20Down");
        break;
    case EV_LOAD_CANCELLED: say("heat: the load warning cancelled"), tell("heat cancelled"), ui_say("withdraw heat-load"); break;
    case EV_OFF:
        say("heat: %s: powering off in %d s", guard.off_why == 'L' ? "the load with no sensor" : "too hot", GUARD_CARD_MS / 1000);
        ask("/run/vamp/play.sock", "Q2PLAY/1", "pause");
        tell("heat off");
        ui_say("toast Q2%20is%20too%20hot.%20Shutting%20down%20to%20cool%20off.");
        heat_off_ms = t + GUARD_CARD_MS / (unsigned)time_scale;
        break;
    }
    static int powered;
    if (!powered && (o.power_off || (heat_off_ms && t >= heat_off_ms))) powered = 1, heat_off_ms = 0, power_off("heat");
}

/* Q2UI/1 (docs/platform/notices.md), held open while q2ui serves it: a line sent, an ask's answer read later in the
 * loop. A line q2ui cannot take yet (no socket: at boot q2ui waits for the boot animation, and a countdown or a sensor
 * missing is said at q2sysd's first ticks; or q2ui restarting) is kept, UI_KEEP of them in order, and sent at the next
 * line or tick that reaches q2ui, unless UI_KEEP_MS old by then. The watchers' lines are told anyway. */
#define UI_KEEP 4
#define UI_KEEP_MS 15000
static int ui_fd = -1;
static char ui_in[256];
static size_t ui_n;
static struct { char line[300]; unsigned long long at; } ui_kept[UI_KEEP];
static int ui_n_kept;

static int ui_send(const char *line) { /* 0 sent */
    if (ui_fd < 0) {
        struct sockaddr_un a = {.sun_family = AF_UNIX};
        snprintf(a.sun_path, sizeof a.sun_path, "%s", path("/run/vamp/ui.sock"));
        ui_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (ui_fd < 0 || connect(ui_fd, (struct sockaddr *)&a, sizeof a)) {
            if (ui_fd >= 0) close(ui_fd), ui_fd = -1;
            return -1;
        }
        ui_n = 0;
        if (send(ui_fd, "Q2UI/1\n", 7, MSG_NOSIGNAL) != 7) return close(ui_fd), ui_fd = -1, -1;
    }
    char b[300];
    int n = snprintf(b, sizeof b, "%s\n", line);
    if (n < 0 || n >= (int)sizeof b) return 0; /* too long to send at all: not kept either */
    if (send(ui_fd, b, (size_t)n, MSG_NOSIGNAL) != n) return close(ui_fd), ui_fd = -1, -1;
    return 0;
}

/* the kept lines, oldest first, once q2ui takes them; each tick and before a new line */
static void ui_flush(void) {
    unsigned long long t = now_ms();
    while (ui_n_kept && (t >= ui_kept[0].at + UI_KEEP_MS || !ui_send(ui_kept[0].line)))
        memmove(ui_kept, ui_kept + 1, (size_t)--ui_n_kept * sizeof *ui_kept);
}

static void ui_say(const char *line) {
    ui_flush();
    if (!ui_n_kept && !ui_send(line)) return;
    if (ui_n_kept == UI_KEEP) memmove(ui_kept, ui_kept + 1, (size_t)--ui_n_kept * sizeof *ui_kept); /* the oldest goes */
    snprintf(ui_kept[ui_n_kept].line, sizeof ui_kept[ui_n_kept].line, "%s", line);
    ui_kept[ui_n_kept++].at = now_ms();
}

/* the UI's lines: its oks, and an ask's answer (heat-load 1 Cancel, 2 Shut Down) */
static void ui_read(void) {
    ssize_t got = recv(ui_fd, ui_in + ui_n, sizeof ui_in - 1 - ui_n, MSG_DONTWAIT);
    if (got <= 0) {
        if (got == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) close(ui_fd), ui_fd = -1;
        return;
    }
    ui_n += (size_t)got;
    ui_in[ui_n] = 0;
    for (char *nl; (nl = strchr(ui_in, '\n'));) {
        *nl = 0;
        if (!strcmp(ui_in, "answer heat-load 1")) heat_cancel = 1;
        else if (!strcmp(ui_in, "answer heat-load 2") && !guard.off) {
            say("heat: Shut Down on the load warning");
            ask("/run/vamp/play.sock", "Q2PLAY/1", "pause");
            power_off("heat, Shut Down");
        }
        ui_n -= (size_t)(nl + 1 - ui_in);
        memmove(ui_in, nl + 1, ui_n + 1);
    }
    if (ui_n >= sizeof ui_in - 1) ui_n = 0, ui_in[0] = 0;
}

static int zone_only;
static const char *reset_only;
static volatile sig_atomic_t stopping;
static void on_term(int s) { (void)s, stopping = 1; }

int main(int argc, char **argv) {
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--root") && i + 1 < argc) snprintf(root, sizeof root, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--poweroff") && i + 1 < argc) snprintf(poweroff_cmd, sizeof poweroff_cmd, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--heat-file") && i + 1 < argc) snprintf(heat_file, sizeof heat_file, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--reboot") && i + 1 < argc) snprintf(reboot_cmd, sizeof reboot_cmd, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--card-boot")) card_boot = 1;
        else if (!strcmp(argv[i], "zone")) zone_only = 1;
        else if (!strcmp(argv[i], "reset-files") && i + 1 < argc) reset_only = argv[++i];
        else if (!strcmp(argv[i], "--time-scale") && i + 1 < argc && atoi(argv[i + 1]) > 0) time_scale = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--app-uid") && i + 1 < argc) app_uid = atol(argv[++i]);
        else return fprintf(stderr, "usage: q2sysd [--root DIR] [--poweroff COMMAND] [--reboot COMMAND] [--card-boot] [--time-scale N] [--heat-file F] [--app-uid UID] [zone | reset-files KIND]\n"), 2;
    }
    if (reset_only) return reset_files(reset_only); /* rcK, the services stopped (docs/sysd.md#reset) */
    if (zone_only) { /* rcS, before any service: the zone set once (docs/sysd.md#the-clock) */
        mkdir(path("/run"), 0755), mkdir(path("/run/vamp"), 0755);
        zone_apply();
        return *zone_now ? 0 : 1;
    }
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, on_term);
    signal(SIGINT, on_term);
    for (int i = 0; i < CLIENTS; ++i) cl[i].fd = -1;
    mkdir(path("/run"), 0755);
    mkdir(path("/run/vamp"), 0755);
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    snprintf(a.sun_path, sizeof a.sun_path, "%s", path("/run/vamp/sys.sock"));
    unlink(a.sun_path);
    api_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (api_fd < 0 || q2perm_bind(api_fd, a.sun_path, path("/etc/group"), "settings") || listen(api_fd, CLIENTS)) /* 0660, the settings group's */
        say("%s: %s", a.sun_path, strerror(errno));
    find_backlight();
    /* A boot from flash has no demo before it, which lit the panel at the saved LIGHTNESS as it started
     * (config_lightness): the light is set here, the PWM's way. A card boot keeps the light today's Vamp left, and a
     * sysfs backlight device keeps the level its driver holds. */
    if (!card_boot && !backlight[0]) set_screen(1);
    open_inputs();
    read_battery();
    light_poll();
    say("%d input device(s), %d with the power key, backlight %s, screen %s", n_in, n_power, backlight[0] ? backlight : "none",
        screen_on ? "on" : "off");
    cable_poll();
    heat_start();
    wdt_start();
    mcu_up();
    unsigned long long battery_at = now_ms(), scanned_at = now_ms(), cable_at = now_ms();
    while (!stopping) {
        struct pollfd p[2 + INPUTS + CLIENTS];
        int n = 0;
        p[n++] = (struct pollfd){.fd = api_fd, .events = POLLIN};
        for (int i = 0; i < n_in; ++i) p[n++] = (struct pollfd){.fd = in_fd[i], .events = POLLIN};
        for (int i = 0; i < CLIENTS; ++i) p[n++] = (struct pollfd){.fd = cl[i].fd, .events = POLLIN};
        int ui_at = n;
        p[n++] = (struct pollfd){.fd = ui_fd, .events = POLLIN}; /* -1 with none: poll passes over it */
        unsigned long long t = now_ms();
        long long wait = (long long)(battery_at + BATTERY_S * 1000ull) - (long long)t;
        if (pressed_at) {
            long long hold = (long long)(pressed_at + HOLD_MS) - (long long)t;
            if (hold < wait) wait = hold;
        }
        if (!n_power && (long long)(scanned_at + RESCAN_MS) - (long long)t < wait) wait = (long long)(scanned_at + RESCAN_MS) - (long long)t;
        if ((long long)(cable_at + CABLE_MS) - (long long)t < wait) wait = (long long)(cable_at + CABLE_MS) - (long long)t;
        if (usb_mode == USB_CAR && wait > 500) wait = 500;
        if (heat_on) {
            long long h = (long long)(heat_at + GUARD_TICK_MS / (unsigned)time_scale) - (long long)t;
            if (h < wait) wait = h;
        }
        if (fm.live && wait > 200) wait = 200; /* the jingle's end seen within 200 ms */
        if (wait < 0) wait = 0;
        if (poll(p, (nfds_t)n, (int)wait) < 0 && errno != EINTR) break;
        if (p[0].revents & POLLIN) {
            int fd = accept4(api_fd, 0, 0, SOCK_CLOEXEC), i = 0;
            while (fd >= 0 && i < CLIENTS && cl[i].fd >= 0) ++i;
            if (fd >= 0 && i == CLIENTS) close(fd);
            else if (fd >= 0) cl[i] = (struct client){.fd = fd};
        }
        for (int i = 0; i < n_in; ++i)
            if (p[1 + i].revents) read_input(in_fd[i]);
        for (int i = 0; i < CLIENTS; ++i)
            if (cl[i].fd >= 0 && p[1 + n_in + i].fd == cl[i].fd && p[1 + n_in + i].revents) client_read(&cl[i]);
        if (ui_fd >= 0 && p[ui_at].fd == ui_fd && p[ui_at].revents) ui_read();
        t = now_ms();
        if (pressed_at && t >= pressed_at + HOLD_MS) {
            if (charge_wait) reboot_now("the power key held in the charge wait");
            else power_off("the power key held");
        }
        if (t >= battery_at + BATTERY_S * 1000ull) read_battery(), battery_at = t;
        if (!n_power && t >= scanned_at + RESCAN_MS) open_inputs(), scanned_at = t;
        if (t >= cable_at + CABLE_MS) {
            wdt_feed();
            cable_poll(), cable_at = t;
            if (bat.level >= 0 && bat.level < LOW_FLOOR) read_battery(), battery_at = t;
            low_poll();
            car_power_poll();
            ui_flush();
            dac_charge_poll();
            light_poll();
            if (screen_on && light_s && t >= used_at + (unsigned long long)light_s * 1000) {
                say("unused %d s: the screen off", light_s);
                used_at = t; /* a screen that cannot go off is tried again a whole time later */
                set_screen(0);
            }
            sleep_poll(t);
            idle_poll(t);
            jack_poll(t);
        }
        heat_poll(t);
        find_poll(t);
        if (usb_mode == USB_CAR) car_poll();
    }
    find_stop("the end");
    for (int i = 0; i < 100 && fm.live; ++i) usleep(10000); /* the pin low and the channel released first */
    unlink(path("/run/vamp/finding"));
    wdt_stop();
    unlink(path("/run/vamp/sys.sock"));
    return 0;
}
