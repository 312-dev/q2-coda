#!/usr/bin/env python3
"""Render today's payload pages (the patched stock firmware's UI) to PNGs on a pooled emulator, headless.

    tools/mac/q2env python3 tools/ci/page_shot.py BUILD OUTDIR [--page NAME ...] [--light 0|1]

Leases a pool copy (emu_pool.py, never slot 2) under the name smoke-PID (smoke.lease's), writes the theme into its config.ini,
boots BUILD, walks to each page in turn by the rows' places (the smoke test's driver, tools/ci/smoke.py), saves the screen
as OUTDIR/NAME.png (375x320, the panel's size) and returns the lease whatever happens. The emulator runs
only inside q2env on the Mac (docs/building.md#building-on-macos), so this is one command, not a session.

A fixture is the emulator's state when the picture is taken: the pool's card (~/.cache/q2-emu-pool/card) and
settings (~/.cache/q2-emu-pool/data, a clean config.ini) at each lease, plus what this adds to config.ini
(--light: [IPOD] LIGHT, 0 dark or 1 light, at any hour, with THEME=3 so OLED's first-boot preset leaves it; unset it is Auto, light 7:00 to 19:00 by the clock). The EQ pages show
the defaults: EQ off, flat. The config.ini written is put back after. card-app also puts a stand-in app on the
copy's card (tools/ci/spot_standin.c, built for the Q2 here) and shows today's page of it over its menu's reply; it
starts from Home, so asked for alone it walks no page before it. storage (Settings > General > Storage) and downloads
(its Downloads) put a stand-in storage app's manifest and storage.tsv on the card the same way; storage starts from
Home too, and a walk starts at the last such page at or before the first one asked (walk).

Pictures show Shanling's UI: keep them out of the repository (~/.cache/q2-xfer/pages-ref/ holds the references).
docs/ui-rewrite.md#rendering-a-payload-page.
"""
import argparse
import os
import pathlib
import re
import resource
import signal
import subprocess
import sys
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import emu_pool  # noqa: E402
import smoke  # noqa: E402

AVOID = smoke.AVOID


def to_eq(e):
    """Home > Settings > Playback > EQ, Simple's tab (it opens on Low)."""
    e.row(smoke.HOME_FROM_END['settings'], from_end=True)
    e.do('key', 'centre')
    e.settle(smoke.HOME_LIST)
    label, n, page = next(s for s in smoke.SETTINGS if s[0] == 'Playback')
    e.row(n)
    e.do('key', 'centre')
    e.expect(page, 'Settings > Playback')
    e.row(0)  # EQ is Playback's first row
    e.do('key', 'centre')
    e.settle(most_s=3)


def eq_advanced(e):
    """From Simple's Low stop: up past Enabled, Presets, Reset (3 stops) and Low's own to the tabs, then one on."""
    e.do('wheel', -4)
    e.do('wheel', 1)


def to_games(e):
    """Home > Games, the chooser (patch/games.c games_open). Home's rows differ by build and by what is queued (a
    Playing row, a card's rows), so each is tried from the top in turn, left with Return, until Games opens. The walk
    before it leaves Settings' list open, which is Home's own second list in Home's window: a Return takes it back to
    the main list (or, already there, opens Now Playing, which the next home() leaves)."""
    e.home()
    e.do('key', 'return')
    for n in range(10):
        e.home()
        e.row(n)
        e.do('key', 'centre')
        time.sleep(1)
        print(f'games: row {n} opens {smoke.top(e.stack())}', flush=True)
        if smoke.top(e.stack()) == 'games_page':
            break
    e.expect('games_page', 'Home > Games')


def evening_puzzle(e):
    """Games' third row, the Evening Puzzle (patch/engine.c eng_games[]): its levels, as a fresh game opens."""
    e.row(2)
    e.do('key', 'centre')
    e.settle(most_s=3)


def evening_puzzle_menu(e):
    """Return in the game: Games' Paused menu over it, Continue lit, the status row shown."""
    e.do('key', 'return')
    e.settle(most_s=2)


# card-app's stand-in app (tools/ci/spot_standin.c) and the reply its menu answers: test/ui.py card_app's rows, a
# list with a second line, a plain list, an action with one, an info row, so today's row kinds and heights show
CARD_APP = 'cardtest'
CARD_MENU = ('Q2SPOT/1\n@\tok\t\t\nlist\tplaylists\tPlaylists\t12 lists\t\t\nlist\talbums\tAlbums\t\t\t\n'
             'action\tspeaker\tKitchen\tConnected\tspk:3\t\ninfo\t\tVersion\t1.2.0\t\t\nlist\tartists\tArtists\t\t\t\n')


def card_app_files(card):
    """The stand-in app on the copy's card (its state/mmc): built for the Q2 from tools/ci/spot_standin.c with the
    project's toolchain, a manifest naming it Card Test, a run script and its menu's reply."""
    sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent))
    import player  # noqa: E402
    d = card/f'.{CARD_APP}'
    (d/'r').mkdir(parents=True, exist_ok=True)
    subprocess.run([f'{player.toolchain()}/{player.TRIPLE}-gcc', *player.ARCH, '-static', '-O2', '-o', d/f'q2-{CARD_APP}',
                    pathlib.Path(__file__).resolve().parent/'spot_standin.c'], check=True)
    (d/'q2app').write_text('name=Card Test\n')
    (d/'run').write_text(f'#!/bin/sh\n/mnt/mmc/.{CARD_APP}/q2-{CARD_APP} >/dev/null 2>&1 &\n')
    (d/'r/menu').write_text(CARD_MENU)


def to_card_app(e):
    """Home > Settings > Streaming (its fifth row, tools/ipod.py HOME_SETS) > Card Test: the card apps sort by name
    among Streaming's rows, so each row from the third is tried until the card app's page opens (addon_page,
    patch/addon.c), its first answer the stand-in's menu."""
    e.home()
    e.row(smoke.HOME_FROM_END['settings'], from_end=True)
    e.do('key', 'centre')
    e.settle(smoke.HOME_LIST)
    e.row(4)
    e.do('key', 'centre')
    e.expect('stream_page', 'Settings > Streaming')
    for n in range(2, 9):
        e.row(n)
        e.do('key', 'centre')
        time.sleep(2)
        if smoke.top(e.stack()) == 'addon_page':
            break
        e.do('key', 'return')
        e.expect('stream_page', 'back to Streaming')
    e.expect('addon_page', 'Streaming > Card Test')
    e.settle(most_s=3)


# storage's stand-in app: a manifest saying storage=1 (patch/storage.c st_app) and its storage.tsv
# (docs/internals.md#storage): 12.3 GB downloaded under a 16 GB limit, 2.1 GB of Stream Cache, and three items, one
# picked with a page, one the app keeps with none, one picked with a page. The card's own size and room are the host
# folder's under the emulator (a statfs of state/mmc), so q2ui's side takes them from the picture.
STORE_APP = 'storetest'
STORE_TSV = ('#Q2STORE/1\tlimit=16000\tdownloads=12300000000\tcache=2100000000\n'
             'i\tpick\tal-1\t3221225472\talbum\tal-1\tBlue Train\n'
             'i\tauto\tpl-2\t1073741824\t\t\tDaily Mix\n'
             'i\tpick\tar-3\t524288000\tartist\tar-3\tMiles Davis\n')


def storage_files(card):
    """The storage stand-in on the copy's card (its state/mmc): .storetest with its q2app and storage.tsv."""
    d = card/f'.{STORE_APP}'
    d.mkdir(parents=True, exist_ok=True)
    (d/'q2app').write_text('name=Store Test\nstorage=1\n')
    (d/'storage.tsv').write_text(STORE_TSV)


def to_storage(e):
    """Home > Settings > General (its row, smoke.SETTINGS) > Storage: General's rows differ by build (Software Update's
    row comes and goes), so each is tried from the top until Storage's window opens (patch/storage.c storage_open)."""
    e.home()
    e.row(smoke.HOME_FROM_END['settings'], from_end=True)
    e.do('key', 'centre')
    e.settle(smoke.HOME_LIST)
    label, n, page = next(s for s in smoke.SETTINGS if s[0] == 'General')
    e.row(n)
    e.do('key', 'centre')
    e.expect(page, 'Settings > General')
    for n in range(8):
        e.row(n)
        e.do('key', 'centre')
        time.sleep(1)
        if smoke.top(e.stack()) == 'storage_page':
            break
        e.do('key', 'return')
        e.expect(page, 'back to General')
    e.expect('storage_page', 'General > Storage')
    e.settle(most_s=3)


def to_downloads(e):
    """Storage's second row, Downloads (patch/storage.c st_open_dl): the Limit row and the stand-in's items."""
    e.row(1)
    e.do('key', 'centre')
    e.expect('downloads_page', 'Storage > Downloads')
    e.settle(most_s=3)


# The pages in the order they are reached, each step from the page before it: the walk goes on from where it is
# (a page is one step on from the last), so asking for a later page takes the earlier ones' steps too, back to the
# last page at or before the first asked that starts from Home (STANDALONE).
PAGES = (('eq-simple', to_eq), ('eq-advanced', eq_advanced), ('games', to_games), ('evening-puzzle', evening_puzzle),
         ('evening-puzzle-menu', evening_puzzle_menu), ('card-app', to_card_app), ('storage', to_storage),
         ('downloads', to_downloads))
STANDALONE = {'card-app', 'storage'}  # pages whose step starts from Home
FILES = {'card-app': card_app_files, 'storage': storage_files}  # what a page's walk puts on the copy's card first


def walk(asked):
    """The pages walked for those asked (all with none): from the last STANDALONE page at or before the first asked,
    up to the last asked."""
    names = [n for n, _ in PAGES]
    if not asked:
        return list(PAGES)
    first, last = min(names.index(p) for p in asked), max(names.index(p) for p in asked)
    start = max((i for i, n in enumerate(names) if n in STANDALONE and i <= first), default=0)
    return list(PAGES[start:last + 1])


def ipod_key(ini, key, value):
    """config.ini's text with [IPOD] key=value (a section is added when there is none)."""
    text, n = re.subn(rf'(?m)^{key}=.*$', f'{key}={value}', ini)
    if n:
        return text
    text, n = re.subn(r'(?m)^\[IPOD\]\s*$', f'[IPOD]\n{key}={value}', ini, count=1)
    return text if n else ini.rstrip('\n') + f'\n[IPOD]\n{key}={value}\n'


def light_config(ini, light):
    """config.ini's text with [IPOD] LIGHT=light and THEME=3 (OLED, patch/nav/theme_titles_paint.c theme_boot). A
    copy with no THEME is a unit an older build left on another theme, so demo's first boot applies OLED's preset,
    which writes LIGHT=0 over any stored value but Auto's 2: LIGHT=1 alone would boot dark."""
    if light is None:
        return ini
    return ipod_key(ipod_key(ini, 'LIGHT', light), 'THEME', 3)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('build', type=pathlib.Path)
    ap.add_argument('outdir', type=pathlib.Path)
    ap.add_argument('--page', action='append', choices=[n for n, _ in PAGES], help='up to the last one named (default: all)')
    ap.add_argument('--light', type=int, choices=(0, 1), help='Light Mode off or on (default: Auto)')
    ap.add_argument('--wait', type=float, default=600, help='seconds to wait for a free emulator (600)')
    args = ap.parse_args(argv)
    if not (args.build/'rootfs.squashfs').exists():
        ap.error(f'{args.build} is not a build (no rootfs.squashfs)')
    args.outdir.mkdir(parents=True, exist_ok=True)
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    os.environ.pop('LD_PRELOAD', None)
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(143))
    saved = {}
    todo = walk(args.page)

    def prepare(k):
        for name, _ in todo:
            if name in FILES:
                FILES[name](emu_pool.copy_dir(k)/'state/mmc')
        ini = emu_pool.copy_dir(k)/'state/data/config.ini'
        if ini.exists():
            saved[k] = ini.read_bytes()
            ini.write_text(light_config(smoke.bluetooth_off(saved[k].decode('utf-8', 'replace')), args.light))

    slot = None
    try:
        slot = smoke.lease(args.build, args.wait, prepare, print)
        e = smoke.Emulator(slot)
        e.boot()
        for name, step in todo:
            step(e)
            e.q2emu('shot', args.outdir/f'{name}.png')
            print(f'{name}: {args.outdir/name}.png', flush=True)
        return 0
    except (smoke.Failed, smoke.Unavailable) as why:
        print(f'page_shot: {why}', file=sys.stderr)
        return 1
    finally:
        if slot is not None:
            emu_pool.put(slot)
            if slot in saved:
                (emu_pool.copy_dir(slot)/'state/data/config.ini').write_bytes(saved[slot])


if __name__ == '__main__':
    sys.exit(main())
