#!/usr/bin/env python3
"""Render today's payload pages (the patched stock firmware's UI) to PNGs on a pooled emulator, headless.

    tools/mac/q2env python3 tools/ci/page_shot.py BUILD OUTDIR [--page NAME ...] [--light 0|1]

Leases a pool copy (emu_pool.py, never slot 2) under the name smoke-PID (smoke.lease's), writes the theme into its config.ini,
boots BUILD, walks to each page in turn by the rows' places (the smoke test's driver, tools/ci/smoke.py), saves the screen
as OUTDIR/NAME.png (375x320, the panel's size) and returns the lease whatever happens. The emulator runs
only inside q2env on the Mac (docs/building.md#building-on-macos), so this is one command, not a session.

A fixture is the emulator's state when the picture is taken: the pool's card (~/.cache/q2-emu-pool/card) and
settings (~/.cache/q2-emu-pool/data, a clean config.ini) at each lease, plus what this adds to config.ini
(--light: [IPOD] LIGHT, 0 dark or 1 light; unset it is Auto, light 7:00 to 19:00 by the clock). The EQ pages show
the defaults: EQ off, flat. The config.ini written is put back after.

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


# The pages in the order they are reached, each step from the page before it: the walk goes on from where it is
# (a page is one step on from the last), so asking for a later page takes the earlier ones' steps too.
PAGES = (('eq-simple', to_eq), ('eq-advanced', eq_advanced), ('games', to_games), ('evening-puzzle', evening_puzzle),
         ('evening-puzzle-menu', evening_puzzle_menu))


def light_config(ini, light):
    """config.ini's text with [IPOD] LIGHT=light (a section is added when there is none)."""
    if light is None:
        return ini
    text, n = re.subn(r'(?m)^LIGHT=.*$', f'LIGHT={light}', ini)
    if n:
        return text
    text, n = re.subn(r'(?m)^\[IPOD\]\s*$', f'[IPOD]\nLIGHT={light}', ini, count=1)
    return text if n else ini.rstrip('\n') + f'\n[IPOD]\nLIGHT={light}\n'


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

    def prepare(k):
        ini = emu_pool.copy_dir(k)/'state/data/config.ini'
        if ini.exists():
            saved[k] = ini.read_bytes()
            ini.write_text(light_config(smoke.bluetooth_off(saved[k].decode('utf-8', 'replace')), args.light))

    slot = None
    try:
        slot = smoke.lease(args.build, args.wait, prepare, print)
        e = smoke.Emulator(slot)
        e.boot()
        names = [n for n, _ in PAGES]
        last = max(names.index(p) for p in args.page) if args.page else len(names) - 1
        for name, step in PAGES[:last + 1]:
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
