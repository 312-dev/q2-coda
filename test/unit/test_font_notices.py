"""The games' art and the licences of the fonts it is drawn from (docs/third-party.md#artwork): every font a game's
art file was drawn from has its licence installed beside that file, as its upstream ships it.

The record of which fonts each file is drawn from is DRAWN_FROM, kept here rather than in tools/build.py so the
install list is checked against something it does not define. The exporters that draw the art are in the emulator
project's design folders, not this repository; the Evening Puzzle's masks are drawn by tools/game_art.py, whose
FONTS is checked against the record."""
import hashlib
import pathlib
import sys

import pytest

ROOT = pathlib.Path(__file__).parents[2]
sys.path.insert(0, str(ROOT/'tools'))
import build
import game_art

# The Evening Puzzle's masks are in the payload (patch/game_sudoku_art.inc), not a file of their own: their fonts'
# licences go in GAMES_DATA itself.
PAYLOAD = 'game_sudoku_art.inc'
# Each art file in GAMES_ART, and the payload's masks, with the fonts drawn into it: what each design's exporter
# draws with (balloon-fair/src/export_art.py, solitaire/src/export.py, guess-the-song/src/export.py,
# sky-defense/src/export.py through export_retune.py, sudoku/src/icon.py for its icon; the other icons draw no text)
DRAWN_FROM = {
    'popstall/art.bin': ('Bungee',),
    'solitaire.bin': ('Libre Baskerville', 'Playfair Display'),
    'callerten.bin': ('Bungee', 'Righteous'),
    'embergarden.bin': ('Baloo 2',),
    'icons/sudoku.png': ('Libre Baskerville',),
    **{f'icons/{n}.png': () for n in ('popstall', 'solitaire', 'callerten', 'embergarden')},
    PAYLOAD: ('Patrick Hand', 'Libre Baskerville', 'Playfair Display', 'Special Elite'),
}
# Each font's file as the designs name it, and the SHA-256 of its licence file exactly as its upstream ships it (the
# URL and commit of each are in docs/third-party.md#artwork)
FONTS = {
    'Baloo 2': ('Baloo2.ttf', 'ad09b05dc8bc678c9daf7c4c5f7ef1f55e5726127f4330b2e98e40b9dffcb860'),
    'Bungee': ('Bungee-Regular.ttf', 'ff43f39d2143afa2ef0a7009629d25f62de23f0614ecdaea6dd07f6c58c5d2b1'),
    'Libre Baskerville': ('LibreBaskerville.ttf', '3624eddd4c8f8a908130a417ae7cd089c9da69899c4e0ca1a5217d0a6fae16fd'),
    'Patrick Hand': ('PatrickHand-Regular.ttf', '377f4f9c19e935228552478eb68cc2ed82910988a60ba60e2ac73b09f32d02d1'),
    'Playfair Display': ('PlayfairDisplay.ttf', '566be814f8e96e93dfa16101331557eb6b5467e9e03f627c0910fe93ca12300e'),
    'Righteous': ('Righteous-Regular.ttf', '1c5bc055869d5e9151ec7774082727db720ec4293c65be67f91a4bdcaeb02998'),
    'Special Elite': ('SpecialElite-Regular.ttf', 'cfc7749b96f63bd31c3c42b5c471bf756814053e847c10f3eb003417bc523d30'),
}


def folder(name):
    """The folder under GAMES_DATA that name is in ('' for GAMES_DATA itself, and for the payload's masks)."""
    return name.rpartition('/')[0] if name != PAYLOAD else ''


def installed(art=build.GAMES_ART):
    """Each folder under GAMES_DATA and the SHA-256s of the files the firmware installs in it."""
    got = {}
    for name, src in art.items():
        got.setdefault(folder(name), set()).add(hashlib.sha256((ROOT/'assets'/src).read_bytes()).hexdigest())
    return got


def missing(art=build.GAMES_ART):
    """Each (art file, font) whose licence is not installed beside the file."""
    have = installed(art)
    return [(name, font) for name, fonts in DRAWN_FROM.items() for font in fonts
            if FONTS[font][1] not in have.get(folder(name), set())]


def test_every_art_file_the_firmware_installs_says_what_it_is_drawn_from():
    art = {n for n in build.GAMES_ART if n.endswith(('.bin', '.png'))}
    assert art == DRAWN_FROM.keys() - {PAYLOAD}


def test_the_record_of_the_payloads_masks_is_the_fonts_game_art_draws_them_from():
    assert sorted(FONTS[f][0] for f in DRAWN_FROM[PAYLOAD]) == sorted(f for f, _ in game_art.FONTS.values())


def test_each_fonts_licence_is_installed_beside_every_art_file_drawn_from_it():
    assert missing() == []


def test_an_install_list_without_one_licence_is_caught():
    for name in [n for n in build.GAMES_ART if n.endswith('.txt')]:
        art = {n: s for n, s in build.GAMES_ART.items() if n != name}
        assert missing(art), f'{name} is installed but nothing needs it'


@pytest.mark.parametrize('font', sorted(FONTS))
def test_each_licence_is_its_upstreams_file_byte_for_byte(font):
    files = [p for p in (ROOT/'assets/fonts').iterdir() if hashlib.sha256(p.read_bytes()).hexdigest() == FONTS[font][1]]
    assert len(files) == 1, f'no copy of {font}\'s licence in assets/fonts'
