/* Now Playing (docs/oled-design.md#now-playing): the cover as a card at the left, the title, artist
 * and album beside it, the progress bar and the times under them. The wheel is the volume, Return
 * leaves, and Centre held opens demo's More (its page of actions on the song, which demo opens from
 * the dots at the art's foot), on Vamp OS q2ui's own (more_open). Centre is demo's iPod Centre cycle (patch/nav/now_playing.c
 * np_centre, docs/internals.md#now-playing-ipod): a press starts the scrub (the wheel moves the
 * place by SCRUB_STEP seconds a tick, more on a fast spin, a playing song following it at most
 * every SCRUB_SEEK_MS); the next ends it there and rings Shuffle; the wheel walks the ring over
 * Shuffle, Repeat and the heart (Shuffle and Repeat not while a radio plays: its order is the
 * radio's); Centre steps the ringed one, shuffle on or off, repeat Off, All, One (down the command
 * queue, "mode SHUFFLE REPEAT", as Car Remote sets them), or flips the heart's like ("like ID",
 * patch/ratings.c rate_now_like; the heart drawn is the like, not the stars); STAGE_US without a key, or Return, ends
 * either. Centre held NP_HOLD_US (short of More's hold) with no scrub, or pressed again within DOUBLE_US
 * of the release that started a scrub with the wheel still, ends the cycle unseeked and turns the screen
 * off, as demo's does (Q2SYS/1 `screen off` on Vamp OS, else "screenoff" down demo's pipe). Play and pause are the Play/Pause key's, which stays demo's. While the volume changes, by
 * the wheel here or the side buttons, its level takes the bar's place for VOLUME_SHOW_US, white on
 * the same track, easing to each level, and the times stand aside (demo shows its own volume window then, which
 * q2ui's page is over); a finger on it then drags or taps the level (vol_touch). The cover is a card of layers (docs/ui-rewrite.md#cards): it lifts as the page
 * opens, settles smaller on pause, and each wheel tick pushes it. A swipe to the left opens the song's lyrics
 * (ui/page_lyrics.c). On Vamp OS a server song the queue waits for turns a spinner in the times row, and once its
 * server has been down 10 s says why with Retry and Skip in the modes row's place (NS_* below). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "q2ui.h"

#define ART ((rectf_t){ 24, 58, 150, 150 })
#define TEXT_X 192
#define BAR_X 24
#define BAR_Y 229
#define BAR_W (SCREEN_W - 48)
#define BAR_H 4
#define AB_DOT_W 3 /* an A-B Repeat point: stock's repeat_dot.png, a 3 by 10 px bar in #4D4519 */
#define AB_DOT_H 10
#define AB_DOT 0x4d4519
#define VOL_INSET 24 /* patch/offsets.inc VOL_SPK_INSET, VOL_SPK_X, VOL_SPK_PX */
#define VOL_SPK_X 8
#define VOL_SPK 16
#define TIMES_Y 240
/* the volume bar's time on screen after the last change, stock's volume dialog's 3 s count (patch/volume.c,
 * VOL_DIALOG_COUNT), which today's Now Playing shows: long enough to reach from the wheel to the glass and drag it */
#define VOLUME_SHOW_US 3000000u
/* the volume bar's fill eases to each new level on Control Center's spring (page_control.c LEVEL_EASE), as demo's
 * volume dialog eases its bar (patch/levels.c level_ease, VOL_EASE_MS): it comes up at the level it had and moves
 * over the frames of a turn rather than a tick's whole step at once */
#define VOL_EASE 0.06f
/* a title too long for its column: at rest for MQ_REST_US, then slid left at MQ_SPEED until its end
 * meets the column's, held MQ_END_US, and back (docs/oled-design.md#motion) */
#define MQ_REST_US 2750000u
#define MQ_END_US 1500000u
#define MQ_SPEED 35.0f
#define MQ_FADE 12
#define TITLE_Y 64
#define MODE_Y 286 /* the modes row's glyphs' centre */
/* a lit shuffle or repeat's dot: DOT px, its centre DOT_DY under the glyph's (patch/np_bar.c
 * NP_DOT, NP_DOT_DY) */
#define DOT 4
#define DOT_DY 15
/* More's dots: the glyph's centre, at the right of the art's foot as demo's (tools/ipod.py np_grid,
 * img_more) */
#define MORE_X 340
#define MORE_Y 203
/* the Centre cycle (patch/nav/now_playing.c, patch/offsets.inc, patch/navigation.c ramp,
 * patch/seek.c) */
#define SCRUB_STEP 5 /* seconds a tick */
#define STAGE_US                                                                                   \
    3000000u           /* SCRUB_MS, NP_STAGE_MS: a scrub or a ring with no key for this long ends */
#define RAMP_FIRST 100 /* WHEEL_RAMP_MS: one step for this long of a spin, then one more each */
#define RAMP_RUN 140   /* WHEEL_RUN_MS: a gap longer than this starts the spin again */
#define RAMP_MAX 8     /* WHEEL_MAX_STEP */
#define SCRUB_SEEK_US                                                                              \
    200000u        /* SCRUB_SEEK_MS: a playing song follows the scrub at most this often */
#define KNOB 14    /* the scrub's knob on the fill's end (patch/np_bar.c NP_KNOB) */
#define RING_PAD 6 /* the ring's inner edge from the glyph's ink and its on dot */
#define RING_W 2
#define RING_R 9
enum { STAGE_REST, STAGE_SHUFFLE, STAGE_REPEAT, STAGE_HEART };
/* the radio's pill (patch/np_bar.c np_modes): its box, the row's ends, its grow and the word's fade
 */
#define PILL_W 92
#define PILL_H 34
#define ROW_LEFT 53
#define ROW_RIGHT 322
#define PILL_US 200000u
/* Centre held this long, short of the hold (KEY_HOLD_MS, More), or pressed again this soon after the release that
 * started a scrub, turns the screen off (patch/nav/now_playing.c NP_HOLD_MS, patch/offsets.inc DOUBLE_CLICK_MS) */
#define NP_HOLD_US 400000u
#define DOUBLE_US 250000u
#define LYRICS_SWIPE 60 /* px a finger travels left to open the lyrics */
/* while the volume shows, a finger on it sets the level as Control Center's slider takes one (page_control.c touch):
 * a touch that goes VOL_SLIDE_PX sideways before it goes as far up or down drags it, a tap sets the level where it is,
 * the level goes to the player at most every VOL_WRITE_MS while dragged, and the bar stays while the finger is down.
 * Its touch target is VOL_TOUCH_H tall round the 4 px track and the speakers' width, the track drawn as it was */
#define VOL_SLIDE_PX 10
#define VOL_WRITE_MS 30
#define VOL_TOUCH_H 36
#define MODE_BOX 22 /* a mode's glyph's box (tools/art.py MODE_PX), the row's spacing's unit */
/* A server song the queue waits for (patch/np_stream.c, docs/server-library.md#download-ahead-and-the-streaming-state):
 * Q2PLAY/1's now says wait=1 while the queue waits for an app's song not there yet, down=1 while that app says its
 * server is down, reason= why it cannot reach it, and have= and total= the bytes of the song there and its size (while
 * the queue waits, or while the player waits at the bytes the playing song has). Loading, the 12-spoke spinner turns
 * centred in the times row between the elapsed and the remaining time, NS_FRAME_US a spoke (a turn a second; it
 * reports progress, so it turns under Reduce Motion too), with the bytes beside it as np_stream.c words them ("7.0 of
 * 20 MB", "7.0 MB" with no size known; none while nothing has come). Waiting with the server down or a reason given,
 * why goes beside it in the bytes' place ("Server error 502 · trying again", ns_why) for NS_TRYING_US from when the
 * page saw it so, then why alone in the spinner's place and Retry (selected) and Skip, the empty states' capsule pair,
 * in the modes row's place: Retry (a tap on its half, or Centre at rest) sends `retry`, Skip sends `next`, which waits
 * on the song after it as Next does; the wheel stays the volume's. */
#define NS_TRYING_US 10000000u /* patch/np_stream.c NS_TRYING_MS */
#define NS_FRAME_US 83000u     /* NS_FRAME_MS */
#define NS_SPOKES 12
#define NS_SPIN 14 /* tools/art.py NP_SPIN_PX, NP_SPIN_R, NP_SPIN_STROKE, SW_SPIN_FADE */
#define NS_R0 3.25f
#define NS_R1 6.5f
#define NS_STROKE 1.5f
#define NS_FADE (0.75f / 11)
#define NS_GAP 6 /* between the spinner and the words */
#define NS_PX 13
#define NS_WHY "Can't reach the server"
/* the empty states' capsule pair (patch/ui_kit.h CTA_*, docs/oled-design.md#buttons): equal capsules CTA_H tall, each
 * its label's width and CTA_PAIR_PAD each side but at least CTA_PAIR_MIN, CTA_GAP apart and centred; the first in the
 * accent with its label white, the second grey with its label in Text Primary, the selected one ringed CTA_RING_W of
 * Text Primary CTA_RING_OFF out. Inter Medium 17. */
#define CTA_H 38
#define CTA_PX 17
#define CTA_PAIR_PAD 20
#define CTA_PAIR_MIN 120
#define CTA_PAIR_MAX ((SCREEN_W - 48 - CTA_GAP) / 2)
#define CTA_GAP 10
#define CTA_RING_OFF 3
#define CTA_RING_W 2

struct now_st {
    spring_t push, lift;
    uint64_t t;
    unsigned seen, cover_seen;
    int pos_s, volume;  /* volume: the level last shown, -1 before the first read */
    uint64_t volume_at; /* when it last changed, 0: the bar is the song's */
    spring_t vol;       /* the volume bar's drawn level, 0 to 100, easing to volume (VOL_EASE): in levels, not shares,
                         * as spring_step's rest test is in whole units and a step is 0.01 of a share */
    run_t title, artist, album, left, right,
        whole;      /* whole: the title uncut, when it is too long */
    uint64_t mq_at; /* when the title's turn began, 0: it fits */
    float mq_x;
    char title_s[160], artist_s[160], album_s[160];
    int marks_s; /* the modes, the like and whether a song is loaded, as last drawn */
    /* the Centre cycle: scrubbing, its place (s), whether the wheel moved it, the song it began on;
     * the ring's stage; when either last had a key (their timeout); the spin's run (ramp) and the
     * last seek sent */
    int scrub, scrub_to, scrub_moved, scrub_id, stage;
    uint64_t key_at, seek_at;
    /* Centre's press for the screen's turn off (np_centre): when it went down, and the release that started a scrub,
     * whose next press soon (the wheel not turned between) is a double */
    uint64_t down_at, dc_at;
    int dc_armed;
    unsigned run, last_tick_ms;
    int run_dir;
    /* the radio's pill: on as last seen, and when it turned */
    int radio;
    uint64_t radio_at;
    int touch_x, touch_y, touching; /* a finger down: where, for the swipe to the lyrics */
    /* a finger on the volume (VOL_TOUCH_H): 1 down on it, 2 dragging it; the level it wants sent (-1 none) and when the
     * last went */
    int vol_touch, vol_want;
    uint64_t vol_sent_at;
    /* a server song waited for (NS_*): its server down (stuck) since stuck_at, then Retry and Skip shown (err); the
     * spinner's head spoke, 1 to NS_SPOKES while it turns (0 still) */
    int stuck, err, spin;
    uint64_t stuck_at;
    run_t ns_run;      /* the words in the times row's middle (ns_draw), laid out for ns_text */
    char ns_text[64];
    char right_s[16]; /* the right-hand time as last drawn, for a script's trace */
};

/* Every glyph a draw may use, in either mode and either theme, loaded now: a draw reads no file (icon() loads a glyph
 * once, at its first use) */
static void n_glyphs(void) {
    static const char *const names[] = { "mode_shuffle_xd.", "mode_shuffle_on.", "mode_shuffle_d.", "mode_radio_d.",
                                         "mode_repeat_xd.",  "mode_repeat1_on.", "mode_repeat_on.", "mode_repeat_d.",
                                         "mode_queue_d.",    "mode_radio",       "np_fav_d.",       "np_unfav_d.",
                                         "np_more_d.",       "vol_lo_l.",        "vol_lo_d.",       "vol_hi_l.",
                                         "vol_hi_d." };
    for (unsigned i = 0; i < sizeof names / sizeof *names; ++i) icon(names[i]);
}
static void *n_open(void *arg) {
    (void)arg;
    n_glyphs();
    struct now_st *s = calloc(1, sizeof *s);
    s->seen = ~0u, s->t = ui_time() - fb_refresh_us(), s->volume = s->vol_want = -1, s->radio = now_get()->radio;
    s->lift.to = now_get()->paused ? 0 : 1;
    /* its cover found before its first step, as a page pushed over it at once draws it into a snapshot, and a draw
     * only reads it (now_cover) */
    now_cover_update();
    ui_again();
    return s;
}
static void cycle_mark(void) {
    ui_mark((rect_t){ 0, BAR_Y - KNOB, SCREEN_W, 44 + KNOB });
    ui_mark((rect_t){ 0, MODE_Y - 30, SCREEN_W, SCREEN_H - (MODE_Y - 30) });
    ui_mark((rect_t){ TEXT_X - 10, 130, SCREEN_W - TEXT_X + 10, 60 }); /* the heart's ring */
}
/* Whether the ring can stand on stage (np_stop_ok): Shuffle and Repeat with no radio, the heart
 * while it shows. */
static int stop_ok(int stage) {
    const ui_now *n = now_get();
    if (stage == STAGE_HEART) return *n->title != 0;
    return (stage == STAGE_SHUFFLE || stage == STAGE_REPEAT) && !n->radio;
}
/* The stop dir (1 or -1) from stage the ring can stand on, stage itself at an end (np_stop_next).
 */
static int stop_next(int stage, int dir) {
    for (int k = stage + dir; k >= STAGE_SHUFFLE && k <= STAGE_HEART; k += dir)
        if (stop_ok(k)) return k;
    return stage;
}
static void seek_to(int sec) {
    char verb[24];
    snprintf(verb, sizeof verb, "seek %d", sec);
    player_send(verb);
}
/* The scrub over: its place sought once more when the wheel moved it on the song it began on
 * (scrub_end). */
static int ab_on; /* the AB Repeat switch (MORE_AB): points are marked from the bar while it is on */
/* AB Repeat on, a scrub's end marks a point as stock's playing_page_commit_seek hands set_repeatpoint the bar's second:
 * the second it was moved to, else the second playing (no S); A when none is set or both are (a new A takes B away),
 * else B */
static void ab_mark(struct now_st *s) {
    const ui_now *n = now_get();
    char verb[24];
    const char *point = n->ab_a < 0 || n->ab_b >= 0 ? "a" : "b";
    if (s->scrub_moved) snprintf(verb, sizeof verb, "ab %s %d", point, s->scrub_to);
    else snprintf(verb, sizeof verb, "ab %s", point);
    api_play_send(verb);
}
static void scrub_end(struct now_st *s) {
    if (!s->scrub) return;
    s->scrub = 0;
    if (s->scrub_moved && s->scrub_id == now_get()->id) seek_to(s->scrub_to);
    if (ab_on && s->scrub_id == now_get()->id && api_play_has("ab")) ab_mark(s);
    s->scrub_moved = 0;
    cycle_mark();
}
static void stage_set(struct now_st *s, int stage) {
    s->stage = stage;
    s->key_at = ui_time();
    if (stage != STAGE_REST) ui_wake_ms(STAGE_US / 1000u);
    cycle_mark();
}
/* The scrub's step for this tick: 1 until a run of same-way ticks has spun RAMP_FIRST ms, then 2
 * and one more each RAMP_FIRST ms, up to RAMP_MAX (patch/navigation.c ramp) */
static int ramp(struct now_st *s, int dir, unsigned ms) {
    unsigned gap = ms - s->last_tick_ms;
    if (dir == s->run_dir && s->run && gap <= RAMP_RUN) {
        unsigned top = RAMP_FIRST + (RAMP_MAX - 2) * RAMP_FIRST + 1;
        s->run = s->run + gap > top ? top : s->run + gap;
    } else
        s->run = 1;
    s->last_tick_ms = ms, s->run_dir = dir;
    int spin = (int)s->run - 1;
    return spin < RAMP_FIRST ? 1 : 2 + (spin - RAMP_FIRST) / RAMP_FIRST;
}
/* Centre, demo's cycle (np_centre) */
static void centre(struct now_st *s) {
    const ui_now *n = now_get();
    char verb[24];
    if (s->scrub) {
        scrub_end(s);
        stage_set(s, stop_next(STAGE_REST, 1));
    } else if (s->stage == STAGE_REST) {
        if (!*n->title || !n->len_s) return;
        s->scrub = 1, s->scrub_moved = 0, s->scrub_id = n->id, s->scrub_to = now_pos_ms() / 1000;
        s->key_at = ui_time();
        ui_wake_ms(STAGE_US / 1000u);
        cycle_mark();
    } else if (!stop_ok(s->stage)) {
        stage_set(s, STAGE_REST);
    } else if (s->stage == STAGE_SHUFFLE || s->stage == STAGE_REPEAT) {
        /* shuffle on or off, repeat a step Off, All, One (the file's 0, 2, 1), the other left (-1)
         */
        if (s->stage == STAGE_SHUFFLE)
            snprintf(verb, sizeof verb, "mode %d -1", n->shuffle > 0 ? 0 : 1);
        else
            snprintf(verb, sizeof verb, "mode -1 %d", n->repeat == 0 ? 2 : n->repeat == 2 ? 1 : 0);
        player_send(verb);
        stage_set(s, s->stage); /* its timeout from this press */
    } else { /* the heart: its like flipped as demo's heart flips it (patch/ratings.c rate_now_like) */
        snprintf(verb, sizeof verb, "like %d", n->id);
        player_send(verb);
        stage_set(s, s->stage);
    }
}
/* Now Playing's More on Vamp OS, which has no demo to open its own (patch/menu_modal.c, docs/oled-design.md#menus):
 * a menu sheet headed by the song, with the rows of today's More (patch/onlinematch.c more_rows, stock's PLAYMORE_ROWS)
 * that Vamp API 1 serves, in today's order:
 * - AirPlay while an AirPlay speaker plays (Q2PLAY/1 now's speaker=), the speaker its value as today's "AirPlay: NAME"
 *   reads under a set_text theme (patch/airplay.c airplay_more); Centre on it opens the AirPlay sender's page as
 *   today's air_open does (airplay_open: ui/page_app.c app_open, as Streaming's row), when the card's .airplay serves
 *   pages (page_stream.c card_app_page); one that serves none (an API 1 service) says "AirPlay has no page here", and
 *   none on the card today's "Install AirPlay in System settings \xe2\x86\x92 App Store";
 * - Add to Playlist while Q2LIB/1's caps name `playlist-add`: Centre on it asks for the Q2's own playlists (ui/q2lists.c)
 *   and opens a picker of New Playlist and them by name in the sheet; a pick sends `playlist add new ID` or `playlist
 *   add q2=N ID` and a toast says how it went in today's words ("Added to Gym", "Already in Gym"). Today's row opens
 *   a name entry for a new playlist; Vamp OS names it "New Playlist K" itself, so the row reads New Playlist, with no
 *   ellipsis;
 * - a card song's Get Lyrics and, with an album, Get Album Lyrics: Q2LIB/1's `lyrics fetch` (ui/lyrics.c), as a card
 *   song's hold menu has them (page_library.c);
 * - Look up Album and Look up Artist, the song's album or artist page as the Library opens them (group_songs_push);
 * - AB Repeat while Q2PLAY/1's caps name `ab`, a switch as today's row is (patch/menu_modal.c, stock's g_repeatinfo
 *   switch, docs/playd.md#a-b-repeat on Vamp OS): Centre turns it, on, or off with `ab off`, and opens More again on
 *   it (a pick closes the sheet, where today's switch turns in its open menu); while it is on, each
 *   scrub's end on Now Playing marks a point as stock's playing_page_commit_seek does (ab_mark): A, then B, then a new
 *   A; the points are marks on the bar (ab_marks). The switch is q2ui's (Q2PLAY/1 keeps only the points), stays on
 *   from song to song as stock's does while the service clears the points, and reads on while now says a point is
 *   set;
 * - Speed, a setting, while Q2PLAY/1's caps name `speed`: its symbol before the label and its value at the right, `speed`
 *   asked as the sheet opens and the value its answer's (1x, 1.25x, 1.5x, 2x); Centre on it opens the picker of the four
 *   in the sheet, the current one checked and selected, and a pick sends `speed M`, asks `speed` again and opens More
 *   once more, its value following the answer.
 * - Queue while Q2PLAY/1's caps name `queue-list`: Up Next (ui/page_upnext.c), today's Queue row's page, over
 *   `queue list`, `queue move`, `queue remove`, `queue play` and `queue clear`; not while a source plays, whose queue
 *   q2playd keeps apart and lists none of (playback.md);
 * - About, for a library song (card or server) while Q2LIB/1's caps name `about`: the song's details as today's OLED
 *   About paints them, from `song ID` and `about ID` (ui/page_about.c), last before Delete Song as today's;
 * - Delete Song, last and in Negative, for a card song while Q2LIB/1's caps name `delete` and Q2PLAY/1's `queue`: the
 *   danger card as today's confirm words it (patch/feedback.c asks[]: "Delete This Song?", Cancel and Delete), with
 *   today's switch row "Also delete source file" above them (stock's check, off as it opens, a wheel stop of its own
 *   that Centre turns), opening on Cancel; Delete sends Q2LIB/1's `delete ID` once, `file` after the ID with the
 *   switch on (the file off the card too) and q2=N last when q2ui started the queue from the Q2's playlist N
 *   (player_q2list, where today's takes the song's row out of that playlist alone), then on its ok Q2PLAY/1's `queue
 *   drop ID`; a refusal is a toast and nothing else changes (err cue: `file` on a CUE track, whose file holds the
 *   album's other tracks). ponytail: a queue started by another program (the car, a phone) counts as the Library's;
 * ponytail: Queue's place among today's rows is read from the row kinds' order (patch/menu_modal.c more_icons: Speed,
 * then Queue), not from stock's own page. */
enum { MORE_AIRPLAY, MORE_PLAYLIST, MORE_LYRICS, MORE_ALBUM_LYRICS, MORE_ALBUM, MORE_ARTIST, MORE_AB, MORE_SPEED, MORE_QUEUE,
       MORE_ABOUT, MORE_DELETE, MORE_KINDS };
static const char *const speeds[] = { "1x", "1.25x", "1.5x", "2x" };
static struct {
    menu_t m, pick, lists;
    menu_row rows[MORE_KINDS], picks[4], to[1 + Q2LISTS_MAX];
    int kind[MORE_KINDS], id, sel; /* id: the song More is of, looked up again as a row is picked */
    char title[160], album[160], line[330];
} nm;
static void more_open(void);
static void more_rowed(void *ctx, int i, ui_row *out) {
    (void)ctx;
    const ui_now *n = now_get();
    if (nm.kind[i] == MORE_DELETE) out->flags |= ROW_DANGER;
    if (nm.kind[i] == MORE_SPEED) {
        int m = api_play_speed();
        out->value = m >= 0 && m < 4 ? speeds[m] : "", out->icon = icon("menu_speedometer_d."), out->marks[0] = 0;
    } else if (nm.kind[i] == MORE_AIRPLAY) {
        out->value = n->speaker;
    } else if (nm.kind[i] == MORE_AB) {
        out->flags |= ROW_SWITCH | (ab_on || n->ab_a >= 0 ? ROW_ON : 0);
    }
}
static void pick_rowed(void *ctx, int i, ui_row *out) {
    (void)ctx;
    if (i == api_play_speed()) out->flags |= ROW_CHECK;
}
static void speed_picked(void *ctx, int i) {
    (void)ctx;
    char verb[16];
    snprintf(verb, sizeof verb, "speed %d", i);
    api_play_send(verb);
    nm.sel = MORE_SPEED;
    more_open(); /* which asks `speed` again: the row's value is the answer's */
}
/* Delete Song (MORE_DELETE): one ask at a time, for the song the card was opened on */
static struct {
    int id, busy;
} del;
static int deleted(void *ctx, const char *l) {
    (void)ctx;
    char verb[32];
    del.busy = 0;
    if (l && !strcmp(l, "ok")) {
        snprintf(verb, sizeof verb, "queue drop %d", del.id);
        api_play_send(verb);
        return 1;
    }
    notice_toast(!l                              ? "Could not delete the song"
                 : !strcmp(l, "err cue")         ? "Can't delete a track from a CUE album"
                 : !strcmp(l, "err none")        ? "Song not in the library"
                 : !strcmp(l, "err permission")  ? "Not allowed to delete songs"
                 : !strcmp(l, "err unwritable")  ? "Can't write to the card"
                                                 : "Could not delete the song");
    return 1;
}
static void delete_answered(int c, int file) {
    char cmd[48], q2[16] = "";
    if (c != 2 || del.busy || del.id != now_get()->id) return; /* Cancel, an answer already asked, another song now */
    if (player_q2list >= 0) snprintf(q2, sizeof q2, " q2=%d", player_q2list);
    snprintf(cmd, sizeof cmd, "delete %d%s%s", del.id, file ? " file" : "", q2); /* library.md's order: ID [file] [q2=N] */
    if (lib_ask(cmd, deleted, 0)) notice_toast("Could not delete the song");
    else del.busy = 1;
}
static void list_picked(void *ctx, int i) {
    (void)ctx;
    q2lists_add(i - 1, nm.id); /* New Playlist first */
}
static void lists_ready(int ok) {
    if (!ok) {
        notice_toast("Could not save playlist");
        return;
    }
    int k = 0;
    nm.to[k++] = (menu_row){ "New Playlist", "menu_plus" };
    for (int i = 0; i < q2lists_count(); ++i) nm.to[k++] = (menu_row){ q2lists_name(i), 0 };
    nm.lists = (menu_t){ nm.title, nm.line, now_cover(), nm.to, k, list_picked, 0, 0, 0 };
    menu_push(&nm.lists);
}
/* More's AirPlay row (patch/airplay.c air_open): the sender's page, or why there is none */
#define AIR_ID "airplay"
static void airplay_open(void) {
    char name[48];
    int page = card_app_page(AIR_ID, name, sizeof name);
    if (page < 0)
        notice_toast("Install AirPlay in System settings \xe2\x86\x92 App Store");
    else if (!page)
        notice_toast("AirPlay has no page here");
    else if (!api_pkg_has("front"))
        notice_toast("Not on VampOS yet");
    else
        app_open(AIR_ID, name);
}
static void more_picked(void *ctx, int i) {
    (void)ctx;
    const ui_now *n = now_get();
    int kind = nm.kind[i];
    if (kind == MORE_AIRPLAY) {
        airplay_open();
    } else if (kind == MORE_DELETE) {
        static const char *const answers[] = { "Cancel", "Delete" };
        del.id = nm.id;
        notice_ask_switch("Delete This Song?", "", answers, 2, 0, 1, "Also delete source file", 0, delete_answered);
    } else if (kind == MORE_PLAYLIST) {
        if (q2lists_ask(lists_ready)) notice_toast("Could not save playlist");
    } else if (kind == MORE_LYRICS) lyrics_fetch(nm.id);
    else if (kind == MORE_ALBUM_LYRICS) lyrics_fetch_album(nm.album);
    else if (kind == MORE_ALBUM || kind == MORE_ARTIST) {
        /* the song looked up as the row is picked: the library may have been read again since More opened */
        int song = nm.id > 0 ? lib_song_of(nm.id) : -1;
        int g = song >= 0 ? lib_group_of(kind == MORE_ALBUM ? LIB_ALBUM : LIB_ARTIST, song) : -1;
        if (g >= 0) group_songs_push(kind == MORE_ALBUM ? LIB_ALBUM : LIB_ARTIST, g);
    } else if (kind == MORE_AB) { /* the switch turned (off takes both points away), and More open again on it */
        if (ab_on || n->ab_a >= 0) api_play_send("ab off"), ab_on = 0;
        else ab_on = 1;
        nm.sel = MORE_AB;
        more_open();
    } else if (kind == MORE_QUEUE) {
        upnext_push();
    } else if (kind == MORE_ABOUT) {
        ui_push(&page_about, 0);
    } else if (kind == MORE_SPEED) {
        int m = api_play_speed();
        nm.pick = (menu_t){ nm.title, nm.line, now_cover(), nm.picks, 4, speed_picked, 0, pick_rowed, m > 0 && m < 4 ? m : 0 };
        menu_push(&nm.pick);
    }
}
static void more_open(void) {
    const ui_now *n = now_get();
    int k = 0, sel = 0, want = nm.sel;
    nm.id = n->id, nm.sel = -1;
    int song = n->id > 0 ? lib_song_of(n->id) : -1;
    snprintf(nm.title, sizeof nm.title, "%s", n->title);
    snprintf(nm.album, sizeof nm.album, "%s", n->album);
    snprintf(nm.line, sizeof nm.line, "%s \xc2\xb7 %s", n->artist, n->album);
#define MORE_ROW(K, TITLE, ICON) (sel = (K) == want ? k : sel, nm.kind[k] = (K), nm.rows[k++] = (menu_row){ TITLE, ICON })
    /* today's order (patch/onlinematch.c more_rows, patch/menu_modal.c modal_more): AirPlay over them all; stock's rows
     * by PLAYMORE_ROWS' kinds, 2, 3, 4, 5, 6, 7, 0, 1 by place (Queue, Add to Playlist, Download Cover & Lyrics with
     * Get Album Lyrics under it, Go to Album, Go to Artist, Delete, A-B Repeat, Speed); About under them; Delete last */
    if (*n->speaker) MORE_ROW(MORE_AIRPLAY, "AirPlay", "menu_airplay");
    if (api_play_has("queue-list") && !n->stream) MORE_ROW(MORE_QUEUE, "Queue", "menu_queue");
    if (n->id > 0 && lib_has("playlist-add")) MORE_ROW(MORE_PLAYLIST, "Add to Playlist", "menu_list-plus");
    if (n->id > 0 && n->id < LIB_SERVER_ID) {
        MORE_ROW(MORE_LYRICS, "Get Lyrics", "menu_download-simple");
        if (*n->album) MORE_ROW(MORE_ALBUM_LYRICS, "Get Album Lyrics", "menu_cloud-arrow-down");
    }
    if (song >= 0 && lib_group_of(LIB_ALBUM, song) >= 0) MORE_ROW(MORE_ALBUM, "Look up Album", "menu_vinyl-record");
    if (song >= 0 && lib_group_of(LIB_ARTIST, song) >= 0)
        MORE_ROW(MORE_ARTIST, "Look up Artist", "menu_microphone-stage");
    if (api_play_has("ab") && !n->stream) MORE_ROW(MORE_AB, "AB Repeat", 0);
    if (api_play_has("speed")) {
        MORE_ROW(MORE_SPEED, "Speed", 0);
        api_play_send("speed");
        icon("menu_speedometer_d."); /* loaded now: a draw reads no file */
    }
    if (n->id > 0 && lib_has("about")) MORE_ROW(MORE_ABOUT, "About", "menu_info");
    if (n->id > 0 && n->id < LIB_SERVER_ID && lib_has("delete") && api_play_has("queue"))
        MORE_ROW(MORE_DELETE, "Delete Song", "menu_trash");
#undef MORE_ROW
    for (int i = 0; i < 4; ++i) nm.picks[i] = (menu_row){ speeds[i], 0 };
    nm.m = (menu_t){ nm.title, nm.line, now_cover(), nm.rows, k, more_picked, 0, more_rowed, sel };
    if (k) menu_push(&nm.m);
}
/* how high the volume may go: demo's vol_cap (Max Volume and a Bluetooth device's Volume Limit), told as volmax, as
 * Control Center's Volume stops at it (page_control.c set_level). Read in input and steps, never in a draw. */
static int vol_top(void) {
    char v[16];
    int top = status_told_value("volmax", v, sizeof v) && *v ? atoi(v) : 100;
    return top < 0 ? 0 : top > 100 ? 100 : top;
}
static int vol_hit(const struct now_st *s, int x, int y) {
    return s->volume_at && x >= BAR_X && x < BAR_X + BAR_W && abs(y - (BAR_Y + BAR_H / 2)) < VOL_TOUCH_H / 2;
}
/* the level under a finger at x on the track, 0 to 100 and no higher than vol_top, as Control Center's level_at reads
 * its slider */
static float vol_at(int x) {
    return clampf((float)(x - (BAR_X + VOL_INSET)) / (float)(BAR_W - 2 * VOL_INSET), 0, (float)vol_top() / 100) * 100;
}
static void vol_send(struct now_st *s, int force) {
    if (s->vol_want < 0 || (!force && ui_time() - s->vol_sent_at < VOL_WRITE_MS * 1000u)) return;
    if (s->vol_want != s->volume) {
        char verb[24];
        snprintf(verb, sizeof verb, "volume %d", s->vol_want);
        player_send(verb);
        s->volume = s->vol_want;
    }
    s->vol_want = -1, s->vol_sent_at = ui_time();
}
/* a finger on the volume while it shows; 1 when it was the volume's */
static int vol_touch(struct now_st *s, const input_t *e) {
    if (e->type == IN_TOUCH_DOWN) {
        s->vol_touch = vol_hit(s, e->x, e->y), s->vol_want = -1;
        if (s->vol_touch) s->volume_at = ui_time();
        return s->vol_touch;
    }
    if (!s->vol_touch) return 0;
    if (e->type == IN_TOUCH_UP && e->value) return s->vol_touch = 0, 1; /* the pull took the touch (ui.c pulled) */
    int dx = e->x - s->touch_x, dy = e->y - s->touch_y;
    if (s->vol_touch == 1 && (abs(dx) >= VOL_SLIDE_PX || abs(dy) >= VOL_SLIDE_PX)) {
        if (abs(dx) <= abs(dy)) return s->vol_touch = 0, 0; /* up or down first: not the volume's */
        s->vol_touch = 2;
    }
    s->volume_at = ui_time(); /* the bar stays while the finger is down, and VOLUME_SHOW_US from its lift */
    if (s->vol_touch == 2 || e->type == IN_TOUCH_UP) {
        /* the fill under the finger in this frame (direct manipulation: no ease while it is down), the level sent at
         * VOL_WRITE_MS's pace and on the lift; a tap sets the level where it is */
        float at = vol_at(e->x);
        if (s->vol_touch == 2) spring_set(&s->vol, at);
        s->vol_want = (int)(at + 0.5f);
        vol_send(s, e->type == IN_TOUCH_UP);
        if (s->vol_want >= 0) ui_wake_ms(VOL_WRITE_MS);
        ui_mark((rect_t){ 0, BAR_Y - 6, SCREEN_W, 44 });
    }
    if (e->type == IN_TOUCH_UP) s->vol_touch = 0, ui_wake_ms(VOLUME_SHOW_US / 1000u);
    return 1;
}
static void n_event(void *st, const input_t *e) {
    struct now_st *s = st;
    if (e->type == IN_TICK) s->dc_armed = 0; /* the wheel turned between: no double (np_key) */
    if (e->type >= IN_TOUCH_DOWN && vol_touch(s, e)) {
        if (e->type == IN_TOUCH_DOWN) s->touching = 0, s->touch_x = e->x, s->touch_y = e->y;
        return;
    }
    if (e->type == IN_TOUCH_DOWN) s->touching = 1, s->touch_x = e->x, s->touch_y = e->y;
    if (e->type == IN_TOUCH_UP && s->touching) { /* a swipe to the left: the lyrics (ui/page_lyrics.c) */
        int dx = s->touch_x - e->x, dy = e->y - s->touch_y;
        s->touching = 0;
        if (dx > LYRICS_SWIPE && abs(dy) < dx) {
            ui_push(&page_lyrics, 0);
            return;
        }
        if (s->err && abs(e->y - MODE_Y) <= CTA_H / 2 + CTA_RING_OFF + CTA_RING_W) { /* Retry or Skip: the pair's halves */
            api_play_send(e->x < SCREEN_W / 2 ? "retry" : "next");
            return;
        }
    }
    if (e->type == IN_KEY_UP && e->value == KEY_UI_RETURN) {
        if (s->scrub || s->stage != STAGE_REST) { /* np_cancel: the cycle ends, the page stays */
            scrub_end(s);
            stage_set(s, STAGE_REST);
        } else
            ui_pop();
    } else if (e->type == IN_KEY_DOWN && e->value == KEY_UI_CENTRE) {
        s->down_at = ui_time();
    } else if (e->type == IN_KEY_UP && e->value == KEY_UI_CENTRE) {
        uint64_t now = ui_time();
        int held = s->down_at && now - s->down_at >= NP_HOLD_US, dbl = s->dc_armed && now - s->dc_at < DOUBLE_US;
        s->down_at = 0, s->dc_armed = 0;
        if ((held && !s->scrub) || (dbl && s->scrub)) {
            /* np_cancel, unseeked (a double's wheel never turned), then np_single: the screen off, as demo's */
            s->scrub = 0, s->scrub_moved = 0;
            stage_set(s, STAGE_REST);
            if (api_screen(0)) player_line("screenoff", 0); /* q2sysd's on Vamp OS, else demo's */
        } else if (s->err && !s->scrub && s->stage == STAGE_REST) {
            api_play_send("retry"); /* Retry, the selected capsule (NS_*) */
        } else {
            int was = s->scrub;
            centre(s);
            if (s->scrub && !was) s->dc_at = now, s->dc_armed = 1; /* a second press soon is a double */
        }
        ui_click(1);
    } else if (e->type == IN_TICK && s->stage != STAGE_REST && !s->scrub) {
        int to = stop_next(s->stage, e->value > 0 ? 1 : -1);
        if (to != s->stage) ui_click(0);
        stage_set(s, to); /* its timeout from here */
    } else if (e->type == IN_TICK && s->scrub) {
        const ui_now *n = now_get();
        if (n->id != s->scrub_id) { /* a new song: the last one's place is dropped */
            scrub_end(s);
            return;
        }
        int dir = e->value > 0 ? 1 : -1, to = s->scrub_to + dir * SCRUB_STEP * ramp(s, dir, e->ms);
        to = to < 0 ? 0 : to > n->len_s ? n->len_s : to;
        if (to != s->scrub_to) s->scrub_moved = 1, ui_click(0);
        s->scrub_to = to, s->key_at = ui_time();
        ui_wake_ms(STAGE_US / 1000u);
        /* heard as it moves while the song plays, at most every SCRUB_SEEK_US (patch/seek.c
         * seek_scrub) */
        if (s->scrub_moved && n->playing && ui_time() - s->seek_at >= SCRUB_SEEK_US)
            seek_to(to), s->seek_at = ui_time();
        cycle_mark();
    } else if (e->type == IN_KEY_HOLD && e->value == KEY_UI_CENTRE && *now_get()->title) {
        if (api_vamp)
            nm.sel = -1, more_open(); /* q2ui's own: Vamp OS has no demo */
        else
            ui_demo_page("playermore_page"); /* a dialog over demo's page under q2ui (patch/onlinematch.c) */
    } else if (e->type == IN_TICK) {
        char verb[24];
        /* clockwise (a tick down a list) is louder, by the wheel's speed, as on demo's Now Playing
         * (patch/volume.c vol_next) */
        if (s->volume < 0 && now_get()->volume >= 0) s->volume = now_get()->volume, spring_set(&s->vol, s->volume);
        if (s->volume < 0) return; /* the level not known yet (now.c): the tick is dropped, never applied to a default */
        int to = s->volume + e->value * wheel_steps(e->speed);
        int top = vol_top();
        to = to < 0 ? 0 : to > top ? top : to;
        snprintf(verb, sizeof verb, "volume %d", to);
        player_send(verb);
        ui_click(0); /* each tick, as stock's volume clicks on every key */
        /* shown at once: the player's answer comes a moment later and says the same */
        s->volume = to, s->volume_at = ui_time();
        ui_mark((rect_t){ 0, BAR_Y - 6, SCREEN_W, 44 });
        ui_wake_ms(VOLUME_SHOW_US / 1000u);
        s->push.v = e->value * 7.0;
        ui_again();
    } else if (e->type == IN_TUG) {
        s->push.to = clampf(e->share, -1, 1) * 0.6f;
        ui_again();
    }
}
/* MB of 10^6 bytes, tenths below 10 MB and for what has come (patch/np_stream.c ns_mb) */
static void ns_mb(char *out, size_t room, int bytes, int tenths) {
    int t = bytes / 100000;
    if (tenths || t < 100) snprintf(out, room, "%d.%d", t / 10, t % 10);
    else snprintf(out, room, "%d", (t + 5) / 10);
}
/* why the server cannot be reached, from now's reason= as np_stream.c words the app's reach= code: an HTTP status, no
 * answer, a name that does not resolve; else (unreachable, or down=1 alone) NS_WHY */
static void ns_why(const ui_now *n, char *out, size_t room) {
    if (!strncmp(n->reason, "http-", 5) && n->reason[5] >= '1' && n->reason[5] <= '9')
        snprintf(out, room, "Server error %s", n->reason + 5);
    else
        snprintf(out, room, "%s", !strcmp(n->reason, "no-answer") ? "Server not answering"
                                  : !strcmp(n->reason, "not-found") ? "Server not found"
                                                                    : NS_WHY);
}
/* the words in the times row's middle (ns_draw): why alone once Retry and Skip show, why and "trying again" while the
 * app tries, else the bytes come while it loads, "" for none */
static void ns_words(const struct now_st *s, const ui_now *n, char *out, size_t room) {
    char a[16], b[16];
    *out = 0;
    if (s->err || s->stuck) {
        char why[40];
        ns_why(n, why, sizeof why);
        snprintf(out, room, s->err ? "%s" : "%s \xc2\xb7 trying again", why);
    } else if (s->spin && n->have > 0) {
        ns_mb(a, sizeof a, n->have, 1);
        if (n->total > 0) ns_mb(b, sizeof b, n->total, 0), snprintf(out, room, "%s of %s MB", a, b);
        else snprintf(out, room, "%s MB", a);
    }
}
static void n_step(void *st) {
    struct now_st *s = st;
    const ui_now *n = now_get();
    float dt = (float)(ui_time() - s->t) / 1e6f;
    s->t = ui_time();
    s->lift.to = n->paused ? 0 : 1; /* the art settles on pause (docs/oled-design.md#motion) */
    if (spring_step(&s->push, dt, 0.35f, 0.7f) | spring_step(&s->lift, dt, 0.32f, 1))
        ui_mark(card_bounds(ART)), ui_again();
    if (now_seq() != s->seen) {
        s->seen = now_seq();
        if (strcmp(s->title_s, n->title) || strcmp(s->artist_s, n->artist) ||
            strcmp(s->album_s, n->album)) {
            snprintf(s->title_s, sizeof s->title_s, "%s", n->title);
            snprintf(s->artist_s, sizeof s->artist_s, "%s", n->artist);
            snprintf(s->album_s, sizeof s->album_s, "%s", n->album);
            s->title.n = s->artist.n = s->album.n = s->whole.n = 0;
            s->mq_at = 0, s->mq_x = 0;
            ui_mark((rect_t){ TEXT_X, 58, SCREEN_W - TEXT_X, 100 });
        }
        ui_mark((rect_t){ 0, BAR_Y - 2, SCREEN_W, 40 });
        /* the modes and the heart, set from elsewhere too (the car, the phone, demo's own page) */
        int marks =
            (n->shuffle > 0) | (n->repeat & 3) << 1 | (n->liked + 1) << 3 | !*n->title << 12;
        if (marks != s->marks_s) {
            s->marks_s = marks;
            ui_mark((rect_t){ 0, MODE_Y - 20, SCREEN_W, SCREEN_H - (MODE_Y - 20) });
            ui_mark((rect_t){ TEXT_X, 140, SCREEN_W - TEXT_X, 76 }); /* the heart and More */
        }
        if (n->volume < 0)
            ; /* the level not known (now.c): what the page has stands */
        else if (s->volume < 0)
            s->volume = n->volume, spring_set(&s->vol, n->volume); /* the level the page opened at: nothing changed */
        else if (n->volume != s->volume && ui_time() - s->volume_at > 600000u) {
            /* changed from elsewhere (the side buttons); a wheel tick's own echo arrives within the
             * 600 ms */
            s->volume = n->volume, s->volume_at = ui_time();
            ui_mark((rect_t){ 0, BAR_Y - 6, SCREEN_W, 44 });
            ui_wake_ms(VOLUME_SHOW_US / 1000u);
        }
    }
    if ((s->scrub || s->stage != STAGE_REST) &&
        ui_time() - s->key_at >= STAGE_US) { /* no key: the cycle ends */
        scrub_end(s);
        stage_set(s, STAGE_REST);
    }
    if (n->radio != s->radio) s->radio = n->radio, s->radio_at = ui_time(), cycle_mark();
    if (s->radio_at && ui_time() - s->radio_at < PILL_US) cycle_mark(), ui_again();
    /* a level set from rest eases from this frame on: dt is the time since the page last stepped, which at rest can be
     * seconds and would land the spring at once */
    if (s->vol_want >= 0) vol_send(s, 0); /* a dragging finger's level held back by VOL_WRITE_MS */
    if (s->vol_touch) /* a finger on it holds the bar, however still */
        s->volume_at = ui_time(), ui_wake_ms(VOLUME_SHOW_US / 1000u);
    int was = spring_moving(&s->vol);
    if (s->volume >= 0 && s->vol_touch != 2) s->vol.to = s->volume; /* dragged: the fill is the finger's */
    float vdt = was ? dt : (float)fb_refresh_us() / 1e6f;
    int easing = spring_step(&s->vol, vdt, VOL_EASE, 1);
    if (easing) ui_again();
    if ((was || easing) && s->volume_at) /* the frame it lands on drawn too */
        ui_mark((rect_t){ BAR_X, BAR_Y - 1, BAR_W, BAR_H + 2 });
    if (s->volume_at && ui_time() - s->volume_at >= VOLUME_SHOW_US)
        s->volume_at = 0, ui_mark((rect_t){ 0, BAR_Y - 6, SCREEN_W, 44 });
    if (s->title.n && s->title.cut && !s->mq_at)
        s->mq_at = ui_time(); /* laid out and found too long */
    if (s->mq_at && s->whole.n) {
        float over = s->whole.w - (float)(SCREEN_W - TEXT_X - 24), x = 0;
        uint64_t t = ui_time() - s->mq_at,
                 slide = over > 0 ? (uint64_t)(over / MQ_SPEED * 1e6f) : 0;
        if (t < MQ_REST_US)
            ui_wake_ms((unsigned)((MQ_REST_US - t) / 1000u) + 1);
        else if (t < MQ_REST_US + slide)
            x = (float)(t - MQ_REST_US) / 1e6f * MQ_SPEED, ui_again();
        else if (t < MQ_REST_US + slide + MQ_END_US)
            x = over, ui_wake_ms((unsigned)((MQ_REST_US + slide + MQ_END_US - t) / 1000u) + 1);
        else
            s->mq_at = ui_time(), ui_wake_ms(MQ_REST_US / 1000u);
        if (x != s->mq_x) s->mq_x = x, ui_mark((rect_t){ TEXT_X, TITLE_Y, SCREEN_W - TEXT_X, 30 });
    }
    now_cover_update();
    if (now_cover_seq() != s->cover_seen)
        s->cover_seen = now_cover_seq(), ui_mark(card_bounds(ART));
    int pos = now_pos_ms() / 1000;
    if (pos != s->pos_s) s->pos_s = pos, ui_mark((rect_t){ 0, BAR_Y - 2, SCREEN_W, 40 });
    /* a server song waited for (NS_*): Retry and Skip NS_TRYING_US after the page saw its server down, and the
     * spinner's spoke by the clock while it turns */
    int stuck = api_vamp && n->wait && (n->down || *n->reason);
    if (stuck && !s->stuck) s->stuck_at = ui_time();
    s->stuck = stuck;
    int err = stuck && ui_time() - s->stuck_at >= NS_TRYING_US;
    if (err != s->err) {
        s->err = err;
        if (err) scrub_end(s), stage_set(s, STAGE_REST); /* the modes row the ring stood on gives way to the pair */
        cycle_mark();
    }
    if (stuck && !err) ui_wake_ms((unsigned)((s->stuck_at + NS_TRYING_US - ui_time()) / 1000u) + 1);
    int spin = api_vamp && (n->wait || n->have > 0) && !err ? (int)(ui_time() / NS_FRAME_US % NS_SPOKES) + 1 : 0;
    if (spin != s->spin) s->spin = spin, ui_mark((rect_t){ BAR_X, TIMES_Y - 4, BAR_W, 26 });
    char text[64];
    ns_words(s, n, text, sizeof text);
    if (strcmp(text, s->ns_text)) /* the bytes come, or why: laid out again in the next draw */
        snprintf(s->ns_text, sizeof s->ns_text, "%s", text), s->ns_run.n = 0, ui_mark((rect_t){ BAR_X, TIMES_Y - 4, BAR_W, 26 });
    if (spin) ui_wake_ms((unsigned)((NS_FRAME_US - ui_time() % NS_FRAME_US) / 1000u) + 1);
    if (n->playing) ui_wake_ms(250); /* the bar's next pixel and the times' next second */
}
/* The times row's middle while a server song loads (NS_*): the spinner, and beside it the bytes come or, while its
 * app tries again, why; why alone once Retry and Skip show. Laid out from s->ns_text, which n_step keeps. */
static void ns_draw(struct now_st *s) {
    const char *words = *s->ns_text ? s->ns_text : 0;
    run_t *run = &s->ns_run;
    if (!s->spin && !s->err) return;
    if (words && (!run->n || run_stale(run))) run_make(run, FACE_REGULAR, TYPE(NS_PX), words, -1);
    float mid = TIMES_Y + TYPE(16) / 2.0f, gw = (s->spin ? NS_SPIN + (words ? NS_GAP : 0) : 0) + (words ? run->w : 0),
          x = (SCREEN_W - gw) / 2;
    uint32_t ink = tok(TOK_SECONDARY);
    if (s->spin) { /* tools/art.py spinner: the head spoke whole, each behind it NS_FADE dimmer */
        float cx = x + NS_SPIN / 2.0f;
        for (int k = 0; k < NS_SPOKES; ++k) {
            float a = 6.2831853f * (float)k / NS_SPOKES - 1.5707963f, c = cosf(a), d = sinf(a);
            float alpha = 1 - NS_FADE * (float)((s->spin - 1 - k + NS_SPOKES) % NS_SPOKES);
            stroke_line(cx + NS_R0 * c, mid + NS_R0 * d, cx + NS_R1 * c, mid + NS_R1 * d, NS_STROKE, ink, alpha);
        }
        x += NS_SPIN + NS_GAP;
    }
    if (words) run_draw(run, x, mid - TYPE(NS_PX) / 2.0f, ink, 256);
}
/* Retry (selected) and Skip in the modes row's place (NS_*, CTA_*) */
static void cta_draw(void) {
    static const char *const label[] = { "Retry", "Skip" };
    static run_t runs[2];
    float w = CTA_PAIR_MIN;
    for (int k = 0; k < 2; ++k) {
        if (!runs[k].n || run_stale(&runs[k])) run_make(&runs[k], FACE_MEDIUM, TYPE(CTA_PX), label[k], -1);
        if (runs[k].w + 2 * CTA_PAIR_PAD > w) w = runs[k].w + 2 * CTA_PAIR_PAD;
    }
    w = w > CTA_PAIR_MAX ? CTA_PAIR_MAX : w;
    float x = (SCREEN_W - 2 * w - CTA_GAP) / 2, y = MODE_Y - CTA_H / 2.0f, o = CTA_RING_OFF + CTA_RING_W;
    rectf_t ring = { x - o, y - o, w + 2 * o, CTA_H + 2 * o };
    fill_round(ring, ring.h / 2, 0, tok(TOK_PRIMARY), 1, 0);
    fill_round((rectf_t){ ring.x + CTA_RING_W, ring.y + CTA_RING_W, ring.w - 2 * CTA_RING_W, ring.h - 2 * CTA_RING_W },
               ring.h / 2 - CTA_RING_W, 0, tok(TOK_CANVAS), 1, 0);
    for (int k = 0; k < 2; ++k) {
        rectf_t b = { x + (float)k * (w + CTA_GAP), y, w, CTA_H };
        fill_round(b, CTA_H / 2.0f, 0, k ? tok(TOK_RAISED_2) : RGB_ACCENT, 1, 0);
        run_draw(&runs[k], b.x + (w - runs[k].w) / 2, MODE_Y - TYPE(CTA_PX) / 2.0f, k ? tok(TOK_PRIMARY) : tok(TOK_ON_ACCENT),
                 256);
    }
}
/* The box of im's ink (its alpha's bounds) within dst, which im fills at its own size. */
static void ink_box(const image_t *im, rectf_t *dst) {
    int x0 = im->w, y0 = im->h, x1 = -1, y1 = -1;
    for (int y = 0; y < im->h; ++y)
        for (int x = 0; x < im->w; ++x)
            if (im->px[y * im->w + x] >> 24)
                x0 = x < x0 ? x : x0, x1 = x > x1 ? x : x1, y0 = y < y0 ? y : y0,
                y1 = y > y1 ? y : y1;
    if (x1 < 0) return;
    dst->x += (float)x0, dst->y += (float)y0, dst->w = (float)(x1 - x0 + 1),
                                              dst->h = (float)(y1 - y0 + 1);
}
/* The Centre cycle's ring: RING_W of Text Primary, RING_R corners, its inner edge RING_PAD clear of
 * ink (glyph_framed). */
static void ring(rectf_t ink) {
    float pad = RING_PAD + RING_W;
    rectf_t out = { ink.x - pad, ink.y - pad, ink.w + 2 * pad, ink.h + 2 * pad };
    fill_round(out, RING_R, 0, tok(TOK_PRIMARY), 1, 0);
    fill_round((rectf_t){ out.x + RING_W, out.y + RING_W, out.w - 2 * RING_W, out.h - 2 * RING_W },
               RING_R - RING_W, 0, tok(TOK_CANVAS), 1, 0);
}
static void clock_text(char *out, size_t room, int s, int minus) {
    snprintf(out, room, "%s%d:%02d", minus ? "-" : "", s / 60, s % 60);
}
static void modes_draw(const struct now_st *s, const ui_now *n) {
    /* the row of modes at the foot, as marks of what is set: shuffle, the radio, repeat, Up Next,
     * each in the theme's own ink for its state (the accent when on), a lit shuffle or repeat with
     * the accent's dot under it as demo's. Repeat is demo's file's: 0 off, 1 one, 2 all
     * (patch/coda_rc_shim.c cr_modes). While a radio plays its button is demo's pill, PILL_W x
     * PILL_H in the accent holding the antenna and "Radio" in white, grown from the glyph's width
     * over PILL_US (ease out) with the word fading in over its last 40%, and shuffle and repeat are
     * dimmed; the four stay between ROW_LEFT and ROW_RIGHT with even gaps (patch/np_bar.c
     * np_modes). */
    float t = s->radio_at ? clampf((float)(ui_time() - s->radio_at) / PILL_US, 0, 1) : 1;
    float grow = 1 - (1 - t) * (1 - t), on = n->radio ? grow : 1 - grow; /* ease out */
    const char *mode[] = { n->radio         ? "mode_shuffle_xd."
                           : n->shuffle > 0 ? "mode_shuffle_on."
                                            : "mode_shuffle_d.",
                           "mode_radio_d.",
                           n->radio         ? "mode_repeat_xd."
                           : n->repeat == 1 ? "mode_repeat1_on."
                           : n->repeat > 0  ? "mode_repeat_on."
                                            : "mode_repeat_d.",
                           "mode_queue_d." };
    const int lit[] = { !n->radio && n->shuffle > 0, 0, !n->radio && n->repeat > 0, 0 };
    const image_t *im[4];
    float w[4], sum = 0, x = ROW_LEFT;
    for (int k = 0; k < 4; ++k) {
        im[k] = icon(mode[k]);
        w[k] = MODE_BOX;
    }
    w[1] += (PILL_W - w[1]) * on;
    for (int k = 0; k < 4; ++k) sum += w[k];
    float gap = (ROW_RIGHT - ROW_LEFT - sum) / 3;
    for (int k = 0; k < 4; ++k) {
        float cx = x + w[k] / 2;
        x += w[k] + gap;
        if (k == 1 && on > 0) {
            fill_round((rectf_t){ cx - w[1] / 2, MODE_Y - PILL_H / 2.0f, w[1], PILL_H },
                       PILL_H / 2.0f, 0, RGB_ACCENT, 1, 0);
            const image_t *ant = icon("mode_radio");
            static run_t word;
            if (!word.n || run_stale(&word)) run_make(&word, FACE_MEDIUM, TYPE(16), "Radio", -1);
            float aw = ant ? (float)ant->w : 18, whole = aw + 6 + word.w,
                  ax = cx - (whole * on + aw * (1 - on)) / 2;
            if (ant)
                image_draw(ant, (rectf_t){ ax, MODE_Y - (float)ant->h / 2, aw, (float)ant->h }, 0,
                           0, 256, 0xffffff);
            unsigned fade = on > 0.6f ? (unsigned)((on - 0.6f) / 0.4f * 256) : 0;
            if (fade) run_draw(&word, ax + aw + 6, MODE_Y - TYPE(16) / 2.0f - 2, 0xffffff, fade);
            continue;
        }
        if (s->stage - STAGE_SHUFFLE == (k == 0   ? 0
                                         : k == 2 ? 1
                                                  : -9) &&
            stop_ok(s->stage) && im[k]) {
            /* the ring round the glyph's ink and its on dot (patch/np_bar.c glyph_framed) */
            rectf_t ink = { cx - (float)im[k]->w / 2, MODE_Y - (float)im[k]->h / 2, (float)im[k]->w,
                            (float)im[k]->h };
            ink_box(im[k], &ink);
            if (lit[k]) ink.h = MODE_Y + DOT_DY + DOT / 2.0f - ink.y;
            ring(ink);
        }
        if (im[k])
            image_draw(im[k],
                       (rectf_t){ cx - (float)im[k]->w / 2, MODE_Y - (float)im[k]->h / 2,
                                  (float)im[k]->w, (float)im[k]->h },
                       0, 0, 256, lit[k] ? (long)RGB_ACCENT : -1); /* a lit glyph's file is in the default accent */
        if (lit[k])
            fill_round((rectf_t){ cx - DOT / 2, MODE_Y + DOT_DY - DOT / 2, DOT, DOT }, DOT / 2, 0,
                       RGB_ACCENT, 1, 0);
    }
}
static void n_draw(void *st, rect_t r) {
    struct now_st *s = st;
    const ui_now *n = now_get();
    const image_t *cover = now_cover();
    fill(r, tok(TOK_CANVAS));
    ui_layer layers[] = { { cover, tok(TOK_RAISED), -5, 1.10f, 0 } };
    /* paused, the art is 88% of its size about its middle; the card's lift takes it the rest */
    float small = 0.06f * (1 - (float)s->lift.x);
    rectf_t art = { ART.x + ART.w * small, ART.y + ART.h * small, ART.w * (1 - 2 * small),
                    ART.h * (1 - 2 * small) };
    card_draw(art, 6, layers, 1, (float)s->push.x, 0);
    int room = SCREEN_W - TEXT_X - 24;
    if (!s->title.n)
        run_make(&s->title, FACE_MEDIUM, TYPE(22), *n->title ? n->title : "Not Playing", room);
    if (!s->artist.n && *n->artist) run_make(&s->artist, FACE_REGULAR, TYPE(18), n->artist, room);
    if (!s->album.n && *n->album) run_make(&s->album, FACE_REGULAR, TYPE(18), n->album, room);
    if (s->title.cut) {
        /* the title whole, slid in its column with its ends faded while it is away from them */
        if (!s->whole.n) run_make(&s->whole, FACE_MEDIUM, TYPE(22), n->title, -1);
        fade_set(TEXT_X, TEXT_X + room, s->mq_x > 0.5f ? MQ_FADE : 0,
                 s->whole.w - s->mq_x > (float)room + 0.5f ? MQ_FADE : 0);
        run_draw(&s->whole, TEXT_X - s->mq_x, TITLE_Y, tok(TOK_PRIMARY), 256);
        fade_clear();
    } else
        run_draw(&s->title, TEXT_X, TITLE_Y, tok(TOK_PRIMARY), 256);
    if (*n->artist) run_draw(&s->artist, TEXT_X, 96, tok(TOK_SECONDARY), 256);
    if (*n->album) run_draw(&s->album, TEXT_X, 120, tok(TOK_SECONDARY), 256);
    if (s->err)
        cta_draw();
    else
        modes_draw(s, n);
    /* liked, and not: the image's box at y 146 puts its ink's top on demo's, y 155
     * (ui/tools/compare.py on the emulator's shots of the same song, m17c-04 and -09) */
    const image_t *heart = icon(n->liked > 0 ? "np_fav_d." : "np_unfav_d."); /* the like; the stars are the rating page's */
    if (heart && *n->title && s->stage == STAGE_HEART) { /* its ring, as demo's heart_ring */
        rectf_t ink = { 194, 146, (float)heart->w, (float)heart->h };
        ink_box(heart, &ink);
        ring(ink);
    }
    if (heart && *n->title)
        image_draw(heart, (rectf_t){ 194, 146, (float)heart->w, (float)heart->h }, 0, 0, 256, -1);
    const image_t *more = icon("np_more_d.");
    if (more && *n->title)
        image_draw(more,
                   (rectf_t){ MORE_X - (float)more->w / 2, MORE_Y - (float)more->h / 2,
                              (float)more->w, (float)more->h },
                   0, 0, 256, -1);
    if (s->volume_at) {
        /* the volume's level in the bar's place, as demo's (patch/volume.c vol_paint): the track
         * VOL_INSET in from each end, the level in white, and demo's quiet and loud speakers
         * (tools/art.py vol_lo, vol_hi), VOL_SPK px, centred VOL_SPK_X in from each end of the bar
         */
        float level = clampf((float)s->vol.x / 100, 0, 1), x0 = BAR_X + VOL_INSET, w = BAR_W - 2 * VOL_INSET,
              cy = BAR_Y + BAR_H / 2.0f;
        fill_round((rectf_t){ x0, BAR_Y, w, BAR_H }, 2, 0, tok(TOK_TRACK), 1, 0);
        if (level > 0)
            fill_round((rectf_t){ x0, BAR_Y, BAR_H + (w - BAR_H) * level, BAR_H }, 2, 0,
                       tok(TOK_PRIMARY), 1, 0);
        const image_t *lo = icon(ui_light ? "vol_lo_l." : "vol_lo_d."),
                      *hi = icon(ui_light ? "vol_hi_l." : "vol_hi_d.");
        if (lo)
            image_draw(
                lo,
                (rectf_t){ BAR_X + VOL_SPK_X - VOL_SPK / 2, cy - VOL_SPK / 2, VOL_SPK, VOL_SPK }, 0,
                0, 256, -1);
        if (hi)
            image_draw(hi,
                       (rectf_t){ BAR_X + BAR_W - VOL_SPK_X - VOL_SPK / 2, cy - VOL_SPK / 2,
                                  VOL_SPK, VOL_SPK },
                       0, 0, 256, -1);
        return;
    }
    /* the bar: its fill ends between pixels, so it creeps and never steps */
    int pos = s->scrub ? s->scrub_to * 1000 : now_pos_ms();
    float share = n->len_s ? clampf((float)pos / ((float)n->len_s * 1000), 0, 1) : 0,
          end = BAR_H + (BAR_W - BAR_H) * share;
    fill_round((rectf_t){ BAR_X, BAR_Y, BAR_W, BAR_H }, 2, 0, tok(TOK_TRACK), 1, 0);
    if (share > 0) fill_round((rectf_t){ BAR_X, BAR_Y, end, BAR_H }, 2, 0, RGB_ACCENT, 1, 0);
    for (int k = 0; k < 2 && n->len_s; ++k) { /* A-B Repeat's points: stock's repeat_dot, 3 by 10 px, centred on the bar */
        int at = k ? n->ab_b : n->ab_a;
        float x = BAR_X + (float)BAR_W * clampf((float)at / (float)n->len_s, 0, 1);
        if (at >= 0) fill((rect_t){ (int)lroundf(x) - AB_DOT_W / 2, BAR_Y + BAR_H / 2 - AB_DOT_H / 2, AB_DOT_W, AB_DOT_H }, AB_DOT);
    }
    if (s->scrub) { /* the scrub's white knob on the fill's end, kept on the bar (patch/np_bar.c
                       paint_scrubber) */
        float kx = clampf(BAR_X + end, BAR_X + KNOB / 2.0f, BAR_X + BAR_W - KNOB / 2.0f);
        fill_disc(kx, BAR_Y + BAR_H / 2.0f, KNOB / 2.0f, 0xffffff, 1);
    }
    char text[16];
    clock_text(text, sizeof text, pos / 1000, 0);
    run_make(&s->left, FACE_REGULAR, TYPE(16), text, -1);
    run_draw(&s->left, BAR_X, TIMES_Y, tok(TOK_PRIMARY), 256);
    if (n->len_s) {
        /* Track Time (patch/np_bar.c np_time_total): the time left, or the song's length with no minus */
        if (config_np_total())
            clock_text(text, sizeof text, n->len_s, 0);
        else
            clock_text(text, sizeof text, n->len_s - pos / 1000, 1);
        snprintf(s->right_s, sizeof s->right_s, "%s", text);
        run_make(&s->right, FACE_REGULAR, TYPE(16), text, -1);
        run_draw(&s->right, BAR_X + BAR_W - s->right.w, TIMES_Y, tok(TOK_PRIMARY), 256);
    }
    ns_draw(s);
}
static void n_close(void *st) { free(st); }
static int n_where(void *st, char *name, size_t room) {
    (void)st;
    snprintf(name, room, "now");
    return -1;
}
/* a script's trace line: the Centre cycle (scrubbing, its place in s, the ring's stage), the volume bar, and a server
 * song loading (NS_*: its server down, Retry and Skip shown, the spinner's spoke, the words beside it percent-encoded),
 * and the right-hand time as drawn (none before a length) */
static int n_trace(void *st, char *out, size_t room) {
    const struct now_st *s = st;
    char words[200];
    api_pct(s->ns_text, words, sizeof words);
    return snprintf(out, room, "sel=-1 scrub=%d to=%d stage=%d vol_touch=%d vol_shown=%d vol_want=%d stuck=%d err=%d spin=%d ns=%s right=%s",
                    s->scrub, s->scrub_to, s->stage, s->vol_touch, s->volume_at != 0, s->vol_want, s->stuck, s->err, s->spin,
                    words, *s->right_s ? s->right_s : "none");
}
const ui_page page_now = {
    "now", n_open, n_event, n_step, n_draw, n_close, 0, n_where, 0, n_trace
};
