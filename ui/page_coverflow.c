/* Cover Flow, q2ui's own (docs/ui-rewrite.md#cover-flow-plan): the library's albums on PictureFlow's shelf, the
 * centre cover facing the viewer at its native 160 px and its neighbours turned, pushed back and dimmed. The drawing
 * is today's renderer's (patch/coverflow.c, docs/internals.md#coverflow-depth) ported as plain C, its integer math
 * unchanged: a cover's pose from its distance to the visual position (pose), the perspective inverted column by
 * column (unproject), the covers drawn nearest first with a coverage byte a pixel and the opaque span of each column
 * skipped (shelf_t), the rounded corners' coverage (patch/corner_cover.c), and the theme's coverflow.shelf numbers
 * (patch/tokens.h UI_SHELF, tools/theme.py ui_shelf). What came with stock (the slide_menu, AWTK's bitmaps and
 * animators) does not.
 *
 * The wheel's thumb holds the covers (docs/internals.md#coverflow-thumb, the thumb below): its own travel, 36 ticks a
 * turn, moves a goal as many albums a tick as the lists' momentum answers, the covers following it critically damped
 * by arch_tau and, at speed, bending into the arch (arch_pose); a lift or a stop sends them to the album the caption
 * names. Ticks that come with no thumb (a script's, a remote's) move the goal the same steps, the covers following by
 * FOLLOW_TAU_MS (docs/internals.md#coverflow-step's follow). Either way a tick only moves the goal, so the speed
 * carries on through it and nothing overshoots. Centre lands on the album named and opens its songs, as the Library's
 * Albums row does; Return goes back. The albums wrap round, as today's covers do. A finger drags, flicks and taps
 * the covers as patch/coverflow.c touch has it (touch below).
 *
 * A frame renders the shelf into the page's own frame only when the position, a texture or Light Mode changed, and
 * marks only the rows its covers drew in then and the frame before (the changed band; a reflection at reflect_top 0 is
 * the ground and is left out), so the status row and the rest of the page are not turned. The textures are
 * ui/art.c's (art_texture), read off the loop by its worker; a cover not read yet is the placeholder until art_seq
 * moves.
 *
 * coverflow_push_albums opens the shelf on a list of albums alone, in its order (the Ratings menu's Albums,
 * page_ratings.c); a shelf place is then that list's, and an album the Library's group it names.
 *
 * Under the covers the caption names the album nearest the middle over its artist (patch/coverflow.c titles), each
 * line centred, or the house marquee when wider than its box; a new name marks only as wide as the old and new ink. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../patch/wheel_accel.h"
#include "q2ui.h"

#define ART_SIZE TEX_SIDE
#define CF_TEXELS (ART_SIZE * ART_SIZE)
#define CF_ONE 65536
#define CF_VIEW_W SCREEN_W
#define CF_CX 187     /* the centre line lies between screen columns 186 and 187 (patch/offsets.inc) */
#define CF_ANGLE 60   /* the tilt the first sine table turns to, degrees */
#define CF_REACH 3    /* ring slots either side of the centre that can show (patch/coverflow.h) */
#define CF_WIDE_REACH 7 /* ... under a thumb theme (OLED's), the ring of ART_RING */
#define FRAME_Y 58    /* the frame's top: the 262 px window under the status row (theme.xml's coverflow view) */
#define FOLLOW_TAU_MS 81
#define FOLLOW_REST (1.0 / 220) /* within half a px of a stride (110 px) of the goal, and slow: at rest (ticks') */

/* coverflow.shelf (patch/theme.h cf_style_t's fields of the shelf) */
static const struct shelf_style {
    short top, x1, xs, z1, zs, eye, bright1, bright2, reflect, reflect_top, radius, tilt, horizon, third, swing, lift,
        view_h, eye_turn, art_persp, thumb, name_px, artist_px, text_y, artist_y, ticks_turn, fast_at, fast_full, detent,
        hold_ms, stop_ms, stop_left, rate_up, rate_down, back, dead, contact_ms, aim_snap, arch_at, arch_full, arch_span,
        arch_in, arch_out, arch_tau;
} cfs = UI_SHELF;
#define CF_EYE16 (16 * cfs.eye)
#define CF_HALF16 (16 * ART_SIZE / 2)
#define CF_SWING_T (CF_ONE * 45 / 100)
#define CF_RING_MAX (2 * CF_WIDE_REACH + 1)

typedef struct {
    int xc, zc, c, s, bright, eye;
} pose_t;
typedef struct {
    uint32_t *d;
    int pitch;
    int y0, y1; /* the rows any column was drawn in */
    int m0, m1; /* and those of them that can differ from the page's ground: bodies, and reflections that show */
    short solid_top[CF_VIEW_W], solid_bottom[CF_VIEW_W];
} shelf_t;

/* cf_restyle's: a side cover's sine and its near edge's screen x (1/16 px) at t = 1; the horizon's row (1/256 px) */
static int cf_s1, cf_rest16, cf_top256;
#define CF_TOP256(h) (cf_top256 - (h) * cfs.horizon / 100)

/* ---- the projection (patch/coverflow.c turn, pose, project, unproject) ---- */
static const int cf_cos[17] = { 65536, 65396, 64975, 64277, 63303, 62058, 60547, 58777, 56756,
                                54491, 51993, 49273, 46341, 43211, 39896, 36410, 32768 };
static const int cf_sin[17] = { 0,     4286,  8554,  12785, 16962, 21066, 25080, 28986, 32768,
                                36410, 39896, 43211, 46341, 49273, 51993, 54491, 56756 };
static const int cf_cos90[17] = { 65536, 65220, 64277, 62714, 60547, 57798, 54491, 50660, 46341,
                                  41576, 36410, 30893, 25080, 19024, 12785, 6424,  0 };
static const int cf_sin90[17] = { 0,     6424,  12785, 19024, 25080, 30893, 36410, 41576, 46341,
                                  50660, 54491, 57798, 60547, 62714, 64277, 65220, 65536 };

static void turn(int a, int other, pose_t *p) {
    const int *cs = other ? cf_cos90 : cf_cos, *sn = other ? cf_sin90 : cf_sin;
    int i = a >> 12, f = a & 4095;
    p->c = cs[i] + (i < 16 ? (cs[i + 1] - cs[i]) * f >> 12 : 0);
    p->s = sn[i] + (i < 16 ? (sn[i + 1] - sn[i]) * f >> 12 : 0);
}

/* A right-hand cover t (16.16, >= 0) from the visual position; left covers mirror it */
static void pose(int t, pose_t *p) {
    int a = t < CF_ONE ? t : CF_ONE, other = cfs.tilt != CF_ANGLE;
    p->eye = CF_EYE16;
    turn(other ? a * cfs.tilt / 90 : a, other, p);
    if (t < CF_ONE) {
        /* xc = A t + B t^2: x1 at t = 1, arriving at the stack's xs slope, quick at first */
        int sq = (int)((unsigned)t * (unsigned)t >> 16);
        p->xc = (16 * (2 * cfs.x1 - cfs.xs) * t + 16 * (cfs.xs - cfs.x1) * sq) >> 16;
        p->zc = 16 * cfs.z1 * t >> 16;
        if (cfs.swing == 2) p->xc = 16 * cfs.x1 * t >> 16; /* straight out, as it turns */
        if (cfs.swing == 1) {
            /* depth follows the turn, less lift px mid-way; the near edge's screen x two parabolas meeting flat at
             * 45% of the way, 3 px past its rest place, and xc from it */
            p->zc = 16 * cfs.z1 * (p->s >> 4) / (cf_s1 >> 4) - (16 * cfs.lift * (t - sq) >> 16);
            int den = CF_EYE16 + p->zc - (CF_HALF16 * p->s >> 16);
            int peak = cf_rest16 + 48, rising = t < CF_SWING_T;
            int q = ((rising ? CF_SWING_T - t : t - CF_SWING_T) << 12) / (rising ? CF_SWING_T : CF_ONE - CF_SWING_T);
            int near = peak - ((rising ? peak - CF_HALF16 : 48) * (q * q >> 12) >> 12);
            p->xc = near * den / CF_EYE16 - (CF_HALF16 * p->c >> 16);
            p->eye += 16 * cfs.eye_turn * (CF_ONE - (int)((unsigned)sq * (unsigned)sq >> 16)) >> 16;
            p->zc = p->eye * den / CF_EYE16 - p->eye + (CF_HALF16 * p->s >> 16);
        }
        p->bright = 256 - ((256 - cfs.bright1) * t >> 16);
    } else {
        int e = t - CF_ONE;
        p->xc = 16 * cfs.x1 + (cfs.xs * e >> 12);
        p->zc = 16 * cfs.z1 + (cfs.zs * e >> 12);
        if (e < CF_ONE)
            p->bright = cfs.bright1 - ((cfs.bright1 - cfs.bright2) * e >> 16);
        else if (cfs.third) /* whole from the second on; with no thumb gone half a step past the third */
            p->bright = cfs.thumb || e < 2 * CF_ONE ? cfs.bright2
                        : e < 5 * CF_ONE / 2        ? cfs.bright2 * (5 * CF_ONE / 2 - e) >> 15
                                                    : 0;
        else
            p->bright = e < 2 * CF_ONE ? cfs.bright2 * (2 * CF_ONE - e) >> 16 : 0;
    }
}

static float cf_smooth(float x) { return x <= 0 ? 0 : x >= 1 ? 1 : x * x * (3 - 2 * x); }

/* A cover at xc, depth zc, seen from eye (1/16 px), at brightness bright, turned deg16 degrees (16.16, up to 90) as a
 * right-hand cover (patch/coverflow_letters.c pose_at) */
static void pose_at(int xc, int zc, int deg16, int eye, int bright, pose_t *p) {
    int a = deg16 < 0 ? -deg16 : deg16, other = a != CF_ANGLE << 16;
    turn(other ? a / 90 : CF_ONE, other, p);
    p->xc = xc, p->zc = zc, p->eye = eye, p->bright = bright;
    if (deg16 < 0) p->s = -p->s;
}

/* The shelf's cover t (16.16) albums out in the arch formed `arch` (0 to 1; patch/coverflow_letters.c arch_pose): every
 * cover within arch_span of the middle back at the side covers' depth, the facing one too, and turned by smoothstep of
 * its share of the span, so the row bends in to the middle. Its place across and its brightness stay the shelf's;
 * unformed, or arch_span out, it is pose()'s to the byte. */
static void arch_pose(int t, float arch, pose_t *p) {
    float a = (float)t / CF_ONE, span = cfs.arch_span / 100.f;
    pose(t, p);
    if (arch <= 0 || a >= span) return;
    float u = a < 1 ? a : 1, deg = cfs.tilt * (u + (cf_smooth(a / span) - u) * arch);
    int side = 16 * cfs.z1 + (a > 1 ? (int)(16 * cfs.zs * (a - 1)) : 0);
    pose_at(p->xc, p->zc + (int)((float)(side - p->zc) * arch), (int)(deg * CF_ONE), p->eye, p->bright, p);
}

/* Screen x (1/16 px right of the centre line) of the cover point u (1/16 px from its middle) */
static int project(const pose_t *p, int u) {
    return (p->xc + (u * p->c >> 16)) * p->eye / (p->eye + p->zc - (u * p->s >> 16));
}

/* The cover point under screen x dx (1/16 px right of the centre line); 0 when the column misses the cover. *h gets
 * the cover's projected height there (1/256 px). */
static int unproject(const pose_t *p, int dx, int *u, int *h) {
    int den = (p->eye * p->c + dx * p->s) >> 16;
    if (den <= 0) return 0;
    *u = (dx * (p->eye + p->zc) - p->eye * p->xc) / den;
    if (*u < -CF_HALF16 || *u >= CF_HALF16) return 0;
    *h = ART_SIZE * 256 * p->eye / (p->eye + p->zc - (*u * p->s >> 16));
    return 1;
}

static void cf_restyle(void) {
    pose_t rest;
    cf_top256 = 256 * cfs.top + 40960 * cfs.horizon / 100;
    pose(CF_ONE, &rest);
    cf_s1 = rest.s, cf_rest16 = project(&rest, CF_HALF16);
}

/* ---- the columns (patch/coverflow.c shade, put, plain_column, corner_column) ---- */
#define HOT static inline __attribute__((always_inline))

/* p scaled by b (of 256), per 8-bit channel; alpha is left 0 */
HOT uint32_t shade(uint32_t p, unsigned b) {
    return ((p & 0xff00ffu) * b >> 8 & 0xff00ffu) | ((p & 0xff00u) * b >> 8 & 0xff00u);
}
/* colour (alpha ignored) under what is already at px, covering cov (of 256) of the pixel; the alpha byte is the
 * coverage so far */
HOT void put(uint32_t *px, uint32_t colour, unsigned cov) {
    unsigned a = *px >> 24, have = a + (a >> 7), w = cov * (256 - have) >> 8;
    if (!a && cov == 256) {
        *px = colour | 0xff000000u;
        return;
    }
    if (!w) return;
    have += w;
    *px = ((*px & 0xffffffu) + shade(colour, w)) | (have > 255 ? 255u : have) << 24;
}

static uint32_t cf_paper; /* what dimming washes towards: black, or Light Mode's ground */
/* the covers' corners: their radius in texels and coverage table, cf_r rows of cf_r from the outermost; by texel
 * column the corner's rows from either end it covers in part, and of those the ones it leaves clear */
static int cf_r;
static unsigned char *cf_cover;
static unsigned char cf_part[ART_SIZE], cf_clear[ART_SIZE];
static unsigned short cf_inset[ART_SIZE]; /* the hit test's: how far in each texel column's corner arc starts, 1/256 texel */

/* rows y0 to y1 drawn in; with shown, they can differ from the ground. A reflection at none of its cover's brightness
 * over black (OLED's reflect_top 0) is the ground itself, though it still hides what is behind it. */
HOT void span_seen(shelf_t *f, int y0, int y1, int shown) {
    if (y0 < f->y0) f->y0 = y0;
    if (y1 > f->y1) f->y1 = y1;
    if (shown && y0 < f->m0) f->m0 = y0;
    if (shown && y1 > f->m1) f->m1 = y1;
}

/* One texture column (texels ART_SIZE apart) h high (1/256 px) on the horizon at frame column col, its partial end
 * rows by coverage, then its reflection fading out below: a column off the corners, the hot path */
static void plain_column(shelf_t *f, int col, const uint32_t *tex, int h, int bright) {
    uint32_t *d = f->d + col;
    int top = CF_TOP256(h), bottom = top + h, step = (ART_SIZE << 20) / (h >> 4);
    int solid_top = f->solid_top[col], solid_bottom = f->solid_bottom[col];
    int y = top >> 8, end = (bottom + 255) >> 8, last = end < cfs.view_h ? end : cfs.view_h;
    int first = y, final = end - 1; /* the rows the edges cross */
    int v = (((y << 8) + 128 - top) >> 4) * step >> 4, pitch = f->pitch; /* v: 16.16 texel row */
    if (y < 0) v -= y * step, y = 0;
    span_seen(f, y, last, 1);
    uint32_t *px = d + y * pitch, wash = shade(cf_paper, 256u - (unsigned)bright);
    int whole = bright >= 256; /* the texel as it is */
    while (y < last) {
        if (y >= solid_top && y < solid_bottom) {
            int skip = solid_bottom - y;
            v += skip * step, px += skip * pitch, y = solid_bottom;
            continue;
        }
        int run = y < solid_top && solid_top < last ? solid_top : last; /* up to the opaque span */
        for (; y < run; ++y, v += step, px += pitch) {
            unsigned cov = 256;
            uint32_t t;
            if (y == first || y == final) { /* only the edge rows' centres can fall off the art */
                int from = y << 8 > top ? y << 8 : top, to = (y + 1) << 8 < bottom ? (y + 1) << 8 : bottom;
                cov = (unsigned)(to - from);
                t = tex[(v < 0 ? 0 : v >> 16 >= ART_SIZE ? ART_SIZE - 1 : v >> 16) * ART_SIZE];
            } else
                t = tex[(v >> 16) * ART_SIZE];
            put(px, whole ? t : shade(t, (unsigned)bright) + wash, cov);
        }
    }
    /* the reflection starts where the body ends, sharing the row the body only partly covers */
    int reflect = h * cfs.reflect / ART_SIZE, stop = (bottom + reflect + 255) >> 8;
    int fade = (256 << 16) / reflect;
    unsigned dim = (unsigned)bright * (unsigned)cfs.reflect_top >> 8;
    wash = shade(cf_paper, 256u - dim);
    if (stop > cfs.view_h) stop = cfs.view_h;
    span_seen(f, bottom >> 8, stop, dim || cf_paper);
    for (y = bottom >> 8, px = d + y * pitch; y < stop; ++y, px += pitch) {
        int from = y << 8 > bottom ? y << 8 : bottom, dist = ((from + ((y + 1) << 8)) >> 1) - bottom;
        if (dist >= reflect) break;
        if (y < 0 || (y >= solid_top && y < solid_bottom)) continue;
        int mirrored = dist * step >> 8 >> 16; /* texel rows up from the bottom edge */
        int row = ART_SIZE - 1 - (mirrored >= ART_SIZE ? ART_SIZE - 1 : mirrored);
        unsigned cov = (unsigned)(((y + 1) << 8) - from) * (256u - (unsigned)(dist * fade >> 16)) >> 8;
        put(px, shade(tex[row * ART_SIZE], dim) + wash, cov);
    }
    /* the rows this body covers whole are opaque now: join them to the known span, or keep the longer */
    int s0 = (top + 255) >> 8, s1 = bottom >> 8;
    s0 = s0 < 0 ? 0 : s0, s1 = s1 > cfs.view_h ? cfs.view_h : s1;
    if (s1 <= s0) return;
    if (solid_bottom > solid_top && s0 <= solid_bottom && s1 >= solid_top) {
        s0 = s0 < solid_top ? s0 : solid_top;
        s1 = s1 > solid_bottom ? s1 : solid_bottom;
    } else if (s1 - s0 <= solid_bottom - solid_top)
        return;
    f->solid_top[col] = (short)s0, f->solid_bottom[col] = (short)s1;
}

/* The same in a corner's column, texel k across the art: each end row the corner covers in part takes the corner
 * pixel's coverage at its texel too, so the arc is smoothed where it runs steep as well as flat; the rows between the
 * corner's bands go as plain_column's do, and the rows it leaves wholly clear are not visited */
static void corner_column(shelf_t *f, int col, const uint32_t *tex, int h, int bright, int k) {
    uint32_t *d = f->d + col;
    int part = cf_part[k], clear = cf_clear[k], R = cf_r;
    const unsigned char *corner = cf_cover + (k < R ? k : ART_SIZE - 1 - k);
    int top = CF_TOP256(h), bottom = top + h, step = (ART_SIZE << 20) / (h >> 4);
    int ins = h * part / ART_SIZE, out = h * clear / ART_SIZE;
    int solid_top = f->solid_top[col], solid_bottom = f->solid_bottom[col], pitch = f->pitch;
    int y = (top + out) >> 8, end = (bottom - out + 255) >> 8, last = end < cfs.view_h ? end : cfs.view_h;
    int b1 = (top + ins + 255) >> 8, b2 = (bottom - ins) >> 8; /* [b1, b2): whole rows of no corner */
    int v = (((y << 8) + 128 - top) >> 4) * step >> 4;
    if (y < 0) v -= y * step, y = 0;
    span_seen(f, y, last, 1);
    uint32_t *px = d + y * pitch, wash = shade(cf_paper, 256u - (unsigned)bright);
    int whole = bright >= 256;
    while (y < last) {
        if (y >= solid_top && y < solid_bottom) {
            int skip = solid_bottom - y;
            v += skip * step, px += skip * pitch, y = solid_bottom;
            continue;
        }
        if (y >= b1 && y < b2) {
            int run = b2 < last ? b2 : last;
            if (y < solid_top && solid_top < run) run = solid_top;
            for (; y < run; ++y, v += step, px += pitch) {
                uint32_t t = tex[(v >> 16) * ART_SIZE];
                put(px, whole ? t : shade(t, (unsigned)bright) + wash, 256);
            }
            continue;
        }
        int row = v < 0 ? 0 : v >> 16 >= ART_SIZE ? ART_SIZE - 1 : v >> 16;
        int cr = row < ART_SIZE / 2 ? row : ART_SIZE - 1 - row; /* corner row */
        int from = y << 8 > top ? y << 8 : top, to = (y + 1) << 8 < bottom ? (y + 1) << 8 : bottom;
        unsigned cov = (unsigned)(to - from), c = cr < part ? corner[cr * R] : 255;
        cov = cov * (c + (c >> 7)) >> 8;
        if (cov) put(px, whole ? tex[row * ART_SIZE] : shade(tex[row * ART_SIZE], (unsigned)bright) + wash, cov);
        ++y, v += step, px += pitch;
    }
    int reflect = h * cfs.reflect / ART_SIZE, stop = (bottom + reflect + 255) >> 8;
    int fade = (256 << 16) / reflect;
    unsigned dim = (unsigned)bright * (unsigned)cfs.reflect_top >> 8;
    wash = shade(cf_paper, 256u - dim);
    if (stop > cfs.view_h) stop = cfs.view_h;
    span_seen(f, (bottom + out) >> 8, stop, dim || cf_paper);
    for (y = (bottom + out) >> 8; y < stop; ++y) {
        int from = y << 8 > bottom ? y << 8 : bottom, dist = ((from + ((y + 1) << 8)) >> 1) - bottom;
        if (dist >= reflect) break;
        if (y < 0 || (y >= solid_top && y < solid_bottom)) continue;
        int mirrored = dist * step >> 8 >> 16;
        int row = ART_SIZE - 1 - (mirrored >= ART_SIZE ? ART_SIZE - 1 : mirrored);
        unsigned cov = (unsigned)(((y + 1) << 8) - from) * (256u - (unsigned)(dist * fade >> 16)) >> 8;
        unsigned c = mirrored < part ? corner[mirrored * R] : 255;
        put(d + y * pitch, shade(tex[row * ART_SIZE], dim) + wash, cov * (c + (c >> 7)) >> 8);
    }
    int s0 = (top + ins + 255) >> 8, s1 = (bottom - ins) >> 8;
    s0 = s0 < 0 ? 0 : s0, s1 = s1 > cfs.view_h ? cfs.view_h : s1;
    if (s1 <= s0) return;
    if (solid_bottom > solid_top && s0 <= solid_bottom && s1 >= solid_top) {
        s0 = s0 < solid_top ? s0 : solid_top;
        s1 = s1 > solid_bottom ? s1 : solid_bottom;
    } else if (s1 - s0 <= solid_bottom - solid_top)
        return;
    f->solid_top[col] = (short)s0, f->solid_bottom[col] = (short)s1;
}

static void column(shelf_t *f, int col, const uint32_t *tex, int h, int bright, int k) {
    if (h < 16) return;
    if (k >= 0 && cf_part[k])
        corner_column(f, col, tex, h, bright, k);
    else
        plain_column(f, col, tex, h, bright);
}

/* A radius r corner's coverage, r rows of r from the outermost: each pixel's share of 16 x 16 sample points inside
 * the circle, of 255 (patch/corner_cover.c corner_fill, the same sums) */
static void corner_fill(unsigned char *t, int r) {
    int in[16], sum[17], s = 0, next = 1;
    for (int y = 0; y < r; ++y) {
        sum[0] = 0;
        for (int j = 0; j < 16; ++j) {
            int dy = 32 * r - 2 * (16 * y + j) - 1, v = 1024 * r * r - dy * dy;
            while (next <= v) next += 2 * s + 3, ++s;
            in[j] = s >= 32 * r - 1 ? 0 : (32 * r - 2 - s) / 2 + 1;
            sum[j + 1] = sum[j] + in[j];
        }
        unsigned char *row = t + y * r;
        int x = 0, clear = in[15] / 16, whole = (in[0] + 15) / 16;
        for (; x < clear && x < r; ++x) row[x] = 0;
        for (int lo = 16, hi = 16; x < whole && x < r; ++x) {
            while (lo && in[lo - 1] < 16 * x + 16) --lo;
            while (hi && in[hi - 1] <= 16 * x) --hi;
            int n = 16 * (16 - hi) + (hi - lo) * (16 * x + 16) - (sum[hi] - sum[lo]);
            row[x] = (unsigned char)((n * 255 + 128) / 256);
        }
        for (; x < r; ++x) row[x] = 255;
    }
}
/* the theme's radius at the art's 160 texels, as Now Playing's 166 px art has it (patch/coverflow.c cf_corners) */
static void cf_corners(void) {
    int r = ART_SIZE * cfs.radius / 166;
    if (r < 1 || cf_cover) return;
    cf_cover = malloc((size_t)(r * r));
    if (!cf_cover) return;
    cf_r = r;
    corner_fill(cf_cover, r);
    for (int k = 0; k < r; ++k) {
        int n = 0, z = 0;
        while (n < r && cf_cover[n * r + k] < 255) z += !cf_cover[n * r + k], ++n;
        cf_part[k] = cf_part[ART_SIZE - 1 - k] = (unsigned char)n;
        cf_clear[k] = cf_clear[ART_SIZE - 1 - k] = (unsigned char)z;
    }
    for (int k = 0; k < r; ++k) { /* patch/offsets.inc arc_out: row k's arc, 1/16 texel in, times 16 */
        int d = 2 * (r - k) - 1, v = (4 * r * r - d * d) * 64, q = 0;
        while ((q + 1) * (q + 1) <= v) ++q;
        cf_inset[k] = cf_inset[ART_SIZE - 1 - k] = (unsigned short)((16 * r - q) * 16);
    }
}

/* the texel (0 at the far edge) at x of n from the far edge, the near half q (of 256) times as wide as the far half */
static int cf_texel(int x, int n, int q) {
    unsigned k = (unsigned)x * (unsigned)q * ART_SIZE / (unsigned)((n - x) * 256 + x * q);
    return k >= ART_SIZE ? ART_SIZE - 1 : (int)k;
}
static int cf_art_q(int hn, int hf, int per) { return ((hf + (hn - hf) * cfs.art_persp / 100) << 8) / per; }

/* A right-hand cover's pose p, mirrored to the left when side < 0 */
static void draw_posed(shelf_t *f, const pose_t *p, int side, const uint32_t *tex) {
    if (p->bright <= 0 || !tex) return;
    int a = project(p, -CF_HALF16), b = project(p, CF_HALF16);
    int lo = (16 * CF_CX + (a < b ? a : b)) >> 4, hi = (16 * CF_CX + (a < b ? b : a)) >> 4;
    int dn = p->eye + p->zc - (CF_HALF16 * p->s >> 16), df = dn + 2 * (CF_HALF16 * p->s >> 16);
    int q = cf_art_q(df, dn, df);
    for (int v = lo; v <= hi; ++v) { /* v: the column as if the cover were on the right */
        int col = side > 0 ? v : 2 * CF_CX - 1 - v, u, h;
        if (col < 0 || col >= CF_VIEW_W || !unproject(p, (2 * v + 1 - 2 * CF_CX) * 8, &u, &h)) continue;
        int k = cf_texel(u + CF_HALF16, 2 * CF_HALF16, q);
        column(f, col, tex + (side > 0 ? k : ART_SIZE - 1 - k), h, p->bright, k);
    }
}

static int fx_reach(void) { return cfs.thumb ? CF_WIDE_REACH : CF_REACH; }
/* the ring slot of the k-th nearest pair's nearer (i 0) or farther (i 1) cover at frac */
static int slot(int frac, int k, int i) { return (i == 0) == (frac < 0) ? CF_WIDE_REACH - k : CF_WIDE_REACH + k; }

/* The shelf at frac (16.16, -CF_ONE/2 to under CF_ONE/2) past its centre cover, in the arch formed arch, into f's frame, whose rows outside
 * [f->y0, f->y1) of the render before are clear: ring[j] the texture of the cover j - CF_WIDE_REACH from the centre.
 * Nearest first; then each row drawn made opaque, over Light Mode's ground in its half. f->y0, f->y1 the rows drawn,
 * f->m0, f->m1 those that can differ from the ground. */
static void shelf_render(shelf_t *f, int frac, float arch, const uint32_t *const *ring) {
    for (int y = f->y0; y < f->y1; ++y) memset(f->d + y * f->pitch, 0, CF_VIEW_W * 4);
    for (int x = 0; x < CF_VIEW_W; ++x) f->solid_top[x] = f->solid_bottom[x] = 0;
    f->y0 = f->m0 = cfs.view_h, f->y1 = f->m1 = 0;
    for (int k = 0; k <= fx_reach(); ++k)
        for (int i = 0; i < (k ? 2 : 1); ++i) {
            int j = slot(frac, k, i), t = (j - CF_WIDE_REACH) * CF_ONE - frac, side = t < 0 ? -1 : 1;
            pose_t p;
            arch_pose(t * side, arch, &p);
            draw_posed(f, &p, side, ring[j]);
        }
    if (f->y1 < f->y0) f->y0 = f->y1 = 0;
    if (f->m1 < f->m0) f->m0 = f->m1 = 0;
    for (int y = f->y0; y < f->y1; ++y) {
        uint32_t *p = f->d + y * f->pitch;
        for (int x = 0; x < CF_VIEW_W; ++x, ++p) {
            if (cf_paper) put(p, cf_paper, 256);
            *p |= 0xff000000u;
        }
    }
}

#define CF_MISS 99
/* The ring offset of the frontmost cover body (not its reflection) drawn at frame pixel x, y at frac, or CF_MISS:
 * nearest first, as drawn, the rounded corners left out; a cover under a quarter bright is no target
 * (patch/coverflow.c coverflow_hit). Only at rest, where the arch is gone. */
static int shelf_hit(int frac, int x, int y) {
    for (int k = 0; k <= fx_reach(); ++k)
        for (int i = 0; i < (k ? 2 : 1); ++i) {
            int j = slot(frac, k, i), t = (j - CF_WIDE_REACH) * CF_ONE - frac, side = t < 0 ? -1 : 1;
            int v = side > 0 ? x : 2 * CF_CX - 1 - x, u, h;
            pose_t p;
            pose(t * side, &p);
            if (p.bright < 64 || !unproject(&p, (2 * v + 1 - 2 * CF_CX) * 8, &u, &h)) continue;
            int ins = h * cf_inset[(u + CF_HALF16) >> 4] / (ART_SIZE * 256), top = CF_TOP256(h);
            if ((y << 8) + 128 >= top + ins && (y << 8) + 128 < top + h - ins) return j - CF_WIDE_REACH;
        }
    return CF_MISS;
}

/* ---- the caption (patch/coverflow.c titles, caption_text) ---- */
#define CAP_EDGE 36     /* the lines' margin each side (patch/offsets.inc CF_EDGE) */
#define CAP_NAME_H 32   /* the album's box, and the artist's (CF_NAME_H, CF_ARTIST_H): each line centred in its own */
#define CAP_ARTIST_H 28
#define CAP_W (SCREEN_W - 2 * CAP_EDGE)
#define MARQ_HOLD_US 1500000u /* the house marquee (ui/page_radio.c's): still this long, then MARQ_PX a second */
#define MARQ_PX 30
#define MARQ_GAP 40  /* px between the line and its copy behind it */
#define MARQ_FADE 16 /* px faded at the box's ends while it runs */
static struct caption {
    int g;       /* the album named; -1 none yet */
    uint64_t at; /* when it was named: a long line's marquee runs from then */
    run_t name, artist;
} cap;
static int cap_top(int line) { return FRAME_Y + cfs.text_y + (line ? cfs.artist_y : 0); }
static rect_t cap_box(int line) { return (rect_t){ CAP_EDGE, cap_top(line), CAP_W, line ? CAP_ARTIST_H : CAP_NAME_H }; }
static void cap_make(void) {
    run_make(&cap.name, FACE_MEDIUM, cfs.name_px, lib_group_name(LIB_ALBUM, cap.g), -1);
    run_make(&cap.artist, FACE_REGULAR, cfs.artist_px, lib_group_artist(cap.g), -1);
}
/* album g named: the lines made again, their marquees from the start. Each line's box is marked only as wide as the
 * wider of its old and new ink, centred, so a spin turns little more than the names. */
static void cap_name(int g) {
    if (g == cap.g) return;
    float was[2] = { cap.g < 0 ? CAP_W : cap.name.w, cap.g < 0 ? CAP_W : cap.artist.w };
    cap.g = g, cap.at = ui_time();
    cap_make();
    for (int k = 0; k < 2; ++k) {
        float w = k ? cap.artist.w : cap.name.w;
        int half = (int)((w > was[k] ? w : was[k]) / 2) + 2;
        rect_t box = cap_box(k);
        if (half > CAP_W / 2) half = CAP_W / 2;
        box.y -= 2, box.h += 4; /* an accent's and a descender's room */
        ui_mark((rect_t){ SCREEN_W / 2 - half, box.y, 2 * half + 1, box.h });
    }
}
/* a line still for MARQ_HOLD_US, then running: its box marked each frame it moves, a wake for the hold's end */
static void cap_run(void) {
    for (int k = 0; k < 2; ++k) {
        const run_t *r = k ? &cap.artist : &cap.name;
        if (cap.g < 0 || r->w <= CAP_W) continue;
        uint64_t t = ui_time();
        if (t < cap.at + MARQ_HOLD_US)
            ui_wake_ms((unsigned)((cap.at + MARQ_HOLD_US - t) / 1000) + 1);
        else
            ui_mark(cap_box(k)), ui_again();
    }
}
static void cap_line(int k) {
    run_t *r = k ? &cap.artist : &cap.name;
    int px = k ? cfs.artist_px : cfs.name_px;
    rect_t box = cap_box(k), was = clip_get(), in;
    float y = (float)box.y + (float)(box.h - px) / 2;
    uint32_t ink = tok(k ? TOK_SECONDARY : TOK_PRIMARY);
    if (r->w <= CAP_W) return run_draw(r, SCREEN_W / 2.0f - r->w / 2, y, ink, 256);
    uint64_t start = cap.at + MARQ_HOLD_US, t = ui_time();
    float lap = r->w + MARQ_GAP, off = t > start ? fmodf((float)(t - start) / 1e6f * MARQ_PX, lap) : 0;
    if (!rect_meet(was, (rect_t){ box.x, box.y - 4, box.w, box.h + 8 }, &in)) return; /* a descender's room */
    clip_set(in);
    fade_set(box.x, box.x + box.w, off > 0 ? MARQ_FADE : 0, MARQ_FADE);
    run_draw(r, (float)box.x - off, y, ink, 256);
    run_draw(r, (float)box.x - off + lap, y, ink, 256);
    fade_clear();
    clip_set(was);
}
static void cap_draw(void) {
    if (cap.g < 0) return;
    if (run_stale(&cap.name) || run_stale(&cap.artist)) cap_make();
    cap_line(0), cap_line(1);
}

/* ---- the page ---- */
static struct cf {
    int open, n;    /* albums */
    double pos, vel; /* the visual position and its speed, albums and albums a second */
    double goal;     /* where the wheel has the covers go, round the ring unwrapped: a whole album but for the thumb's */
    int ticks;       /* ticks with no tug after them yet: a script's or a remote's, not a thumb's (thumb_tug) */
    struct {
        int on, sine;           /* a touch's glide: cubic out, or a tap's sine in-out */
        double from, to, t0, ms; /* albums, and its start and length, ms */
    } gl;
    wheel_accel_t wa;
    uint64_t at;     /* the step's time */
    shelf_t f;
    uint32_t *frame; /* CF_VIEW_W x cfs.view_h */
    const uint32_t *ring[CF_RING_MAX];
    long ring_c;      /* the centre the ring was asked round, and art_seq then */
    unsigned ring_seq;
    int covers;       /* the ring's albums with their own cover in */
    int drawn_frac, drawn_light, drawn_valid; /* what the frame holds; valid 0: nothing yet */
    float drawn_arch;
    int stale;                                /* a texture of the ring changed: render again */
    long drawn_c;
    int band0, band1; /* the frame rows the last render drew that can differ from the ground */
} cf;

#define CF_SCOPE_MAX 20000 /* the albums coverflow_push_albums keeps */
static int cf_scope[CF_SCOPE_MAX], cf_scope_n = -1; /* coverflow_push_albums': the albums shown, in order; -1 the library's */
static int wrap_at(long a) { return cf.n ? (int)(((a % cf.n) + cf.n) % cf.n) : 0; }
/* the album (a LIB_ALBUM group) at shelf place a, wrapped */
static int wrap(long a) { return cf_scope_n >= 0 ? cf_scope[wrap_at(a)] : wrap_at(a); }
static long whole(double a) { return (long)floor(a + 0.5); }
static long centre(void) { return (long)floor(cf.pos + 0.5); }

/* album g's texture, asked under each artist its songs name until one is there, as the rows' album_cover asks */
static const uint32_t *album_tex(int g, int *own) {
    int n, k = 0;
    const int *songs = lib_group_songs(LIB_ALBUM, g, &n);
    const char *seen[ART_TRIES];
    unsigned keys[ART_TRIES];
    *own = 0;
    if (!songs || n <= 0) return art_placeholder()->px;
    const char *album = lib_album(songs[0]);
    for (int i = 0; i < n && k < ART_TRIES; ++i) {
        const char *artist = lib_artist(songs[i]);
        int dup = 0;
        for (int j = 0; j < k; ++j) dup |= !strcmp(seen[j], artist);
        if (!dup) seen[k] = artist, keys[k++] = art_key(artist, album);
    }
    const image_t *im = art_texture(keys, k, lib_ids()[songs[0]]);
    *own = im != 0;
    return im ? im->px : art_placeholder()->px;
}

/* the ring round centre c asked again: the farthest first, so the centre's ask is the newest and read first */
static void ring_ask(long c) {
    int r = fx_reach();
    cf.covers = 0;
    memset(cf.ring, 0, sizeof cf.ring);
    for (int k = r; k >= 0; --k)
        for (int s = k ? -1 : 1; s <= 1; s += 2) {
            int own;
            cf.ring[CF_WIDE_REACH + s * k] = album_tex(wrap(c + s * k), &own);
            cf.covers += own;
        }
    cf.ring_c = c, cf.ring_seq = art_seq();
}

/* ---- the thumb (patch/coverflow_thumb.c, docs/internals.md#coverflow-thumb) ----
 * The wheel's own travel holds the covers, as OLED's coverflow.shelf.thumb has today's: input.c gives it as ticks of
 * input_tick_units() (Wheel Sensitivity's) and, after each move, a tug, the share of the next tick turned, so a thumb's travel is the ticks and the
 * tug's change between two tugs (thumb_tug). Ticks with no tug after them are a script's or a remote's: an album, or
 * the lists' momentum's step, each, on the step's own follow (step). */
static struct thumb {
    int on;          /* the thumb holds the covers, until they land */
    int finger;      /* on the wheel, contact_ms or longer */
    int touching;    /* travel seen and no lift since */
    double touch_at; /* that contact's start, and the lift's, ms */
    double lift_at;
    int early;       /* a contact's travel before contact_ms, counted once it lasts */
    int dead;        /* the shake band's travel */
    float share;     /* the last tug's */
    int dir, tick_acc; /* the turn's way (1 down the albums) and its travel past the last whole tick */
    float ticks, rate; /* ticks since the last pass, and their rate a second, smoothed (rate_up, rate_down) */
    float arch;
    double tick_at, at; /* the last travel and the last pass, ms */
    long clicked;
} th;
static double th_now(void) { return (double)ui_time() / 1000; }
/* over 4 albums a second: the album named has run ahead of the covers */
static int th_moving(void) { return fabs(cf.vel) >= 4; }
/* where the wheel has got to, the album the caption names and a stop lands on: ahead of the covers at speed */
static long th_aim(void) {
    double s = cfs.aim_snap / 100.0;
    if (!th_moving()) return whole(cf.goal);
    return th.dir > 0 ? -(long)floor(s - cf.goal) : (long)floor(cf.goal + s);
}

/* travel units down the albums (negative: back), Wheel Sensitivity scaling it into ticks (ticks_turn a turn at 50%),
 * each whole tick moving the goal as many albums as the lists' momentum answers (wheel_accel, told a length of 0: never
 * a letter). Turning back drops what was queued past `back` of the covers. */
static void th_turn(int travel, double now) {
    int dir = travel > 0 ? 1 : -1;
    if (dir != th.dir) {
        double l = cf.goal - cf.pos, m = cfs.back / 100.0;
        cf.goal = cf.pos + (l > m ? m : l < -m ? -m : l);
        th.rate = 0, th.tick_acc = 0;
    }
    th.dir = dir;
    int scaled = abs(travel) * cfs.ticks_turn * config_wheel_pct(); /* a tick is 10000 of these */
    th.ticks += (float)scaled / 10000, th.tick_at = now;
    for (th.tick_acc += scaled; th.tick_acc >= 10000; th.tick_acc -= 10000)
        cf.goal += dir * wheel_accel(&cf.wa, &th, dir, (unsigned)now, 0);
}

/* a tug: the thumb's travel since the last, or its lift (a tug of 0 with no tick before it: a move always leaves a
 * share, input.c dropping the carry only on a turn back) */
static void thumb_tug(float share) {
    double now = th_now();
    if (!cf.ticks && share == 0) {
        if (th.touching) th.touching = 0, th.lift_at = now;
        if (!th.finger) th.early = 0; /* a contact under contact_ms: nothing */
        th.share = 0;
        return;
    }
    int reversed = !cf.ticks && th.share * share < 0; /* input.c dropped the carry the other way */
    int travel = (int)lroundf(input_tick_units() * (reversed ? share : (float)cf.ticks + share - th.share));
    cf.ticks = 0, th.share = share;
    if (!th.touching) {
        th.touching = 1, th.dead = 0;
        if (!th.finger) th.touch_at = now;
    }
    if (!th.finger) { /* a contact's first contact_ms only counts once it lasts */
        th.early += travel, travel = 0;
        if (now - th.touch_at < cfs.contact_ms) return;
        th.finger = 1, travel = th.early, th.early = 0;
    }
    /* its shake, a unit or so, moves nothing: travel runs loose in a band of dead units each way */
    th.dead += travel;
    travel = th.dead > cfs.dead ? th.dead - cfs.dead : th.dead < -cfs.dead ? th.dead + cfs.dead : 0;
    th.dead -= travel;
    if (!travel) return;
    if (!th.on) { /* from rest, or from the ticks' follow or a touch's glide, whose goal it takes over */
        cf.gl.on = 0;
        th.on = 1, th.rate = th.ticks = th.arch = 0, th.at = now;
        th.clicked = whole(cf.goal);
    }
    th_turn(travel, now);
    ui_again();
}

/* The pass of ms, since ms after the last travel: a slow cover may stay part-way while the thumb holds; a lift, the
 * hold's timeout or a stop from speed sends the goal to the album named. The covers follow it by arch_tau (the arch's
 * spring: q2ui has no Fast Navigation, whose row would follow by track, snap and spin), the target drawn towards the
 * albums by a soft detent while the thumb is down and slow; the arch forms with their speed (th_arch). */
static void follow(double dt, double tau_ms, double to);
static void th_albums(double since, double ms) {
    int idle = since > cfs.hold_ms;
    double left = fabs(cf.goal - cf.pos);
    if (cf.goal != (double)whole(cf.goal) && (!th.finger || idle || (since > cfs.stop_ms && left * 100 > cfs.stop_left)))
        cf.goal = (double)th_aim();
    float f = cf_smooth((th.rate - cfs.fast_at) / (float)(cfs.fast_full - cfs.fast_at));
    double g0 = floor(cf.goal), r0 = cf.goal - g0, k = th.finger ? (1 - f) * cfs.detent / 100.0 : 0;
    follow(ms / 1000, cfs.arch_tau, g0 + (1 - k) * r0 + k * r0 * r0 * (3 - 2 * r0));
    if (fabs(cf.pos - cf.goal) < 1e-4 && fabs(cf.vel) < 1e-2) cf.pos = cf.goal, cf.vel = 0;
    /* the arch: fully formed with the covers at arch_full albums a second, not at all under arch_at, and only with more
     * than an album left to go, so a step of one never forms it; forming over arch_in ms, relaxing over arch_out */
    float v = (float)fabs(cf.vel), want = (v - cfs.arch_at) / (float)(cfs.arch_full - cfs.arch_at);
    float rest = (float)fabs(cf.goal - cf.pos) - 1;
    want = (want < 0 ? 0 : want > 1 ? 1 : want) * (rest < 0 ? 0 : rest > 1 ? 1 : rest);
    th.arch += (want - th.arch) * (1 - expf(-(float)ms / (want > th.arch ? cfs.arch_in : cfs.arch_out)));
    if (!want && th.arch < .001f) th.arch = 0;
}

/* a pass while the thumb holds the covers */
static void th_step(void) {
    double now = th_now(), ms = now - th.at;
    ms = ms < 1 ? 1 : ms > 250 ? 250 : ms;
    th.at = now;
    if (!th.touching && th.finger && now - th.lift_at >= cfs.contact_ms) th.finger = 0; /* a lift that lasts */
    /* the thumb's rate, ticks a second: quick to fall, so slowing gives control back at once */
    float inst = th.ticks * 1000 / (float)ms, tc = inst > th.rate ? cfs.rate_up : cfs.rate_down;
    th.rate += (inst - th.rate) * (1 - expf(-(float)ms / tc));
    th.ticks = 0;
    th_albums(now - th.tick_at, ms);
    if (whole(cf.goal) != th.clicked) th.clicked = whole(cf.goal), ui_click(0); /* once an album of the goal */
    if (!th.arch && cf.pos == cf.goal && cf.goal == (double)whole(cf.goal))
        th.on = 0; /* landed */
    else
        ui_again();
}

/* ---- touch (patch/coverflow.c touch, docs/internals.md#coverflow-touch) ----
 * A drag moves the covers with the finger, CF_DRAG_PX an album; the release glides on at the finger's speed,
 * decelerating, to the cover that speed reaches; a tap brings a side cover to the middle or opens the middle one. A
 * touch while the covers move catches them, and its lift settles them on a whole album; one while the thumb holds them
 * does nothing, the covers running down to the album named. The numbers are patch/offsets.inc's. */
#define CF_DRAG_PX 90     /* finger travel an album: about the centre cover's own on screen */
#define CF_SLOP 8         /* px a touch moves before it is a drag, not a tap */
#define CF_PROJECT_MS 400 /* a flick's reach: the finger's speed carried on this long */
#define CF_FLICK 250      /* px/s: a release this fast moves on at least to the next cover */
#define CF_STILL_MS 60    /* a finger resting this long before it lifts throws nothing */
#define CF_VMAX 6000      /* px/s, the fastest flick counted */
#define CF_GLIDE_MAX 1400 /* ms, the longest glide */
#define CF_SETTLE_MS 280  /* a release with no flick settles on the nearest cover */
#define CF_TAP_MS 320     /* a tapped side cover's glide to the middle */
#define CF_SAMPLES 8
static struct touch {
    int down, drag, caught, x, y, n;
    double from;              /* the position at the press, or at the drag's start */
    int sx[CF_SAMPLES];
    unsigned st[CF_SAMPLES];
} tc;
static void glide(double to, double ms, int sine) {
    cf.gl.on = 1, cf.gl.sine = sine, cf.gl.from = cf.pos, cf.gl.to = to, cf.gl.t0 = th_now(), cf.gl.ms = ms;
    cf.goal = to, cf.vel = 0;
    ui_again();
}
/* a glide's place now; done, it lands */
static void glide_step(void) {
    double k = (th_now() - cf.gl.t0) / cf.gl.ms, was = cf.pos;
    if (k >= 1) {
        cf.pos = cf.goal = cf.gl.to, cf.vel = 0, cf.gl.on = 0;
        return;
    }
    double e = cf.gl.sine ? (1 - cos(M_PI * k)) / 2 : ease_cubic_out((float)k);
    cf.pos = cf.gl.from + (cf.gl.to - cf.gl.from) * e;
    cf.vel = (cf.pos - was) * 1e6 / (double)(fb_refresh_us() ? fb_refresh_us() : 16667); /* for a tick taking it over */
    ui_again();
}
/* px/s over the last 100 ms of moves; 0 if the finger rested CF_STILL_MS before it lifted */
static int velocity(unsigned now) {
    int last = (tc.n - 1) % CF_SAMPLES, first = last;
    if (!tc.n || now - tc.st[last] > CF_STILL_MS) return 0;
    for (int k = 1; k < (tc.n < CF_SAMPLES ? tc.n : CF_SAMPLES); ++k) {
        int j = (tc.n - 1 - k) % CF_SAMPLES;
        if (tc.st[last] - tc.st[j] > 100) break;
        first = j;
    }
    int dt = (int)(tc.st[last] - tc.st[first]), v = dt ? (tc.sx[last] - tc.sx[first]) * 1000 / dt : 0;
    return v > CF_VMAX ? CF_VMAX : v < -CF_VMAX ? -CF_VMAX : v; /* a burst of queued moves */
}
/* the covers glide on from the release (v px/s, finger rightwards positive; 0 to settle) to a whole album: where the
 * speed carries them in CF_PROJECT_MS, never back against a flick, starting at the finger's speed */
static void release(int v) {
    double live = cf.pos, vo = (double)v / CF_DRAG_PX; /* albums a second, the finger's way: back through the albums */
    double goal = (double)whole(live - vo * CF_PROJECT_MS / 1000);
    if (abs(v) >= CF_FLICK && v > 0 && goal > floor(live)) goal = floor(live);
    if (abs(v) >= CF_FLICK && v < 0 && goal < ceil(live)) goal = ceil(live);
    if (goal == live) {
        cf.goal = goal, cf.vel = 0;
        return;
    }
    double d = fabs(goal - live), a = fabs(vo);
    int ahead = (goal < live && v > 0) || (goal > live && v < 0);
    double ms = ahead ? 3000 * d / a : CF_SETTLE_MS; /* cubic out: 3 d / v */
    glide(goal, ms < CF_SETTLE_MS ? CF_SETTLE_MS : ms > CF_GLIDE_MAX ? CF_GLIDE_MAX : ms, 0);
}
/* a tap at rest: the cover drawn under it comes to the middle, or opens if it is there */
static void tap(int x, int y) {
    long c = centre();
    int frac = (int)floor((cf.pos - (double)c) * CF_ONE), j = shelf_hit(frac, x, y - FRAME_Y);
    if (j == CF_MISS) return;
    if (!j && !frac)
        group_songs_push(LIB_ALBUM, wrap(c));
    else
        glide((double)(c + j), CF_TAP_MS, 1);
}
static void touch(const input_t *e) {
    if (e->type == IN_TOUCH_DOWN) {
        if (th.on) return; /* the thumb's covers run down first */
        int moving = cf.gl.on || cf.pos != cf.goal || cf.vel != 0;
        if (moving) cf.gl.on = 0, cf.goal = cf.pos, cf.vel = 0; /* caught where they are */
        tc = (struct touch){ .down = 1, .caught = moving, .x = e->x, .y = e->y, .from = cf.pos };
        return;
    }
    if (!tc.down) return;
    if (e->type == IN_TOUCH_UP) {
        tc.down = 0;
        if (tc.drag || tc.caught)
            release(tc.drag ? velocity(e->ms) : 0);
        else
            tap(tc.x, tc.y);
        return;
    }
    int dx = e->x - tc.x, dy = e->y - tc.y;
    if (!tc.drag) {
        if (abs(dx) < CF_SLOP && abs(dy) < CF_SLOP) return;
        if (abs(dy) > abs(dx)) { /* up or down: not the covers' */
            tc.down = 0;
            if (tc.caught) release(0);
            return;
        }
        tc.drag = 1, tc.x = e->x, dx = 0; /* from here, so the covers don't jump the slop */
    }
    tc.sx[tc.n % CF_SAMPLES] = e->x, tc.st[tc.n % CF_SAMPLES] = e->ms, ++tc.n;
    cf.pos = cf.goal = tc.from - (double)dx / CF_DRAG_PX, cf.vel = 0;
    ui_again();
}

/* ---- the Position Bar (patch/coverflow_position.c, docs/internals.md#cover-flow-browsing-position) ----
 * With [Q2POD] CFPOSITION 1 (config_cf_position), the covers' place as a 9 x 4 px grey thumb on a 2 px track as wide as
 * the facing cover, centred between the caption's foot and the page's: shown as the covers move, held POS_HOLD_US after
 * they stop, then faded over POS_FADE_US. The thumb goes from the first album at the left to the last at the right, at
 * the visual position wrapped where the shelf wraps; with one album or none there is no bar. */
#define POS_THUMB_W 9
#define POS_THUMB_H 4
#define POS_STRIP_H 8
#define POS_HOLD_US 800000u
#define POS_FADE_US 300000u
static struct {
    double pos;    /* the position last seen */
    uint64_t moved; /* when it last changed */
    int x, alpha;  /* the thumb's offset along the track, and the bar's opacity, 0 to 255, as drawn */
} pb;
static int pb_mid(void) { return FRAME_Y + (cfs.text_y + cfs.artist_y + CAP_ARTIST_H + cfs.view_h) / 2; }
static rect_t pb_rect(void) { return (rect_t){ (CF_VIEW_W - ART_SIZE) / 2, pb_mid() - POS_STRIP_H / 2, ART_SIZE, POS_STRIP_H }; }
/* a pass: the bar's offset and opacity from the covers' place and the time since it moved; marks its strip on a change */
static void pb_step(void) {
    if (!config_cf_position() || cf.n <= 1) {
        if (pb.alpha) ui_mark(pb_rect());
        pb.alpha = 0, pb.pos = cf.pos;
        return;
    }
    double p = cf.pos - floor((cf.pos + .5) / cf.n) * cf.n; /* where the shelf wraps (wrap_at) */
    p = p < 0 ? 0 : p > cf.n - 1 ? cf.n - 1 : p;
    int x = (int)(p * (ART_SIZE - POS_THUMB_W) / (cf.n - 1) + .5);
    uint64_t t = ui_time();
    if (cf.pos != pb.pos) pb.pos = cf.pos, pb.moved = t | 1;
    uint64_t age = pb.moved ? t - pb.moved : POS_HOLD_US + POS_FADE_US;
    int alpha = age <= POS_HOLD_US ? 255 : age < POS_HOLD_US + POS_FADE_US ? (int)(255 * (POS_HOLD_US + POS_FADE_US - age) / POS_FADE_US) : 0;
    if (alpha != pb.alpha || (alpha && x != pb.x)) ui_mark(pb_rect());
    pb.alpha = alpha, pb.x = x;
    if (alpha) ui_wake_ms(alpha == 255 ? (unsigned)((pb.moved + POS_HOLD_US - t) / 1000u) + 1 : 16); /* to fade it with nothing moving */
}
static void pb_draw(void) {
    if (!pb.alpha) return;
    rect_t r = pb_rect();
    float a = (float)pb.alpha / 255, mid = (float)pb_mid();
    fill_round((rectf_t){ (float)r.x, mid - 1, (float)r.w, 2 }, 0, 0, ui_light ? 0xb4b9c0 : 0x444444, a, 0);
    /* a short flat grey pill, its first and last rows a pixel in at each end */
    uint32_t ink = ui_light ? 0x808080 : 0xaaaaaa;
    for (int j = 0; j < POS_THUMB_H; ++j) {
        int inset = j == 0 || j == POS_THUMB_H - 1;
        fill_round((rectf_t){ (float)(r.x + pb.x + inset), mid - POS_THUMB_H / 2.0f + (float)j, (float)(POS_THUMB_W - 2 * inset), 1 }, 0, 0,
                   ink, a * 220 / 255, 0);
    }
}

static void *open(void *arg) {
    (void)arg;
    memset(&cf, 0, sizeof cf);
    memset(&th, 0, sizeof th);
    memset(&tc, 0, sizeof tc);
    memset(&pb, 0, sizeof pb); /* shown at the first move, not as the page opens */
    cf_restyle();
    cf_corners();
    cf.n = cf_scope_n >= 0 ? cf_scope_n : lib_groups(LIB_ALBUM);
    cf.frame = calloc((size_t)CF_VIEW_W * (size_t)cfs.view_h, 4);
    cf.f.d = cf.frame, cf.f.pitch = CF_VIEW_W;
    cf.at = ui_time(), cf.open = 1, cf.drawn_valid = 0;
    cap.g = -1;
    if (cf.n) ring_ask(0), cap_name(wrap(0));
    return &cf;
}
static void close(void *st) {
    (void)st;
    free(cf.frame);
    cf.frame = 0, cf.open = 0;
    cf_scope_n = -1; /* the next open is the library's again */
}

static void event(void *st, const input_t *e) {
    (void)st;
    if (e->type == IN_TICK && cf.n) {
        cf.ticks += e->value; /* a thumb's travel if a tug follows it (thumb_tug), else the step's ticks */
        ui_again();
    } else if (e->type == IN_TUG && cf.n && !tc.down)
        thumb_tug(e->share);
    else if (e->type >= IN_TOUCH_DOWN && cf.n)
        touch(e);
    else if (e->type == IN_KEY_UP && e->value == KEY_UI_CENTRE && cf.n) {
        if (th.on) /* lands at once on the album named, then opens it (coverflow_wheel_land) */
            cf.goal = cf.pos = (double)th_aim(), cf.vel = 0, th.on = 0, th.arch = 0, cf.stale = 1;
        else if (cf.gl.on) /* a glide's album, at once */
            cf.goal = cf.pos = cf.gl.to, cf.vel = 0, cf.gl.on = 0, cf.stale = 1;
        group_songs_push(LIB_ALBUM, wrap(centre()));
    } else if (e->type == IN_KEY_UP && e->value == KEY_UI_RETURN)
        ui_pop();
}

/* the follow (docs/internals.md#coverflow-step): the position to `to` critically damped by tau_ms, exact for any step */
static void follow(double dt, double tau_ms, double to) {
    double w = 1000.0 / tau_ms, y = cf.pos - to, b = cf.vel + w * y, q = y + b * dt, e = exp(-w * dt);
    cf.pos = to + q * e;
    cf.vel = (b - w * q) * e;
}

/* ticks with no tug after them (a script's, a remote's): each moves the goal the lists' momentum's step, the covers
 * following by FOLLOW_TAU_MS; a thumb's covers landing first */
static void ticks_take(void) {
    int n = cf.ticks, dir = n > 0 ? 1 : -1;
    cf.ticks = 0;
    if (th.on) cf.goal = (double)th_aim(), th.on = 0, th.arch = 0;
    cf.gl.on = 0; /* a touch's glide taken over, its goal kept and its speed carried on */
    /* from rest the run starts a refresh before this frame's time, so the frame that takes the tick moves */
    if (cf.pos == cf.goal && cf.vel == 0) cf.at = ui_time() - fb_refresh_us();
    for (int i = 0; i < abs(n); ++i) cf.goal += dir * wheel_accel(&cf.wa, &cf, dir, (unsigned)(ui_time() / 1000), 0);
    if (!list_motion) cf.pos = cf.goal, cf.vel = 0;
    ui_click(0);
}

static void step(void *st) {
    (void)st;
    if (cf.ticks) ticks_take();
    uint64_t now = ui_time();
    double dt = (double)(now - cf.at) / 1e6;
    cf.at = now;
    if (th.on)
        th_step();
    else if (cf.gl.on)
        glide_step();
    else if (tc.down)
        ; /* a finger holds them */
    else if (cf.pos != cf.goal || cf.vel != 0) {
        follow(dt > 0.1 ? 0.1 : dt, FOLLOW_TAU_MS, cf.goal);
        if (fabs(cf.pos - cf.goal) < FOLLOW_REST && fabs(cf.vel) < 0.05) cf.pos = cf.goal, cf.vel = 0;
        if (cf.pos != cf.goal) ui_again();
    }
    pb_step();
    if (!cf.frame || !cf.n) return;
    long c = centre();
    /* the album nearest the middle, as the frame drawn has it (patch/coverflow.c retitle); the thumb's aim while it
     * holds the covers (th_named) */
    cap_name(wrap(th.on ? th_aim() : c));
    cap_run();
    if (c != cf.ring_c || art_seq() != cf.ring_seq) ring_ask(c), cf.stale = 1;
    int frac = (int)floor((cf.pos - (double)c) * CF_ONE);
    if (frac >= CF_ONE / 2) frac = CF_ONE / 2 - 1;
    if (cf.drawn_valid && !cf.stale && cf.drawn_c == c && cf.drawn_frac == frac && cf.drawn_light == ui_light &&
        cf.drawn_arch == th.arch)
        return;
    cf_paper = ui_light ? tok(TOK_CANVAS) : 0;
    rect_t was = { 0, FRAME_Y + cf.band0, CF_VIEW_W, cf.band1 - cf.band0 };
    shelf_render(&cf.f, frac, th.arch, cf.ring);
    cf.band0 = cf.f.m0, cf.band1 = cf.f.m1;
    rect_t band = { 0, FRAME_Y + cf.band0, CF_VIEW_W, cf.band1 - cf.band0 };
    if (!cf.drawn_valid || cf.drawn_light != ui_light) /* the whole frame: what was drawn before it is not known */
        ui_mark((rect_t){ 0, FRAME_Y, CF_VIEW_W, cfs.view_h });
    else /* the rows drawn then and now: the changed band */
        if (was.h || band.h) ui_mark(!was.h ? band : !band.h ? was : rect_union(was, band));
    cf.drawn_c = c, cf.drawn_frac = frac, cf.drawn_light = ui_light, cf.drawn_arch = th.arch, cf.drawn_valid = 1;
    cf.stale = 0;
}

static void draw(void *st, rect_t r) {
    (void)st;
    uint32_t ground = tok(TOK_CANVAS);
    fill(r, ground);
    if (!cf.frame || !cf.drawn_valid) return cap_draw(), pb_draw();
    rect_t band = { 0, FRAME_Y + cf.band0, CF_VIEW_W, cf.band1 - cf.band0 }, c;
    if (!rect_meet(band, r, &c) || !rect_meet(c, clip_get(), &c)) return cap_draw(), pb_draw();
    for (int y = c.y; y < c.y + c.h; ++y)
        memcpy(canvas + y * SCREEN_W + c.x, cf.frame + (y - FRAME_Y) * CF_VIEW_W + c.x, (size_t)c.w * 4);
    cap_draw(); /* over the band: the caption's rows meet the covers' reflections */
    pb_draw();
}

static int where(void *st, char *name, size_t room) {
    (void)st;
    snprintf(name, room, "coverflow");
    return cf.n ? wrap_at(whole(cf.goal)) : -1;
}
static void select_album(void *st, int sel) {
    (void)st;
    if (sel < 0 || sel >= cf.n) return;
    cf.goal = sel, cf.pos = sel, cf.vel = 0, cf.stale = 1, th.on = 0, th.arch = 0, cf.gl.on = 0, tc.down = 0;
}
/* The library read again (docs/ui-rewrite.md#reading-it-again). Before the swap the album at the centre, and a
 * Ratings shelf's albums each, are kept by their first songs' ids (Q2LIB/1's `first`); after it the shelf is the new
 * library's albums in lib.c's order, or the Ratings albums found again (one gone left off), and it rests on the album
 * it was on, at the shelf's first album when that is gone. The caption and the ring are made again. */
static int cf_kept, cf_scope_first[CF_SCOPE_MAX];
static void relib(void *st, int phase) {
    (void)st;
    if (!phase) {
        cf_kept = cf.n ? lib_group_first(LIB_ALBUM, wrap(th.on ? th_aim() : whole(cf.goal))) : 0;
        for (int i = 0; i < cf_scope_n; ++i) cf_scope_first[i] = lib_group_first(LIB_ALBUM, cf_scope[i]);
        return;
    }
    if (cf_scope_n >= 0) {
        int n = 0;
        for (int i = 0; i < cf_scope_n; ++i) {
            int g = lib_group_by_first(LIB_ALBUM, cf_scope_first[i]);
            if (g >= 0) cf_scope[n++] = g;
        }
        cf_scope_n = n;
    }
    cf.n = cf_scope_n >= 0 ? cf_scope_n : lib_groups(LIB_ALBUM);
    int g = lib_group_by_first(LIB_ALBUM, cf_kept), at = 0;
    if (g >= 0 && cf_scope_n < 0) at = g;
    for (int i = 0; g >= 0 && i < cf_scope_n; ++i)
        if (cf_scope[i] == g) at = i;
    cf.goal = cf.pos = at, cf.vel = 0, cf.ticks = 0, th.on = 0, th.arch = 0, cf.gl.on = 0, tc.down = 0;
    cf.stale = 1, cf.drawn_valid = 0;
    cap.g = -1; /* named again at the next step, from the new library's words */
    if (cf.n) ring_ask(at), cap_name(wrap(at));
    ui_again();
}
static int trace(void *st, char *out, size_t room) {
    (void)st;
    return snprintf(out, room, "sel=%d pos=%.4f goal=%.4f vel=%.3f albums=%d covers=%d band0=%d band1=%d named=%d thumb=%d dir=%d arch=%.3f touch=%d posbar=%d posx=%d",
                    cf.n ? wrap_at(centre()) : -1, cf.pos, cf.goal, cf.vel, cf.n, cf.covers, FRAME_Y + cf.band0, FRAME_Y + cf.band1,
                    cap.g, th.on, th.dir, th.arch, tc.down, pb.alpha, pb.x);
}

const ui_page page_coverflow = { .name = "coverflow", .open = open, .event = event, .step = step, .draw = draw,
                                 .close = close, .where = where, .select = select_album, .trace = trace, .relib = relib };
void coverflow_push(void) { ui_push(&page_coverflow, 0); }
void coverflow_push_albums(const int *groups, int n) {
    cf_scope_n = n < 0 ? 0 : n > CF_SCOPE_MAX ? CF_SCOPE_MAX : n;
    memcpy(cf_scope, groups, (size_t)cf_scope_n * sizeof *cf_scope);
    ui_push(&page_coverflow, 0);
}
