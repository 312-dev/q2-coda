/* Settings > Wi-Fi, q2ui's own (docs/ui-rewrite.md, step 4; docs/oled-design.md's Wi-Fi row), in two ways by where the
 * networks come from.
 *
 * With demo (api_vamp 0): the switch, standing as demo says (wifi= in its status file, patch/control_center.c
 * q2ui_cc_state) and set through demo down q2ui's own pipe ("set wifi 0|1", q2ui_cc_set: stock's wifi_switch, as
 * demo's own switch row and Control Center call it). Off, the switch is the page, as on demo's. On, the networks
 * demo's search found, as it lists them in their own file (--networks, patch/wifi_flows.c wifi_flows_networks: a line
 * each, "LEVEL LOCK STATE NAME", the one joining, joined or failed first), each with its signal and, when it asks for
 * a password, a lock at the right column and its join's state after its name; Centre joins it by its name ("join
 * NAME" down the pipe), demo opening its own password entry when one is needed, for which q2ui steps aside and comes
 * back here (patch/q2ui_gate.c). The page asks demo to search as it opens and as Wi-Fi comes on ("scan"), and Search
 * Again asks again. Its last row opens demo's Wi-Fi page for the rest (Add Network, Forget, Reset Network Settings).
 *
 * On Vamp OS (api_vamp 1), over Q2NET/1 (docs/platform/network.md on feat/vamp-os-base; ui/api.c hands its lines
 * here, wifi_net_line and wifi_net_answer): the switch stands as `status` and its watch say (on unless state=off) and
 * sends `wake` or `off`. On, the networks the last `scan` heard (its ap lines: a signal from its dBm, the lock for
 * secure=1), the one status names as connected or associated, or the one a join was asked for here, first with
 * "Connected" or "Connecting..." after its name, then the one a watch's `join failed` last named with "Wrong password"
 * (reason=key) or "Couldn't connect" (until the next join or scan, as patch/wifi_rows.c keeps a failed one first);
 * then Search Again (`scan`, as the page opens and as Wi-Fi comes on). The saved networks are `networks`' lines, asked
 * as the page opens and after each add and forget. Centre on a network: a saved one is joined (`join SSID`, waited
 * for, an err its toast; with a Q2NET/1 whose caps has no join, `wake` holds the radio up for wpa_supplicant to pick
 * among the saved), an open one is saved (`add SSID`), and a secure one not saved opens a text entry (ui/entry.c) for its
 * password (dots, the return key's arrow right), whose submit sends `add SSID PASSPHRASE` and waits for its answer, an
 * err kept on the entry as its toast. Centre held on a saved network asks Forget on the danger card and sends `forget
 * SSID` only at its Forget. SSIDs and passphrases go percent-encoded; status and a scan's ap lines carry a name as
 * wpa_supplicant writes it (\xNN for a byte past ASCII), undone here (wpa_name), so a name is the same bytes from
 * every line. A draw reads only what the lines left here. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "q2ui.h"

#define NETS_MAX 40 /* demo's file holds what fits 2 KB (patch/q2ui_gate.c Q2UI_WIFI_ROOM) */
#define SSID_MAX 33 /* 32 bytes and its end (Q2NET/1 refuses a longer SSID) */
#define PASS_MIN 8  /* a WPA passphrase's bytes, as q2netd holds `add` to (docs/netd.md, The saved networks) */
#define PASS_MAX 63
#define ASK_MS 1500 /* how long an add or a forget is waited for before its answer is left to come as a toast */

const char *wifi_networks_file = "/tmp/q2ui.wifi";

enum { J_NONE, J_JOINING, J_JOINED, J_FAILED, J_WRONG }; /* a network's join, demo's STATE column */
static struct net {
    char ssid[SSID_MAX];
    int level, lock, state, saved;
} nets[NETS_MAX];
static int n_nets, scanning, want = -1; /* want: a flip made here, until demo or Q2NET/1 has it */
static int was_on = -1;                 /* the switch as last seen, to search as Wi-Fi comes on */

/* Q2NET/1's: the last scan's networks and the saved ones (each filled as its lines come and taken at its ok), and
 * the network a join was asked for here, until status names it connected or the radio goes off */
static struct ap {
    char ssid[SSID_MAX];
    int dbm, secure;
} aps[NETS_MAX], aps_fill[NETS_MAX];
static int n_aps, n_aps_fill;
static char saved[NETS_MAX][SSID_MAX], saved_fill[NETS_MAX][SSID_MAX];
static int n_saved, n_saved_fill;
static char joining[SSID_MAX];
static char failed[SSID_MAX]; /* the network a watch's `join failed` last named, until the next join or scan */
static int failed_key;        /* ... its reason=key: the passphrase refused */
static char picked[SSID_MAX]; /* the network the password's entry or the Forget card is about */

static int told_on(void) {
    char v[16];
    if (api_vamp) return api_field(api_net_status(), "state", v, sizeof v) && strcmp(v, "off");
    return status_told_value("wifi", v, sizeof v) && atoi(v) == 1;
}
static int on(void) {
    int now = told_on();
    if (want >= 0 && want == now) want = -1;
    return want >= 0 ? want : now;
}

/* demo's file read again: its "scan N" line, then a network a line (the name's \\ and \n undone) */
static void read_networks(void) {
    char line[160];
    FILE *f = fopen(wifi_networks_file, "r");
    n_nets = scanning = 0;
    while (f && fgets(line, sizeof line, f)) {
        int level, lock, state, at = 0;
        if (sscanf(line, "scan %d", &scanning) == 1) continue;
        if (n_nets == NETS_MAX || sscanf(line, "%d %d %d %n", &level, &lock, &state, &at) < 3 || !at) continue;
        struct net *w = &nets[n_nets];
        unsigned k = 0;
        for (const char *s = line + at; *s && *s != '\n' && k < sizeof w->ssid - 1; ++s)
            w->ssid[k++] = *s == '\\' && s[1] ? (*++s == 'n' ? '\n' : *s) : *s;
        w->ssid[k] = 0;
        w->level = level, w->lock = lock, w->state = state, w->saved = 0;
        ++n_nets;
    }
    if (f) fclose(f);
}

/* ---- Q2NET/1's networks ---- */

/* A status or ap line's ssid= into out, percent-decoded, then undone from wpa_supplicant's text (printf_encode: \\,
 * \", \n, \r, \t, \e, and \xNN for any other byte outside printable ASCII), which q2netd passes on in those two
 * lines; `networks` and `join failed` carry the name as saved or asked, percent-encoded alone. 0 absent. */
static int hexv(char c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; }
static int wpa_name(const char *line, char *out, size_t room) {
    char raw[4 * SSID_MAX];
    size_t n = 0;
    if (!api_field(line, "ssid", raw, sizeof raw)) return 0;
    for (const char *s = raw; *s && n + 1 < room; ++s) {
        if (*s != '\\' || !s[1]) {
            out[n++] = *s;
            continue;
        }
        char c = *++s;
        if (c == 'x' && hexv(s[1]) >= 0 && hexv(s[2]) >= 0)
            out[n++] = (char)(hexv(s[1]) << 4 | hexv(s[2])), s += 2;
        else
            out[n++] = c == 'n' ? '\n' : c == 'r' ? '\r' : c == 't' ? '\t' : c == 'e' ? '\033' : c;
    }
    out[n] = 0;
    return 1;
}

/* a dBm as the four levels demo's file gives (its wifi_mark's bars) */
static int level_of(int dbm) { return dbm >= -55 ? 4 : dbm >= -65 ? 3 : dbm >= -75 ? 2 : 1; }
static int is_saved(const char *ssid) {
    for (int k = 0; k < n_saved; ++k)
        if (!strcmp(saved[k], ssid)) return 1;
    return 0;
}
static void put(const char *ssid, int dbm, int secure, int state) {
    if (n_nets == NETS_MAX) return;
    struct net *w = &nets[n_nets++];
    snprintf(w->ssid, sizeof w->ssid, "%s", ssid);
    w->level = level_of(dbm), w->lock = secure, w->state = state, w->saved = is_saved(ssid);
}
/* ... a network by name, with its signal and lock as the scan heard it (none for one it did not) */
static void put_named(const char *ssid, int state) {
    int k = 0;
    while (k < n_aps && strcmp(aps[k].ssid, ssid)) ++k;
    put(ssid, k < n_aps ? aps[k].dbm : -100, k < n_aps && aps[k].secure, state);
}
/* The rows' networks from the lines held: the one status names (connected or associated), else the one a join was
 * asked for, first with its state; the one whose join failed next (first when nothing is joining), with why; then
 * the rest in the scan's order. */
static void vamp_networks(void) {
    char state[16] = "", ssid[SSID_MAX] = "";
    const char *line = api_net_status();
    api_field(line, "state", state, sizeof state), wpa_name(line, ssid, sizeof ssid);
    int linked = !strcmp(state, "connected"), assoc = !strcmp(state, "associated");
    int lost = failed_key ? J_WRONG : J_FAILED;
    if (!*state || !strcmp(state, "off") || linked) *joining = 0;
    if (linked && !strcmp(ssid, failed)) *failed = 0;
    const char *first = (linked || assoc) && *ssid ? ssid : joining;
    n_nets = 0;
    if (*first) put_named(first, linked ? J_JOINED : !strcmp(first, failed) ? lost : J_JOINING);
    if (*failed && strcmp(failed, first)) put_named(failed, lost);
    for (int k = 0; k < n_aps; ++k)
        if (strcmp(aps[k].ssid, first) && strcmp(aps[k].ssid, failed)) put(aps[k].ssid, aps[k].dbm, aps[k].secure, J_NONE);
}

/* The rows while on: the switch, the "Networks" header, the networks (or one grey row saying why there are none),
 * Search Again, then demo's page (with demo). */
enum { ROW_FIRST_NET = 2 };
static int shown(void) { return n_nets ? n_nets : 1; }
static int count(void *ctx) {
    (void)ctx;
    return on() ? ROW_FIRST_NET + shown() + (api_vamp ? 1 : 2) : 1;
}
static void row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    static const char *const states[] = { 0, "Connecting\xe2\x80\xa6", "Connected", "Couldn't connect", "Wrong password" };
    static const char *const bars[] = { "wifi_1", "wifi_1", "wifi_2", "wifi_3" }; /* levels 1-4, as demo's wifi_mark */
    int net = i - ROW_FIRST_NET;
    if (i == 0)
        out->title = "Wi-Fi", out->flags = ROW_SWITCH | (on() ? ROW_ON : 0);
    else if (i == 1)
        out->title = "Networks", out->flags = ROW_HEADER;
    else if (net < shown() && !n_nets)
        out->title = scanning ? "Searching\xe2\x80\xa6" : "No Networks", out->flags = ROW_GREY;
    else if (net < n_nets) {
        const struct net *w = &nets[net];
        out->title = w->ssid;
        out->detail = w->state > 0 && w->state < 5 ? states[w->state] : 0;
        out->marks[0] = bars[(w->level < 1 ? 1 : w->level > 4 ? 4 : w->level) - 1];
        out->marks[1] = w->lock ? "lock" : 0;
    } else if (net == shown())
        out->title = "Search Again";
    else
        out->title = "More Wi-Fi Settings", out->flags = ROW_CHEVRON;
}

/* The network the selection is on, as the page last saw it while on top, and whether the networks changed under
 * another page (the text entry, the card) since */
static char followed[SSID_MAX];
static int refollow;
static void follow_sel(void) {
    int sel = list_last_selected() - ROW_FIRST_NET;
    snprintf(followed, sizeof followed, "%s", sel >= 0 && sel < n_nets ? nets[sel].ssid : "");
}
static void select_followed(void) {
    for (int k = 0; *followed && k < n_nets; ++k)
        if (!strcmp(nets[k].ssid, followed)) ui_select_top(k + ROW_FIRST_NET);
}
/* The networks asked for again (read_networks or vamp_networks), the selection kept on the network it was on (at the
 * page's next step when another is over it), and the page drawn again. */
static void relist(void (*again)(void)) {
    int top = !strcmp(ui_top_name(), "wifi");
    if (top && !refollow) follow_sel();
    again();
    if (top)
        select_followed(), refollow = 0;
    else
        refollow = 1;
    list_rows_changed();
    if (top || !api_vamp) ui_mark_all();
}

static void scan(void) {
    if (!api_vamp)
        player_line("scan", 0);
    else if (!api_net_send("scan"))
        scanning = 1, *failed = 0, relist(vamp_networks);
}
/* Q2NET/1's err as the words a toast says */
static const char *err_words(const char *line) {
    return !strcmp(line, "err saved already")     ? "Network already saved"
           : !strcmp(line, "err no such network") ? "Network not saved"
           : !strcmp(line, "err card boot")       ? "Wi-Fi stays on from the card"
           : !strcmp(line, "err scan")            ? "Couldn't search"
                                                  : "Couldn't save the network";
}
/* `add SSID` or `add SSID PASSPHRASE`, waited for: 0 saved (the network then joining, the saved ones asked again), else
 * the err's words */
static const char *add(const char *ssid, const char *pass) {
    char enc[3 * SSID_MAX], penc[3 * PASS_MAX + 1], verb[16 + sizeof enc + sizeof penc], said[64];
    api_pct(ssid, enc, sizeof enc), api_pct(pass ? pass : "", penc, sizeof penc);
    snprintf(verb, sizeof verb, pass ? "add %s %s" : "add %s", enc, penc);
    if (api_net_ask(verb, said, sizeof said, ASK_MS)) return "Couldn't save the network";
    if (!strncmp(said, "err", 3)) return err_words(said);
    snprintf(joining, sizeof joining, "%s", ssid);
    api_net_send("networks");
    relist(vamp_networks);
    return 0;
}
/* The password's submit: q2netd's rule for a passphrase (8 to 63 bytes, none it cannot quote in its file) asked
 * here first, then `add` */
static const char *pass_done(const char *text) {
    size_t n = strlen(text);
    if (n < PASS_MIN) return "At least 8 characters";
    for (size_t i = 0; i < n; ++i)
        if ((unsigned char)text[i] < ' ' || text[i] == 0x7f || text[i] == '"' || text[i] == '\\') return "Can't use that password";
    if (n > PASS_MAX) return "Can't use that password";
    return add(picked, text);
}
static void pass_edit(const char *ssid) {
    static char note[48];
    snprintf(picked, sizeof picked, "%s", ssid);
    snprintf(note, sizeof note, "To join %.32s", ssid);
    entry_open(&(entry_opts){ .mode = ENTRY_PASSWORD, .ret = ENTRY_GO, .max = PASS_MAX, .note = note, .done = pass_done });
}
/* `join SSID` for a saved network, waited for: it joining first until status names it connected or a `join failed`
 * names it (the joining set before the ask, as that line can come in the same read as the ok); an err its toast, and
 * at err no such network the saved networks asked again */
static void join(const char *name) {
    char ssid[SSID_MAX], enc[3 * SSID_MAX], verb[8 + sizeof enc], said[64];
    snprintf(ssid, sizeof ssid, "%s", name); /* relist rewrites nets */
    api_pct(ssid, enc, sizeof enc);
    snprintf(verb, sizeof verb, "join %s", enc);
    snprintf(joining, sizeof joining, "%s", ssid), *failed = 0;
    if (api_net_ask(verb, said, sizeof said, ASK_MS))
        *joining = 0;
    else if (!strncmp(said, "err", 3)) {
        int gone = !strcmp(said, "err no such network");
        *joining = 0;
        notice_toast(!strcmp(said, "err card boot") ? "Can't join on a card boot" : gone ? err_words(said) : "Couldn't connect");
        if (gone) api_net_send("networks");
    }
    relist(vamp_networks);
}
static void forget_answered(int n) {
    char enc[3 * SSID_MAX], verb[16 + sizeof enc], said[64];
    if (n != 2) return; /* Cancel, Return, the screen off: nothing is forgotten */
    api_pct(picked, enc, sizeof enc);
    snprintf(verb, sizeof verb, "forget %s", enc);
    if (api_net_ask(verb, said, sizeof said, ASK_MS)) return;
    if (!strncmp(said, "err", 3)) {
        notice_toast(err_words(said));
        return;
    }
    if (!strcmp(joining, picked)) *joining = 0;
    if (!strcmp(failed, picked)) *failed = 0;
    api_net_send("networks");
    notice_toast("Network Forgotten");
}

static void chosen(void *ctx, int i) {
    (void)ctx;
    int net = i - ROW_FIRST_NET;
    if (i == 0) {
        int next = !on();
        if (api_vamp ? api_net_send(next ? "wake" : "off") : player_set("wifi", next)) return;
        want = next;
        list_rows_changed();
        ui_mark_all();
    } else if (net >= 0 && net < n_nets && !api_vamp)
        player_line("join", nets[net].ssid);
    else if (net >= 0 && net < n_nets) {
        const struct net *w = &nets[net];
        const char *why;
        if (w->state == J_JOINED) return;
        if (w->saved && api_net_has("join"))
            join(w->ssid);
        else if (w->saved) { /* a Q2NET/1 before join: `wake` holds the radio up for wpa_supplicant to pick */
            snprintf(joining, sizeof joining, "%s", w->ssid);
            api_net_send("wake");
            relist(vamp_networks);
        } else if (!w->lock) {
            char ssid[SSID_MAX];
            snprintf(ssid, sizeof ssid, "%s", w->ssid); /* add's relist rewrites nets */
            if ((why = add(ssid, 0))) notice_toast(why);
        } else
            pass_edit(w->ssid);
    } else if (net == shown())
        scan();
    else if (net == shown() + 1)
        ui_demo_page("systemset/wifi_page");
}
/* Centre held: a saved network's Forget, asked on the danger card (patch/wifi_flows.c's card, its words) */
static void held(void *ctx, int i) {
    (void)ctx;
    static const char *const rows[] = { "Cancel", "Forget Network" };
    int net = i - ROW_FIRST_NET;
    char title[48];
    if (!api_vamp || net < 0 || net >= n_nets || !nets[net].saved) return;
    snprintf(picked, sizeof picked, "%s", nets[net].ssid);
    snprintf(title, sizeof title, "Forget %.32s?", picked);
    notice_ask_local(title, "You'll need its password to join again.", rows, 2, 0, 1, forget_answered);
}

/* now.c's watch: demo's networks changed. The selection stays on the network it was on. */
void wifi_networks_changed(void) { relist(read_networks); }

/* ui/api.c's Q2NET/1 lines: a status line ("" when the service went), a scan's ap line, a saved network's line, a
 * watch's join failed */
void wifi_net_line(char kind, const char *line) {
    char ssid[SSID_MAX], v[16];
    if (kind == 'a' && n_aps_fill < NETS_MAX && wpa_name(line, ssid, sizeof ssid) && *ssid) {
        int dbm = api_field(line, "signal", v, sizeof v) ? atoi(v) : -100, k = 0;
        while (k < n_aps_fill && strcmp(aps_fill[k].ssid, ssid)) ++k; /* one row a name, at its strongest */
        if (k == n_aps_fill) snprintf(aps_fill[n_aps_fill++].ssid, SSID_MAX, "%s", ssid), aps_fill[k].dbm = dbm;
        if (dbm > aps_fill[k].dbm) aps_fill[k].dbm = dbm;
        aps_fill[k].secure = api_field(line, "secure", v, sizeof v) && atoi(v) == 1;
    } else if (kind == 'n' && n_saved_fill < NETS_MAX && api_field(line, "ssid", ssid, sizeof ssid))
        snprintf(saved_fill[n_saved_fill++], SSID_MAX, "%s", ssid);
    else if (kind == 'j' && api_field(line, "ssid", ssid, sizeof ssid) && *ssid) {
        snprintf(failed, sizeof failed, "%s", ssid);
        failed_key = api_field(line, "reason", v, sizeof v) && !strcmp(v, "key");
        if (!strcmp(joining, failed)) *joining = 0;
        relist(vamp_networks);
    } else if (kind == 's') {
        if (!*line) scanning = 0, n_aps_fill = n_saved_fill = 0;
        if (api_vamp) relist(vamp_networks);
    }
}
/* ... an answer: a scan's or the saved networks' end (taken at ok, the old kept at an err), another verb's err a toast */
void wifi_net_answer(char kind, const char *line) {
    int ok = !strcmp(line, "ok");
    if (kind == 'a') {
        if (ok) memcpy(aps, aps_fill, sizeof aps), n_aps = n_aps_fill;
        n_aps_fill = scanning = 0;
    } else if (kind == 'n') {
        if (ok) memcpy(saved, saved_fill, sizeof saved), n_saved = n_saved_fill;
        n_saved_fill = 0;
    }
    if (!ok) notice_toast(err_words(line));
    relist(vamp_networks);
}

/* The page's step: a search asked for as Wi-Fi comes on (the page opened on, or switched on). */
static void step(void) {
    int now = on();
    if (now && was_on != 1) scan();
    was_on = now;
}

static void wifi_step(void *st) {
    if (refollow)
        select_followed(), refollow = 0;
    else
        follow_sel();
    step();
    list_page.step(st);
}
static ui_page wifi_page;
void wifi_push(void) {
    want = -1, was_on = -1, refollow = 0, *followed = 0, *failed = 0;
    if (api_vamp)
        api_net_send("networks"), vamp_networks();
    else
        read_networks();
    if (!wifi_page.step) wifi_page = list_page, wifi_page.name = "wifi", wifi_page.step = wifi_step;
    ui_source src = { .count = count, .row = row, .chosen = chosen, .held = held, .name = "wifi" };
    ui_push(&wifi_page, &src);
}
