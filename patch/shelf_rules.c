/* Q2 Shelf's rules (shelf_rules.h, docs/internals.md#q2-shelf): what sources.list's lines and an
 * install's unzip listing may hold. netupdate.c's App Store runs them in the payload; another
 * program builds this file with SHELF_RULES_STANDALONE, as shelf_rules.h says. */
#ifdef SHELF_RULES_STANDALONE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#else
#include "peq.h"
#endif
#include "shelf_rules.h"

/* Vamp's own (shelf_rules.h), its length the header's, which a different count here fails. */
const shelf_special special[] = {
    { "q2-rockbox", "rockbox", ".rockbox", ".rockbox/config.cfg", ".rockbox/rockbox" },
    { "q2-rockbox-themes", "themes", ".rockbox", ".rockbox/config.cfg", "" },
    { "q2-librespot", "spotify", ".spotify", "'.spotify/cache/*' .spotify/.cache-size",
      ".spotify/librespot" },
};
/* The firmware's own card folders, never a card app's: a remove deletes .<id> whole. The one list:
 * test/peq.py's shelf check fails on a /mnt/mmc/.<name> folder in patch/'s C or scripts not named
 * here (.vamp holds q2vampos.sh's VampOS image). */
static const char *const reserved[] = { "coverflow", "downpic", "q2",    "q2muse",
                                        "q2pod",     "sldp",    "tidal", "vamp" };

/* Whether s's n bytes are all a-z0-9- (kind 0, an id), or A-Z too (1, an owner), or ._ too (2). */
static int only(const char *s, unsigned n, int kind) {
    for (unsigned i = 0; i < n; ++i) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' ||
              (kind && c >= 'A' && c <= 'Z') || (kind > 1 && (c == '.' || c == '_'))))
            return 0;
    }
    return n > 0;
}

/* The word at *p (to the next space or tab, before end) and its length; *p past it and the
 * blanks. */
static unsigned word(const char **p, const char *end, const char **w) {
    const char *q = *w = *p;
    while (q < end && *q != ' ' && *q != '\t') ++q;
    unsigned n = q - *w;
    while (q < end && (*q == ' ' || *q == '\t')) ++q;
    *p = q;
    return n;
}

/* 2n lowercase hex digits at s into out's n bytes; whether all were. */
static int unhex(const char *s, unsigned char *out, unsigned n) {
    for (unsigned i = 0; i < 2 * n; ++i) {
        int d = s[i] >= '0' && s[i] <= '9'   ? s[i] - '0'
                : s[i] >= 'a' && s[i] <= 'f' ? s[i] - 'a' + 10
                                             : -1;
        if (d < 0) return 0;
        out[i / 2] = (unsigned char)(i & 1 ? out[i / 2] << 4 | d : d);
    }
    return 1;
}

/* The pin after an app's repo, "TAG ASSET SIZE SHA256" (the tag 1 to 31 and the asset, ending in
 * .zip, 5 to 63 of A-Za-z0-9._-: they go into the download's URL; the size 1 to SH_CAP), into a;
 * *p past it when it is one. */
static int parse_pin(const char **p, const char *end, shelf_app *a) {
    const char *q = *p, *w[4];
    unsigned n[4], size = 0;
    for (int k = 0; k < 4; ++k) n[k] = word(&q, end, &w[k]);
    if (!n[0] || n[0] >= sizeof a->latest || !only(w[0], n[0], 2) || n[1] < 5 ||
        n[1] >= sizeof a->asset || !only(w[1], n[1], 2) || memcmp(w[1] + n[1] - 4, ".zip", 4) ||
        !n[2] || n[2] > 10 || n[3] != 64 || !unhex(w[3], a->sha256, 32))
        return 0;
    for (unsigned k = 0; k < n[2]; ++k) {
        if (w[2][k] < '0' || w[2][k] > '9' || size > (SH_CAP - (w[2][k] - '0')) / 10) return 0;
        size = size * 10 + (w[2][k] - '0');
    }
    if (!size) return 0;
    memcpy(a->latest, w[0], n[0]), a->latest[n[0]] = 0;
    memcpy(a->asset, w[1], n[1]), a->asset[n[1]] = 0;
    a->size = size, *p = q;
    return 1;
}

/* sources.list's lines, "owner/repo TAG ASSET SIZE SHA256 [Name]" ("#" a comment, "-" before it a
 * dropped app, which needs no pin), into out: at most max, each owner, repo and id checked (they go
 * into URLs and shell commands; the id as addon.c's, 1 to 15 of a-z0-9-), a line without its pin,
 * or with a bad or repeated id, skipped, as is an app the firmware carries as its own
 * (addon_builtin): never offered, installed, updated or removed here; "serial" and "signature"
 * lines are no app's. The count. */
int shelf_sources(const char *text, shelf_app *out, int max) {
    int n = 0;
    for (const char *p = text, *e; p && *p && n < max; p = *e ? e + 1 : e) {
        e = strstr(p, "\n");
        e = e ? e : p + strlen(p);
        while (p < e && (*p == ' ' || *p == '\t')) ++p;
        int dropped = p < e && *p == '-';
        p += dropped;
        const char *end = e, *slash = p, *sp = p;
        while (end > p && (unsigned char)end[-1] <= ' ') --end; /* "\r" too */
        while (sp < end && *sp != ' ' && *sp != '\t') ++sp;
        while (slash < sp && *slash != '/') ++slash;
        const char *repo = slash + 1, *name = sp;
        while (name < end && (*name == ' ' || *name == '\t')) ++name;
        unsigned owner = slash - p, rn = sp < repo ? 0 : sp - repo;
        if (p == end || *p == '#') continue;
        shelf_app a = { .dropped = (char)dropped };
        if (!parse_pin(&name, end, &a) && !dropped) continue; /* nothing a Q2 could check */
        if (dropped) memset(&a, 0, sizeof a), a.dropped = 1; /* its pin, and its last tag, let go */
        unsigned nn = end - name;
        if (owner > 39 || !only(p, owner, 1) || !only(repo, rn, 2) ||
            owner + 1 + rn >= sizeof out->repo || nn >= sizeof out->name)
            continue;
        int bad = 0;
        for (const char *c = name; c < end; ++c) bad |= (unsigned char)*c < ' ' || *c == 127;
        memcpy(a.repo, p, owner + 1 + rn);
        snprintf(a.name, sizeof a.name, "%.*s", (int)(nn ? nn : rn), nn ? name : repo);
        const char *id = rn > 3 && !memcmp(repo, "q2-", 3) ? repo + 3 : repo;
        unsigned in = repo + rn - id;
        for (unsigned k = 0; k < sizeof special / sizeof *special; ++k) {
            if (strlen(special[k].repo) == rn && !memcmp(special[k].repo, repo, rn)) {
                snprintf(a.id, sizeof a.id, "%s", special[k].id);
                snprintf(a.dir, sizeof a.dir, "%s", special[k].dir);
                snprintf(a.bin, sizeof a.bin, "%s", special[k].bin);
                a.keep = special[k].keep;
            } else if (strlen(special[k].id) == in && !memcmp(special[k].id, id, in))
                bad = 1; /* another repo's "spotify" is not Vamp's */
        }
        if (!*a.id) {
            if (in > 15 || !only(id, in, 0)) continue;
            for (unsigned k = 0; k < sizeof reserved / sizeof *reserved; ++k)
                bad |= strlen(reserved[k]) == in && !memcmp(reserved[k], id, in);
            memcpy(a.id, id, in);
            snprintf(a.dir, sizeof a.dir, ".%s", a.id);
            snprintf(a.bin, sizeof a.bin, ".%s/q2-%s", a.id, a.id);
            a.keep = "";
        }
        for (int k = 0; k < n; ++k) bad |= !strcmp(out[k].id, a.id);
        bad |= addon_builtin(a.id); /* the firmware's own: its updates are the firmware's */
        if (!bad) out[n++] = a;
    }
    return n;
}

/* The list's number, its "serial N" line's; 0 without one. */
unsigned shelf_serial(const char *text) {
    for (const char *p = text; p && *p; p = strstr(p, "\n") ? strstr(p, "\n") + 1 : "") {
        unsigned v = 0, k = 0;
        if (strncmp(p, "serial ", 7)) continue;
        for (p += 7; p[k] >= '0' && p[k] <= '9' && k < 9; ++k) v = v * 10 + (p[k] - '0');
        if (k && (!p[k] || p[k] == '\n' || p[k] == '\r')) return v;
    }
    return 0;
}

/* unzip -l's listing of what an install unpacks (busybox's and Info-ZIP's columns: the size, then
 * the name 21 bytes after it): the entries, *total their bytes; -1 for an absolute path, a ".."
 * component, or over cap bytes in all. busybox strips a leading "/" and "../" itself before both
 * listing and unpacking, so this catches only what it leaves. */
int shelf_unpacked(const char *listing, unsigned cap, unsigned *total) {
    unsigned long long sum = 0;
    int n = 0;
    for (const char *p = listing, *e; p && *p; p = *e ? e + 1 : e) {
        const char *s = p, *d;
        e = strstr(p, "\n");
        e = e ? e : p + strlen(p);
        while (*s == ' ') ++s;
        for (d = s; *d >= '0' && *d <= '9'; ++d) {}
        if (d == s || d[0] != ' ' || d[1] != ' ' || d[2] < '0' || d[2] > '9' || e - d <= 21)
            continue; /* the header, its rules and the total */
        sum += (unsigned)atoi(s);
        ++n;
        if (d[21] == '/') return -1;
        for (const char *c = d + 21, *q; c <= e; c = q + 1) {
            for (q = c; q < e && *q != '/'; ++q) {}
            if (q - c == 2 && c[0] == '.' && c[1] == '.') return -1;
        }
    }
    if (sum > cap) return -1;
    *total = (unsigned)sum;
    return n;
}

/* Whether path is one of list's n bytes of NUL-terminated lines. */
int shelf_listed(const char *list, unsigned n, const char *path) {
    for (const char *p = list; p && p < list + n; p += strlen(p) + 1)
        if (!strcmp(p, path)) return 1;
    return 0;
}
