/* Radio (docs/oled-design.md#radio, docs/internals.md#radio-home): Home's row under the Library, the FM stations that
 * reach the Q2's place on a dial, q2ui's own on Vamp OS over Q2RADIO/1 (docs/platform/radio.md on feat/vamp-os-base,
 * served by q2tuner; ui/api.c hands its lines here, radio_said). Off Vamp OS Home's row opens demo's page
 * (patch/radio_tuner.c), whose screens and rules these are, screen for screen.
 *
 * The service owns the list, the receiver and the saved place; the page owns every drawing and every input rule, and
 * tells the service where the needle is (`tune F`), never the other way round but for `seek`. Frequencies are in
 * 10 kHz, as the protocol's (9990 is 99.9 MHz).
 *
 * - Loading: the spinner and "Finding stations near you…" (or "Looking up your ZIP Code…" with a ZIP saved) and the
 *   seconds so far, until the first list comes. Opening the page with no receiver asks for the list (`stations`) and
 *   a fresh fetch (`refresh`), as the payload's open forks q2radiofetch; with the receiver running it lands on the
 *   tuner where the dial was, the same receiver, no new search.
 * - Error: a fetch that brought nothing (`list state=failed`) with no list held, or after a place was asked:
 *   "Couldn’t find stations", the reason, Centre tries again (`refresh`), Return opens the ZIP entry.
 * - Tuner: the frequency the needle is at, the station's name above, its song (or Paused) and call sign and city
 *   below, once its stream sounds and its title has come or NO_TITLE_US of sound passed with none, fading in over
 *   REVEAL_US; a line wider than WORDS_W is the house marquee. The dial under a fixed needle. The wheel tunes FINE a
 *   tick, FAST when ticks come under FAST_US apart; a station is a detent, landed on when a step would end within
 *   CAPTURE of it or pass it, holding the next HOLD steps the same way; every step that moves the dial clicks. A tap
 *   on the dial (y DIAL_TOUCH down) tunes to the frequency under it, landing on a station within TAP_SNAP; a drag
 *   scrubs, a station within CAPTURE pulling it in. Next and Previous `seek up` and `seek down`; Play/Pause pauses
 *   and resumes (a receiver ended by someone else's Play, or in error, starts again with `tune`). Centre tapped swaps the dial for
 *   Now Playing's volume band, the wheel setting the volume (Q2PLAY/1's `volume`) until SCRUB_US after the last turn
 *   or press; a tap while it shows ends it; a second tap within DOUBLE_US, the wheel not turned between, undoes the
 *   first and turns the screen off. Centre held HOLD_US opens the stations list on the station heard. Return leaves
 *   to Home and the receiver plays on.
 * - The stations list (its own list page over the tuner, "radiolist"): each station's name and frequency, one with
 *   no stream dim, the one sounding marked playing; then Use My Location (`place here`) and Enter ZIP Code….
 *   Centre on a station tunes to it and goes back to the tuner, as Return does (the one sounding too: the list is not a
 *   list of songs, so its playing row is chosen, not Now Playing's way in: ui/list.c choose).
 * - ZIP entry: five digits from 60601 (the payload's start, whatever ZIP is saved), the wheel choosing, Centre or Next
 *   the next, the fifth asking `place zip Z`; Return or Previous a digit back, from the first the stations list.
 * - No Wi-Fi: while Q2NET/1 says Wi-Fi is not connected, a toast that stays says so over every screen of the page.
 * - Radio as Now Playing (docs/internals.md#radio-home, patch/now_source.c now_owner): while Q2RADIO/1's status says a
 *   receiver holds the player (receiver=1), Radio is what plays, the page open or not (radio_owner): Home's first row
 *   reads Playing or Paused by it, that row, Return on Home and Control Center's Now Playing open this page
 *   (now_push), and Home's art pane is Radio's (ui/radio_pane.c). It ends with the receiver: a song's `play` takes the
 *   player and q2tuner says idle. Now Playing's radio pill (ui_now.radio, patch/np_bar.c) is a song's radio, not this.
 *
 * ponytail: the payload reads the touch wheel raw on the tuner (a step every 12 degrees, 30 a turn); here a step is
 * a tick of the toolkit's wheel. Lifting it needs the wheel's travel from input.c, not only its ticks.
 * ponytail: the payload's click is louder and duller on a station, softer on a held detent and a scrub (`k` and a
 * loudness to its receiver); Q2RADIO/1 has no word for the click's loudness, so each step here is the house tick
 * click (ui_click), which q2gate sends on as Q2PLAY/1 `click wheel`, heard over the receiver too. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "q2ui.h"

#define LO 8790 /* the dial's ends, 87.9 to 107.9 MHz */
#define HI 10790
#define PX_MHZ 62           /* the dial's scale */
#define DIAL_Y 270          /* its baseline */
#define DIAL_TOUCH 225      /* a finger from here down is on the dial */
#define FADE 48             /* the dial's ends fading into the ground */
#define GLIDE_US 90000.0    /* the needle's time constant toward the dial's step */
#define FINE 2              /* a step, 0.02 MHz */
#define FAST 6              /* a fast one, 0.06 MHz */
#define FAST_US 35000u      /* ticks closer than this are fast */
#define CAPTURE 4           /* a station within 0.04 MHz of a step's end is landed on */
#define HOLD 3              /* and holds this many steps the same way */
#define HEAR 10             /* the station heard, for the list's selection: the nearest within 0.1 MHz */
#define TAP_SNAP 15         /* a tap on the dial lands on a station within 0.15 MHz */
#define NO_TITLE_US 4000000u /* the words with no title, after this much sound */
#define REVEAL_US 400000u
#define WORDS_W 315
#define MARQ_HOLD_US 1500000u
#define MARQ_PX 30 /* a second */
#define MARQ_GAP 40
#define MARQ_FADE 16
#define SCRUB_US 3000000u /* the volume band's time after the last turn or press (Now Playing's) */
#define DOUBLE_US 250000u /* a second Centre press this soon is a double press (page_now.c's) */
#define HOLD_US 550000u   /* Centre held this long opens the list (patch/navigation.h LR_HOLD_MS) */
#define VOL_X 24          /* the volume band: Now Playing's bar on the dial's row (patch/radio_tuner.c vol_band) */
#define VOL_W 322
#define VOL_Y 262
#define VOL_H 4
#define VOL_INSET 24
#define VOL_SPK_X 8
#define VOL_SPK 16
#define VOL_EASE 0.06f
#define TOAST_H 32 /* the standing toast, the house toast's measures (notice.c) */
#define TOAST_MID 252
#define TOAST_SIDE 16
#define TOAST_R 12
#define RISE 0.8f /* Inter's ascent of its line (1984 of 2478 units): a baseline from a line box's top */
#define ST_MAX 64 /* the protocol's most stations */

enum { LOADING, FAILED, TUNER, ZIP };

typedef struct {
    int freq, stream;
    char call[16], name[96], city[64];
} station;

/* What the service said, kept whether the page is open or not: the receiver outlives the page */
static struct {
    station st[ST_MAX], next[ST_MAX]; /* the list, and the one `stations` is giving */
    int n, next_n, listed;            /* listed: a list has come */
    char state[16], call[16], name[96], city[64], title[256], zip[8], near[64];
    int freq;     /* the status line's needle, -1 with none */
    int receiver; /* the status line's receiver=: 1 while a receiver holds the player */
    char why[16];      /* the last failed fetch's */
    int fetching;      /* a list state=loading not yet ended */
} sv = { .freq = -1 };

/* The page's own */
static struct radio_st {
    int open, screen;
    int freq, sent;            /* the dial, and the frequency last told (`tune`), -1 none */
    double from;               /* the needle's glide: from here toward freq, since glide_at */
    uint64_t glide_at;
    int det_f, det_left, det_d; /* the detent sat on, steps it still holds, and their way */
    uint64_t tick_at;
    int words;                  /* the station's words shown, since words_at; playing_at: its sound began */
    uint64_t words_at, playing_at;
    char shown_call[16];
    uint64_t marq_at[2];        /* each marquee line's clock, from when its text came */
    char marq_text[2][256];
    int vol;                    /* the volume band up, until vol_until */
    uint64_t vol_until;
    spring_t vol_x;
    int volume;                 /* its level as last set or read, -1 unknown */
    uint64_t down_at;           /* Centre down on the tuner, its hold due HOLD_US on; 0 none, or the hold went off */
    uint64_t tap_at;            /* the last tap, a double press's first */
    int tap_armed;
    int zip[5], zi;
    uint64_t fetch_at;          /* the loading screen's clock */
    int touch, tx, tf, moved;   /* a finger on the dial */
    int nowifi;
} rd;

static uint64_t now(void) { return ui_time(); }
static void dirty(void) {
    if (rd.open) ui_mark((rect_t){ 0, 0, SCREEN_W, SCREEN_H }), ui_again();
}

/* ---- the service's lines ---- */

static int field_int(const char *line, const char *key, int dflt) {
    char v[24];
    return api_field(line, key, v, sizeof v) && *v ? atoi(v) : dflt;
}
static void status_take(const char *line) {
    char state[16] = "";
    api_field(line, "state", state, sizeof state);
    int freq = field_int(line, "freq", -1);
    char call[16] = "";
    api_field(line, "call", call, sizeof call);
    /* the sound's start, for the words' wait: it begins again with another station */
    if (strcmp(state, "playing") || strcmp(call, sv.call)) rd.playing_at = 0;
    if (!strcmp(state, "playing") && !rd.playing_at) rd.playing_at = now();
    snprintf(sv.state, sizeof sv.state, "%s", state);
    snprintf(sv.call, sizeof sv.call, "%s", call);
    sv.freq = freq;
    api_field(line, "name", sv.name, sizeof sv.name) || (*sv.name = 0);
    api_field(line, "city", sv.city, sizeof sv.city) || (*sv.city = 0);
    api_field(line, "title", sv.title, sizeof sv.title) || (*sv.title = 0);
    char rx[4];
    sv.receiver = api_field(line, "receiver", rx, sizeof rx) && *rx == '1';
    api_field(line, "zip", sv.zip, sizeof sv.zip) || (*sv.zip = 0);
    api_field(line, "near", sv.near, sizeof sv.near) || (*sv.near = 0);
}
static void station_take(const char *line) {
    char band[8] = "";
    api_field(line, "band", band, sizeof band);
    if (sv.next_n >= ST_MAX || strcmp(band, "FM")) return;
    station *s = &sv.next[sv.next_n];
    s->freq = field_int(line, "freq", 0), s->stream = field_int(line, "stream", 0);
    api_field(line, "call", s->call, sizeof s->call) || (*s->call = 0);
    api_field(line, "name", s->name, sizeof s->name) || (*s->name = 0);
    api_field(line, "city", s->city, sizeof s->city) || (*s->city = 0);
    if (s->freq >= LO && s->freq <= HI) ++sv.next_n;
}

static int streams(int i) { return i >= 0 && i < sv.n && sv.st[i].stream; }
static int station_at(int freq, int within) { /* the nearest station within `within`, -1 none */
    int best = -1, bd = within + 1;
    for (int i = 0; i < sv.n; ++i) {
        int d = abs(sv.st[i].freq - freq);
        if (d < bd) bd = d, best = i;
    }
    return best;
}

/* the needle where it is drawn: freq + (from - freq) e^(-t/GLIDE_US), landed within 2 kHz */
static double needle(void) {
    if (!rd.glide_at) return rd.freq;
    double d = (rd.from - rd.freq) * exp(-(double)(now() - rd.glide_at) / GLIDE_US);
    return fabs(d) < 0.2 ? rd.freq : rd.freq + d;
}

/* the dial's freq told to the service, the needle gliding there from where it is */
static void tune(int f) {
    f = f < LO ? LO : f > HI ? HI : f;
    double at = needle();
    if (f != rd.freq) rd.from = at, rd.glide_at = now(), rd.freq = f;
    if (f != rd.sent || strcmp(sv.state, "idle") == 0 || !*sv.state) {
        char verb[24];
        snprintf(verb, sizeof verb, "tune %d", f);
        if (!api_radio_send(verb)) rd.sent = f;
    }
    dirty();
}

static void screen(int s) {
    rd.screen = s;
    if (s == LOADING) rd.fetch_at = now();
    dirty();
}

/* A list arrived while the page waits for one: the tuner, on the station the dial was on if it streams, else the
 * first that streams; with the receiver running, where it is */
static void list_landed(void) {
    if (rd.screen == TUNER) return dirty();
    int keep = *sv.state && strcmp(sv.state, "idle") && sv.freq >= LO;
    int f = keep ? sv.freq : rd.freq, i = station_at(f, CAPTURE);
    if (!keep && !streams(i))
        for (i = 0; i < sv.n && !streams(i); ++i) {}
    if (!keep && i < sv.n) f = sv.st[i].freq;
    rd.freq = f, rd.glide_at = 0, rd.det_f = 0;
    screen(TUNER);
    if (!keep) rd.sent = -1, tune(f);
}

void radio_said(char kind, const char *line) {
    if (kind == 's') {
        int owner = radio_owner();
        if (!*line) /* the service went, and its receiver with it */
            *sv.state = 0, sv.freq = -1, sv.receiver = 0;
        else
            status_take(line);
        if (radio_owner() != owner) ui_again(); /* Home's first row and pane follow it (page_home.c), the page open or not */
        if (!*line) return dirty();
    } else if (kind == 't')
        station_take(line);
    else if (kind == 'v') { /* stations' end: its list is the list; err none, no list yet */
        if (!strcmp(line, "ok")) {
            memcpy(sv.st, sv.next, sizeof sv.st), sv.n = sv.next_n, sv.listed = 1;
            list_rows_changed();
            if (rd.open && sv.n) list_landed();
        }
        sv.next_n = 0;
    } else if (kind == 'l') {
        char state[12] = "";
        api_field(line, "state", state, sizeof state);
        sv.fetching = !strcmp(state, "loading");
        if (!strcmp(state, "ready"))
            api_radio_send("stations");
        else if (!strcmp(state, "failed")) {
            api_field(line, "why", sv.why, sizeof sv.why) || (*sv.why = 0);
            if (rd.open && (!sv.n || rd.screen == LOADING)) screen(FAILED);
        } else if (sv.fetching && rd.open && !sv.n && rd.screen != ZIP)
            screen(LOADING);
    } else if (kind == 'k') { /* seek: the service tuned; err none, no station streams */
        int f = field_int(line, "freq", -1);
        if (f >= LO && f <= HI) {
            rd.from = needle(), rd.glide_at = now(), rd.freq = rd.sent = f;
            rd.det_f = f, rd.det_left = HOLD, rd.det_d = 0; /* sitting on one after a seek holds, as landing does */
        }
    }
    dirty();
}

/* ---- input ---- */

/* n steps of the dial, FAST ones when fast (patch/radio_tuner.c fine_turn): a station within CAPTURE of where a step
 * would go, or passed by it, is landed on and holds the next HOLD steps the same way */
static void steps(int n, int fast) {
    int d = n > 0 ? 1 : -1, f = rd.freq, moved = 0;
    for (int k = 0; k < n * d; ++k) {
        if ((rd.det_f != f || rd.det_d != d) && station_at(f, 0) >= 0) rd.det_f = f, rd.det_left = HOLD, rd.det_d = d;
        if (rd.det_f == f && rd.det_d == d && rd.det_left > 0) {
            --rd.det_left;
            continue;
        }
        rd.det_f = 0;
        int to = f + d * (fast ? FAST : FINE), hit = -1;
        to = to < LO ? LO : to > HI ? HI : to;
        for (int i = 0; i < sv.n; ++i) {
            int sf = sv.st[i].freq;
            if ((sf - f) * d > 0 && (sf - to) * d <= CAPTURE && (hit < 0 || (sf - sv.st[hit].freq) * d < 0)) hit = i;
        }
        if (hit >= 0) to = sv.st[hit].freq, rd.det_f = to, rd.det_left = HOLD, rd.det_d = d;
        moved |= to != f;
        f = to;
    }
    if (moved) ui_click(0); /* a step held in a detent, or at the band's end, does not move the dial: no click */
    tune(f);
}

static int vol_top(void) { /* Max Volume, as Now Playing's wheel stops at it (page_now.c vol_top) */
    char v[16];
    int top = status_told_value("volmax", v, sizeof v) && *v ? atoi(v) : 100;
    return top < 0 ? 0 : top > 100 ? 100 : top;
}
static void vol_open(int on) {
    rd.vol = on;
    if (on) {
        if (rd.volume < 0) rd.volume = now_get()->volume;
        spring_set(&rd.vol_x, rd.volume < 0 ? 0 : rd.volume); /* the band opens on the volume */
        rd.vol_until = now() + SCRUB_US, ui_wake_ms(SCRUB_US / 1000u);
    }
    dirty();
}
static void vol_turn(const input_t *e) {
    if (rd.volume < 0) rd.volume = now_get()->volume;
    if (rd.volume < 0) return; /* the level not known yet: dropped, never applied to a default */
    int to = rd.volume + e->value * wheel_steps(e->speed), top = vol_top();
    to = to < 0 ? 0 : to > top ? top : to;
    char verb[24];
    snprintf(verb, sizeof verb, "volume %d", to);
    player_send(verb);
    ui_click(0);
    rd.volume = to, rd.vol_x.to = to;
    rd.vol_until = now() + SCRUB_US, ui_wake_ms(SCRUB_US / 1000u);
    dirty();
}

static void zip_start(void) { /* on 60601 whatever ZIP is saved, as the payload's entry starts */
    static const int start[5] = { 6, 0, 6, 0, 1 };
    memcpy(rd.zip, start, sizeof start), rd.zi = 0;
    screen(ZIP);
}
static void zip_find(void) {
    char verb[24];
    snprintf(verb, sizeof verb, "place zip %d%d%d%d%d", rd.zip[0], rd.zip[1], rd.zip[2], rd.zip[3], rd.zip[4]);
    api_radio_send(verb);
    snprintf(sv.zip, sizeof sv.zip, "%s", verb + 10); /* the loading screen's words; the status line says it next */
    screen(LOADING);
}
static void play_pause(void) {
    if (!strcmp(sv.state, "paused"))
        api_radio_send("resume");
    /* the receiver ended (the Library's Play took the player), or could not take the player (error with receiver=0,
     * until the next tune): started again. An error with receiver=1 is a running receiver's stream that will not
     * open, tried again by the service while the needle stays: Play/Pause pauses it, as any running receiver. */
    else if (!*sv.state || !strcmp(sv.state, "idle") || (!strcmp(sv.state, "error") && !sv.receiver))
        rd.sent = -1, tune(rd.freq);
    else
        api_radio_send("pause");
}

static void list_push(void);

static void dial_touch(const input_t *e) {
    if (e->type == IN_TOUCH_DOWN) {
        rd.touch = rd.screen == TUNER && e->y >= DIAL_TOUCH, rd.tx = e->x, rd.tf = rd.freq, rd.moved = 0;
        return;
    }
    if (!rd.touch) return;
    if (e->type == IN_TOUCH_MOVE) { /* a scrub: the scale under a fixed needle follows the finger */
        if (!rd.moved && abs(e->x - rd.tx) < 4) return;
        rd.moved = 1;
        int f = rd.tf - (e->x - rd.tx) * 100 / PX_MHZ, i;
        f = f < LO ? LO : f > HI ? HI : f;
        if ((i = station_at(f, CAPTURE)) >= 0) f = sv.st[i].freq; /* the detent pulls a scrub in too */
        if (f != rd.freq) ui_click(0), tune(f);
    } else if (e->type == IN_TOUCH_UP) {
        rd.touch = 0;
        if (rd.moved) return;
        int f = rd.freq + (e->x - 187) * 100 / PX_MHZ, i = station_at(f, TAP_SNAP);
        tune(i >= 0 ? sv.st[i].freq : f);
    }
}

static void event(void *st, const input_t *e) {
    (void)st;
    int up = e->type == IN_KEY_UP, key = e->value;
    if (e->type >= IN_TOUCH_DOWN) return dial_touch(e);
    if (rd.screen == TUNER) {
        if (e->type == IN_TICK) {
            rd.tap_armed = 0; /* a turn between two taps: not a double press */
            if (rd.vol) return vol_turn(e);
            uint64_t t = now();
            int fast = rd.tick_at && t - rd.tick_at < FAST_US;
            rd.tick_at = t;
            return steps(e->value, fast);
        }
        if (key == KEY_UI_CENTRE && e->type == IN_KEY_DOWN) {
            rd.down_at = now(), ui_wake_ms(HOLD_US / 1000u);
            return;
        }
        if (key == KEY_UI_CENTRE && (up || e->type == IN_KEY_LET)) {
            int pressed = rd.down_at != 0; /* a tap is a press that went down here and was not held */
            rd.down_at = 0;
            if (!pressed || !up) return;
            uint64_t t = now();
            int dbl = rd.tap_armed && t - rd.tap_at < DOUBLE_US;
            rd.tap_armed = !dbl, rd.tap_at = t;
            vol_open(!rd.vol); /* a double press: the first undone ... */
            if (dbl && api_screen(0)) player_line("screenoff", 0); /* ... and the screen off, as on every page */
            return;
        }
        if (!up) return;
        if (key == KEY_UI_RETURN) return ui_pop(); /* the receiver plays on */
        if (key == KEY_UI_PLAY) return play_pause();
        if (key == KEY_UI_NEXT || key == KEY_UI_PREV) {
            api_radio_send(key == KEY_UI_NEXT ? "seek up" : "seek down");
            if (rd.vol) rd.vol_until = now() + SCRUB_US;
        }
    } else if (rd.screen == ZIP) {
        if (e->type == IN_TICK) {
            rd.zip[rd.zi] = (rd.zip[rd.zi] + e->value + 10) % 10;
            return dirty();
        }
        if (!up) return;
        if (key == KEY_UI_RETURN || key == KEY_UI_PREV) {
            if (rd.zi)
                --rd.zi, dirty();
            else
                screen(sv.n ? TUNER : sv.listed ? FAILED : LOADING), list_push();
        } else if (key == KEY_UI_CENTRE || key == KEY_UI_NEXT) {
            if (rd.zi < 4)
                ++rd.zi, dirty();
            else
                zip_find();
        }
    } else if (rd.screen == FAILED) {
        if (up && key == KEY_UI_CENTRE)
            api_radio_send("refresh"), screen(LOADING);
        else if (up && key == KEY_UI_RETURN)
            zip_start();
    } else if (up && key == KEY_UI_RETURN) /* loading: Return leaves */
        ui_pop();
}

static int marquee_runs(const char *text, int face, int px) { return *text && text_width(face, px, text) > WORDS_W; }

/* the words due (the payload's words_due): once the needle's station sounds and its title has come, or NO_TITLE_US of
 * sound has passed with none; kept while the needle stays on it and the receiver runs, paused or cut out included,
 * the page shut and opened again too */
static void words_step(void) {
    int current = sv.freq == rd.freq; /* the status line is about where the dial is (a tune's answer has come) */
    int ended = !*sv.state || !strcmp(sv.state, "idle"); /* no receiver: the next start waits for the sound again */
    if (rd.words && (ended || (current && strcmp(rd.shown_call, sv.call)))) rd.words = 0, dirty(); /* or another station */
    if (rd.words || !current || !*sv.call || strcmp(sv.state, "playing") || !rd.playing_at) return;
    if (!*sv.title && now() - rd.playing_at < NO_TITLE_US) return ui_wake_ms((unsigned)((rd.playing_at + NO_TITLE_US - now()) / 1000u) + 1);
    rd.words = 1, rd.words_at = now();
    snprintf(rd.shown_call, sizeof rd.shown_call, "%s", sv.call);
    dirty();
}
static const char *song_line(void) { return !strcmp(sv.state, "paused") ? "Paused" : sv.title; }

static void step(void *st) {
    (void)st;
    uint64_t t = now();
    if (rd.glide_at) {
        if (needle() == rd.freq) rd.glide_at = 0;
        dirty();
    }
    if (rd.down_at && t - rd.down_at >= HOLD_US && rd.screen == TUNER) { /* Centre held: the list */
        rd.down_at = 0; /* its release is the list's, which takes no press it did not see go down (list.c) */
        if (rd.vol) rd.vol = 0;
        list_push();
        return;
    }
    if (rd.down_at && rd.screen == TUNER) ui_wake_ms((unsigned)((rd.down_at + HOLD_US - t) / 1000u) + 1);
    if (rd.vol) { /* its end asked again each step: the loop keeps only the earliest wake */
        if (t >= rd.vol_until)
            rd.vol = 0, dirty();
        else
            ui_wake_ms((unsigned)((rd.vol_until - t) / 1000u) + 1);
        if (rd.vol && spring_step(&rd.vol_x, 1.0f / 60, VOL_EASE, 1)) dirty();
    }
    if (rd.screen == LOADING) dirty(); /* the spinner and the seconds */
    if (rd.screen == TUNER) {
        words_step();
        const char *lines[2] = { sv.name, song_line() };
        for (int k = 0; k < 2; ++k) {
            if (strcmp(rd.marq_text[k], lines[k]))
                snprintf(rd.marq_text[k], sizeof rd.marq_text[k], "%s", lines[k]), rd.marq_at[k] = t, dirty();
            if (!rd.words) continue;
            if (t - rd.words_at < REVEAL_US) dirty();
            if (marquee_runs(lines[k], k ? FACE_REGULAR : FACE_MEDIUM, TYPE(k ? 15 : 20))) {
                uint64_t start = (rd.marq_at[k] > rd.words_at ? rd.marq_at[k] : rd.words_at) + MARQ_HOLD_US;
                if (t >= start)
                    dirty();
                else
                    ui_wake_ms((unsigned)((start - t) / 1000u) + 1);
            }
        }
    }
    char state[16] = "";
    int off = api_field(api_net_status(), "state", state, sizeof state) && strcmp(state, "connected");
    if (off != rd.nowifi) rd.nowifi = off, dirty();
}

/* ---- drawing ---- */

static void text_mid(const char *s, int face, int px, float cx, float cy, uint32_t rgb, unsigned alpha, int max) {
    run_t r;
    run_make(&r, face, TYPE(px), s, max);
    run_draw(&r, cx - r.w / 2, cy - TYPE(px) / 2.0f, rgb, alpha);
}
/* a line centred at y, or the house marquee when wider than WORDS_W: still for MARQ_HOLD_US, then MARQ_PX a second
 * with a copy MARQ_GAP behind, its ends faded MARQ_FADE */
static void words_line(int k, const char *s, int face, int px, float y, uint32_t rgb, unsigned alpha) {
    run_t r;
    run_make(&r, face, TYPE(px), s, -1);
    if (r.w <= WORDS_W) return run_draw(&r, SCREEN_W / 2.0f - r.w / 2, y - TYPE(px) / 2.0f, rgb, alpha);
    uint64_t start = (rd.marq_at[k] > rd.words_at ? rd.marq_at[k] : rd.words_at) + MARQ_HOLD_US, t = now();
    float lap = r.w + MARQ_GAP, off = t > start ? fmodf((float)(t - start) / 1e6f * MARQ_PX, lap) : 0;
    int x0 = (SCREEN_W - WORDS_W) / 2;
    rect_t was = clip_get(), in;
    if (!rect_meet(was, (rect_t){ x0, (int)(y - TYPE(px)), WORDS_W, 2 * TYPE(px) }, &in)) return;
    clip_set(in);
    fade_set(x0, x0 + WORDS_W, off > 0 ? MARQ_FADE : 0, MARQ_FADE);
    run_draw(&r, (float)x0 - off, y - TYPE(px) / 2.0f, rgb, alpha);
    run_draw(&r, (float)x0 - off + lap, y - TYPE(px) / 2.0f, rgb, alpha);
    fade_clear();
    clip_set(was);
}

/* The scale under the needle at nd: a tick each 0.2 MHz (the odd tenths, the US channels), longer on the whole MHz
 * with labels on the even ones, no mark for the stations, both ends fading into the ground, the needle in the
 * accent */
static void dial(double nd) {
    const float cx = 187.5f;
    for (int m = LO; m <= HI; m += 20) {
        float x = cx + (float)(m - nd) * PX_MHZ / 100;
        if (x < -20 || x > 395) continue;
        int whole = (m + 10) % 100 == 0, n = (m + 10) / 100;
        fill((rect_t){ (int)(x - 0.75f + 0.5f), DIAL_Y - (whole ? 14 : 7), 2, whole ? 14 : 7 }, tok(whole ? TOK_SECONDARY : TOK_TERTIARY));
        if (whole && n % 2 == 0) {
            char l[8];
            snprintf(l, sizeof l, "%d", n);
            text_mid(l, FACE_REGULAR, 13, x + 3.1f, DIAL_Y + 14, tok(TOK_TERTIARY), 256, 40);
        }
    }
    for (int k = 0; k < FADE; ++k) {
        unsigned a = (unsigned)(255 * (FADE - k) / FADE);
        fill_alpha((rect_t){ k, DIAL_Y - 40, 1, 60 }, tok(TOK_CANVAS), a);
        fill_alpha((rect_t){ SCREEN_W - 1 - k, DIAL_Y - 40, 1, 60 }, tok(TOK_CANVAS), a);
    }
    fill_round((rectf_t){ 186, DIAL_Y - 40, 3, 44 }, 1, 0, RGB_ACCENT, 1, 0);
}
static void vol_band(void) { /* Now Playing's volume (page_now.c), on the dial's row */
    float level = clampf((float)rd.vol_x.x / 100, 0, 1), x0 = VOL_X + VOL_INSET, w = VOL_W - 2 * VOL_INSET,
          y = VOL_Y - VOL_H / 2.0f;
    fill_round((rectf_t){ x0, y, w, VOL_H }, 2, 0, tok(TOK_TRACK), 1, 0);
    if (level > 0) fill_round((rectf_t){ x0, y, VOL_H + (w - VOL_H) * level, VOL_H }, 2, 0, tok(TOK_PRIMARY), 1, 0);
    const image_t *lo = icon(ui_light ? "vol_lo_l." : "vol_lo_d."), *hi = icon(ui_light ? "vol_hi_l." : "vol_hi_d.");
    if (lo) image_draw(lo, (rectf_t){ VOL_X + VOL_SPK_X - VOL_SPK / 2, VOL_Y - VOL_SPK / 2, VOL_SPK, VOL_SPK }, 0, 0, 256, -1);
    if (hi)
        image_draw(hi, (rectf_t){ VOL_X + VOL_W - VOL_SPK_X - VOL_SPK / 2, VOL_Y - VOL_SPK / 2, VOL_SPK, VOL_SPK }, 0, 0, 256, -1);
}

static void tuner_draw(void) {
    double nd = needle();
    int tenth = (int)(nd / 10 + 0.5);
    char num[8];
    snprintf(num, sizeof num, "%d.%d", tenth / 10, tenth % 10);
    run_t big, fm;
    run_make(&big, FACE_MEDIUM, TYPE(64), num, -1);
    run_make(&fm, FACE_MEDIUM, TYPE(17), "FM", -1);
    float x0 = (SCREEN_W - big.w - 6 - fm.w) / 2;
    run_draw(&big, x0, 158 - (float)(int)(RISE * TYPE(64) + 0.5f), tok(TOK_PRIMARY), 256);
    run_draw(&fm, x0 + big.w + 6, 158 - (float)(int)(RISE * TYPE(17) + 0.5f), tok(TOK_SECONDARY), 256);
    if (rd.words) {
        uint64_t age = now() - rd.words_at;
        unsigned a = age >= REVEAL_US ? 256 : (unsigned)(age * 256 / REVEAL_US);
        words_line(0, sv.name, FACE_MEDIUM, 20, 84, tok(TOK_PRIMARY), a);
        if (*song_line()) words_line(1, song_line(), FACE_REGULAR, 15, 186, tok(TOK_SECONDARY), a);
        char two[96], city[64];
        snprintf(city, sizeof city, "%s", sv.city);
        if (strrchr(city, ',')) *strrchr(city, ',') = 0; /* the city without its state */
        snprintf(two, sizeof two, "%s \xc2\xb7 %s", sv.call, city);
        text_mid(two, FACE_REGULAR, 15, SCREEN_W / 2.0f, 208, tok(TOK_TERTIARY), a, WORDS_W);
    }
    if (rd.vol)
        vol_band();
    else
        dial(nd);
}
static void zip_draw(void) {
    text_mid("Enter ZIP Code", FACE_MEDIUM, 20, SCREEN_W / 2.0f, 92, tok(TOK_PRIMARY), 256, -1);
    text_mid("Turn to choose, Centre for the next digit", FACE_REGULAR, 15, SCREEN_W / 2.0f, 118, tok(TOK_SECONDARY), 256, -1);
    for (int i = 0; i < 5; ++i) {
        int x = 187 - 2 * 52 + i * 52;
        fill_round((rectf_t){ (float)x - 21, 150, 42, 56 }, 10, 0, i == rd.zi ? RGB_ACCENT : tok(TOK_RAISED), 1, 0);
        char d[2] = { (char)('0' + rd.zip[i]), 0 };
        if (i <= rd.zi) text_mid(d, FACE_MEDIUM, 30, (float)x, 179, tok(TOK_PRIMARY), 256, -1);
    }
    text_mid("Menu: back", FACE_REGULAR, 13, SCREEN_W / 2.0f, 250, tok(TOK_TERTIARY), 256, -1);
}
static void loading_draw(void) {
    float t = (float)(now() / 1000u % 1000000u) / 1000.0f;
    for (int i = 0; i < 8; ++i) { /* the spinner: eight spokes, the lit one going round */
        float a = i / 8.0f * 6.2831853f, k = i / 8.0f - t;
        k -= floorf(k);
        for (int r = 9; r <= 16; ++r)
            fill_alpha((rect_t){ (int)(187.5f + cosf(a) * r), (int)(130 + sinf(a) * r), 3, 3 }, tok(TOK_PRIMARY),
                       (unsigned)(255 * (0.15f + 0.85f * (1 - k))));
    }
    text_mid(*sv.zip ? "Looking up your ZIP Code\xe2\x80\xa6" : "Finding stations near you\xe2\x80\xa6", FACE_MEDIUM, 17,
             SCREEN_W / 2.0f, 182, tok(TOK_PRIMARY), 256, -1);
    char s[16];
    unsigned ms = (unsigned)((now() - rd.fetch_at) / 1000u);
    snprintf(s, sizeof s, "%u.%u s", ms / 1000, ms / 100 % 10);
    text_mid(s, FACE_REGULAR, 15, SCREEN_W / 2.0f, 208, tok(TOK_TERTIARY), 256, -1);
}
/* the reason a fetch brought nothing, by its why= (the payload had one, "No internet connection") */
static const char *why_text(void) {
    return !strcmp(sv.why, "place")   ? "No location found"
           : !strcmp(sv.why, "empty") ? "No stations reach this place"
                                      : !*sv.why || !strcmp(sv.why, "offline") ? "No internet connection"
                                                                               : "Couldn\xe2\x80\x99t start the search";
}
static void failed_draw(void) {
    text_mid("Couldn\xe2\x80\x99t find stations", FACE_MEDIUM, 20, SCREEN_W / 2.0f, 140, tok(TOK_PRIMARY), 256, -1);
    text_mid(why_text(), FACE_REGULAR, 15, SCREEN_W / 2.0f, 168, tok(TOK_SECONDARY), 256, -1);
    text_mid("Centre: try again \xc2\xb7 Menu: enter a ZIP", FACE_REGULAR, 15, SCREEN_W / 2.0f, 200, tok(TOK_TERTIARY), 256, -1);
}
/* "No Wi-Fi", standing: the house toast's pill (notice.c), for as long as the link is down */
static void nowifi_draw(void) {
    run_t r;
    run_make(&r, FACE_REGULAR, TYPE(16), "No Wi-Fi", -1);
    float w = r.w + 2 * TOAST_SIDE, x = (SCREEN_W - w) / 2, y = TOAST_MID - TOAST_H / 2;
    fill_round((rectf_t){ x, y, w, TOAST_H }, TOAST_R, 0, tok(TOK_RAISED), 1, 0);
    run_draw(&r, x + TOAST_SIDE, y + (TOAST_H - TYPE(16)) / 2.0f, tok(TOK_PRIMARY), 256);
}
static void draw(void *st, rect_t r) {
    (void)st;
    fill(r, tok(TOK_CANVAS));
    if (rd.screen == TUNER)
        tuner_draw();
    else if (rd.screen == ZIP)
        zip_draw();
    else if (rd.screen == LOADING)
        loading_draw();
    else
        failed_draw();
    if (rd.nowifi) nowifi_draw();
}

/* ---- the page ---- */

static void *open(void *arg) {
    (void)arg;
    rd.open = 1, rd.vol = 0, rd.down_at = 0, rd.touch = 0, rd.tap_armed = 0, rd.volume = -1; /* the words kept (words_step) */
    rd.nowifi = 0;
    if (rd.freq < LO) rd.freq = 9310; /* q2tuner's own start with no place saved */
    int asked = !api_radio_send("stations"); /* connected first: the hello's status line is in by then */
    int running = *sv.state && strcmp(sv.state, "idle");
    if (sv.freq >= LO) rd.freq = sv.freq, rd.glide_at = 0; /* the service's place: where the dial was */
    if (!running) rd.sent = -1;
    if (asked && !running) api_radio_send("refresh"); /* as the payload's open searches again */
    rd.screen = !asked ? FAILED : sv.n && running ? TUNER : LOADING;
    if (!asked) snprintf(sv.why, sizeof sv.why, "service"); /* no q2tuner to ask */
    rd.fetch_at = now();
    return &rd;
}
static void close(void *st) {
    (void)st;
    rd.open = 0, rd.vol = 0, rd.down_at = 0;
}
static void shown(void *st) {
    (void)st;
    dirty();
}
static int where(void *st, char *name, size_t room) {
    (void)st;
    snprintf(name, room, "radio");
    return 0;
}
static int trace(void *st, char *out, size_t room) {
    (void)st;
    return snprintf(out, room, "sel=0 radio=%d freq=%d needle=%.2f sent=%d vol=%d words=%d down=%d zi=%d nowifi=%d", rd.screen,
                    rd.freq, needle(), rd.sent, rd.vol, rd.words, rd.down_at != 0, rd.zi, rd.nowifi);
}
const ui_page page_radio = { .name = "radio", .open = open, .event = event, .step = step, .draw = draw, .close = close,
                             .shown = shown, .where = where, .trace = trace };
void radio_push(void) { ui_push(&page_radio, 0); }

/* Radio as Now Playing (patch/now_source.c now_owner, radio_tuner.c tuner_state): 1 while a receiver holds the player
 * (connecting, between stations or stalled read playing too), 2 while it is paused, 0 with none. It ends when the
 * receiver does: a song's `play` takes the player (Q2PLAY/1's focus lost), and q2tuner says idle. */
int radio_owner(void) { return !sv.receiver ? 0 : !strcmp(sv.state, "paused") ? 2 : 1; }
int radio_freq(void) { return sv.freq; }
/* Now Playing's ways in (Home's first row and Return there, Control Center's Now Playing): Radio's page while Radio
 * owns it, as the payload's (home_np.c hn_click, playback.c playback_np_open), else Now Playing */
void now_push(void) {
    if (radio_owner())
        radio_push();
    else
        ui_push(&page_now, 0);
}

/* ---- the stations list ---- */

static int l_count(void *ctx) { return (void)ctx, sv.n + 2; }
static void l_row(void *ctx, int i, ui_row *out) {
    static char freq[8];
    (void)ctx;
    memset(out, 0, sizeof *out);
    if (i >= sv.n) {
        out->title = i == sv.n ? "Use My Location" : "Enter ZIP Code\xe2\x80\xa6", out->flags = ROW_CHEVRON;
        return;
    }
    const station *s = &sv.st[i];
    snprintf(freq, sizeof freq, "%d.%d", s->freq / 100, s->freq / 10 % 10);
    out->title = s->name, out->value = freq;
    /* the station sounding: its stream on, the needle on it.
     * ponytail: it is the house list's playing row (its name in the accent, the bars right of the frequency), where
     * the payload keeps the name in Text Primary with the bars left of the frequency; a ui/list.c flag for the bars
     * alone, placed before the value, would lift it. */
    int sounding = s->stream && !strcmp(sv.state, "playing") && sv.freq >= 0 && abs(sv.freq - s->freq) <= CAPTURE;
    out->flags = (!s->stream ? ROW_DIM : 0) | (sounding ? ROW_PLAYING : 0);
}
static void l_chosen(void *ctx, int i) {
    (void)ctx;
    if (i < sv.n) {
        ui_pop();
        rd.det_f = sv.st[i].freq, rd.det_left = HOLD, rd.det_d = 0; /* sitting on one from the list holds */
        screen(TUNER), tune(sv.st[i].freq);
    } else if (i == sv.n) {
        ui_pop();
        api_radio_send("place here");
        *sv.zip = 0;
        screen(LOADING);
    } else
        ui_pop(), zip_start();
}
static void l_event(void *st, const input_t *e) {
    if (e->type == IN_KEY_UP && e->value == KEY_UI_PLAY) return play_pause(); /* the payload's list pauses too */
    if (e->value == KEY_UI_NEXT || e->value == KEY_UI_PREV) return;         /* and Next and Previous do nothing there */
    list_page.event(st, e);
}
static ui_page list_pg;
static void list_push(void) {
    if (!list_pg.step) list_pg = list_page, list_pg.name = "radiolist", list_pg.event = l_event;
    ui_source src = { .count = l_count, .row = l_row, .chosen = l_chosen, .name = "radiolist" };
    ui_push(&list_pg, &src);
    int here = station_at(rd.freq, HEAR);
    list_select(list_page_list(ui_top()), here > 0 ? here : 0, 0);
}
void radio_list_push(void) { list_push(); }
