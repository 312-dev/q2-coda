/* Guest Play (docs/oled-design.md#guest-play), q2ui's own over Q2GUEST/1 (docs/platform/guest.md on
 * feat/vamp-os-base): ui/api.c keeps the service's status line and hands each one here
 * (guest_changed), with its events (guest_event) and the Trusted Guests' lines
 * (guest_trusted_line). It does what today's payload does (patch/guest_ui.c and patch/guest.c,
 * docs/internals.md#guest-play-screens):
 *
 * - Asking. state=asking puts the guest's question on the confirmation card (notice_ask_timed,
 * docs/oled-design.md #pairing): "Pair with NAME?", "Wants to play music." (and, with a first
 * pairing's code, "Check it's on Alex's phone." over the code as two threes), Allow Once (lit: one
 * Centre answers), Always Allow and Decline, counting the service's countdown down to Decline.
 * state=replace asks "Replace NAME?", Keep NAME (lit) or Replace, counting to Keep. Return, or the
 * screen going dark, answers the safe way (Decline, Keep). A question the service settled (its own
 * 30 s, the guest gone) or another guest's is taken off the card.
 * - Events. Each one a toast, worded as today's; `failed` opens Couldn't Connect, whose Try Again
 * sends `open`.
 * - The guest's Now Playing. A phone's guest starting (playing or paused from any other state,
 * `source` empty) opens it: the art's place, the guest's song, "Playing from" the guest, the path
 * to where it plays and each leg's codec line, and Stop Guest Play. Centre (or a tap on Stop Guest
 * Play) sends `stop`; Play/Pause, Next and Previous go to the guest's phone (`key
 * toggle|next|prev`); Return leaves it, the guest playing on. It closes itself when the guest is
 * gone. Home's first row reads Guest Play while a guest plays (page_home.c).
 * - The owner's music. At a phone's guest's start the Library is paused through Q2PLAY/1 (`pause`)
 * when it played, and when the guest goes it is resumed (`resume`) unless leave=stay.
 *
 * - Its settings. Guest Play's settings pages are ui/guest_set.c's, reading the line and the Trusted
 * Guests through guest_field and guest_trusted, and drawn again at each line and each list's end.
 *
 * Every field a page draws is the copy taken here when the line came: a draw reads no socket. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "q2ui.h"

#define LINE_ROOM 1600 /* a status line: ui/api.c guest_status */
#define SAFE_SECS                                                                                  \
    30 /* the service's countdown when its line says none: it declines or keeps after 30 s */

/* the guest's Now Playing (oled-design.md#guest-play G5, patch/guest_ui.c GU_*): the art's place at
 * the left, the words beside it, the path and its legs across, the pill under them */
#define ART 104
#define ART_X 24
#define ART_Y 50
#define ART_R 8
#define TEXT_X 144
#define TEXT_W 207
#define TITLE_Y 66 /* each a line's middle */
#define ARTIST_Y 94
#define FROM_Y 122
#define PAUSED_Y 142
#define PATH_Y 178
#define LEG_Y 202
#define LEG_DY 19
#define PILL_Y 244
#define PILL_H 32
#define PILL_PAD 18
#define GLYPH 15
#define WIDE 327 /* the path's and legs' width, centred */
/* Couldn't Connect, a mode page (patch/feedback.c MODE_*, patch/ui_kit.h MODE_R): the stack with
 * its pill */
#define MODE_TOP 40
#define MODE_STACK 204
#define MODE_R 46
#define MODE_TITLE_Y 120 /* from the stack's top: each a line's middle, the pill its top */
#define MODE_LINE_Y 148
#define MODE_PILL_Y 172
#define MODE_PILL_PAD 22

static struct {
    char line[LINE_ROOM]; /* the last status line */
    int state;            /* G_* */
    int active;           /* a guest playing or paused, as last seen */
    int ask, ask_serial;  /* the question on the card: ASK_*, its serial */
    char ask_mac[40];
    int was_playing; /* the owner's music played when a phone's guest started */
    int np_open, fail_open;
    char fail_name[64];
} gu;
enum { G_NONE, G_OFF, G_IDLE, G_OPEN, G_ASKING, G_REPLACE, G_PLAYING, G_PAUSED };
enum { ASK_NONE, ASK_GUEST, ASK_REPLACE };

static int state_of(const char *s) {
    static const char *const names[] = { "off",     "idle",    "open",  "asking",
                                         "replace", "playing", "paused" };
    for (int i = 0; i < 7; ++i)
        if (!strcmp(s, names[i])) return G_OFF + i;
    return G_NONE;
}
/* a field of the last status line, percent-decoded, "" when absent */
static const char *gv(const char *key, char *out, size_t room) {
    if (!api_field(gu.line, key, out, room)) *out = 0;
    return out;
}
static int gv_is(const char *key, const char *want) {
    char v[40];
    return !strcmp(gv(key, v, sizeof v), want);
}
const char *guest_field(const char *key, char *out, size_t room) { return gv(key, out, room); }

/* The owner's short word for a guest, as the toasts name them: "Alex" for "Alex's Pixel", else up
 * to the first space. */
void guest_short(const char *name, char *out, size_t room) {
    const char *s = strstr(name, "'s ");
    int len = s ? (int)(s - name) : (int)strcspn(name, " ");
    snprintf(out, room, "%.*s", len, name);
}
/* the guest's source as a phrase: " on Spotify" and so on, "" for a phone */
static const char *source_words(const char *source) {
    return !strcmp(source, "spotify")   ? " on Spotify"
           : !strcmp(source, "airplay") ? " over AirPlay"
           : !strcmp(source, "dlna")    ? " over DLNA"
                                        : "";
}

/* ---- the question ---- */

static void answered(int n) {
    int ask = gu.ask;
    if (n < 0) return; /* taken back here: the service settled it */
    gu.ask = ASK_NONE, gu.ask_serial = 0;
    if (ask ==
        ASK_GUEST) /* Return, the screen going dark and the card's own countdown (0) decline */
        api_guest_send(n == 1 ? "answer once" : n == 2 ? "answer always" : "answer decline");
    else if (ask == ASK_REPLACE)
        api_guest_send(n == 2 ? "answer replace" : "answer keep"); /* and 0 keeps */
}
static int ask_card(int ask) {
    static const char *const guest_rows[] = { "Allow Once", "Always Allow", "Decline" };
    char guest[64], code[12], spaced[12], title[48], body[160], v[24], who[40], keep[48],
        source[16];
    gv("guest", guest, sizeof guest), gv("code", code, sizeof code);
    int secs = atoi(gv("countdown", v, sizeof v));
    if (secs <= 0 || secs > SAFE_SECS) secs = SAFE_SECS;
    if (ask == ASK_GUEST) {
        int six = strlen(code) == 6;
        guest_short(guest, who, sizeof who);
        if (six) snprintf(spaced, sizeof spaced, "%.3s %.3s", code, code + 3);
        snprintf(title, sizeof title, "Pair with %.26s?", *guest ? guest : "Phone");
        snprintf(body, sizeof body,
                 six ? "Wants to play music%s.\nCheck it's on %s's phone."
                     : "Wants to play music%s.",
                 source_words(gv("source", source, sizeof source)), who);
        return notice_ask_timed("", title, body, six ? spaced : 0, secs, 2, guest_rows, 3,
                                answered);
    }
    char second[64];
    snprintf(title, sizeof title, "Replace %.28s?", guest);
    snprintf(body, sizeof body, "%s wants to play music%s", gv("new", second, sizeof second),
             source_words(gv("newsource", source, sizeof source)));
    snprintf(keep, sizeof keep, "Keep %.24s", guest);
    const char *rows[] = { keep, "Replace" };
    return notice_ask_timed("", title, body, 0, secs, 0, rows, 2, answered);
}
/* the state's question against the card's: a new one asked, a settled one or another guest's taken
 * back */
static void ask_follow(void) {
    int want = gu.state == G_ASKING ? ASK_GUEST : gu.state == G_REPLACE ? ASK_REPLACE : ASK_NONE;
    char mac[40];
    gv(want == ASK_REPLACE ? "newmac" : "mac", mac, sizeof mac);
    if (gu.ask && (want != gu.ask || strcmp(mac, gu.ask_mac))) {
        int serial = gu.ask_serial;
        gu.ask = ASK_NONE, gu.ask_serial = 0;
        notice_withdraw_local(serial);
    }
    if (want && !gu.ask) {
        int serial = ask_card(want);
        if (serial > 0)
            gu.ask = want, gu.ask_serial = serial,
            snprintf(gu.ask_mac, sizeof gu.ask_mac, "%s", mac);
    }
}

/* ---- the guest's Now Playing ---- */

static const char *path_words(char *out, size_t room) {
    char guest[64], where[64];
    gv("guest", guest, sizeof guest), gv("out", where, sizeof where);
    int jack = !*where || !strcmp(where, "jack");
    snprintf(out, room,
             jack ? "%s \xe2\x86\x92 Q2 \xe2\x86\x92 headphone jack"
                  : "%s \xe2\x86\x92 Q2 \xe2\x86\x92 %s",
             guest, where);
    return out;
}
/* A leg's line from its "CODEC RATE KBPS": "LDAC · 96 kHz · 990 kbps", what is known; "" with no
 * codec */
static void leg_words(const char *leg, char *out, size_t room) {
    char codec[16] = "";
    unsigned rate = 0, kbps = 0;
    sscanf(leg, "%15s %u %u", codec, &rate, &kbps);
    int at = snprintf(out, room, "%s", codec);
    if (rate && at < (int)room)
        at += rate % 1000 ? snprintf(out + at, room - (size_t)at, " \xc2\xb7 %u.%u kHz",
                                     rate / 1000, rate % 1000 / 100)
                          : snprintf(out + at, room - (size_t)at, " \xc2\xb7 %u kHz", rate / 1000);
    if (kbps && at < (int)room) snprintf(out + at, room - (size_t)at, " \xc2\xb7 %u kbps", kbps);
}

static void text_at(const char *s, int face, int px, float x, float mid, int max, int centred,
                    uint32_t rgb) {
    run_t r;
    run_make(&r, face, TYPE(px), s, max);
    run_draw(&r, centred ? x - r.w / 2 : x, mid - TYPE(px) / 2.0f, rgb, 256);
}
static rectf_t pill_rect(void) {
    float w = text_width(FACE_REGULAR, TYPE(18), "Stop Guest Play") + 2 * PILL_PAD;
    return (rectf_t){ (SCREEN_W - w) / 2, PILL_Y - PILL_H / 2.0f, w, PILL_H };
}
static void np_draw(void *st, rect_t r) {
    (void)st;
    char title[160], artist[160], guest[64], who[40], s[200], leg[64], v[64];
    fill(r, tok(TOK_CANVAS));
    gv("title", title, sizeof title), gv("artist", artist, sizeof artist),
        gv("guest", guest, sizeof guest);
    guest_short(guest, who, sizeof who);
    rectf_t art = { ART_X, ART_Y, ART, ART };
    fill_round(art, ART_R, 0, tok(TOK_RAISED_2), 1, 0);
    const image_t *notes = icon(ui_light ? "empty_music-notes_l." : "empty_music-notes_d.");
    if (notes) /* the guest's cover is not in the contract: the art's place with the music glyph */
        image_draw(notes,
                   (rectf_t){ ART_X + (ART - (float)notes->w) / 2,
                              ART_Y + (ART - (float)notes->h) / 2, (float)notes->w,
                              (float)notes->h },
                   0, 0, 256, -1);
    text_at(*title ? title : "Connecting\xe2\x80\xa6", FACE_MEDIUM, 22, TEXT_X, TITLE_Y, TEXT_W, 0,
            tok(TOK_PRIMARY));
    if (*artist) text_at(artist, FACE_REGULAR, 18, TEXT_X, ARTIST_Y, TEXT_W, 0, tok(TOK_SECONDARY));
    const image_t *phone = icon("guestphone_a.");
    if (phone)
        image_draw(phone, (rectf_t){ TEXT_X, FROM_Y - GLYPH / 2.0f, GLYPH, GLYPH }, 0, 0, 256,
                   (long)RGB_ACCENT);
    snprintf(s, sizeof s, "Playing from %s", guest);
    text_at(s, FACE_REGULAR, 15, TEXT_X + GLYPH + 4, FROM_Y, TEXT_W - GLYPH - 4, 0,
            tok(TOK_SECONDARY));
    snprintf(s, sizeof s, gu.state == G_PAUSED ? "Paused on %s's phone" : "Your music is paused",
             who);
    text_at(s, FACE_REGULAR, 13, TEXT_X, PAUSED_Y, TEXT_W, 0, tok(TOK_TERTIARY));
    text_at(path_words(s, sizeof s), FACE_MEDIUM, 17, SCREEN_W / 2.0f, PATH_Y, WIDE, 1,
            tok(TOK_PRIMARY));
    leg_words(gv("in", v, sizeof v), leg, sizeof leg);
    snprintf(s, sizeof s, "%s \xe2\x86\x92 Q2: %s", guest, leg);
    if (*leg) text_at(s, FACE_REGULAR, 14, SCREEN_W / 2.0f, LEG_Y, WIDE, 1, tok(TOK_TERTIARY));
    gv("out", v, sizeof v);
    if (*v && strcmp(v, "jack")) {
        char where[64], codec[64];
        snprintf(where, sizeof where, "%s", v);
        leg_words(gv("outcodec", codec, sizeof codec), leg, sizeof leg);
        snprintf(s, sizeof s, "Q2 \xe2\x86\x92 %s: %s", where, leg);
        if (*leg)
            text_at(s, FACE_REGULAR, 14, SCREEN_W / 2.0f, LEG_Y + LEG_DY, WIDE, 1,
                    tok(TOK_TERTIARY));
    }
    rectf_t pill = pill_rect(); /* Stop Guest Play, the one selectable thing: selected */
    fill_round(pill, PILL_H / 2.0f, 0, RGB_ACCENT, 1, 0);
    text_at("Stop Guest Play", FACE_REGULAR, 18, SCREEN_W / 2.0f, PILL_Y, WIDE, 1,
            tok(TOK_ON_ACCENT));
}
static void np_event(void *st, const input_t *e) {
    (void)st;
    if (e->type == IN_KEY_UP && e->value == KEY_UI_CENTRE)
        api_guest_send("stop");
    else if (e->type == IN_KEY_UP && e->value == KEY_UI_PLAY)
        api_guest_send("key toggle");
    else if (e->type == IN_KEY_UP && e->value == KEY_UI_NEXT)
        api_guest_send("key next");
    else if (e->type == IN_KEY_UP && e->value == KEY_UI_PREV)
        api_guest_send("key prev");
    else if (e->type == IN_KEY_UP && e->value == KEY_UI_RETURN)
        ui_pop();
    else if (e->type == IN_TOUCH_UP) {
        rectf_t p = pill_rect();
        if (e->x >= p.x && e->x < p.x + p.w && e->y >= p.y && e->y < p.y + p.h)
            api_guest_send("stop");
    }
}
/* the glyphs its draw uses, loaded now: a draw reads no file */
static void np_glyphs(void) { icon("empty_music-notes_l."), icon("empty_music-notes_d."), icon("guestphone_a."); }
static void *np_open(void *arg) {
    (void)arg;
    np_glyphs();
    gu.np_open = 1;
    return 0;
}
static void np_close(void *st) {
    (void)st;
    gu.np_open = 0;
}
static int np_trace(void *st, char *out, size_t room) {
    (void)st;
    return snprintf(out, room, "sel=0 guestnp=%d", gu.state);
}
const ui_page page_guest_np = { .name = "guestnp",
                                .open = np_open,
                                .event = np_event,
                                .draw = np_draw,
                                .close = np_close,
                                .trace = np_trace };

/* the guest's Now Playing in front: Home's first row while a guest plays */
void guest_np_push(void) {
    if (!gu.np_open) ui_push(&page_guest_np, 0);
}
int guest_active(void) { return gu.active; }

/* ---- Couldn't Connect (G10): a mode page, Try Again opening the window again ---- */

static void fail_draw(void *st, rect_t r) {
    (void)st;
    char s[96];
    fill(r, tok(TOK_CANVAS));
    /* the payload's mode page (patch/feedback.c mode_page_paint): the stack centred between the
     * status row's foot and the screen's, the warning on an orange circle, the title, the line and
     * the pill */
    float top = MODE_TOP + (SCREEN_H - MODE_TOP - MODE_STACK) / 2.0f, cx = SCREEN_W / 2.0f;
    fill_round((rectf_t){ cx - MODE_R, top, 2 * MODE_R, 2 * MODE_R }, MODE_R, 0, tok(TOK_WARNING),
               1, 0);
    const image_t *bad = icon("modepage_bad.");
    if (bad)
        image_draw(bad,
                   (rectf_t){ cx - bad->w / 2.0f, top + MODE_R - bad->h / 2.0f, (float)bad->w,
                              (float)bad->h },
                   0, 0, 256, -1);
    text_at("Couldn't Connect", FACE_MEDIUM, 22, cx, top + MODE_TITLE_Y, WIDE, 1, tok(TOK_PRIMARY));
    snprintf(s, sizeof s, "Try again from %s's phone", gu.fail_name);
    text_at(s, FACE_REGULAR, 15, cx, top + MODE_LINE_Y, WIDE, 1, tok(TOK_SECONDARY));
    float w = text_width(FACE_MEDIUM, TYPE(17), "Try Again") + 2 * MODE_PILL_PAD;
    fill_round((rectf_t){ cx - w / 2, top + MODE_PILL_Y, w, PILL_H }, PILL_H / 2.0f, 0,
               tok(TOK_RAISED_2), 1, 0);
    text_at("Try Again", FACE_MEDIUM, 17, cx, top + MODE_PILL_Y + PILL_H / 2.0f, WIDE, 1,
            tok(TOK_PRIMARY));
}
static void fail_event(void *st, const input_t *e) {
    (void)st;
    if (e->type == IN_KEY_UP && e->value == KEY_UI_CENTRE)
        api_guest_send("open"), ui_pop();
    else if (e->type == IN_KEY_UP && e->value == KEY_UI_RETURN)
        ui_pop();
    else if (e->type == IN_TOUCH_UP)
        api_guest_send("open"), ui_pop();
}
static void *fail_open(void *arg) {
    (void)arg;
    icon("modepage_bad."); /* loaded now: a draw reads no file */
    gu.fail_open = 1;
    return 0;
}
static void fail_close(void *st) {
    (void)st;
    gu.fail_open = 0;
}
static int fail_trace(void *st, char *out, size_t room) {
    (void)st;
    return snprintf(out, room, "sel=0 guestfail=1");
}
const ui_page page_guest_fail = { .name = "guestfail",
                                  .open = fail_open,
                                  .event = fail_event,
                                  .draw = fail_draw,
                                  .close = fail_close,
                                  .trace = fail_trace };

/* ---- the service's lines ---- */

/* An event line: its toast (or Couldn't Connect), worded as today's (patch/guest_ui.c event_follow)
 */
void guest_event(const char *line) {
    char what[16], name[64], who[40], s[120];
    if (!api_field(line, "what", what, sizeof what)) return;
    if (!api_field(line, "name", name, sizeof name)) *name = 0;
    guest_short(name, who, sizeof who);
    int resume = !gv_is("leave", "stay");
    if (!strcmp(what, "failed")) {
        snprintf(gu.fail_name, sizeof gu.fail_name, "%s", who);
        if (!gu.fail_open) ui_push(&page_guest_fail, 0);
        return;
    }
    if (!strcmp(what, "left"))
        snprintf(s, sizeof s, resume ? "%s left. Resuming your music" : "%s left", who);
    else if (!strcmp(what, "lost"))
        snprintf(s, sizeof s, resume ? "Lost %s. Resuming your music" : "Lost %s", who);
    else if (!strcmp(what, "declined") || !strcmp(what, "timeout"))
        snprintf(s, sizeof s, "Declined %s", name);
    else if (!strcmp(what, "refused"))
        snprintf(s, sizeof s, "%s isn't a trusted guest", name);
    else if (!strcmp(what, "stopped"))
        snprintf(s, sizeof s, resume ? "Stopped %s. Resuming your music" : "Stopped %s", who);
    else if (!strcmp(what, "gaveup"))
        snprintf(s, sizeof s,
                 resume ? "%s paused too long. Resuming your music" : "%s paused too long", who);
    else if (!strcmp(what, "kept"))
        snprintf(s, sizeof s, "Turned away %s", name);
    else if (!strcmp(what, "replaced"))
        snprintf(s, sizeof s, "Replaced %s", name);
    else
        return;
    notice_toast(s);
}

/* A status line ("" when the service went): the question followed, the guest's Now Playing opened
 * or closed, the owner's music paused or resumed at the guest's edges, and what shows it drawn
 * again */
void guest_changed(const char *line) {
    char source[16];
    snprintf(gu.line, sizeof gu.line, "%s", line);
    char state[12];
    gu.state = state_of(gv("state", state, sizeof state));
    int active = gu.state == G_PLAYING || gu.state == G_PAUSED;
    int phone = !*gv("source", source, sizeof source);
    ask_follow();
    if (active != gu.active) {
        gu.active = active;
        if (active &&
            phone) { /* a phone's guest: the owner's music stops, the guest's page comes */
            gu.was_playing = now_get()->playing;
            if (gu.was_playing) player_send("pause");
            guest_np_push();
        } else if (!active) {
            if (gu.was_playing && !gv_is("leave", "stay")) player_send("resume");
            gu.was_playing = 0;
            if (gu.np_open && !strcmp(ui_top_name(), "guestnp")) ui_pop();
        }
        home_guest_changed();
    }
    if (gu.np_open) ui_mark_all();
    guest_set_changed();
}

/* `trusted`'s lines ("guest mac=... ask=... last=... name=...", then ok): kept for the Trusted
 * Guests' rows and pages (ui/guest_set.c), which are drawn again at the ok */
static guest_trust_t trusted[GUEST_TRUSTED_MAX], filling[GUEST_TRUSTED_MAX];
static int n_trusted, n_filling;
int guest_trusted(const guest_trust_t **list) {
    *list = trusted;
    return n_trusted;
}
void guest_trusted_line(const char *line) {
    char v[16];
    if (!strcmp(line, "ok")) {
        memcpy(trusted, filling, sizeof trusted);
        n_trusted = n_filling, n_filling = 0;
        guest_set_changed();
        return;
    }
    if (n_filling == GUEST_TRUSTED_MAX) return;
    guest_trust_t *t = &filling[n_filling];
    if (!api_field(line, "mac", t->mac, sizeof t->mac)) return;
    if (!api_field(line, "name", t->name, sizeof t->name)) *t->name = 0;
    t->ask = api_field(line, "ask", v, sizeof v) && atoi(v) == 1;
    ++n_filling;
}
