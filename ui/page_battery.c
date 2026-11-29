/* Settings > Battery on Vamp OS, q2ui's own (docs/ui-rewrite.md, step 4): today's Power page
 * (patch/nav/rows_settings.c ringnav_powermanager) in its order. Stock's two rows first, Sleep Timer
 * (stock's timer page, which Vamp OS has no word for: ui_demo_page's toast) and Standby (stock's
 * standby_page, below), then the payload's Standby Limit, Charge Limit, USB DAC Charging, Smart
 * Wi-Fi, In-Vehicle Mode and Battery History. Boot to is left out: Vamp OS has no word for the dual
 * boot's choice. Off Vamp OS the Settings row opens demo's own page (page_settings.c).
 *
 * A setting's value is config.ini's (ui/config.c); a choice goes down q2ui's pipe to q2gate, which
 * writes the file (VampOS's docs/gate.md, The pipe: `set standbylimit N`, `set chargelimit N`,
 * `set dacharge N`, `set smart N`, `set carmode N`, `set standby N`, `set autooff N`), and the row
 * shows it at once until the file says so too, as page_display.c does. The captions are today's
 * (patch/settings_pages.c pod_caption) where q2sysd does the same (VampOS's docs/sysd.md); Smart
 * Wi-Fi's says only what q2netd does, as it holds the radio for neither AirPlay nor Car Remote.
 *
 * Battery History (patch/battery.c, docs/oled-design.md#battery-history) is Q2SYS/1's: `battery
 * history` asked as the page opens (ui/api.c api_sys_history), its rows kept here, and each watch
 * `history` line a row more or, `rows=1`, a new history. In-Vehicle Mode's power tie is q2sysd's:
 * its watch `carmode off left=N` is today's autoshutdown_dialog, counted down on q2ui's card, whose
 * Cancel turns the mode off, and `carmode cancelled` takes the card away. */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "q2ui.h"

#define NOT_YET "Not on VampOS yet" /* ui/main.c ui_demo_page's */

/* ---- the Battery page ---- */
enum { B_SLEEP, B_STANDBY, B_LIMIT, B_CHARGE, B_DAC, B_SMART, B_CARMODE, B_HISTORY, B_ROWS };
static int want[B_ROWS]; /* a choice made here, until the file has it; -1 none */
static int value(int i) {
    int now = i == B_LIMIT    ? config_int("Q2POD", "STANDBYLIMIT", 0)
              : i == B_CHARGE ? config_int("Q2POD", "CHARGELIMIT", 0) == 1
              /* stock's file says USBDAC_CHARGE=0 unasked: On until DACCHARGEOWN marks the key the owner's (sysd.md) */
              : i == B_DAC     ? config_int("Q2POD", "DACCHARGEOWN", 0) != 1 || config_int("PLAYSET", "USBDAC_CHARGE", 1) == 1
              : i == B_SMART   ? config_int("Q2POD", "SMARTWIFI", 0) == 1
              : i == B_CARMODE ? config_int("SYSSET", "CARMODE", 0) != 0
                               : 0;
    if (i == B_LIMIT && (now < 0 || now > 3)) now = 0; /* anything else is Off (patch/system.c ringnav_standby) */
    if (want[i] >= 0 && want[i] == now) want[i] = -1;
    return want[i] >= 0 ? want[i] : now;
}
static int count(void *ctx) {
    (void)ctx;
    return B_ROWS;
}
static void row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    static const char *const limits[] = { "Off", "1h", "8h", "24h" }; /* STANDBY_LIMIT_1 to 3, patch/offsets.inc */
    static const char *const titles[] = { "Sleep Timer", "Standby",     "Standby Limit",   "Charge Limit",
                                          "USB DAC Charging", "Smart Wi-Fi", "In-Vehicle Mode", "Battery History" };
    out->title = titles[i];
    if (i == B_LIMIT)
        out->value = limits[value(i)], out->caption = "Shuts down a Q2 left in Standby this long";
    else if (i == B_CHARGE) /* CHARGE_STOP and CHARGE_RESUME: q2sysd's are the payload's */
        out->value = value(i) ? "80%" : "Off", out->caption = "Stops charging at 80%, starts again at 75%";
    else if (i == B_DAC || i == B_SMART || i == B_CARMODE)
        out->flags = ROW_SWITCH | (value(i) ? ROW_ON : 0);
    else
        out->flags = ROW_CHEVRON;
    if (i == B_SMART) out->caption = "Turns Wi-Fi off after 5 minutes when nothing needs it";
    if (i == B_CARMODE) out->caption = "Plays at power-on, shuts down when unplugged";
}
static void chosen(void *ctx, int i) {
    (void)ctx;
    if (i == B_SLEEP || i == B_STANDBY || i == B_HISTORY) {
        if (i == B_SLEEP) ui_demo_page("systemset/sleepshutdown_page");
        else if (i == B_STANDBY) standby_push();
        else if (api_sys_has("battery-history")) battery_history_push();
        else notice_toast(NOT_YET);
        return;
    }
    static const char *const verb[] = { [B_LIMIT] = "standbylimit", [B_CHARGE] = "chargelimit", [B_DAC] = "dacharge",
                                        [B_SMART] = "smart",        [B_CARMODE] = "carmode" };
    int next = i == B_LIMIT ? (value(i) + 1) % 4 : !value(i);
    if (player_set(verb[i], next)) return;
    want[i] = next;
    list_rows_changed();
    ui_mark_all();
}
void battery_push(void) {
    for (int i = 0; i < B_ROWS; ++i) want[i] = -1;
    ui_source src = { .count = count, .row = row, .chosen = chosen, .name = "battery" };
    ui_push(&list_page, &src);
}

/* ---- Standby: stock's standby_page (demo 0x4d1a7c's table), its words stock's own. Auto-standby
 * ([SYSSET] STANDBYMODE 1) and Auto-shutdown's times (SAVEPOWERMODE 1 to 4: 1, 3, 5 and 10
 * minutes) are either-or (docs/manual/guide.html, Power and battery): a choice turns the other off,
 * and the checked one chosen again turns itself off. ---- */
enum { S_STANDBY, S_NOTE, S_HEAD, S_MIN1, S_ROWS = S_MIN1 + 4 };
static int s_want[2] = { -1, -1 }; /* STANDBYMODE, SAVEPOWERMODE */
static int s_value(int k) {
    int now = k ? config_int("SYSSET", "SAVEPOWERMODE", 0) : config_int("SYSSET", "STANDBYMODE", 0) == 1;
    if (k && (now < 0 || now > 4)) now = 0; /* setsavepower_time's table holds 1 to 4 */
    if (s_want[k] >= 0 && s_want[k] == now) s_want[k] = -1;
    return s_want[k] >= 0 ? s_want[k] : now;
}
static int s_count(void *ctx) {
    (void)ctx;
    return S_ROWS;
}
static void s_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    static const char *const mins[] = { "1 minute", "3 minutes", "5 minutes", "10 minutes" };
    if (i == S_STANDBY)
        out->title = "Auto-standby", out->flags = s_value(0) ? ROW_CHECK : 0;
    else if (i == S_NOTE)
        out->title = "After 5 minute of idle,device will go into standby mode.", out->flags = ROW_NOTE;
    else if (i == S_HEAD)
        out->title = "Auto-shutdown", out->flags = ROW_HEADER;
    else
        out->title = mins[i - S_MIN1], out->flags = s_value(1) == i - S_MIN1 + 1 ? ROW_CHECK : 0;
}
static void s_set(int k, int v) {
    if (player_set(k ? "autooff" : "standby", v)) return;
    s_want[k] = v;
}
static void s_chosen(void *ctx, int i) {
    (void)ctx;
    if (i == S_STANDBY) {
        int on = !s_value(0);
        s_set(0, on);
        if (on && s_value(1)) s_set(1, 0);
    } else if (i >= S_MIN1) {
        int v = s_value(1) == i - S_MIN1 + 1 ? 0 : i - S_MIN1 + 1;
        s_set(1, v);
        if (v && s_value(0)) s_set(0, 0);
    }
    list_rows_changed();
    ui_mark_all();
}
void standby_push(void) {
    s_want[0] = s_want[1] = -1;
    ui_source src = { .count = s_count, .row = s_row, .chosen = s_chosen, .name = "standby" };
    ui_push(&list_page, &src);
}

/* ---- Battery History ---- */
#define BH_ROWS 100        /* within a history the level only falls, 100 to 1 (patch/battery.c) */
#define CLOCK_SET 1600000000u /* under it, a clock never set (system.md) */
#define BH_READ_CY 66
#define BH_TOP 84
#define BH_BOT 226
#define BH_X0 80 /* the theme's page x (24), the labels' 48 px column, their 8 px gap */
#define BH_PLOT (SCREEN_W - 24 - BH_X0)
#define BH_DOT 10
#define BH_BTN_CY 263
#define BH_BTN_H 38 /* patch/ui_kit.h CTA_H */
static struct {
    unsigned at[BH_ROWS], pend_at[BH_ROWS];
    unsigned char pct[BH_ROWS], pend_pct[BH_ROWS];
    int n, pend_n, known, asking, cur; /* cur: the reading, -1 the newest */
} bh;

static int bh_open(void) { return !strcmp(ui_top_name(), "batteryhistory"); }
static void bh_changed(void) {
    if (bh_open()) ui_mark_all();
}
static void bh_ask(void) {
    bh.pend_n = 0;
    bh.asking = !api_sys_history();
}
void battery_history_row(const char *line) {
    unsigned at;
    int pct;
    if (sscanf(line, "row at=%u level=%d", &at, &pct) == 2 && bh.pend_n < BH_ROWS && pct > 0 && pct <= 100)
        bh.pend_at[bh.pend_n] = at, bh.pend_pct[bh.pend_n++] = (unsigned char)pct;
}
void battery_history_done(int ok) {
    if (!bh.asking) return;
    bh.asking = 0, bh.known = 1;
    bh.n = ok ? bh.pend_n : 0;
    memcpy(bh.at, bh.pend_at, sizeof bh.at), memcpy(bh.pct, bh.pend_pct, sizeof bh.pct);
    bh_changed();
}
/* a watch's `history at=S level=P rows=N`: the next row, or with rows=1 a new history; any other count asked again */
void battery_history_event(const char *line) {
    unsigned at;
    int pct, rows;
    if (sscanf(line, "history at=%u level=%d rows=%d", &at, &pct, &rows) != 3 || !bh.known || bh.asking) return;
    if (rows == 1) bh.n = 0;
    if ((rows == 1 || rows == bh.n + 1) && bh.n < BH_ROWS && pct > 0 && pct <= 100)
        bh.at[bh.n] = at, bh.pct[bh.n++] = (unsigned char)pct;
    else
        bh_ask();
    bh_changed();
}

static unsigned bh_reading(void) { return bh.cur >= 0 && bh.cur < bh.n ? (unsigned)bh.cur : (unsigned)bh.n - 1; }
/* row i as patch/battery.c bh_readout says it: "Nov 16, 3:10 PM · 51%" (the status row's 12- or 24-hour form),
 * "+1:23 · 51%" since the first row on a clock never set, "51%" for one lost since */
static void bh_readout(char *s, size_t room, unsigned i) {
    static const char months[12][4] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    char c24[8];
    int h24 = !status_told_value("clock24", c24, sizeof c24) || !*c24 || c24[0] != '0';
    unsigned at = bh.at[i], from = bh.at[0], m = (at - from) / 60, pct = bh.pct[i];
    time_t t = (time_t)at;
    struct tm tm;
    if (at >= CLOCK_SET && localtime_r(&t, &tm) && tm.tm_mon >= 0 && tm.tm_mon <= 11) {
        if (h24)
            snprintf(s, room, "%s %d, %02d:%02d \xc2\xb7 %u%%", months[tm.tm_mon], tm.tm_mday, tm.tm_hour, tm.tm_min, pct);
        else
            snprintf(s, room, "%s %d, %d:%02d %s \xc2\xb7 %u%%", months[tm.tm_mon], tm.tm_mday, (tm.tm_hour + 11) % 12 + 1,
                     tm.tm_min, tm.tm_hour < 12 ? "AM" : "PM", pct);
    } else if (at < CLOCK_SET && at >= from)
        snprintf(s, room, "+%u:%02u \xc2\xb7 %u%%", m / 60, m % 60, pct);
    else
        snprintf(s, room, "%u%%", pct);
}
/* row i's x (i == n: now's), as patch/battery.c bh_x: by its time from the first row up to now (the last row's when
 * now reads earlier, or is on the other side of CLOCK_SET from the rows), or evenly by row when the times don't
 * run forward on one clock */
static int bh_x(int i, unsigned now, int forward) {
    unsigned n = (unsigned)bh.n, from = bh.at[0], end = bh.at[n - 1];
    if (!forward) return BH_X0 + i * BH_PLOT / (int)n;
    if ((now >= CLOCK_SET) != (from >= CLOCK_SET) || now < end) now = end;
    unsigned long long span = now - from, at = (unsigned)i < n ? bh.at[i] - from : span;
    return BH_X0 + (span ? (int)(at * BH_PLOT / span) : i * BH_PLOT / (int)n);
}
static void text_mid(const char *s, int face, int px, float x, float mid, int max, int align, uint32_t rgb) {
    run_t r; /* align: 0 left, 1 centred, 2 right */
    run_make(&r, face, TYPE(px), s, max);
    run_draw(&r, align == 1 ? x - r.w / 2 : align == 2 ? x - r.w : x, mid - TYPE(px) / 2.0f, rgb, 256);
}
static rectf_t bh_button(void) {
    float w = text_width(FACE_MEDIUM, TYPE(17), "Share Log") + 48; /* CTA_PAD each side, at least CTA_MIN */
    if (w < 140) w = 140;
    return (rectf_t){ SCREEN_W / 2.0f - w / 2, BH_BTN_CY - BH_BTN_H / 2, w, BH_BTN_H };
}
/* the readout, faint lines at 100% and 50% and the axis at 0% with their labels, the level as steps in the
 * accent's light tone over a faint fill, the reading's hairline and dot, and Share Log, the shared grey button */
static void bh_draw(void *st, rect_t r) {
    (void)st;
    fill(r, tok(TOK_CANVAS));
    if (!bh.known) return;
    if (!bh.n) { /* patch/feedback.c feedback_note: 16 px Text Secondary, mid-way between the status row and y 282 */
        text_mid("Unplug to start", FACE_REGULAR, 16, SCREEN_W / 2.0f, 170, SCREEN_W - 48, 1, tok(TOK_SECONDARY));
        return;
    }
    static const char *const labels[] = { "100%", "50%", "0%" };
    char s[64];
    unsigned cur = bh_reading(), now = (unsigned)status_time();
    int h = BH_BOT - BH_TOP, forward = 1, set = bh.at[0] >= CLOCK_SET, cx = BH_X0, cy = BH_TOP;
    uint32_t tone = tok(TOK_ACCENT_TEXT);
    bh_readout(s, sizeof s, cur);
    text_mid(s, FACE_MEDIUM, 17, SCREEN_W / 2.0f, BH_READ_CY, SCREEN_W - 48, 1, tok(TOK_PRIMARY));
    for (int k = 0; k < 3; ++k) {
        int y = BH_TOP + k * h / 2;
        fill((rect_t){ BH_X0, y, BH_PLOT, 1 }, k == 2 ? 0x4a4a4a : 0x262626);
        text_mid(labels[k], FACE_REGULAR, 15, 24 + 48, (float)y, 48, 2, tok(TOK_TERTIARY));
    }
    for (int k = 1; k < bh.n; ++k) forward &= bh.at[k] >= bh.at[k - 1] && (bh.at[k] >= CLOCK_SET) == set;
    int x = bh_x(0, now, forward);
    for (int i = 0; i < bh.n; ++i) {
        int next = bh_x(i + 1, now, forward), y = BH_BOT - bh.pct[i] * h / 100;
        fill_alpha((rect_t){ x, y, next - x, BH_BOT - y }, tone, 0x40);
        fill((rect_t){ x, y - 1, next - x + 1, 2 }, tone);
        if (i + 1 < bh.n) /* the step down to the next row */
            fill((rect_t){ next - 1, y - 1, 2, BH_BOT - bh.pct[i + 1] * h / 100 - y + 2 }, tone);
        if ((unsigned)i == cur) cx = x, cy = y;
        x = next;
    }
    fill((rect_t){ cx, BH_TOP, 1, h + 1 }, tok(TOK_SECONDARY));
    fill_disc((float)cx + 0.5f, (float)cy + 0.5f, BH_DOT / 2.0f, 0xffffff, 1);
    rectf_t b = bh_button();
    fill_round(b, BH_BTN_H / 2.0f, 0, ui_light ? 0xe5e5ea : 0x2c2c2e, 1, 0);
    text_mid("Share Log", FACE_MEDIUM, 17, SCREEN_W / 2.0f, BH_BTN_CY, (int)b.w - 28, 1, tok(TOK_PRIMARY));
}
/* the wheel along the readings (clockwise to the newer, held at either end); Centre and a tap on the button are
 * Share Log's, which has no LocalSend on Vamp OS */
static void bh_event(void *st, const input_t *e) {
    (void)st;
    if (e->type == IN_KEY_UP && e->value == KEY_UI_RETURN)
        ui_pop();
    else if (!bh.n)
        return;
    else if (e->type == IN_TICK) {
        int at = (int)bh_reading() + (e->value > 0 ? 1 : -1);
        at = at < 0 ? 0 : at >= bh.n ? bh.n - 1 : at;
        bh.cur = at == bh.n - 1 ? -1 : at;
        ui_mark_all();
    } else if (e->type == IN_KEY_UP && e->value == KEY_UI_CENTRE)
        notice_toast(NOT_YET);
    else if (e->type == IN_TOUCH_UP) {
        rectf_t b = bh_button();
        if (e->x >= b.x && e->x < b.x + b.w && e->y >= b.y && e->y < b.y + b.h) notice_toast(NOT_YET);
    }
}
static int bh_trace(void *st, char *out, size_t room) {
    (void)st;
    char s[64] = "-";
    if (bh.n) bh_readout(s, sizeof s, bh_reading());
    for (char *c = s; *c; ++c)
        if (*c == ' ') *c = '_';
    return snprintf(out, room, "sel=%d bh=%d read=%s", bh.n ? (int)bh_reading() : -1, bh.known ? bh.n : -1, s);
}
static void *bh_page_open(void *arg) {
    (void)arg;
    bh.cur = -1, bh.known = 0, bh.n = 0;
    bh_ask();
    return 0;
}
static const ui_page page_battery_history = { .name = "batteryhistory", .open = bh_page_open, .event = bh_event,
                                              .draw = bh_draw, .trace = bh_trace };
/* Battery's row asks q2sysd's caps before it pushes; pages.c's list (the engine check) pushes it straight, the page
 * then asking `battery history` and showing no rows if q2sysd does not answer */
void battery_history_push(void) { ui_push(&page_battery_history, 0); }

/* ---- In-Vehicle Mode's countdown: today's autoshutdown_dialog ("In-Vehicle Mode", "(10s)Shutdown", Cancel) ---- */
static int car_card;
static void car_done(int n) {
    car_card = 0;
    if (n == 1) player_set("carmode", 0); /* Cancel: the mode off, which ends q2sysd's count */
}
void battery_carmode(int left) {
    static const char *const cancel[] = { "Cancel" };
    if (left < 0) {
        if (car_card) notice_withdraw_local(car_card);
        car_card = 0;
    } else if (!car_card) {
        int serial = notice_ask_timed("", "In-Vehicle Mode", "Shutdown", 0, left, 0, cancel, 1, car_done);
        car_card = serial > 0 ? serial : 0;
    }
}
