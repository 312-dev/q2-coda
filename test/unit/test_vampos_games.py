"""The engine games' art and icons in VampOS's image (os/package/vamp-assets): each file the games open
(patch/game_*.c's art paths, and patch/peq.h GAMES_ICONS/SLUG.png for each game in patch/engine.c's eng_games[]),
installed from the repository's own assets/ as tools/build.py GAMES_ART installs it into today's Vamp, in a folder
tools/vampos.py exports from git, and none of them a file of Shanling's: no source outside assets/, and no bytes
os/vendor/V1.36.tsv names (the SHA-256 of each stock file the image's /vendor takes). Q2_VAMP_ASSETS_MK and
Q2_VENDOR_TSV point the checks at copies, for a broken one."""
import hashlib
import os
import pathlib
import re

import build
import vampos

ROOT = pathlib.Path(__file__).resolve().parents[2]
MK = pathlib.Path(os.environ.get('Q2_VAMP_ASSETS_MK') or ROOT/'os/package/vamp-assets/vamp-assets.mk')
VENDOR = pathlib.Path(os.environ.get('Q2_VENDOR_TSV') or ROOT/'os/vendor/V1.36.tsv')
INSTALL = re.compile(r'^\t\$\(INSTALL\) -D -m (\d+) (\S+) \$\(TARGET_DIR\)(\S+)$')


def installs():
    """{image path: source as the recipe names it, mode} of each file the recipe installs"""
    text = MK.read_text()
    games = re.search(r'^VAMP_ASSETS_GAMES = (\S+)$', text, re.M)
    got = {}
    for line in text.splitlines():
        m = INSTALL.match(line)
        if m:
            dest = m.group(3).replace('$(VAMP_ASSETS_GAMES)', games.group(1) if games else '$(VAMP_ASSETS_GAMES)')
            got[dest.lstrip('/')] = (m.group(2), m.group(1))
    return got


def game_files():
    """{image path: its source under assets/} the payload installs (GAMES_ART), each a file of GAMES_DATA"""
    return {f'{build.GAMES_DATA}/{n}': f'assets/{src}' for n, src in build.GAMES_ART.items()}


def opened():
    """the image paths the games' code opens: each game's art and each registered game's row icon"""
    paths = set()
    for f in sorted((ROOT/'patch').glob('game_*.c')):
        paths |= {p.lstrip('/') for p in re.findall(r'"(/usr/share/q2games/[^"]+)"', f.read_text())}
    icons = re.search(r'#define GAMES_ICONS "/([^"]+)"', (ROOT/'patch/peq.h').read_text()).group(1)
    registry = re.search(r'eng_games\[\] = \{(.*?)#if', (ROOT/'patch/engine.c').read_text(), re.S).group(1)
    for name in re.findall(r'&eng_(\w+)', registry):
        source = next(f for f in (ROOT/'patch').glob('*.c') if f'const struct eng_game eng_{name} =' in f.read_text())
        init = re.search(rf'const struct eng_game eng_{name} = \{{(.*?)\}};', source.read_text(), re.S).group(1)
        slug = re.findall(r'"([^"]*)"', init)[1]  # its second string
        paths.add(f'{icons}/{slug}.png')
    return paths


def test_every_file_a_game_opens_is_packaged_as_today_s_vamp_packages_it():
    want = game_files()
    assert opened() <= set(want), f'opened but not in GAMES_ART: {sorted(opened() - set(want))}'
    got = {p: v for p, v in installs().items() if p.startswith(build.GAMES_DATA + '/')}
    assert sorted(set(want) - set(got)) == [], 'missing from the image'
    assert sorted(set(got) - set(want)) == [], 'packaged but not in GAMES_ART'
    for path, src in want.items():
        assert got[path] == (f'$(@D)/{src}', '0644'), path


def test_each_packaged_game_file_is_the_repository_s_own():
    """from the tree's assets/ as git exports it (vampos.VAMP_PATHS), a plain file there, never one of Shanling's"""
    stock = {line.split('\t')[1] for line in VENDOR.read_text().splitlines() if line and not line.startswith('#')}
    vendor_paths = {line.split('\t')[0] for line in VENDOR.read_text().splitlines() if line and not line.startswith('#')}
    assert not {p for p in vendor_paths if p.startswith(build.GAMES_DATA)}, 'the vendor set takes no game path'
    assets = (ROOT/'assets').resolve()
    for path, (src, _) in installs().items():
        if not path.startswith(build.GAMES_DATA + '/'):
            continue
        assert src.startswith('$(@D)/assets/'), f'{path} from {src}: not the tree\'s assets/'
        rel = src.removeprefix('$(@D)/')
        assert any(rel == p or rel.startswith(p + '/') for p in vampos.VAMP_PATHS), f'{rel}: not exported'
        f = ROOT/rel
        assert f.is_file() and not f.is_symlink() and f.resolve().is_relative_to(assets), rel
        assert f.stat().st_size > 0, rel
        assert hashlib.sha256(f.read_bytes()).hexdigest() not in stock, f'{rel}: the bytes of a stock file'
