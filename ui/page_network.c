/* General > Network on Vamp OS, q2ui's own (docs/ui-rewrite.md, step 4): stock's netservice_page's rows that VampOS
 * has words for (VampOS's docs/gate.md, The pipe), in their order. DLNA is stock's [SYSSET] DLNA switch (on only at 1,
 * stock ships it 0), "set dlna 0|1", which q2dlnad reads every 5 s. AirPlay's switch is not there: the AirPlay
 * receiver is not in VampOS's scope (gate.md, Not here yet), so the row is hidden rather than toasted. LocalSend
 * (today's Wi-Fi File Transfer row, patch/smart_wifi.c ringnav_netservice_row) opens a page of its own while which
 * q2send runs: "localsend 1" as it opens and "localsend 0" as it closes, q2gate's `sv up` and `sv down` of q2sendd.
 *
 * The LocalSend page is receive-only, as VampOS's q2sendd is (docs/vamp-os-services.md, LocalSend: the send side and
 * today's page are not there yet): a request is asked on q2ui's card by q2sendd over Q2UI/1, and a received song is
 * scanned into the Library. Its words say only that. ponytail: q2ui ending with the page open leaves q2sendd up until
 * the page is opened and closed again; today's Nearby list, Send Logs and Trusted Devices need q2send's files read here.
 *
 * A setting's value is config.ini's (ui/config.c); a choice goes down q2ui's pipe to q2gate, which writes the file,
 * and the row shows it at once until the file says so too, as page_display.c does. */
#include <stdio.h>

#include "q2ui.h"

enum { N_DLNA, N_LOCALSEND, N_ROWS };
static int want = -1; /* DLNA chosen here, until the file has it; -1 none */
static int dlna(void) {
    int now = config_int("SYSSET", "DLNA", 0) == 1;
    if (want >= 0 && want == now) want = -1;
    return want >= 0 ? want : now;
}

/* ---- LocalSend: q2sendd up while it is open ---- */
static int ls_count(void *ctx) {
    (void)ctx;
    return 2;
}
static void ls_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    if (i)
        out->title = "Send songs from LocalSend on a phone or computer while this page is open.", out->flags = ROW_NOTE;
    else
        out->title = "Ready to Receive";
}
static void ls_chosen(void *ctx, int i) { (void)ctx, (void)i; }
static void ls_close(void *st) {
    list_page.close(st);
    player_line("localsend 0", 0);
}
static ui_page ls_page;
void localsend_push(void) {
    if (!ls_page.step) ls_page = list_page, ls_page.close = ls_close;
    player_line("localsend 1", 0);
    ui_source src = { .count = ls_count, .row = ls_row, .chosen = ls_chosen, .name = "localsend" };
    ui_push(&ls_page, &src);
}

static int count(void *ctx) {
    (void)ctx;
    return N_ROWS;
}
static void row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    if (i == N_DLNA)
        out->title = "DLNA", out->flags = ROW_SWITCH | (dlna() ? ROW_ON : 0);
    else
        out->title = "LocalSend", out->flags = ROW_CHEVRON;
}
static void chosen(void *ctx, int i) {
    (void)ctx;
    if (i == N_LOCALSEND) {
        localsend_push();
        return;
    }
    int next = !dlna();
    if (player_set("dlna", next)) return;
    want = next;
    list_rows_changed();
    ui_mark_all();
}
void network_push(void) {
    want = -1;
    ui_source src = { .count = count, .row = row, .chosen = chosen, .name = "network" };
    ui_push(&list_page, &src);
}
