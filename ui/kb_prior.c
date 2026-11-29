/* What is likely to be typed next (docs/ui-rewrite.md#text-entry, "The decoder"): the prior the QWERTY decoder
 * weighs a touch by (ui/kb_decode.c), a probability for each of a to z and the space given the text before the
 * cursor. Run when the text changes, never from a draw, and never for a password or a number, which have none.
 *
 * Search's is the library q2ui has loaded (lib.c): Search matches a text anywhere in a title, an artist's or an
 * album's name, ASCII case aside, so what can follow the text typed is whatever follows it somewhere in those: each
 * place the text occurs counts its next character once. With nothing typed it is the first letters of their words.
 * Text the library holds nowhere has no prior (every key the same). ponytail: where lib.c holds no songs (a system
 * whose library is q2libd's alone) Search types on the touch model alone until Q2LIB/1's `search next TEXT` (its
 * `next c=CHAR n=COUNT` lines) is asked here instead; and the scan below is one pass over every name a change, the
 * library's bytes each time, which that word would also lift.
 *
 * A name's is English: the table tools/kbngram.py makes from a public-domain word list (ui/kb_ngram.inc), the next
 * character given the two before it.
 *
 * The answer is smoothed toward every key the same (FLOOR's share), so nothing is impossible. */
#include <ctype.h>
#include <math.h>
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
static int library(const char *text, int caret, float p[KB_PRIOR_N]) {
    float count[KB_PRIOR_N] = { 0 }, total = 0;
#define NAME(s)                                              \
    do {                                                     \
        const char *name_ = (s);                             \
        if (!name_) break;                                   \
        if (caret) count_after(name_, text, caret, count, &total); \
        else count_starts(name_, count, &total);             \
    } while (0)
    for (int i = 0; i < lib_songs(); ++i) NAME(lib_title(i));
    for (int g = 0; g < lib_groups(LIB_ARTIST); ++g) NAME(lib_group_name(LIB_ARTIST, g));
    for (int g = 0; g < lib_groups(LIB_ALBUM); ++g) NAME(lib_group_name(LIB_ALBUM, g));
#undef NAME
    if (total <= 0) return 0;
    for (int c = 0; c < KB_PRIOR_N; ++c) p[c] = count[c] / total;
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
