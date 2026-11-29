/* A stand-in ENG_RAW game for the raw wheel's path under test (test/ui.py `games`, `--page rawgame`): no game compiled
 * into q2ui is ENG_RAW yet (docs/ui-rewrite.md#games). It sums what the host gives it, the frame's travel (the wheel,
 * clockwise positive) and the ticks (none, for an ENG_RAW game), and shows both in the page's trace. Keeps nothing, so
 * it writes no file. */
#include <stdio.h>

#include "../patch/engine.h"
#include "q2ui.h"

struct rawtest {
    int sum, ticks, frames, last; /* travel and ticks summed; the steps that had either; the last such step's travel */
};

static void init(void *state, int h) { (void)state, (void)h; }

static int step(void *state, const struct eng_input *in) {
    struct rawtest *s = state;
    s->sum += in->wheel, s->ticks += in->ticks;
    if (in->wheel || in->ticks) ++s->frames, s->last = in->wheel;
    return 0;
}

static void draw(const void *state, struct eng_surface *s) {
    (void)state;
    eng_fill(s, 0, 0, s->w, s->h, 0x101820);
}

static void pause_(void *state) { (void)state; }

const struct eng_game eng_rawtest = { "Raw Wheel", sizeof(struct rawtest), ENG_RAW | ENG_STILL | ENG_FULL, init, step,
                                      draw,        pause_,                 "rawtest",                       "Test",
                                      0,           0 };

/* the page's trace line's tail */
int rawtest_trace(char *out, size_t room) {
    const struct rawtest *s = eng_host_state();
    return s ? snprintf(out, room, " wsum=%d wticks=%d wframes=%d wlast=%d", s->sum, s->ticks, s->frames, s->last) : 0;
}
