/* q2ui: the menu UI as a program of Vamp's own (docs/ui-rewrite.md). Nothing here is stock's or
 * AWTK's.
 *
 * The frame (docs/ui-rewrite.md#the-frame): a 375 x 320 landscape canvas in memory, drawn only
 * inside the rects a change marked (ui_mark), then those rects turned onto the panel's hidden
 * page and panned to, one frame a refresh (fb.c). State changes first (events, then the motion's
 * step to the frame's time), then one draw of what changed: nothing is drawn from an input
 * handler, and nothing may mark or change state while a frame is drawn (ui_mark aborts there).
 *
 * The toolkit, bottom up: fb.c (the panel, damage, the dither to the panel's depth), draw.c
 * (shapes with smoothed edges at sub-pixel places, shadows, gradients, glyph and image blits),
 * anim.c (the frame clock, springs, curves), text.c (faces, glyphs, runs), image.c (PNG and JPEG),
 * input.c (the wheel, its tug, the keys), ui.c (pages, the stack, slides, the loop), list.c (the
 * list every menu is), status.c (the status row). Pages are page_*.c. */
#ifndef Q2UI_H
#define Q2UI_H

/* The toolkit's interface version (docs/ui-rewrite.md#the-toolkit): the first number changes when
 * a page written for the last one would no longer build or behave, the second when something is
 * added. */
#define Q2UI_API_MAJOR 0
#define Q2UI_API_MINOR 2

#include <stddef.h>
#include <stdint.h>

#define SCREEN_W 375
#define SCREEN_H 320

typedef struct {
    int x, y, w, h;
} rect_t;
typedef struct {
    float x, y, w, h;
} rectf_t;

/* ---- fb.c: the panel ---- */
extern uint32_t *canvas; /* SCREEN_W x SCREEN_H, 0xffRRGGBB; draw.c draws into it */
/* bits: the panel link's bits a channel (8, 6 or 5, or 565 for red 5, green 6, blue 5); under 8
 * the turn dithers down to it */
int fb_open(const char *path, int bits);
void fb_depth(int bits); /* the same, changed while it runs */
void fb_close(void);
void dmg_add(rect_t r); /* r changed: turned and shown with the next frame */
int dmg_count(void);
void dmg_all(void); /* both pages are stale (the screen came back from another program) */
/* The frame's rects, and the last frame's, turned onto the hidden page; then the pan and the wait
 * for the panel's refresh. Returns the pixels turned. */
unsigned fb_present(void);
int fb_page(void);      /* the page on screen, 0 or 1 */
extern int fb_vsync;    /* 0: fb_present does not wait (the bench, a script's clock) */
extern int fb_pan_blocks; /* a file's pan waits for the refresh, as the Q2's does (--pan-blocks, a host test) */
extern int fb_check_page; /* read the panel's shown page back before each turn (the stats' fb_overlaps) */
extern int fb_flush;      /* between the turn and the pan: 0 nothing, 1 msync, 2 the data cache written back (MIPS) */
extern int fb_overlap;    /* the last turn's page was the one the panel said it showed */
extern const char *fb_lcd_site; /* --lcd-site: where the display controller's registers are read (/dev/mem), or 0 */
extern int fb_scanned;   /* the last turn wrote into the page the display controller was reading (--lcd-site) */
extern int fb_bits;     /* the panel's bits a channel, as given */
unsigned fb_refresh_us(void); /* the panel's refresh period, from its timings (16667 unknown) */
/* A second canvas a page is drawn into for a slide: canvas_swap makes it the one draw.c draws
 * into and returns the other. */
uint32_t *canvas_swap(uint32_t *other);

/* ---- panel.c: the panel's colour mode ---- */
int panel_24bit(void);           /* tell the panel to take 24 bits a pixel; 1 when the command was sent */
extern const char *panel_mem;    /* what is mapped for the DSI host's registers (/dev/mem), */
extern unsigned panel_base;      /* and where in it they are (a test's file has them at 0) */
extern int panel_keep;           /* 1: the panel's mode is never touched */

/* ---- anim.c: the frame clock and what moves by it ---- */
/* The time every motion is stepped to, microseconds: read once a frame, so one frame shows one
 * instant. A script's clock is its own (ui_clock_fake). */
uint64_t ui_time(void);
void ui_clock_read(void);         /* the frame's time is now */
void ui_clock_fake(uint64_t us);  /* the frame's time is us, and the real clock is not read */
uint64_t mono_us(void);
uint64_t cpu_ns(void);
/* A damped spring: x goes to `to` with velocity v kept across retargets, so a new target mid-way
 * starts from where it is and how fast. response is the period in seconds (a critically damped
 * one is at rest in about that long); damping 1 is critical, under 1 overshoots. */
typedef struct {
    double x, v, to; /* double: a long list's scroll is hundreds of thousands of px, placed to 1/100 */
} spring_t;
/* dt seconds on, exactly (no step size to tune); 1 while it still moves */
int spring_step(spring_t *s, float dt, float response, float damping);
static inline void spring_set(spring_t *s, double x) { s->x = s->to = x, s->v = 0; }
static inline int spring_moving(const spring_t *s) { return s->x != s->to || s->v != 0; }
float ease_cubic_out(float t);
float ease_cubic_in(float t);
static inline float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
uint32_t rgb_mix(uint32_t a, uint32_t b, float t); /* a at 0, b at 1 */

/* ---- draw.c: everything clips to the rect being drawn ---- */
void clip_set(rect_t r);
rect_t clip_get(void);
int rect_meet(rect_t a, rect_t b, rect_t *out);
rect_t rect_union(rect_t a, rect_t b);
rect_t rect_of(rectf_t r, int pad); /* the whole pixels r touches, pad more each side */
void fill(rect_t r, uint32_t rgb);
void fill_alpha(rect_t r, uint32_t rgb, unsigned alpha); /* alpha 0-255 */
/* A rounded box at a sub-pixel place, its edge smoothed by how much of each pixel it covers,
 * blended onto whatever is there. tilt (radians) turns it about its horizontal middle line with a
 * little perspective, the top edge away from the eye when positive, as a tvOS card leans. */
#include "cells.h"
/* the living row's cells for fill_round (list.c): the mask, the box's size, and its ink */
struct cells_paint {
    const cells_t *mask;
    const cells_ink_t *ink;
};
typedef struct {
    float gx, gy;   /* the gleam's centre from the box's, px */
    float rx, ry;   /* its radii */
    float strength; /* 0 to 1 of white at its centre; 0: none */
    const struct cells_paint *cells; /* 0: none; else the box's fill is the cells' ink (cells_px) */
} gleam_t;
#define RGB_GLEAM_ONLY 0xff000000u /* fill_round's rgb for the gleam alone, over what is there */
void fill_round(rectf_t r, float radius, float tilt, uint32_t rgb, float alpha, const gleam_t *g);
/* the soft shadow a raised box casts: rgb at alpha over r, gone blur px out from it; the box is
 * drawn after, over it */
void shadow_round(rectf_t r, float radius, float blur, uint32_t rgb, float alpha);
/* a stroke with round ends, and a disc, smoothed */
void stroke_line(float x0, float y0, float x1, float y1, float width, uint32_t rgb, float alpha);
void fill_disc(float cx, float cy, float radius, uint32_t rgb, float alpha);
/* Rows y0..y1 of the clip scaled toward black: a0/255 of the picture left at y0, a1/255 at y1,
 * dithered so the ramp shows no bands. */
void shade_rows(int y0, int y1, int a0, int a1);
void fade_rows(int y0, int y1, int a0, int a1);  /* the same toward the page's ground, not black: a list's ends */
/* the same across columns */
void shade_cols(int x0, int x1, int a0, int a1);
void shade_all(rect_t r, unsigned keep); /* keep/255 of the picture left */
/* A vertical ramp from top to bottom colour over r, dithered. */
void fill_ramp(rect_t r, uint32_t top, uint32_t bottom);
/* Coverage (0-255 a pixel) inked in rgb at a sub-pixel place; alpha 0-256 over all of it. A blit
 * fades to nothing toward the fade window's ends when one is set (fade_set), for a marquee. */
void blit_a8(const uint8_t *bits, int w, int h, float x, float y, uint32_t rgb, unsigned alpha);
void fade_set(int x0, int x1, int left, int right); /* widths of the fade at each end, 0 none */
void fade_clear(void);
extern const uint8_t dither64[64 * 64]; /* blue noise, each value 16 times (ui/bluenoise.inc) */

/* ---- image.c ---- */
typedef struct {
    int w, h;
    uint32_t *px; /* 0xAARRGGBB, colour not multiplied by alpha */
} image_t;
image_t *image_load(const char *path);                  /* PNG or JPEG; 0 when it cannot be read */
image_t *image_mem(const uint8_t *data, size_t n);      /* the same from memory */
image_t *image_fit(const image_t *src, int w, int h);   /* scaled to cover w x h, cropped, box filtered */
void image_free(image_t *im);
/* The theme's glyph `name` (tools/art.py's oled_<name>_w.png, white, in the icons folder), loaded
 * once; 0 when the folder has none. A name ending in a dot ("mode_shuffle_on.") is that file as it
 * is, oled_mode_shuffle_on.png, in its own ink. */
const image_t *icon(const char *name);
extern const char *icon_dir;
/* im over dst, scaled, at a sub-pixel place, bilinear; alpha 0-256; tint >= 0 inks its alpha in
 * that colour instead of its own (an icon). radius rounds dst's corners. tilt as fill_round's. */
void image_draw(const image_t *im, rectf_t dst, float radius, float tilt, unsigned alpha, long tint);
/* the same of the part `part` of im (its own pixels): a cover shown larger than its frame and moved in it */
void image_draw_part(const image_t *im, rectf_t part, rectf_t dst, float radius, float tilt, unsigned alpha, long tint);
image_t *image_new(int w, int h); /* clear, to be drawn into by hand */

/* ---- card.c: a card of layers at different depths (docs/ui-rewrite.md#cards) ---- */
typedef struct {
    const image_t *im; /* the layer's picture; 0: the flat colour rgb */
    uint32_t rgb;
    float depth;       /* px the layer moves at a full push: behind the card's face when negative */
    float zoom;        /* how much larger than its frame a picture is shown, so it has room to move (0: 1) */
    float inset;       /* px in from the card's edge, each side */
} ui_layer;
/* The card in r pushed by `push` (-1 up to 1 down, the lean's share): it leans as a tvOS card
 * does, casts a shadow that moves the other way, each layer shifts by its depth, and a glint
 * crosses its face. lift (0 to 1) raises it: larger, its shadow deeper. */
void card_draw(rectf_t r, float radius, const ui_layer *layers, int n, float push, float lift);
rect_t card_bounds(rectf_t r); /* everything a card in r can touch at any push and lift */

/* ---- text.c ---- */
enum { FACE_REGULAR, FACE_MEDIUM, FACE_FALLBACK, FACES };
int text_open(const char *regular, const char *medium, const char *fallback);
void text_readahead(void);        /* the fallback face read into the page cache on a thread of its own */
int text_fallback_resident(void); /* its pages in memory, percent; -1 with none */
extern int text_whole; /* 1: advances rounded to whole pixels, as AWTK lays text out (a comparison) */
typedef struct {
    uint16_t n;    /* glyphs */
    uint8_t cut;     /* 1: ended in an ellipsis */
    uint8_t pending; /* 1: some glyphs were left for a later frame to make (text_budget_us) */
    uint8_t face, px;
    float w;       /* the ink's advance, px */
    uint32_t made; /* the glyph cache's generation the run was laid out in */
    struct run_glyph {
        const struct glyph *g;
        int16_t x;
    } at[96];
} run_t;
/* s (UTF-8) laid out at px (AWTK's size: the line, ascent less descent) in face, cut to max px
 * with an ellipsis when wider (max < 0: never). */
void run_make(run_t *r, int face, int px, const char *s, int max);
int run_stale(const run_t *r);
/* the run's pen at x, its line box (px high) from y, both sub-pixel; alpha 0-256 */
void run_draw(const run_t *r, float x, float y, uint32_t rgb, unsigned alpha);
float text_width(int face, int px, const char *s);
void text_frame(void); /* a frame is over: the cache's clock moves on */
extern int text_budget_us; /* what a frame may spend making new glyphs, wall time; 0: all it needs */
extern int text_deferred;  /* glyphs this frame left for the next */
extern unsigned text_made_frame, text_glyph_max_us; /* glyphs this frame made, and the slowest one's time */
int text_warm(unsigned budget_us); /* make common glyphs ahead of need; 1 while more are left */
struct text_stats {
    unsigned glyphs, bytes, made, evictions;
};
extern struct text_stats text_stats;

/* ---- input.c ---- */
/* IN_TOUCH_*: a finger on the screen (hyn_ts), at x, y on the upright screen. IN_KEY_LET: a key let go after its
 * IN_KEY_HOLD, which is no IN_KEY_UP (a press), for what times a hold itself (a side key's scan, sidekeys.c) */
enum { IN_NONE, IN_TICK, IN_TUG, IN_KEY_DOWN, IN_KEY_UP, IN_KEY_HOLD, IN_KEY_LET, IN_TOUCH_DOWN, IN_TOUCH_MOVE, IN_TOUCH_UP,
       /* The wheel raw, sent only while the top page asks for it (ui_page.ring, ui_ring_ask), beside the ticks and
        * tugs every page gets: one for each report of the ring that moved the thumb, one as the thumb lands and one
        * as it leaves. value: 1 a thumb is on the ring, 0 it left. x: its place round the ring, 1 to WHEEL_TURN,
        * falling as the thumb goes clockwise (hyn_sliderbar's own ABS_X; the last place, leaving). y: the travel
        * since the report before in the ring's units (WHEEL_TURN a turn), CLOCKWISE POSITIVE, which is a tick's sign
        * (down a list is more): less the place's change, taken the short way round, so within WHEEL_TURN / 2 either
        * way; 0 landing and leaving; never scaled by Wheel Sensitivity, which is the ticks' alone. ms: when the
        * report happened. */
       IN_RING };
#define WHEEL_TURN 200 /* the ring's places a turn */
enum {
    KEY_UI_CENTRE = 116,
    KEY_UI_RETURN = 103,
    KEY_UI_PLAY = 108,
    KEY_UI_NEXT = 163,
    KEY_UI_PREV = 165
};
#define KEY_HOLD_MS 600
typedef struct {
    int type;
    int value;   /* IN_TICK: +1 down the list, -1 up; a key: its code */
    float share; /* IN_TUG: the share of the next tick turned, -1 to 1 (0: the finger left) */
    unsigned ms;
    int x, y; /* IN_TOUCH_*: where the finger is, 0 to SCREEN_W - 1 and SCREEN_H - 1 (the last place, lifting);
               * IN_RING: the thumb's place round the ring and its travel */
    int speed; /* IN_TICK: the wheel's speed as it came, degrees a second (demo's wheel_speed) */
} input_t;
int input_open(const char *dir);
int input_fds(int *fds, int max);
int input_read(input_t *out, int max); /* what has arrived, without waiting */
int input_wheel_feed(int x, int touching, unsigned ms, input_t *out, int max); /* a script's wheel, read as the device's */
float input_tick_units(void); /* the wheel's travel a tick (200 a turn), by Wheel Sensitivity */
extern uint64_t input_at_us;            /* when the first event the last input_read took happened (mono_us) */
int wheel_steps(int speed); /* a level's steps for a tick at speed: demo's volume curve (patch/volume.c vol_accel) */
int input_wait_ms(void);               /* until a held key's hold is due; -1: no key is down */
void input_flush(void);                /* what arrived while another program had the keys is dropped */

/* ---- ui.c: pages, the stack, the loop ---- */
typedef struct ui_page {
    const char *name;
    void *(*open)(void *arg);                   /* build the state; arg is what the opener passed */
    void (*event)(void *st, const input_t *e);  /* change state, ui_mark what changed */
    void (*step)(void *st);                     /* the motion at ui_time(); ui_mark, ui_again */
    void (*draw)(void *st, rect_t r);           /* everything of the page inside r, from the state alone */
    void (*close)(void *st);
    void (*shown)(void *st);                    /* the page is on top again (a page above it closed) */
    /* Where the page is, for q2ui to come back to after demo has had the screen: its name (which
     * the route's reader knows how to open) into `name`, and its selection, -1 with none. 0: the
     * page is not kept in a route, nor any above it. */
    int (*where)(void *st, char *name, size_t room);
    void (*select)(void *st, int sel);          /* the selection put back, with no motion */
    /* a script's trace line for the page, "sel=N ..."; 0: the list last stepped's (list_trace) */
    int (*trace)(void *st, char *out, size_t room);
    void (*covered)(void *st); /* another page is being pushed over it (a game holds: ui/page_games.c) */
    /* 1: e is the page's alone, before the toolkit acts on it: a press makes no click of the toolkit's, a held key
     * is no hold of ui_on_hold's (Control Center) and a finger from the top edge pulls nothing down (a game running) */
    int (*own)(void *st, const input_t *e);
    int ring; /* 1: the page opens asking for the wheel raw (IN_RING), sent to its event while it is on top */
    /* The library read again (lib.c lib_reload): phase 0 before the swap, while the song and group numbers the page
     * holds still name their items, to keep their stable keys (ids, an album's first song); phase 1 after it, to find
     * them again, and with an item gone to drop to its list's top. 0: the page holds no such numbers. */
    void (*relib)(void *st, int phase);
} ui_page;
/* The stack as "name:sel/name:sel", bottom first, as far as its pages say where they are. */
void ui_route(char *out, size_t room);
void ui_select_top(int sel);
int ui_ring_wanted(void); /* the top page asks for IN_RING (input.c's question as it reads the wheel) */
/* The top page asks for IN_RING from here on (1), or no longer (0: a game held, its menu up), at once: a report read
 * after this is made, or not, by it. A page under another is sent none whatever it asked, nor is any while the screen
 * is dark (the loop drops a dark screen's wheel). */
void ui_ring_ask(int on);
void ui_push(const ui_page *p, void *arg);
void ui_relib(int phase); /* every page on the stack's relib, bottom first (lib.c's swap) */
void ui_pop(void); /* the top page closes; the last page's pop ends the program */
void ui_push_still(const ui_page *p, void *arg); /* with no slide: the page moves in itself (a sheet) */
void ui_pop_still(void);
uint32_t *ui_snapshot_screen(void); /* the top page and the status row as they are now, malloc'd; 0 with no memory */
uint32_t *ui_snapshot_under(void);  /* the same of the page under the top: what a sheet going away uncovers */
extern int ui_status_hidden;        /* 1: the loop draws no status row (a sheet's page behind has its own in it) */
#define UI_EXIT_ASK 3    /* its exit code with a page of demo's named (ui_demo_page) */
#define UI_EXIT_RELOAD 4 /* and to be started again at once: SIGHUP's, when it cannot start itself again */
extern void (*ui_restart)(void); /* SIGHUP's: start the program again in place; returns only if it could not */
void ui_quit(int code);
int ui_quitting(int *code); /* whether ui_quit was called, and with what */
void ui_mark(rect_t r);  /* r is to be drawn again and shown */
void ui_mark_all(void);
void ui_again(void);     /* something still moves: another frame after this one */
void ui_wake_ms(unsigned ms); /* nothing moves, but step again in ms (a marquee's hold, a fade's start) */
int ui_depth(void);
void *ui_top(void);        /* the top page's state */
const char *ui_top_name(void);
int ui_moving(void);      /* the last frame asked for another */
int ui_sliding(void);     /* a page is sliding on or off */
int ui_trace(char *out, size_t room); /* the top page's trace line (ui_page.trace) */
int ui_wake_pending(void); /* a wake is set */
extern int ui_reduce_motion;
extern int ui_painting; /* 1 while a frame is drawn: marks and state changes are refused */
int ui_run(void);       /* the loop, until ui_quit; the exit code */
void ui_on_rest(void (*fn)(void));       /* called once each time the loop comes to rest */
void ui_on_second(void (*fn)(void));     /* called at most once a second while the loop runs (frames or input) */
void ui_on_stack(void (*fn)(void));      /* called when a page has opened or closed */
void ui_on_hold(int key, void (*fn)(void)); /* a key held, on any page, is fn's and not the page's (Return: Control Center) */
void ui_on_pull(void (*fn)(const input_t *e)); /* a finger pulled down from the screen's top edge, on any page: the
                                                  move that crossed and the rest of that touch */
/* The key click (Key Tone): ui_click(0) for a wheel tick that moved something, (1) for a press. The toolkit clicks
 * every Centre and Return press itself; a page clicks its own ticks. ui_clicker sounds it (0: silent): q2ui's is
 * demo's click, down its pipe (ui/player.c player_click). */
void ui_click(int button);
extern void (*ui_clicker)(int button);
void ui_watch(int fd, void (*fn)(void)); /* fn when fd is readable (a daemon's message); WATCHES (ui.c) at most */
void ui_unwatch(int fd);                 /* fd is no longer waited on (a connection that ended) */
extern const char *ui_backlight;         /* the folder of backlights whose state says the screen is dark */
int ui_dark(void);                       /* the screen is dark: Q2SYS/1's word, demo's dark=, else the backlight's */
/* One pass by hand, for the bench and a script: events, the step at the frame's time, the draw,
 * the frame. Returns whether a frame went out. */
int ui_frame(const input_t *in, int n);
struct ui_stats {
    unsigned shown; /* frames shown since the start: ui_stats_reset leaves it, so "the first turns" stay the start's and notice.c's count of frames holds */
    unsigned frames, ticks, px, dropped, late;
    unsigned drawn_px; /* the frames' own damage, summed: what they drew, the page flip's catch-up of the frame before left out */
    uint64_t draw_ns, show_ns, draw_max_ns; /* CPU time */
    uint64_t work_us, work_max_us;          /* wall time from a frame's start to its pan */
    unsigned over_budget;                   /* frames whose work, its pan left out, took longer than a refresh, */
    unsigned cpu_over;                      /* and those whose CPU time did: the machine's other work left out */
    unsigned hist[8];                       /* work time: under 1, 2, 4, 8, 12, 16.7, 33 ms, more */
    unsigned streak, streak_max;            /* frames shown back to back, each a refresh after the last */
    unsigned deferred;                      /* glyphs a frame left for the next to make */
    uint64_t pan_us, pan_max_us, wait_us;   /* the pan ioctl's time, inside work_us, and the wait for the refresh after it */
    unsigned gap_hist[5]; /* a motion's frames by the time since the one before: 1, 2, 3, 4 to 6 refreshes, more */
    unsigned gaps_paused; /* frames after a motion that had ended by its own steps (ui.c account): no gap counted */
    uint64_t gap_max_us;  /* the longest gap counted as refreshes missed, and the UI_SINCE_* flags of its wait */
    unsigned gap_max_flags;
    unsigned start_late; /* gaps of a refresh and a half or more in the first turns after the start: not a motion's */
    /* from a wheel's or a finger's input to the end of the pan of the first frame shown after it (its first refresh
     * on the panel): under 17, 33, 50, 67, 100 ms, more; how many, their sum and the longest */
    unsigned lat_hist[6], lat_n;
    uint64_t lat_us, lat_max_us;
    unsigned fb_checks, fb_overlaps; /* frames whose page was read back before the turn, and those it said is shown */
    /* --lcd-site: DC_LAY0_SITE readings (two a turn), those outside both pages, and the turns that wrote into the page
     * it was read from */
    unsigned lcd_site_reads, lcd_site_outside, lcd_site_into;
};
/* The frame log (--frame-log N): the last N frames shown, each its time since the one before, the scroll of the list
 * it drew (in 16ths of a pixel; INT32_MIN, none) and FRAME_* flags, for a device read of judder and tearing */
struct ui_frame_rec {
    uint32_t dt_us;
    int32_t scroll16;
    uint32_t flags;
    uint32_t work_us;      /* from the frame's start to the end of its pan (ui.c account) */
    uint32_t glyphs;       /* glyphs made for it (text.c) */
    uint32_t glyph_max_us; /* the slowest of them */
    uint32_t faults;       /* major page faults since the frame before (a mapped font's pages read from flash) */
    uint32_t pan_us;       /* its pan ioctl's time, the refresh wait included: work_us less this is the frame's own */
    uint32_t loop_us;      /* the loop's own work since the frame before: the watches' readers and the second's hook */
    uint32_t slow;         /* SLOW_*: the phase that took longest when the frame's own cost was over a refresh, else 0 */
    uint32_t minflt;       /* minor page faults since the frame before (what faults counts, major) */
};
/* The phases of a pass of the loop, for a slow frame's cause (the frame log's slow): the loop's own work before the frame
 * (loop_us), the inputs, the steps, the draw, and the swap (fb_present less its pan, which waits for the refresh) */
#define SLOW_LOOP 1
#define SLOW_INPUT 2
#define SLOW_STEP 3
#define SLOW_DRAW 4
#define SLOW_SWAP 5
extern int ui_stall_phase;       /* --stall PHASE MS: a host test's way to make that phase of every pass take ui_stall_us longer */
extern unsigned ui_stall_us;
void ui_stats_reset(void); /* the stats' counters, maxima, histograms and the frame log start again (SIGUSR2, the script's `stats reset`) */
#define FRAME_MOVING 1  /* the frame asked for the next */
#define FRAME_OVERLAP 2 /* the panel said the page this frame was turned onto was the one shown */
#define FRAME_DEFER 4   /* glyphs were left for the next frame */
#define FRAME_PAGE1 8   /* turned onto page 1 (else 0) */
#define FRAME_INPUT 16  /* input came in for it */
#define FRAME_SCANNED 32 /* its turn wrote into the page the display controller was reading (--lcd-site) */
#define FRAME_SECOND 64  /* the once-a-second hook (ui_on_second: the stats file) ran since the frame before */
extern struct ui_frame_rec *ui_frame_log;
extern unsigned ui_frame_log_n, ui_frame_log_at; /* the log's length and the next slot, oldest first from there */
extern double list_drawn_scroll;                 /* list.c: the scroll of the list drawn last (list_drawn: one was) */
extern int list_drawn;
#define UI_SINCE_REST 1   /* the loop waited at rest (nothing due, no motion asked for) */
#define UI_SINCE_EMPTY 2  /* a step drew nothing */
#define UI_SINCE_DEFER 4  /* the frame before left glyphs to be made */
#define UI_SINCE_SLIDE 8  /* the frame before was a slide's */
#define UI_SINCE_INPUT 16 /* input came in */
extern struct ui_stats ui_stats;
/* the last inputs the loop dispatched, oldest first from ui_input_log_at, for a device read of a gesture (the stats'
 * input_log): the kind (IN_*), the place, what took it ('s' a side key, 'n' the notice card, 'w' a loading wait, 'p' a pull, 'g' the top page) and the
 * top page's trace line after it */
#define UI_INPUT_LOG 24
struct ui_input_rec {
    unsigned char kind, by;
    short x, y;
    char page[64];
};
extern struct ui_input_rec ui_input_log[UI_INPUT_LOG];
extern unsigned ui_input_log_at;

/* ---- theme.c ---- */
#include "../patch/tokens.h"
extern int ui_light;         /* Light Mode */
uint32_t tok(int token);     /* the token's colour in the half in use */
/* the accent chosen: { selection, pressed, text on black, text on white, caption on it, light tone } */
extern const uint32_t *ui_accent;
int accent_set_value(int v); /* [IPOD] UI_ACCENT_KEY's value; 1 when the accent changed */
#define RGB_ACCENT (ui_accent[0])
#define RGB_ACCENT_PRESSED (ui_accent[1])
#define RGB_ACCENT_LIGHT (ui_accent[5]) /* the scheme's light tone: the payload's accent_tone(2) */
/* A size in em px as the design states it (docs/oled-design.md#type) to the line height text.c
 * takes: Inter's line is 1.21 em. */
#define TYPE(px) ((int)((px) * 1.21f + 0.5f))

/* ---- notice.c: Q2UI/1, toasts and questions from other programs (docs/ui-rewrite.md#notices) ---- */
extern const char *notice_socket; /* where it is served (/run/vamp/ui.sock; "" none) */
extern const char *notice_apps;   /* q2pkgd's apps file, "<id> <uid> <permissions>" a line: who asks */
extern const char *notice_card;   /* the card the apps' folders (.<id>/q2app) are on */
extern void (*notice_said)(const char *line); /* a script's own lines' answers (notice_line) */
extern void (*notice_wake)(void);             /* light the dark screen for a question */
extern void (*notice_changed)(void);          /* a card or a toast came or went (the stats file written again) */
int notice_open(void);
void notice_close(void);
void notice_line(const char *line); /* a command as a connection's, its answers to notice_said (a script) */
int notice_event(const input_t *e); /* 1: the card took it */
void notice_step(void);
void notice_draw(rect_t r);         /* over the page and the status row */
void notice_toast(const char *text); /* q2ui's own toast, queued as a connection's */
void notice_toast_glyph(const char *glyph, const char *text); /* the same, an icon() before its words */
int notice_ask_local(const char *title, const char *body, const char *const *choices, int n, int initial, int danger,
                     void (*done)(int n)); /* q2ui's own question: done told the choice from 1, 0 none, -1 withdrawn; -1 full */
/* the same with no asker's name above the title (General's Restart and Shut Down, as today's cards have none) */
int notice_ask_unnamed(const char *title, const char *body, const char *const *choices, int n, int initial, int danger,
                       void (*done)(int n));
/* the same with a switch row labelled toggle above the answers (Delete Song's "Also delete source file"), on as it
 * opens; Centre on it turns it, and done is told the answer and the switch's state then */
int notice_ask_switch(const char *title, const char *body, const char *const *choices, int n, int initial, int danger,
                      const char *toggle, int on, void (*done)(int n, int on));
/* one that counts its timeout down (Guest Play's): from as the card names who asks ("" no one), a code shown large
 * (0 none), secs counted on the row of answer timed (from 0), the asker's for done's 0; opens on the first answer.
 * Its serial, -1 full */
int notice_ask_timed(const char *from, const char *title, const char *body, const char *code, int secs, int timed,
                     const char *const *choices, int n, void (*done)(int n));
void notice_withdraw_local(int serial); /* that question taken back: off the card, its done told -1 */
int notice_up(void);                /* a question is on the card */
int notice_trace(char *out, size_t room); /* "notice card=ID lit=N level=X toast=on|leaving|- waiting=N"; 0 with none up */
void notice_stats(char *out, size_t room); /* the stats file's "card", "card_from", "toast", "toasts_waiting", "toast_text", "toast_glyph" */
/* ---- status.c: the status row, an overlay drawn over every page ---- */
void status_draw(rect_t r);
#define HOME_PANE_X 196   /* Home's art from here to the right edge, from the top (page_home.c) */
extern int home_split;      /* Home is laid out Split, its art pane beside the list (page_home.c) */
extern const char *home_order_file; /* demo's Edit Home order (--home-order) */
int status_over_ink(void); /* the ink Home's glyphs over the art took: 1 white, 2 black, 0 none yet */
void status_step(void);
rect_t status_rect(void);
void status_clock_fixed(const char *hhmm);
void status_clock_at(long epoch); /* a script's clock: the time at epoch, in demo's zone and form */
long status_time(void);           /* the time the clock reads */
const char *status_clock(void);   /* the clock as the status row last drew it ("" before its first frame) */
/* where the battery, Wi-Fi's state and its signal are read (a test's are its own files) */
extern const char *status_power, *status_wifi, *status_wireless, *status_told;
void status_told_changed(void); /* demo's file of the states only it knows changed (now.c's watch) */
const char *status_told_text(void); /* those states' text, the file's or on Vamp OS the services' */
int status_told_value(const char *key, char *out, size_t room); /* demo's word on key; 0 when it said nothing */
int status_wifi_bars(void); /* the link as the row draws it: 0 not joined, 1 to 3 its fan's lit parts, 4 joined with no internet */

/* ---- list.c: the list every menu is ---- */
enum {
    ROW_CHEVRON = 1 << 0, /* opens a page */
    ROW_SWITCH = 1 << 1,  /* an on/off setting; ROW_ON its state */
    ROW_ON = 1 << 2,
    ROW_GREY = 1 << 3,    /* disabled: tertiary ink, and the wheel passes over it */
    ROW_PLAYING = 1 << 4, /* the playing song: accent title, level bars at the right */
    ROW_ACCENT = 1 << 5,  /* an action row in the accent (Shuffle) */
    ROW_CHECK = 1 << 6,   /* a picker's current choice */
    ROW_HEADER = 1 << 7,  /* a section header: small tertiary text, never selected */
    ROW_SLIDER = 1 << 8,  /* a level set in its row (docs/oled-design.md#inline-sliders): level, value */
    /* a row editor's (docs/oled-design.md#edit-library): */
    ROW_DIM = 1 << 9,     /* its words in Text Tertiary, still selectable (a hidden row) */
    ROW_CIRCLE = 1 << 10, /* a check circle leading it, filled with a check with ROW_ON, else a ring */
    ROW_LOCK = 1 << 11,   /* ... a locked one, a padlock in it: always shown */
    ROW_GRIP = 1 << 12,   /* a grip in the chevron's place */
    ROW_SOFT = 1 << 13,   /* its marks in Text Secondary, not Primary (a menu's symbols) */
    ROW_NOTE = 1 << 14,   /* a note: Text Tertiary in 13 px, on two lines at a newline or when one is too short, never selected */
    /* a destructive row (Forget This Device): its words in Negative; selected, on the danger card's gray platter (Off,
     * DANGER_SEL_L in Light) in Text Primary, so red never fills a row and the accent never marks danger
     * (docs/oled-design.md#confirmation-card, #bluetooth) */
    ROW_DANGER = 1 << 15,
    ROW_STILL = 1 << 16, /* drawn as its other flags say, never selected (Up Next's playing song) */
    /* a heading (its title as ROW_HEADER's) whose value is a pill at its right, the row's one wheel stop: selected, the
     * platter becomes the pill and nothing else of the row is lit (Up Next's Playing Next and its Clear, patch/upnext.c
     * UN_PILL_*) */
    ROW_PILL = 1 << 17,
    /* with ROW_SLIDER: a range about a middle (Balance), its track a 12 px mark at the centre and no fill, as
     * patch/inline_slider.c track draws it; level still places the knob */
    ROW_CENTRE = 1 << 18,
    /* with a value: the chevron too, the value VALUE_CHEVRON_GAP before it (a setting that opens a page of its own:
     * Storage's Downloads and Stream Cache, patch/storage.c st_value) */
    ROW_OPENS = 1 << 19,
    /* Up Next's (patch/upnext.c upnext_paint): a Playing Next song's bump arrow at the right column, Text Tertiary and
     * white on the selection, the title ending clear of it; and the accent edge a bumped row shows a moment */
    ROW_BUMP = 1 << 20,
    ROW_EDGE = 1 << 21,
};
#define DANGER_SEL_L 0xe5e5ea /* the danger platter in Light (Dark's is Off, RGB_OFF) */
typedef struct {
    const char *title;
    const char *detail;    /* inline after the title, smaller and muted (a song's artist) */
    const char *value;     /* at the right column (a setting's value, a playlist song's artist) */
    const char *length;    /* a song's length, small at the right column, the playing song's bars before it (Song Length) */
    const char *sub;       /* the second line of a two-line row */
    const char *caption;   /* said under the title only while the row is selected, the row growing to hold it */
    const char *lead;      /* small text in the leading column (a track number) */
    const image_t *icon;   /* a 20 px glyph leading the row, inked as the text */
    const image_t *art;    /* leading art of a two-line row */
    int stars;             /* a two-line row's rating: five RATE_PX glyphs leading its second line, filled to this
                            * many (oled_rate_on, the rest oled_rate_off), inked as the title; 0 none (list.c) */
    unsigned flags;
    float level;           /* ROW_SLIDER: its fill, 0 to 1 */
    /* 20 px glyphs at the right column, from it leftwards (a network's signal, then its lock), by the
     * theme's dark-half names ("wifi_3", "lock": oled_<name>_d.png), inked as a value is */
    const char *marks[3];
    /* a legend dot leading the row, 10 px at the text column, in this colour (0xffRRGGBB; 0 none) off the platter and
     * on it alike, the title after it at DOT_TEXT_X (Storage's rows, patch/storage.c st_dot) */
    uint32_t dot;
    /* a glyph leading the row at its own size from the text column, tinted mark_rgb (0xRRGGBB), white on the platter;
     * the title at the glyph's column (Storage's downloads, patch/storage.c storage_paint) */
    const image_t *mark;
    uint32_t mark_rgb;
} ui_row;
typedef struct ui_source {
    int (*count)(void *ctx);
    void (*row)(void *ctx, int i, ui_row *out); /* strings stay valid until the next call */
    void (*chosen)(void *ctx, int i);           /* Centre */
    void (*held)(void *ctx, int i);             /* Centre held; 0: nothing */
    void (*focus)(void *ctx, int i);            /* the selection came to row i; 0: nothing */
    /* A grabbed ROW_SLIDER row turned: steps up (+, clockwise) or down (-), more a tick on a fast spin. The
     * source sets its level and calls list_rows_changed. */
    void (*adjust)(void *ctx, int i, int steps);
    /* Row i's song, its id as demo's now file names it (ui_now.id), else 0; given, the playing song's row is
     * marked (ROW_PLAYING) and Centre on it opens Now Playing, the song playing on */
    int (*song)(void *ctx, int i);
    /* The library read again (ui_page.relib, list.c's list page): key, before the swap, row i's key that outlives it
     * (0: song's id); relib, after it, the rows made again from what the source holds; find, the row now holding
     * a key (0: the row whose key is it, asked of each). A source with neither song nor key keeps its selection. */
    int (*key)(void *ctx, int i);
    void (*relib)(void *ctx);
    int (*find)(void *ctx, int key);
    void *ctx;
    const char *name; /* the page's name in a route; 0: not kept */
    int pinned; /* rows at the top that stay put while the rest scroll under them (Songs' Shuffle) */
    int row_h;  /* 32, or 52 for two-line rows; 0 is 32 */
    int letters; /* 1: sorted by title, so a fast spin jumps by letter */
    rect_t box; /* where the list lives; w 0 is the whole screen under the status row */
    int fade_to; /* where the rows past the list's end have faded into the ground; 0: the screen's foot's (y 311).
                    Given, a list that starts lower than a list page's runs on to the screen's foot (Home's eighth row) */
    int bare;    /* 1: no ground and no fades of its own, over what the page has drawn (a menu sheet's material) */
} ui_source;
typedef struct ui_list ui_list;
/* A picture a row was given (ui_row.art) may have changed or been freed: every list asks its rows
 * with art again before it draws them. Whoever owns the pictures calls it (ui/art.c). */
void list_pictures_changed(void);
int list_song_hold(int go); /* the top list's selection is a song's row with a hold: with go, held (list.c) */
void list_rows_changed(void); /* any row's words or marks may have changed: every row is asked again, a switch slides,
                                 and the rows are counted again */
void control_push(void);      /* Control Center (page_control.c), dropped from the top */
void control_pull(const input_t *e); /* ... or pulled down by a finger (ui_on_pull's) */
extern const ui_page page_control;
/* ---- config.c: the settings q2ui reads from demo's config.ini ---- */
extern const char *config_file;
extern const char *library_order_file; /* demo's Edit Library order (ui/page_library.c) */
extern int config_light_forced, config_motion_forced; /* --light, --reduce-motion */
int config_int(const char *section, const char *key, int def);
int config_text(const char *section, const char *key, char *out, size_t room); /* its text, trimmed; 1 there */
void config_open(void);      /* read it, and again whenever it is written */
void config_read(void);
void config_light_now(void); /* Light Mode's Auto at this hour */
int config_light_setting(void);  /* [IPOD] LIGHT as the file has it: 0 Off, 1 On, 2 Auto */
int config_motion_setting(void); /* [IPOD] REDUCEMOTION: 1 on */
int config_night_setting(void);  /* [Q2POD] NIGHTSHIFT: 0 Off, 1 On, 2 Auto (from 19:00 to 7:00) */
int config_night_kelvin(void);   /* [Q2POD] NIGHTK, its temperature */
/* the song rows' options (docs/oled-design.md#song-rows), as patch/navigation.h numbers them */
enum { SONG_ARTIST_INLINE, SONG_ARTIST_SELECTED, SONG_ARTIST_RIGHT, SONG_ARTIST_OFF };
enum { SONG_LENGTH_ALBUMS, SONG_LENGTH_ALL, SONG_LENGTH_OFF };
int config_song_artist(void); /* [IPOD] SONGARTIST */
int config_song_length(void); /* [IPOD] SONGLENGTH */
/* Wheel Sensitivity's range and step (patch/playback.h WHEEL_PCT_MIN, patch/crossfade.c's slider steps) */
enum { WHEEL_PCT_MIN = 10, WHEEL_PCT_MAX = 200, WHEEL_PCT_STEP = 10, WHEEL_PCT_DEFAULT = 50 };
int config_wheel_pct(void); /* [Q2POD] WHEELSENSITIVITY: WHEEL_PCT_MIN to _MAX in tens, else WHEEL_PCT_DEFAULT */
int config_np_total(void);  /* [IPOD] NPTIME 1: Now Playing's right-hand time is the length, not the time left */
int config_battery_pct(void); /* [IPOD] BATTERY 1: the status row's battery is its percentage, not the slim battery */
int config_smart_awake(void); /* [IPOD] KEEPLIT: Smart Awake, on unless 0 */
int config_cf_position(void); /* [Q2POD] CFPOSITION 1: Cover Flow's Position Bar */
void awake_step(void);        /* Smart Awake's `awake` to Q2SYS/1, once a second while it holds (awake.c) */
void controls_push(void);     /* Settings > Controls (page_controls.c) */
void buttons_lock_push(void); /* ... and its Buttons Lock */
void fb_warm(int kelvin);        /* Night Shift's warming of every pixel turned to the panel; 0 off (fb.c) */
void display_push(void);         /* Settings > Display (page_display.c) */
void light_time_push(void);      /* ... and its Screen Off Time, on Vamp OS */
/* ---- page_battery.c: Settings > Battery on Vamp OS, its Standby page and Battery History ---- */
void battery_push(void);
void standby_push(void);
void battery_history_push(void);
void battery_history_row(const char *line);   /* a `row at=S level=P` of `battery history`'s answer (api.c) */
void battery_history_done(int ok);            /* its closing ok (1) or err (0) */
void battery_history_event(const char *line); /* a watch's `history at=S level=P rows=N` */
void battery_carmode(int left);               /* a watch's `carmode off left=N`, or -1 its `carmode cancelled` */
void playback_push(void);        /* Settings > Playback (page_playback.c) */
void play_mode_push(void);       /* ... its Play Mode and Memory Playback pages, on Vamp OS */
void eq_push(void);              /* ... its EQ, on Vamp OS once Q2PLAY/1's `eq state` answers (page_eq.c) */
int eq_open(const char *name);   /* ... an EQ page by its name, over the state last read: 1 opened */
int eq_on_tabs(void);            /* ... it is on top, the wheel on its tabs (Previous and Next its) */
void memory_play_push(void);
void replay_gain_push(void);     /* ... its ReplayGain, Digital Filters and DSD Output pages, on Vamp OS */
void filters_push(void);
void dsd_output_push(void);
void general_push(void);         /* Settings > General and its About (page_general.c) */
void about_push(void);           /* General > About (page_general.c) */
void general_about(const char *line); /* Q2SYS/1 `about`'s answer, its values (api.c) */
void datetime_push(void);        /* General > Date & Time on Vamp OS (page_datetime.c) */
void timezone_push(void);        /* ... and its Time Zone page */
void reset_push(void);           /* General > Reset Settings on Vamp OS (page_reset.c) */
void sleep_push(void);           /* the Sleep Timer on Vamp OS (page_sleep.c) */
void sleep_row(void);            /* ... as Playback's and Battery's row opens it: the toast without `sleep` in caps */
void sleep_answered(const char *line); /* ... Q2SYS/1's ok or err to its `sleep SECONDS` or `sleep off` (api.c) */
void sleep_changed(void);        /* ... Q2SYS/1 said the time left again (an answer to `sleep`, a watch's event) */
long api_sys_sleep_left(void);   /* the Sleep Timer's seconds left as Q2SYS/1 last said it: 0 none, -1 not said */
const char *api_sys_usb(void); /* Q2SYS/1's USB mode as last said: adb (none said), storage, dac or car */
void usb_push(void);             /* General > USB on Vamp OS, also Control Center's USB stop (page_usb.c) */
void network_push(void);         /* General > Network on Vamp OS (page_network.c) */
void carremote_push(void);       /* Settings > Car Remote on Vamp OS, also Control Center's Car held (page_carremote.c) */
int carremote_phone_push(int k); /* ... its k-th phone's page over it: 1, or 0 with no such phone */
int carremote_pair_push(void);   /* ... its Pair a Phone */
extern const char *car_file;     /* q2gate's Car Remote file, /tmp/q2ui.car (--car) */
void localsend_push(void);       /* ... and its LocalSend page, q2sendd up while it is open */
void streaming_push(void);       /* Settings > Streaming on Vamp OS: the card apps and Configuration (page_stream.c) */
void stream_config_push(void);   /* ... and its Configuration: Download Ahead, Show in Streaming */
/* a card app's name (its q2app's name=, else the id) for a valid id (a-z, 0-9 and -, 27 bytes at most): 1, else 0 */
int card_app_name(const char *id, char *out, size_t room);
/* whether card app id serves pages q2ui draws (an API 0 app with a run script, hidden or not, or an API 1 app of
 * kind=browse): 1, 0 one that serves none (an API 1 service), -1 not on the card; its name into name */
int card_app_page(const char *id, char *name, size_t room);
void stream_started(const char *id, const char *answer); /* Q2PKG/1's answer to `start ID` ("" none came): its toast */
void offline_told(const char *line); /* Q2LIB/1's watch `offline id=... state=...`: its toast (page_upnext.c) */
void streaming_stopped(const char *answer); /* Q2PKG/1's answer to `streaming stop`: `ok N` toasts "Streaming stopped" */
void reset_answered(const char *line); /* ... Q2SYS/1's ok or err to its `reset` (api.c) */
int settings_route(const char *name); /* a page of Settings' by its route name (page_settings.c); 0 none */
void wifi_push(void);            /* Settings > Wi-Fi (page_wifi.c) */
extern const char *wifi_networks_file; /* demo's list of the networks for it (--networks) */
void wifi_networks_changed(void);      /* ... which has changed (now.c's watch) */
void wifi_net_line(char kind, const char *line);   /* Q2NET/1's: 's' a status line ("" gone), 'a' a scan's ap, 'n' a saved network,
                                                    * 'j' a watch's join failed */
void wifi_net_answer(char kind, const char *line); /* ... an ok or err, answering 'a' scan, 'n' networks or 'o' another */
extern const char *bt_devices_file;    /* demo's list of the Bluetooth devices (--bt-devices) */
extern const char *bt_limits_file;     /* today's per-device Volume Limits and Curves (--bt-limits) */
void bt_devices_changed(void);
void bluetooth_push(void);       /* Settings > Bluetooth (page_bluetooth.c) */
extern const char *general_card; /* the card: About's figures, the Library's Podcasts and Audiobooks folders; --card */
ui_list *list_new(const ui_source *src);
void list_free(ui_list *l);
void list_event(ui_list *l, const input_t *e);
void list_step(ui_list *l);
void list_draw(ui_list *l, rect_t r);
void list_changed(ui_list *l); /* the source's rows changed: lay out again, keep the selection in range */
void list_reload(ui_list *l);  /* rows changed in place (a switch, a value): read again, the switch slides */
void list_select(ui_list *l, int i, int animate);
int list_selected(const ui_list *l);
void list_unlit(ui_list *l, int on); /* 1: its bar not drawn, the page's wheel on something else (Search's tabs) */
int list_grabbed(const ui_list *l); /* the ROW_SLIDER row Centre grabbed, the wheel's until set down; -1 none */
int list_set_down(ui_list *l);      /* the grabbed row set down: 1 when one was */
/* A row editor's: the selected row lifted onto a raised card (its words in Inter Medium, in Text Primary), or put
 * down; and the source's row `from` moved to `to`, the selection going with it and the rows it passed sliding aside
 * (docs/oled-design.md#edit-library) */
void list_lift(ui_list *l, int on);
int list_lifted(const ui_list *l);
void list_moved_row(ui_list *l, int from, int to);
float list_scroll(const ui_list *l); /* px scrolled, for a test */
extern int list_motion; /* 0: every move is at its end at once (a bench, Reduce Motion) */
/* 1 (--wheel-scroll follow, the default): while the wheel turns, the rows go on between ticks at the finger's speed;
 * 0 (tick): they glide a tick's rows on at each tick (list.c follow) */
extern int list_wheel_follow;
/* a finger on a list (list.c list_touch): --touch-slop N, the px before it drags (10); --touch-catchup on, the rows
 * closing the slop's gap so they sit under it (off); --edge-give F, the share of it they follow past an end (0.35) */
extern int list_touch_slop, list_touch_catchup;
extern float list_edge_give;
extern int list_living, list_living_fps; /* the living row: drawn; its frames a second at rest (list.c) */
/* A page that is one list and nothing else. */
extern const ui_page list_page;
ui_list *list_page_list(void *st);
/* the list last stepped, as "sel=N scroll=PX bar=PX lean=PX press=S knob=SHARE grab=N az=L azin=PX cap=PX slide=PX":
 * a script's trace (az: the A-Z index's lit letter, 0 '#', 1 to 26, -1 hidden; cap: how far the selected row has grown to
 * its caption; slide: how far the rows a moved row passed are still from their places, together) */
int list_trace(char *out, size_t room);
int list_rows_dump(const char *path); /* the top list's rows as text, a line each (a script's rows FILE) */
int list_captions_dump(const char *path); /* ... their captions, a line each, empty for none (captions FILE) */
int list_subs_dump(const char *path);     /* ... their second lines, a line each, empty for none (subs FILE) */
/* ... and those in sight as laid out, a line each: the row, then where its title, detail and length begin and end,
 * where the playing song's bars end (0 for a part it has not) and the length shown, tab-separated (a script's
 * layout FILE) */
int list_layout_dump(const char *path);
int list_last_selected(void); /* that list's selection; -1 with none */

/* ---- lib.c: the library, read from stock's database and the server catalogue ---- */
int lib_open(const char *db, const char *catalogue, int limit);
int lib_songs(void);
const char *lib_title(int i);
const char *lib_artist(int i);
const int *lib_ids(void); /* each song's row id in its table, in the list's order */
const char *lib_album(int i);
int lib_track(int i);
/* a song's length in seconds (a CUE track's, a server row's, or its file's in demo's durations cache), -1 unknown;
 * and as Now Playing writes it ("3:45", "1:02:05"), empty when unknown */
int lib_seconds(int i);
const int *lib_recent(void); /* every song as numbers for lib_title, the newest added first (Recently Added) */
const char *lib_length(int i, char *out, size_t room);
extern const char *lib_durations_file; /* demo's durations cache (--durations) */
enum { LIB_ARTIST, LIB_ALBUM, LIB_GENRE, LIB_KINDS };
int lib_groups(int kind);                             /* how many artists, albums or genres */
const char *lib_group_name(int kind, int g);
const char *lib_group_artist(int g);                  /* an album's artist (its first song's) */
const int *lib_group_songs(int kind, int g, int *n);  /* the group's songs, as numbers for lib_title */
int lib_group_of(int kind, int song);                 /* the group a song is in, -1 with none */
int lib_group_first(int kind, int g);   /* a group's key that outlives a reload: its first song's id (0 none) */
int lib_group_by_first(int kind, int id); /* ... the group that key names now, -1 when the song is gone */
/* Read the library again (Q2LIB/1's `changed library`, ui/api.c): on a thread of its own, swapped in between two
 * frames, the pages finding their songs and albums again (ui_relib); docs/ui-rewrite.md#reading-it-again */
void lib_reload(void);
void lib_reload_wait(unsigned ms); /* a script's wait for a read under way, and its swap */
unsigned lib_generation(void);     /* swaps made since the start: a page's numbers are this generation's */
void lib_reload_stats(unsigned *reloads, unsigned *load_ms, unsigned *swap_us);
int lib_song_of(int id); /* the song with row id id, as a number for lib_title; -1 when the library has none */
int lib_playlists(int *ids, char (*names)[64], int room); /* the playlists, On-The-Go (100) first while it has songs */
int lib_playlist_songs(int list, int *songs, int room);    /* a playlist's songs in its order, as numbers for lib_title */

/* ---- now.c: what plays ---- */
typedef struct {
    char title[160], artist[160], album[160];
    int playing, paused, pos_ms, len_s, volume, id; /* volume 0 to 100, -1 unknown */
    int shuffle, repeat, hearts; /* the modes (repeat: 0 off, 1 one, 2 all) and the song's stars, -1 unknown */
    int liked;                   /* its like, the heart: 1, 0, -1 none here (a stream) or unknown */
    int radio;                   /* a radio plays (the song's, or the Q2's own): shuffle and repeat are its */
    int wait, down; /* Q2PLAY/1's: the queue waits for an app's song not there yet; that app says its server is down */
    int stream;     /* Q2PLAY/1's now names a source (a URL, or pcm for the tuner): a held Previous or Next skips */
    /* Q2PLAY/1's loading row: the bytes of an app's song there and its whole size (0 and 0 while nothing loads, a total
     * of 0 not known), and reason, why the list's app cannot reach its server (http-N, no-answer, not-found or
     * unreachable; empty while it can) */
    int have, total;
    char reason[16];
    int ab_a, ab_b; /* A-B Repeat's points in seconds, -1 for one not set (Q2PLAY/1's ab_a, ab_b) */
    char speaker[64]; /* the AirPlay speaker playing (Q2PLAY/1's speaker=), "" with none */
    uint64_t read_us; /* when this was read: the position is that old */
} ui_now;
void now_open(void);              /* watch for changes; a change wakes the loop */
void now_read(void);
const ui_now *now_get(void);
unsigned now_seq(void);           /* moves when anything of it changed */
int now_pos_ms(void);              /* the playing position, ms, gone on by the clock since it was read */
int now_watched(void);            /* whether changes are being watched for (the stats file says) */
const image_t *now_cover(void);   /* the playing song's cover as last looked for, 0 with none: a draw's */
const image_t *now_cover_update(void); /* the same, looked for again (an open's or a step's: it may mark) */
/* ---- art.c: album covers for rows, Cover Flow's thumbnails on the card ---- */
#define ART_TRIES 4 /* the artists a row's album is looked for under */
unsigned art_key(const char *artist, const char *album); /* patch/coverflow.c tags_key */
/* the cover under the first of keys there (keys[0] names the ask), else the placeholder; one not
 * read yet is asked for, and the screen drawn again when it comes */
const image_t *art_cover(const unsigned *keys, int n);
/* Cover Flow's: the same at TEX_SIDE square, fitted whole, of ART_RING kept apart from the rows'; 0 while it is not
 * read, or there is none (draw the placeholder). song is the album's first song: on Vamp OS a cover the cache has none
 * of is made from its Q2LIB/1 `art` and written into the cache (-1: none made). */
#define TEX_SIDE 160
#define ART_RING 15 /* patch/coverflow.h CF_WIDE: the ring's covers either side of the centre and it */
const image_t *art_texture(const unsigned *keys, int n, int song);
const image_t *art_placeholder(void); /* the TEX_SIDE placeholder, the rows' plain card */
unsigned art_seq(void);               /* moves when a picture came in or one was let go: ask again */
extern unsigned art_made, art_kept;   /* covers made from Q2LIB/1, and of those the ones written into the cache */
extern const char *art_dir;
extern int art_sync; /* read in place, not by the worker: a script's, so its pictures repeat */
unsigned now_cover_seq(void);
extern const char *now_file, *now_cover_file;

/* ---- api.c: Vamp API 1's services, on Vamp OS (--api auto|demo) ---- */
extern const char *api_dir, *api_choice; /* the services' folder (/run/vamp); auto, demo or vamp */
extern int api_vamp;                     /* 1: the services are spoken to, 0: demo's pipe and files */
void api_open(void);
int api_field(const char *line, const char *key, char *out, size_t room); /* key=VALUE, percent-decoded; 0 absent */
int api_play_has(const char *word);                   /* Q2PLAY/1's caps name the word */
int api_play_send(const char *verb);                  /* a verb to Q2PLAY/1; 0 sent */
int api_play_list(const char *head, const int *ids, int n); /* play or queue and its N id lines; 0 sent */
int api_now_overlay(ui_now *n);                       /* Q2PLAY/1's now over the file's; 1 when it said one */
int api_play_live(void);                              /* connected to Q2PLAY/1 */
unsigned api_play_nows(void); /* moves with every now line Q2PLAY/1 sends, the same or not (Up Next lists again) */
int api_play_speed(void); /* the play speed Q2PLAY/1's `speed` last answered (0 normal to 3 2x), -1 none yet */
void api_wait(unsigned ms);                           /* a script's wait for every answer, up to ms */
void api_lib_wait(unsigned ms); /* ... and for Q2LIB/1's watch lines and the library's read again they ask (lib.c) */
int api_screen_dark(void);            /* Q2SYS/1's screen: 1 dark, 0 lit, -1 no word (off Vamp OS) */
int api_sys_send(const char *verb);   /* a command to Q2SYS/1 (`screen on`); 0 sent */
int api_sys_history(void);            /* `battery history` asked, its rows to page_battery.c; 0 asked */
int api_sys_has(const char *w);       /* the word w among Q2SYS/1's caps (a verb it serves) */
int api_screen(int on);               /* Q2SYS/1 `screen on` or `screen off`; 0 sent, -1 off Vamp OS */
const char *api_guest_status(void);   /* Q2GUEST/1's last status line, "" with none */
const char *api_bt_alias(char *out, size_t room); /* the Q2's own Bluetooth name (Q2BT/1 status alias=), "" unknown */
const char *api_bt_status(void);      /* Q2BT/1's last status line, "" with none */
int api_bt_send(const char *verb);    /* a command to Q2BT/1; 0 sent, its answer to bt_api_line */
int api_bt_has(const char *w);        /* the word w among Q2BT/1's caps (a verb it serves); 0 while not connected */
/* Q2BT/1's lines for Settings > Bluetooth (page_bluetooth.c): 's' a status line ("" the service gone), 'd' one of
 * `devices`' device lines, 'e' their end (ok or err), 'u' a watch's device line outside a `devices` answer, 'f' a
 * scan's found line, else an answer (ok or err) to a verb of that kind: 'p' pair, 'c' connect, 'x' disconnect,
 * 'g' forget, 'w' power, 'n' scan, 'a' alias, 'r' rename, 'y' relay, 'l' limit, 'v' curve (api.c bt_kind) */
void bt_api_line(char kind, const char *line);
int api_guest_send(const char *verb); /* a command to Q2GUEST/1; 0 sent */
const char *api_net_status(void);     /* Q2NET/1's last status line, "" with none */
int api_net_send(const char *verb);   /* a command to Q2NET/1; 0 sent */
int api_net_has(const char *w);       /* the word w among Q2NET/1's caps (a verb it serves) */
int api_net_ask(const char *verb, char *out, size_t room, unsigned ms); /* ... its ok or err waited for up to ms into out ("" none) */
void api_pct(const char *s, char *out, size_t room); /* free text percent-encoded as the services take it */
const char *api_radio_status(void);   /* Q2RADIO/1's last status line, "" with none */
int api_radio_send(const char *verb); /* a command to Q2RADIO/1; 0 sent */
int api_pkg_start(const char *id);    /* Q2PKG/1 `start ID`, its answer to stream_started; 0 sent */
int api_pkg_wake(const char *id);     /* Q2PKG/1 `start ID` for Storage, its answer unheard (today's addon_wake); 0 sent */
int api_pkg_stop(const char *id);     /* Q2PKG/1 `stop ID` (its answer to app_stopped); 0 sent */
int api_pkg_streaming_stop(void);     /* Q2PKG/1 `streaming stop` (its answer to streaming_stopped); 0 sent */
int api_play_url(void);               /* Q2PLAY/1's now: a source=url queue playing or paused */
int api_pkg_front(const char *id);    /* Q2PKG/1 `front ID` (its answer to app_fronted) or `front -`; 0 sent */
void api_pkg_poll(void);              /* Q2PKG/1's lines taken, or it connected if it is not (once a second) */
int api_pkg_has(const char *w);       /* the word w among Q2PKG/1's caps */
int api_told(char *out, size_t room); /* the status row's states from Q2SYS/1, Q2BT/1 and Q2NET/1 as /tmp/q2ui.status has them; 0 off Vamp OS */

/* ---- lyrics.c: a song's lyrics, Q2LIB/1's `lyrics ID`, and LRCLIB's fetched by `lyrics fetch` ---- */
enum { LYR_NONE, LYR_ASKING, LYR_PLAIN, LYR_LINE, LYR_WORD };
#define LIB_SERVER_ID 0x40000000 /* a server song's id is this or more, a card song's below (docs/platform/library.md) */
#define LYRICS_ANSWER_MAX (512u * 1024u) /* q2libd reads 64 KB of text at most; percent-encoded, three times that */
typedef struct {
    int ms;      /* the word's start */
    unsigned at; /* its first byte in the line's text */
} lyr_mark;
typedef struct {
    int at;              /* the line's start, ms; -1 untimed */
    unsigned text, len;  /* its text in lyrics_t.text, well-formed UTF-8 */
    unsigned mark, marks; /* its word marks in lyrics_t.mark */
} lyr_line;
typedef struct {
    int kind, id, n, marks;
    lyr_line *line;
    lyr_mark *mark;
    char *text;
    size_t text_len;
} lyrics_t;
const lyrics_t *lyrics_for(int id); /* song id's lyrics, asked when another song's are held; LYR_ASKING until they come */
unsigned lyrics_seq(void);          /* moves when what lyrics_for holds changes */
const lyrics_t *lyrics_held(void);  /* what lyrics_for holds, asking for nothing */
void lyrics_wait(unsigned ms);      /* a script's wait for the answer asked for and each fetch's outcome, up to ms */
void lyrics_fetch(int id);          /* Get Lyrics: card song id's from LRCLIB, the outcome a toast */
void lyrics_fetch_album(const char *album); /* Get Album Lyrics: every card song's of the album, summed up in a toast */
int lyrics_fetching(void);          /* the fetches whose outcome has not come */
int lyrics_line_at(const lyrics_t *l, int ms);

/* ---- libask.c: short asks of Q2LIB/1, each on a connection of its own, read as the lines come ---- */
/* a reader of an ask's answer: each line after the hello's (0 once when the connection failed or ended first); 1 when
 * the answer is whole, which closes the connection */
typedef int (*lib_reader)(void *ctx, const char *line);
int lib_ask(const char *cmd, lib_reader read, void *ctx); /* cmd's lines sent; 0 asked, -1 not (the reader not told) */
int lib_asking(void);                                     /* asks whose answers have not ended */
void lib_ask_wait(unsigned ms);                           /* a script's wait for them (main.c's `api`) */
int lib_has(const char *w);                               /* the word w among Q2LIB/1's caps */
int play_ask(const char *cmd, lib_reader read, void *ctx); /* the same of Q2PLAY/1 on a connection of its own */
void mostplayed_push(void); /* the Library's Most Played on Vamp OS (page_mostplayed.c) */
void ratings_push(void);    /* the Library's Ratings on Vamp OS (page_ratings.c) */
void upnext_push(void);     /* Now Playing More's Queue on Vamp OS: Up Next (page_upnext.c) */
int upnext_hold(int go);    /* Play/Pause held there: 1 when it bumps the selected row (with go, sent) */
/* ---- q2lists.c: the Q2's own playlists (stock's database.db) through Q2LIB/1 ---- */
#define Q2LISTS_MAX 100 /* q2=0 to 99 */
int q2lists_ask(void (*done)(int ok)); /* `playlists` asked; done told once its answer ends (1 its ok); 0 asked */
int q2lists_count(void);               /* the Q2's playlists the last answer listed, by name */
int q2lists_num(int i);                /* the i-th's number, q2=N */
const char *q2lists_name(int i);
int q2lists_add(int i, int id); /* song id added to the i-th, or a new one (i -1); the outcome a toast; 0 asked */

/* ---- player.c: the player, through demo while demo owns it ---- */
/* the list, starting at its song `at`; kind and name say where it came from, for Up Next's "From NAME" (Q2PLAY/1's
 * from=KIND:NAME: kind 1 to 15 letters a-z, name free text; kind 0 names nothing); 0 sent */
int player_play(const int *ids, int n, int at, int shuffle, const char *kind, const char *name);
int player_send(const char *verb);                           /* toggle, next, previous, ...; 0 sent */
int player_enqueue(const int *ids, int n, int next);           /* the songs added as Play Next (1) or Play Last (0); 0 sent */
extern const char *player_queue, *player_list;               /* the FIFO and the list file (a test's are its own) */
int player_set(const char *name, int value); /* a setting of demo's, down q2ui's own pipe; 0 sent */
int player_set_word(const char *name, const char *word); /* "set NAME WORD" ("set NAME" for ""); 0 sent */
void player_click(int button);               /* demo's key click for a tick (0) or a press (1), down the same pipe */
int player_line(const char *verb, const char *arg); /* "scan", "join" a network, "btscan", "btlink" a MAC...: the same pipe; 0 sent,
                                                    * -1 not (a line too long toasts "Too long to send") */
/* the Q2 playlist (q2=N) q2ui last started the queue from, -1 another list: Delete Song's q2=N (page_now.c) */
extern int player_q2list;
extern int player_ctl;                       /* that pipe's write end (--ctl FD), or -1 */

/* ---- sidekeys.c: Play/Pause, Previous and Next, q2ui's on Vamp OS (api_vamp), demo's otherwise ---- */
int side_takes(int key);              /* key is a side key q2ui acts on now (not demo's, nor the top page's own) */
int side_event(const input_t *e);     /* 1: e was a side key's, taken (ui_frame, before the page) */
void side_step(void);                 /* a held Previous or Next: its scan at the hold and again while held */
int wake_any(void);                   /* Wake: Any Button ([Q2POD] WAKEDOUBLE 0): a dark press lights the screen */
int side_dark_keep(input_t *in, int n); /* in kept to the side keys' events q2ui acts on dark; their count */
extern void (*side_said)(const char *what); /* "down KEY" at a press taken, "sent VERB" (a script's trace) */

/* ---- lockcard.c: Buttons Lock's card on Vamp OS (api_vamp), the payload's keylock.c; demo's own otherwise ---- */
int lock_input(input_t *in, int n, int dark); /* in less what the lock takes (dark is the screen's); their count */
void lock_lit(void);                  /* after the loop's frame: the card's `screen on`, once it is drawn */
void lock_step(void);                 /* the card's end at its time, `screen off` */
void lock_draw(rect_t r);             /* the dim and the card, over the page, its status row and a notice */
void lock_stats(char *out, size_t room); /* the stats file's "lock_card", "lock_shows", "lock_ends", "lock_wakes", times */
extern void (*lock_changed)(void);    /* the card came, went or was armed again (the stats file written again) */

/* ---- page_edit.c: a list's own order and choice of rows (demo's Edit Library file), and its editor ---- */
#define ORDER_MAX 64 /* the file's bytes, its letters and marks and a NUL: patch/library_edit.c LR_MAX */
enum { EDIT_SHOWN, EDIT_HIDDEN, EDIT_LOCKED }; /* a row's own rule until the user shows or hides it */
typedef struct {
    char letter; /* its letter in the file, by its place in the list's default order */
    const char *title;
    int rule;
} edit_row;
/* The order in the file saved (its bytes, NUL-ended) against the default def: out the rows' letters (ORDER_MAX), marks
 * each row's '+', '-' or 0 by its place in def (ORDER_MAX; may be 0); returns out's length. order_read reads file. */
int order_resolve(const char *def, const char *saved, char *out, char *marks);
int order_read(const char *file, const char *def, char *out, char *marks);
int order_shows(int mark, int rule); /* whether a row with that mark and rule shows */
/* The editor over rows, those of def's a page has: its order saved to file as it changes; done is called as it closes */
void edit_push(const char *def, const char *file, const edit_row *rows, int n, void (*done)(void));

/* ---- pages ---- */
void songs_push(void);
void song_menu(int song); /* a song's hold menu (page_library.c), song a number for lib_title */
void group_songs_push(int kind, int group); /* an artist's, album's or genre's songs, as the Library opens them */
/* ---- page_menu.c: a menu sheet over the page (docs/oled-design.md#menus) ---- */
typedef struct {
    const char *title;
    const char *icon; /* the theme's menu symbol (tools/art.py MENU_ICONS) as icon() names it: "menu_queue" */
} menu_row;
typedef struct {
    const char *name, *line; /* the header: the item's name, and the line under it (0: no header) */
    const image_t *cover;    /* its cover, 0 for the plain tile */
    const menu_row *rows;
    int n;
    void (*picked)(void *ctx, int i); /* Centre on row i, once the sheet has gone and the page is on top again */
    void *ctx;
    /* given, row i as the list draws it after the sheet's own words (a setting's value, a picker's check); it reads no
     * file */
    void (*rowed)(void *ctx, int i, ui_row *out);
    int sel; /* the row it opens on */
} menu_t;
void menu_push(const menu_t *m); /* the strings and rows must outlive the sheet */
void library_push(void);
int library_route(const char *name); /* open the Library's page of that route name; 1 when it was one */
extern const ui_page page_home, page_now, page_lyrics, page_about;
void home_guest_changed(void); /* a guest came or went: Home's first row reads Guest Play while one plays */
/* ---- guest.c: Guest Play over Q2GUEST/1 (docs/platform/guest.md) ---- */
extern const ui_page page_guest_np, page_guest_fail;
void guest_changed(const char *line);    /* the service's status line, "" when it went (ui/api.c) */
void guest_event(const char *line);      /* an "event what=W name=NAME" line */
void guest_trusted_line(const char *line); /* a line of `trusted`'s answer, its ok the end */
int guest_active(void);                  /* a guest plays or is paused */
void guest_np_push(void);                /* the guest's Now Playing in front */
const char *guest_field(const char *key, char *out, size_t room); /* the last status line's field, decoded; "" absent */
void guest_short(const char *name, char *out, size_t room); /* "Alex" for "Alex's Pixel": the owner's word for a guest */
#define GUEST_TRUSTED_MAX 16 /* the service keeps 16 at most (guest.md's `trusted`) */
typedef struct {
    char mac[40], name[64];
    int ask; /* Ask Before Playing */
} guest_trust_t;
int guest_trusted(const guest_trust_t **list); /* the Trusted Guests as `trusted` last listed them: how many */
/* ---- guest_set.c: Guest Play's settings, Let a Guest Connect, a Trusted Guest's page, Hotspot ---- */
void guest_set_changed(void);      /* a status line or the Trusted Guests came: the rows asked again, shown ones drawn */
const char *guest_set_value(void); /* the Bluetooth page's Guest Play row's value: Off, Ask or Trusted */
void guest_set_push(void);
void guest_connect_push(void);     /* Let a Guest Connect: sends open */
void guest_hotspot_push(void);
int guest_trust_push(int k);       /* Trusted Guest k's page; 0 when there is none */
void guest_name_edit(void);        /* Guest Play's Name in a text entry, over the settings' selected row */
/* Leave q2ui for a page of demo's it has not got (docs/ui-rewrite.md#cutover): demo opens the page
 * named, takes the screen, and starts q2ui again where it was when the page is left. */
void ui_demo_page(const char *name);
void settings_push(void);         /* Settings, its list (page_settings.c) */
extern const ui_page page_depth; /* the panel's colour depth test card */
extern const ui_page page_ring;  /* the wheel's raw reading, a test card (IN_RING) */
void gallery_push(void);         /* every kind of row, as a list to try them on */
extern const ui_page page_card;  /* a card of layers the wheel pushes */
void home_edit_push(void);       /* Edit Home, as Centre held on Home opens it (page_home.c) */
void library_edit_push(void);    /* Edit Library, as Centre held on Library opens it (page_library.c) */
int bluetooth_device_push(void); /* the first paired device's page (page_bluetooth.c); 0 when none is paired */
int bluetooth_curve_push(void);  /* that page's Volume Curve picker; 0 with no device's page */
/* ---- page_radio.c: Radio over Q2RADIO/1 (docs/platform/radio.md), Home's Radio row on Vamp OS ---- */
extern const ui_page page_radio;
void radio_push(void);
void radio_list_push(void); /* its stations list, over it */
/* a Q2RADIO/1 line (ui/api.c): 's' status ("" the service gone), 't' a station, 'v' stations' end, 'l' a list event,
 * 'k' seek's answer, 'z' place's */
void radio_said(char kind, const char *line);
int radio_owner(void); /* Radio as Now Playing: 1 its receiver holds the player, 2 paused, 0 none (Q2RADIO/1's status) */
int radio_freq(void);  /* the status line's needle, 10 kHz, -1 with none */
void now_push(void);   /* Now Playing's ways in: Radio's page while Radio owns it, else Now Playing */
/* ---- radio_pane.c: Home's art pane while Radio is Now Playing (docs/oled-design.md#homes-art-pane-while-radio-plays) ---- */
void radio_pane_enter(int in); /* the pane became Radio's: 1 sliding in over the cover, 0 there at once; -1 it went */
int radio_pane_moving(void);   /* 2 its way in, 1 its rings while Radio plays, 0 still */
void radio_pane_draw(rect_t part, rectf_t pane, const image_t *cover); /* part of it, the cover under its way in */

/* ---- entry.c: text entry, one page for every text typed (docs/ui-rewrite.md#text-entry) ---- */
#define ENTRY_MAX 64 /* bytes typed, at most (a WPA passphrase is 63) */
enum { ENTRY_GO, ENTRY_SAVE }; /* the return key's mark: an arrow right, or a check where a name or value is saved */
/* What is typed: a text of any kind; a name (a device's, a preset's, a playlist's: words, the keyboard may guess by
 * them); a password (dots, the character just typed shown a second, and nothing guessed or kept); a number (an EQ
 * band's Frequency or Q: digits and a point alone, the text selected as it opens so the first key typed replaces
 * it, as the payload's T9 "123" page, peq_ui.c numbers); Search's query, each change told to its results (.body). */
enum { ENTRY_TEXT, ENTRY_NAME, ENTRY_PASSWORD, ENTRY_NUMBER, ENTRY_SEARCH };
/* Search's form (entry_opts.body, docs/ipod.md#search): the text on a query line at the page's top and under it the
 * results, which their own code keeps (ui/page_search.c). The entry types the text and hands the wheel to the results:
 * a submit, a turn down off the query line or a finger on them; they hand it back with what their event returns. */
/* The results' room: while the keyboard shows (open), the box between the query line and the keyboard, which a tall
 * keyboard moves up and a ring keeps inside itself; while it is shut, the screen under the query line, where the
 * results put what they show only then (Search's tabs) and run to the screen's foot. */
typedef struct {
    int open;
    rect_t box;
} entry_room;
enum { ENTRY_KEEP, ENTRY_TO_FIELD, ENTRY_TO_KEYS }; /* the results keep the wheel; it goes to the query line; the keyboard opens */
typedef struct {
    const char *hint;                     /* the empty text's placeholder */
    void (*changed)(const char *text);    /* the text typed or erased */
    int (*enter)(int how);                /* the wheel offered (how: 0 a submit, 1 a turn down, 2 a finger): 1 taken */
    int (*event)(const input_t *e);       /* the results' while they have the wheel (and a finger on them): ENTRY_* */
    /* each frame, and the results drawn under the query line, in the room the entry gives them (entry_room) */
    void (*step)(const entry_room *room);
    void (*draw)(rect_t r, const entry_room *room);
    int (*trace)(char *out, size_t room); /* their part of the trace line, after the entry's */
    void (*close)(void);
} entry_body;
typedef struct {
    int mode;          /* ENTRY_TEXT, _NAME, _PASSWORD, _NUMBER or _SEARCH */
    const char *text; /* the text it opens with, the cursor after it (copied) */
    int max;           /* bytes at most; 0 or more than ENTRY_MAX: ENTRY_MAX */
    const char *label; /* its title: shown before the text in its row (a cell), or over its field; a password's field says "Password" */
    const char *note;  /* who sees the text, under it; 0 none */
    int ret;           /* ENTRY_GO or ENTRY_SAVE */
    int row_y, row_h;  /* the row it was opened from, on the screen (list_selected_y), typed in its place; row_h 0: a field of its own */
    /* committed (the keyboard's return key or Play/Pause): 0 takes it and closes the page, else what is wrong, shown
     * as a toast, the keyboard staying open */
    const char *(*done)(const char *text);
    void (*cancel)(void); /* the page closed with nothing committed (Return, Return held); 0: nobody to tell */
    const entry_body *body; /* ENTRY_SEARCH's form: the page is "search", done is not called, row_y and label unused */
} entry_opts;
void entry_open(const entry_opts *o); /* the entry opened over the page; the strings other than text must outlive it */
#define BT_NAME_CHARS 30            /* the most a Bluetooth or Guest Play name holds (patch/bt_name.c BT_NAME_MAX) */
const char *bt_name_refusal(const char *s); /* why not, as a toast says it (guest_set.c), 0 when it can be */
int bt_name_valid(const char *s); /* 1 to BT_NAME_CHARS printable ASCII, no " ' \\ `, no space first or last (guest_set.c) */
int entry_hold(void); /* Return held on any page: 1 when the hold is a text entry's (its card closes it), not Control Center's */
int entry_typing(void); /* the top page is a text entry's (Search's too) and its keyboard shows: its keys are the entry's */
/* ---- kb.c: which keyboard a text entry opens (ui/kb.h), by the Keyboard setting's number ---- */
enum { KB_KIND_QWERTY, KB_KIND_GROUPS, KB_KIND_RING, KB_KIND_STRIP, KB_KINDS };
#define KB_KIND_DEFAULT KB_KIND_QWERTY
int config_keyboard(void); /* [Q2POD] KEYBOARD: a KB_KIND_*, else KB_KIND_DEFAULT (config.c) */
int config_keysound(void); /* [Q2POD] KEYSOUND: a keyboard's keys sound (1, and when unset) or not (0) */
void config_keyboard_set(int kind); /* a choice made on the Keyboard page, at once, until the file is read again */
void config_keysound_set(int on);
void keyboard_push(void); /* Settings > General > Keyboard (page_keyboard.c) */
int kb_built(int kind);   /* q2ui has a keyboard of this KB_KIND_* (kb.c) */
int entry_key_sounds(void); /* a keyboard that sounds its own keys is typing: Centre's press makes no click of the toolkit's */
extern const char *api_gate_words; /* the file of q2gate's pipe words (api.c) */
int api_gate_ticks(void); /* on Vamp OS, q2gate says it takes "tick HZ MS" (the word tick in that file) */
void player_tick(int hz, int ms); /* a pitched tick asked of the pipe ("tick HZ MS", player.c) */
void entry_search_room(entry_room *room); /* the room Search's results will have as its entry opens, under the keyboard set now */
extern int ring_top; /* --ring-top N: the wheel's place (1 to 200) at twelve o'clock, for the Ring keyboard (kb_ring.c) */
extern const char *kb_trace_file; /* --kb-trace FILE: each touch a keyboard commits, appended; never a password's (kb_qwerty.c) */
int kb_force(const char *name); /* --keyboard NAME: that kind whatever the setting (auto: the setting's again); 0 when there is none of the name */
extern int kb_strip_thin; /* --strip-thin on: Search's letter strip leaves off the letters that cannot follow the text (kb_strip.c) */
/* ---- page_search.c: Search, q2ui's own on Vamp OS over Q2LIB/1's search, artists name= and albums name=
 * (docs/platform/library.md) ---- */
void search_push(void);
int search_song_hold(int go); /* Search's selection is a song result: with go, its hold menu opened (list_song_hold) */
/* a segmented control of n names in x, y, w, h, the open one raised, in the accent while lit (Search's tabs, EQ's) */
void segments_draw(int x, int y, int w, int h, const char *const *names, int n, int open, int lit);
void search_wait(unsigned ms); /* a script's wait for the answer asked for, up to ms */
int list_selected_y(const ui_list *l, int *h);
/* ---- page_coverflow.c: Cover Flow, q2ui's own on Vamp OS (docs/ui-rewrite.md#cover-flow-plan) ---- */
extern const ui_page page_coverflow;
void coverflow_push(void); /* the selected row's top on the screen where the bar rests; its height */
void coverflow_push_albums(const int *groups, int n); /* the shelf of those albums alone, in that order (Ratings' Albums) */
/* ---- page_folder.c: Folder view, q2ui's own on Vamp OS over Q2LIB/1's folder (docs/platform/library.md) ---- */
enum { FOLDER_CARD, FOLDER_PODCASTS, FOLDER_AUDIOBOOKS, FOLDER_M3U };
void folder_push(const char *path, int media); /* path's rows: a card folder's, Podcasts' or Audiobooks', or an M3U's songs */
void folders_home_push(void); /* Home's Folders: at Folder Root (Q2LIB/1's media kind=root) over the card's root, else the card's root */
/* ---- page_years.c: Library > Years, q2ui's own on Vamp OS over Q2LIB/1's decades (docs/platform/library.md) ---- */
void years_push(void);

/* ---- qr.c: a QR code of a text ---- */
#define QR_MAX 57 /* version 10's side, the largest made */
int qr_encode(const char *text, unsigned char out[QR_MAX][QR_MAX]); /* its side, out[y][x] 1 dark; 0 too long */

/* ---- q2spot.c: Q2SPOT/1, a card app's pages (docs/librespot.md; docs/ui-rewrite.md#card-app-pages) ---- */
#define Q2SPOT_REPLY_MAX (64u << 10) /* librespot.md: a reply at most 64 KiB, a request 8 KiB, 15 s */
#define Q2SPOT_REQ_MAX (8u << 10)
#define Q2SPOT_WAIT_MS 15000u
#define Q2SPOT_ROWS 50
typedef struct {
    const char *kind, *uri, *title, *sub, *context, *position;
} q2spot_row;
typedef struct {
    char *buf; /* the reply, cut in place: every field points into it (q2spot_send's: the receiver's, to free) */
    const char *id, *status, *message, *cursor;
    int n;
    q2spot_row row[Q2SPOT_ROWS];
} q2spot_reply;
extern const char *q2spot_dir; /* the browse sockets' folder (--app-socks; /tmp) */
/* buf's len bytes (and one more, which it writes) cut into out: 0, or -1 malformed (today's spot_reply's rules) */
int q2spot_parse(char *buf, size_t len, q2spot_reply *out);
int q2spot_put(char *tail, size_t room, const char *arg); /* "\t" and arg escaped onto tail; 0 (tail as it was) past room */
int q2spot_card_path(const char *path);                   /* 1: a path on the card, /mnt/mmc/, with no .. segment */
uint32_t q2spot_hash(const char *s, size_t n);            /* FNV-1a 32 */
enum { Q2SPOT_OK, Q2SPOT_NOSOCK, Q2SPOT_FAIL }; /* a reply; no socket (not running); none, malformed or late */
typedef void (*q2spot_done)(void *ctx, int how, q2spot_reply *r); /* r only with Q2SPOT_OK */
typedef struct q2spot_ask q2spot_ask;
/* op, raw, and tail (its arguments, q2spot_put's) to app id's socket under a new id, as today's req_send words it.
 * The ask, or 0 when done was told already (it could not be sent) */
q2spot_ask *q2spot_send(const char *app, const char *op, const char *tail, q2spot_done done, void *ctx);
void q2spot_cancel(q2spot_ask *a); /* the ask dropped, its done never told */
int q2spot_asking(void);
void q2spot_step(void);          /* the loop's: asks past Q2SPOT_WAIT_MS told Q2SPOT_FAIL, the loop woken for the next */
void q2spot_wait(unsigned ms);   /* a script's wait for every answer, up to ms */
/* ---- page_app.c: a card app's page over Q2SPOT/1 ---- */
extern const ui_page page_app;
int app_push(const char *id, const char *op, const char *tail, const char *title); /* its first level asked: 1 */
int app_open_named(const char *name); /* "app.ID" (pages.c, --then): app ID at `menu`, titled by its name */
/* A card app's page opened as Streaming's row opens it on Vamp OS (docs/ui-rewrite.md#card-app-pages, the open): the
 * link waited for, the app put in front, then its page; 0 when an open is under way already */
int app_open(const char *id, const char *name);
/* ... at the level first with arg its argument ("" none), titled title (0 or "": the app's name), as today's
 * addon_open_at; 0 when an open is under way already or arg does not fit a level's arguments */
int app_open_at(const char *id, const char *name, const char *first, const char *arg, const char *title);
void app_fronted(const char *id, const char *answer); /* Q2PKG/1's answer to `front ID` ("" none came) */
const char *app_uicaps(void);                        /* the words of the card-app rows drawn, for Q2PKG/1 `uicaps` */
void app_status(const char *id, int running);        /* Q2PKG/1's watch: the app ID is running or has stopped */
void app_local_play(const char *app, const char *path, int by_name); /* a `local` song row: Q2PLAY/1 `play folder PATH [order=name] app=ID` */
void app_local_open(const char *app, const char *dir, int by_name);  /* a `local` folder row (dir ends in "/"): a page of its songs */
int app_id_ok(const char *id); /* id may be a card app's: 1 to 15 of a-z 0-9 -, none of the firmware's own folders (page_app_local.c) */
/* ---- page_storage.c: Settings > General > Storage and its Downloads on Vamp OS ---- */
extern const ui_page page_storage, page_downloads;
void storage_push(void);
void downloads_push(void);
void storage_about(const char *line);     /* Q2SYS/1's `about` answer: the card's size and room */
void storage_scan_line(const char *line); /* Q2LIB/1's watch: a card scan started or ended (`scan state=...`) */
int storage_hold(int go); /* Play/Pause held on Downloads: 1 when the selection is an item (with go, its remove asked) */
void app_stopped(const char *id, const char *answer); /* Q2PKG/1's answer to `stop ID` (Retry's restart) */
void app_net_changed(void);                          /* Q2NET/1 said a new status */
void app_step(void);                                 /* the loop's: the open's waits, the socket's, the link's hold */
/* ---- wait.c: the loading wait over the top page (docs/oled-design.md#loading) and the empty note
 * (docs/oled-design.md#empty-and-offline, feedback_empty's) ---- */
void wait_begin(const char *caption, void (*cancel)(void)); /* caption 0: the spinner alone */
void wait_end(void);
int wait_on(void);
int wait_event(const input_t *e); /* 1: e was the wait's (Centre, Return, a finger), the page not told */
void wait_step(void);
void wait_draw(rect_t r);
/* the note, line in 16 px Text Secondary and hint (0 none) in 15 px Text Tertiary 24 px lower, centred between free
 * (a y) and the list's end */
void empty_note_draw(rect_t r, int free, const char *line, const char *hint);

/* ---- game_host.c: patch/engine.h over q2ui, the host the engine's games compile into (docs/ui-rewrite.md#games) ---- */
struct eng_game;
extern const char *games_dir; /* the saves' folder, /mnt/data (--games) */
extern unsigned games_seed;   /* rand_below's state: 0 seeds it from the clock; a script fixes it (--games-seed) */
int eng_host_open(const struct eng_game *game, int h); /* 0 no memory; 1 open; 2 open on the game in progress kept */
void eng_host_close(void);  /* held (its saves written), then freed */
void eng_host_run(void);
void eng_host_hold(void);   /* the game's pause, then its game in progress written (game-SLUG.run) */
void eng_host_restart(void);
int eng_host_live(void);    /* running, and stepping now or at its clock's next second */
void *eng_host_state(void); /* the open game's state, 0 with none */
int eng_host_key(int key, int down); /* KEY_UI_* pressed or let go; 1: one the game takes */
void eng_host_tick(int dir, int speed);
void eng_host_wheel(int units); /* an ENG_RAW game's travel, summed over a frame's IN_RING events (page_games.c) */
void eng_host_touch(int type, int x, int y);
int eng_host_step(void);    /* the frame's steps at ui_time; 1 when the game asked to end */
void eng_host_draw(rect_t r);
/* ---- page_games.c: Home's Games, its chooser and a game's page ---- */
extern const char *games_icons; /* the rows' icons, /usr/share/q2games/icons (--games-icons) */
void games_push(void);
int games_game_push(int k); /* the chooser's game k opened over the page on top: 1, 0 when it cannot be */
int games_raw_push(void);   /* the test stand-in ENG_RAW game (game_rawtest.c) opened likewise (--page rawgame) */
struct eng_game;
extern const struct eng_game eng_rawtest;
int rawtest_trace(char *out, size_t room);

/* ---- pages.c: every page by name ---- */
typedef struct {
    const char *name;              /* its name in a route (ui_route), or a sample of one ("playlist.0"), or a label */
    int (*open)(const char *name); /* pushes it: 1, or 0 when it cannot be opened now */
    int route;                     /* a route's segment of this name reopens it (main.c state_restore) */
    const char *under;             /* the page it is opened over, when not on its own: lyrics over Now Playing */
} ui_named;
extern const ui_named ui_pages[];
extern const unsigned ui_pages_n;
extern const char *const ui_demo_missing[]; /* demo's pages q2ui names and has not got (pages.c) */
extern const unsigned ui_demo_missing_n;
extern const char *const ui_demo_today[]; /* demo's pages q2ui opens on today's Vamp alone: Vamp OS has q2ui's own */
extern const unsigned ui_demo_today_n;
int ui_open_route(const char *seg); /* a route's segment ("songs", "playlist.3") opened: 1; 0 when none is named so */

#endif
