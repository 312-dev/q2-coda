/* Settings > Streaming on Vamp OS, q2ui's own (docs/ui-rewrite.md, step 4); today's Vamp opens demo's page
 * (page_settings.c). The rows are the card apps, then Configuration, as today's (patch/home.c ringnav_stream), with
 * the rows VampOS's scope leaves out hidden rather than toasted: TIDAL, Spotify, Tidal Downloads, Internet Radio and
 * AirPlay (VampOS's docs/vamp-os.md, Scope).
 *
 * A card app is what VampOS's packages page says one is (docs/platform/packages.md on feat/vamp-os-base): a folder
 * .<id> on the card (--app-card, /mnt/mmc), <id> of a-z, 0-9 and -, holding a q2app manifest of key=value lines with
 * a name=. Listed are the ones today's Streaming lists, an API 0 app (none of api=, version=, kind=, entry=,
 * permissions=) with a run script and neither hidden=1 nor game=1, and an API 1 app of kind=browse (an app whose
 * pages the system draws); by name, case aside, APPS_MAX at most, as patch/addon.c addon_scan. The card is read as
 * the page opens, never while it is drawn.
 *
 * Centre on an app opens its page, as today's row does (ui/page_app.c app_open: the link waited for, Q2PKG/1 `front
 * ID`, then the page q2ui draws over Q2SPOT/1). A q2pkgd whose caps have no `front` is asked to start it instead,
 * Q2PKG/1 `start ID` (ui/api.c api_pkg_start), and its answer is a toast: `ok` "NAME started", `err not-added` (an
 * API 1 app q2pkgd has not given a user) "NAME is not installed", anything else, or no q2pkgd, "Couldn't start
 * NAME". q2pkgd is connected to at the press, not as the page opens. card_app_page says whether an app has pages at
 * all (Now Playing More's AirPlay row, ui/page_now.c). ponytail:
 * no app icon leads the row as today's does (its icon-40.png, drawn untinted); a row's icon here is a glyph inked as
 * the text, so it needs an untinted picture in ui_row.
 *
 * Configuration (stream_config_push), today's two levels made one (patch/stream_config.c) with what VampOS has words
 * for (VampOS's docs/gate.md, The pipe):
 *  - Stop Streaming Services, while Q2PKG/1's caps name `streaming`: a stream's queue (now's source=url) playing or
 *    paused is stopped first, Q2PLAY/1 `stop` (packages.md: the queue is the UI's, as today's sc_click player_stop),
 *    then Q2PKG/1 `streaming stop`; its `ok N` toasts today's "Streaming stopped", an err is silent. Without the cap
 *    Centre toasts NOT_YET and sends nothing.
 *  - Download Ahead, [Q2POD] AHEAD (0 Off, 1 to 3 songs, 2 when absent or not one of those, as patch/stream_state.c
 *    ahead_n), Centre stepping Off, 1, 2, 3 and sending `set ahead N`, which q2playd reads again.
 *  - TIDAL's and Spotify's rows and pages are not there (out of scope), nor the Services header over them.
 *  - Show in Streaming: a switch per card app, on while its id is not in [Q2POD] STREAMHIDE's comma list; Centre sends
 *    `streamhide ID 1` (hidden) or `streamhide ID 0`, q2gate changing the list as today's svc_toggle does. The fixed
 *    rows' switches are not there: VampOS shows none of those rows.
 * A value is config.ini's (ui/config.c); a choice goes down q2ui's pipe to q2gate, which writes the file, and shows at
 * once, here and in the Streaming list under it, until the file says so too, as page_network.c does. */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "q2ui.h"

#define APPS_MAX 8      /* card apps listed at once (patch/peq.h APPS_MAX) */
#define SCAN_MAX 32     /* folders looked at for them */
#define ID_MAX 27       /* packages.md: an id at most 27 bytes */
#define HIDE_MAX 200    /* [Q2POD] STREAMHIDE's most (gate.md, today's SVC_LINE) */
#define MANIFEST_MAX 2048
#define AHEAD_DEFAULT 2 /* patch/stream_state.c AHEAD_DEFAULT, AHEAD_MAX */
#define AHEAD_MAX 3
#define NOT_YET "Not on VampOS yet" /* ui/main.c ui_demo_page's */

struct app {
    char id[ID_MAX + 1], name[48];
};
static struct app apps[APPS_MAX];
static int n_apps;
static int hide_want[APPS_MAX]; /* a switch flipped here, until config.ini has it: 1 hidden, 0 shown, -1 none */
static int ahead_want = -1;     /* Download Ahead chosen here, until the file has it; -1 none */

static int valid_id(const char *s) {
    size_t n = strlen(s);
    if (!n || n > ID_MAX) return 0;
    for (; *s; ++s)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || *s == '-')) return 0;
    return 1;
}
/* a manifest's key=value into out, its line's \r dropped and # lines left out: 1 when the key is there (the last
 * such line's), else 0 and "" */
static int field(const char *text, const char *key, char *out, size_t room) {
    size_t k = strlen(key);
    int found = 0;
    if (room) *out = 0;
    for (const char *at = text; *at;) {
        size_t len = strcspn(at, "\n"), v = len > k ? len - k - 1 : 0;
        if (*at != '#' && len > k && !strncmp(at, key, k) && at[k] == '=') {
            if (v && at[k + v] == '\r') --v;
            snprintf(out, room, "%.*s", (int)v, at + k + 1);
            found = 1;
        }
        at += len + (at[len] == '\n');
    }
    return found;
}
/* The folder .id's app when Streaming lists it, into a; 0 when not (packages.md's rules, above) */
static int app_read(const char *id, struct app *a) {
    static const char *const api1[] = { "api", "version", "kind", "entry", "permissions" };
    char path[600], text[MANIFEST_MAX], v[64];
    snprintf(path, sizeof path, "%s/.%s/q2app", notice_card, id);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[n] = 0;
    if (!field(text, "name", a->name, sizeof a->name) || !*a->name) return 0;
    int is_api1 = 0;
    for (unsigned i = 0; i < sizeof api1 / sizeof *api1; ++i) is_api1 |= field(text, api1[i], v, sizeof v);
    if (is_api1) {
        field(text, "kind", v, sizeof v);
        if (strcmp(v, "browse")) return 0;
    } else {
        snprintf(path, sizeof path, "%s/.%s/run", notice_card, id);
        if (access(path, F_OK)) return 0; /* q2pkgd's start: "an API 0 app with no run" has nothing to run */
        if ((field(text, "hidden", v, sizeof v) && !strcmp(v, "1")) || (field(text, "game", v, sizeof v) && !strcmp(v, "1")))
            return 0;
    }
    snprintf(a->id, sizeof a->id, "%s", id);
    return 1;
}
int card_app_page(const char *id, char *name, size_t room) {
    static const char *const api1[] = { "api", "version", "kind", "entry", "permissions" };
    char path[600], text[MANIFEST_MAX], v[64];
    if (!valid_id(id)) return -1;
    snprintf(path, sizeof path, "%s/.%s/q2app", notice_card, id);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[n] = 0;
    if (!field(text, "name", name, room) || !*name) snprintf(name, room, "%s", id);
    int is_api1 = 0;
    for (unsigned i = 0; i < sizeof api1 / sizeof *api1; ++i) is_api1 |= field(text, api1[i], v, sizeof v);
    if (is_api1) return field(text, "kind", v, sizeof v) && !strcmp(v, "browse");
    snprintf(path, sizeof path, "%s/.%s/run", notice_card, id);
    return access(path, F_OK) ? -1 : 1; /* an API 0 app with nothing to run is no app (app_read) */
}
int card_app_name(const char *id, char *out, size_t room) {
    char path[600], text[MANIFEST_MAX];
    if (!valid_id(id)) return 0;
    snprintf(out, room, "%s", id);
    snprintf(path, sizeof path, "%s/.%s/q2app", notice_card, id);
    FILE *f = fopen(path, "r");
    if (!f) return 1;
    size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[n] = 0;
    if (!field(text, "name", out, room) || !*out) snprintf(out, room, "%s", id);
    return 1;
}
/* the card's apps found again, by name */
static void scan(void) {
    struct app found[SCAN_MAX];
    int n = 0;
    DIR *d = opendir(notice_card);
    for (struct dirent *e; d && n < SCAN_MAX && (e = readdir(d));) {
        if (e->d_name[0] != '.' || !valid_id(e->d_name + 1) || !app_read(e->d_name + 1, &found[n])) continue;
        struct app a = found[n];
        int k = n++;
        for (; k && strcasecmp(found[k - 1].name, a.name) > 0; --k) found[k] = found[k - 1]; /* an insertion */
        found[k] = a;
    }
    if (d) closedir(d);
    n_apps = n < APPS_MAX ? n : APPS_MAX;
    memcpy(apps, found, (size_t)n_apps * sizeof *apps);
    for (int i = 0; i < APPS_MAX; ++i) hide_want[i] = -1;
}

/* app i hidden from Streaming: the choice made here until the file has it, else STREAMHIDE's list */
static int hidden(int i) {
    char hide[HIDE_MAX + 56];
    int now = 0;
    if (config_text("Q2POD", "STREAMHIDE", hide, sizeof hide))
        for (char *save, *t = strtok_r(hide, ",", &save); t && !now; t = strtok_r(0, ",", &save)) now = !strcmp(t, apps[i].id);
    if (hide_want[i] >= 0 && hide_want[i] == now) hide_want[i] = -1;
    return hide_want[i] >= 0 ? hide_want[i] : now;
}
static int ahead(void) {
    int v = config_int("Q2POD", "AHEAD", AHEAD_DEFAULT);
    if (v < 0 || v > AHEAD_MAX) v = AHEAD_DEFAULT;
    if (ahead_want >= 0 && ahead_want == v) ahead_want = -1;
    return ahead_want >= 0 ? ahead_want : v;
}

/* Q2PKG/1's answer to `start ID` (ui/api.c), "" when none came: its toast, the app by its name */
void stream_started(const char *id, const char *answer) {
    const char *name = id;
    char text[80];
    for (int i = 0; i < n_apps; ++i)
        if (!strcmp(apps[i].id, id)) name = apps[i].name;
    if (!strcmp(answer, "ok"))
        snprintf(text, sizeof text, "%s started", name);
    else if (!strcmp(answer, "err not-added"))
        snprintf(text, sizeof text, "%s is not installed", name);
    else
        snprintf(text, sizeof text, "Couldn't start %s", name);
    notice_toast(text);
}

/* ---- Streaming: the apps shown, then Configuration ---- */
static int shown_app(int i) { /* row i's app, -1 for Configuration */
    for (int k = 0; k < n_apps; ++k)
        if (!hidden(k) && !i--) return k;
    return -1;
}
static int s_count(void *ctx) {
    (void)ctx;
    int n = 1;
    for (int k = 0; k < n_apps; ++k) n += !hidden(k);
    return n;
}
static void s_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    int k = shown_app(i);
    if (k < 0)
        out->title = "Configuration", out->flags = ROW_CHEVRON;
    else
        out->title = apps[k].name;
}
static void s_chosen(void *ctx, int i) {
    (void)ctx;
    int k = shown_app(i);
    if (k < 0)
        stream_config_push();
    else if (api_pkg_has("front")) /* its page, over Q2SPOT/1 (page_app.c) */
        app_open(apps[k].id, apps[k].name);
    else if (api_pkg_start(apps[k].id))
        stream_started(apps[k].id, "");
}
void streaming_push(void) {
    scan();
    ahead_want = -1;
    ui_source src = { .count = s_count, .row = s_row, .chosen = s_chosen, .name = "streaming" };
    ui_push(&list_page, &src);
}

/* ---- Configuration ---- */
enum { C_STOP, C_AHEAD, C_HEAD, C_FIRST_APP };
static int c_count(void *ctx) {
    (void)ctx;
    return n_apps ? C_FIRST_APP + n_apps : C_HEAD; /* no header with no switch under it */
}
static void c_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    static const char *const words[] = { "Off", "1 Song", "2 Songs", "3 Songs" };
    if (i == C_STOP)
        out->title = "Stop Streaming Services";
    else if (i == C_AHEAD)
        out->title = "Download Ahead", out->value = words[ahead()];
    else if (i == C_HEAD)
        out->title = "Show in Streaming", out->flags = ROW_HEADER;
    else
        out->title = apps[i - C_FIRST_APP].name, out->flags = ROW_SWITCH | (hidden(i - C_FIRST_APP) ? 0 : ROW_ON);
}
static void c_chosen(void *ctx, int i) {
    (void)ctx;
    if (i == C_STOP) {
        if (!api_pkg_has("streaming"))
            notice_toast(NOT_YET);
        else {
            if (api_play_url()) api_play_send("stop");
            api_pkg_streaming_stop();
        }
        return;
    }
    if (i == C_AHEAD) {
        int next = (ahead() + 1) % (AHEAD_MAX + 1);
        if (player_set("ahead", next)) return;
        ahead_want = next;
    } else if (i >= C_FIRST_APP) {
        int k = i - C_FIRST_APP, hide = !hidden(k);
        char verb[64];
        snprintf(verb, sizeof verb, "streamhide %s %d", apps[k].id, hide);
        if (player_line(verb, 0)) return;
        hide_want[k] = hide;
    } else
        return;
    list_rows_changed(); /* the Streaming list under this one too: an app hidden or shown there at once */
    ui_mark_all();
}
void streaming_stopped(const char *answer) {
    if (!strncmp(answer, "ok", 2)) notice_toast("Streaming stopped"); /* stream_config.c sc_click's */
}
void stream_config_push(void) {
    ui_source src = { .count = c_count, .row = c_row, .chosen = c_chosen, .name = "streamconf" };
    ui_push(&list_page, &src);
}
