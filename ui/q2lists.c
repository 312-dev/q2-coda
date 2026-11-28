/* The Q2's own playlists on Vamp OS: today's firmware's, in stock's /mnt/data/database.db (docs/platform/library.md
 * #the-q2s-playlists), which q2ui reads and fills only through Q2LIB/1 (ui/libask.c), never the file. Listed with
 * `playlists` (its `playlist q2=N name=T songs=N` lines; the card's and the servers' lines are left to their own
 * readers), for the Library's Playlists and Now Playing More's Add to Playlist; a song added with `playlist add q2=N
 * ID` or `playlist add new ID`, the outcome a toast in today's words (patch/playlists.c), the service's refusal said
 * and never tried again. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "q2ui.h"

static struct {
    int n, num[Q2LISTS_MAX], songs[Q2LISTS_MAX];
    char name[Q2LISTS_MAX][64];
    int asking;
    void (*done)(int ok);
} ql;

static int listed(void *ctx, const char *l) {
    (void)ctx;
    char v[80];
    if (!l || !strncmp(l, "err", 3) || !strcmp(l, "ok")) {
        ql.asking = 0;
        if (ql.done) ql.done(l && !strcmp(l, "ok"));
        return 1;
    }
    if (!strncmp(l, "playlist ", 9) && api_field(l, "q2", v, sizeof v) && ql.n < Q2LISTS_MAX) {
        ql.num[ql.n] = atoi(v);
        api_field(l, "name", ql.name[ql.n], sizeof ql.name[ql.n]) || (*ql.name[ql.n] = 0);
        ql.songs[ql.n] = api_field(l, "songs", v, sizeof v) ? atoi(v) : 0;
        ++ql.n;
    }
    return 0;
}
int q2lists_ask(void (*done)(int ok)) {
    if (ql.asking) return -1;
    ql.n = 0, ql.done = done;
    if (lib_ask("playlists", listed, 0)) return -1;
    ql.asking = 1;
    return 0;
}
int q2lists_count(void) { return ql.n; }
int q2lists_num(int i) { return i >= 0 && i < ql.n ? ql.num[i] : -1; }
const char *q2lists_name(int i) { return i >= 0 && i < ql.n ? ql.name[i] : ""; }

/* `playlist add`'s answer: added (its name), had, or another refusal, each a toast */
static struct {
    int on;
    char name[64]; /* the playlist asked for, "" for a new one */
} add;
static int added(void *ctx, const char *l) {
    (void)ctx;
    char say[100], name[64];
    add.on = 0;
    if (l && !strncmp(l, "added ", 6)) {
        api_field(l, "name", name, sizeof name) || snprintf(name, sizeof name, "%s", add.name);
        snprintf(say, sizeof say, "Added to %s", name);
    } else if (l && !strcmp(l, "err had"))
        snprintf(say, sizeof say, "Already in %s", add.name);
    else if (l && !strcmp(l, "err none") && !*add.name)
        snprintf(say, sizeof say, "Could not create playlist"); /* 100 playlists made (msg_playlistfull's words) */
    else if (l && !strcmp(l, "err permission"))
        snprintf(say, sizeof say, "Not allowed to change playlists");
    else
        snprintf(say, sizeof say, "Could not save playlist");
    notice_toast(say);
    return 1;
}
int q2lists_add(int i, int id) {
    char cmd[64];
    if (add.on) return -1; /* one at a time: a second pick waits for the first's toast */
    if (i < 0) snprintf(cmd, sizeof cmd, "playlist add new %d", id), *add.name = 0;
    else snprintf(cmd, sizeof cmd, "playlist add q2=%d %d", q2lists_num(i), id), snprintf(add.name, sizeof add.name, "%s", q2lists_name(i));
    if (lib_ask(cmd, added, 0)) {
        notice_toast("Could not save playlist");
        return -1;
    }
    add.on = 1;
    return 0;
}
