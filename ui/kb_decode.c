/* Which key a finger meant (docs/ui-rewrite.md#text-entry, "The decoder"): the QWERTY keyboard's reading of a touch
 * on keys smaller than a thumb's spread (ui/kb_qwerty.c). No drawing and no state of the page's here, so a test
 * drives it alone (ui/test_engine.c --kbsim, test/ui.py kbdecode).
 *
 * The touch model: a finger aiming at a key lands off its middle by a fixed amount (thumbs land low and to one
 * side: the offset) plus a spread, normal and the same for every key, sx across and sy down (px). So the touch's
 * likelihood under key k is a normal about k's middle moved by the offset; a key wider or taller than a letter's is
 * a run of letter-sized targets, so only the part of the miss past its inner box counts.
 *
 * The prior: how likely each key is before the touch, from what is being typed (ui/kb_prior.c: Search's from the
 * library, a name's from English, none for a password or a number). The key decoded is the one with the most
 * likelihood times prior^weight. That moves the line between two keys toward the less likely one, which is all
 * "resizing the hit targets" is; the keys are drawn where they always are.
 *
 * The guard: a touch that lands in a key's core, the middle `core` of its half-width and half-height once the
 * offset is taken off, is that key whatever the prior says, so no key is ever out of reach and a deliberate press
 * types what it is on.
 *
 * The offset is learnt as typing goes (kd_learn): each accepted touch's miss from its key's middle moves a running
 * mean, kept within KD_OFFSET_MAX, added to the model's starting offset. It holds two numbers and a count, never a
 * character, and the keyboard keeps them from one text to the next while q2ui runs (kb_qwerty.c), in memory alone. */
#include <math.h>

#include "kb.h"

#define KD_OFFSET_MAX 14.0f /* px either way, about 1.5 mm: a learnt offset past it is a run of errors, not a thumb */
#define KD_LEARN_RATE 0.02f /* a touch's share of the running mean, once the plain mean's share has fallen to it */
#define KD_LEARN_WARM 6     /* touches the mean starts as if it had behind it, at no offset */

/* The touch model's start: the spread 1.5 mm, FFitts' law's absolute precision of a finger (Bi, Li and Zhai, CHI
 * 2013), a little more down than across; the offset 0.6 mm down, thumbs landing low (Azenkot and Zhai, MobileHCI
 * 2012; Henze, Rukzio and Boll, MobileHCI 2011), none across until typing teaches one, since which side depends on
 * the hand. All to be tuned from the owner's own taps (--kb-trace). The offset learnt is kept here from one text
 * to the next, and from one keyboard to another (the thumb is the same), while q2ui runs. */
#define PX_MM 9.3f
#define SIGMA_X (1.5f * PX_MM)
#define SIGMA_Y (1.6f * PX_MM)
#define OFFSET_Y (0.6f * PX_MM)
#define CORE 0.30f
#define PRIOR_WEIGHT 1.0f
static struct {
    float x, y;
    int n;
} learnt;
void kd_start(kd_model *m) {
    *m = (kd_model){ .sx = SIGMA_X, .sy = SIGMA_Y, .ox = 0, .oy = OFFSET_Y, .core = CORE, .weight = PRIOR_WEIGHT,
                     .lx = learnt.x, .ly = learnt.y, .ln = learnt.n };
}
void kd_keep(const kd_model *m) { learnt.x = m->lx, learnt.y = m->ly, learnt.n = m->ln; }

/* the key whose box holds the touch, else the nearest box: plain hit testing, what the decoder is measured against */
int kd_nearest(const kd_layout *L, float x, float y) {
    int best = -1;
    float least = 0;
    for (int k = 0; k < L->n; ++k) {
        float dx = fabsf(x - L->cx[k]) - L->hw[k], dy = fabsf(y - L->cy[k]) - L->hh[k];
        dx = dx > 0 ? dx : 0, dy = dy > 0 ? dy : 0;
        float d = dx * dx + dy * dy;
        if (best < 0 || d < least) best = k, least = d;
    }
    return best;
}

int kd_decode(const kd_layout *L, const kd_model *m, float x, float y, const float *logp) {
    float tx = x - m->ox - m->lx, ty = y - m->oy - m->ly; /* where it was aimed, by the model */
    int best = -1;
    float most = 0;
    for (int k = 0; k < L->n; ++k) {
        float dx = fabsf(tx - L->cx[k]), dy = fabsf(ty - L->cy[k]);
        /* the guard: inside the key's core */
        if (dx <= L->hw[k] - (1 - m->core) * L->unit_hw && dy <= L->hh[k] - (1 - m->core) * L->unit_hh) return k;
        dx -= L->hw[k] - L->unit_hw, dy -= L->hh[k] - L->unit_hh; /* past the inner box of a key larger than a letter's */
        dx = dx > 0 ? dx : 0, dy = dy > 0 ? dy : 0;
        float score = -(dx * dx) / (2 * m->sx * m->sx) - (dy * dy) / (2 * m->sy * m->sy) + (logp ? m->weight * logp[k] : 0);
        if (best < 0 || score > most) best = k, most = score;
    }
    return best;
}

void kd_learn(kd_model *m, const kd_layout *L, int key, float x, float y) {
    if (key < 0 || key >= L->n || L->hw[key] > L->unit_hw * 1.01f || L->hh[key] > L->unit_hh * 1.01f) return; /* a letter-sized key's alone */
    float rx = x - m->ox - L->cx[key], ry = y - m->oy - L->cy[key];
    /* only a touch inside the key's own box, as the offset so far places it: one read onto a key by the prior from a
     * neighbour's box would teach the miss, not the thumb */
    if (fabsf(rx - m->lx) > L->unit_hw || fabsf(ry - m->ly) > L->unit_hh) return;
    float rate = 1.0f / (float)(m->ln + KD_LEARN_WARM);
    if (rate < KD_LEARN_RATE) rate = KD_LEARN_RATE;
    m->lx += (rx - m->lx) * rate, m->ly += (ry - m->ly) * rate;
    m->lx = m->lx > KD_OFFSET_MAX ? KD_OFFSET_MAX : m->lx < -KD_OFFSET_MAX ? -KD_OFFSET_MAX : m->lx;
    m->ly = m->ly > KD_OFFSET_MAX ? KD_OFFSET_MAX : m->ly < -KD_OFFSET_MAX ? -KD_OFFSET_MAX : m->ly;
    ++m->ln;
}
