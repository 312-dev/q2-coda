/* Q2 Shelf's rules (shelf_rules.c, docs/internals.md#q2-shelf): sources.list's lines into apps, the
 * list's serial, unzip's listing checked, and the card folders and apps no line may take. Pure C:
 * libc's string and stdio calls and the caller's memory, no stock call, no AWTK and no state, so a
 * program besides the payload compiles shelf_rules.c too, with SHELF_RULES_STANDALONE defined for
 * libc's own headers (the payload's are peq.h's, included first). Such a program supplies
 * addon_builtin (the payload's is addon.c's) and the table shelf_sources fills: the payload's is
 * netupdate.c's shelf_apps, its count shelf_n. */
#ifndef Q2_SHELF_RULES_H
#define Q2_SHELF_RULES_H
#ifdef SHELF_RULES_STANDALONE
#include <string.h> /* special_id's strcmp */
#endif

#define SH_CAP (1u << 30) /* the most an install may unpack */

/* repo: its GitHub owner/name; id: the repo's name less "q2-", for the card folder .<id>, the tag
 * and file list; keep: unzip -x patterns an update never writes (the user's); bin: the app's
 * binary, present without a tag file meaning a manual install, and moved after every other file:
 * power-on runs Rockbox's. dropped: gone from the list but installed, so it can only be removed.
 * The pin, the one zip an install takes: latest the release's tag, asset its zip's name, size its
 * bytes and sha256 their SHA-256; none (latest empty) on a dropped app. */
typedef struct {
    char name[32], id[16], repo[80], dir[17], bin[40], latest[32], dropped;
    const char *keep;
    char asset[64];
    unsigned char sha256[32];
    unsigned size;
} shelf_app;

/* Vamp's own, whose folders, binaries and kept files differ from a card app's (addon.c: .<id>,
 * .<id>/q2-<id>, nothing kept); matched by the repo's name, so a fork is the same app. */
typedef struct {
    const char *repo, *id, *dir, *keep, *bin;
} shelf_special;
extern const shelf_special special[3];

int shelf_sources(const char *text, shelf_app *out, int max);
unsigned shelf_serial(const char *text);
int shelf_unpacked(const char *listing, unsigned cap, unsigned *total);
int shelf_listed(const char *list, unsigned n, const char *path);

/* Whether id is a special[] app's, which a remove never deletes whole. Here, not in shelf_rules.c,
 * so netupdate.c's remove keeps it inlined. */
static inline int special_id(const char *id) {
    for (unsigned k = 0; k < sizeof special / sizeof *special; ++k)
        if (!strcmp(special[k].id, id)) return 1;
    return 0;
}

/* Whether the firmware carries app id as its own alone: the caller's (addon.c's in the payload).
 * shelf_sources skips such an app. */
int addon_builtin(const char *id);

#endif
