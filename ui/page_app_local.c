/* A card app's `local` rows on Vamp OS (docs/ui-rewrite.md#card-app-pages, today's patch/addon.c `local` and
 * patch/library_lists.c songs_open): a song's row plays its folder from it, a folder's row (its uri ends in "/") opens a
 * page of the folder's songs.
 *
 * A song plays through Q2PLAY/1 `play folder PATH [order=name] app=ID` (docs/platform/playback.md at test/vamp_docs.pin):
 * the songs directly in PATH's folder, newest first, or by name when the row's context is "album" (today's track order),
 * played from PATH, and Now Playing opens on ok. q2playd refuses a PATH off the card's music, so an err play is the toast
 * "It isn't on the card any more" (today's own); err nooutput is q2playd's toast alone. PATH goes as one word,
 * percent-encoded as playback.md's Path words say (path_word: %XX a byte, UTF-8 as its bytes, `/`, letters, digits and
 * `-._~` as they are), so a path with a space, a `%` or a non-ASCII name plays; the guard below is put to the path as
 * the app named it, the decoded one.
 *
 * The folder's page lists the files itself, as today's songs_page lists the folder's songs: the folder's own regular files
 * of a kind the player plays, newest first (or by name, "album"), each row its file name without the extension, as Up
 * Next draws a song queued by its path (the songs need not be in the library, so Q2LIB/1's Folder view does not list
 * them). Centre on a row plays as the song row does. Rows are read when the page opens (never in a draw callback), at most
 * LOCAL_READ directory entries read and LOCAL_ROWS rows kept, so a huge folder cannot stall the loop; under the test card
 * (--app-card) the folder is read from there.
 *
 * What an app may name is held to q2playd's rule for the same paths (docs/playd.md#an-apps-queue at test/vamp_docs.pin,
 * playd/q2playd.c music_rel and resolved_ok), for a folder row and a song alike, first as named and again as resolved
 * (realpath), so a symlink on the card cannot lead out of it or into another app's folder: under /mnt/mmc, no empty, "."
 * or ".." segment, no segment led by a dot but the app's own ".<id>" first, no first segment that is one of the firmware's
 * own folders (reserved.inc, made at build time from patch/shelf_rules.c reserved[], the list q2playd copies; `test/ui.py
 * cardapp` fails when the three differ). Today's card_path (patch/addon.c) refuses ".." alone; q2ui is held to the
 * service's rule instead, as a path the service would refuse is one q2ui should not list. A folder is opened with
 * O_DIRECTORY|O_NOFOLLOW on its resolved path and no symlinked file is listed. A folder that is refused, not a directory
 * or unreadable shows the page's empty state, "No Songs"; a refused song sends nothing. */
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "q2ui.h"

#define CARD_ROOT "/mnt/mmc"
#define NOT_YET "Not on VampOS yet"
#define LOCAL_ROWS 2000   /* a folder's songs listed at most (today's page keeps what the library gives it) */
#define LOCAL_READ 20000  /* and its directory entries read at most */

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

/* the firmware's own card folders, never a card app's: patch/shelf_rules.c reserved[], extracted at build time (ui/Makefile) */
static const char *const reserved[] = {
#include "reserved.inc"
};
static int reserved_name(const char *seg, size_t k) {
    if (k && *seg == '.') ++seg, --k;
    for (unsigned i = 0; i < sizeof reserved / sizeof *reserved; ++i)
        if (strlen(reserved[i]) == k && !strncmp(reserved[i], seg, k)) return 1;
    return 0;
}
/* whether id may be a card app's: 1 to 15 of a-z 0-9 -, not one the firmware keeps (q2playd.c app_id_ok); Storage's
 * app's folder is held to it too (page_storage.c) */
int app_id_ok(const char *id) {
    size_t k = strlen(id);
    return k && k <= 15 && strspn(id, "abcdefghijklmnopqrstuvwxyz0123456789-") == k && !reserved_name(id, k);
}
/* rel, a card path after "/mnt/mmc/", a folder's ending in "/": no empty segment, none that is "." or "..", none led by a
 * dot but a first ".<app>", the first not one of the firmware's (q2playd.c music_rel, and shelf_rules.c's reserved[]) */
static int rel_ok(const char *rel, const char *app) {
    for (const char *s = rel;;) {
        size_t k = strcspn(s, "/");
        if (!k) return s > rel && !*s; /* a folder's trailing "/" alone */
        if ((k == 1 && *s == '.') || (k == 2 && s[0] == '.' && s[1] == '.')) return 0;
        if (*s == '.' && (s != rel || !app_id_ok(app) || k != strlen(app) + 1 || strncmp(s + 1, app, k - 1))) return 0;
        if (s == rel && reserved_name(s, k)) return 0;
        if (!s[k]) return 1;
        s += k + 1;
    }
}
/* path, a card path an app of that id named (a folder's ending in "/"), as named and as resolved under the card (the test
 * card under --app-card); the resolved path in real, 0 when either is refused or it is not there. isdir: it must be a
 * folder, else a regular file. */
static int card_resolve(const char *path, const char *app, int isdir, char *real) {
    char dir[1600], root[PATH_MAX], full[PATH_MAX];
    struct stat st;
    if (strncmp(path, CARD_ROOT "/", sizeof CARD_ROOT) || !rel_ok(path + sizeof CARD_ROOT, app)) return 0;
    snprintf(dir, sizeof dir, "%s%s", notice_card, path + strlen(CARD_ROOT));
    if (!realpath(dir, full) || !realpath(notice_card, root)) return 0;
    size_t k = strlen(root);
    if (strncmp(full, root, k) || full[k] != '/' || !rel_ok(full + k + 1, app) || stat(full, &st) ||
        !(isdir ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode)))
        return 0;
    snprintf(real, PATH_MAX, "%s", full);
    return 1;
}

/* path as one word of playback.md's Path words into out; 0 when it does not fit */
static int path_word(const char *path, char *out, size_t room) {
    size_t n = 0;
    for (const unsigned char *s = (const unsigned char *)path; *s; ++s) {
        int keep = (*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || strchr("-._~/", *s);
        if (n + (keep ? 1 : 3) >= room) return 0;
        if (keep) out[n++] = (char)*s;
        else n += (size_t)snprintf(out + n, room - n, "%%%02X", *s);
    }
    out[n] = 0;
    return 1;
}
static int played(void *ctx, const char *l) {
    (void)ctx;
    if (l && !strcmp(l, "ok")) ui_push(&page_now, 0);
    else if (l && !strcmp(l, "err play")) notice_toast("It isn't on the card any more");
    else if (!l) notice_toast("Can't play it");
    return 1;
}
void app_local_play(const char *app, const char *path, int by_name) {
    char cmd[4400], word[4300];
    char real[PATH_MAX];
    if (!api_play_has("play-folder") || !path_word(path, word, sizeof word) ||
        snprintf(cmd, sizeof cmd, "play folder %s%s app=%s", word, by_name ? " order=name" : "", app) >= (int)sizeof cmd) {
        notice_toast(NOT_YET);
        return;
    }
    if (!card_resolve(path, app, 0, real)) { /* refused, or not there: today's toast for a song gone */
        notice_toast("It isn't on the card any more");
        return;
    }
    if (play_ask(cmd, played, 0)) notice_toast("Can't play it");
}

static int newer(const void *a, const void *b) {
    long x = ((const lrow *)a)->mtime, y = ((const lrow *)b)->mtime;
    return (y > x) - (y < x);
}
static int named(const void *a, const void *b) { return strcasecmp(((const lrow *)a)->name, ((const lrow *)b)->name); }
/* the folder's files read; 0 when it cannot be opened or resolves off the card */
static void read_dir(void) {
    char real[PATH_MAX];
    loc.n = 0;
    free(loc.row);
    loc.row = calloc(LOCAL_ROWS, sizeof *loc.row);
    if (!loc.row || !card_resolve(loc.dir, loc.app, 1, real)) return;
    int fd = open(real, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    DIR *d = fd >= 0 ? fdopendir(fd) : 0;
    if (fd >= 0 && !d) close(fd);
    int read = 0;
    for (struct dirent *e; d && read++ < LOCAL_READ && loc.n < LOCAL_ROWS && (e = readdir(d));) {
        struct stat st;
        if (e->d_name[0] == '.' || !plays(e->d_name) || fstatat(fd, e->d_name, &st, AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode))
            continue; /* no symlinked file */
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
    if (loc.open || strlen(dir) >= sizeof loc.dir) return;
    snprintf(loc.app, sizeof loc.app, "%s", app);
    snprintf(loc.dir, sizeof loc.dir, "%s", dir);
    loc.album = by_name;
    read_dir(); /* a refused or unreadable folder leaves no rows: the page's empty state */
    ui_source src = { .count = l_count, .row = l_row, .chosen = l_chosen, .ctx = &loc };
    loc.page = list_page, loc.page.open = l_open, loc.page.close = l_close;
    ui_push(&loc.page, &src);
}
