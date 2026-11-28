/* The player, through demo while demo still owns it (docs/ui-rewrite.md#cutover): commands go
 * down the queue Car Remote and Car Audio use (patch/coda_rc_cmdq.h: one line a command,
 * "<seq> <verb>\n", down the FIFO demo's shim reads), and a list to play is the songs' ids, a line
 * each, in the file the shim reads for a play (patch/coda_rc_shim.c cr_songs). demo keeps the
 * queue open while q2ui has the screen (patch/q2ui_gate.c). A setting of demo's (Control Center's
 * switches, Display's choices) goes instead down a pipe demo gives q2ui alone as it starts it, the fd's
 * number after --ctl, as "set NAME VALUE\n" (patch/q2ui_gate.c ctl): the queue, which the phone's
 * daemon writes too, takes no settings. On Vamp OS (ui/api.c) a verb Q2PLAY/1's caps name goes to its socket
 * instead, and the rest to the same FIFO and list file, which q2playd serves there as demo's shim does here. */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../patch/coda_rc_cmdq.h"
#include "q2ui.h"

#define PLAY_LIST "/tmp/coda-rc.list"
#define PLAY_MAX 20000 /* songs one play may queue (coda_rc_shim.c CR_LIST_MAX) */

const char *player_queue = CRC_CMDQ, *player_list = PLAY_LIST;

int player_send(const char *verb) {
    static unsigned seq;
    if (!api_play_send(verb)) return 0; /* Vamp OS's Q2PLAY/1, for a word it serves (ui/api.c) */
    char line[CRC_CMDQ_LINE];
    if (!seq) seq = (unsigned)(mono_us() / 1000u) | 1; /* never a number an earlier q2ui used */
    int n = snprintf(line, sizeof line, "%u %s\n", ++seq & 0x3fffffff, verb);
    return n > 0 && n < (int)sizeof line ? crc_cmdq_send(player_queue, line, (unsigned)n) : -1;
}

int player_ctl = -1;

/* On Vamp OS there is no demo to take a setting. config.ini has one writer there, a service: a setting q2ui
 * itself reads back from the file (ui/config.c) goes to Q2SYS/1 as `set SECTION KEY VALUE` (VAMP_SET, the word its
 * caps must name), the backlight to Q2SYS/1 `brightness P` and the EQ to Q2PLAY/1 `eq on|off`. Anything else, or
 * a service without the word, says "Not on VampOS yet" and is not sent (-1), so the row keeps the value it read
 * rather than flipping and going back. ponytail: Gapless, Smart Crossfade, Night Shift, Smart Wi-Fi and Car
 * Remote each need the service that acts on them to take the word; until then they toast. */
#define VAMP_SET "set"
static const struct {
    const char *name, *section, *key;
} vamp_keys[] = { { "light", "IPOD", "LIGHT" },           { "motion", "IPOD", "REDUCEMOTION" },
                  { "home", "IPOD", "HOME" },             { "songartist", "IPOD", "SONGARTIST" },
                  { "songlength", "IPOD", "SONGLENGTH" } };

static int vamp_set(const char *name, int value) {
    char verb[64];
    if (!strcmp(name, "bright") && api_sys_has("brightness")) {
        snprintf(verb, sizeof verb, "brightness %d", value);
        return api_sys_send(verb);
    }
    if (!strcmp(name, "eq") && api_play_has("eq")) return api_play_send(value ? "eq on" : "eq off");
    for (unsigned i = 0; i < sizeof vamp_keys / sizeof *vamp_keys; ++i)
        if (!strcmp(name, vamp_keys[i].name) && api_sys_has(VAMP_SET)) {
            snprintf(verb, sizeof verb, VAMP_SET " %s %s %d", vamp_keys[i].section, vamp_keys[i].key, value);
            return api_sys_send(verb);
        }
    notice_toast("Not on VampOS yet");
    return -1;
}

int player_set(const char *name, int value) {
    if (api_vamp) return vamp_set(name, value);
    char line[64]; /* patch/q2ui_gate.c Q2UI_CTL_LINE: one write, whole */
    int n = snprintf(line, sizeof line, "set %s %d\n", name, value);
    if (player_ctl < 0 || n <= 0 || n >= (int)sizeof line) return -1;
    return write(player_ctl, line, (size_t)n) == n ? 0 : -1;
}

/* demo's own click for the wheel and keys q2ui reads (patch/q2ui_gate.c ctl): Key Tone and where the click
 * sounds stay demo's rule. The pipe never waits (O_NONBLOCK): a click it has no room for is dropped. */
void player_click(int button) {
    if (player_ctl >= 0) (void)!write(player_ctl, button ? "click 1\n" : "click 0\n", 8);
}

/* A verb and its word down the same pipe (patch/q2ui_gate.c ctl), one write, whole: the Wi-Fi page's search ("scan")
 * and join of a network by its name ("join NAME", its backslashes and newlines as \\ and \n; patch/wifi_flows.c), the
 * Bluetooth page's scan ("btscan"), connect or disconnect ("btlink MAC") and forget ("btforget MAC"; patch/bt_ui.c), and
 * a question's wake of the dark screen ("wake"; ui/notice.c), and Now Playing's turn of the screen off ("screenoff";
 * ui/page_now.c). */
int player_line(const char *verb, const char *ssid) {
    char line[80]; /* patch/q2ui_gate.c Q2UI_CTL_LINE */
    int n = snprintf(line, sizeof line, "%s", verb);
    for (int i = 0; ssid && ssid[i] && i < 32 && n < (int)sizeof line - 3; ++i) {
        if (!i) line[n++] = ' ';
        if (ssid[i] == '\\' || ssid[i] == '\n') line[n++] = '\\';
        line[n++] = ssid[i] == '\n' ? 'n' : ssid[i];
    }
    line[n++] = '\n';
    if (player_ctl < 0) return -1;
    return write(player_ctl, line, (size_t)n) == n ? 0 : -1;
}

/* the ids to the list file, whole or not at all: written beside it and renamed over it */
static int list_write(const int *ids, int n) {
    char *text = malloc((size_t)n * 12 + 1), tmp[300];
    if (!text) return -1;
    size_t len = 0;
    for (int i = 0; i < n; ++i) len += (size_t)sprintf(text + len, "%d\n", ids[i]);
    snprintf(tmp, sizeof tmp, "%s.q2ui", player_list);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600), ok = fd >= 0 && write(fd, text, len) == (ssize_t)len;
    if (fd >= 0) close(fd);
    free(text);
    return !ok || rename(tmp, player_list) ? -1 : 0;
}
int player_play(const int *ids, int n, int at, int shuffle) {
    char verb[48];
    if (n > PLAY_MAX) { /* the part of the list round the song chosen */
        int from = at - PLAY_MAX / 2 < 0 ? 0 : at - PLAY_MAX / 2;
        if (from + PLAY_MAX > n) from = n - PLAY_MAX;
        ids += from, at -= from, n = PLAY_MAX;
    }
    if (api_play_has("play")) { /* Q2PLAY/1's play takes as many as the FIFO's (q2playd QUEUE_MAX) */
        snprintf(verb, sizeof verb, "play %d %d %d", at, shuffle, n);
        return api_play_list(verb, ids, n);
    }
    if (list_write(ids, n)) return -1;
    snprintf(verb, sizeof verb, "play %d %d %d", at, shuffle, n);
    return player_send(verb);
}
/* the hold menu's Play Next and Play Last: the songs added to the queue (patch/coda_rc_shim.c "queue next|last N") */
int player_enqueue(const int *ids, int n, int next) {
    char verb[32];
    if (n > PLAY_MAX) n = PLAY_MAX;
    snprintf(verb, sizeof verb, "queue %s %d", next ? "next" : "last", n);
    if (api_play_has("queue")) return api_play_list(verb, ids, n);
    if (list_write(ids, n)) return -1;
    return player_send(verb);
}
