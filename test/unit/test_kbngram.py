"""tools/kbngram.py: the QWERTY decoder's English table (ui/kb_ngram.inc) is made from a word list as its docstring
says, and the table in the tree is the one the script makes from the list it names."""
import hashlib
import math
import pathlib
import re
import sys

import pytest

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import kbngram  # noqa: E402


def p(tab, a, b, c):
    return 2 ** (-tab[(kbngram.index(a) * 27 + kbngram.index(b)) * 27 + kbngram.index(c)] / 16)


def test_words_are_lower_case_letters_alone():
    assert list(kbngram.words(['Queen\n', "don't", 'a', 'x-ray', '  quiet  ', 'Zoë'])) == ['queen', 'quiet']


def test_table_follows_the_list():
    tab = kbngram.table(['queen', 'quiet', 'quit', 'quote', 'the', 'then', 'them', 'that'] * 3)
    assert len(tab) == 27 ** 3
    assert p(tab, ' ', 'q', 'u') > 0.8  # after a word's first q, u
    assert p(tab, 't', 'h', 'e') > p(tab, 't', 'h', 'a') > p(tab, 't', 'h', 'z')
    # nothing is impossible: every character has its floor after any two
    assert max(tab) < 255 and p(tab, 'z', 'z', 'z') >= kbngram.L0 / 27 * 0.9
    # each row is a distribution, to the rounding of a byte a character
    for a in ' qt':
        for b in ' uh':
            assert math.isclose(sum(p(tab, a, b, c) for c in ' abcdefghijklmnopqrstuvwxyz'), 1, abs_tol=0.06)


def test_short_words_weigh_more():
    tab = kbngram.table(['ab'] + ['abcdefgh'])
    assert p(tab, ' ', 'a', 'b') > 0.9 and p(tab, 'a', 'b', ' ') > p(tab, 'a', 'b', 'c')  # "ab " from the short word outweighs "abc"


def test_too_few_words_is_refused(tmp_path, capsys):
    (tmp_path / 'w').write_text('one\ntwo\n')
    assert kbngram.main([str(tmp_path / 'w'), '--out', str(tmp_path / 'o')]) == 1
    assert 'too few' in capsys.readouterr().err and not (tmp_path / 'o').exists()


def test_the_tree_s_table_is_the_script_s():
    """ui/kb_ngram.inc is 27^3 bytes, and where this machine has the list its comment names (by SHA-256), the bytes
    the script makes from it."""
    text = (ROOT / 'ui/kb_ngram.inc').read_text()
    rows = [line for line in text.splitlines() if line[:1].isdigit()]
    tab = bytes(int(v) for line in rows for v in line.rstrip(',').split(','))
    assert len(tab) == 27 ** 3
    named = re.search(r'SHA-256 ([0-9a-f]{16})', text)
    assert named
    digest = named.group(1)
    if not kbngram.DEFAULT_WORDS.exists():
        pytest.skip(f'no {kbngram.DEFAULT_WORDS} here')
    data = kbngram.DEFAULT_WORDS.read_bytes()
    if hashlib.sha256(data).hexdigest()[:16] != digest:
        pytest.skip('this machine has another edition of the list')
    assert kbngram.table(list(kbngram.words(data.decode('utf-8', 'replace').splitlines()))) == tab
