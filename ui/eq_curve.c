/* The EQ's response for page_eq.c's band graph, by the payload's own engine: patch/peq.c's peq_compile and
 * peq_response, compiled in as the player compiles them (PEQ_HOST), so the curve is today's (patch/peq_ui.c curve)
 * for the same bands. */
#include <math.h>

#include "eq_curve.h"
#include "peq.h"

void eq_curve(const peq_preset *p, int w, float *left, float *right) {
    peq_engine e;
    int ok = peq_compile(p, 48000, &e);
    for (int x = 0; x < w; ++x) {
        double l = 1, r = 1;
        if (ok) peq_response(&e, 48000, 20 * pow(1000, x / (w - 1.0)), &l, &r);
        left[x] = (float)decibels(l), right[x] = (float)decibels(r);
    }
}
