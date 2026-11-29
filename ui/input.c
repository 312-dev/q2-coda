/* The wheel, the buttons and the touchscreen, read from their evdev devices by name:
 * "hyn_sliderbar", a finger's place round the ring as ABS_X 1 to 200 a turn, "md-gpio-keys" and
 * "hyn_ts" (docs/hardware.md). A tick is
 * WHEEL_TICK_UNITS of travel at Wheel Sensitivity's 50%, and that scaled by its percent, as the payload's
 * (patch/playback.c wheel_sample, wheel_apply); x falls as
 * the finger goes clockwise, which is down a list. The fds are for poll: nothing here waits.
 *
 * Between ticks the wheel says how far toward the next one the finger has turned (IN_TUG, the
 * share of a tick, signed as a tick's value is), which is what the selection leans by
 * (docs/oled-design.md#selection-bar); the finger leaving is a tug of 0. A key held KEY_HOLD_MS
 * is IN_KEY_HOLD once, and its release is then not a key up but IN_KEY_LET: a hold and a press are two acts.
 *
 * A page that asks (ui_page.ring) is sent the ring itself as well, IN_RING: the thumb's place, whether it is on the
 * ring and its travel since the report before, stamped when the report happened. The ticks and tugs are made the
 * same with or without it, and a page that does not ask is sent none.
 *
 * The touchscreen is "hyn_ts": ABS_PRESSURE 1 and 0 for a finger down and up (a Q2's sends no BTN_TOUCH; the
 * emulator's stand-in sends both, either is taken), ABS_X and ABS_Y on the panel's own 320 x 375 portrait axes,
 * which the upright screen turns a quarter (tools/q2remote.py touch_xy): upright x is the panel's y,
 * upright y is 319 less its x. A finger is IN_TOUCH_DOWN at its first place, IN_TOUCH_MOVE at each
 * new one and IN_TOUCH_UP where it was last. */
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include <linux/input.h>
/* An event's time by the kernel header's own names, which a libc with a 64-bit time_t on a 32-bit Q2 needs (Vamp OS's:
 * the struct has no timeval there); headers before Linux 4.16 (today's Vamp's toolchain) have only the timeval. */
#ifndef input_event_sec
#define input_event_sec time.tv_sec
#define input_event_usec time.tv_usec
#endif

#include "q2ui.h"

#define WHEEL_TICK_UNITS 28

static int wheel_fd = -1, keys_fd = -1, touch_fd = -1;
static int touching, have_last, last_x, x, acc;
static struct {
    int code; /* the key that is down, 0 none */
    unsigned at;
    int held; /* its hold was reported */
} down;

static struct {
    int raw_x, raw_y, down, was, sent_x, sent_y;
} ts;

/* The wheel's speed, measured as demo's wheel thread does (patch/playback.c wheel_speed_sample,
 * Rockbox's iPod driver): each click of SPEED_CLICK degrees of travel over its time, averaged as
 * (15 v + new) / 16, and back to 0 on a reversal, a new touch or SPEED_IDLE_MS without travel;
 * travel in 1/FINE units, the speed in 1/256 degrees a second. A sample is timed by the kernel's
 * stamp on it, else when it is read. The constants are patch/offsets.inc's WHEEL_SPEED_*. */
#define FINE 16
#define SPEED_CLICK 15
#define SPEED_IDLE_MS 250
#define SPEED_TOP 4000
/* a tick's travel in 1/FINE units at Wheel Sensitivity's percent (config.c): WHEEL_TICK_UNITS at 50%, as patch/playback.c
 * wheel_apply makes it */
static int tick_fine(void) {
    int p = config_wheel_pct();
    return (WHEEL_TICK_UNITS * FINE * WHEEL_PCT_DEFAULT + p / 2) / p;
}
float input_tick_units(void) { return (float)tick_fine() / FINE; }
static struct {
    int speed, dir, moved;
    unsigned at;
} sp;
static void speed_sample(int d, unsigned ms) {
    if (ms - sp.at >= SPEED_IDLE_MS || (d && sp.dir && (d ^ sp.dir) < 0)) {
        sp.speed = sp.moved = 0, sp.dir = d;
        if (d) sp.at = ms;
        return;
    }
    if (!d) return;
    sp.dir = d;
    sp.moved += d < 0 ? -d : d;
    if (sp.moved > 100 * FINE) sp.moved = 100 * FINE;
    int click = SPEED_CLICK * FINE * 200 / 360, dt = (int)(ms - sp.at);
    if (sp.moved < click || dt <= 0) return;
    int v = sp.moved * 225 * 128 / dt;
    if (v > SPEED_TOP << 8) v = SPEED_TOP << 8;
    sp.speed += (v - sp.speed) * sp.moved / (15 * click + sp.moved);
    sp.moved = 0, sp.at = ms;
}

/* patch/volume.c vol_accel on a tick's speed: (speed / VOL_ACCEL_START)^4 rounded, 1 to
 * VOL_ACCEL_MAX (patch/offsets.inc's 270, 10, and VOL_ACCEL_TOP 1000 the speed's cap) */
int wheel_steps(int speed) {
    unsigned v = speed < 0 ? 0 : speed > 1000 ? 1000 : (unsigned)speed;
    unsigned r = v * 256 / 270, r2 = r * r >> 8, n = ((r2 * r2 >> 8) + 128) >> 8;
    return n < 1 ? 1 : n > 10 ? 10 : (int)n;
}

static unsigned now_ms(void) { return (unsigned)(mono_us() / 1000u); }
/* When the first event of a read happened, on mono_us's clock (the stats' latency, ui.c): evdev stamps events on the
 * wall clock, so its age there is taken from now. An event with no stamp, or one stamped in the future or more than a
 * second back (the clock set meanwhile), is taken as happening now. */
uint64_t input_at_us;
static void stamp(const struct input_event *e) {
    if (input_at_us) return;
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    int64_t ev = (int64_t)e->input_event_sec * 1000000 + (int64_t)e->input_event_usec,
            age = (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000 - ev;
    input_at_us = mono_us() - (ev && age > 0 && age < 1000000 ? (uint64_t)age : 0);
}

/* An axis's value as the device holds it (EVIOCGABS), else keep. The input core sends an ABS value only when it
 * changes, so a finger's first sample after q2ui starts carries no axis still at its last value: without this the
 * axis read 0 (a tap's y 319; a wheel turn's first move a jump from 0, three fast ticks the wrong way). */
static int abs_now(int fd, int code, int keep) {
    struct input_absinfo a;
    return fd >= 0 && ioctl(fd, EVIOCGABS(code), &a) == 0 ? a.value : keep;
}

int input_open(const char *dir) {
    for (int i = 0; i < 8; ++i) {
        char path[160], name[64] = "";
        snprintf(path, sizeof path, "%s/event%d", dir, i);
        /* read and write: a FIFO standing in for the device would wait for its writer */
        int fd = open(path, O_RDWR | O_NONBLOCK);
        if (fd < 0) continue;
        if (ioctl(fd, EVIOCGNAME(sizeof name), name) < 0) {
            /* a host run's FIFOs answer no ioctl: by the emulator's numbering */
            strcpy(name, i == 3 ? "hyn_sliderbar" : i == 1 ? "md-gpio-keys" : i == 2 ? "hyn_ts" : "");
        }
        if (!strcmp(name, "hyn_sliderbar") && wheel_fd < 0)
            wheel_fd = fd;
        else if (!strcmp(name, "hyn_ts") && touch_fd < 0)
            touch_fd = fd;
        else if (!strcmp(name, "md-gpio-keys") && keys_fd < 0)
            keys_fd = fd;
        else
            close(fd);
    }
    x = abs_now(wheel_fd, ABS_X, x);
    ts.raw_x = abs_now(touch_fd, ABS_X, ts.raw_x), ts.raw_y = abs_now(touch_fd, ABS_Y, ts.raw_y);
    return wheel_fd >= 0 || keys_fd >= 0 ? 0 : -1;
}

int input_fds(int *fds, int max) {
    int n = 0;
    if (wheel_fd >= 0 && n < max) fds[n++] = wheel_fd;
    if (keys_fd >= 0 && n < max) fds[n++] = keys_fd;
    if (touch_fd >= 0 && n < max) fds[n++] = touch_fd;
    return n;
}

/* When a wheel event happened, in ms on mono_us's clock, the one every input_t's ms is on (IN_RING's stamp): its
 * kernel stamp's age taken from now, as stamp does; now for an event with no stamp or one out of the last second. */
static unsigned happened_ms(const struct input_event *e) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    int64_t ev = (int64_t)e->input_event_sec * 1000000 + (int64_t)e->input_event_usec,
            age = (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000 - ev;
    return (unsigned)((mono_us() - (ev && age > 0 && age < 1000000 ? (uint64_t)age : 0)) / 1000u);
}
/* IN_RING for the top page, if it asks: the thumb on the ring or gone, where, and its travel */
static int ring_event(const struct input_event *e, int on, int travel, input_t *out, int max) {
    if (max < 1 || !ui_ring_wanted()) return 0;
    out[0] = (input_t){ IN_RING, on, 0, happened_ms(e), x, travel };
    return 1;
}

static int wheel_event(const struct input_event *e, input_t *out, int max) {
    int n = 0;
    unsigned at = e->input_event_sec || e->input_event_usec
                      ? (unsigned)(e->input_event_sec * 1000 + e->input_event_usec / 1000)
                      : now_ms();
    if (e->type == EV_ABS && e->code == ABS_X) x = e->value;
    if ((e->type == EV_KEY && e->code == BTN_TOUCH) ||
        (e->type == EV_ABS && e->code == ABS_PRESSURE)) {
        int was = touching;
        touching = e->value != 0;
        if (!touching) have_last = 0, acc = 0;
        if (was && !touching && max > 0) {
            out[0] = (input_t){ IN_TUG, 0, 0, now_ms() };
            return 1 + ring_event(e, 0, 0, out + 1, max - 1);
        }
    }
    if (e->type != EV_SYN || !touching) return 0;
    if (!have_last) {
        have_last = 1, last_x = x;
        sp.speed = sp.moved = sp.dir = 0, sp.at = at; /* a new touch starts from rest */
        return ring_event(e, 1, 0, out, max);
    }
    int d = x - last_x;
    d = d < -WHEEL_TURN / 2 ? d + WHEEL_TURN : d > WHEEL_TURN / 2 ? d - WHEEL_TURN : d;
    last_x = x;
    if (d) n += ring_event(e, 1, -d, out, max); /* before its ticks, so a full buffer drops a tick's tug, not the place */
    speed_sample(d * FINE, at);
    if (d && (d ^ acc) < 0) acc = 0; /* reversed: the carry the other way is dropped */
    int units = tick_fine();
    static int acc_units; /* the tick acc is counted against: a change mid-turn keeps the carry's share of a tick */
    if (units != acc_units) acc = acc_units ? acc * units / acc_units : 0, acc_units = units;
    acc += d * FINE;
    while ((acc >= units || acc <= -units) && n < max) {
        int dir = acc > 0 ? 1 : -1;
        acc -= dir * units;
        out[n++] = (input_t){ IN_TICK, -dir, 0, now_ms(), 0, 0, sp.speed >> 8 };
    }
    if (d && n < max) out[n++] = (input_t){ IN_TUG, 0, (float)-acc / units, now_ms() };
    return n;
}

/* A script's wheel (main.c's "wheel" line): the finger at x round the ring, or lifted, at ms, through the same reading
 * as the device's events, so its ticks, tugs and speed are the ones a real turn would give. */
int input_wheel_feed(int x, int touching, unsigned ms, input_t *out, int max) {
    struct input_event e[3] = { { .type = EV_ABS, .code = ABS_X, .value = x },
                                { .type = EV_ABS, .code = ABS_PRESSURE, .value = touching },
                                { .type = EV_SYN } };
    int n = 0;
    for (int k = 0; k < 3; ++k) {
        e[k].input_event_sec = ms / 1000, e[k].input_event_usec = ms % 1000 * 1000;
        n += wheel_event(&e[k], out + n, max - n);
    }
    for (int k = 0; k < n; ++k) out[k].ms = ms; /* on the script's clock, not this machine's */
    return n;
}

static int touch_event(const struct input_event *e, input_t *out, int max) {
    if (e->type == EV_ABS && e->code == ABS_X) ts.raw_x = e->value;
    if (e->type == EV_ABS && e->code == ABS_Y) ts.raw_y = e->value;
    /* a Q2's panel says a finger by ABS_PRESSURE alone (recorded on one, 2026-11-27: no BTN_TOUCH, though it lists
     * EV_KEY); the emulator's stand-in sends both */
    if ((e->type == EV_KEY && e->code == BTN_TOUCH) || (e->type == EV_ABS && e->code == ABS_PRESSURE)) ts.down = e->value != 0;
    if (e->type != EV_SYN || max < 1) return 0;
    int x = ts.raw_y, y = SCREEN_H - 1 - ts.raw_x, was = ts.was;
    x = x < 0 ? 0 : x >= SCREEN_W ? SCREEN_W - 1 : x;
    y = y < 0 ? 0 : y >= SCREEN_H ? SCREEN_H - 1 : y;
    ts.was = ts.down;
    if (!ts.down && !was) return 0;
    if (!ts.down) x = ts.sent_x, y = ts.sent_y; /* lifting: where it last was */
    else if (was && x == ts.sent_x && y == ts.sent_y) return 0;
    ts.sent_x = x, ts.sent_y = y;
    out[0] = (input_t){ !was ? IN_TOUCH_DOWN : ts.down ? IN_TOUCH_MOVE : IN_TOUCH_UP, 0, 0, now_ms(), x, y };
    return 1;
}

int input_read(input_t *out, int max) {
    struct input_event e[32];
    int n = 0;
    input_at_us = 0;
    for (;;) {
        long got = wheel_fd >= 0 ? read(wheel_fd, e, sizeof e) : 0;
        if (got < (long)sizeof *e) break;
        stamp(e);
        for (unsigned i = 0; i < got / sizeof *e; ++i) n += wheel_event(&e[i], out + n, max - n);
    }
    for (;;) {
        long got = keys_fd >= 0 ? read(keys_fd, e, sizeof e) : 0;
        if (got < (long)sizeof *e) break;
        stamp(e);
        for (unsigned i = 0; i < got / sizeof *e && n < max; ++i) {
            if (e[i].type != EV_KEY || e[i].value == 2) continue;
            if (e[i].value) {
                down.code = e[i].code, down.at = now_ms(), down.held = 0;
                out[n++] = (input_t){ IN_KEY_DOWN, e[i].code, 0, down.at };
            } else {
                out[n++] = (input_t){ down.code == e[i].code && down.held ? IN_KEY_LET : IN_KEY_UP, e[i].code, 0, now_ms() };
                if (down.code == e[i].code) down.code = 0;
            }
        }
    }
    for (;;) {
        long got = touch_fd >= 0 ? read(touch_fd, e, sizeof e) : 0;
        if (got < (long)sizeof *e) break;
        stamp(e);
        for (unsigned i = 0; i < got / sizeof *e; ++i) n += touch_event(&e[i], out + n, max - n);
    }
    if (down.code && !down.held && now_ms() - down.at >= KEY_HOLD_MS && n < max) {
        down.held = 1;
        out[n++] = (input_t){ IN_KEY_HOLD, down.code, 0, now_ms() };
    }
    return n;
}

int input_wait_ms(void) {
    if (!down.code || down.held) return -1;
    unsigned gone = now_ms() - down.at;
    return gone >= KEY_HOLD_MS ? 0 : (int)(KEY_HOLD_MS - gone);
}

void input_flush(void) {
    struct input_event e[32];
    while (wheel_fd >= 0 && read(wheel_fd, e, sizeof e) >= (long)sizeof *e);
    while (keys_fd >= 0 && read(keys_fd, e, sizeof e) >= (long)sizeof *e);
    while (touch_fd >= 0 && read(touch_fd, e, sizeof e) >= (long)sizeof *e);
    touching = have_last = acc = 0;
    ts.down = ts.was = 0;
    down.code = 0;
}
