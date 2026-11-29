#ifndef Q2UI_EQ_CURVE_H
#define Q2UI_EQ_CURVE_H
#include "../patch/peq_types.h"
/* p's response in dB, left and right, at w frequencies from 20 Hz to 20 kHz evenly on a log scale,
 * as the payload's graph samples it (patch/peq_ui.c curve: 48 kHz, one a column); flat 0 dB for
 * bands it cannot play */
void eq_curve(const peq_preset *p, int w, float *left, float *right);
#endif
