/* Home's art pane while Radio is Now Playing (docs/oled-design.md#homes-art-pane-while-radio-plays; page_home.c, while
 * radio_owner says a receiver holds the player): design K1, as the payload draws it (patch/radio_pane.c), number for
 * number. A dark red ground deepening to the bottom, a glow behind a glossy red badge holding the broadcast tower,
 * broadcast rings leaving the badge one every RING_EVERY_MS while Radio plays (still while it is paused, or under
 * Reduce Motion), and the frequency alone under it over a soft dark vignette. Its way in: the cover recedes while the
 * pane slides in from the right on a damped spring, the glow blooms after it, and the badge then the frequency rise
 * and fade in. The pane is art, as the cover it replaces is: the same in Light Mode.
 *
 * The ground, the glow, the badge and the vignette are worked out once, when the pane first shows, and kept until it
 * goes (radio_pane_enter(-1)); a frame is then a pass over the pane's pixels, the rings a table of alpha by
 * quarter-pixel distance from the badge's centre made each frame, so the motion costs a lookup a pixel. The rings
 * repaint the pane alone every RING_FRAME_MS (page_home.c), the way in every frame. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "q2ui.h"

#define CY_SCREEN 138 /* the badge's centre: the pane's middle across, screen row 138 */
#define BADGE 64      /* its diameter */
#define FREQ_DY 70    /* the frequency's baseline below the badge's centre */
#define GLOW_R 150    /* the glow: t = clamp(1 - r / GLOW_R)^2.2 * 0.45 of GLOW_RGB over the ground */
#define RING_EVERY_MS 2400
#define RINGS 4
#define RING_R0 40 /* a ring's radius from its start ... */
#define RING_R1 170 /* ... to its end */
#define BLOOM 5     /* the rings' bloom, a Gaussian this many px */
#define VIG_W 62    /* the vignette: an ellipse VIG_W either side of the centre, ... */
#define VIG_UP 34   /* ... from VIG_UP above the baseline ... */
#define VIG_DOWN 12 /* ... to VIG_DOWN below it, black at VIG_A, blurred VIG_BLUR px */
#define VIG_A 210
#define VIG_BLUR 12
#define STILL_PHASE 0.35f /* the rings where they stand under Reduce Motion */
#define TOWER 39          /* the tower's square, 62% of the badge (tools/art.py RADIO_TOWER_PX) */
/* The way in: the cover's recede over IN_COVER_MS, the spring, the glow from IN_GLOW_AT over IN_GLOW_MS, the badge from
 * IN_BADGE_AT and the frequency from IN_FREQ_AT, each over IN_RISE_MS, rising IN_RISE px; all done by IN_MS. */
#define IN_COVER_MS 350
#define IN_GLOW_AT 180
#define IN_GLOW_MS 500
#define IN_BADGE_AT 300
#define IN_FREQ_AT 380
#define IN_RISE_MS 300
#define IN_RISE 8
#define IN_MS 1200
#define IN_SHIFT 18 /* the cover drifts left this far as it recedes to 0.92 and dims */
#define RISE 0.8f   /* Inter's ascent of its line: a baseline from a line box's top (page_radio.c's) */

static const unsigned char GROUND[3] = { 20, 3, 7 }, GLOW_RGB[3] = { 88, 7, 22 }, EDGE[3] = { 30, 7, 11 },
                           RING[3] = { 205, 38, 66 }, BADGE_TOP[3] = { 214, 46, 76 }, BADGE_BOT[3] = { 122, 10, 32 };

static struct {
    int w, h, cx, cy;       /* the pane, the badge's centre in it */
    int vx0, vy0, vx1, vy1; /* the box the vignette reaches */
    uint32_t *ground, *lit; /* the ground without the glow, and with it, 0x00RRGGBB */
    unsigned char *glow;    /* the glow's t, 255 at 0.45 */
    unsigned short *d4;     /* each pixel's distance from the badge's centre, quarter px */
    unsigned char *vig;     /* the vignette's alpha */
    uint32_t *badge;        /* BADGE x BADGE, alpha in the top byte */
    uint64_t in_at;         /* the way in's start, us (0: none) */
    uint64_t phase_at;      /* ms at ring phase 0, while playing */
    float phase;            /* the rings' phase where they stand */
    int playing;            /* the last frame's: playing rings move */
    unsigned char ring[1600];
} rp;

static float unit(float v) { return clampf(v, 0, 1); }
static float ease(float t) { /* cubic out */
    t = 1 - unit(t);
    return 1 - t * t * t;
}
static uint32_t pack(float r, float g, float b) {
    int R = (int)(r + 0.5f), G = (int)(g + 0.5f), B = (int)(b + 0.5f);
    R = R < 0 ? 0 : R > 255 ? 255 : R, G = G < 0 ? 0 : G > 255 ? 255 : G, B = B < 0 ? 0 : B > 255 ? 255 : B;
    return (uint32_t)R << 16 | (uint32_t)G << 8 | (uint32_t)B;
}
static uint32_t mix(uint32_t b, uint32_t c, unsigned a) { /* c over b by a, 0..256 */
    uint32_t rb = ((b & 0xff00ff) * (256 - a) + (c & 0xff00ff) * a) >> 8 & 0xff00ff,
             g = ((b & 0xff00) * (256 - a) + (c & 0xff00) * a) >> 8 & 0xff00;
    return rb | g;
}

static void layers_free(void) {
    free(rp.ground), free(rp.lit), free(rp.glow), free(rp.d4), free(rp.vig), free(rp.badge);
    rp.ground = rp.lit = rp.badge = 0, rp.glow = rp.vig = 0, rp.d4 = 0, rp.w = 0;
}
/* The still layers for a w x h pane at the screen's top: 0 when out of memory */
static int layers(int w, int h) {
    if (rp.ground && rp.w == w && rp.h == h) return 1;
    layers_free();
    size_t n = (size_t)w * (size_t)h;
    rp.ground = calloc(n, 4), rp.lit = calloc(n, 4), rp.glow = calloc(n, 1), rp.d4 = calloc(n, 2), rp.vig = calloc(n, 1);
    rp.badge = calloc(BADGE * BADGE, 4);
    float *line = calloc((size_t)(w > h ? w : h), sizeof *line);
    if (!rp.ground || !rp.lit || !rp.glow || !rp.d4 || !rp.vig || !rp.badge || !line) return free(line), layers_free(), 0;
    rp.w = w, rp.h = h, rp.cx = w / 2, rp.cy = CY_SCREEN;
    for (int y = 0; y < h; ++y) {
        float deep = 1 - 0.35f * (float)y / (float)h;
        for (int x = 0; x < w; ++x) {
            size_t i = (size_t)y * (size_t)w + (size_t)x;
            int dx = x - rp.cx, dy = y - rp.cy;
            unsigned d4 = (unsigned)sqrtf((float)((dx * dx + dy * dy) * 16));
            rp.d4[i] = (unsigned short)(d4 < sizeof rp.ring ? d4 : sizeof rp.ring - 1);
            float t = unit(1 - (float)d4 / 4 / GLOW_R);
            rp.glow[i] = (unsigned char)(255 * powf(t, 2.2f) + 0.5f);
            float e = x ? 0 : 1, gl = rp.glow[i] * 0.45f / 255; /* the faint lighter line down the pane's left edge */
            rp.ground[i] = pack(GROUND[0] * deep + EDGE[0] * e, GROUND[1] * deep + EDGE[1] * e, GROUND[2] * deep + EDGE[2] * e);
            rp.lit[i] = pack(GROUND[0] * deep + EDGE[0] * e + GLOW_RGB[0] * gl, GROUND[1] * deep + EDGE[1] * e + GLOW_RGB[1] * gl,
                             GROUND[2] * deep + EDGE[2] * e + GLOW_RGB[2] * gl);
        }
    }
    /* the badge: a vertical gradient, a soft gloss high on it, its edge a pixel's coverage */
    for (int y = 0; y < BADGE; ++y)
        for (int x = 0; x < BADGE; ++x) {
            float c = BADGE / 2.0f, px = x + 0.5f - c, py = y + 0.5f - c, g = (y + 0.5f) / BADGE;
            float r = sqrtf(px * px + py * py), gy = (y + 0.5f - c * 0.55f) * 1.6f;
            float gl = unit(1 - sqrtf(px * px + gy * gy) / (c * 0.9f));
            gl = gl * gl * 70;
            float a = unit(c - r + 0.5f);
            rp.badge[y * BADGE + x] = pack(BADGE_TOP[0] * (1 - g) + BADGE_BOT[0] * g + gl, BADGE_TOP[1] * (1 - g) + BADGE_BOT[1] * g + gl,
                                           BADGE_TOP[2] * (1 - g) + BADGE_BOT[2] * g + gl) |
                                      (uint32_t)(a * 255 + 0.5f) << 24;
        }
    /* the vignette: the ellipse, then a separable Gaussian of VIG_BLUR px over the box it reaches */
    int base = rp.cy + FREQ_DY, x0 = rp.cx - VIG_W - 3 * VIG_BLUR, x1 = rp.cx + VIG_W + 3 * VIG_BLUR,
        y0 = base - VIG_UP - 3 * VIG_BLUR, y1 = base + VIG_DOWN + 3 * VIG_BLUR;
    x0 = x0 < 0 ? 0 : x0, y0 = y0 < 0 ? 0 : y0, x1 = x1 > w ? w : x1, y1 = y1 > h ? h : y1;
    int bw = x1 - x0, bh = y1 - y0;
    rp.vx0 = x0, rp.vy0 = y0, rp.vx1 = x1, rp.vy1 = y1;
    float *box = bw > 0 && bh > 0 ? calloc((size_t)bw * (size_t)bh, sizeof *box) : 0, k[3 * VIG_BLUR + 1], ks = 0;
    if (box) {
        for (int j = 0; j <= 3 * VIG_BLUR; ++j)
            k[j] = expf(-(float)(j * j) / (2.0f * VIG_BLUR * VIG_BLUR)), ks += j ? 2 * k[j] : k[j];
        float ex = VIG_W, ey = (VIG_UP + VIG_DOWN) / 2.0f, ecy = base - VIG_UP + ey;
        for (int y = 0; y < bh; ++y)
            for (int x = 0; x < bw; ++x) {
                float u = (x0 + x + 0.5f - rp.cx) / ex, v = (y0 + y + 0.5f - ecy) / ey;
                box[y * bw + x] = u * u + v * v <= 1 ? VIG_A : 0;
            }
        for (int pass = 0; pass < 2; ++pass) { /* across, then down */
            int len = pass ? bh : bw, lines = pass ? bw : bh;
            for (int l = 0; l < lines; ++l) {
                for (int i = 0; i < len; ++i) line[i] = box[pass ? i * bw + l : l * bw + i];
                for (int i = 0; i < len; ++i) {
                    float s = 0;
                    for (int j = -3 * VIG_BLUR; j <= 3 * VIG_BLUR; ++j)
                        if (i + j >= 0 && i + j < len) s += line[i + j] * k[j < 0 ? -j : j];
                    box[pass ? i * bw + l : l * bw + i] = s / ks;
                }
            }
        }
        for (int y = 0; y < bh; ++y)
            for (int x = 0; x < bw; ++x) rp.vig[(size_t)(y0 + y) * (size_t)w + (size_t)(x0 + x)] = (unsigned char)(box[y * bw + x] + 0.5f);
        free(box);
    }
    free(line);
    return 1;
}

/* The rings at phase (0..1: how far the first has gone of its quarter), each fading as it grows, as alpha by
 * quarter-px distance: a ring's own pixel coverage over its Gaussian bloom */
static void ring_table(float phase, float bloom) {
    float r[RINGS], al[RINGS], wd[RINGS];
    for (int k = 0; k < RINGS; ++k) {
        float u = (k + phase) / RINGS;
        r[k] = RING_R0 + u * (RING_R1 - RING_R0), al[k] = 0.55f * powf(1 - u, 1.6f) * bloom, wd[k] = 1.2f + 1.6f * u;
    }
    for (unsigned d = 0; d < sizeof rp.ring; ++d) {
        float dist = d / 4.0f, keep = 1;
        for (int k = 0; k < RINGS; ++k) {
            float x = fabsf(dist - r[k]);
            if (x > 4 * BLOOM) continue;
            float core = unit(wd[k] / 2 + 0.5f - x) * al[k];
            float glow = al[k] * wd[k] * 0.0798f * expf(-x * x / (2.0f * BLOOM * BLOOM));
            keep *= (1 - core) * (1 - unit(glow));
        }
        rp.ring[d] = (unsigned char)((1 - keep) * 256 > 255 ? 255 : (1 - keep) * 256);
    }
}

static float in_ms(void) { return rp.in_at ? (float)(ui_time() - rp.in_at) / 1000 : (float)IN_MS; }

void radio_pane_enter(int in) {
    if (in < 0) { /* the pane gone: the Library's covers back */
        layers_free(), rp.in_at = 0;
        return;
    }
    rp.in_at = in && !ui_reduce_motion ? ui_time() | 1 : 0;
}
int radio_pane_moving(void) { return in_ms() < IN_MS ? 2 : radio_owner() == 1 && !ui_reduce_motion; }

/* The cover the pane showed, receding behind the way in: c of the recede done, as Home draws it (zoom 1.10, cut to the
 * pane's shape), scaled to 1 - 0.08 c about the pane's centre, drifted IN_SHIFT c left and dimmed to 76/256 */
static void receding(rectf_t pane, const image_t *cover, float c) {
    float sc = 1 - 0.08f * c;
    rectf_t to = { pane.x + pane.w * (1 - sc) / 2 - IN_SHIFT * c, pane.y + pane.h * (1 - sc) / 2, pane.w * sc, pane.h * sc };
    fill(rect_of(pane, 0), 0);
    if (cover) {
        float ph = (float)cover->h / 1.10f, pw = ph * pane.w / pane.h;
        image_draw_part(cover, (rectf_t){ ((float)cover->w - pw) / 2, ((float)cover->h - ph) / 2, pw, ph }, to, 0, 0, 256, -1);
    } else
        fill_ramp(rect_of(to, 0), 0x2a2a2c, 0x161618);
    shade_all(rect_of(pane, 0), (unsigned)(255 - 180 * c));
}

void radio_pane_draw(rect_t part, rectf_t pane, const image_t *cover) {
    int w = (int)pane.w, h = (int)pane.h, px0 = (int)pane.x;
    if (!layers(w, h)) return fill(part, 0x140307);
    float t = in_ms(), s = 1, g = 1, c = 1;
    if (t < IN_MS) { /* the damped spring 0 -> 1 (w 14, z 0.62) */
        float ts = t / 1000;
        s = 1 - expf(-0.62f * 14 * ts) * cosf(14 * 0.7846f * ts);
        g = ease((t - IN_GLOW_AT) / IN_GLOW_MS), c = ease(t / IN_COVER_MS);
    } else
        rp.in_at = 0;
    uint64_t ms = ui_time() / 1000;
    int playing = radio_owner() == 1 && !ui_reduce_motion;
    if (playing && !rp.playing) rp.phase_at = ms - (uint64_t)(rp.phase * RING_EVERY_MS); /* on from where they stood */
    if (playing)
        rp.phase = (float)((ms - rp.phase_at) % RING_EVERY_MS) / RING_EVERY_MS;
    else if (ui_reduce_motion)
        rp.phase = STILL_PHASE;
    rp.playing = playing;
    ring_table(rp.phase, g);
    int off = (int)((float)w * (1 - s)); /* the pane's left edge as it slides in */
    if (off > 0) receding(pane, cover, c);
    const uint32_t ring = (uint32_t)RING[0] << 16 | (uint32_t)RING[1] << 8 | RING[2];
    int xa = part.x > px0 + off ? part.x : px0 + off, xb = part.x + part.w < px0 + w ? part.x + part.w : px0 + w;
    for (int y = part.y; y < part.y + part.h && y < h; ++y) {
        uint32_t *o = canvas + (size_t)y * SCREEN_W;
        for (int x = xa < px0 ? px0 : xa; x < xb; ++x) {
            int rx = x - px0 - off;
            if (rx < 0 || rx >= w) continue;
            size_t i = (size_t)y * (size_t)w + (size_t)rx;
            uint32_t v = rp.lit[i]; /* the ground and its glow, whole once the glow has bloomed */
            if (g < 1) {
                float gl = rp.glow[i] * g * 0.45f / 255;
                v = rp.ground[i];
                v = pack((float)(v >> 16 & 255) + GLOW_RGB[0] * gl, (float)(v >> 8 & 255) + GLOW_RGB[1] * gl, (float)(v & 255) + GLOW_RGB[2] * gl);
            }
            unsigned ra = rp.ring[rp.d4[i]];
            if (ra) v = mix(v, ring, ra);
            o[x] = 0xff000000u | v;
        }
    }
    /* the badge, rising and fading in */
    float ba = ease((t - IN_BADGE_AT) / IN_RISE_MS), fa = ease((t - IN_FREQ_AT) / IN_RISE_MS);
    int bdy = (int)(IN_RISE * (1 - ba) + 0.5f), bx = px0 + off + rp.cx - BADGE / 2, by = rp.cy - BADGE / 2 + bdy;
    unsigned bal = (unsigned)(256 * ba);
    for (int y = 0; y < BADGE && bal; ++y) {
        int sy = by + y;
        if (sy < part.y || sy >= part.y + part.h) continue;
        for (int x = 0; x < BADGE; ++x) {
            int sx = bx + x;
            if (sx < part.x || sx >= part.x + part.w || sx < px0) continue;
            uint32_t b = rp.badge[y * BADGE + x], a = (b >> 24) * bal >> 8;
            if (a) canvas[sy * SCREEN_W + sx] = 0xff000000u | mix(canvas[sy * SCREEN_W + sx], b & 0xffffff, a + (a > 127));
        }
    }
    /* the vignette under the frequency */
    unsigned va = (unsigned)(256 * fa);
    for (int y = rp.vy0; y < rp.vy1 && va; ++y) {
        if (y < part.y || y >= part.y + part.h) continue;
        for (int rx = rp.vx0; rx < rp.vx1; ++rx) {
            int x = px0 + off + rx;
            if (x < part.x || x >= part.x + part.w || x < px0) continue;
            unsigned a = rp.vig[(size_t)y * (size_t)w + (size_t)rx] * va >> 8;
            if (a) canvas[y * SCREEN_W + x] = 0xff000000u | mix(canvas[y * SCREEN_W + x], 0, a);
        }
    }
    /* the tower white in the badge, and the frequency: "99.9" in Inter Medium 30 white, "FM" in 15 Text Secondary 3 px
     * after it, the pair centred, its baseline FREQ_DY below the badge's centre */
    rect_t was = clip_get(), in;
    if (!rect_meet(was, (rect_t){ px0, 0, w, h }, &in)) return;
    clip_set(in);
    const image_t *tower = icon("radio_tower.");
    float cx = (float)(px0 + off + rp.cx);
    if (tower && bal) image_draw(tower, (rectf_t){ cx - TOWER / 2.0f, rp.cy - TOWER / 2.0f + bdy, TOWER, TOWER }, 0, 0, bal, -1);
    int f = radio_freq();
    if (f > 0 && va) {
        static run_t num, fm;
        char text[8];
        int tenth = (f + 5) / 10;
        snprintf(text, sizeof text, "%d.%d", tenth / 10, tenth % 10);
        run_make(&num, FACE_MEDIUM, TYPE(30), text, -1);
        if (!fm.n || run_stale(&fm)) run_make(&fm, FACE_MEDIUM, TYPE(15), "FM", -1);
        float x0 = cx - (num.w + 3 + fm.w) / 2, base = (float)(rp.cy + FREQ_DY) + (int)(IN_RISE * (1 - fa) + 0.5f);
        run_draw(&num, x0, base - (float)(int)(RISE * TYPE(30) + 0.5f), RGB_PRIMARY, va);
        run_draw(&fm, x0 + num.w + 3, base - (float)(int)(RISE * TYPE(15) + 0.5f), RGB_SECONDARY, va);
    }
    clip_set(was);
}
