/* Settings > Car Remote on Vamp OS, q2ui's own: today's payload page (patch/carremote_page.c,
 * docs/oled-design.md#car-remote) over what VampOS's q2gate serves at the pin (test/vamp_docs.pin:
 * docs/gate.md's Car Remote and its pipe rows `set car`, `carpair`, `carpairend`, `carforget`,
 * `carrename`; docs/carrd.md).
 *
 * Each tick q2gate writes car_file (/tmp/q2ui.car, --car) from coda-rc's files, without the keys:
 * `on 0|1` (the switch, [Q2POD] CARREMOTE), `ble 0|1` (a phone's Bluetooth scan finds the Q2),
 * `code NNNNNN|-` (the pairing code while Pair a Phone is up), `iroh HEX64|-` and `relay URL|-`
 * (q2-iroh's endpoint id and home relay), `addr IP|-` (the Wi-Fi address), then a line a paired
 * phone in the peers file's order: its 16-hex id, connected (0|1), the link (0 Wi-Fi, 1 Bluetooth),
 * when it paired and when it was last connected (seconds since 1970, 0 unknown), and its name with
 * `\` and newline as `\\` and `\n`. The pages read it again when it changes, polled in their step
 * every CAR_POLL_MS (a draw opens no file).
 *
 * - Car Remote: the switch (`set car 0|1`, shown at once until the file says so), its caption while
 * selected; on, Pair a Phone in the accent and a row a phone (its name, its state at the right:
 * "Connected · Wi-Fi", "Last seen Friday", "Not connected"), each opening the phone's page; on with
 * none paired, a note saying so and Pair a Phone, selected as the page opens.
 * - A phone's page: Status, Paired, Last Connected, Rename (its name; the letter strip, `carrename
 * ID NAME`, NAME its edge spaces gone and at most 31 bytes, its `\` and newline escaped by
 * player_line; "Name can't be empty" and "Could not rename the phone" as cr_rename_done) and Forget Phone,
 * which asks on the danger card, Cancel first, and sends `carforget ID` at its Forget. It opens on
 * Rename, and closes when the phone leaves the file.
 * - Pair a Phone: `carpair` as it opens and `carpairend` as it closes, q2gate making a code
 * meanwhile. What it shows is the payload's cr_howto_mode: the QR code (cr_qr_text's
 * Q2MUSE:1:CODE:IROH:ADDR:RELAY in capitals) with the code under it while q2-iroh's id is known, a
 * code was made and the Q2 can be reached (a relay or a Wi-Fi address); else the code alone while a
 * phone can find it (Bluetooth or the Wi-Fi); else the steps to make it reachable. A phone added to
 * the file while it is up, or one whose paired time changed, has paired: the page closes and toasts
 * "NAME paired" with the Positive check-circle, as the payload's carremote_paired.
 *
 * The code and the iroh id are the owner's secrets: neither goes into a trace, the stats or a log.
 * The QR code is made in the poll, so a draw reads and makes nothing. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "q2ui.h"

#define CAR_POLL_MS 500
#define PHONES_MAX 8 /* patch/carremote_page.c CR_PEERS_MAX */
#define NAME_BYTES                                                                                 \
    31 /* coda-rc's peers file's name field less its NUL (gate.md: at most 31 bytes) */
/* Pair a Phone's QR code: the plate at x 20, y 58, 180 px a side, the words beside it from x 216
 * (CR_QR_*) */
#define QR_X 20
#define QR_Y 58
#define QR_PX 180
#define SIDE_X 216

const char *car_file = "/tmp/q2ui.car";

struct phone {
    char id[17], name[64];
    int online, link;  /* link 0 Wi-Fi, 1 Bluetooth */
    long paired, seen; /* 0 unknown */
};
static struct car {
    int on, ble;
    char code[8], iroh[72], relay[200], addr[48]; /* "" for the file's "-" */
    int n;
    struct phone p[PHONES_MAX];
} car;
static struct stat car_st;  /* the file as last read */
static uint64_t car_polled; /* ui_time() of the last look */
static int want = -1;       /* the switch flipped here, until the file has it; -1 none */
static char picked[17];     /* the phone whose page is open */
static char forgetting[17]; /* the phone the card asks about */
static int pairing;         /* Pair a Phone is open */
static unsigned char qr[QR_MAX][QR_MAX];
static int qr_side;       /* 0: none made */
static char qr_text[400]; /* the text it was made of */

static int on(void) {
    if (want >= 0 && want == car.on) want = -1;
    return want >= 0 ? want : car.on;
}
static void word(char *out, size_t room, const char *v) {
    snprintf(out, room, "%s", strcmp(v, "-") ? v : "");
}
/* the file into c; 0 when it could not be read */
static int car_read(struct car *c) {
    FILE *f = fopen(car_file, "r");
    char line[400], v[300];
    memset(c, 0, sizeof *c);
    if (!f) return 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        int a, b, at = 0;
        long p, s;
        struct phone *q = &c->p[c->n];
        if (sscanf(line, "on %d", &a) == 1)
            c->on = a == 1;
        else if (sscanf(line, "ble %d", &a) == 1)
            c->ble = a == 1;
        else if (sscanf(line, "code %299s", v) == 1)
            word(c->code, sizeof c->code, v);
        else if (sscanf(line, "iroh %299s", v) == 1)
            word(c->iroh, sizeof c->iroh, v);
        else if (sscanf(line, "relay %299s", v) == 1)
            word(c->relay, sizeof c->relay, v);
        else if (sscanf(line, "addr %299s", v) == 1)
            word(c->addr, sizeof c->addr, v);
        else if (c->n < PHONES_MAX &&
                 sscanf(line, "%16s %d %d %ld %ld %n", q->id, &a, &b, &p, &s, &at) == 5 && at &&
                 strlen(q->id) == 16) {
            unsigned k = 0; /* the name's \\ and \n undone, as the Bluetooth file's
                               (page_bluetooth.c read_devices) */
            for (const char *t = line + at; *t && k < sizeof q->name - 1; ++t)
                q->name[k++] = *t == '\\' && t[1] ? (*++t == 'n' ? '\n' : *t) : *t;
            q->name[k] = 0;
            q->online = a == 1, q->link = b == 1, q->paired = p, q->seen = s;
            ++c->n;
        }
    }
    fclose(f);
    return 1;
}

/* ---- Pair a Phone's mode (patch/carremote_page.c cr_howto_mode) ---- */
enum { BY_NONE, BY_CODE, BY_QR };
static int howto_mode(void) {
    if (strlen(car.iroh) == 64 && *car.code && (*car.addr || *car.relay)) return BY_QR;
    return *car.addr || car.ble ? BY_CODE : BY_NONE;
}
/* cr_qr_text: Q2MUSE:1:<code>:<endpoint id>:<Wi-Fi address>:<relay>, in capitals; "" when not BY_QR
 */
static void qr_compose(char *out, size_t room) {
    *out = 0;
    if (howto_mode() != BY_QR) return;
    snprintf(out, room, "Q2MUSE:1:%s:%s:%s:%s", car.code, car.iroh, car.addr, car.relay);
    for (char *c = out; *c; ++c)
        if (*c >= 'a' && *c <= 'z') *c -= 32;
}

static const char *top(void) { return ui_top_name(); }
/* the phone a pairing has just written into the file, as against was: one whose id was not there, or whose paired time
 * changed (the same phone paired again); 0 none */
static const struct phone *new_pairing(const struct car *was) {
    for (int i = 0; i < car.n; ++i) {
        int k = 0;
        while (k < was->n && strcmp(was->p[k].id, car.p[i].id)) ++k;
        if (k == was->n || was->p[k].paired != car.p[i].paired) return &car.p[i];
    }
    return 0;
}
/* The file looked at again (every CAR_POLL_MS from a page's step): read when it changed, every
 * list's rows asked again and the screen drawn again when what it says did, the QR code made again
 * when its text did. A phone whose page is up gone from the file closes it, and one paired while
 * Pair a Phone is up (new_pairing) closes that with its toast. 1: a page closed (the caller's state
 * is gone). */
static int car_poll(void) {
    struct stat st;
    uint64_t now = ui_time();
    ui_wake_ms(CAR_POLL_MS);
    if (car_polled && now - car_polled < CAR_POLL_MS * 1000ull) return 0;
    car_polled = now;
    int have = !stat(car_file, &st);
    if (have && st.st_ino == car_st.st_ino && st.st_size == car_st.st_size &&
        st.st_mtime == car_st.st_mtime && st.st_mtim.tv_nsec == car_st.st_mtim.tv_nsec)
        return 0;
    if (have)
        car_st = st;
    else
        memset(&car_st, 0, sizeof car_st);
    struct car was = car;
    car_read(&car);
    if (!memcmp(&was, &car, sizeof car)) return 0;
    char text[sizeof qr_text];
    qr_compose(text, sizeof text);
    if (strcmp(text, qr_text)) {
        snprintf(qr_text, sizeof qr_text, "%s", text);
        qr_side = *text ? qr_encode(text, qr) : 0;
    }
    memset(text, 0, sizeof text);
    list_rows_changed();
    ui_mark_all();
    if (notice_up())
        return 0; /* the card's answer acts first; the change is seen at the next look */
    const struct phone *paired = !strcmp(top(), "carpair") ? new_pairing(&was) : 0;
    if (paired) {
        char text[sizeof paired->name + 8];
        snprintf(text, sizeof text, "%s paired", *paired->name ? paired->name : "Phone");
        ui_pop();
        notice_toast_glyph("usbtoast_ejected.", text); /* the Positive check-circle (tools/art.py USB_TOASTS) */
        return 1;
    }
    int found = 0;
    for (int i = 0; i < car.n; ++i) found |= !strcmp(car.p[i].id, picked);
    if (!strcmp(top(), "carphone") && !found) {
        ui_pop();
        return 1;
    }
    return 0;
}

/* ---- words for times (patch/carremote_page.c cr_date, cr_when) ---- */
static const char *const months[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                      "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
static const char *const days[] = { "Sunday",   "Monday", "Tuesday", "Wednesday",
                                    "Thursday", "Friday", "Saturday" };
/* a local calendar day's number, for Today and Yesterday (cr_day) */
static long day_of(const struct tm *tm, time_t t) { return (long)((t + tm->tm_gmtoff) / 86400); }
/* "Nov 12", the year added when it is not this one; 0 for unknown */
static const char *date_of(char *out, size_t room, long when) {
    time_t t = (time_t)when, n = (time_t)status_time();
    struct tm a, b;
    if (!when || !localtime_r(&t, &a) || !localtime_r(&n, &b)) return 0;
    if (a.tm_year == b.tm_year)
        snprintf(out, room, "%s %d", months[a.tm_mon % 12], a.tm_mday);
    else
        snprintf(out, room, "%s %d, %d", months[a.tm_mon % 12], a.tm_mday, a.tm_year + 1900);
    return out;
}
/* Today, Yesterday, the weekday within the week, else the date; 0 for unknown */
static const char *day_said(char *out, size_t room, long when) {
    time_t t = (time_t)when, n = (time_t)status_time();
    struct tm a, b;
    if (!when || !localtime_r(&t, &a) || !localtime_r(&n, &b)) return 0;
    long ago = day_of(&b, n) - day_of(&a, t);
    if (ago == 0)
        snprintf(out, room, "Today");
    else if (ago == 1)
        snprintf(out, room, "Yesterday");
    else if (ago > 1 && ago < 7)
        snprintf(out, room, "%s", days[a.tm_wday % 7]);
    else
        return date_of(out, room, when);
    return out;
}

static const struct phone *picked_phone(void) {
    for (int i = 0; i < car.n; ++i)
        if (!strcmp(car.p[i].id, picked)) return &car.p[i];
    return 0;
}

/* ---- Pair a Phone ---- */

static void text_at(const char *s, int face, int px, float x, float mid, int max, int align,
                    uint32_t rgb) {
    run_t r;
    run_make(&r, face, TYPE(px), s, max);
    float at = align == 1 ? x - r.w / 2 : x;
    run_draw(&r, at, mid - TYPE(px) / 2.0f, rgb, 256);
}
/* the code on its white plate, a 2-module quiet zone round it, whole-pixel modules (guest_set.c
 * qr_draw's) */
static void qr_draw(float x, float y) {
    int cells = qr_side + 4, m = QR_PX / cells, off = (QR_PX - m * cells) / 2;
    if (m < 1) m = 1;
    fill_round((rectf_t){ x, y, QR_PX, QR_PX }, 6, 0, 0xffffff, 1, 0);
    for (int r = 0; r < qr_side; ++r)
        for (int c = 0; c < qr_side; ++c)
            if (qr[r][c])
                fill((rect_t){ (int)x + off + (c + 2) * m, (int)y + off + (r + 2) * m, m, m }, 0);
}
/* BY_QR: the plate, the code under it in two groups of three, and beside it what to do in the Vamp
 * app's words, where it works from, Bluetooth while it advertises and the Wi-Fi address
 * (cr_howto_qr) */
static void howto_qr(void) {
    static const char *const how[] = { "Tap Pair a Vamp,", "then scan this or", "type the code" };
    char code[8], line[64];
    int tw = SCREEN_W - SIDE_X - 12, foot = QR_Y + QR_PX + 26;
    float y = 72;
    uint32_t primary = tok(TOK_PRIMARY), secondary = tok(TOK_SECONDARY), muted = tok(TOK_TERTIARY);
    qr_draw(QR_X, QR_Y);
    snprintf(code, sizeof code, "%.3s %.3s", car.code, car.code + 3);
    text_at(code, FACE_MEDIUM, 28, QR_X + QR_PX / 2.0f, foot, QR_PX, 1, primary);
    text_at("On your phone, open", FACE_REGULAR, 14, SIDE_X, y, tw, 0, secondary);
    text_at("the Vamp app", FACE_MEDIUM, 16, SIDE_X, y += 20, tw, 0, primary);
    y += 5;
    for (int i = 0; i < 3; ++i)
        text_at(how[i], FACE_REGULAR, 14, SIDE_X, y += 17, tw, 0, secondary);
    y += 5;
    text_at(*car.relay ? "Works from any" : "Phone on the same", FACE_REGULAR, 14, SIDE_X, y += 17,
            tw, 0, muted);
    text_at(*car.relay ? "network" : "Wi-Fi as this Vamp", FACE_REGULAR, 14, SIDE_X, y += 17, tw, 0,
            muted);
    if (car.ble) {
        y += 3;
        text_at("Or nearby,", FACE_REGULAR, 14, SIDE_X, y += 17, tw, 0, muted);
        text_at("by Bluetooth", FACE_REGULAR, 14, SIDE_X, y += 17, tw, 0, muted);
    }
    if (*car.addr) {
        snprintf(line, sizeof line, "Wi-Fi %s", car.addr);
        text_at(line, FACE_REGULAR, 13, SIDE_X, y + 20, tw, 0, muted);
    }
    text_at("Waiting\xe2\x80\xa6", FACE_REGULAR, 14, SIDE_X, foot, tw, 0, secondary);
}
/* BY_CODE: the code big near the top (or, with none made, that it shows when the phone asks), what
 * to do, how a phone finds this Vamp now, and that it waits (cr_howto_code) */
static void howto_code(void) {
    static const char *const how[2][3] = {
        { "On your phone, open the Vamp app", "and tap Pair a Vamp. The code",
          "shows when your phone asks" },
        { "On your phone, open the Vamp app,", "tap Pair a Vamp and type this code", 0 }
    };
    char code[8], line[64];
    int c = *car.code != 0;
    float y = 70;
    uint32_t primary = tok(TOK_PRIMARY), muted = tok(TOK_TERTIARY);
    if (c) {
        snprintf(code, sizeof code, "%.3s %.3s", car.code, car.code + 3);
        text_at(code, FACE_MEDIUM, 40, SCREEN_W / 2.0f, y + 20, 327, 1, primary);
        y += 64;
    }
    for (int i = 0; i < 3 && how[c][i]; ++i, y += 20)
        text_at(how[c][i], FACE_REGULAR, 15, 24, y, 327, 0, primary);
    y += 12;
    if (car.ble)
        text_at("Bluetooth  Phones nearby can find it", FACE_REGULAR, 14, 24, y, 327, 0, muted),
            y += 20;
    if (*car.addr) {
        snprintf(line, sizeof line, "Wi-Fi  %s", car.addr);
        text_at(line, FACE_REGULAR, 14, 24, y, 327, 0, muted);
        text_at("Phone on the same Wi-Fi", FACE_REGULAR, 14, 24, y += 20, 327, 0, muted);
        y += 20;
    }
    text_at("Waiting for a phone\xe2\x80\xa6", FACE_REGULAR, 14, 24, y + 12, 327, 0,
            tok(TOK_SECONDARY));
}
/* BY_NONE: the numbered steps to make it reachable (step 2's second line has no number), then "Not
 * reachable yet" (cr_howto_paint) */
static void howto_none(void) {
    static const char *const steps[] = { "Turn on Bluetooth, or", "join a Wi-Fi network in",
                                         "Settings > Wi-Fi", "Come back here to pair" };
    float y = 66;
    uint32_t primary = tok(TOK_PRIMARY);
    for (int i = 0, n = 0; i < 4; ++i, y += i == 2 ? 20 : 28) {
        if (i != 2) {
            char digit[4];
            fill_round((rectf_t){ 24, y - 10, 20, 20 }, 10, 0, tok(TOK_RAISED_2), 1, 0);
            snprintf(digit, sizeof digit, "%d", ++n);
            text_at(digit, FACE_MEDIUM, 13, 34, y, 20, 1, 0xffffff);
        }
        text_at(steps[i], FACE_REGULAR, 15, 54, y, SCREEN_W - 54 - 24, 0, primary);
    }
    text_at("Vamp", FACE_MEDIUM, 17, 24, 190, 327, 0, primary);
    text_at("Not reachable yet", FACE_REGULAR, 14, 24, 214, 327, 0, tok(TOK_TERTIARY));
}
static void pair_draw(void *st, rect_t r) {
    (void)st;
    fill(r, tok(TOK_CANVAS));
    int mode = howto_mode();
    if (mode == BY_QR && qr_side)
        howto_qr();
    else if (mode != BY_NONE)
        howto_code();
    else
        howto_none();
}
static void pair_step(void *st) {
    (void)st;
    car_poll();
}
static void pair_event(void *st, const input_t *e) {
    (void)st;
    if (e->type == IN_KEY_UP && e->value == KEY_UI_RETURN) ui_pop();
}
static void *pair_open(void *arg) {
    (void)arg;
    pairing = 1;
    player_line("carpair", 0);
    return 0;
}
static void pair_close(void *st) {
    (void)st;
    pairing = 0;
    player_line("carpairend", 0);
}
/* the mode (BY_*) and the QR code's side, 0 with none: never the code or the id */
static int pair_trace(void *st, char *out, size_t room) {
    (void)st;
    return snprintf(out, room, "sel=0 cpage=3 mode=%d qr=%d", howto_mode(),
                    howto_mode() == BY_QR ? qr_side : 0);
}
static const ui_page pair_page = { .name = "carpair",
                                   .open = pair_open,
                                   .event = pair_event,
                                   .step = pair_step,
                                   .draw = pair_draw,
                                   .close = pair_close,
                                   .trace = pair_trace };
int carremote_pair_push(void) {
    if (!pairing) ui_push(&pair_page, 0);
    return 1;
}

/* ---- a phone's page ---- */

enum { P_STATUS, P_PAIRED, P_LAST, P_RENAME, P_FORGET, P_ROWS };
static int phone_count(void *ctx) {
    (void)ctx;
    return picked_phone() ? P_ROWS : 0;
}
static void phone_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    static char status[40], paired[24], last[24];
    static const char *const labels[] = { "Status", "Paired", "Last Connected", "Rename",
                                          "Forget Phone" };
    const struct phone *q = picked_phone();
    if (!q || i < 0 || i >= P_ROWS) return;
    out->title = labels[i];
    if (i == P_STATUS)
        snprintf(status, sizeof status, "%s",
                 !q->online ? "Not connected"
                 : q->link  ? "Connected \xc2\xb7 Bluetooth"
                            : "Connected \xc2\xb7 Wi-Fi"),
            out->value = status;
    else if (i == P_PAIRED)
        out->value = date_of(paired, sizeof paired, q->paired) ? paired : "Unknown";
    else if (i == P_LAST)
        out->value = q->online ? "Now" : day_said(last, sizeof last, q->seen) ? last : "Unknown";
    else if (i == P_RENAME)
        out->value = q->name, out->flags = ROW_CHEVRON;
    else
        out->flags = ROW_DANGER;
}
/* the phone's new name, its edge spaces gone and NAME_BYTES at most, sent as `carrename ID NAME`;
 * what is wrong in the payload's words (patch/carremote_page.c cr_rename_done) */
static const char *renamed(const char *text) {
    char name[NAME_BYTES + 1], verb[32];
    size_t a = 0, b = strlen(text), esc = 0;
    while (text[a] == ' ') ++a;
    while (b > a && text[b - 1] == ' ') --b;
    snprintf(name, sizeof name, "%.*s", (int)(b - a), text + a);
    if (!*name) return "Name can't be empty";
    for (const char *c = name; *c; ++c) esc += *c == '\\' || *c == '\n' ? 2 : 1;
    snprintf(verb, sizeof verb, "carrename %s", picked);
    /* a name of many backslashes escapes past the pipe's line: not sent, as a rename the payload could not write, with
     * the payload's words rather than player_line's own "Too long to send" */
    if (strlen(verb) + 1 + esc > 76 || player_line(verb, name)) return "Could not rename the phone";
    return 0;
}
static void forget_answered(int n) {
    char verb[32];
    if (n != 2) return; /* Cancel, Return or the card withdrawn: nothing is forgotten */
    snprintf(verb, sizeof verb, "carforget %s", forgetting);
    if (player_line(verb, 0)) {
        notice_toast("Could not forget the phone");
        return;
    }
    if (!strcmp(picked, forgetting) && !strcmp(top(), "carphone"))
        ui_pop(); /* back on Car Remote */
}
static void phone_chosen(void *ctx, int i) {
    (void)ctx;
    static const char *const choices[] = { "Cancel", "Forget Phone" };
    static char title[80];
    const struct phone *q = picked_phone();
    if (!q) return;
    if (i == P_RENAME) {
        strip_opts o = {
            .text = q->name, .max = NAME_BYTES, .label = "Rename", .ret = STRIP_GO, .done = renamed
        };
        o.row_y = list_selected_y(list_page_list(ui_top()), &o.row_h);
        strip_edit(&o);
    } else if (i == P_FORGET) {
        snprintf(title, sizeof title, "Forget %.60s?", q->name);
        snprintf(forgetting, sizeof forgetting, "%s", q->id);
        notice_ask_local(title, "It has to pair again to control\nthis Vamp.", choices, 2, 0, 1,
                         forget_answered);
    } /* Status, Paired and Last Connected are to read */
}
static void list_step_polled(void *st) {
    if (!car_poll()) list_page.step(st);
}
static int phone_trace(void *st, char *out, size_t room) {
    (void)st;
    int n = list_trace(out, room);
    return n + snprintf(out + n, n < (int)room ? room - (size_t)n : 0, " cpage=2");
}
static ui_page phone_page;
int carremote_phone_push(int k) {
    if (k < 0 || k >= car.n) return 0;
    snprintf(picked, sizeof picked, "%s", car.p[k].id);
    if (!phone_page.step)
        phone_page = list_page, phone_page.name = "carphone", phone_page.step = list_step_polled,
        phone_page.trace = phone_trace;
    ui_source src = { .count = phone_count, .row = phone_row, .chosen = phone_chosen };
    ui_push(&phone_page, &src);
    ui_select_top(P_RENAME);
    return 1;
}

/* ---- Car Remote ---- */

enum { C_SWITCH, C_PAIR, C_NOTE };
/* row i's kind: the switch, Pair a Phone, the note with none paired, else phone i less the rows
 * before */
static int kind_of(int i, int *phone) {
    *phone = -1;
    if (i == 0) return C_SWITCH;
    if (!car.n) return i == 1 ? C_NOTE : C_PAIR;
    if (i == 1) return C_PAIR;
    *phone = i - 2;
    return -1;
}
static int count(void *ctx) {
    (void)ctx;
    return !on() ? 1 : car.n ? 2 + car.n : 3;
}
static void row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    static char state[PHONES_MAX][40];
    int p, kind = kind_of(i, &p);
    if (kind == C_SWITCH)
        out->title = "Car Remote", out->flags = ROW_SWITCH | (on() ? ROW_ON : 0),
        out->caption = "Control your Vamp from Android Auto with the Vamp app.";
    else if (kind == C_PAIR)
        out->title = "Pair a Phone", out->flags = ROW_ACCENT, out->icon = icon("plact_add");
    else if (kind == C_NOTE)
        out->title = "No Paired Phones\nOpen the Vamp app on your phone to pair",
        out->flags = ROW_NOTE;
    else if (p >= 0 && p < car.n) {
        const struct phone *q = &car.p[p];
        char day[24];
        if (q->online)
            snprintf(state[p], sizeof state[p], "Connected \xc2\xb7 %s",
                     q->link ? "Bluetooth" : "Wi-Fi");
        else if (day_said(day, sizeof day, q->seen))
            snprintf(state[p], sizeof state[p], "Last seen %s", day);
        else
            snprintf(state[p], sizeof state[p], "Not connected");
        out->title = q->name, out->value = state[p], out->flags = ROW_CHEVRON,
        out->icon = icon("crphone");
    }
}
static void chosen(void *ctx, int i) {
    (void)ctx;
    int p, kind = kind_of(i, &p);
    if (kind == C_SWITCH) {
        int next = !on();
        if (player_set("car", next)) return;
        want = next;
        list_rows_changed();
        ui_mark_all();
    } else if (kind == C_PAIR)
        carremote_pair_push();
    else if (p >= 0)
        carremote_phone_push(p);
}
static int trace(void *st, char *out, size_t room) {
    (void)st;
    int n = list_trace(out, room);
    return n + snprintf(out + n, n < (int)room ? room - (size_t)n : 0, " cpage=1 con=%d phones=%d",
                        on(), car.n);
}
static ui_page page;
void carremote_push(void) {
    if (!page.step)
        page = list_page, page.name = "carremote", page.step = list_step_polled, page.trace = trace;
    icon("plact_add"), icon("crphone"); /* loaded now: a draw reads no file */
    want = -1, car_polled = 0;
    memset(&car_st, 0, sizeof car_st);
    car_read(&car);
    char text[sizeof qr_text];
    qr_compose(text, sizeof text);
    snprintf(qr_text, sizeof qr_text, "%s", text);
    qr_side = *text ? qr_encode(text, qr) : 0;
    memset(text, 0, sizeof text);
    struct stat st;
    if (!stat(car_file, &st)) car_st = st;
    ui_source src = { .count = count, .row = row, .chosen = chosen, .name = "carremote" };
    ui_push(&page, &src);
    if (on() && !car.n) ui_select_top(2); /* Pair a Phone, the empty state's button */
}
