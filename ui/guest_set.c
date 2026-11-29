/* Guest Play's settings, q2ui's own over Q2GUEST/1 (docs/platform/guest.md on feat/vamp-os-base), as
 * today's payload has them (patch/guest_ui.c, docs/internals.md#guest-play-screens). Settings >
 * Bluetooth's Guest Play row (Off, Ask or Trusted) opens them while the service is there:
 *
 * - Guest Play: the switch (`on`, `off`); on, Name, Let a Guest Connect, Allow (Ask Every Time or
 * Trusted Guests Only, `allow ask|trusted`), When a Guest Leaves (Resume My Music or Stay Paused,
 * `leave resume|stay`), the Trusted Guests, each opening its own page, and Hotspot; then a note.
 * - Let a Guest Connect: `open` as it opens; the name to pick on the phone, the window's two
 * minutes as a ring with m:ss in it, the hotspot's code while it runs, and Done (Centre, Return or
 * a tap on it), which sends `close` and leaves.
 * - A Trusted Guest: Rename, Ask Before Playing (`ask MAC 0|1`) and Forget, asked on the danger card
 * and sent (`forget MAC`) only at its Forget.
 * - Hotspot: its switch (`hotspot on|off`), its name and password, and under them its code while it
 * runs, else a line saying when it does.
 *
 * Name (on the settings and Hotspot), a Trusted Guest's Rename and the hotspot's Password are typed on
 * a text entry (ui/entry.c) and sent as `name TEXT`, `rename MAC TEXT` and `hotspot pass TEXT`.
 *
 * Each row shows what the service's last line says (ui/guest.c guest_field, guest_trusted) and is
 * asked again at every line (guest_set_changed): a choice's check moves when the service has it,
 * not before. The QR code is made there too, so a draw reads and makes nothing. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "q2ui.h"

/* Let a Guest Connect (patch/guest_ui.c GC_*): each line's middle, the ring's centre and radius, the
 * code's corner and side and the words beside it, and Done's pill */
#define GC_X 24
#define GC_LEAD_Y 72
#define GC_NAME_Y 104
#define GC_BT_Y 134
#define GC_RING_CX 316
#define GC_RING_CY 106
#define GC_RING_R 26
#define GC_QR_X 24
#define GC_QR_Y 160
#define GC_SIDE_X 124
#define GC_PILL_Y 268
#define GC_PILL_W 108
#define PILL_H 32
#define GLYPH 15
#define QR_PX 86 /* a code's white plate, both pages' */
/* Hotspot (HS_*): the code under the rows, from this top */
#define HS_TOP 186
#define HS_QR_X 24
#define HS_SIDE_X 124
#define NAME_MAX 64

static char line_qr[160];               /* the hotspot's QR text the code was made of */
static unsigned char qr[QR_MAX][QR_MAX]; /* its modules */
static int qr_side;                     /* 0: none */
static char picked[40];                 /* the Trusted Guest whose page is open */

static const char *field(const char *key, char *out, size_t room) { return guest_field(key, out, room); }
static int is(const char *key, const char *want) {
    char v[40];
    return !strcmp(field(key, v, sizeof v), want);
}
static int enabled(void) { return is("enabled", "1"); }
/* The name a phone sees (patch/guest_ui.c play_name): Guest Play's, else the Q2's Bluetooth name (Q2BT/1's alias=) */
static const char *play_name(char *out, size_t room) {
    return *field("name", out, room) ? out : api_bt_alias(out, room);
}

const char *guest_set_value(void) { return !enabled() ? "Off" : is("allow", "trusted") ? "Trusted" : "Ask"; }

/* ---- Name, Password and Rename, typed in a text entry (ui/entry.c) ---- */

/* A byte the shell and dbus-send would take as other than itself (patch/bt_name.c bt_name_valid's) */
static int unsafe(char c) { return c < ' ' || c > '~' || c == '\'' || c == '"' || c == '\\' || c == '`'; }
/* Whether s can be a name: 1 to BT_NAME_CHARS printable ASCII characters, none unsafe, not starting or
 * ending in a space (patch/bt_name.c bt_name_valid, which the payload's Guest Play names and its Bluetooth names are
 * held to; ui/page_bluetooth.c's Name and Rename too) */
int bt_name_valid(const char *s) { return !bt_name_refusal(s); }
/* Why s cannot be a name, in words for a toast (0: it can). The payload's toast says only "Can't use that name"; this
 * says why, on purpose (docs/ui-rewrite.md, Bluetooth's Name and Rename). The rule is bt_name_valid's, kept. */
const char *bt_name_refusal(const char *s) {
    size_t n = strlen(s);
    if (!n) return "Name can't be empty";
    for (size_t i = 0; i < n; ++i)
        if (s[i] == '\'' || s[i] == '"' || s[i] == '\\' || s[i] == '`') return "Names can't use ' \" \\ or `";
    for (size_t i = 0; i < n; ++i)
        if (unsafe(s[i])) return "Names use plain letters and symbols";
    if (n > BT_NAME_CHARS) return "Names hold 30 characters at most";
    if (s[0] == ' ' || s[n - 1] == ' ') return "Names can't start or end with a space";
    return 0;
}
/* Guest Play's name, its edge spaces gone (empty: the Bluetooth name), as patch/guest_ui.c name_done */
static const char *name_done(const char *text) {
    char name[NAME_MAX], enc[3 * NAME_MAX], verb[3 * NAME_MAX + 8];
    size_t a = 0, b = strlen(text);
    while (text[a] == ' ') ++a;
    while (b > a && text[b - 1] == ' ') --b;
    snprintf(name, sizeof name, "%.*s", (int)(b - a), text + a);
    if (*name && bt_name_refusal(name)) return bt_name_refusal(name);
    api_pct(name, enc, sizeof enc);
    snprintf(verb, sizeof verb, "name %s", enc);
    api_guest_send(verb);
    notice_toast("Renamed");
    return 0;
}
/* The hotspot's password: guest.md's 8 to 63 printable bytes, none unsafe. ponytail: the payload's
 * pass_done holds it to bt_name_valid too, which turns away one of more than 30 bytes or with a space
 * at an end; the service's rule is the one kept here. */
#define PASS_MIN 8
#define PASS_MAX 63
static const char *pass_done(const char *text) {
    char enc[3 * PASS_MAX + 1], verb[3 * PASS_MAX + 16];
    size_t n = strlen(text);
    if (n < PASS_MIN) return "At least 8 characters";
    for (size_t i = 0; i < n; ++i)
        if (unsafe(text[i])) return "Can't use that password";
    if (n > PASS_MAX) return "Can't use that password";
    api_pct(text, enc, sizeof enc);
    snprintf(verb, sizeof verb, "hotspot pass %s", enc);
    api_guest_send(verb);
    return 0;
}
/* The Trusted Guest whose page is open renamed (patch/guest_ui.c trust_renamed) */
static const char *renamed(const char *text) {
    char enc[3 * NAME_MAX], verb[3 * NAME_MAX + 64];
    if (bt_name_refusal(text)) return bt_name_refusal(text);
    api_pct(text, enc, sizeof enc);
    snprintf(verb, sizeof verb, "rename %s %s", picked, enc);
    api_guest_send(verb);
    notice_toast("Renamed");
    return 0;
}
enum { EDIT_NAME, EDIT_PASS, EDIT_RENAME };
static const guest_trust_t *picked_guest(void);
/* The entry over the row the wheel is on (the top page is this file's list), as patch/guest_ui.c's
 * set_click, hot_click and trust_click open it: the name in its row after the label, with who sees it
 * under; the password in a field of its own, dots, its return key the arrow */
static void edit_text(int what) {
    static char text[NAME_MAX];
    const guest_trust_t *g = picked_guest();
    entry_opts o = { .mode = ENTRY_NAME, .ret = ENTRY_SAVE, .max = BT_NAME_CHARS, .label = "Name", .note = "Guests and AirPlay see this name", .done = name_done };
    if (what == EDIT_PASS)
        o = (entry_opts){ .mode = ENTRY_PASSWORD, .ret = ENTRY_GO, .max = PASS_MAX, .note = "Guests type it to join the Q2's Wi-Fi", .done = pass_done };
    else if (what == EDIT_RENAME)
        o = (entry_opts){ .mode = ENTRY_NAME, .ret = ENTRY_SAVE, .max = BT_NAME_CHARS, .label = "Rename", .done = renamed };
    if (what == EDIT_RENAME && !g) return;
    o.text = what == EDIT_RENAME ? g->name : what == EDIT_PASS ? field("hotspot_pass", text, sizeof text) : play_name(text, sizeof text);
    if (what != EDIT_PASS) o.row_y = list_selected_y(list_page_list(ui_top()), &o.row_h);
    entry_open(&o);
}
void guest_name_edit(void) { edit_text(EDIT_NAME); }

static void text_at(const char *s, int face, int px, float x, float mid, int max, int centred, uint32_t rgb) {
    run_t r;
    run_make(&r, face, TYPE(px), s, max);
    run_draw(&r, centred ? x - r.w / 2 : x, mid - TYPE(px) / 2.0f, rgb, 256);
}
/* the code on its white plate, a 2-module quiet zone round it, whole-pixel modules (patch/ui_kit.c ui_qr) */
static void qr_draw(float x, float y) {
    int cells = qr_side + 4, m = QR_PX / cells, off = (QR_PX - m * cells) / 2;
    if (m < 1) m = 1;
    fill_round((rectf_t){ x, y, QR_PX, QR_PX }, 6, 0, 0xffffff, 1, 0);
    for (int r = 0; r < qr_side; ++r)
        for (int c = 0; c < qr_side; ++c)
            if (qr[r][c])
                fill((rect_t){ (int)x + off + (c + 2) * m, (int)y + off + (r + 2) * m, m, m }, 0);
}
static int hotspot_up(void) { return is("hotspot_up", "1") && qr_side; }

/* A page's trace for a script: the list's, then which page (1 the settings, 2 a Trusted Guest's, 3
 * Hotspot) and its rows' switches on and choices checked, a bit a row */
static int set_trace(void *st, char *out, size_t room, int page, const ui_source *src) {
    (void)st;
    unsigned on = 0, chk = 0;
    int n = list_trace(out, room), rows = src->count(0);
    for (int i = 0; i < rows && i < 32; ++i) {
        ui_row r = { 0 };
        src->row(0, i, &r);
        on |= (r.flags & ROW_SWITCH && r.flags & ROW_ON ? 1u : 0u) << i;
        chk |= (r.flags & ROW_CHECK ? 1u : 0u) << i;
    }
    if (n < 0 || (size_t)n >= room) return n;
    return n + snprintf(out + n, room - (size_t)n, " gpage=%d gon=%u gchk=%u", page, on, chk);
}

/* ---- Guest Play ---- */

enum { R_SWITCH, R_NAME, R_CONNECT, R_ALLOW, R_ASK, R_TRUSTED_ONLY, R_LEAVE, R_RESUME, R_STAY, R_TRUSTED, R_GUEST, R_HOTSPOT, R_NOTE };
static int kinds[16 + GUEST_TRUSTED_MAX], n_kinds;
/* The rows, as the line says: off, the switch and the note; on, every setting and a row a Trusted Guest */
static void set_layout(void) {
    const guest_trust_t *t;
    int n = 0, guests = guest_trusted(&t);
    kinds[n++] = R_SWITCH;
    if (enabled()) {
        static const int on_rows[] = { R_NAME, R_CONNECT, R_ALLOW, R_ASK, R_TRUSTED_ONLY, R_LEAVE, R_RESUME, R_STAY };
        for (unsigned k = 0; k < sizeof on_rows / sizeof *on_rows; ++k) kinds[n++] = on_rows[k];
        if (guests) kinds[n++] = R_TRUSTED;
        for (int k = 0; k < guests; ++k) kinds[n++] = R_GUEST;
        kinds[n++] = R_HOTSPOT;
    }
    kinds[n++] = R_NOTE;
    n_kinds = n;
}
static int set_count(void *ctx) {
    (void)ctx;
    set_layout();
    return n_kinds;
}
/* the Trusted Guest row i is, -1 for another row */
static int guest_of(int i) {
    int k = 0;
    for (int j = 0; j < i && j < n_kinds; ++j) k += kinds[j] == R_GUEST;
    return i < n_kinds && kinds[i] == R_GUEST ? k : -1;
}
static void set_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    static char name[NAME_MAX];
    const guest_trust_t *t;
    int guests = guest_trusted(&t), g = guest_of(i);
    switch (i < n_kinds ? kinds[i] : -1) {
    case R_SWITCH: out->title = "Guest Play", out->flags = ROW_SWITCH | (enabled() ? ROW_ON : 0); break;
    case R_NAME: out->title = "Name", out->value = play_name(name, sizeof name); break;
    case R_CONNECT: out->title = "Let a Guest Connect", out->flags = ROW_CHEVRON; break;
    case R_ALLOW: out->title = "Allow", out->flags = ROW_HEADER; break;
    case R_ASK: out->title = "Ask Every Time", out->flags = is("allow", "trusted") ? 0 : ROW_CHECK; break;
    case R_TRUSTED_ONLY: out->title = "Trusted Guests Only", out->flags = is("allow", "trusted") ? ROW_CHECK : 0; break;
    case R_LEAVE: out->title = "When a Guest Leaves", out->flags = ROW_HEADER; break;
    case R_RESUME: out->title = "Resume My Music", out->flags = is("leave", "stay") ? 0 : ROW_CHECK; break;
    case R_STAY: out->title = "Stay Paused", out->flags = is("leave", "stay") ? ROW_CHECK : 0; break;
    case R_TRUSTED: out->title = "Trusted Guests", out->flags = ROW_HEADER; break;
    case R_GUEST: out->title = g >= 0 && g < guests ? t[g].name : "", out->flags = ROW_CHEVRON; break;
    case R_HOTSPOT: out->title = "Hotspot", out->value = is("hotspot", "1") ? "On" : "Off", out->flags = ROW_CHEVRON; break;
    case R_NOTE:
        out->title = enabled() ? "Guests play through the Q2 to what it plays to."
                               : "Turn on to let a friend's phone play through the Q2.";
        out->flags = ROW_NOTE;
        break;
    }
}
static void set_chosen(void *ctx, int i) {
    (void)ctx;
    switch (i < n_kinds ? kinds[i] : -1) {
    case R_SWITCH: api_guest_send(enabled() ? "off" : "on"); break;
    case R_NAME: edit_text(EDIT_NAME); break;
    case R_CONNECT: guest_connect_push(); break;
    case R_ASK: api_guest_send("allow ask"); break;
    case R_TRUSTED_ONLY: api_guest_send("allow trusted"); break;
    case R_RESUME: api_guest_send("leave resume"); break;
    case R_STAY: api_guest_send("leave stay"); break;
    case R_GUEST: guest_trust_push(guest_of(i)); break;
    case R_HOTSPOT: guest_hotspot_push(); break;
    }
}
static const ui_source set_src = { .count = set_count, .row = set_row, .chosen = set_chosen, .name = "guestset" };
static int set_trace_page(void *st, char *out, size_t room) { return set_trace(st, out, room, 1, &set_src); }
static ui_page set_page;
void guest_set_push(void) {
    if (!set_page.step) set_page = list_page, set_page.name = "guestset", set_page.trace = set_trace_page;
    ui_push(&set_page, (void *)&set_src);
}

/* ---- a Trusted Guest's page ---- */

static const guest_trust_t *picked_guest(void) {
    const guest_trust_t *t;
    int n = guest_trusted(&t);
    for (int k = 0; k < n; ++k)
        if (!strcmp(t[k].mac, picked)) return &t[k];
    return 0;
}
static int trust_count(void *ctx) {
    (void)ctx;
    return picked_guest() ? 4 : 0;
}
static void trust_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    static char who[NAME_MAX];
    const guest_trust_t *g = picked_guest();
    if (!g) return;
    if (i == 0) guest_short(g->name, who, sizeof who), out->title = "Rename", out->value = who;
    else if (i == 1)
        out->title = "Ask Before Playing", out->flags = ROW_SWITCH | (g->ask ? ROW_ON : 0);
    else if (i == 2)
        out->title = "Forget";
    else
        out->title = "Trusted guests play without a prompt.", out->flags = ROW_NOTE;
}
static char forgetting[40]; /* the guest the card asks about: the page may have moved on by the answer */
static void forget_answered(int n) {
    char verb[64];
    if (n != 2) return; /* Cancel, Return, the screen off or the timeout: nothing is forgotten */
    snprintf(verb, sizeof verb, "forget %s", forgetting);
    api_guest_send(verb);
    if (!strcmp(picked, forgetting) && !strcmp(ui_top_name(), "guesttrust")) ui_pop();
}
static void trust_chosen(void *ctx, int i) {
    (void)ctx;
    static const char *const rows[] = { "Cancel", "Forget" };
    const guest_trust_t *g = picked_guest();
    char verb[64], title[80];
    if (!g) return;
    if (i == 0)
        edit_text(EDIT_RENAME);
    else if (i == 1) {
        snprintf(verb, sizeof verb, "ask %s %d", g->mac, !g->ask);
        api_guest_send(verb);
    } else if (i == 2) { /* as the payload's confirm: destructive, opening on Cancel */
        snprintf(title, sizeof title, "Forget %.60s?", g->name);
        snprintf(forgetting, sizeof forgetting, "%s", g->mac);
        notice_ask_local(title, "They'll be asked before playing again.", rows, 2, 0, 1, forget_answered);
    }
}
static const ui_source trust_src = { .count = trust_count, .row = trust_row, .chosen = trust_chosen, .name = "guesttrust" };
static int trust_trace_page(void *st, char *out, size_t room) { return set_trace(st, out, room, 2, &trust_src); }
static ui_page trust_page;
int guest_trust_push(int k) {
    const guest_trust_t *t;
    if (k < 0 || k >= guest_trusted(&t)) return 0;
    snprintf(picked, sizeof picked, "%s", t[k].mac);
    if (!trust_page.step) trust_page = list_page, trust_page.name = "guesttrust", trust_page.trace = trust_trace_page;
    ui_push(&trust_page, (void *)&trust_src);
    return 1;
}

/* ---- Hotspot ---- */

static int hot_count(void *ctx) {
    (void)ctx;
    return 3;
}
static void hot_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    static char name[NAME_MAX], pass[NAME_MAX];
    if (i == 0)
        out->title = "Hotspot", out->flags = ROW_SWITCH | (is("hotspot", "1") ? ROW_ON : 0);
    else if (i == 1)
        out->title = "Name", out->value = field("hotspot_name", name, sizeof name);
    else
        out->title = "Password", out->value = field("hotspot_pass", pass, sizeof pass);
}
static void hot_chosen(void *ctx, int i) {
    (void)ctx;
    if (i == 0)
        api_guest_send(is("hotspot", "1") ? "hotspot off" : "hotspot on");
    else
        edit_text(i == 1 ? EDIT_NAME : EDIT_PASS);
}
static const ui_source hot_src = { .count = hot_count, .row = hot_row, .chosen = hot_chosen, .name = "hotspot" };
static int hot_trace_page(void *st, char *out, size_t room) { return set_trace(st, out, room, 3, &hot_src); }
/* the rows, then under them the code while the hotspot runs, else when it would */
static void hot_draw(void *st, rect_t r) {
    list_page.draw(st, r);
    uint32_t primary = tok(TOK_PRIMARY), tertiary = tok(TOK_TERTIARY);
    if (!hotspot_up()) {
        text_at(is("hotspot", "1") ? "Starts while Guest Play is on" : "For AirPlay, Spotify Connect and DLNA guests",
                FACE_REGULAR, 13, GC_X, HS_TOP + 10, 327, 0, tertiary);
        return;
    }
    qr_draw(HS_QR_X, HS_TOP);
    text_at("Scan to join", FACE_MEDIUM, 17, HS_SIDE_X, HS_TOP + 14, 227, 0, primary);
    text_at("Then play from AirPlay,", FACE_REGULAR, 14, HS_SIDE_X, HS_TOP + 38, 227, 0, tertiary);
    text_at("Spotify or a DLNA app", FACE_REGULAR, 14, HS_SIDE_X, HS_TOP + 56, 227, 0, tertiary);
}
static ui_page hot_page;
void guest_hotspot_push(void) {
    if (!hot_page.step)
        hot_page = list_page, hot_page.name = "hotspot", hot_page.trace = hot_trace_page, hot_page.draw = hot_draw;
    ui_push(&hot_page, (void *)&hot_src);
}

/* ---- Let a Guest Connect ---- */

static int conn_open_n; /* the page is open */
static rectf_t done_rect(void) { return (rectf_t){ (SCREEN_W - GC_PILL_W) / 2.0f, GC_PILL_Y, GC_PILL_W, PILL_H }; }
/* the name a phone sees, play_name */
static void conn_draw(void *st, rect_t r) {
    (void)st;
    char name[NAME_MAX], s[64], v[16];
    uint32_t primary = tok(TOK_PRIMARY), secondary = tok(TOK_SECONDARY), tertiary = tok(TOK_TERTIARY);
    fill(r, tok(TOK_CANVAS));
    play_name(name, sizeof name);
    text_at("On your phone, connect to", FACE_REGULAR, 16, GC_X, GC_LEAD_Y, 260, 0, secondary);
    text_at(name, FACE_MEDIUM, 30, GC_X, GC_NAME_Y, 250, 0, primary);
    const image_t *bt = icon("bttoast_bt_off."); /* tools/art.py's grey Bluetooth rune, in its own ink */
    if (bt) image_draw(bt, (rectf_t){ GC_X, GC_BT_Y - GLYPH / 2.0f, GLYPH, GLYPH }, 0, 0, 256, -1);
    text_at("in Bluetooth settings", FACE_REGULAR, 16, GC_X + GLYPH + 6, GC_BT_Y, 240, 0, secondary);
    /* the window's two minutes: a ring from the top, clockwise, emptying as they go, m:ss in it */
    int left = atoi(field("window", v, sizeof v));
    if (left > 0) {
        float share = (float)(left > 120 ? 120 : left) / 120, step = 6.2831853f / 96;
        for (float a = 0; a < share * 6.2831853f; a += step) {
            float b = fminf(a + step, share * 6.2831853f);
            stroke_line(GC_RING_CX + GC_RING_R * sinf(a), GC_RING_CY - GC_RING_R * cosf(a), GC_RING_CX + GC_RING_R * sinf(b),
                        GC_RING_CY - GC_RING_R * cosf(b), 3, RGB_ACCENT, 1);
        }
    }
    snprintf(s, sizeof s, "%d:%02d", left / 60, left % 60);
    text_at(s, FACE_REGULAR, 16, GC_RING_CX, GC_RING_CY, 60, 1, primary);
    if (hotspot_up()) { /* AirPlay and Spotify guests: the hotspot's code */
        qr_draw(GC_QR_X, GC_QR_Y);
        text_at("AirPlay or Spotify?", FACE_MEDIUM, 17, GC_SIDE_X, GC_QR_Y + 14, 227, 0, primary);
        text_at("Scan to join the Q2's Wi-Fi,", FACE_REGULAR, 14, GC_SIDE_X, GC_QR_Y + 40, 227, 0, tertiary);
        snprintf(s, sizeof s, "then pick %s", name);
        text_at(s, FACE_REGULAR, 14, GC_SIDE_X, GC_QR_Y + 58, 227, 0, tertiary);
    }
    rectf_t pill = done_rect(); /* Done, the one selectable thing: selected */
    fill_round(pill, PILL_H / 2.0f, 0, RGB_ACCENT, 1, 0);
    text_at("Done", FACE_REGULAR, 18, SCREEN_W / 2.0f, GC_PILL_Y + PILL_H / 2.0f, GC_PILL_W, 1, tok(TOK_ON_ACCENT));
}
static void conn_done(void) {
    api_guest_send("close");
    ui_pop();
}
static void conn_event(void *st, const input_t *e) {
    (void)st;
    rectf_t p = done_rect();
    if (e->type == IN_KEY_UP && (e->value == KEY_UI_CENTRE || e->value == KEY_UI_RETURN))
        conn_done();
    else if (e->type == IN_TOUCH_UP && e->x >= p.x && e->x < p.x + p.w && e->y >= p.y && e->y < p.y + p.h)
        conn_done();
}
static void *conn_open(void *arg) {
    (void)arg;
    icon("bttoast_bt_off."); /* loaded now: a draw reads no file */
    api_guest_send("open");
    conn_open_n = 1;
    return 0;
}
static void conn_close(void *st) {
    (void)st;
    conn_open_n = 0;
}
static int conn_trace(void *st, char *out, size_t room) {
    (void)st;
    char name[NAME_MAX]; /* the name it shows, by its length: a trace's values are numbers */
    return snprintf(out, room, "sel=0 gpage=4 gname=%zu", strlen(play_name(name, sizeof name)));
}
static const ui_page conn_page = { .name = "guestconnect",
                                   .open = conn_open,
                                   .event = conn_event,
                                   .draw = conn_draw,
                                   .close = conn_close,
                                   .trace = conn_trace };
void guest_connect_push(void) {
    if (!conn_open_n) ui_push(&conn_page, 0);
}

/* ---- the service's lines ---- */

/* A status line or the Trusted Guests' end (ui/guest.c): the code made again when its text changed,
 * every list's rows asked again, and a page of these, or Bluetooth's with its Guest Play row, drawn again. */
void guest_set_changed(void) {
    char text[sizeof line_qr];
    field("hotspot_qr", text, sizeof text);
    if (strcmp(text, line_qr)) {
        snprintf(line_qr, sizeof line_qr, "%s", text);
        qr_side = *text ? qr_encode(text, qr) : 0;
    }
    list_rows_changed();
    const char *top = ui_top_name();
    if (!strcmp(top, "guestset") || !strcmp(top, "guesttrust") || !strcmp(top, "hotspot") || !strcmp(top, "guestconnect") ||
        !strcmp(top, "bluetooth"))
        ui_mark_all();
}
