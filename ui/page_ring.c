/* The wheel's raw reading, by eye and for a script (docs/ui-rewrite.md#input): the one page that asks for IN_RING
 * and nothing else. A dot goes round a circle with the thumb, the ring's place 1 at the top and falling clockwise
 * (which way the Q2's ring counts from where is not in the code: the card is how it is read off one), and under
 * the place in figures the travel of the last report and the reports and ticks counted since the card opened.
 * Centre stops the card asking for the ring and starts it again (ui_ring_ask), the dot grey while it does not ask.
 * Return leaves. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "q2ui.h"

#define CX (SCREEN_W / 2)
#define CY 176
#define R 96

typedef struct {
    int at, on, travel; /* the last report's: the place (0 before any), a thumb on the ring, its travel */
    int reports, sum, ticks, tick_sum; /* reports and their travel added up; ticks and their values added up */
    unsigned ms;                       /* the last report's stamp */
    int deaf;                          /* Centre stopped the card asking */
} ring_st;

static void event(void *st, const input_t *e) {
    ring_st *s = st;
    if (e->type == IN_KEY_UP && e->value == KEY_UI_RETURN) {
        ui_pop();
        return;
    }
    if (e->type == IN_KEY_UP && e->value == KEY_UI_CENTRE) ui_ring_ask(s->deaf), s->deaf = !s->deaf, s->on = 0;
    if (e->type == IN_TICK) ++s->ticks, s->tick_sum += e->value;
    if (e->type == IN_RING) s->at = e->x, s->on = e->value, s->travel = e->y, s->sum += e->y, s->ms = e->ms, ++s->reports;
    if (e->type != IN_TUG) ui_mark((rect_t){ 0, status_rect().h, SCREEN_W, SCREEN_H - status_rect().h });
}

static void line(const char *text, int face, int px, float mid, uint32_t rgb) {
    run_t r;
    run_make(&r, face, px, text, SCREEN_W);
    run_draw(&r, CX - r.w / 2, mid - px / 2.0f, rgb, 256);
}
static void draw(void *st, rect_t r) {
    const ring_st *s = st;
    char text[48];
    fill(r, tok(TOK_CANVAS));
    fill_disc(CX, CY, R + 2, tok(TOK_RAISED), 1);
    fill_disc(CX, CY, R - 2, tok(TOK_CANVAS), 1);
    if (s->at) {
        float a = -3.14159265f / 2 - (float)(s->at - 1) * 2 * 3.14159265f / WHEEL_TURN;
        fill_disc(CX + R * cosf(a), CY + R * sinf(a), 9, s->on ? RGB_ACCENT : tok(TOK_TERTIARY), 1);
    }
    snprintf(text, sizeof text, "%d", s->at);
    line(s->at ? text : "-", FACE_MEDIUM, TYPE(34), CY - 14, tok(TOK_PRIMARY));
    snprintf(text, sizeof text, "%+d", s->travel);
    line(text, FACE_REGULAR, TYPE(17), CY + 18, tok(TOK_SECONDARY));
    snprintf(text, sizeof text, "%d reports  %d ticks", s->reports, s->ticks);
    line(text, FACE_REGULAR, TYPE(13), CY + 44, tok(TOK_TERTIARY));
}
static void *open(void *arg) { return (void)arg, calloc(1, sizeof(ring_st)); }
/* "sel=0 ring=X on=B travel=T sum=S reports=N ms=MS ticks=K ticksum=V" */
static int trace(void *st, char *out, size_t room) {
    const ring_st *s = st;
    return snprintf(out, room, "sel=0 ring=%d on=%d travel=%d sum=%d reports=%d ms=%u ticks=%d ticksum=%d", s->at, s->on, s->travel,
                    s->sum, s->reports, s->ms, s->ticks, s->tick_sum);
}
const ui_page page_ring = { .name = "ring", .open = open, .event = event, .draw = draw, .close = free, .trace = trace, .ring = 1 };
