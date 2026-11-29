/* Settings > General > Storage on Vamp OS, q2ui's own (docs/ui-rewrite.md#storage), today's patch/storage.c: how the card
 * is shared between the user's own files and what a card app downloads and caches for them, and that app's Downloads
 * with their limit. The card alone: no internal storage is shown, as today's page shows none.
 *
 * Storage: "33.9 GB of 60 GB used" in 15 px Text Secondary over a 10 px bar (docs/oled-design.md#progress-and-sliders:
 * the track #2C2C2E, then Your Music, Downloads in the accent and Stream Cache #6E6E73 from the left, square where they
 * meet with 1 px of track between them), then the bar's legend as rows from y 100, each with its 10 px dot and size:
 * Your Music, Downloads (its page), Stream Cache (the app's own `settings` page, where Clear Cache is) and Free; then
 * Update Library; then two footers. The card's size and room are Q2SYS/1 `about`'s card_total and card_free
 * (docs/platform/system.md at test/vamp_docs.pin), asked as the page opens and again whenever the app's file changes;
 * nothing is drawn of the figures until it answers. Downloads and Stream Cache are the app's own count, from its file;
 * Your Music is what is used less those two (0 at least): it holds other apps' folders and the firmware's files too, as
 * today's. Nothing walks the card. Sizes are MB of 10^6 bytes as today's reckons them (mb_mib: MiB times 1.049), "512 MB"
 * under 1000 MB, else GB to a tenth.
 *
 * Update Library is Q2LIB/1's scan (docs/platform/library.md and docs/libd.md#update-library at the pin): `scan` asked
 * as the page opens for when the last card scan ended ("Last updated today, 18:11", "yesterday, 6:11 PM" by the clock's
 * 12 or 24 hours, else the date; none before a scan or with the clock unset then), Centre `scan start`, "Updating…"
 * while the watch says running (ui/api.c storage_scan_line). Without `scan` in Q2LIB/1's caps Centre toasts "Not on
 * VampOS yet". ponytail: today's row opens stock's Update Local Music, its count and folder and Stop; q2libd serves
 * none of those (libd.md), so the row's words are all there is. Today's line is the row's second line; here it follows
 * the title inline, as ui/list.c has one row height a list.
 *
 * Downloads: a Limit row (No Limit, 4, 8, 16, 32 or 64 GB, picked in the menu sheet) and up to ST_ITEMS of the app's
 * items, each with its mark (an arrow-circle-down in the accent for one the user picked, arrows-clockwise in Text
 * Secondary for one the app keeps itself, white on the selection), its size and a chevron when the app has a page for
 * it, which Centre opens (app_open_at, as today's addon_open_at). Play/Pause held on an item (sidekeys.c through
 * list.c list_song_hold, storage_hold) asks the app to remove it and toasts "Removed from Sync": its songs go at the
 * app's next Sync, and q2ui deletes no file itself.
 *
 * The channel is API 0's file contract, today's (docs/internals.md#storage). The app says storage=1 in its q2app (the
 * first by id is the page's); it writes /mnt/mmc/.<id>/storage.tsv whole, tab-separated with the card-app channel's
 * %XX escapes:
 *   #Q2STORE/1	limit=<MB, 0 for none>	downloads=<bytes>	cache=<bytes>
 *   i	<pick|auto>	<key>	<bytes>	<op>	<arg>	<name>
 * q2ui asks for a change by appending "\n<line>\n" to /mnt/mmc/.<id>/storage.out, "limit\t<MB>" or "remove\t<key>",
 * and wakes the app with Q2PKG/1 `start ID` (api_pkg_wake, today's addon_wake); the app writes storage.tsv again. The
 * page opening appends "look" without waking it: an app that runs counts its folder again. While either page is open
 * the file is read again each second (in the page's step, never in a draw) and the pages change when it did.
 *
 * Hostile input: q2ui runs as root and the file is an app's. The app's folder is .<id> for an id app_id_ok takes (1 to
 * 15 of a-z 0-9 -, none of the firmware's own folders), opened O_DIRECTORY|O_NOFOLLOW under the card, and the two files
 * in it O_NOFOLLOW (a symlink is refused, so neither file can lead out of the folder) and only as regular files. The
 * file is read whole only up to ST_FILE_MAX bytes (a longer one is read as none), at most ST_ITEMS items are kept, and
 * no path in it is ever opened: an item's op and argument go only to the app's own page. A remove key holding a tab, a
 * CR or an LF once decoded, or too long for the line, is refused ("Couldn't remove it") and nothing is written. */
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "q2ui.h"

#define ST_ITEMS 64          /* patch/storage.c ST_ITEMS */
#define ST_FILE_MAX (32 << 10) /* ... ST_FILE_MAX */
#define ST_KEY_MAX 150       /* a remove line's key: today's line[160] less "remove\t" */
#define ST_POLL_US 1000000u  /* ... ST_POLL_MS */
#define MANIFEST_MAX 2048
#define LIST_TOP 58
#define ROW_H 32
#define HEAD_H 42            /* ... ST_HEAD: the used line and the bar, between the status row and the rows */
#define TEXT_CY 65           /* the used line's centre, */
#define BAR_Y 76             /* the bar's top, */
#define BAR_H 10             /* and its height (ST_BAR_H) */
#define TEXT_X 24            /* the text column, */
#define RIGHT_COL (SCREEN_W - 28) /* and the right one */
#define FOOT_DY 10           /* a footer's first line's centre under the rows, */
#define FOOT_STEP 16         /* and the next's below it */
#define CACHE_RGB 0x6e6e73   /* Stream Cache's segment and dot */
#define NOT_YET "Not on VampOS yet"

enum { S_MUSIC, S_DOWNLOADS, S_CACHE, S_FREE, S_UPDATE, S_ROWS };

typedef struct {
    const char *key, *op, *arg, *name;
    int auto_;
    unsigned mb;
} st_item;

static struct {
    int st_open, dl_open;
    ui_list *st_list, *dl_list;
    char id[16], name[48]; /* the storage app's id ("" none) and name */
    char *raw;             /* storage.tsv as read; the items' strings are in it */
    unsigned hash, size;
    int known;             /* `about` has answered */
    unsigned total, free, down, cache, limit; /* MB */
    int pending; /* a limit chosen here, not yet in storage.tsv */
    int n;
    st_item item[ST_ITEMS];
    int scanning; /* Q2LIB/1 says a card scan runs */
    long long last; /* when the last one ended, 0 none or not known */
    uint64_t poll_at;
    char words[S_ROWS][48], when[64];
} so;

/* ---- sizes, today's arithmetic ---- */
static unsigned mb_mib(unsigned long long mib) { return (unsigned)((mib * 1049 + 500) / 1000); }
static unsigned mb_bytes(unsigned long long b) { return mb_mib((b + (1u << 19)) >> 20); }
static unsigned long long dec(const char *s) {
    unsigned long long v = 0;
    while (s && *s >= '0' && *s <= '9') v = v * 10 + (unsigned)(*s++ - '0');
    return v;
}
static void size_text(char *out, size_t room, unsigned mb) {
    unsigned t = (mb + 50) / 100;
    if (mb < 1000) snprintf(out, room, "%u MB", mb);
    else snprintf(out, room, "%u.%u GB", t / 10, t % 10);
}
static const unsigned limits[] = { 0, 4000, 8000, 16000, 32000, 64000 };
static const char *const limit_names[] = { "No Limit", "4 GB", "8 GB", "16 GB", "32 GB", "64 GB" };
#define LIMITS (int)(sizeof limits / sizeof *limits)
static int limit_at(unsigned mb) {
    for (int i = 0; i < LIMITS; ++i)
        if (limits[i] == mb) return i;
    return -1;
}
static unsigned yours(void) {
    unsigned used = so.total > so.free ? so.total - so.free : 0, app = so.down + so.cache;
    return used > app ? used - app : 0;
}

/* ---- the app's folder and its two files ---- */
/* the folder .id under the card, as a directory and never through a symlink: its descriptor, or -1 */
static int app_dir(const char *id) {
    if (!app_id_ok(id)) return -1;
    char name[24];
    snprintf(name, sizeof name, ".%s", id);
    int card = open(notice_card, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    int fd = card >= 0 ? openat(card, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1;
    if (card >= 0) close(card);
    return fd;
}
/* file in the folder, a regular file and no symlink, read whole into a NUL-ended buffer when it holds max bytes at most;
 * 0 otherwise */
static char *read_in(int dir, const char *file, unsigned max, unsigned *size) {
    struct stat st;
    int fd = openat(dir, file, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    char *p = 0;
    *size = 0;
    if (fd < 0) return 0;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && (p = malloc(max + 2))) {
        size_t n = 0;
        ssize_t got;
        while (n <= max && (got = read(fd, p + n, max + 1 - n)) > 0) n += (size_t)got;
        if (n > max) free(p), p = 0; /* over the cap: read as none, as today's read_all */
        else p[n] = 0, *size = (unsigned)n;
    }
    close(fd);
    return p;
}
/* whether the manifest text says key=1 (a # line is a comment) */
static int says_one(const char *text, const char *key) {
    size_t k = strlen(key);
    int on = 0;
    for (const char *at = text; *at;) {
        size_t len = strcspn(at, "\n");
        if (*at != '#' && len > k && !strncmp(at, key, k) && at[k] == '=')
            on = (len == k + 2 || (len == k + 3 && at[k + 2] == '\r')) && at[k + 1] == '1';
        at += len + (at[len] == '\n');
    }
    return on;
}
static void manifest_name(const char *text, char *out, size_t room) {
    for (const char *at = text; *at;) {
        size_t len = strcspn(at, "\r\n");
        if (!strncmp(at, "name=", 5) && len > 5) snprintf(out, room, "%.*s", (int)(len - 5), at + 5);
        at += len;
        at += strspn(at, "\r\n");
    }
}
/* the storage app: of the card's .<id> folders whose q2app says storage=1, the first by id */
static void find_app(void) {
    so.id[0] = so.name[0] = 0;
    DIR *d = opendir(notice_card);
    for (struct dirent *e; d && (e = readdir(d));) {
        const char *id = e->d_name + 1;
        if (e->d_name[0] != '.' || (so.id[0] && strcmp(id, so.id) >= 0)) continue;
        int dir = app_dir(id); /* -1 for a name that is no app's id */
        unsigned n;
        char *text = dir >= 0 ? read_in(dir, "q2app", MANIFEST_MAX, &n) : 0;
        if (dir >= 0) close(dir);
        if (text && says_one(text, "storage")) {
            snprintf(so.id, sizeof so.id, "%s", id);
            snprintf(so.name, sizeof so.name, "%s", id);
            manifest_name(text, so.name, sizeof so.name);
        }
        free(text);
    }
    if (d) closedir(d);
}

static int hexv(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
static void unescape(char *s) { /* patch/catalogue.c unescape */
    char *o = s;
    for (; *s; ++s)
        if (*s == '%' && hexv(s[1]) >= 0 && hexv(s[2]) >= 0) *o++ = (char)(hexv(s[1]) << 4 | hexv(s[2])), s += 2;
        else *o++ = *s;
    *o = 0;
}
/* line split at tabs into f, at most max fields (the last keeps any tabs after it), each unescaped: catalogue.c tsv_split */
static int tsv_split(char *line, char **f, int max) {
    int n = 0;
    for (char *p = line; n < max;) {
        f[n++] = p;
        char *t = strchr(p, '\t');
        if (!t) break;
        *t = 0, p = t + 1;
    }
    for (int i = 0; i < n; ++i) unescape(f[i]);
    return n;
}
/* the app's storage.tsv read again: 1 when it changed since the last read (patch/storage.c st_read) */
static int read_file(void) {
    unsigned size = 0;
    int dir = so.id[0] ? app_dir(so.id) : -1;
    char *raw = dir >= 0 ? read_in(dir, "storage.tsv", ST_FILE_MAX, &size) : 0;
    if (dir >= 0) close(dir);
    unsigned h = 2166136261u; /* FNV-1a */
    for (unsigned i = 0; raw && i < size; ++i) h = (h ^ (unsigned char)raw[i]) * 16777619u;
    if (!raw) h = 0;
    if (raw && h == so.hash && so.raw) return free(raw), 0;
    if (!raw && !so.raw && !so.hash) return 0;
    free(so.raw);
    so.raw = raw, so.hash = h, so.size = size, so.n = 0, so.down = so.cache = 0;
    if (!so.pending) so.limit = 0;
    so.pending = 0;
    if (!raw || strncmp(raw, "#Q2STORE/1\t", 11)) return 1;
    for (char *line = raw, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        char *f[7];
        int k = tsv_split(line, f, 7);
        if (line == raw) {
            for (int j = 1; j < k; ++j)
                if (!strncmp(f[j], "limit=", 6)) so.limit = (unsigned)dec(f[j] + 6);
                else if (!strncmp(f[j], "downloads=", 10)) so.down = mb_bytes(dec(f[j] + 10));
                else if (!strncmp(f[j], "cache=", 6)) so.cache = mb_bytes(dec(f[j] + 6));
        } else if (k == 7 && !strcmp(f[0], "i") && so.n < ST_ITEMS) {
            st_item *it = &so.item[so.n++];
            it->auto_ = !strcmp(f[1], "auto");
            it->key = f[2], it->mb = mb_bytes(dec(f[3])), it->op = f[4], it->arg = f[5], it->name = f[6];
        }
    }
    return 1;
}
/* "\n<line>\n" appended to the app's storage.out (the LF first ends a line a cut write left): 1 when it was written */
static int note(const char *line) {
    char buf[200];
    int n = snprintf(buf, sizeof buf, "\n%s\n", line), ok = 0;
    int dir = so.id[0] && n < (int)sizeof buf ? app_dir(so.id) : -1;
    int fd = dir >= 0 ? openat(dir, "storage.out", O_WRONLY | O_APPEND | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0644) : -1;
    struct stat st;
    if (fd >= 0 && !fstat(fd, &st) && S_ISREG(st.st_mode)) ok = write(fd, buf, (size_t)n) == n;
    if (fd >= 0) close(fd);
    if (dir >= 0) close(dir);
    return ok;
}
/* a request to the app, and the app started to take it: 1 when it was written */
static int ask_app(const char *line) {
    int ok = note(line);
    if (ok) api_pkg_wake(so.id);
    return ok;
}

/* ---- Update Library over Q2LIB/1 ---- */
static unsigned scan_gen; /* an answer for a page closed since goes nowhere */
static void scan_take(const char *l) {
    char v[24];
    if (strncmp(l, "scan ", 5)) return;
    if (api_field(l, "state", v, sizeof v)) so.scanning = !strcmp(v, "running");
    if (api_field(l, "last", v, sizeof v)) so.last = (long long)dec(v);
    list_rows_changed();
    ui_mark_all();
}
static int scan_said(void *ctx, const char *l) {
    if ((uintptr_t)ctx != scan_gen) return 1;
    if (l && !strncmp(l, "scan ", 5)) scan_take(l);
    return 1;
}
static int scan_started(void *ctx, const char *l) {
    if ((uintptr_t)ctx != scan_gen) return 1;
    if (l && !strncmp(l, "scan ", 5)) scan_take(l);
    else if (l && !strcmp(l, "err none")) notice_toast("No SD card");
    else notice_toast("Couldn't update the library");
    return 1;
}
void storage_scan_line(const char *line) {
    if (so.st_open) scan_take(line);
}
/* when, as Update Library's line says it (patch/carremote_page.c when_said): 0 for none or a clock unset then */
static const char *when_said(char *out, size_t room) {
    static const char months[12][4] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    char c24[8];
    time_t t = (time_t)so.last, now = (time_t)status_time();
    struct tm a, b;
    if (so.last < 1600000000 || !localtime_r(&t, &a) || !localtime_r(&now, &b)) return 0; /* CLOCK_SET */
    struct tm da = a, db = b;
    da.tm_hour = db.tm_hour = 12, da.tm_min = db.tm_min = da.tm_sec = db.tm_sec = 0;
    long ago = (long)((mktime(&db) - mktime(&da) + 43200) / 86400);
    int h24 = !status_told_value("clock24", c24, sizeof c24) || !*c24 || c24[0] != '0';
    if (ago == 0 || ago == 1) {
        if (h24) snprintf(out, room, "Last updated %s, %d:%02d", ago ? "yesterday" : "today", a.tm_hour, a.tm_min);
        else snprintf(out, room, "Last updated %s, %d:%02d %s", ago ? "yesterday" : "today", a.tm_hour % 12 ? a.tm_hour % 12 : 12,
                      a.tm_min, a.tm_hour < 12 ? "AM" : "PM");
    } else if (a.tm_year == b.tm_year)
        snprintf(out, room, "Last updated %s %d", months[a.tm_mon % 12], a.tm_mday);
    else
        snprintf(out, room, "Last updated %s %d, %d", months[a.tm_mon % 12], a.tm_mday, a.tm_year + 1900);
    return out;
}

/* ---- Storage ---- */
static int st_count(void *ctx) {
    (void)ctx;
    return S_ROWS;
}
static void st_row(void *ctx, int i, ui_row *out) {
    static const char *const titles[] = { "Your Music", "Downloads", "Stream Cache", "Free", "Update Library" };
    (void)ctx;
    out->title = titles[i];
    if (i == S_UPDATE) {
        out->detail = so.scanning ? "Updating\xe2\x80\xa6" : when_said(so.when, sizeof so.when);
        return;
    }
    unsigned mb[] = { yours(), so.down, so.cache, so.free };
    uint32_t dot[] = { tok(TOK_PRIMARY), RGB_ACCENT, CACHE_RGB, tok(TOK_RAISED_2) };
    out->dot = 0xff000000u | dot[i];
    if (so.known) size_text(so.words[i], sizeof so.words[i], mb[i]), out->value = so.words[i];
    if (so.id[0] && (i == S_DOWNLOADS || i == S_CACHE)) out->flags = ROW_OPENS;
}
static void st_chosen(void *ctx, int i) {
    (void)ctx;
    if (i == S_DOWNLOADS && so.id[0]) downloads_push();
    else if (i == S_CACHE && so.id[0]) app_open_at(so.id, so.name, "settings", "", 0);
    else if (i == S_UPDATE) {
        if (!lib_has("scan")) notice_toast(NOT_YET);
        else if (lib_ask("scan start", scan_started, (void *)(uintptr_t)scan_gen)) notice_toast("Couldn't update the library");
    }
}

/* the file read again each second while a page is open, the pages changed when it did; `about` asked again then */
static void poll(void) {
    uint64_t now = ui_time();
    if (now < so.poll_at) {
        ui_wake_ms((unsigned)((so.poll_at - now) / 1000u) + 1);
        return;
    }
    so.poll_at = now + ST_POLL_US;
    ui_wake_ms(ST_POLL_US / 1000u);
    if (!read_file()) return;
    if (api_sys_has("about")) api_sys_send("about");
    if (so.dl_list) list_changed(so.dl_list);
    list_rows_changed();
    ui_mark_all();
}
void storage_about(const char *line) {
    char t[24] = "", f[24] = "";
    api_field(line, "card_total", t, sizeof t), api_field(line, "card_free", f, sizeof f);
    so.total = mb_mib(dec(t) >> 20), so.free = mb_mib(dec(f) >> 20), so.known = 1; /* 0 and 0: no card mounted */
    list_rows_changed();
    ui_mark_all();
}

static void text_at(const char *s, int px, uint32_t rgb, float x, float cy, int w) {
    run_t r;
    run_make(&r, FACE_REGULAR, TYPE(px), s, w);
    run_draw(&r, x, cy - TYPE(px) / 2.0f, rgb, 256);
}
/* the bar: the track, then Your Music, Downloads and Stream Cache from the left (patch/storage.c st_bar) */
static void bar(int x0, int x1, int y) {
    unsigned mb[3] = { yours(), so.down, so.cache };
    uint32_t rgb[3] = { tok(TOK_PRIMARY), RGB_ACCENT, CACHE_RGB };
    fill_round((rectf_t){ (float)x0, (float)y, (float)(x1 - x0), BAR_H }, BAR_H / 2.0f, 0, tok(TOK_RAISED_2), 1, 0);
    int at = x0;
    for (int k = 0; k < 3 && so.total; ++k) {
        int w = (int)((unsigned long long)mb[k] * (unsigned)(x1 - x0) / so.total);
        if (w < 2) continue;
        if (at + w > x1) w = x1 - at;
        if (at == x0) { /* round at the bar's left end */
            fill_round((rectf_t){ (float)at, (float)y, (float)(w - 1), BAR_H }, BAR_H / 2.0f, 0, rgb[k], 1, 0);
            fill((rect_t){ at + BAR_H / 2, y, w - 1 - BAR_H / 2, BAR_H }, rgb[k]);
        } else
            fill((rect_t){ at, y, w - 1, BAR_H }, rgb[k]);
        at += w;
    }
}
static void foot(int y, const char *a, const char *b) {
    text_at(a, 13, tok(TOK_TERTIARY), TEXT_X, (float)(y + FOOT_DY), RIGHT_COL - TEXT_X);
    if (b) text_at(b, 13, tok(TOK_TERTIARY), TEXT_X, (float)(y + FOOT_DY + FOOT_STEP), RIGHT_COL - TEXT_X);
}

static void *st_open(void *arg) {
    (void)arg;
    ++scan_gen;
    so.st_open = 1, so.scanning = 0, so.last = 0, so.known = 0, so.hash = 0;
    free(so.raw), so.raw = 0;
    find_app();
    note("look"); /* counted again by an app that runs, or as it next starts; not started for it (q2-subsonic's storage.go) */
    read_file();
    if (api_sys_has("about")) api_sys_send("about");
    if (lib_has("scan")) lib_ask("scan", scan_said, (void *)(uintptr_t)scan_gen);
    so.poll_at = ui_time() + ST_POLL_US;
    ui_wake_ms(ST_POLL_US / 1000u);
    ui_source src = { .count = st_count, .row = st_row, .chosen = st_chosen, .box = { 0, LIST_TOP + HEAD_H, SCREEN_W, S_ROWS * ROW_H } };
    so.st_list = list_new(&src);
    ui_mark_all();
    return &so;
}
static void st_close(void *st) {
    (void)st;
    ++scan_gen;
    list_free(so.st_list);
    so.st_list = 0, so.st_open = 0;
}
static void st_event(void *st, const input_t *e) {
    (void)st;
    if (e->type == IN_KEY_UP && e->value == KEY_UI_RETURN) ui_pop();
    else list_event(so.st_list, e);
}
static void st_step(void *st) {
    (void)st;
    list_step(so.st_list);
    if (ui_top() == &so && !so.dl_open) poll();
}
static void st_draw(void *st, rect_t r) {
    (void)st;
    char a[48];
    fill(r, tok(TOK_CANVAS));
    if (so.known) {
        size_text(a, sizeof a, so.total > so.free ? so.total - so.free : 0);
        snprintf(a + strlen(a), sizeof a - strlen(a), " of %u GB used", (so.total + 500) / 1000);
        text_at(a, 15, tok(TOK_SECONDARY), TEXT_X, TEXT_CY, RIGHT_COL - TEXT_X);
        bar(TEXT_X, RIGHT_COL, BAR_Y);
    }
    list_draw(so.st_list, r);
    foot(LIST_TOP + HEAD_H + S_ROWS * ROW_H, "Your Music is never changed by Sync.", "Downloads stay under the limit you set.");
}
static void st_shown(void *st) {
    (void)st;
    ui_mark_all();
}
static int st_where(void *st, char *name, size_t room) {
    (void)st;
    snprintf(name, room, "storage");
    return list_selected(so.st_list);
}
static void st_select(void *st, int sel) {
    (void)st;
    list_select(so.st_list, sel, 0);
}
/* a script's trace line: the list's, then what the page holds */
static int trace(void *st, char *out, size_t room) {
    (void)st;
    char when[64], upd[200];
    const char *line = so.scanning ? "Updating\xe2\x80\xa6" : when_said(when, sizeof when);
    int n = list_trace(out, room);
    if (n < 0 || (size_t)n >= room) return n;
    api_pct(line ? line : "-", upd, sizeof upd);
    return n + snprintf(out + n, room - (size_t)n,
                        " st_app=%s known=%d total=%u free=%u down=%u cache=%u limit=%u items=%d scanning=%d last=%lld upd=%s",
                        so.id[0] ? so.id : "-", so.known, so.total, so.free, so.down, so.cache, so.limit, so.n, so.scanning, so.last, upd);
}
const ui_page page_storage = { .name = "storage", .open = st_open, .event = st_event, .step = st_step, .draw = st_draw, .close = st_close,
                                .shown = st_shown, .where = st_where, .select = st_select, .trace = trace };
void storage_push(void) { ui_push(&page_storage, 0); }

/* ---- Downloads ---- */
static int dl_count(void *ctx) {
    (void)ctx;
    return 1 + so.n;
}
static void dl_row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    if (!i) {
        int at = limit_at(so.limit);
        out->title = "Limit", out->value = limit_names[at < 0 ? 0 : at], out->flags = ROW_OPENS;
        return;
    }
    const st_item *it = &so.item[i - 1];
    static char size[ST_ITEMS][16];
    size_text(size[i - 1], sizeof size[i - 1], it->mb);
    out->title = it->name, out->value = size[i - 1];
    out->mark = icon(it->auto_ ? "store_auto" : "store_pick");
    out->mark_rgb = it->auto_ ? tok(TOK_SECONDARY) : RGB_ACCENT;
    if (*it->op) out->flags = ROW_OPENS;
}
static void limit_picked(void *ctx, int i) {
    char line[32];
    (void)ctx;
    if (i < 0 || i >= LIMITS) return;
    snprintf(line, sizeof line, "limit\t%u", limits[i]);
    if (!ask_app(line)) {
        notice_toast("Couldn't save the limit");
        return;
    }
    so.limit = limits[i], so.pending = 1;
    list_rows_changed();
    ui_mark_all();
}
static void limit_rowed(void *ctx, int i, ui_row *out) {
    (void)ctx;
    if (limits[i] == so.limit) out->flags |= ROW_CHECK;
}
static void dl_chosen(void *ctx, int i) {
    static const menu_row rows[LIMITS] = { { "No Limit", 0 }, { "4 GB", 0 }, { "8 GB", 0 }, { "16 GB", 0 }, { "32 GB", 0 }, { "64 GB", 0 } };
    static menu_t m;
    (void)ctx;
    if (!i) {
        int at = limit_at(so.limit);
        m = (menu_t){ 0, 0, 0, rows, LIMITS, limit_picked, 0, limit_rowed, at < 0 ? 0 : at };
        menu_push(&m);
    } else if (i <= so.n && *so.item[i - 1].op)
        app_open_at(so.id, so.name, so.item[i - 1].op, so.item[i - 1].arg, so.item[i - 1].name);
}
/* Play/Pause held on Downloads (list.c list_song_hold): 1 when the selection is an item; with go, its remove asked */
int storage_hold(int go) {
    int i = so.dl_open && so.dl_list && ui_top() == &so.dl_open ? list_selected(so.dl_list) : -1;
    if (i < 1 || i > so.n) return 0;
    if (!go) return 1;
    const char *key = so.item[i - 1].key;
    char line[ST_KEY_MAX + 8];
    if (strpbrk(key, "\t\r\n") || strlen(key) > ST_KEY_MAX) { /* would break the app's line: refused, nothing written */
        notice_toast("Couldn't remove it");
        return 1;
    }
    snprintf(line, sizeof line, "remove\t%s", key);
    if (!ask_app(line)) {
        notice_toast("Couldn't remove it");
        return 1;
    }
    memmove(&so.item[i - 1], &so.item[i], (size_t)(so.n - i) * sizeof *so.item);
    --so.n;
    list_changed(so.dl_list);
    ui_mark_all();
    notice_toast("Removed from Sync");
    return 1;
}
static int dl_rows_shown(void) {
    int rows = 1 + so.n, most = (282 - LIST_TOP) / ROW_H; /* ui/list.c LIST_END */
    return rows < most ? rows : most;
}
static void *dl_open(void *arg) {
    (void)arg;
    so.dl_open = 1;
    if (!so.st_open) { /* opened by its route alone: the app and its file as Storage would have them */
        find_app();
        read_file();
    }
    so.poll_at = ui_time() + ST_POLL_US;
    ui_wake_ms(ST_POLL_US / 1000u);
    ui_source src = { .count = dl_count, .row = dl_row, .chosen = dl_chosen };
    so.dl_list = list_new(&src);
    ui_mark_all();
    return &so.dl_open;
}
static void dl_close(void *st) {
    (void)st;
    list_free(so.dl_list);
    so.dl_list = 0, so.dl_open = 0;
}
static void dl_event(void *st, const input_t *e) {
    (void)st;
    if (e->type == IN_KEY_UP && e->value == KEY_UI_RETURN) ui_pop();
    else list_event(so.dl_list, e);
}
static void dl_step(void *st) {
    (void)st;
    list_step(so.dl_list);
    if (ui_top() == &so.dl_open) poll();
}
static void dl_draw(void *st, rect_t r) {
    (void)st;
    fill(r, tok(TOK_CANVAS));
    list_draw(so.dl_list, r);
    /* the footer under the last row while every row is in sight (ponytail: today's scrolls with a long list's end) */
    if (1 + so.n == dl_rows_shown())
        foot(LIST_TOP + dl_rows_shown() * ROW_H, so.n ? "Hold Play/Pause on an item to remove it." : "Nothing downloaded yet.", 0);
}
static int dl_where(void *st, char *name, size_t room) {
    (void)st;
    snprintf(name, room, "downloads");
    return list_selected(so.dl_list);
}
static void dl_select(void *st, int sel) {
    (void)st;
    list_select(so.dl_list, sel, 0);
}
const ui_page page_downloads = { .name = "downloads", .open = dl_open, .event = dl_event, .step = dl_step, .draw = dl_draw, .close = dl_close,
                                  .shown = st_shown, .where = dl_where, .select = dl_select, .trace = trace };
void downloads_push(void) {
    if (!so.dl_open) ui_push(&page_downloads, 0);
}
