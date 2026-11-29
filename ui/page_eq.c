/* Settings > Playback > EQ on Vamp OS: q2ui's own of today's EQ page (patch/peq_ui.c peq_page_init,
 * at stock's playset/equalizer_page; docs/internals.md#parametric-eq, #3eq), where Vamp OS has no
 * demo to open it. Everything is Q2PLAY/1's EQ words (VampOS's docs/platform/playback.md, `eq
 * state` to `eq preset ...`; docs/playd.md, EQ bands and presets), each applied by q2playd at once:
 * so there is no draft and no Apply row, and each step of a control sends one word, its value
 * clamped here to the range the service takes. The page opens with `eq state`'s answer, as Most
 * Played opens with `plays`', and only while Q2PLAY/1's caps name eq-state; a row whose word caps
 * lacks shows its value and toasts NOT_YET.
 *
 * The page is today's two tabs, Simple and Advanced, as a segmented control under the status row
 * (patch/slider_page.c eq_tabs_paint, docs/oled-design.md#tabs), the open tab's rows under it. It
 * opens on the tab last open, Simple at boot; the wheel reaches the tabs up from a tab's first row,
 * opens each tab as it gets there, and goes into Advanced's rows past it; Previous, Next and a tap
 * on a half open the other (patch/peq_ui.c eq_key).
 *
 * Simple (the 3EQ), on Low as it opens, as today's: Enabled (on while any EQ plays; on `eq mode
 * 3eq`, off `eq mode off`), Presets (stock's eight, `eq preset list`'s stock= lines; a pick is `eq
 * preset load stock=NAME` then `eq mode peq`, played at once as today's Simple plays it, back on
 * Simple; its value the PEQ's name while the PEQ plays, "Advanced" unnamed), Reset (the three gains
 * to 0: `eq 3eq 0 0 0`, sent only when one is not 0), then under the rows Low, Mid and High,
 * today's vertical sliders (slider_page.c eq_rows_paint, docs/oled-design.md Progress and sliders;
 * sliders_draw): the wheel moves between them, Centre holds one and the wheel then steps it, -6 to
 * 6 dB in 0.5 steps, `eq 3eq L M H` a step, and a finger sets one to its height; a step while the
 * PEQ plays turns the 3EQ on, as q2playd's 3EQ takes over. Advanced, the PEQ's, under the band
 * graph:
 *
 *  - Reset to defaults, on the danger card first (it opens on Cancel), `eq reset`: today's Reset
 * fills the draft, which Apply plays, and here there is no Apply to stop it.
 *  - Enabled (on while the PEQ plays; on `eq mode peq`, off `eq mode off`).
 *  - EQ per Output: [Q2POD] EQOUTPUT as its value; Centre toasts NOT_YET and sends nothing (q2playd
 * has no swap: VampOS's docs/playd.md, EQ bands and presets).
 *  - Balance (-12 to 12 dB in 0.5 steps, `eq balance B`; "R 1" is the left 1 dB quieter, as
 * today's "R 1.0 dB" says it; a slider's value holds no unit, see db()) and Preamp (Auto past +12,
 * then 12 to -24 dB in 0.5 steps, `eq preamp P|auto`): inline sliders where today's pickers are.
 * ponytail: Auto shows no cut, as `eq state` names Auto's dB only as `preamp=`, which its docs do
 * not say is the cut; today's row reads "Auto
 * (-3.5 dB)".
 *  - Presets (the PEQ's name as its value): Stock presets, Save editor preset (the letter strip, a
 * free "Manual NN" typed for it; `eq preset save NAME`, and `err exists` the danger card's Replace,
 * then `... replace`), Rename a preset (its list, then the strip: `eq preset rename OLD NEW`),
 * Delete a preset (its list, then the danger card: `eq preset delete NAME`), then the card's
 * presets, a pick `eq preset load card=NAME` (the mode kept, as today's Apply keeps it). A load
 * says what it left out as today's toast does ("Loaded; skipped Device, 2 more"), a file that does
 * not read "Line 4: why".
 *  - The bands, today's ten and one past the last in use, up to 30: "3  Peaking 125 Hz" and its
 * gain, "On" for a gainless type, "Off"; each its page of Band (`eq band I on=0|1`), Channels while
 * on (Both, Left, Right a press, `on=1..3`), Type (its page of eight, `type=T`, a Q over 10 brought
 * down off a notch), Frequency (20 to 20,000 Hz, 1 Hz a step under 100, 10 under 1,000, 100 under
 * 10,000, then 1,000: today's Raise and Lower over its Step), Gain (peaking and shelves alone, -24
 * to 24 dB in 0.5 steps, turning an off band on), and Q (0.1 to 10 in 0.05 steps, a notch's to 30),
 * the last three inline sliders; Centre held on Frequency or Q types it on the letter strip's
 * number mode (typed_done), as today's keyboard on its 123 page.
 *
 * Words go down api.c's one connection (api_play_send), so q2playd takes them in the order turned;
 * an answer whose page acts on it (state, the presets, a load, save, rename, delete, reset) is
 * play_ask's, on a connection of its own. Advanced's rows are headed by today's band graph
 * (graph_draw), the response worked out by the payload's own engine (eq_curve.c) from `eq state`'s
 * bands. ponytail: the graph is not over a band's page, as today's is, the band's page being a list
 * of its own here. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "eq_curve.h"
#include "q2ui.h"

#define NOT_YET "Not on VampOS yet" /* ui/main.c ui_demo_page's */
#define EQ_BANDS 30                 /* q2playd's bands, 0 to 29 */
#define EQ_ALWAYS 10                /* the rows always shown; past them one past the last in use */
#define EQ_NAMES 64                 /* the card's presets listed, at most */
#define EQ_NAME 65                  /* a preset's name, the strip's STRIP_MAX and its end */
#define EQ_STOCKS 8

enum { M_OFF, M_3EQ, M_PEQ };
enum {
    C_STATE = 1,
    C_MODE = 2,
    C_BAND = 4,
    C_PREAMP = 8,
    C_BALANCE = 16,
    C_3EQ = 32,
    C_RESET = 64,
    C_PRESET = 128
};
static const char *const cap_words[] = { "eq-state",   "eq-mode", "eq-band",  "eq-preamp",
                                         "eq-balance", "eq-3eq",  "eq-reset", "eq-preset" };
static const char *const types[] = {
    "Peaking", "Low shelf", "High shelf", "Low pass", "High pass", "Band pass", "Notch", "All pass"
}; /* peq_ui.c's, type 0 to 7 */
#define GAINED(t) ((t) <= 2) /* peaking and shelves alone take a gain */

typedef struct {
    int on, type, gain; /* on 0 off, 1 both, 2 left, 3 right; gain in half dB */
    double freq, q;
} band_t;
typedef struct {
    int mode, preamp, autop, balance, count, low, mid, high; /* dB values in half dB */
    char name[EQ_NAME];
    band_t b[EQ_BANDS];
} eq_t;
static eq_t eq, got;
static unsigned caps;
static int stating, listing; /* an `eq state` or `eq preset list` asked and not answered */

static void defaults(eq_t *e) {
    static const double at[EQ_ALWAYS] = {
        31, 63, 125, 250, 500, 1000, 2000, 4000, 8000, 16000
    }; /* peq_default's */
    memset(e, 0, sizeof *e);
    e->count = EQ_ALWAYS, e->autop = 1;
    for (int i = 0; i < EQ_BANDS; ++i)
        e->b[i].freq = i < EQ_ALWAYS ? at[i] : 1000, e->b[i].q = 1.41;
}
static int half(const char *line, const char *key, int def) { /* a dB field in half dB */
    char v[24];
    if (!api_field(line, key, v, sizeof v)) return def;
    double d = strtod(v, 0) * 2;
    return (int)(d < 0 ? d - 0.5 : d + 0.5);
}
static double real(const char *line, const char *key, double def) {
    char v[24];
    return api_field(line, key, v, sizeof v) ? strtod(v, 0) : def;
}
static int whole(const char *line, const char *key, int def) {
    char v[24];
    return api_field(line, key, v, sizeof v) ? atoi(v) : def;
}
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static int has(unsigned c) { return (caps & c) == c; }
static int curve_stale =
    1; /* the band graph's curve is to be worked out again from eq (eqp_step) */
static void shown(void) {
    curve_stale = 1;
    list_rows_changed();
    ui_mark_all();
}
/* one word down api.c's connection, 0 sent */
static int say(const char *fmt, ...) {
    char w[200];
    va_list a;
    va_start(a, fmt);
    vsnprintf(w, sizeof w, fmt, a);
    va_end(a);
    return api_play_send(w);
}
static double qmax(int type) {
    return type == 6 ? 30 : 10;
} /* a notch's Q runs to 30 (PEQ_Q_MAX) */
static int shown_bands(void) { /* ten, then one past the last in use, at most 30 */
    int n = eq.count + 1 > EQ_ALWAYS ? eq.count + 1 : EQ_ALWAYS;
    return n > EQ_BANDS ? EQ_BANDS : n;
}

/* ---- `eq state` ---- */
static void simple_push(void);
static int state_said(void *ctx, const char *l) {
    if (l && !strncmp(l, "eq ", 3)) {
        char m[8] = "", name[EQ_NAME * 3];
        api_field(l, "mode", m, sizeof m);
        got.mode = !strcmp(m, "3eq") ? M_3EQ : !strcmp(m, "peq") ? M_PEQ : M_OFF;
        got.preamp = half(l, "preamp", 0), got.autop = whole(l, "auto", 1),
        got.balance = half(l, "balance", 0);
        got.count = clampi(whole(l, "bands", EQ_ALWAYS), 0, EQ_BANDS);
        api_field(l, "name", name, sizeof name) || (*name = 0);
        snprintf(got.name, sizeof got.name, "%s", name);
        return 0;
    }
    if (l && !strncmp(l, "band ", 5)) {
        int i = whole(l, "i", -1);
        if (i >= 0 && i < EQ_BANDS) {
            band_t *b = &got.b[i];
            b->on = clampi(whole(l, "on", 0), 0, 3), b->type = clampi(whole(l, "type", 0), 0, 7);
            b->freq = real(l, "freq", b->freq), b->gain = half(l, "gain", 0),
            b->q = real(l, "q", b->q);
        }
        return 0;
    }
    if (l && !strncmp(l, "eq3 ", 4)) {
        got.low = half(l, "low", 0), got.mid = half(l, "mid", 0), got.high = half(l, "high", 0);
        return 0;
    }
    stating = 0;
    if (!l || strcmp(l, "ok")) {
        if (ctx) notice_toast("EQ unavailable");
        return 1;
    }
    eq = got;
    if (ctx)
        simple_push();
    else
        shown();
    return 1;
}
static int ask_state(int open) {
    if (stating) return 0;
    defaults(&got);
    if (play_ask("eq state", state_said, (void *)(long)open)) return -1;
    stating = 1;
    return 0;
}
static void read_caps(void) {
    caps = 0;
    for (unsigned k = 0; k < sizeof cap_words / sizeof *cap_words; ++k)
        caps |= api_play_has(cap_words[k]) ? 1u << k : 0;
}

/* ---- the values as rows show them ---- */
/* An inline slider's value has the room of "+1.0 dB" (list.c SLIDER_END), so the dB sliders show
 * their number alone, as few digits as it takes ("+3.5", "-24", "0"), the row's title naming what
 * it is; today's pickers say "dB". So does Frequency, in Hz ("12500" where "12.5 kHz" would be cut
 * short) */
static char *db(char *s, size_t n, int h) {
    snprintf(s, n, h ? "%+g" : "0", h / 2.0);
    return s;
}
static char *balance_text(char *s, size_t n,
                          int h) { /* today's words: "R 1" the left 1 dB quieter */
    if (!h)
        snprintf(s, n, "Center");
    else
        snprintf(s, n, "%c %g", h > 0 ? 'R' : 'L', fabs(h / 2.0));
    return s;
}
static char *preamp_text(char *s, size_t n) {
    if (eq.autop)
        snprintf(s, n, "Auto");
    else
        snprintf(s, n, "%g", eq.preamp / 2.0);
    return s;
}
/* a slider's place in its range, 0 to 1 */
static float span(int h, int lo, int hi) { return (float)(h - lo) / (float)(hi - lo); }
static float freq_level(double f) { return (float)(log(f / 20) / log(1000)); }
static float q_level(double q, int type) { return (float)(log(q / 0.1) / log(qmax(type) / 0.1)); }

/* ---- the danger card's questions: Reset to defaults, Delete, Replace ---- */
static char asked_name[EQ_NAME];
static int asked_kind; /* the question on the card: A_RESET, A_DELETE or A_REPLACE */
enum {
    A_RESET = 1,
    A_DELETE,
    A_REPLACE,
    A_SAVE,
    A_RENAME
}; /* the last two a strip's, asking nothing first */
static void answered(int n);
static int list_presets(int then);
static int reset_said(void *ctx, const char *l) {
    (void)ctx;
    if (l && !strcmp(l, "ok"))
        ask_state(0);
    else
        notice_toast("Reset failed");
    return 1;
}
static int preset_said(void *ctx, const char *l) { /* save, rename, delete: ok or err, one line */
    int k = (int)(long)ctx;
    char said[EQ_NAME + 40];
    if (l && !strcmp(l, "ok")) {
        snprintf(said, sizeof said,
                 k == A_DELETE                   ? "Deleted %s; active EQ unchanged"
                 : k == A_REPLACE || k == A_SAVE ? "Saved as %s"
                                                 : "Renamed to %s",
                 asked_name);
        notice_toast(said);
        list_presets(0);
    } else if (l && !strcmp(l, "err exists") &&
               k == A_SAVE) { /* a save's name taken: Replace asks first */
        static const char *const rows[] = { "Cancel", "Replace" };
        char title[EQ_NAME + 16];
        snprintf(title, sizeof title, "Replace \"%s\"?", asked_name);
        asked_kind = A_REPLACE;
        notice_ask_local(title, "The preset of that name is saved over.", rows, 2, 0, 1, answered);
    } else if (l && !strcmp(l, "err exists"))
        notice_toast("A preset has that name");
    else
        notice_toast(k == A_DELETE   ? "Can't delete it"
                     : k == A_RENAME ? "Can't rename it"
                                     : "Save failed");
    return 1;
}
static void preset_word(const char *verb, const char *a, const char *b, int kind) {
    char ea[EQ_NAME * 3], eb[EQ_NAME * 3], cmd[EQ_NAME * 6 + 40];
    api_pct(a, ea, sizeof ea);
    if (b) api_pct(b, eb, sizeof eb);
    snprintf(cmd, sizeof cmd, "eq preset %s %s%s%s", verb, ea, b ? " " : "", b ? eb : "");
    if (play_ask(cmd, preset_said, (void *)(long)kind)) notice_toast("EQ unavailable");
}
static void answered(int n) {
    if (n != 2) return; /* Cancel, or the card withdrawn */
    if (asked_kind == A_RESET) {
        if (play_ask("eq reset", reset_said, 0)) notice_toast("EQ unavailable");
    } else if (asked_kind == A_DELETE)
        preset_word("delete", asked_name, 0, A_DELETE);
    else if (asked_kind == A_REPLACE)
        preset_word("save", asked_name, "replace", A_REPLACE);
}
static void ask(int kind, const char *name) {
    static const char *const del[] = { "Cancel", "Delete" }, *const reset[] = { "Cancel", "Reset" };
    char title[EQ_NAME + 16];
    asked_kind = kind;
    snprintf(asked_name, sizeof asked_name, "%s", name ? name : "");
    if (kind == A_RESET)
        notice_ask_local("Reset to defaults?", "Every band goes off and the preamp back to Auto.",
                         reset, 2, 0, 1, answered);
    else {
        snprintf(title, sizeof title, "Delete \"%s\"?", asked_name);
        notice_ask_local(title, "The EQ playing now stays as it is.", del, 2, 0, 1, answered);
    }
}

/* ---- the presets: `eq preset list`, then a page of them ---- */
static struct {
    int n, stocks;
    char card[EQ_NAMES][EQ_NAME], stock[EQ_STOCKS][EQ_NAME];
} pr, pr_got;
enum { THEN_REFRESH, THEN_PRESETS, THEN_SIMPLE_STOCK };
static void presets_push(void);
static void pick_push(int kind);
static int list_said(void *ctx, const char *l) {
    char v[EQ_NAME * 3];
    if (l && !strncmp(l, "preset ", 7)) {
        if (api_field(l, "card", v, sizeof v) && pr_got.n < EQ_NAMES)
            snprintf(pr_got.card[pr_got.n++], EQ_NAME, "%s", v);
        else if (api_field(l, "stock", v, sizeof v) && pr_got.stocks < EQ_STOCKS)
            snprintf(pr_got.stock[pr_got.stocks++], EQ_NAME, "%s", v);
        return 0;
    }
    listing = 0;
    if (!l || strcmp(l, "ok")) {
        notice_toast("Presets unavailable");
        return 1;
    }
    pr = pr_got;
    int then = (int)(long)ctx;
    if (then == THEN_PRESETS)
        presets_push();
    else if (then == THEN_SIMPLE_STOCK)
        pick_push(0);
    else
        shown();
    return 1;
}
static int list_presets(int then) {
    if (listing) return 0;
    pr_got.n = pr_got.stocks = 0;
    if (play_ask("eq preset list", list_said, (void *)(long)then))
        return notice_toast("Presets unavailable"), -1;
    listing = 1;
    return 0;
}
/* a load's answer, then the state again; the pages above the one to come back to go first */
static struct {
    void *on;         /* the page the pick was made on, still on top */
    int pops, simple; /* pages to pop; Simple's pick, which then plays the PEQ */
} loading;
static int load_said(void *ctx, const char *l) {
    (void)ctx;
    char said[64], what[60], why[60];
    if (l && !strncmp(l, "eq loaded", 9)) {
        int skipped = whole(l, "skipped", 0);
        api_field(l, "what", what, sizeof what) || (*what = 0);
        if (skipped == 1)
            snprintf(said, sizeof said, "Loaded; skipped %.17s", what);
        else if (skipped)
            snprintf(said, sizeof said, "Loaded; skipped %.17s, %d more", what, skipped - 1);
        if (skipped) notice_toast(said);
        if (loading.simple) say("eq mode peq");
        for (int k = 0; k < loading.pops && ui_top() == loading.on; ++k) ui_pop(), loading.on = 0;
        ask_state(0);
    } else if (l && api_field(l, "why", why, sizeof why)) {
        int line = whole(l, "line", 0);
        line ? snprintf(said, sizeof said, "Line %d: %s", line, why)
             : snprintf(said, sizeof said, "%s", why);
        notice_toast(said);
    } else
        notice_toast("No such preset");
    return 1;
}
static void load(const char *where, const char *name, int pops, int simple) {
    char enc[EQ_NAME * 3], cmd[EQ_NAME * 3 + 40];
    api_pct(name, enc, sizeof enc);
    snprintf(cmd, sizeof cmd, "eq preset load %s=%s", where, enc);
    loading.on = ui_top(), loading.pops = pops, loading.simple = simple;
    if (play_ask(cmd, load_said, 0)) notice_toast("EQ unavailable");
}

/* a name the strip gives: a file's on the card, so no slash, no dot first, not empty */
static int name_ok(const char *t) {
    return *t && *t != '.' && !strchr(t, '/') && strlen(t) < EQ_NAME;
}
static const char *save_done(const char *text) {
    if (!name_ok(text)) return "Can't use that name";
    snprintf(asked_name, sizeof asked_name, "%s", text);
    preset_word("save", text, 0, A_SAVE);
    return 0;
}
static char renaming[EQ_NAME];
static const char *rename_done(const char *text) {
    if (!name_ok(text)) return "Can't use that name";
    snprintf(asked_name, sizeof asked_name, "%s", text);
    preset_word("rename", renaming, text, A_RENAME);
    return 0;
}
static void strip_for(const char *text, const char *(*done)(const char *)) {
    strip_opts o = {
        .text = text, .max = EQ_NAME - 1, .label = "Name", .ret = STRIP_SAVE, .done = done
    };
    o.row_y = list_selected_y(list_page_list(ui_top()), &o.row_h);
    strip_edit(&o);
}

/* the pick pages: stock's eight (kind 0 from Simple, 1 from Presets), the card's to rename (2) or
 * delete (3) */
static int pick_kind;
static int pk_count(void *ctx) {
    (void)ctx;
    return pick_kind < 2 ? pr.stocks : pr.n ? pr.n : 1;
}
static void pk_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    if (pick_kind >= 2 && !pr.n) {
        out->title = "No presets found", out->flags = ROW_GREY;
        return;
    }
    out->title = pick_kind < 2 ? pr.stock[i] : pr.card[i];
}
static void pk_chosen(void *ctx, int i) {
    (void)ctx;
    if (pick_kind >= 2 && !pr.n) return;
    if (pick_kind < 2)
        load("stock", pr.stock[i], pick_kind ? 2 : 1, !pick_kind);
    else if (pick_kind == 2) {
        snprintf(renaming, sizeof renaming, "%s", pr.card[i]);
        strip_for(pr.card[i], rename_done);
    } else
        ask(A_DELETE, pr.card[i]);
}
static void pick_push(int kind) {
    pick_kind = kind;
    ui_source src = { .count = pk_count, .row = pk_row, .chosen = pk_chosen, .name = "eqpick" };
    ui_push(&list_page, &src);
}

enum { PR_STOCK, PR_SAVE, PR_RENAME, PR_DELETE, PR_ROWS };
static int ps_count(void *ctx) {
    (void)ctx;
    return PR_ROWS + pr.n;
}
static void ps_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    static const char *const titles[] = { "Stock presets", "Save editor preset", "Rename a preset",
                                          "Delete a preset" };
    out->title = i < PR_ROWS ? titles[i] : pr.card[i - PR_ROWS];
    out->flags = i < PR_ROWS && i != PR_SAVE ? ROW_CHEVRON : 0;
}
static void ps_chosen(void *ctx, int i) {
    (void)ctx;
    if (i == PR_STOCK)
        pick_push(1);
    else if (i == PR_RENAME)
        pick_push(2);
    else if (i == PR_DELETE)
        pick_push(3);
    else if (i == PR_SAVE) { /* today's Save writes Manual NN: the first one free is typed for it */
        char name[EQ_NAME] = "Manual 01";
        for (int k = 1, taken = 1; k < 100 && taken; ++k) {
            snprintf(name, sizeof name, "Manual %02d", k);
            taken = 0;
            for (int j = 0; j < pr.n; ++j) taken |= !strcmp(pr.card[j], name);
        }
        strip_for(name, save_done);
    } else
        load("card", pr.card[i - PR_ROWS], 1, 0);
}
static void presets_push(void) {
    ui_source src = { .count = ps_count, .row = ps_row, .chosen = ps_chosen, .name = "eqpresets" };
    ui_push(&list_page, &src);
}

/* ---- a band's page ---- */
static int band; /* the band whose page is open */
enum { B_HEAD, B_ON, B_CHANNELS, B_TYPE, B_FREQ, B_GAIN, B_Q };
static int b_kind(int i) {
    const band_t *b = &eq.b[band];
    for (int k = B_HEAD, at = 0; k <= B_Q; ++k) {
        if ((k == B_CHANNELS && !b->on) || (k == B_GAIN && !GAINED(b->type))) continue;
        if (at++ == i) return k;
    }
    return B_Q;
}
static int b_count(void *ctx) {
    (void)ctx;
    return 7 - !eq.b[band].on - !GAINED(eq.b[band].type);
}
/* a change to the band, counted as q2playd counts it: past the last in use, it is now in use */
static void touched(void) {
    if (eq.count <= band) eq.count = band + 1;
    shown();
}
static void b_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    static char head[16], freq[16], gain[16], q[16];
    const band_t *b = &eq.b[band];
    int slide = has(C_BAND) ? ROW_SLIDER : 0;
    switch (b_kind(i)) {
    case B_HEAD:
        snprintf(head, sizeof head, "Band %d", band + 1), out->title = head,
                                                          out->flags = ROW_HEADER;
        break;
    case B_ON:
        out->title = "Band", out->flags = ROW_SWITCH | (b->on ? ROW_ON : 0);
        break;
    case B_CHANNELS:
        out->title = "Channels",
        out->value = (const char *[]){ "", "Both", "Left", "Right" }[b->on];
        break;
    case B_TYPE:
        out->title = "Type", out->value = types[b->type], out->flags = ROW_CHEVRON;
        break;
    case B_FREQ:
        snprintf(freq, sizeof freq, "%.0f",
                 b->freq); /* in Hz, the unit left out as the dB sliders' */
        out->title = "Frequency", out->value = freq, out->flags = slide,
        out->level = freq_level(b->freq);
        break;
    case B_GAIN:
        out->title = "Gain", out->value = db(gain, sizeof gain, b->gain), out->flags = slide,
        out->level = span(b->gain, -48, 48);
        break;
    default:
        snprintf(q, sizeof q, "%.2f", b->q);
        out->title = "Q", out->value = q, out->flags = slide, out->level = q_level(b->q, b->type);
    }
}
static void types_push(void);
static void b_chosen(void *ctx, int i) {
    (void)ctx;
    band_t *b = &eq.b[band];
    int k = b_kind(i);
    if (k == B_HEAD) return;
    if (!has(C_BAND)) {
        notice_toast(NOT_YET);
        return;
    }
    if (k == B_TYPE)
        types_push();
    else if (k == B_ON && !say("eq band %d on=%d", band, !b->on))
        b->on = !b->on, touched();
    else if (k == B_CHANNELS && !say("eq band %d on=%d", band, b->on % 3 + 1))
        b->on = b->on % 3 + 1, touched();
}
/* Frequency or Q typed (Centre held on its row): the letter strip's number mode, the value selected
 * so the first key replaces it, as today's keyboard opens on its 123 page (peq_ui.c numbers);
 * submitted, clamped as a step is, one word */
static int typing; /* B_FREQ or B_Q */
static const char *typed_done(const char *text) {
    band_t *b = &eq.b[band];
    char *end;
    double v = strtod(text, &end);
    if (!*text || *end) return "Not a number";
    if (typing == B_FREQ) {
        v = v < 20 ? 20 : v > 20000 ? 20000 : v;
        if (v != b->freq && say("eq band %d freq=%g", band, v)) return "EQ unavailable";
        b->freq = v;
    } else {
        v = v < 0.1 ? 0.1 : v > qmax(b->type) ? qmax(b->type) : v;
        if (v != b->q && say("eq band %d q=%g", band, v)) return "EQ unavailable";
        b->q = v;
    }
    touched();
    return 0;
}
static void b_held(void *ctx, int i) {
    (void)ctx;
    static char text[16];
    const band_t *b = &eq.b[band];
    int k = b_kind(i);
    if (k != B_FREQ && k != B_Q) return;
    if (!has(C_BAND)) {
        notice_toast(NOT_YET);
        return;
    }
    typing = k;
    snprintf(text, sizeof text, k == B_FREQ ? "%.0f" : "%g", k == B_FREQ ? b->freq : b->q);
    strip_opts o = { .text = text,
                     .max = 8,
                     .label = k == B_FREQ ? "Frequency" : "Q",
                     .ret = STRIP_SAVE,
                     .done = typed_done,
                     .numbers = 1 };
    o.row_y = list_selected_y(list_page_list(ui_top()), &o.row_h);
    strip_edit(&o);
}
static double freq_step(double f) { return f < 100 ? 1 : f < 1000 ? 10 : f < 10000 ? 100 : 1000; }
static void b_adjust(void *ctx, int i, int steps) {
    (void)ctx;
    band_t *b = &eq.b[band];
    int k = b_kind(i);
    if (k == B_FREQ) {
        double f = b->freq;
        for (int n = 0; n < abs(steps); ++n) { /* each step on the grid of the decade it lands in */
            double s = freq_step(steps > 0 ? f : f - 0.5);
            f = (steps > 0 ? floor(f / s + 1e-9) + 1 : ceil(f / s - 1e-9) - 1) * s;
        }
        f = f < 20 ? 20 : f > 20000 ? 20000 : f;
        if (f != b->freq && !say("eq band %d freq=%g", band, f)) b->freq = f, touched();
    } else if (k == B_GAIN) {
        int h = clampi(b->gain + steps, -48, 48);
        if (h != b->gain && !say("eq band %d gain=%g", band, h / 2.0)) {
            b->gain = h;
            if (!b->on) b->on = 1; /* a gain turns an off band on, as q2playd's does */
            touched();
        }
    } else if (k == B_Q) {
        double q = round((b->q + steps * 0.05) * 100) / 100, top = qmax(b->type);
        q = q < 0.1 ? 0.1 : q > top ? top : q;
        if (q != b->q && !say("eq band %d q=%g", band, q)) b->q = q, touched();
    }
}
static void band_push(int i) {
    band = i;
    ui_source src = { .count = b_count,
                      .row = b_row,
                      .chosen = b_chosen,
                      .held = b_held,
                      .adjust = b_adjust,
                      .name = "eqband" };
    ui_push(&list_page, &src);
}
static int t_count(void *ctx) {
    (void)ctx;
    return 8;
}
static void t_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    out->title = types[i], out->flags = i == eq.b[band].type ? ROW_CHECK : 0;
}
static void t_chosen(void *ctx, int i) {
    (void)ctx;
    band_t *b = &eq.b[band];
    if (i == b->type || say("eq band %d type=%d", band, i)) return;
    b->type = i;
    if (b->q > qmax(i)) b->q = qmax(i); /* off a notch, a Q over 10 comes down to 10 */
    touched();
    ui_pop();
}
static void types_push(void) {
    ui_source src = { .count = t_count, .row = t_row, .chosen = t_chosen, .name = "eqtypes" };
    ui_push(&list_page, &src);
    ui_select_top(eq.b[band].type);
}

/* ---- Advanced: the PEQ ---- */
/* The band graph heads the list as rows of no words, never selected, and scrolls off with them
 * (patch/peq_ui.c graph_head: PEQ_GRAPH_H's 96 px in whole rows); graph_draw draws it over them.
 * Row i past them is GRAPH_ROWS + i. */
#define GRAPH_ROWS 3
enum { A_RESETROW, A_ENABLED, A_OUTPUT, A_BALANCE, A_PREAMP, A_PRESETS, A_BANDS };
static int a_count(void *ctx) {
    (void)ctx;
    return GRAPH_ROWS + A_BANDS + shown_bands();
}
static void a_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    if (i < GRAPH_ROWS) {
        out->title = "", out->flags = ROW_STILL;
        return;
    }
    i -= GRAPH_ROWS;
    static char bal[16], pre[16], title[EQ_BANDS][40], gain[EQ_BANDS][16];
    switch (i) {
    case A_RESETROW:
        out->title = "Reset to defaults";
        break;
    case A_ENABLED:
        out->title = "Enabled", out->flags = ROW_SWITCH | (eq.mode == M_PEQ ? ROW_ON : 0);
        break;
    case A_OUTPUT:
        out->title = "EQ per Output",
        out->value = config_int("Q2POD", "EQOUTPUT", 0) == 1 ? "On" : "Off";
        break;
    case A_BALANCE:
        out->title = "Balance", out->value = balance_text(bal, sizeof bal, eq.balance);
        out->flags = has(C_BALANCE) ? ROW_SLIDER : 0, out->level = span(eq.balance, -24, 24);
        break;
    case A_PREAMP: /* Auto at the top, past +12, as today's picker has it first */
        out->title = "Preamp", out->value = preamp_text(pre, sizeof pre);
        out->flags = has(C_PREAMP) ? ROW_SLIDER : 0,
        out->level = eq.autop ? 1 : span(eq.preamp, -48, 25);
        break;
    case A_PRESETS:
        out->title = "Presets", out->value = *eq.name ? eq.name : 0, out->flags = ROW_CHEVRON;
        break;
    default: {
        int k = i - A_BANDS;
        const band_t *b = &eq.b[k];
        snprintf(title[k], sizeof title[k], "%d  %s %.0f Hz%s", k + 1, types[b->type], b->freq,
                 (const char *[]){ "", "", " L", " R" }[b->on]);
        if (!b->on)
            snprintf(gain[k], sizeof gain[k], "Off");
        else if (!GAINED(b->type))
            snprintf(gain[k], sizeof gain[k], "On");
        else
            snprintf(gain[k], sizeof gain[k], "%+.1f dB", b->gain / 2.0);
        out->title = title[k], out->value = gain[k],
        out->flags = ROW_CHEVRON | (b->on ? 0 : ROW_DIM);
    }
    }
}
static void a_chosen(void *ctx, int i) {
    (void)ctx;
    static const unsigned need[] = { [A_RESETROW] = C_RESET,
                                     [A_ENABLED] = C_MODE,
                                     [A_BALANCE] = C_BALANCE,
                                     [A_PREAMP] = C_PREAMP,
                                     [A_PRESETS] = C_PRESET };
    if ((i -= GRAPH_ROWS) < 0) return;
    unsigned c = i >= A_BANDS ? C_BAND : need[i];
    if (i == A_OUTPUT || !has(c))
        notice_toast(NOT_YET); /* EQ per Output: no swap on Vamp OS, nothing sent */
    else if (i == A_RESETROW)
        ask(A_RESET, 0);
    else if (i == A_ENABLED) {
        int to = eq.mode == M_PEQ ? M_OFF : M_PEQ;
        if (!say(to ? "eq mode peq" : "eq mode off")) eq.mode = to, shown();
    } else if (i == A_PRESETS)
        list_presets(THEN_PRESETS);
    else if (i >= A_BANDS)
        band_push(i - A_BANDS);
}
static void a_adjust(void *ctx, int i, int steps) {
    (void)ctx;
    i -= GRAPH_ROWS;
    if (i == A_BALANCE) {
        int h = clampi(eq.balance + steps, -24, 24);
        if (h != eq.balance && !say("eq balance %g", h / 2.0)) eq.balance = h, shown();
    } else if (i == A_PREAMP) { /* half dB from -48 (-24 dB) to 24 (+12 dB), Auto one past it */
        int at = eq.autop ? 25 : clampi(eq.preamp, -48, 24), to = clampi(at + steps, -48, 25);
        if (to == at) return;
        if (to == 25 ? !say("eq preamp auto") : !say("eq preamp %g", to / 2.0)) {
            eq.autop = to == 25;
            if (to < 25) eq.preamp = to;
            shown();
        }
    }
}

/* ---- Simple: the 3EQ ---- */
enum {
    S_ENABLED,
    S_PRESETS,
    S_RESET,
    S_ROWS
}; /* Simple's rows; Low, Mid and High are the sliders under them */
static int s_count(void *ctx) {
    (void)ctx;
    return S_ROWS;
}
static void s_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    static const char *const titles[S_ROWS] = { "Enabled", "Presets", "Reset" };
    out->title = titles[i];
    if (i == S_ENABLED)
        out->flags = ROW_SWITCH | (eq.mode != M_OFF ? ROW_ON : 0);
    else if (i == S_PRESETS)
        out->value = eq.mode == M_PEQ ? *eq.name ? eq.name : "Advanced" : 0,
        out->flags = ROW_CHEVRON;
}
static int send_3eq(int low, int mid, int high) {
    if (say("eq 3eq %g %g %g", low / 2.0, mid / 2.0, high / 2.0)) return -1;
    eq.low = low, eq.mid = mid, eq.high = high;
    if (eq.mode == M_PEQ) eq.mode = M_3EQ; /* over a playing PEQ the 3EQ takes over */
    shown();
    return 0;
}
static void s_chosen(void *ctx, int i) {
    (void)ctx;
    if (i == S_ENABLED) {
        int to = eq.mode != M_OFF ? M_OFF : M_3EQ;
        if (!has(C_MODE))
            notice_toast(NOT_YET);
        else if (!say(to ? "eq mode 3eq" : "eq mode off"))
            eq.mode = to, shown();
    } else if (i == S_PRESETS) {
        if (!has(C_PRESET))
            notice_toast(NOT_YET);
        else
            list_presets(THEN_SIMPLE_STOCK);
    } else if (i == S_RESET) {
        if (!has(C_3EQ))
            notice_toast(NOT_YET);
        else if (eq.low || eq.mid || eq.high)
            send_3eq(0, 0, 0);
    }
}
/* slider k (Low, Mid, High) to h half dB, clamped to -6 to 6 dB: one word when it moves */
static void s_set(int k, int h) {
    int g[3] = { eq.low, eq.mid, eq.high }, to = clampi(h, -12, 12);
    if (to == g[k]) return;
    g[k] = to;
    send_3eq(g[0], g[1], g[2]);
}

/* ---- the page: today's tabs over the open tab's rows ---- */
/* Under the status row (V_BAR, 58) the tab bar's 48 px (peq.h EQ_TABS_H), the segmented control in
 * it from x 20, 34 px high (slider_page.c eq_tabs_paint, SEG_X and SEG_H), then the tab's rows from
 * y 106 (EQ_ROWS_Y): whole rows to the list's end (282), fading past it into the screen's foot as a
 * list's do */
#define BAR_Y 58
#define TABS_H 48
#define SEG_X 20
#define SEG_H 34
#define ROWS_Y (BAR_Y + TABS_H)
#define ROWS_END 282
enum { T_SIMPLE, T_ADVANCED };
/* Simple's sliders (slider_page.c eq_rows_paint, peq.h EQ_*, in the page, under the status row's 58
 * px): columns at x 62, 187 and 312, the travel from y 208 (EQ_SLIDERS_TOP, +6 dB) to 244
 * (EQ_SLIDERS_BOTTOM, -6 dB), so 0 dB at 226 and 1.5 px a half dB; a 4 px line (EQ_LINE), a 14 px
 * knob (SP_KNOB) ringed 2 px (EQ_KNOB_RING), and the band's name and gain centred on y 258 and 274
 * (EQ_NAME_Y, EQ_GAIN_Y) in 15 px (SP_ENDS_PX) */
#define SL_X(k) (62 + 125 * (k))
#define SL_TOP (BAR_Y + 150)
#define SL_BOTTOM (BAR_Y + 186)
#define SL_ZERO ((SL_TOP + SL_BOTTOM) / 2.0f)
#define SL_HALF ((SL_BOTTOM - SL_TOP) / 24.0f) /* px a half dB: 12 half dB each way */
#define SL_LINE 4
#define SL_KNOB 7.0f /* its radius */
#define SL_RING 2
#define SL_NAME_Y (BAR_Y + 200)
#define SL_GAIN_Y (BAR_Y + 216)
#define SL_PX TYPE(15)
#define SL_ROWS_END                                                                                \
    (ROWS_Y + S_ROWS * 32) /* where Simple's rows end and the sliders' touch begins */
typedef struct {
    int tab, bar; /* the open tab; 1 while the wheel is on the tab bar */
    int stop;     /* Simple: the slider the wheel is on, 0 to 2, or -1 on the rows */
    int grab;     /* ... 1 while it is held (Centre, or a finger), the wheel its */
    int finger;   /* a finger came down on the tab bar (1) or the sliders (2) */
    ui_list *list;
} eqpage_t;
static int last_tab; /* the tab last open, for the next opening, as today's (kept in RAM: Simple
                        again at boot) */
static int first_row(const eqpage_t *p) {
    return p->tab ? GRAPH_ROWS : 0;
} /* the tab's first that takes the wheel */
static void eqp_make(eqpage_t *p, int sel) {
    ui_source simple = { .count = s_count, .row = s_row, .chosen = s_chosen },
              adv = { .count = a_count, .row = a_row, .chosen = a_chosen, .adjust = a_adjust },
              *src = p->tab ? &adv : &simple;
    if (p->tab)
        src->box = (rect_t){ 0, ROWS_Y, SCREEN_W, ROWS_END - ROWS_Y },
        src->fade_to = 311; /* list.c FOOT_END */
    else
        src->box = (rect_t){ 0, ROWS_Y, SCREEN_W,
                             SL_ROWS_END - ROWS_Y }; /* the three rows, the sliders under them */
    if (p->list) list_free(p->list);
    p->list = list_new(src);
    list_select(p->list, sel, 0);
    list_unlit(p->list, p->bar || (!p->tab && p->stop >= 0));
    ui_mark_all();
}
/* the tab's rows, the wheel kept on the bar (patch/peq_ui.c tab_to); neither changes what plays */
static void eqp_tab(eqpage_t *p, int tab) {
    if (tab == p->tab || tab < 0 || tab > 1) return;
    list_set_down(p->list);
    p->tab = last_tab = tab, p->bar = 1, p->stop = -1, p->grab = 0;
    eqp_make(p, first_row(p));
    ui_click(0);
}
static void eqp_bar(eqpage_t *p, int on) {
    p->bar = on, p->stop = -1, p->grab = 0;
    if (!on) list_select(p->list, first_row(p), 0); /* into the tab's first row */
    list_unlit(p->list, on);
    ui_mark_all();
    ui_click(0);
}
static void *eqp_open(void *arg) {
    eqpage_t *p = calloc(1, sizeof *p);
    p->tab = last_tab = (int)(long)arg;
    p->stop = p->tab ? -1 : 0; /* Simple opens on Low, as today's (peq_page_init) */
    eqp_make(p, p->tab ? GRAPH_ROWS : S_RESET);
    return p;
}
/* the wheel onto slider k (0 to 2), or back onto the rows (-1, on Reset) */
static void eqp_stop(eqpage_t *p, int k) {
    k = k < -1 ? -1 : k > 2 ? 2 : k;
    if (k == p->stop) return;
    p->stop = k, p->grab = 0;
    if (k < 0) list_select(p->list, S_RESET, 0);
    list_unlit(p->list, k >= 0);
    ui_mark_all();
    ui_click(0);
}
/* a finger at y on slider k: its gain where the finger is, in half dB (patch/peq_ui.c e3_touch) */
static void eqp_finger(int k, int y) {
    double g = (SL_ZERO - (float)y) / SL_HALF / 2; /* dB */
    s_set(k, (int)(g * 2 + (g < 0 ? -0.5 : 0.5)));
}
/* the wheel on the bar moves between the tabs, each opening as it gets there, Simple then Advanced;
 * past Advanced, or Centre, into the open tab's rows; up from a tab's first row, onto the bar.
 * Previous and Next open the other tab while the wheel is on the bar (patch/peq_ui.c eq_key) */
static void eqp_event(void *st, const input_t *e) {
    eqpage_t *p = st;
    int up = e->type == IN_KEY_UP;
    if (up && e->value == KEY_UI_RETURN) {
        if (p->grab) /* a held slider is set down first, as a grabbed row */
            p->grab = 0, ui_mark_all();
        else if (!list_set_down(p->list))
            ui_pop();
        return;
    }
    if (e->type >= IN_TOUCH_DOWN) {
        if (e->type == IN_TOUCH_DOWN)
            p->finger = e->y < ROWS_Y ? 1 : !p->tab && e->y >= SL_ROWS_END && has(C_3EQ) ? 2 : 0;
        if (p->finger == 2) { /* a slider's gain follows the finger until it lifts */
            int k = p->stop >= 0 && e->type != IN_TOUCH_DOWN ? p->stop
                    : e->x < 125                             ? 0
                    : e->x < 250                             ? 1
                                                             : 2;
            p->bar = 0, p->stop = k, p->grab = e->type != IN_TOUCH_UP;
            list_unlit(p->list, 1);
            if (e->type != IN_TOUCH_UP) eqp_finger(k, e->y);
            ui_mark_all();
        } else if (!p->finger) {
            if (e->type == IN_TOUCH_DOWN && !p->tab && p->stop >= 0) eqp_stop(p, -1);
            if (e->type == IN_TOUCH_DOWN && p->bar)
                p->bar = 0, list_unlit(p->list, 0); /* a row touched: the rows' */
            list_event(p->list, e);
        } else if (e->type == IN_TOUCH_UP && e->x >= SEG_X && e->x < SCREEN_W - SEG_X)
            eqp_tab(p, e->x < SCREEN_W / 2 ? T_SIMPLE : T_ADVANCED); /* tab_touch's halves */
        return;
    }
    if (p->bar) {
        if (e->type == IN_TICK && e->value > 0)
            p->tab ? eqp_bar(p, 0) : eqp_tab(p, T_ADVANCED);
        else if (e->type == IN_TICK && e->value < 0)
            eqp_tab(p, T_SIMPLE);
        else if (up && e->value == KEY_UI_CENTRE)
            eqp_bar(p, 0);
        else if (up && (e->value == KEY_UI_NEXT || e->value == KEY_UI_PREV))
            eqp_tab(p, !p->tab);
        return;
    }
    if (!p->tab &&
        p->stop >= 0) { /* on a slider: the wheel steps it while held, else moves between them */
        int g[3] = { eq.low, eq.mid, eq.high };
        if (e->type == IN_TICK && p->grab)
            s_set(p->stop, g[p->stop] + e->value), ui_click(0);
        else if (e->type == IN_TICK)
            eqp_stop(p, p->stop + e->value);
        else if (up && e->value == KEY_UI_CENTRE && !has(C_3EQ))
            notice_toast(NOT_YET);
        else if (up && e->value == KEY_UI_CENTRE)
            p->grab = !p->grab, ui_mark_all();
        return;
    }
    if (e->type == IN_TICK && e->value < 0 && list_grabbed(p->list) < 0 &&
        list_selected(p->list) <= first_row(p)) {
        eqp_bar(p, 1);
        return;
    }
    if (e->type == IN_TICK && e->value > 0 && !p->tab && list_selected(p->list) == S_RESET) {
        eqp_stop(p, 0); /* down past Reset: Low */
        return;
    }
    list_event(p->list, e);
}
/* Simple's sliders: the Track line, the fill from 0 dB to the gain in the accent (Text Tertiary
 * while no EQ plays), the white knob, ringed in the accent on the wheel's (in Light Mode, with no
 * ring, 1 px of Track as iOS edges its thumb: slider_page.c knob), and each band's name and gain,
 * Text Primary on the wheel's (its gain while held) */
static void sliders_draw(const eqpage_t *p) {
    static const char *const names[] = { "Low", "Mid", "High" };
    int g[3] = { eq.low, eq.mid, eq.high };
    for (int k = 0; k < 3; ++k) {
        int x = SL_X(k), focus = !p->bar && p->stop == k;
        float y = SL_ZERO - (float)g[k] * SL_HALF, a = y < SL_ZERO ? y : SL_ZERO,
              b = y < SL_ZERO ? SL_ZERO : y;
        fill((rect_t){ x - SL_LINE / 2, SL_TOP, SL_LINE, SL_BOTTOM - SL_TOP }, tok(TOK_TRACK));
        if (b - a >= 1)
            fill((rect_t){ x - SL_LINE / 2, (int)a, SL_LINE, (int)(b - a + 0.5f) },
                 eq.mode != M_OFF ? RGB_ACCENT : tok(TOK_TERTIARY));
        if (focus)
            fill_disc((float)x, y, SL_KNOB + SL_RING, RGB_ACCENT, 1);
        else if (ui_light)
            fill_disc((float)x, y, SL_KNOB + 1, tok(TOK_TRACK), 1);
        fill_disc((float)x, y, SL_KNOB, 0xffffff, 1);
        char gain[16];
        snprintf(gain, sizeof gain, g[k] ? "%+.1f dB" : "0 dB", g[k] / 2.0);
        const char *line[2] = { names[k], gain };
        for (int i = 0; i < 2; ++i) {
            run_t t;
            run_make(&t, FACE_REGULAR, SL_PX, line[i], 112);
            run_draw(&t, (float)x - t.w / 2, (float)(i ? SL_GAIN_Y : SL_NAME_Y) - SL_PX / 2.0f,
                     focus && (!i || p->grab) ? tok(TOK_PRIMARY) : tok(TOK_TERTIARY), 256);
        }
    }
}
/* The band graph (patch/peq_ui.c peq_paint, graph_x, graph_y; offsets.inc PEQ_GRAPH_*): 96 px from
 * its top, x 16 to 358 for 20 Hz to 20 kHz on a log scale, the plot from y 6 to 78 for +15 to -15
 * dB */
#define GRAPH_X 16
#define GRAPH_W (SCREEN_W - 2 * GRAPH_X)
#define GRAPH_H 96
#define PLOT_TOP 6
#define PLOT_BOTTOM 78
#define GRAPH_DB 15
static float curve[2][GRAPH_W]; /* eq's response, left and right, in dB a column */
static float graph_y(double db) {
    db = db > GRAPH_DB ? GRAPH_DB : db < -GRAPH_DB ? -GRAPH_DB : db;
    return (float)((PLOT_TOP + PLOT_BOTTOM) / 2.0 -
                   db * (PLOT_BOTTOM - PLOT_TOP) / (2.0 * GRAPH_DB));
}
static float graph_x(double f) {
    return (float)(GRAPH_X + (GRAPH_W - 1) * log(f / 20) / log(1000));
}
/* eq's bands as the payload's preset, for the payload's engine to answer (eq_curve.c) */
static void curve_make(void) {
    static peq_preset p;
    memset(&p, 0, sizeof p);
    p.count = eq.count;
    for (int i = 0; i < EQ_BANDS && i < PEQ_BANDS; ++i)
        p.bands[i] =
            (peq_band){ eq.b[i].on, eq.b[i].type, eq.b[i].freq, eq.b[i].gain / 2.0, eq.b[i].q };
    eq_curve(&p, GRAPH_W, curve[0], curve[1]);
    curve_stale = 0;
}
static void eqp_step(void *st) {
    eqpage_t *p = st;
    if (p->tab && curve_stale) curve_make(), ui_mark_all();
    list_step(p->list);
}
/* A faint grid at 0, +-6 and +-12 dB and at 100 Hz, 1 kHz and 10 kHz, labelled under the plot in 12
 * px grey; the response a 2 px line in the accent over a fill that fades from 0x90 at the plot's
 * edge to clear at 0 dB, the other channel's dimmer where the two differ; a ring on each band in
 * use. While the PEQ is not playing: the line alone, grey (peq_paint's bypass). Its top at the
 * list's, scrolled with it. */
static void graph_draw(const eqpage_t *p, rect_t r) {
    static const int lines[] = { 0, 6, -6, 12, -12 }, ticks[] = { 100, 1000, 10000 };
    static const char *const labels[] = { "100", "1k", "10k" };
    rect_t box = { 0, ROWS_Y, SCREEN_W, ROWS_END - ROWS_Y }, part;
    float gy = (float)ROWS_Y - list_scroll(p->list);
    if (gy + GRAPH_H <= ROWS_Y || !rect_meet(r, box, &part)) return;
    clip_set(part);
    int top = (int)floorf(gy + 0.5f), bypass = eq.mode != M_PEQ, split = 0;
    /* the accent itself: today's line is its light tone (accent_tone(2), Arterial's #C03038), which
     * q2ui's accents table does not hold */
    uint32_t tone = bypass ? 0x666666 : RGB_ACCENT,
             faint = ui_light ? 0xd9d9d9 : 0x262626; /* Light Mode's: inferred */
    for (int i = 0; i < 5; ++i)
        fill((rect_t){ GRAPH_X, top + (int)graph_y(lines[i]), GRAPH_W, 1 }, i          ? faint
                                                                            : ui_light ? 0xb5b5b5
                                                                                       : 0x4a4a4a);
    for (int i = 0; i < 3; ++i) {
        int x = (int)graph_x(ticks[i]);
        run_t t;
        fill((rect_t){ x, top + PLOT_TOP, 1, PLOT_BOTTOM - PLOT_TOP }, faint);
        run_make(&t, FACE_REGULAR, 12, labels[i], 32);
        run_draw(&t, (float)x - t.w / 2,
                 (float)(top + PLOT_BOTTOM + 2) + (GRAPH_H - PLOT_BOTTOM - 2 - 12) / 2.0f,
                 ui_light ? 0x555555 : 0xaaaaaa, 256);
    }
    float zero = graph_y(0), y[2][GRAPH_W];
    for (int x = 0; x < GRAPH_W; ++x) {
        y[0][x] = graph_y(curve[0][x]), y[1][x] = graph_y(curve[1][x]);
        split |= fabsf(y[0][x] - y[1][x]) > 0.25f;
    }
    for (int x = 0; !bypass && x < GRAPH_W;
         ++x) { /* the fill, the left channel's, a pixel at a time down a column */
        float a = y[0][x] < zero ? y[0][x] : zero, b = y[0][x] < zero ? zero : y[0][x];
        for (int k = (int)ceilf(a); k < b; ++k) {
            float edge = k < zero ? zero - PLOT_TOP : PLOT_BOTTOM - zero;
            unsigned alpha = (unsigned)(0x90 * fabsf(zero - (float)k) / edge);
            if (alpha) fill_alpha((rect_t){ GRAPH_X + x, top + k, 1, 1 }, tone, alpha);
        }
    }
    for (int ch = split; ch >= 0; --ch)
        for (int x = 1; x < GRAPH_W; ++x)
            stroke_line((float)(GRAPH_X + x - 1), gy + y[ch][x - 1], (float)(GRAPH_X + x),
                        gy + y[ch][x], 2, tone, ch ? 0x80 / 255.0f : 1);
    for (int i = 0; i < eq.count && i < EQ_BANDS;
         ++i) { /* a 3.5 px ring, its 2 px stroke in the tone */
        if (!eq.b[i].on) continue;
        float cx = graph_x(eq.b[i].freq), cy = gy + graph_y(eq.b[i].gain / 2.0);
        fill_disc(cx, cy, 4.5f, tone, 1);
        fill_disc(cx, cy, 2.5f, tok(TOK_CANVAS), 1);
    }
}
static void eqp_draw(void *st, rect_t r) {
    eqpage_t *p = st;
    static const char *const names[] = { "Simple", "Advanced" };
    clip_set(r);
    fill((rect_t){ 0, 0, SCREEN_W, ROWS_Y }, tok(TOK_CANVAS));
    segments_draw(SEG_X, BAR_Y + (TABS_H - SEG_H) / 2, SCREEN_W - 2 * SEG_X, SEG_H, names, 2,
                  p->tab, p->bar);
    if (!p->tab)
        fill((rect_t){ 0, SL_ROWS_END, SCREEN_W, SCREEN_H - SL_ROWS_END }, tok(TOK_CANVAS));
    list_draw(p->list, r);
    clip_set(r);
    if (!p->tab)
        sliders_draw(p);
    else
        graph_draw(p, r);
}
static void eqp_close(void *st) {
    eqpage_t *p = st;
    list_free(p->list);
    free(p);
}
static void eqp_shown(void *st) {
    (void)st;
    ui_mark_all();
}
static int eqp_where(void *st, char *name, size_t room) {
    eqpage_t *p = st;
    snprintf(name, room, "%s", p->tab ? "eqadvanced" : "eq");
    return list_selected(p->list);
}
static void eqp_select(void *st, int sel) { list_select(((eqpage_t *)st)->list, sel, 0); }
/* the list's trace, and eqtab= the open tab, eqbar= 1 while the wheel is on the tabs, eqstop=
 * Simple's slider the wheel is on (-1 the rows), eqgrab= 1 while it is held, and low= mid= high=
 * the gains in half dB */
static int eqp_trace(void *st, char *out, size_t room) {
    eqpage_t *p = st;
    int n = list_trace(out, room);
    if (n < 0 || (size_t)n >= room) return n;
    return n + snprintf(out + n, room - (size_t)n,
                        " eqtab=%d eqbar=%d eqstop=%d eqgrab=%d low=%d mid=%d high=%d", p->tab,
                        p->bar, p->stop, p->grab, eq.low, eq.mid, eq.high);
}
static const ui_page eq_page = { "eq",      eqp_open,  eqp_event, eqp_step,   eqp_draw,
                                 eqp_close, eqp_shown, eqp_where, eqp_select, eqp_trace };
static void simple_push(void) { ui_push(&eq_page, (void *)(long)last_tab); }
int eq_on_tabs(void) { return !strcmp(ui_top_name(), "eq") && ((eqpage_t *)ui_top())->bar; }

/* Playback's EQ row and Control Center's EQ held, on Vamp OS: the page, once `eq state` answers */
void eq_push(void) {
    read_caps();
    if (!has(C_STATE))
        notice_toast(NOT_YET);
    else if (ask_state(1))
        notice_toast("EQ unavailable");
}
/* a page of the EQ's by its name, at once over the state last read (pages.c's list, the engine's
 * check) */
int eq_open(const char *name) {
    if (!stating && !eq.count && !eq.b[0].freq) defaults(&eq);
    read_caps();
    if (!strcmp(name, "eq"))
        ui_push(&eq_page, (void *)(long)T_SIMPLE);
    else if (!strcmp(name, "eqadvanced"))
        ui_push(&eq_page, (void *)(long)T_ADVANCED);
    else if (!strcmp(name, "eqband"))
        band_push(0);
    else if (!strcmp(name, "eqtypes"))
        types_push();
    else if (!strcmp(name, "eqpresets"))
        presets_push();
    else if (!strcmp(name, "eqpick"))
        pick_push(1);
    else
        return 0;
    return 1;
}
