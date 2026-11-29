/* A card app's `local` rows on Vamp OS (docs/ui-rewrite.md#card-app-pages, today's patch/addon.c `local` and
 * patch/library_lists.c songs_open): a song's row plays its folder from it, a folder's row (its uri ends in "/") opens a
 * page of the folder's songs.
 *
 * A song plays through Q2PLAY/1 `play folder PATH [order=name] app=ID` (docs/platform/playback.md at test/vamp_docs.pin):
 * the songs directly in PATH's folder, newest first, or by name when the row's context is "album" (today's track order),
 * played from PATH, and Now Playing opens on ok. q2playd refuses a PATH off the card's music, so an err play is the toast
 * "It isn't on the card any more" (today's own); err nooutput is q2playd's toast alone. The line carries PATH as it is,
 * which q2playd reads up to the first space, so a path with a space in it cannot be named and is the toast "Not on VampOS
 * yet" (ponytail: playback.md does not say PATH is percent-encoded; lifting it needs that said).
 *
 * The folder's page lists the files itself, as today's songs_page lists the folder's songs: the folder's own regular files
 * of a kind the player plays, newest first (or by name, "album"), each row its file name without the extension, as Up
 * Next draws a song queued by its path (the songs need not be in the library, so Q2LIB/1's Folder view does not list
 * them). Centre on a row plays as the song row does. Rows are read when the page opens; under the test card (--app-card)
 * the folder is read from there. */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "q2ui.h"

#define CARD_ROOT "/mnt/mmc"
#define NOT_YET "Not on VampOS yet"
#define LOCAL_ROWS 2000 /* a folder's songs listed at most (today's page keeps what the library gives it) */

typedef struct {
    char name[256];
    long mtime;
} lrow;
static struct {
    int open, album, n;
    char app[28], dir[1024]; /* the card path of the folder, "/" last */
    lrow *row;
    ui_page page;
} loc;

/* the files the player plays by their extension (q2libd's list, docs/platform/library.md) */
static int plays(const char *name) {
    static const char *const ext[] = { "flac", "mp3", "m4a", "aac", "ogg", "opus", "wav", "wma", "ape", "wv", "dsf", "dff", "aif", "aiff", "alac" };
    const char *dot = strrchr(name, '.');
    if (!dot || dot == name) return 0;
    for (unsigned i = 0; i < sizeof ext / sizeof *ext; ++i)
        if (!strcasecmp(dot + 1, ext[i])) return 1;
    return 0;
}

static int played(void *ctx, const char *l) {
    (void)ctx;
    if (l && !strcmp(l, "ok")) ui_push(&page_now, 0);
    else if (l && !strcmp(l, "err play")) notice_toast("It isn't on the card any more");
    else if (!l) notice_toast("Can't play it");
    return 1;
}
void app_local_play(const char *app, const char *path, int by_name) {
    char cmd[512];
    if (!api_play_has("play-folder") || strpbrk(path, " \t\r\n") ||
        snprintf(cmd, sizeof cmd, "play folder %s%s app=%s", path, by_name ? " order=name" : "", app) >= (int)sizeof cmd) {
        notice_toast(NOT_YET);
        return;
    }
    if (play_ask(cmd, played, 0)) notice_toast("Can't play it");
}

static int newer(const void *a, const void *b) {
    long x = ((const lrow *)a)->mtime, y = ((const lrow *)b)->mtime;
    return (y > x) - (y < x);
}
static int named(const void *a, const void *b) { return strcasecmp(((const lrow *)a)->name, ((const lrow *)b)->name); }
static void read_dir(void) {
    char dir[1280];
    snprintf(dir, sizeof dir, "%s%s", notice_card, loc.dir + strlen(CARD_ROOT));
    DIR *d = opendir(dir);
    loc.n = 0;
    free(loc.row);
    loc.row = calloc(LOCAL_ROWS, sizeof *loc.row);
    for (struct dirent *e; d && loc.row && loc.n < LOCAL_ROWS && (e = readdir(d));) {
        char file[1600];
        struct stat st;
        snprintf(file, sizeof file, "%s/%s", dir, e->d_name);
        if (e->d_name[0] == '.' || !plays(e->d_name) || stat(file, &st) || !S_ISREG(st.st_mode)) continue;
        snprintf(loc.row[loc.n].name, sizeof loc.row[loc.n].name, "%s", e->d_name);
        loc.row[loc.n++].mtime = (long)st.st_mtime;
    }
    if (d) closedir(d);
    if (loc.n) qsort(loc.row, (size_t)loc.n, sizeof *loc.row, loc.album ? named : newer);
}

static int l_count(void *ctx) {
    (void)ctx;
    return loc.n ? loc.n : 1;
}
static void l_row(void *ctx, int i, ui_row *out) {
    static char title[256];
    (void)ctx;
    if (!loc.n) {
        out->title = "No Songs", out->flags = ROW_GREY;
        return;
    }
    snprintf(title, sizeof title, "%s", loc.row[i].name);
    char *dot = strrchr(title, '.');
    if (dot && dot > title) *dot = 0;
    out->title = title;
}
static void l_chosen(void *ctx, int i) {
    char path[1400];
    (void)ctx;
    if (i < 0 || i >= loc.n) return;
    snprintf(path, sizeof path, "%s%s", loc.dir, loc.row[i].name);
    app_local_play(loc.app, path, loc.album);
}
static void *l_open(void *arg) {
    loc.open = 1;
    return list_page.open(arg);
}
static void l_close(void *st) {
    list_page.close(st);
    loc.open = 0, loc.n = 0;
    free(loc.row), loc.row = 0;
}

void app_local_open(const char *app, const char *dir, int by_name) {
    if (loc.open || strlen(dir) >= sizeof loc.dir || strncmp(dir, CARD_ROOT "/", sizeof CARD_ROOT)) return;
    snprintf(loc.app, sizeof loc.app, "%s", app);
    snprintf(loc.dir, sizeof loc.dir, "%s", dir);
    loc.album = by_name;
    read_dir();
    ui_source src = { .count = l_count, .row = l_row, .chosen = l_chosen, .ctx = &loc };
    loc.page = list_page, loc.page.open = l_open, loc.page.close = l_close;
    ui_push(&loc.page, &src);
}
