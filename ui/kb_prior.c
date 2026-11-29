/* What is likely to be typed next (docs/ui-rewrite.md#text-entry, "The decoder"): the prior the QWERTY decoder
 * weighs a touch by (ui/kb_decode.c), a probability for each of a to z and the space given the text before the
 * cursor. Run when the text changes, never from a draw, and never for a password or a number, which have none.
 *
 * Search's is what can follow the text typed, from one of two places. With the library q2ui has loaded (lib.c):
 * Search matches a text anywhere in a title, an artist's or an album's name, ASCII case aside, so what can follow it
 * is whatever follows it somewhere in those: each place the text occurs counts its next character once. With
 * nothing typed it is the first letters of their words. Where lib.c holds no songs (a system whose library is
 * q2libd's alone) it is Q2LIB/1's `search-next TEXT` (docs/platform/library.md), its `next c=CHAR n=COUNT` lines:
 * each text typed (from its first character on) is asked once, one ask out at a time, off the draw path (the step
 * that sees the text starts it; the answer comes back through the loop and bumps kb_prior_gen, which the keyboard
 * makes its prior again on), and kept in a small cache by text until the library changes (lib_generation). Until it
 * lands, with no answer, an `err`, or with a text that holds nothing, the scan below is the answer, which over no
 * songs is none: every key the same. With nothing typed there is no ask (its answer is every character, not the
 * first letters). Text the library holds nowhere has no prior. ponytail: the scan is one pass over every name a
 * change, the library's bytes each time; the answer lifts that only where q2ui holds no library.
 *
 * A name's is English: the table tools/kbngram.py makes from a public-domain word list (ui/kb_ngram.inc), the next
 * character given the two before it.
 *
 * The answer is smoothed toward every key the same (FLOOR's share), so nothing is impossible. */
#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kb.h"

#define FLOOR 0.10f /* the share of the prior spread evenly over the 27 */

static const unsigned char tri[27 * 27 * 27] = {
#include "kb_ngram.inc"
};

static int slot(int ch) { /* 0 the space and whatever is no letter, 1 to 26 a to z */
    ch = tolower((unsigned char)ch);
    return ch >= 'a' && ch <= 'z' ? ch - 'a' + 1 : 0;
}

static void english(const char *text, int caret, float p[KB_PRIOR_N]) {
    int a = caret > 1 ? slot(text[caret - 2]) : 0, b = caret > 0 ? slot(text[caret - 1]) : 0;
    const unsigned char *row = tri + (a * 27 + b) * 27;
    for (int c = 0; c < 27; ++c) p[c] = exp2f(-(float)row[c] / 16);
}

/* each place `text` (n bytes, ASCII case aside) occurs in s: the character after it counted */
static void count_after(const char *s, const char *text, int n, float count[KB_PRIOR_N], float *total) {
    for (; *s; ++s) {
        int i = 0;
        while (i < n && s[i] && tolower((unsigned char)s[i]) == tolower((unsigned char)text[i])) ++i;
        if (i < n || !s[n]) continue;
        unsigned char next = (unsigned char)s[n];
        if (next < 128 && (isalpha(next) || next == ' ')) count[slot(next)] += 1, *total += 1;
    }
}
/* with nothing typed: each word's first letter */
static void count_starts(const char *s, float count[KB_PRIOR_N], float *total) {
    for (int start = 1; *s; ++s) {
        unsigned char c = (unsigned char)*s;
        if (start && c < 128 && isalpha(c)) count[slot(c)] += 1, *total += 1;
        start = c == ' ';
    }
}
/* what the library q2ui holds says follows text: each character's count and their total; 0 when it says none */
static int scan(const char *text, int caret, float count[KB_PRIOR_N], float *total) {
    memset(count, 0, sizeof(float) * KB_PRIOR_N), *total = 0;
#define NAME(s)                                              \
    do {                                                     \
        const char *name_ = (s);                             \
        if (!name_) break;                                   \
        if (caret) count_after(name_, text, caret, count, total); \
        else count_starts(name_, count, total);              \
    } while (0)
    for (int i = 0; i < lib_songs(); ++i) NAME(lib_title(i));
    for (int g = 0; g < lib_groups(LIB_ARTIST); ++g) NAME(lib_group_name(LIB_ARTIST, g));
    for (int g = 0; g < lib_groups(LIB_ALBUM); ++g) NAME(lib_group_name(LIB_ALBUM, g));
#undef NAME
    return *total > 0;
}

/* ---- Q2LIB/1's search-next: the text's followers asked of q2libd, kept by text ---- */
#define NEXT_CACHE 16
#define NEXT_MS 1500 /* an ask out longer than this is given up on: its text is not asked again, another may be */
enum { NX_FREE, NX_ASKING, NX_DONE, NX_FAILED };
typedef struct {
    char text[ENTRY_MAX + 1];
    int state;
    float count[KB_PRIOR_N], total;
    unsigned used; /* the cache's clock when last looked up: the least recent is the one given up */
} nxt;
static nxt cache[NEXT_CACHE];
static int out = -1; /* the entry being asked, -1 for none */
static unsigned serial, gen, tick, seen_lib;
static uint64_t out_at;

unsigned kb_prior_gen(void) { return gen; }
static void landed(void) { ++gen, ui_wake_ms(1); } /* the keyboard makes its prior again at its next step */

static int hex(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }

/* one `next c=CHAR n=COUNT` line, CHAR percent-encoded: a to z and the space are counted, the rest has no key */
static void take_next(nxt *e, const char *l) {
    const char *c = strstr(l, " c="), *n = strstr(l, " n=");
    if (!c || !n) return;
    int ch = c[3];
    if (ch == '%' && hex(c[4]) >= 0 && hex(c[5]) >= 0) ch = hex(c[4]) * 16 + hex(c[5]);
    int k = ch == ' ' ? 0 : ch >= 'a' && ch <= 'z' ? ch - 'a' + 1 : -1;
    float w = (float)atoi(n + 3);
    if (k >= 0 && w > 0) e->count[k] += w, e->total += w;
}

static int answer(void *ctx, const char *l) {
    if ((unsigned)(uintptr_t)ctx != serial || out < 0) return 1; /* given up on, or the library changed under it: ended unread */
    nxt *e = &cache[out];
    if (l && !strncmp(l, "next ", 5)) return take_next(e, l), 0;
    if (l && !strncmp(l, "cut ", 4)) return 0; /* the answer counts the songs walked: still an answer */
    if (l && strcmp(l, "ok")) e->state = NX_FAILED; /* err something */
    else e->state = l ? NX_DONE : NX_FAILED;       /* a null line: the connection failed before the answer */
    out = -1, landed();
    return 1;
}

/* text's entry in the cache, asked for if it is not there and no ask is out; 0 when this system answers none */
static nxt *next_of(const char *text, int caret) {
    if (caret <= 0 || caret > ENTRY_MAX || lib_songs() > 0 || !lib_has("search-next")) return 0;
    if (lib_generation() != seen_lib) { /* the library changed: what was said of it is stale */
        seen_lib = lib_generation(), ++serial, out = -1;
        memset(cache, 0, sizeof cache), landed();
    }
    if (out >= 0 && mono_us() - out_at > (uint64_t)NEXT_MS * 1000u) cache[out].state = NX_FAILED, ++serial, out = -1;
    nxt *free_ = 0;
    for (int i = 0; i < NEXT_CACHE; ++i) {
        nxt *e = &cache[i];
        if (e->state && (int)strlen(e->text) == caret && !strncmp(e->text, text, (size_t)caret)) return e->used = ++tick, e;
        if (i != out && (!free_ || !e->state || (free_->state && e->used < free_->used))) free_ = e;
    }
    if (out >= 0) return 0; /* one ask at a time: the text is asked when the one out lands (kb_prior_gen) */
    memset(free_, 0, sizeof *free_);
    memcpy(free_->text, text, (size_t)caret);
    free_->used = ++tick;
    char cmd[16 + 3 * ENTRY_MAX + 1], *w = cmd + snprintf(cmd, sizeof cmd, "search-next ");
    for (int i = 0; i < caret; ++i) {
        unsigned char c = (unsigned char)text[i];
        if (isalnum(c) || strchr("-._~", c)) *w++ = (char)c;
        else w += sprintf(w, "%%%02X", c);
    }
    *w = 0;
    free_->state = NX_FAILED; /* until the ask is out: a refused one is not asked again */
    if (lib_ask(cmd, answer, (void *)(uintptr_t)(++serial)) == 0) free_->state = NX_ASKING, out = (int)(free_ - cache), out_at = mono_us();
    return free_;
}

/* what can follow text: its characters' counts and their total, from the answer q2libd gave or else the scan; 0 for none */
static int followers(const char *text, int caret, float count[KB_PRIOR_N], float *total) {
    nxt *e = next_of(text, caret);
    if (e && e->state == NX_DONE && e->total > 0) return memcpy(count, e->count, sizeof e->count), *total = e->total, 1;
    return scan(text, caret, count, total);
}

static int library(const char *text, int caret, float p[KB_PRIOR_N]) {
    float count[KB_PRIOR_N], total;
    if (!followers(text, caret, count, &total)) return 0;
    for (int c = 0; c < KB_PRIOR_N; ++c) p[c] = count[c] / total;
    return 1;
}

int kb_follow(const char *text, int caret, unsigned char can[KB_PRIOR_N]) {
    float count[KB_PRIOR_N], total;
    if (caret <= 0 || !followers(text, caret, count, &total)) return 0; /* nothing typed: every character can */
    for (int c = 0; c < KB_PRIOR_N; ++c) can[c] = count[c] > 0;
    return 1;
}

int kb_prior(int mode, const char *text, int caret, float logp[KB_PRIOR_N]) {
    float p[KB_PRIOR_N];
    if (mode == ENTRY_NAME)
        english(text, caret, p);
    else if (mode != ENTRY_SEARCH || !library(text, caret, p))
        return 0;
    for (int c = 0; c < KB_PRIOR_N; ++c) logp[c] = logf((1 - FLOOR) * p[c] + FLOOR / KB_PRIOR_N);
    return 1;
}
