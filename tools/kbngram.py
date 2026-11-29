#!/usr/bin/env python3
"""The keyboard's English prior (ui/kb_ngram.inc, docs/ui-rewrite.md#text-entry): how likely each of a to z and the
space is after the two characters before it, counted from a word list and written as a C table q2ui's QWERTY decoder
reads (ui/kb_prior.c) when a name is typed.

    python3 tools/kbngram.py [WORDS] [--out ui/kb_ngram.inc]

WORDS is a file of one word a line; the default is /usr/share/dict/web2, Webster's Second International (1934), whose
copyright has lapsed (its README, shipped by the BSDs and macOS: "The 1934 copyright has lapsed, according to the
supplier"), so the table made from it may be distributed (docs/third-party.md). Nothing is fetched, here or on the
Q2: the table is a file in the tree, made again only when this script is run.

A word list has no frequencies, so each word counts 1 / len(word)^2: short words are the common ones in running
text, and without the weight the table would be the morphology of the dictionary's long rare words. A word is
counted as " word ", lower case; one holding anything but a to z is left out.

The table: 27 * 27 * 27 bytes, the index (a * 27 + b) * 27 + c with 0 the space (a word's edge, and whatever is not
a letter) and 1 to 26 a to z; a byte is round(-16 * log2(p(c | a b))), 255 at most, so p is 2^(-byte / 16). Counts
are smoothed toward the two-character and then the one-character counts (interpolated, the weights below), so no
character is impossible after any two.
"""
import argparse
import hashlib
import math
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
DEFAULT_WORDS = pathlib.Path('/usr/share/dict/web2')
N = 27
L3, L2, L1, L0 = 0.70, 0.22, 0.07, 0.01  # the trigram's, bigram's and unigram's shares, and the uniform floor's


def index(ch):
    return ord(ch) - 96 if 'a' <= ch <= 'z' else 0


def words(lines):
    """The usable words of a list, lower case: letters a to z alone, two or more."""
    for line in lines:
        w = line.strip().lower()
        if len(w) >= 2 and all('a' <= c <= 'z' for c in w):
            yield w


def counts(word_list):
    c3 = [0.0] * (N * N * N)
    c2 = [0.0] * (N * N)
    c1 = [0.0] * N
    for w in word_list:
        weight = 1.0 / (len(w) * len(w))
        s = [0] + [index(c) for c in w] + [0]
        a, b = 0, 0  # before a word: the space, and before that the space
        for c in s[1:]:
            c3[(a * N + b) * N + c] += weight
            c2[b * N + c] += weight
            c1[c] += weight
            a, b = b, c
    return c3, c2, c1


def table(word_list):
    """The 27^3 bytes: -16 log2 of the smoothed p(c | a b)."""
    c3, c2, c1 = counts(word_list)
    t1 = sum(c1) or 1.0
    out = bytearray(N * N * N)
    for a in range(N):
        for b in range(N):
            t3 = sum(c3[(a * N + b) * N:(a * N + b) * N + N])
            t2 = sum(c2[b * N:b * N + N])
            for c in range(N):
                p = L0 / N + L1 * c1[c] / t1
                p += (L2 * c2[b * N + c] / t2) if t2 else L2 * c1[c] / t1
                p += (L3 * c3[(a * N + b) * N + c] / t3) if t3 else (L3 * c2[b * N + c] / t2 if t2 else L3 * c1[c] / t1)
                out[(a * N + b) * N + c] = min(255, round(-16 * math.log2(p)))
    return bytes(out)


def text(tab, source, digest, n_words):
    lines = ['/* Made by tools/kbngram.py; do not edit. The English prior of q2ui\'s QWERTY decoder (ui/kb_prior.c):',
             ' * byte [(a * 27 + b) * 27 + c] is round(-16 * log2(p(c | a b))), 0 the space and 1 to 26 a to z.',
             f' * From {n_words} words of {source} (SHA-256 {digest[:16]}...), public domain',
             ' * (docs/third-party.md). */']
    for i in range(0, len(tab), 27):
        lines.append(','.join(str(b) for b in tab[i:i + 27]) + ',')
    return '\n'.join(lines) + '\n'


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('words', nargs='?', default=str(DEFAULT_WORDS))
    ap.add_argument('--out', default=str(ROOT/'ui/kb_ngram.inc'))
    ap.add_argument('--name', default='', help="the list's name in the table's comment (its file name when empty)")
    args = ap.parse_args(argv)
    data = pathlib.Path(args.words).read_bytes()
    listed = list(words(data.decode('utf-8', 'replace').splitlines()))
    if len(listed) < 1000:
        print(f'kbngram: {args.words} has {len(listed)} usable words, too few for a table', file=sys.stderr)
        return 1
    name = args.name or pathlib.Path(args.words).name
    pathlib.Path(args.out).write_text(text(table(listed), name, hashlib.sha256(data).hexdigest(), len(listed)))
    return 0


if __name__ == '__main__':  # pragma: no cover
    sys.exit(main())
