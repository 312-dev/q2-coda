#!/usr/bin/env python3
"""q2ui, the menu UI of Vamp's own (ui/, docs/ui-rewrite.md), built for this machine and checked three ways:

    python3 test/ui.py

1. The toolkit's own checks (ui/test_engine.c): springs, smoothed edges, sub-pixel glyphs, dithered ramps, the turn
   to a 6-bit panel, and the rule that a draw changes no state and opens no file, held over every page ui/pages.c
   lists, a list that must hold every page named in ui/*.c.
   With them (the qr group), ui/qr.c's QR codes, module for module the reference encoder's (Project Nayuki's).
2. Scripts (q2ui --script): input on the program's own clock, a frame every 1/60 s whatever this machine's speed, with
   the list's motion traced a line a frame and the canvas saved where the script says. They hold the motion the owner
   asked for: a tick is one row and the list glides there, a tick mid-glide carries on from where the list is, the
   platter is never cut by the pinned row or the foot's fade, and what is on the platter moves with it and further.
3. A live run against a file standing in for the panel and FIFOs standing in for the wheel and the buttons: ticks as
   the wheel's own events, the frame read back from the file, no frame and no wake at rest, Return ends it.

Without the build's inputs (stb_truetype, stb_image and SQLite's header in the third-party cache, the host's SQLite)
it fails with one line naming what is missing, so a run that forgot them cannot pass unseen; with --allow-skip it
prints why it is skipped and passes instead.
"""
import contextlib
import itertools
import json
import math
import os
import pathlib
import random
import re
import shutil
import signal
import socket
import sqlite3
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.parse

ROOT =pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT/'tools'))
sys.path.insert(0, str(ROOT/'ui/tools'))
import fixture  # noqa: E402
import shot  # noqa: E402
import ui  # noqa: E402

ACCENT = (0xb8, 0x14, 0x1c)  # the default accent, Arterial (theme.xml oled-arterial; patch/tokens.h UI_ACCENTS)
BLUE = (0x21, 0x60, 0xd8)  # OLED's other accent, Blue, and Status Blue (the sync ring, Guest Play's phone)
W, H = 375, 320
BAR_H, ROW_H, ROWS = 58, 32, 7
EV_SYN, EV_KEY, EV_ABS, ABS_X, ABS_PRESSURE, BTN_TOUCH, KEY_RETURN, KEY_CENTRE = 0, 1, 3, 0, 0x18, 0x14a, 103, 116
ABS_Y = 1
TICK_UNITS = 28


def event(kind, code, value):
    return struct.pack('llHHi', 0, 0, kind, code, value)  # this machine's struct input_event


def folder(work, n):
    """A folder with a library of n made-up songs, the faces and an empty panel file."""
    d = pathlib.Path(tempfile.mkdtemp(dir=work))
    fixture.make(n, d/'library.db')
    (d/'fonts').mkdir()
    # Links and a sparse panel file: the suite makes a few hundred folders on the gate's shared /tmp (tools/ci/gate.py
    # TMP), and copies took 1.8 MB each before q2ui drew a pixel.
    (d/'fonts/inter.ttf').symlink_to(ROOT/'assets/fonts/Inter-Regular.ttf')
    (d/'fonts/inter-medium.ttf').symlink_to(ROOT/'assets/fonts/Inter-Medium.ttf')
    with open(d/'fb', 'wb') as f:
        f.truncate(320 * 375 * 2 * 4)
    (d/'config.ini').write_text('[IPOD]\nLIGHT=0\n')  # dark, as these checks were written for (Light Mode is Auto unset)
    return d


# The time every run is given unless a script says its own (--clock-at, a later option wins): 22:00 local, in Light
# Mode's Auto dark hours (ui/config.c config_light_now). A run given none reads the wall clock, and a config.ini with
# no LIGHT key (Auto) draws the theme of the hour the suite runs at; folder()'s LIGHT=0 is the other half of this.
DARK_AT = int(time.mktime((2023, 11, 14, 22, 0, 0, 0, 0, -1)))


def base_args(binary, d):
    # Songs first, as these checks were written for it (a later --page wins); Home is the program's own first page
    # 8 bits to the panel file, so its pixels are the canvas's own: the Q2's default dithers them to 6
    # The letter strip for a text entry's keyboard, as these checks were written for (a later --keyboard wins)
    return [str(binary), '--page', 'songs', '--keyboard', 'strip', '--panel-bits', '8', '--db', d/'library.db', '--catalogue', '', '--fb', d/'fb', '--fonts', d/'fonts', '--icons', d,
            '--stats', d/'stats.json', '--state', d/'state', '--cmdq', d/'cmdq', '--playlist', d/'list', '--backlight', d/'backlight',
            '--now', d/'now', '--cover', d/'cover.jpg', '--ask', d/'ask', '--power', d/'power', '--wifi', d/'wifi',
            '--wireless', d/'wireless', '--told', d/'told', '--networks', d/'networks', '--bt-devices', d/'bt', '--car', d/'car', '--config', d/'config.ini',
            '--library-order', d/'library-order', '--durations', d/'durations', '--home-order', d/'home-order',
            '--notices', d/'ui.sock', '--apps', d/'apps', '--app-card', d,
            '--clock-at', str(DARK_AT),
            '--living', '0']  # the plain platter, which the checks read; living() turns the cells on (a later option wins)


class Picture:
    """A canvas a script saved (a binary PPM)."""

    def __init__(self, path):
        data = pathlib.Path(path).read_bytes()
        head = data.split(b'\n', 3)
        assert head[0] == b'P6' and head[1] == b'%d %d' % (W, H), head[:3]
        self.rgb = head[3]

    def at(self, x, y):
        return tuple(self.rgb[(y * W + x) * 3:(y * W + x) * 3 + 3])

    def platter(self, x, y):
        """Whether (x, y) is the platter's accent (Arterial red), whatever its gleam."""
        r, g, b = self.at(x, y)
        return r > 140 and r - g > 60 and r - b > 60

    def ink_y(self, x0, x1, y0, y1):
        """The middle row, by weight, of the white ink (text on the platter) in a box, and its weight."""
        total = moment = 0
        for y in range(y0, y1):
            for x in range(x0, x1):
                r, g, b = self.at(x, y)
                w = max(0, min(r, g) - 150)  # white text is bright in red and green, the platter and its gleam are not
                total += w
                moment += w * (y + 0.5)
        return (moment / total if total else 0), total

    def platter_y(self, x0, x1, y0, y1):
        """The middle row of the platter's accent in a box."""
        rows = [y + 0.5 for y in range(y0, y1) for x in range(x0, x1) if self.platter(x, y)]
        return sum(rows) / len(rows) if rows else 0


# demo's file for what plays (patch/coda_rc_shim.c cr_now): state is 0 stopped, 1 playing, 2 paused (now_source.c now_status)
NOW = 'seq=3\nstate=1\npos=14000\nlen=180\nid=5\nvolume=40\nsource=library\ntitle=A Made-Up Song\nartist=Its Artist\nalbum=Its Album\n'


def trace_value(v):
    """A trace field's value: a number, or as written when it is text (a device page's head=, percent-encoded)"""
    try:
        return float(v)
    except ValueError:
        return v


def script(binary, work, n, lines, *options, now=None, code=0, queue=False, ctl=False, clicks=False, before=None):
    """q2ui run over a script; the trace (a dict a frame), the pictures it saved by name, and the stats. now is what
    plays (the text of demo's file for it), code the exit code expected (None: any), and with queue the player's queue is a FIFO
    whose lines come back as a fourth value with the list file's ids. With ctl, q2ui is also given the write end of
    a pipe as demo gives it one for settings (patch/q2ui_gate.c, --ctl FD), and the lines it wrote come back fifth: its
    settings, or with clicks its key clicks ("click 0|1") alone. before(d), given, runs first (a stand-in service). A
    line `btrow LABEL` becomes the ticks to that row of the Bluetooth page (bt_row)."""
    d = folder(work, n)
    if before:
        before(d)
    if now:
        (d/'now').write_text(now)
    fifo = None
    if queue:
        os.mkfifo(d/'cmdq')
        fifo = os.open(d/'cmdq', os.O_RDWR | os.O_NONBLOCK)
    lines = [x for line in lines for x in (bt_row(binary, work, line[6:]) if line.startswith('btrow ') else [line])]
    text = '\n'.join(lines).replace('@', str(d) + '/') + '\n'
    options = [o.replace('@', str(d) + '/', 1) if isinstance(o, str) and o.startswith('@') else o for o in options]
    (d/'script').write_text(text)
    pipe = os.pipe() if ctl else None
    given = ['--ctl', str(pipe[1])] if pipe else []
    try:
        done = subprocess.run(base_args(binary, d) + ['--script', d/'script', '--trace', d/'trace', '--clock', '12:00', *given,
                                                      *options], timeout=120, pass_fds=pipe[1:] if pipe else ())
    finally:
        if pipe:
            os.close(pipe[1])
    settings = os.read(pipe[0], 4096).decode().splitlines() if pipe else []
    settings = [s for s in settings if clicks is None or s.startswith('click ') == clicks]  # clicks None: every line
    if pipe:
        os.close(pipe[0])
    if code is not None and done.returncode != code:
        raise RuntimeError(f'q2ui --script exited {done.returncode}, not {code}')
    trace = []
    for line in (d/'trace').read_text().splitlines():
        if 'sel=' not in line:
            continue
        row = dict(part.split('=') for part in line.split())
        trace.append({k: trace_value(v) for k, v in row.items()})
    pictures = {p.stem: Picture(p) for p in d.glob('*.ppm')}
    stats = json.loads((d/'stats.json').read_text()) if (d/'stats.json').exists() else {}
    if fifo is None:
        return trace, pictures, stats
    try:
        sent = os.read(fifo, 4096).decode().splitlines()
    except BlockingIOError:
        sent = []
    os.close(fifo)
    ids = (d/'list').read_text().split() if (d/'list').exists() else []
    if ctl:
        return trace, pictures, stats, (sent, ids, d), settings
    return trace, pictures, stats, (sent, ids, d)


class Run:
    """One live q2ui over a library of n songs, with its panel file, inputs and stats in a folder of its own."""

    def __init__(self, binary, work, n, *options, at=None, fds=(), stats=True, env=None, finger=True):
        self.dir = at or folder(work, n)
        if not at:
            (self.dir/'input').mkdir()
            for k in (1, 2, 3):
                os.mkfifo(self.dir/'input'/f'event{k}')
            os.mkfifo(self.dir/'cmdq')
        self.queue = os.open(self.dir/'cmdq', os.O_RDWR | os.O_NONBLOCK)  # demo's end of the player's queue
        args = base_args(binary, self.dir)
        self.stats_file = self.dir/'stats.json' if stats else pathlib.Path('/tmp/q2ui-stats.json')
        if not stats:  # q2ui's own stats file, where it puts it with no --stats
            k = args.index('--stats')
            del args[k:k + 2]
        self.proc = subprocess.Popen(args + ['--input', self.dir/'input', *options], pass_fds=fds, env=env)
        self.wheel = open(self.dir/'input/event3', 'wb', buffering=0)
        self.keys = open(self.dir/'input/event1', 'wb', buffering=0)
        self.touch = open(self.dir/'input/event2', 'wb', buffering=0)
        self.x = 100
        time.sleep(0.4)  # q2ui drops what was pressed before it had the screen: the finger comes down once it runs
        if finger:  # without it the wheel is as q2ui found it (abs_seeded)
            self.wheel.write(event(EV_ABS, ABS_X, self.x) + event(EV_ABS, ABS_PRESSURE, 1) + event(EV_KEY, BTN_TOUCH, 1) +
                             event(EV_SYN, 0, 0))
            time.sleep(0.1)

    def ticks(self, n, gap=0.16):
        """n ticks down (up when negative), far enough apart that none accelerates (patch/wheel_accel.h WA_RUN_MS)."""
        for _ in range(abs(n)):
            self.x = (self.x - (TICK_UNITS if n > 0 else -TICK_UNITS) - 1) % 200 + 1
            self.wheel.write(event(EV_ABS, ABS_X, self.x) + event(EV_SYN, 0, 0))
            time.sleep(gap)

    def stats(self):
        return json.loads(self.stats_file.read_text())

    def wakes(self):
        """How often the program has been woken from a wait (its voluntary context switches)."""
        for line in pathlib.Path(f'/proc/{self.proc.pid}/status').read_text().splitlines():
            if line.startswith('voluntary_ctxt_switches'):
                return int(line.split()[1])
        raise RuntimeError('no voluntary_ctxt_switches')

    def rest(self):
        """Wait out the motion (the indicator's second) and read the stats q2ui writes once it rests: the second and a
        half, then, on a machine busy enough that q2ui is not done by then, until its stats say it rests or its frame
        count stands still over a quarter second (a page that never rests, Now Playing while a song plays), ten
        seconds at most."""
        time.sleep(1.5)
        end, last = time.time() + 10, None
        while True:
            st = self.settle(lambda s: True)
            if st.get('resting') == 1 or (last is not None and st['frames'] == last) or time.time() > end:
                return st
            last = st['frames']
            time.sleep(0.25)

    def quiet_second(self, since=None):
        """Wakes and frames over one second clear of the minute's turn, when q2ui at rest wakes to draw the clock: a
        wake from its wait and another as the frame waits for the panel. Near the turn (after :56, or before :04) it
        first waits for the turn's frame as q2ui reports it, the stats' clock changing (q2ui writes them once it rests
        after that frame), however late a busy machine makes it, and the third value is what q2ui drew for it,
        (frames, the upright pixels the screen changed in, the pixels its frames drew): the clock's own frame, which a
        check of frames since `since` (the stats at the motion's end) must count apart. Called before the turn, all
        three are measured from the call; called after it, from `since`, the screen's change unknown (None); None
        when no turn's frame came between `since` and the quiet second."""
        at = time.time() % 60
        minute = None
        if at > 56 or at < 4:
            boundary = time.time() + (60 - at if at > 56 else -at)
            before = self.stats() if at > 56 else (since or self.stats())
            was = self.picture() if at > 56 else None
            while time.time() < boundary + 15 and self.stats()['clock'] == before['clock']:
                time.sleep(0.05)
            after = self.stats()
            if after['clock'] != before['clock']:
                now = self.picture()
                changed = None if was is None else [(x, y) for x in range(W) for y in range(H)
                                                    if shot.pixel(was, x, y) != shot.pixel(now, x, y)]
                minute = (after['frames'] - before['frames'], changed, after['px_drawn_total'] - before['px_drawn_total'])
        frames, woke = self.stats()['frames'], self.wakes()
        time.sleep(1.0)
        return self.wakes() - woke, self.stats()['frames'] - frames, minute

    def settle(self, done, deadline=15.0):
        """The stats once done(stats) holds, read as q2ui writes them, however long a busy machine makes that (up to
        deadline seconds; then the last ones read, for the check to judge)."""
        end = time.time() + deadline
        while True:
            try:
                st = self.stats()
            except (OSError, ValueError):  # replaced between the look and the read
                st = None
            if st is not None and (done(st) or time.time() > end):
                return st
            time.sleep(0.05)

    def picture(self):
        return shot.page(self.dir/'fb', self.stats()['page'])

    def hold(self, code, seconds=0.9):
        """code held past q2ui's hold (KEY_HOLD_MS, 600 ms), then let go."""
        self.keys.write(event(EV_KEY, code, 1) + event(EV_SYN, 0, 0))
        time.sleep(seconds)
        self.keys.write(event(EV_KEY, code, 0) + event(EV_SYN, 0, 0))

    def swipe(self, points, gap=0.016):
        """A finger down at the first upright (x, y), moved through the rest and lifted, written as hyn_ts reports it:
        the panel's portrait axes, x its 319 - y and y its x (tools/q2remote.py touch_xy)."""
        raw = [(319 - y, x) for x, y in points]
        (x, y), *moves = raw
        self.touch.write(event(EV_ABS, ABS_X, x) + event(EV_ABS, ABS_Y, y) + event(EV_ABS, ABS_PRESSURE, 1) +
                         event(EV_KEY, BTN_TOUCH, 1) + event(EV_SYN, 0, 0))
        for x, y in moves:
            time.sleep(gap)
            self.touch.write(event(EV_ABS, ABS_X, x) + event(EV_ABS, ABS_Y, y) + event(EV_SYN, 0, 0))
        time.sleep(gap)
        self.touch.write(event(EV_ABS, ABS_PRESSURE, 0) + event(EV_KEY, BTN_TOUCH, 0) + event(EV_SYN, 0, 0))

    def key(self, code):
        self.keys.write(event(EV_KEY, code, 1) + event(EV_SYN, 0, 0) + event(EV_KEY, code, 0) + event(EV_SYN, 0, 0))

    def sent(self):
        """The commands q2ui has sent the player since the last call, a line each."""
        try:
            return os.read(self.queue, 4096).decode().splitlines()
        except BlockingIOError:
            return []

    def end(self):
        self.key(KEY_RETURN)
        code = self.proc.wait(timeout=5)
        os.close(self.queue)
        return code, self.stats()


def bar_rows(picture):
    """The list rows whose middle holds the accent, by the pixel at x 200, 3 px into the row."""
    return [k for k in range(ROWS) if shot.pixel(picture, 200, BAR_H + k * ROW_H + 3) == ACCENT]


def png(path, w, h, rgb):
    """A w x h picture of one colour, as a PNG (no Pillow here)."""
    import zlib

    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    rows = b''.join(b'\0' + bytes(rgb) * w for _ in range(h))
    pathlib.Path(path).write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
                                   chunk(b'IDAT', zlib.compress(rows)) + chunk(b'IEND', b''))


def png_band(path, w, h, band):
    """A w x h white glyph whose top `band` rows are opaque and the rest clear (RGBA), so a picture of it tinted
    tells it from another by the height of its ink."""
    import zlib

    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    rows = b''.join(b'\0' + bytes((255, 255, 255, 255 if y < band else 0)) * w for y in range(h))
    pathlib.Path(path).write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0)) +
                                   chunk(b'IDAT', zlib.compress(rows)) + chunk(b'IEND', b''))


def check(what, ok, detail=''):
    print(('ok   ' if ok else 'FAIL ') + what + (f': {detail}' if detail and not ok else ''))
    return ok


def rising(values):
    return all(b >= a for a, b in zip(values, values[1:]))


def scripts(binary, work):
    good = True
    # Songs' rows: 0 is Shuffle, pinned; the list opens on the first song, row 1, and six songs show, so the
    # selection reaches row 6 before the list moves
    to_foot = ['rest'] + ['tick 1', 'rest'] * 5

    # a tick is one row, and the list glides to it
    trace, pics, _ = script(binary, work, 300, to_foot + ['shot @foot.ppm', 'tick 1', 'run 600', 'shot @glided.ppm'])
    at = next((i for i, t in enumerate(trace) if t['sel'] == 7), None)
    if at is None:
        return check('the seventh tick selects the seventh song', False, str(sorted({t['sel'] for t in trace})))
    glide = [t['scroll'] for t in trace[at:]]
    moving = [s for s in glide if 0 < s < ROW_H]
    steps = [b - a for a, b in zip([0] + glide, glide)]
    good &= check('five ticks reach the sixth song with the list still', trace[at - 1]['sel'] == 6 and trace[at - 1]['scroll'] == 0,
                  str(trace[at - 1]))
    good &= check('the seventh moves the selection one row at once', trace[at]['sel'] == 7 and all(t['sel'] == 7 for t in trace[at:]))
    good &= check('and the list glides a row: 8 frames or more between, none back, none a jump',
                  len(moving) >= 8 and rising(glide) and max(steps) < 12 and glide[-1] == ROW_H,
                  f'{len(moving)} frames between, largest step {max(steps):.2f}, ends at {glide[-1]}')
    good &= check('at places between pixels', sum(1 for s in moving if abs(s - round(s)) > 0.05) >= 6, str(moving))
    good &= check('the platter stays on the last row while the list moves under it',
                  all(abs(t['bar'] - (BAR_H + 6 * ROW_H)) < 0.01 for t in trace[at:]), str([t['bar'] for t in trace[at:at + 5]]))
    good &= check('the glided list shows the next song on the platter', pics['glided'].platter(200, BAR_H + 6 * ROW_H + 3)
                  and pics['glided'].rgb != pics['foot'].rgb)

    # a tick mid-glide goes on from where the list is
    trace, _, _ = script(binary, work, 300, to_foot + ['tick 1', 'run 50', 'tick 1', 'run 700'])
    at = next(i for i, t in enumerate(trace) if t['sel'] == 8)
    glide = [t['scroll'] for t in trace]
    before, after = glide[at - 1] - glide[at - 2], glide[at + 1] - glide[at]
    good &= check('a second tick lands mid-glide', 0 < glide[at - 1] < ROW_H, f'{glide[at - 1]:.2f}')
    steps = [b - a for a, b in zip(glide, glide[1:])]
    good &= check('the list goes on from there to two rows, never back and never by a jump',
                  rising(glide) and glide[-1] == 2 * ROW_H and max(steps) < 12, f'ends at {glide[-1]}, largest step {max(steps):.2f}')
    good &= check('at the speed it had or more', after >= before * 0.8 and after > 0, f'{before:.2f} px a frame, then {after:.2f}')

    # a fast spin keeps gliding
    trace, _, stats = script(binary, work, 300, ['rest', 'tick 40', 'run 700'])
    glide = [t['scroll'] for t in trace if t['scroll'] > 0]
    between = sum(1 for s in glide[:40] if abs(s / ROW_H - round(s / ROW_H)) > 0.02)
    good &= check('a spin of 40 ticks never steps back', rising(glide))
    good &= check('and is between rows on most of its frames', between >= 30, f'{between} of the first 40')
    good &= check('and ends on a whole row', glide[-1] % ROW_H == 0, str(glide[-1]))

    # spun up into the pinned row at a pace where the wheel's acceleration moves two rows a tick and more (a tick every
    # 50 ms), from different rows, so that some last steps pass over the first song: the songs come to rest with their
    # first row under the pinned one, never a row higher with a song in Shuffle's place
    ends, jumped = [], False
    for start in range(8, 14):
        trace, _, _ = script(binary, work, 300, ['rest'] + ['tick 1', 'rest'] * (start - 1) + ['tick -1', 'run 34'] * 14 + ['rest'])
        sels = [t['sel'] for t in trace]
        ends.append((start, trace[-1]['sel'], trace[-1]['scroll']))
        jumped |= 1 not in sels[sels.index(start):]
    good &= check('some spins up reach the pinned row without stopping on the first song', jumped)
    good &= check('and every one leaves the songs at their top', all(sel == 0 and scroll == 0 for _, sel, scroll in ends),
                  str([e for e in ends if e[1:] != (0, 0)]))

    # the focus layer is above the pinned row and the foot's fade
    lines = ['rest', 'shot @rest.ppm', 'tug -1', 'run 500', 'shot @up.ppm', 'tug 0', 'rest'] + \
            ['tick 1', 'rest'] * 5 + ['tug 1', 'run 500', 'shot @down.ppm']
    trace, pics, _ = script(binary, work, 300, lines)
    good &= check('at rest the platter keeps to its row', not pics['rest'].platter(200, BAR_H + ROW_H - 3))
    good &= check('leaning up from the first song it is drawn over the pinned row', pics['up'].platter(200, BAR_H + ROW_H - 3),
                  str(pics['up'].at(200, BAR_H + ROW_H - 3)))
    good &= check('and the pinned row still shows above it', pics['up'].at(40, BAR_H + 14) != (0, 0, 0) or pics['up'].at(60, BAR_H + 14) != (0, 0, 0) or
                  any(pics['up'].at(x, BAR_H + 14) != (0, 0, 0) for x in range(26, 100)))
    foot = BAR_H + 7 * ROW_H
    good &= check('leaning down from the last row it is drawn over the fade, as bright as ever',
                  pics['down'].platter(200, foot + 1) and pics['down'].at(355, foot + 1)[0] >= ACCENT[0] - 8, str(pics['down'].at(355, foot + 1)))

    # what is on the platter moves with it, and further
    y1 = BAR_H + ROW_H
    rest_ink, weight = pics['rest'].ink_y(26, 200, y1 - 8, y1 + ROW_H + 8)
    up_ink, _ = pics['up'].ink_y(26, 200, y1 - 8, y1 + ROW_H + 8)
    rest_bar, up_bar = pics['rest'].platter_y(350, 358, y1 - 10, y1 + ROW_H + 10), pics['up'].platter_y(350, 358, y1 - 10, y1 + ROW_H + 10)
    good &= check('the platter leans up about 3 px', 2.2 < rest_bar - up_bar < 3.8, f'{rest_bar - up_bar:.2f}')
    good &= check('its text moves with it, further than it does', weight > 1000 and rest_ink - up_ink > (rest_bar - up_bar) * 1.2,
                  f'text {rest_ink - up_ink:.2f} px, platter {rest_bar - up_bar:.2f} px')
    # below the platter's shadow, which reaches 10 px into the next row
    other = [p.ink_y(26, 200, y1 + ROW_H + 12, y1 + 2 * ROW_H) for p in (pics['rest'], pics['up'])]
    good &= check('the row under it stays where it is', other[0] == other[1] and other[0][1] > 1000, str(other))
    lean = [t['lean'] for t in trace]
    good &= check('let go, the lean springs back to nothing', min(lean) < -2.9 and any(abs(v) > 0 for v in lean) and lean[-1] > 2.9)

    # Reduce Motion: no lean, the glide stays; --motion 0: every move is at its end at once
    trace, _, _ = script(binary, work, 300, to_foot + ['tug 1', 'run 300', 'tick 1', 'run 600'], '--reduce-motion')
    glide = [t['scroll'] for t in trace]
    good &= check('Reduce Motion leans nothing and still glides', all(t['lean'] == 0 for t in trace) and len([s for s in glide if 0 < s < ROW_H]) >= 8)
    # ... and demo's setting for it, [IPOD] REDUCEMOTION in config.ini (ui/config.c), the same
    ini = pathlib.Path(tempfile.mkdtemp(dir=work))/'config.ini'
    ini.write_text('[SYSSET]\nVOLUME=20\n[IPOD]\nACCENT=0\nREDUCEMOTION=1\n')
    trace, _, _ = script(binary, work, 300, to_foot + ['tug 1', 'run 300', 'tick 1', 'run 600'], '--config', ini)
    good &= check("demo's Reduce Motion setting leans nothing", all(t['lean'] == 0 for t in trace))
    # the accent follows [IPOD] OLED_ACCENT (ui/theme.c): absent, Arterial; 10, Blue; 9 (the ACCENTS row Arterial, which
    # OLED does not offer) and 12 (past the schemes), the default
    for stored, want in ((None, ACCENT), ('10', BLUE), ('9', ACCENT), ('12', ACCENT)):
        ini.write_text('[IPOD]\n' + (f'OLED_ACCENT={stored}\n' if stored else ''))
        _, pics, _ = script(binary, work, 300, ['rest', 'shot @bar.ppm'], '--config', ini)
        bars = [pics['bar'].at(200, BAR_H + k * ROW_H + 16) for k in range(ROWS)]
        good &= check(f'OLED_ACCENT {stored} selects in {want}', bars.count(want) == 1, str(bars))
    trace, _, _ = script(binary, work, 300, to_foot + ['tick 1', 'run 100'], '--motion', '0')
    good &= check('--motion 0 is at its end at once', all(t['scroll'] in (0, ROW_H) for t in trace) and trace[-1]['scroll'] == ROW_H)

    # at rest nothing is drawn
    trace, _, _ = script(binary, work, 300, ['rest', 'tick 2', 'rest', 'run 3000'])
    tail = trace[-170:]
    good &= check('a list at rest draws no frame for three seconds', not any(t['shown'] for t in tail), f"{sum(t['shown'] for t in tail)} shown")

    # the toolkit's examples: every kind of row, and a card of layers
    lines = ['rest', 'shot @open.ppm'] + ['tick 1', 'rest'] * 3 + ['shot @on.ppm', 'key centre', 'run 60', 'shot @sliding.ppm', 'rest',
             'shot @off.ppm', 'key centre', 'rest', 'shot @back.ppm'] + ['tick 1', 'rest'] * 3
    trace, pics, _ = script(binary, work, 1, lines, '--page', 'gallery')
    good &= check('a list opens past its header, on the first row that can be selected', trace[0]['sel'] == 1, str(trace[0]['sel']))
    good &= check('the wheel passes over a greyed row and a header', [t['sel'] for t in trace][-1] == 9, str(trace[-1]['sel']))
    knob = [t['knob'] for t in trace]
    good &= check('Centre flips a switch and flips it back', pics['on'].rgb != pics['off'].rgb and pics['back'].rgb == pics['on'].rgb)
    good &= check('its knob slides there over 5 frames or more',
                  sum(1 for k in knob if 0.02 < k < 0.98) >= 10 and pics['sliding'].rgb not in (pics['on'].rgb, pics['off'].rgb),
                  f'{sum(1 for k in knob if 0.02 < k < 0.98)} frames between its ends in two flips')
    good &= check('a chevron stands at the right column', pics['on'].at(342, BAR_H + ROW_H + 16) != (0, 0, 0) and pics['open'].at(342, BAR_H + ROW_H + 16) != ACCENT)
    # an inline slider row (ROW_SLIDER), the last but one (the captioned row is last): Centre grabs it and the wheel then sets it (clockwise, down a list, is more, as
    # demo's sliders: patch/inline_slider.c, KEY_NEXT), Centre or Return sets it down
    lines = ['rest', 'tick 20', 'rest', 'run 300', 'tick -1', 'rest', 'key centre', 'run 50', 'tick 2', 'tick -1', 'run 50', 'shot @grabbed.ppm', 'key centre', 'run 50',
             'tick -1', 'rest', 'tick 1', 'rest', 'key centre', 'run 50', 'tick 1', 'key return', 'rest', 'rows @rows.txt', 'tick -1',
             'run 50']
    trace, pics, _, (_, _, d) = script(binary, work, 1, lines, '--page', 'gallery', queue=True)
    level = [r for r in (d/'rows.txt').read_text().splitlines() if r.startswith('Level')] if (d/'rows.txt').exists() else []
    grabs = [t['grab'] for t in trace]
    good &= check('Centre grabs the slider (the wheel then sets it: clockwise two, back one) and sets it down, the wheel moving the '
                  'selection again; grabbed once more, clockwise one, Return sets it down with the page kept', level == ['Level\t42%'] and 12 in grabs and grabs[-1] == -1 and trace[-1]['sel'] == 11,
                  f'{level} {trace[-1]}')
    g = pics['grabbed']
    rows = [y for y in range(BAR_H, H) if g.at(205, y) == (255, 255, 255) and g.at(270, y) == (0x7d, 0xa2, 0xea)]
    good &= check("the grabbed row's track on the bar is #7DA2EA, filled white to 41%", len(rows) >= 2, str(rows))
    _, pics, _ = script(binary, work, 1, ['rest', 'shot @still.ppm', 'tug 1', 'run 900', 'shot @down.ppm'], '--page', 'card')

    def badge(p):  # the white disc in front of the cover
        rows = [y for y in range(60, 260) for x in range(150, 226, 4) if min(p.at(x, y)) > 235]
        return sum(rows) / len(rows) if rows else 0

    def face(p):  # the cover's top edge down the screen's middle column but one
        return next((y for y in range(40, 200) if max(p.at(130, y)) > 90), 0)
    front, card = badge(pics['down']) - badge(pics['still']), face(pics['down']) - face(pics['still'])
    good &= check('a pushed card moves, and the layer in front of it moves further', 0 <= card <= 6 and front > card + 4,
                  f'card {card} px, front layer {front:.1f} px')

    # Light Mode: paper under the same list
    _, pics, _ = script(binary, work, 30, ['rest', 'shot @light.ppm'], '--light')
    good &= check('Light Mode is black on white, the platter still the accent', pics['light'].at(5, 200) == (255, 255, 255) and pics['light'].platter(200, BAR_H + ROW_H + 3))
    foot = [pics['light'].at(5, y) for y in (290, 300, 310)]
    good &= check("in Light Mode the list's foot fades to the paper, not to black", all(p == (255, 255, 255) for p in foot), str(foot))
    ini = pathlib.Path(tempfile.mkdtemp(dir=work))/'config.ini'
    ini.write_text('[IPOD]\nLIGHT=1\n')
    _, pics, _ = script(binary, work, 30, ['rest', 'shot @light.ppm'], '--config', ini)
    good &= check("demo's Light Mode setting, [IPOD] LIGHT=1 in config.ini, is Light Mode", pics['light'].at(5, 200) == (255, 255, 255))
    ini.write_text('[IPOD]\nLIGHT=0\n[OTHER]\nLIGHT=1\n')
    _, pics, _ = script(binary, work, 30, ['rest', 'shot @light.ppm'], '--config', ini)
    good &= check('another section of the same key is not it', pics['light'].at(5, 200) == (0, 0, 0))
    return good


def pages(binary, work):
    """Home, the Library's lists and Now Playing (docs/ui-rewrite.md#parity), by script."""
    good = True
    home = ('--page', 'home')
    # Home: the list at the left, the pane at the right; its first row is Playing while something is
    trace, pics, _ = script(binary, work, 60, ['rest', 'shot @idle.ppm', 'tick 9', 'rest'], *home)
    idle_rows = trace[-1]['sel'] + 1
    trace, pics2, _ = script(binary, work, 60, ['rest', 'shot @playing.ppm', 'tick 9', 'rest'], *home, now=NOW)
    good &= check('Home has one row more while something plays', (idle_rows, trace[-1]['sel'] + 1) == (8, 9), f"{idle_rows} and {trace[-1]['sel'] + 1}")
    good &= check("Home's platter keeps to the list's side and the pane is drawn beside it",
                  pics['idle'].platter(100, 40 + 3) and not pics['idle'].platter(250, 40 + 3) and pics['idle'].at(280, 160) != (0, 0, 0))
    p = pics['idle']
    blue = [x for x in range(W) if p.platter(x, 56)]
    good &= check("Home's rows run to x 204 as demo's (the bar 16 to 188 at rest, raised 2%) and the art from x 196 "
                  '(docs/oled-design.md, Screens: Home)', blue and 13 <= blue[0] <= 16 and 187 <= blue[-1] <= 190 and
                  p.at(194, 160) == (0, 0, 0) and p.at(198, 160) != (0, 0, 0), f'{blue[:1]} {blue[-1:]} {p.at(194, 160)} {p.at(198, 160)}')
    good &= check('the two Homes differ where the first row is', pics['idle'].rgb != pics2['playing'].rgb)
    _, paused, _ = script(binary, work, 60, ['rest', 'shot @paused.ppm', 'tick 9', 'rest'], *home, now=NOW.replace('state=1', 'state=2'))
    _, stopped, _ = script(binary, work, 60, ['rest', 'shot @stopped.ppm'], *home, now=NOW.replace('state=1', 'state=0'))
    good &= check('a paused song keeps the row, reading Paused, and a stopped one has none',
                  paused['paused'].rgb not in (pics['idle'].rgb, pics2['playing'].rgb) and stopped['stopped'].rgb == pics['idle'].rgb)
    # Centre on Playing is Now Playing: the bar filled to the song's place, the times beside it
    _, pics, _ = script(binary, work, 60, ['rest', 'key centre', 'rest', 'shot @now.ppm'], *home, now=NOW)
    fill, track = pics['now'].at(36, 231), pics['now'].at(200, 231)
    good &= check("Now Playing's bar is filled to 14 s of 180", fill == ACCENT and track == (0x33, 0x33, 0x33), f'{fill} {track}')
    _, later, _ = script(binary, work, 60, ['rest', 'key centre', 'rest', 'shot @now.ppm'], *home, now=NOW.replace('pos=14000', 'pos=120000'))
    good &= check('and further on later in the song', later['now'].at(200, 231) == ACCENT and later['now'].rgb != pics['now'].rgb)
    _, _, _, (sent, _, _) = script(binary, work, 60, ['rest', 'key centre', 'rest', 'tick 1', 'run 100'], *home, now=NOW, queue=True)
    good &= check("there a tick clockwise (down a list) is one step louder, as demo's wheel "
                  '(patch/playback.c: x falling is KEY_NEXT; patch/volume.c vol_next: KEY_NEXT is up)',
                  [line.split(' ', 1)[1] for line in sent] == ['volume 41'], str(sent))
    good &= now_cycle(binary, work, home)
    # a title too long for its column rests, slides to its end, and comes back
    # a picture every quarter second for ten: at rest 2.75 s, sliding, held 1.5 s at its end, then back at rest
    long = NOW.replace('title=A Made-Up Song', 'title=A Made-Up Song Again X').replace('state=1', 'state=2')
    lines = ['rest', 'key centre', 'run 500']  # no rest after: a title that slides never does
    for k in range(40):
        lines += [f'shot @m{k:02d}.ppm', 'run 250']
    _, pics, _ = script(binary, work, 60, lines, *home, now=long)
    title = lambda p: bytes(v for y in range(64, 92) for x in range(192, 352) for v in p.at(x, y))  # noqa: E731
    edge = lambda p: max(max(p.at(x, y)) for y in range(66, 90) for x in range(192, 196))  # noqa: E731
    seen = [title(pics[f'm{k:02d}']) for k in range(40)]
    still = next((k for k in range(40) if seen[k] != seen[0]), 40)       # the first picture that has moved
    held = next((k for k in range(still, 37) if seen[k] == seen[k + 1] == seen[k + 2]), None)  # three alike after it
    back = held is not None and any(seen[k] == seen[0] for k in range(held, 40))
    good &= check('a long title is still for its first two seconds and more, slides, holds at its end, and comes back',
                  7 <= still <= 10 and held is not None and seen[held] != seen[0] and back, f'moved at shot {still}, held at {held}, back {back}')
    good &= check("at rest its start is whole, and at its end it fades out at the column's left",
                  held is not None and edge(pics['m00']) > 200 and edge(pics[f'm{held:02d}']) < 120,
                  f"{edge(pics['m00'])} {edge(pics[f'm{held:02d}']) if held is not None else None}")
    # the modes at the foot are marks of what is set, in the theme's own glyphs: made-up ones here, a colour each
    def glyphs(d):
        for name, rgb in (('mode_shuffle_d', (90, 90, 90)), ('mode_shuffle_on', (0, 0, 250)), ('mode_repeat_d', (90, 90, 90)),
                          ('mode_repeat_on', (0, 0, 250)), ('mode_repeat1_on', (0, 250, 0)), ('mode_radio_d', (90, 90, 90)),
                          ('mode_queue_d', (90, 90, 90)), ('np_fav_d', (250, 0, 0)), ('np_unfav_d', (90, 90, 90)),
                          ('np_more_d', (0, 250, 250)), ('vol_lo_d', (250, 250, 0)), ('vol_hi_d', (250, 0, 250))):
            png(d/f'oled_{name}.png', 16, 8 if name == 'mode_repeat1_on' else 16, rgb)  # Repeat One's own glyph is told by its shape
    icons = pathlib.Path(tempfile.mkdtemp(dir=work))
    glyphs(icons)
    marks, dots = {}, {}
    # demo's file says repeat 0 off, 1 one, 2 all (patch/coda_rc_shim.c cr_modes)
    for what, text in (('off', NOW.replace('id=5', 'id=5\nhearts=5\nliked=0')),
                       ('one', NOW.replace('id=5', 'id=5\nshuffle=1\nrepeat=1\nliked=1')),
                       ('all', NOW.replace('id=5', 'id=5\nrepeat=2'))):
        _, pics, _ = script(binary, work, 60, ['rest', 'key centre', 'run 600', 'shot @np.ppm'], *home, '--icons', icons, now=text)
        marks[what] = [pics['np'].at(64, 286), pics['np'].at(228, 286), pics['np'].at(200, 160), pics['np'].at(228, 280)]
        # the on dot: 4 px, its centre 15 px under the glyph's (patch/np_bar.c NP_DOT, NP_DOT_DY), in the accent
        dots[what] = [pics['np'].at(x, y) for x in (64, 228) for y in (300, 301)] + [pics['np'].at(x, 304) for x in (64, 228)]
    good &= check("Now Playing's shuffle, repeat and heart are drawn by what is set: Repeat One its own glyph, All the lit one, "
                  "the heart full by the song's like (liked=1) and empty for five stars without it; a lit glyph in the accent "
                  "chosen, whatever its file's colour",
                  marks['off'] == [(90, 90, 90)] * 4 and marks['one'] == [ACCENT, ACCENT, (250, 0, 0), (0, 0, 0)]
                  and marks['all'][1] == marks['all'][3] == ACCENT, str(marks))
    good &= check('a lit shuffle or repeat has the accent dot under it, an unlit one none',
                  dots['off'] == [(0, 0, 0)] * 6 and dots['one'] == [ACCENT] * 4 + [(0, 0, 0)] * 2
                  and dots['all'] == [(0, 0, 0)] * 2 + [ACCENT] * 2 + [(0, 0, 0)] * 2, str(dots))
    # set from elsewhere while the page is open (the car, the phone, demo's own buttons): the row follows
    (icons/'lit').write_text(NOW.replace('id=5', 'id=5\nshuffle=1\nrepeat=2'))
    _, pics, _ = script(binary, work, 60, ['rest', 'key centre', 'run 600', f'plays {icons}/lit', 'run 300', 'shot @np.ppm'],
                        *home, '--icons', icons, now=NOW)
    later = [pics['np'].at(x, y) for y in (286, 301) for x in (64, 228)]
    good &= check('shuffle and repeat turned on while Now Playing is open light there, each with its dot',
                  later == [ACCENT] * 4, str(later))
    # More (demo's dots at the right of the art's foot, tools/ipod.py img_more): Centre held opens demo's More page
    _, pics, _ = script(binary, work, 60, ['rest', 'key centre', 'run 600', 'shot @np.ppm'], *home, '--icons', icons, now=NOW)
    good &= check("Now Playing's More is drawn at the right of the art's foot", pics['np'].at(340, 203) == (0, 250, 250),
                  str(pics['np'].at(340, 203)))
    _, _, _, (sent, _, d) = script(binary, work, 60, ['rest', 'key centre', 'rest', 'hold centre', 'run 100'], *home, now=NOW, code=None, queue=True)
    asked = (d/'ask').read_text() if (d/'ask').exists() else ''
    good &= check("Centre held on Now Playing opens demo's More, and plays or pauses nothing",
                  asked == 'playermore_page\n' and sent == [], f'{asked!r} {sent}')
    # a tick shows the volume's level in the bar's place, white, and it gives the bar back after its 3 s
    _, pics, _ = script(binary, work, 60, ['rest', 'key centre', 'rest', 'tick -1', 'run 200', 'shot @volume.ppm', 'run 3200', 'shot @after.ppm'], *home, now=NOW)
    level, bar = pics['volume'].at(80, 231), pics['after'].at(36, 231)
    good &= check('a tick on Now Playing shows the volume in the bar, then the bar comes back',
                  level == (255, 255, 255) and pics['volume'].at(36, 231) != ACCENT and bar == ACCENT, f'{level} {bar}')
    # demo's speakers at the bar's ends while it shows the volume (patch/volume.c vol_paint): 16 px, centred 8 px in from
    # each end of the progress bar (VOL_SPK_X), the track VOL_SPK_INSET (24 px) in from each end between them
    _, pics, _ = script(binary, work, 60, ['rest', 'key centre', 'rest', 'tick 1', 'run 200', 'shot @volume.ppm'], *home,
                        '--icons', icons, now=NOW)
    v = pics['volume']
    ends = [v.at(x, 231) for x in (25, 32, 39, 336, 343, 350)]
    gaps = [v.at(x, 231) for x in (41, 47, 328, 334)]
    good &= check("the volume in the bar's place has demo's quiet and loud speakers at its ends, the track 24 px in",
                  ends == [(250, 250, 0)] * 3 + [(250, 0, 250)] * 3 and gaps == [(0, 0, 0)] * 4
                  and v.at(48, 231) != (0, 0, 0) and v.at(326, 231) != (0, 0, 0), f'{ends} {gaps}')
    # Library > Artists > the first artist's songs > Centre on the second: that artist's songs are the queue
    walk = ['rest', 'key centre', 'rest', 'tick 2', 'rest', 'key centre', 'rest', 'key centre', 'rest', 'tick 1', 'rest', 'key centre', 'run 200']
    _, _, _, (sent, ids, d) = script(binary, work, 60, walk, *home, queue=True)
    db = sqlite3.connect(d/'library.db')
    artist = db.execute('select songer from songtable order by songer collate nocase limit 1').fetchone()[0]
    want = [str(r[0]) for r in db.execute('select id from songtable where songer = ? order by name collate nocase, id', (artist,))]
    good &= check("Centre on an artist's second song plays that artist's songs from it",
                  len(sent) == 1 and sent[0].split()[1:] == ['play', '1', '0', str(len(want))] and ids == want and len(want) > 1, f'{sent} {len(ids)} ids for {len(want)}')
    # Library > Albums > an album whose tracks are not in their titles' order: its tracks in track order
    probe = folder(work, 60)  # the same made-up library every time
    db = sqlite3.connect(probe/'library.db')
    albums = [r[0] for r in db.execute('select distinct album from songtable order by album collate nocase')]
    by = {o: {a: [str(r[0]) for r in db.execute(f'select id from songtable where album = ? order by {o}', (a,))] for a in albums}
          for o in ('track, name collate nocase, id', 'name collate nocase, id')}
    k = next((i for i, a in enumerate(albums) if by['track, name collate nocase, id'][a] != by['name collate nocase, id'][a]), None)
    if k is None:
        return check("the made-up library has an album whose tracks are not in title order", False)
    walk = ['rest', 'key centre', 'rest', 'tick 3', 'rest', 'key centre', 'rest'] + ['tick 1', 'rest'] * k + ['key centre', 'rest', 'key centre', 'run 200']
    _, _, _, (sent, ids, d) = script(binary, work, 60, walk, *home, queue=True)
    want = by['track, name collate nocase, id'][albums[k]]
    good &= check("an album's songs are its tracks in order", len(sent) == 1 and ids == want, f'{ids} for {want}')
    # Library > Albums: two-line rows, each led by its cover from Cover Flow's thumbnails, else the placeholder
    good &= album_covers(binary, work, home)
    good &= now_covers(binary, work, home)
    good &= playlists(binary, work, home)
    good &= control_center(binary, work, home)
    # Centre on a song opens Now Playing over the list, as demo's playing_page comes up when a song is chosen
    tops = []
    for walk in (['rest', 'tick 2', 'rest', 'key centre', 'rest'],  # Songs (the page these scripts open on)
                 ['rest', 'key centre', 'rest', 'tick 2', 'rest', 'key centre', 'rest', 'key centre', 'rest', 'key centre', 'rest']):
        _, _, stats, (sent, _, _) = script(binary, work, 60, walk, *(() if len(walk) == 5 else home), queue=True)
        tops.append((stats['top'], len(sent)))
    good &= check("Centre on a song in Songs and in an album plays it and opens Now Playing over the list",
                  tops == [('now', 1), ('now', 1)], str(tops))
    # and Return from it gives the list back, where it was
    trace, _, stats, _ = script(binary, work, 60, ['rest', 'tick 2', 'rest', 'key centre', 'rest', 'key return', 'rest'], queue=True)
    good &= check('Return from that Now Playing is the list again on the same row', stats['top'] != 'now' and trace[-1]['sel'] == 3,
                  f"{stats['top']} {trace[-1]['sel']}")
    # the stats file carries the top page's trace line as it stands, for a device check between inputs
    live = dict(w.split('=', 1) for w in stats.get('trace', '').split() if '=' in w)
    good &= check("The stats file's trace is the top page's line as it rests (the list's sel=3)", live.get('sel') == '3',
                  stats.get('trace'))
    good &= control_center_sheet(binary, work, home)
    good &= control_center_touch(binary, work, home)
    # a row whose page is demo's: the page is named for demo and q2ui ends with the code that says so
    _, _, _, (sent, _, d) = script(binary, work, 60, ['rest', 'tick 1', 'rest', 'key centre', 'run 100'], *home, code=3, queue=True)
    asked = (d/'ask').read_text() if (d/'ask').exists() else ''
    good &= check('Centre on Radio asks demo for its page and ends with code 3', asked == 'tuner_page\n' and sent == [], repr(asked))
    _, _, _, (sent, _, d) = script(binary, work, 60, ['rest', 'key centre', 'rest', 'tick 6', 'rest', 'key centre', 'run 100'], *home, code=3, queue=True)
    asked = (d/'ask').read_text() if (d/'ask').exists() else ''
    good &= check("and Ratings, in the Library, for demo's Ratings", asked == 'ratings_page\n', repr(asked))
    _, _, _, (_, _, d) = script(binary, work, 60, ['rest', 'key centre', 'rest', 'rows @rows.txt'], *home, queue=True)
    rows = (d/'rows.txt').read_text().split() if (d/'rows.txt').exists() else []
    good &= check("the Library's rows in demo's default order (patch/library_edit.c lr_default), for the ones q2ui has",
                  rows == ['Songs', 'Playlists', 'Artists', 'Albums', 'Genres', 'Years', 'Ratings', 'Recently', 'Added', 'Most', 'Played'],
                  str(rows))
    # the user's own order and hidden rows from demo's Edit Library (patch/library_edit.c LR_FILE: the rows' letters in
    # order, each led by + or - once shown or hidden; a row it does not name goes in after the one before it by default).
    # Most Played moved first, Playlists hidden, Songs moved after Albums: Genres, Years, Ratings and Recently Added
    # follow Albums (each after the row before it by default), Songs last
    order = pathlib.Path(tempfile.mkdtemp(dir=work))/'ringnav-library-order'
    order.write_bytes(b'm-pals'.ljust(64, b'\0'))
    _, _, _, (_, _, d) = script(binary, work, 60, ['rest', 'key centre', 'rest', 'rows @rows.txt'], *home, '--library-order', order,
                                queue=True)
    rows = (d/'rows.txt').read_text().split() if (d/'rows.txt').exists() else []
    good &= check("the Library's rows in the user's own order from Edit Library, a row they hid left out",
                  rows == ['Most', 'Played', 'Artists', 'Albums', 'Genres', 'Years', 'Ratings', 'Recently', 'Added', 'Songs'], str(rows))
    _, _, _, (_, _, d) = script(binary, work, 60, ['rest', 'key centre', 'rest', 'tick 7', 'rest', 'key centre', 'rest',
                                                   'rows @songs.txt'], *home, '--library-order', order, queue=True)
    rows = (d/'songs.txt').read_text().split() if (d/'songs.txt').exists() else []
    good &= check('and each row opens its own page there: the eighth, Songs, opens Songs (its Shuffle row first)',
                  rows[:1] == ['Shuffle'], str(rows[:4]))
    # the last row leaves q2ui for demo's menus: the program ends, with the code of a plain end
    trace, _, _ = script(binary, work, 60, ['rest', 'tick 9', 'rest', 'key centre', 'run 100', 'tick -1', 'run 100'], *home, code=0)
    good &= check('Centre on Old Menus ends q2ui', trace[-1]['sel'] == 7, str(trace[-1]['sel']))
    # Settings is q2ui's list, in demo's order; its rows ask for demo's pages, a stock one by its path
    _, _, _, (sent, _, d) = script(binary, work, 60, ['rest', 'tick 6', 'rest', 'key centre', 'rest', 'tick 5', 'rest', 'key centre', 'run 100'],
                                   *home, code=3, queue=True)
    asked = (d/'ask').read_text() if (d/'ask').exists() else ''
    good &= check("Home > Settings > Car Remote asks demo for its page by the payload's opener", asked == 'carremote_page\n', repr(asked))
    good &= display(binary, work, home)
    good &= playback(binary, work, home)
    good &= wireless(binary, work, home)
    good &= wifi_networks(binary, work, home)
    good &= bt_devices(binary, work, home)
    good &= danger_card(binary, work, home)
    good &= clicks(binary, work)
    good &= comebacks(binary, work, home)
    good &= general(binary, work, home)
    return good


def vamp_missing(binary, work):
    """On Vamp OS there is no demo to open a page q2ui has not got (ui/pages.c ui_demo_missing): a row naming one
    says so in a toast and q2ui stays where it is, rather than ending with code 3 for runsv to start it again in place
    (VampOS's etc/sv/q2ui/finish). Every demo page any ui/*.c names is in that one table, so none is missed. Each gap
    the owner meets is opened by its name and its rows' labels and seen to toast, and each page q2ui has of its own
    there (ui_demo_today: Home > Games among them; the Sleep Timer from Settings > Playback and from Settings > Battery)
    is seen to open; what Vamp OS leaves out is seen to be absent (General's Software
    Update, Control Center's AirPlay circle)."""
    good = True
    named = set()
    for c in sorted((ROOT/'ui').glob('*.c')):
        named |= set(re.findall(r'"([a-z]+(?:/[a-z_]+)?_page)"', c.read_text()))
    table = (ROOT/'ui'/'pages.c').read_text()
    of = lambda name: set(re.findall(r'"([a-z]+(?:/[a-z_]+)?_page)"', table.split(name + '[]', 1)[1].split('};', 1)[0])) \
        if name + '[]' in table else set()  # noqa: E731
    listed, today = of('ui_demo_missing'), of('ui_demo_today')
    good &= check("Every demo page a ui/*.c names is in ui/pages.c's ui_demo_missing table or its ui_demo_today, never both",
                  named and named <= listed | today and not listed & today, str(sorted(named - listed - today) + sorted(listed & today)))
    # ui_demo_today's pages: on Vamp OS the row that names one opens q2ui's own page, no toast (each one is tried here)
    opens = {'folder_page': (['Folders'], {'caps': [LIB_CAPS], 'folder': folder_answer(FOLDER_TREE)}),
             'podcasts_page': (['Library', 'Podcasts'], media_lib()), 'audiobooks_page': (['Library', 'Audiobooks'], media_lib()),
             'era_page': (['Library', 'Years'], {'caps': [LIB_CAPS], 'decades': ['decade year=1990 albums=1', 'ok']}),
             'games_page': (['Games'], {'caps': [LIB_CAPS]})}
    elsewhere = {'systemset/powermanager_page', 'controls_page', 'mostplayed_page', 'ratings_page',
                 'playset/playset_page', 'systemset/sysset_page', 'playset/equalizer_page', 'stream_page', 'usbpick_page',
                 'carremote_page', 'systemset/sleepshutdown_page'}  # their Vamp OS runs are their groups' (playset_page's
                 # is playset's, sysset_page's General's datetime, equalizer_page's eq's, stream_page's streaming's,
                 # usbpick_page's usbvamp's, carremote_page's carvamp's, sleepshutdown_page's below and battery's sleep_vamp)
    good &= check('Each page in ui_demo_today has its Vamp OS run here or in its own group', today == set(opens) | elsewhere,
                  str(sorted(today ^ (set(opens) | elsewhere))))
    for name, (path, lib) in sorted(opens.items()):
        if name not in today:
            continue
        out = lib_walk(binary, work, path, lib)
        good &= check(f'On Vamp OS the row naming {name} opens q2ui\'s own page: no toast, the page left Home',
                      not out['stats'].get('toast_text') and out['stats'].get('top') != 'home' and bool(out['rows']),
                      f"{out['stats'].get('toast_text')} {out['stats'].get('top')}")

    # the owner's gaps on Vamp OS, each by the name the owner sees and the rows that lead to it, every row found by its
    # label: opened, each says it is not there yet and stays, sending nothing and asking demo for nothing
    for path in (['Settings', 'Playback', 'Sleep Timer'], ['Settings', 'Battery', 'Sleep Timer']):
        opens_own = path[-1] == 'Sleep Timer'  # q2ui's page over Q2SYS/1's sleep words (ui/page_sleep.c)
        try:
            page = VampGeneral(binary, work, lead=['api', 'rest'])
            for label in path[:-1]:
                page = page.into(label)
            _, _, d, _, _, _ = page.run(['rows @rows.txt'])
            rows = dumped(d, 'rows.txt')
            trace, stats, d, said, _, _ = page.run(row_ticks(rows, path[-1]) + ['key centre', 'run 100', 'rows @after.txt'])
            if opens_own:
                good &= check(f'On Vamp OS {" > ".join(path)} opens q2ui\'s page: no toast, its switch row, nothing sent '
                              'down the pipe, nothing asked of demo', not stats.get('toast_text')
                              and dumped(d, 'after.txt') == ['Sleep Timer'] and not said and not (d/'ask').exists(),
                              f"{stats.get('toast_text')!r} {dumped(d, 'after.txt')} {said}")
                continue
            good &= check(f'On Vamp OS {" > ".join(path)} toasts "{NOT_YET}" and stays on its page, sends nothing, asks '
                          'demo for nothing', stats.get('toast_text') == NOT_YET and dumped(d, 'after.txt') == rows
                          and not said and not (d/'ask').exists(), f"{stats.get('toast_text')!r} {said}")
        except (RuntimeError, ValueError) as e:
            good &= check(f'On Vamp OS {" > ".join(path)} is reached by its rows\' labels', False, str(e))
    # and what Vamp OS leaves out: General's Software Update (ui/page_general.c) and Control Center's AirPlay (cc_vamp)
    try:
        _, _, d, _, _, _ = VampGeneral(binary, work).run(['rows @rows.txt'])
        rows = [r.split('\t')[0] for r in dumped(d, 'rows.txt')]
        good &= check('On Vamp OS General has no Software Update row', 'About' in rows and 'Software Update' not in rows, str(rows))
    except (RuntimeError, ValueError) as e:
        good &= check('On Vamp OS General is reached by its rows\' labels', False, str(e))
    good &= cc_vamp(binary, work)
    return good


GAMES_FIXTURE = ROOT/'test/fixtures/games/sudoku'  # the payload's own files (test/fw/test_game_sudoku.py writes them)


def games(binary, work):
    """Games on Vamp OS (ui/page_games.c, ui/game_host.c, docs/ui-rewrite.md#games): Home > Games opens q2ui's chooser,
    the Evening Puzzle's two-line row; the game, patch/game_sudoku.c compiled in as it is, opened on the puzzle the
    payload kept (the fixture's before/, written by the payload's own save code under test/fw) resumes it, and Return's
    menu holds it and writes game-sudoku and game-sudoku.run byte for byte as the payload does from the same state
    (after/); the menu's rows; Return held goes Home, not to Control Center; a question on the card holds the game."""
    good = True
    out = lib_walk(binary, work, ['Games'], {'caps': [LIB_CAPS]})
    good &= check('On Vamp OS Home > Games opens q2ui\'s chooser: the Evening Puzzle\'s row, its kind on the second line',
                  [r.split('\t')[0] for r in out['rows']] == ['Evening Puzzle'] and out['subs'] == ['Number puzzle']
                  and out['stats'].get('top') == 'list', f"{out['rows']} {out['subs']} {out['stats'].get('top')}")

    def kept(d):
        (d/'games').mkdir()
        for f in (GAMES_FIXTURE/'before').iterdir():
            shutil.copy(f, d/'games'/f.name)
    opts = ('--page', 'games', '--games', '@games', '--games-icons', str(ROOT/'assets/games/icons'))
    try:
        trace, pics, stats, (_, _, d) = script(binary, work, 0, ['rest', 'shot @games.ppm', 'key centre', 'run 100',
                                                                  'shot @puzzle.ppm', 'key return', 'run 100', 'shot @menu.ppm'],
                                                *opts, queue=True, before=kept, code=None)
        files = {f.name: f.read_bytes() for f in (d/'games').iterdir()}
        want = {f.name: f.read_bytes() for f in (GAMES_FIXTURE/'after').iterdir()}
        good &= check('The Evening Puzzle opens on the puzzle the payload kept, and Return\'s menu holds it: game-sudoku and '
                      'game-sudoku.run are the payload\'s own bytes from the same state',
                      files == want, str({k: (len(files.get(k, b'')), files.get(k) == v) for k, v in want.items()}))
        good &= check("... the menu's trace: paused (2), Continue lit",
                      bool(trace) and trace[-1].get('game') == 'sudoku' and trace[-1].get('paused') == 2 and
                      trace[-1].get('sel') == 0, str(trace[-1:]))
        if os.environ.get('Q2_GAMES_KEEP'):  # the pictures, for a comparison with today's page (page_shot.py)
            for name in pics:
                shutil.copy(d/f'{name}.ppm', pathlib.Path(os.environ['Q2_GAMES_KEEP'])/f'q2ui-{name}.ppm')
    except (RuntimeError, ValueError, OSError) as e:
        good &= check('The Evening Puzzle opens on the kept puzzle and is held by Return\'s menu', False, str(e))
    # the menu's wheel: Quit, then Centre: the chooser again
    try:
        trace, _, stats, _ = script(binary, work, 0, ['rest', 'key centre', 'run 100', 'key return', 'run 100', 'tick 1',
                                                       'tick 1', 'run 50', 'key centre', 'run 100'],
                                    *opts, queue=True, before=kept, code=None)
        good &= check("The menu's wheel goes Continue, Restart, Quit and Centre on Quit is the chooser again",
                      any(r.get('sel') == 2 and r.get('paused') == 2 for r in trace) and stats.get('top') == 'list',
                      f"{[r.get('sel') for r in trace if 'paused' in r][-3:]} {stats.get('top')}")
    except (RuntimeError, ValueError) as e:
        good &= check("The menu's Quit", False, str(e))
    # Return held in a game: Home (today's), never Control Center; the game written as it goes
    try:
        trace, _, stats, (_, _, d) = script(binary, work, 0, ['rest', 'key centre', 'run 100', 'down return', 'hold return',
                                                              'let return', 'run 600'],
                                            *opts, queue=True, before=kept, code=None)
        good &= check('Return held in a game goes Home, not to Control Center, and the game is written as it closes',
                      stats.get('top') == 'home' and (d/'games/game-sudoku.run').exists(), str(stats.get('top')))
    except (RuntimeError, ValueError) as e:
        good &= check('Return held in a game', False, str(e))
    # a question on the card holds the game (paused 1: Paused, Play/Pause: resume)
    try:
        trace, _, _, _ = script(binary, work, 0, ['rest', 'key centre', 'run 100', 'notice ask g-1 T B Yes', 'run 200'],
                                *opts, queue=True, before=kept, code=None)
        good &= check('A question on the card holds the game: paused (1)', bool(trace) and trace[-1].get('paused') == 1,
                      str(trace[-1:]))
    except (RuntimeError, ValueError) as e:
        good &= check('A question holds the game', False, str(e))
    good &= games_wheel(binary, work)
    return good


def games_wheel(binary, work):
    """An ENG_RAW game's wheel (ui/page_games.c, docs/ui-rewrite.md#games): the game page subscribes to IN_RING while the
    game runs, ui/game_host.c sums each frame's travel (clockwise positive) into the game's step and drops the ticks;
    held (Return's menu, a question) the page stops asking, the menu's wheel is ticks again and no raw reaches the game,
    and resumed it asks again. No game compiled in is ENG_RAW, so this is `--page rawgame`, ui/game_rawtest.c's stand-in
    (it sums `wheel` and `ticks` and the trace shows both: wsum, wticks, wframes)."""
    good = True
    opts = ('--page', 'rawgame')

    def play(lines):
        trace, _, _ = script(binary, work, 0, ['rest', *lines], *opts)
        return [t for t in trace if 'wsum' in t]
    try:
        t = play(['wheel 10 4', 'wheel lift', 'run 100'])
        good &= check('An ENG_RAW game asks for the ring while it runs: a turn of 10 frames at 4 units reaches it summed (40), '
                      'clockwise positive, and no tick', bool(t) and t[-1]['ring'] == 1 and t[-1]['wsum'] == 40
                      and t[-1]['wticks'] == 0 and t[-1]['wframes'] == 10, str(t[-1:]))
        t = play(['wheel 10 -4', 'wheel lift', 'run 100'])
        good &= check('... anticlockwise it is negative', bool(t) and t[-1]['wsum'] == -40, str(t[-1:]))
        t = play(['wheel 30 12', 'wheel lift', 'run 100'])
        good &= check('... a fast turn is its travel whole, whatever ticks it makes', bool(t) and t[-1]['wsum'] == 30 * 12
                      and t[-1]['wticks'] == 0, str(t[-1:]))
        # Return's menu: the page stops asking at once, the wheel is the menu's ticks, no travel reaches the game
        t = play(['wheel 6 4', 'wheel lift', 'key return', 'run 50', 'wheel 40 4', 'wheel lift', 'run 100'])
        good &= check("Held under Return's menu the game is asked for no ring and its wheel is ticks again: the menu's row "
                      'moves, the game sees no travel',
                      bool(t) and t[-1]['paused'] == 2 and t[-1]['ring'] == 0 and t[-1]['sel'] != 0 and t[-1]['wsum'] == 24
                      and t[-1]['wticks'] == 0, str(t[-1:]))
        # Continue: it asks again, the travel counts from there
        t = play(['wheel 6 4', 'wheel lift', 'key return', 'run 50', 'key return', 'run 50', 'wheel 6 4', 'wheel lift',
                  'run 100'])
        good &= check('Continued, it asks for the ring again and the travel adds on', bool(t) and t[-1]['paused'] == 0
                      and t[-1]['ring'] == 1 and t[-1]['wsum'] == 48, str(t[-1:]))
        # a question on the card holds it too
        t = play(['wheel 6 4', 'wheel lift', 'notice ask g-1 T B Yes', 'run 200'])
        good &= check('A question on the card holds the game and the ring is not asked for', bool(t)
                      and t[-1]['paused'] == 1 and t[-1]['ring'] == 0 and t[-1]['wsum'] == 24, str(t[-1:]))
    except (RuntimeError, ValueError, KeyError) as e:
        good &= check("An ENG_RAW game's wheel", False, str(e))
    return good


def cc_vamp(binary, work):
    """Control Center on Vamp OS has no AirPlay circle (ui/page_control.c stop_shown): VampOS has no AirPlay receiver.
    The circles after it close up a cell each, the block's last cell empty; the wheel goes from Bluetooth to Car, and a
    tap where AirPlay stood today is Car's."""
    good = True
    held = []

    def svc(d):
        (d/'vamp').mkdir()
        held.append(Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [SIDE_CAPS], 'now': [PLAY_NOW]}))
    told = cc_told(work)
    lines = ['api', 'rest', 'hold return', 'rest', 'shot @open.ppm', 'tick 1', 'run 50', 'tick 1', 'run 50', 'tick 1', 'run 50',
             'touch 66 134', 'lift', 'run 100']
    try:
        trace, pics, stats, _, said = script(binary, work, 60, lines, '--page', 'home', '--api-dir', '@vamp', '--told', told,
                                         code=None, queue=True, ctl=True, before=svc)
        lit = [pics['open'].at(x + 15, y) for x, y in CIRCLES]
        good &= check("On Vamp OS Control Center has no AirPlay circle: Wi-Fi, Bluetooth / Car, Smart Wi-Fi / EQ, each a "
                      "circle lit or not, and the block's last cell empty",
                      all(c in (ACCENT, OFF) for c in lit[:5]) and lit[5] == RAISED, str(lit))
        good &= check("... the wheel goes from Bluetooth to Car (stop 3), and a tap in the second row's first cell flips Car "
                      "on (no car word on Vamp OS's stand-in: off), the sheet staying",
                      trace[-1]['sel'] == 3 and said == ['set car 1'] and stats.get('top') == 'control',
                      f"{trace[-1]['sel']} {said} {stats.get('top')}")
    except RuntimeError as e:
        good &= check('On Vamp OS Control Center opens with Return held', False, str(e))
    finally:
        for s in held:
            s.close()
    return good


def vamp_set(binary, work):
    """On Vamp OS a setting goes down the same pipe as on today's Vamp (--ctl, ui/player.c player_set), where q2gate
    takes it and writes config.ini (VampOS's docs/gate.md, The pipe): Display's Light Mode and Reduce Motion go as
    `set light 1` and `set motion 1`, with no toast and nothing to Q2SYS/1."""
    good = True
    ini = pathlib.Path(tempfile.mkdtemp(dir=work))/'config.ini'
    ini.write_text('[IPOD]\nLIGHT=0\nREDUCEMOTION=0\n')
    # Home with a song playing (Settings the eighth row) > Settings > Display > Light Mode, then Reduce Motion, by their
    # places in Vamp OS's Display (DISPLAY_VAMP; Warmth, greyed with Night Shift off, passed over)
    nav = [r.split('\t')[0] for r in DISPLAY_VAMP if not r.startswith('Warmth')]
    light, motion = nav.index('Light Mode'), nav.index('Reduce Motion')
    to = ['api', 'rest', 'tick 7', 'rest', 'key centre', 'rest', 'tick 6', 'rest', 'key centre', 'rest', f'tick {light}', 'rest']
    lines = to + ['key centre', 'run 30', 'rest', f'tick {motion - light}', 'rest', 'key centre', 'run 30', 'rest']
    held = []

    def svc(d):
        (d/'vamp').mkdir()
        held.append(Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [SIDE_CAPS], 'now': [PLAY_NOW]}))
        held.append(Service(d/'vamp/sys.sock', 'Q2SYS/1', {'caps': [SYS_CAPS], 'battery': [SYS_BATTERY], 'jack': ['jack po=0 bal=0'],
                                                            'screen': ['screen on']}))
    try:
        _, _, _, (_, _, d), said = script(binary, work, 60, lines, '--page', 'home', '--api-dir', '@vamp', '--config', ini,
                                          code=0, queue=True, ctl=True, before=svc)
        raw = (d/'trace').read_text()
        sys_sets = [x for x in held[1].lines if x.startswith('set ')]
        good &= check("On Vamp OS Light Mode and Reduce Motion go down q2ui's pipe to q2gate, no toast, nothing to Q2SYS/1",
                      said == ['set light 1', 'set motion 1'] and sys_sets == [] and 'toast=on' not in raw, f'{said} {sys_sets}')
    except RuntimeError as e:
        good &= check("On Vamp OS Display's settings go down q2ui's pipe", False, str(e))
    finally:
        for s in held:
            s.close()
    return good


# Settings > Battery on Vamp OS (ui/page_battery.c), today's Power page's rows in its order (patch/nav/rows_settings.c
# ringnav_powermanager after stock's Sleep Timer and Standby), as a config.ini with none of their keys shows them
BATTERY_ROWS = ['Sleep Timer', 'Standby', 'Standby Limit\tOff', 'Charge Limit\tOff', 'USB DAC Charging', 'Smart Wi-Fi',
                'In-Vehicle Mode', 'Battery History']
# stock's Standby page (demo 0x4d1a7c's table): Auto-standby, its note, then Auto-shutdown's four times
STANDBY_ROWS = ['Auto-standby', 'After 5 minute of idle,device will go into standby mode.', 'Auto-shutdown', '1 minute',
                '3 minutes', '5 minutes', '10 minutes']
# Q2SYS/1 `battery history`'s rows (docs/platform/system.md: `row at=SECONDS level=PERCENT`, the oldest first), an hour
# apart on a set clock, and the same on a clock never set (under 1600000000)
BH_SET = ['row at=1794826800 level=100', 'row at=1794830400 level=97', 'row at=1794834000 level=51']
BH_UNSET = ['row at=600 level=100', 'row at=4500 level=97']
NOT_YET = 'Not on VampOS yet'


class SleepStandIn:
    """Q2SYS/1's Sleep Timer as docs/platform/system.md (at test/vamp_docs.pin) gives it, as a Service answer for the
    word `sleep`: `sleep` the time left, rounded up, or `sleep off`; `sleep SECONDS` a whole number of minutes from 60
    to 86340, digits only, else `err sleep`; `sleep off` ok. left, given, is a timer running as the stand-in starts."""

    def __init__(self, left=0):
        self.until = time.monotonic() + left if left else None

    def __call__(self, line):
        arg = line[6:]
        if line == 'sleep':
            left = self.until and self.until - time.monotonic()
            return [f'sleep left={math.ceil(left)}' if left and left > 0 else 'sleep off']
        if arg == 'off':
            self.until = None
            return ['ok']
        if not arg.isdigit() or int(arg) % 60 or not 60 <= int(arg) <= 86340:
            return ['err sleep']
        self.until = time.monotonic() + int(arg)
        return ['ok']


def sleep_vamp(binary, work):
    """The Sleep Timer on Vamp OS, q2ui's own (ui/page_sleep.c) over Q2SYS/1's sleep words, against SleepStandIn (held
    to system.md's sleep transcript at the pin): opened from Settings > Playback and from Settings > Battery, no toast;
    the switch alone while no timer runs, nothing sent but `sleep`; turned on, Hours and Minutes at 0 and OK, nothing
    sent; a running timer's time left in its fields, rounded up to the minute, from `sleep`'s answer or a watch's
    `sleep left=S` alone, and a watch's `sleep end` turning it off; the fields set by the wheel and OK sending
    `sleep SECONDS` and closing the page; 0:00's OK and the switch turned off `sleep off`; `err sleep` toasting; a
    Q2SYS/1 whose caps lack sleep toasting "Not on VampOS yet" with no page and nothing sent."""
    good = True
    page = vamp_page('system')
    steps = [('>', 'Q2SYS/1'), ('<', 'Q2SYS/1 ok')]
    for b in transcripts(page) if page else []:  # the page's sleep commands, each with the answer after it
        for sent, answer in zip(b, b[1:]):
            if sent[0] == '>' and sent[1].split(' ')[0] == 'sleep' and answer[0] != '>':
                steps += [sent, answer]
    blocks = [steps] if page else []
    if not blocks or len(blocks[0]) < 4:
        print('  (no pinned Vamp OS docs here: the Sleep Timer stand-in is not checked against system.md)')
    for block in blocks:
        path = pathlib.Path(tempfile.mkdtemp(dir=work))/'sys.sock'
        svc = Service(path, 'Q2SYS/1', {'sleep': SleepStandIn()})
        try:
            said = replay(path, block)
        finally:
            svc.close()
        good &= check("The Sleep Timer stand-in holds system.md's sleep transcript at the pin", not said, said)
    sleeps = lambda lines: [x for x in lines if x.startswith('sleep')]  # noqa: E731
    try:
        home = VampGeneral(binary, work, lead=['api', 'rest']).into('Settings')
        places = {'Playback': home.into('Playback'), 'Battery': home.into('Battery')}
    except (RuntimeError, ValueError) as e:
        return check('On Vamp OS Settings > Playback and Battery are reached by their rows\' labels', False, str(e))
    for name, at in list(places.items()):
        _, _, d, _, _, _ = at.run(['rows @rows.txt'])
        to = row_ticks(dumped(d, 'rows.txt'), 'Sleep Timer') + ['key centre', 'api', 'rest']
        _, stats, d, said, lines, _ = at.run(to + ['rows @rows.txt'], sys={'sleep': SleepStandIn()})
        good &= check(f"{name}'s Sleep Timer opens q2ui's page with no timer running: the switch alone, off; no toast, "
                      'only `sleep` asked', dumped(d, 'rows.txt') == ['Sleep Timer']
                      and not stats.get('toast_text') and sleeps(lines) == ['sleep'] and not said,
                      f"{dumped(d, 'rows.txt')} {stats.get('toast_text')!r} {sleeps(lines)}")
        if name == 'Playback':
            places['into'] = (at, to, dumped(at.run(['rows @rows.txt'])[2], 'rows.txt'))
    at, to, playback = places['into']
    fields = ['Sleep Timer', 'Hours\t0', 'Minutes\t0', 'OK']
    run = lambda lines, **sys: at.run(to + lines, sys={'sleep': SleepStandIn(), **sys})  # noqa: E731
    _, stats, d, _, lines, _ = run(['key centre', 'run 100', 'rows @rows.txt'])
    good &= check('Turned on, Hours and Minutes at 0 and OK under it, nothing sent but the first `sleep`',
                  dumped(d, 'rows.txt') == fields and sleeps(lines) == ['sleep'], f"{dumped(d, 'rows.txt')} {sleeps(lines)}")
    _, stats, d, _, lines, _ = run(['key centre', 'run 100', 'tick 1', 'rest', 'key centre', 'run 50', 'tick 1', 'run 250',
                                    'key centre', 'run 50', 'tick 1', 'rest', 'key centre', 'run 50', 'tick 1', 'run 250',
                                    'tick 1', 'run 250', 'key centre', 'run 50', 'tick 1', 'rest', 'key centre', 'api', 'rest',
                                    'rows @rows.txt'])
    good &= check('Hours set to 1 and Minutes to 2 by the wheel, OK sends `sleep 3720` and the page closes onto Playback',
                  sleeps(lines)[:2] == ['sleep', 'sleep 3720'] and dumped(d, 'rows.txt') == playback and not stats.get('toast_text'),
                  f"{sleeps(lines)} {dumped(d, 'rows.txt')[:3]} {stats.get('toast_text')!r}")
    _, stats, d, _, lines, _ = run(['key centre', 'run 100', 'tick 3', 'rest', 'key centre', 'api', 'rest'])
    good &= check("0:00's OK sends `sleep off` (stock's 0:00 never ends)", sleeps(lines)[:2] == ['sleep', 'sleep off'], str(sleeps(lines)))
    # a timer running: its time left from `sleep`'s answer, or from the watch's line alone
    _, _, d, _, _, _ = at.run(to + ['rows @rows.txt'], sys={'sleep': SleepStandIn(5390)})
    good &= check("A timer with 5390 s left opens on, its fields 1 and 29 (the minutes rounded down, as today's page shows "
                  'the time left)', dumped(d, 'rows.txt') == ['Sleep Timer', 'Hours\t1', 'Minutes\t29', 'OK'], str(dumped(d, 'rows.txt')))
    _, _, d, _, _, _ = at.run(to + ['rows @rows.txt'], sys={'sleep': SleepStandIn(5459)})
    good &= check('... and 5459 s (90.98 minutes) opens on 1 and 30, never 31',
                  dumped(d, 'rows.txt') == ['Sleep Timer', 'Hours\t1', 'Minutes\t30', 'OK'], str(dumped(d, 'rows.txt')))
    _, _, d, _, _, _ = at.run(to + ['rows @rows.txt'], sys={'sleep': [], 'watch': ['ok', 'sleep left=600']})
    good &= check("With `sleep` answering nothing, the watch's `sleep left=600` alone shows the switch on at 0:10",
                  dumped(d, 'rows.txt') == ['Sleep Timer', 'Hours\t0', 'Minutes\t10', 'OK'], str(dumped(d, 'rows.txt')))
    _, _, d, _, _, _ = at.run(to + ['rows @rows.txt'], sys={'sleep': [], 'watch': ['ok', 'sleep left=600', 'sleep end']})
    good &= check("... and a watch's `sleep end` after it turns the switch off", dumped(d, 'rows.txt') == ['Sleep Timer'],
                  str(dumped(d, 'rows.txt')))
    _, _, d, _, lines, _ = at.run(to + ['key centre', 'api', 'rest', 'rows @rows.txt'], sys={'sleep': SleepStandIn(600)})
    good &= check('The switch turned off on a running timer sends `sleep off` and leaves the switch alone',
                  sleeps(lines)[:2] == ['sleep', 'sleep off'] and dumped(d, 'rows.txt') == ['Sleep Timer'],
                  f"{sleeps(lines)} {dumped(d, 'rows.txt')}")
    _, stats, _, _, lines, _ = run(['key centre', 'run 100', 'tick 1', 'rest', 'key centre', 'run 50', 'tick 1', 'run 250',
                                    'key centre', 'run 50', 'tick 2', 'rest', 'key centre', 'api', 'rest'],
                                   sleep=lambda line: ['err sleep'] if line != 'sleep' else ['sleep off'])
    good &= check('An `err sleep` toasts "Couldn\'t set the Sleep Timer"', stats.get('toast_text') == "Couldn't set the Sleep Timer",
                  f"{stats.get('toast_text')!r} {sleeps(lines)}")
    _, stats, d, said, lines, _ = at.run(to + ['rows @rows.txt'], sys={'caps': [SYS_CAPS.replace(' sleep', '')]})
    good &= check(f'A Q2SYS/1 without sleep in caps toasts "{NOT_YET}", opens nothing and sends no sleep word',
                  stats.get('toast_text') == NOT_YET and dumped(d, 'rows.txt') == playback and not sleeps(lines),
                  f"{stats.get('toast_text')!r} {dumped(d, 'rows.txt')[:3]} {sleeps(lines)}")
    return good


def bh_readout(at, level, h24=True):
    """Battery History's readout of a row, as patch/battery.c bh_readout words it: "Nov 16, 15:10 · 51%" (the status
    row's 24-hour form, or "3:10 PM" in 12), "+1:15 · 97%" since the first row on a clock never set"""
    t = time.localtime(at)
    mon = time.strftime('%b', t)
    if h24:
        return f'{mon} {t.tm_mday}, {t.tm_hour:02d}:{t.tm_min:02d} · {level}%'
    return f'{mon} {t.tm_mday}, {(t.tm_hour + 11) % 12 + 1}:{t.tm_min:02d} {"AM" if t.tm_hour < 12 else "PM"} · {level}%'


def battery_vamp(binary, work):
    """Settings > Battery on Vamp OS, q2ui's own (ui/page_battery.c), matching today's Power page: its rows and values
    from config.ini, the landed settings down q2ui's pipe to q2gate as VampOS's docs/gate.md (The pipe) words them
    (`set standbylimit`, `set chargelimit`, `set dacharge`, `set smart`, `set carmode`, `set standby`, `set autooff`),
    Sleep Timer opening its page (sleep_vamp); the Standby page's Auto-standby and
    Auto-shutdown, either-or as stock's; Battery History from Q2SYS/1 `battery history` and the watch's `history`
    lines: its readout, the wheel along the readings, a clock never set, an empty history and a new one begun; and
    In-Vehicle Mode's countdown from the watch's `carmode off left=N`, its Cancel and `carmode cancelled`."""
    good = True
    held = []

    def services(history, config='', watch=('ok',)):
        def svc(d):
            (d/'vamp').mkdir()
            (d/'config.ini').write_text('[IPOD]\nLIGHT=0\n' + config)
            held.append(Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [SIDE_CAPS], 'now': [PLAY_NOW]}))
            held.append(Service(d/'vamp/sys.sock', 'Q2SYS/1', {'caps': [SYS_CAPS], 'battery': [SYS_BATTERY], 'jack': ['jack po=0 bal=0'],
                                                                'screen': ['screen on'], 'battery history': history,
                                                                'watch': list(watch)}))
        return svc

    def run(lines, history=('ok',), config='', code=0, watch=('ok',), opts=(), nav=True):
        """q2ui on Vamp OS at Settings > Battery (reached by its labels), then lines: (trace, stats, folder, said, Q2SYS/1's lines)"""
        held.clear()
        try:
            trace, _, stats, (_, _, d), said = script(binary, work, 60, (lead if nav else []) + lines, '--page',
                                                      'home', '--api-dir', '@vamp', *opts, code=code, queue=True, ctl=True, before=services(list(history), config, watch))
            return trace, stats, d, said, list(held[1].lines)
        finally:
            for s in held:
                s.close()

    def dumped(d, name):
        return (d/name).read_text().splitlines() if (d/name).exists() else []

    def to(label, rows=BATTERY_ROWS):
        """the wheel's ticks from the page's first row to the row of that title"""
        return f'tick {[r.split(chr(9))[0] for r in rows].index(label)}'

    # Home with a song playing, then Settings, then Battery, each found by its title in a dump of the rows
    lead = ['api', 'rest']
    try:
        _, _, _, (_, _, d) = script(binary, work, 60, lead + ['rows @home.txt'], '--page', 'home', '--api-dir', '@vamp',
                                    queue=True, before=services(['ok']))
        home = [r.split('\t')[0] for r in dumped(d, 'home.txt')]
        for s in held:
            s.close()
        lead += [f'tick {home.index("Settings")}', 'rest', 'key centre', 'rest']
        _, _, _, (_, _, d) = script(binary, work, 60, lead + ['rows @set.txt'], '--page', 'home', '--api-dir', '@vamp',
                                    queue=True, before=services(['ok']))
        sets = [r.split('\t')[0] for r in dumped(d, 'set.txt')]
        for s in held:
            s.close()
        lead += [f'tick {sets.index("Battery")}', 'rest', 'key centre', 'rest']
    except (RuntimeError, ValueError) as e:
        return check("On Vamp OS Home > Settings > Battery is reached by its rows' titles", False, str(e))

    # the page, its rows and values, and the captions under the selected row
    trace, stats, d, said, _ = run(['rows @rows.txt', 'captions @caps.txt'])
    good &= check("On Vamp OS Settings > Battery is q2ui's own page: today's Power rows in its order, nothing asked of demo, "
                  'no toast', dumped(d, 'rows.txt') == BATTERY_ROWS and not (d/'ask').exists() and not stats.get('toast_text')
                  and said == [], f'{dumped(d, "rows.txt")} {stats.get("toast_text")!r} {said}')
    caps = dict(zip([r.split('\t')[0] for r in BATTERY_ROWS], dumped(d, 'caps.txt')))
    good &= check("Its captions are today's where Vamp OS does the same (sysd.md: Standby Limit, Charge Limit's 80% and 75%, "
                  "In-Vehicle Mode's power tie), and Smart Wi-Fi's 5 minutes without today's AirPlay and Car Remote holds, "
                  "which q2netd has not", caps.get('Charge Limit') == 'Stops charging at 80%, starts again at 75%'
                  and caps.get('Smart Wi-Fi') == 'Turns Wi-Fi off after 5 minutes when nothing needs it'
                  and caps.get('In-Vehicle Mode') == 'Plays at power-on, shuts down when unplugged'
                  and caps.get('Standby Limit') == 'Shuts down a Q2 left in Standby this long', str(caps))
    _, _, d, _, _ = run(['rows @rows.txt'], config='[Q2POD]\nCHARGELIMIT=1\nSTANDBYLIMIT=2\n')
    shown = dumped(d, 'rows.txt')
    good &= check("Charge Limit and Standby Limit show config.ini's values, 80% and 8h",
                  shown[2:4] == ['Standby Limit\t8h', 'Charge Limit\t80%'], str(shown))

    # the landed settings, each its exact line down the pipe, twice to come back
    for label, word, a, b in (('Charge Limit', 'chargelimit', 1, 0), ('Smart Wi-Fi', 'smart', 1, 0), ('In-Vehicle Mode', 'carmode', 1, 0),
                              ('Standby Limit', 'standbylimit', 1, 2), ('USB DAC Charging', 'dacharge', 0, 1)):
        _, stats, _, said, _ = run([to(label), 'rest', 'key centre', 'run 50', 'key centre', 'run 50'])
        good &= check(f"{label}'s Centre sends `set {word} {a}`, then `set {word} {b}`, to q2gate's pipe, no toast",
                      said == [f'set {word} {a}', f'set {word} {b}'] and not stats.get('toast_text'), str(said))
    _, _, _, on, _ = run([to('USB DAC Charging'), 'rest', 'key centre', 'run 50'], config='[PLAYSET]\nUSBDAC_CHARGE=0\n')
    _, _, _, said, _ = run([to('USB DAC Charging'), 'rest', 'key centre', 'run 50'], config='[PLAYSET]\nUSBDAC_CHARGE=0\n[Q2POD]\nDACCHARGEOWN=1\n')
    good &= check("USB DAC Charging is On while stock's USBDAC_CHARGE=0 is not the owner's (no DACCHARGEOWN), so its Centre "
                  "sends `set dacharge 0`; the owner's 0 is Off, its Centre `set dacharge 1`",
                  on == ['set dacharge 0'] and said == ['set dacharge 1'], f'{on} {said}')
    # Sleep Timer: q2ui's page over Q2SYS/1's sleep words, its own run (sleep_vamp)

    # Standby: Auto-standby and Auto-shutdown's times, either-or (docs/manual/guide.html), each as gate.md words it
    into = [to('Standby'), 'rest', 'key centre', 'rest']
    _, _, d, said, _ = run(into + ['rows @rows.txt'])
    good &= check("Standby opens stock's choices: Auto-standby, its note, Auto-shutdown and its four times",
                  dumped(d, 'rows.txt') == STANDBY_ROWS and said == [], str(dumped(d, 'rows.txt')))
    picks = [r for r in STANDBY_ROWS if r[0].isdigit() or r == 'Auto-standby']  # the note and the heading are passed over
    lines = into + ['key centre', 'run 50', f'tick {picks.index("5 minutes")}', 'rest', 'key centre', 'run 50',
                    'key centre', 'run 50']
    _, _, _, said, _ = run(lines, config='[SYSSET]\nSAVEPOWERMODE=2\n')
    good &= check('With Auto-shutdown on 3 minutes, Auto-standby turns it off (`set standby 1`, `set autooff 0`); 5 minutes '
                  'then turns Auto-standby off (`set autooff 3`, `set standby 0`); 5 minutes again turns it off',
                  said == ['set standby 1', 'set autooff 0', 'set autooff 3', 'set standby 0', 'set autooff 0'], str(said))
    _, _, _, said, _ = run(into + ['key centre', 'run 50', 'key centre', 'run 50'])
    good &= check('Auto-standby alone goes on and off, nothing else sent', said == ['set standby 1', 'set standby 0'], str(said))

    # Battery History from Q2SYS/1
    hist = [to('Battery History'), 'rest', 'key centre', 'api', 'rest']

    now = ('--clock-at', '1794837600')  # an hour after the last row: the axis's three rows at 0, 1/3 and 2/3 of the plot

    def last(trace):
        return next((t for t in reversed(trace) if 'bh' in t), {})

    trace, _, d, _, sys_lines = run(hist + ['shot @graph.ppm', 'tick -1', 'rest'], history=BH_SET + ['ok'], opts=now)
    pages = [t for t in trace if 'bh' in t]
    first = pages[-2] if len(pages) > 1 else {}
    good &= check("Battery History asks Q2SYS/1 `battery history` and reads its three rows, the newest the reading, "
                  "\"Mon D, HH:MM · 51%\" in the status row's 24-hour form",
                  'battery history' in sys_lines and first.get('bh') == 3 and
                  first.get('read') == bh_readout(1794834000, 51).replace(' ', '_'), f'{first}')
    good &= check('The wheel back a tick reads the row before', last(trace).get('read') == bh_readout(1794830400, 97).replace(' ', '_'),
                  str(last(trace)))
    pic = Picture(d/'graph.ppm') if (d/'graph.ppm').exists() else None
    tone = sum(1 for y in range(84, 228) for x in range(80, 352) if pic and pic.at(x, y) == (0xc8, 0x4c, 0x50))
    good &= check("The level is drawn as steps in the accent's light tone in the plot (x 80 to 351, y 84 to 226), the reading's "
                  'white dot on the last step, two thirds along', tone > 200 and pic.at(260, 154) == (255, 255, 255)
                  and pic.at(80 + 271 - 1, 154) != (255, 255, 255), f'{tone} {pic.at(260, 154) if pic else None}')
    trace, _, _, _, _ = run(hist, history=BH_SET + ['ok'], config='[SYSSET]\nTIME24H=0\n', opts=now)
    good &= check("With 24-hour time off the readout is the 12-hour form, AM or PM", last(trace).get('read') ==
                  bh_readout(1794834000, 51, h24=False).replace(' ', '_'), str(last(trace)))
    trace, _, _, _, _ = run(hist, history=BH_UNSET + ['ok'])
    good &= check('Rows a clock never set stamped (at under 1600000000) read as the time since the first: "+1:05 · 97%"',
                  last(trace).get('read') == '+1:05_·_97%' and last(trace).get('bh') == 2, str(last(trace)))
    trace, _, d, _, _ = run(hist + ['shot @empty.ppm'], history=['ok'])
    pic = Picture(d/'empty.ppm') if (d/'empty.ppm').exists() else None
    note = sum(1 for y in range(158, 184) for x in range(100, 276) if pic and pic.at(x, y)[0] >= 0x80
               and pic.at(x, y)[0] == pic.at(x, y)[1] == pic.at(x, y)[2] and pic.at(x, y)[0] <= 0xab)
    tone = sum(1 for y in range(84, 228) for x in range(80, 352) if pic and pic.at(x, y) == (0xc8, 0x4c, 0x50))
    good &= check('An empty history (`ok` alone) shows "Unplug to start" in Text Secondary mid-page and no graph',
                  last(trace).get('bh') == 0 and note > 20 and tone == 0, f'{last(trace)} {note} {tone}')
    trace, _, _, _, _ = run(hist, history=BH_SET + ['ok', 'history at=1794837600 level=100 rows=1'])
    good &= check('A watch line `history ... rows=1` begins a new history: one row, its level the reading',
                  last(trace).get('bh') == 1 and last(trace).get('read') == bh_readout(1794837600, 100).replace(' ', '_'),
                  str(last(trace)))
    trace, _, _, _, _ = run(hist, history=BH_SET + ['ok', 'history at=1794837600 level=40 rows=4'])
    good &= check("A watch line with the next count adds its row, and the newest stays the reading",
                  last(trace).get('bh') == 4 and last(trace).get('read') == bh_readout(1794837600, 40).replace(' ', '_'),
                  str(last(trace)))
    trace, stats, _, said, sys_lines = run(hist + ['key centre', 'run 50'], history=BH_SET + ['ok'], opts=now)
    good &= check(f'Share Log has no LocalSend on Vamp OS: Centre toasts "{NOT_YET}" and sends nothing',
                  stats.get('toast_text') == NOT_YET and said == [] and sys_lines.count('battery history') == 1, str(said))

    # In-Vehicle Mode's power tie: q2sysd's watch counts the shutdown down with no cable (sysd.md In-Vehicle Mode), and
    # the card shows it as today's autoshutdown_dialog does, its Cancel the mode turned off; on whatever page is up (Home
    # here: the card counts its ten seconds down meanwhile, so no `rest`, which waits for it)
    trace, stats, _, said, _ = run(['api', 'run 200'], watch=['ok', 'carmode off left=10'], nav=False)
    good &= check("`carmode off left=10` puts today's shutdown countdown on the card: In-Vehicle Mode, Shutdown, Cancel",
                  stats.get('card', '').startswith('q2ui-') and said == [], f'{stats.get("card")!r} {said}')
    trace, stats, _, said, _ = run(['api', 'run 200', 'key centre', 'run 600'], watch=['ok', 'carmode off left=10'], nav=False)
    good &= check("Its Cancel turns In-Vehicle Mode off (`set carmode 0`), which ends q2sysd's count, and the card goes",
                  said == ['set carmode 0'] and not stats.get('card'), f'{stats.get("card")!r} {said}')
    trace, stats, _, said, _ = run(['api', 'run 200'], watch=['ok', 'carmode off left=10', 'carmode cancelled'], nav=False)
    good &= check('`carmode cancelled` (the cable back, or the mode off) takes the card away, nothing sent',
                  not stats.get('card') and said == [], f'{stats.get("card")!r} {said}')

    # the stand-ins and the words against VampOS's docs at the pin (test/vamp_docs.pin)
    page = vamp_page('system')
    gate = git('show', f'{vamp_pin()}:docs/gate.md').stdout if page else ''
    if page:
        good &= check("The stand-in's rows and events have system.md's shapes, and gate.md has each set word the page sends",
                      all(re.fullmatch(r'row at=[0-9]+ level=[0-9]+', r) for r in BH_SET + BH_UNSET)
                      and '`row at=SECONDS level=PERCENT`' in page and '`history at=SECONDS level=PERCENT rows=N`' in page
                      and 'battery-history' in SYS_CAPS
                      and '`carmode off left=10` and `carmode cancelled`' in page
                      and all(w in gate for w in ('`set chargelimit 0\\|1`', '`standby 0\\|1`', '`autooff` (0 to 4)',
                                                  '`carmode 0\\|1`', '`standbylimit` (0 to 3)', '`dacharge 0\\|1`',
                                                  '`set smart 0\\|1`')), '')
    return good


def library_media(binary, work):
    """The Library's Podcasts and Audiobooks rows, as the payload's (patch/home.c, media_find): each only while the card
    holds its folder, named so in any case, in demo's default order after Most Played, and Centre on one asks demo
    for its folder page by the payload's opener (patch/q2ui_gate.c)."""
    good = True
    home = ('--page', 'home')
    card = pathlib.Path(tempfile.mkdtemp(dir=work))
    (card/'podcasts').mkdir()
    (card/'AUDIOBOOKS').mkdir()
    (card/'Audiobooks.txt').write_text('')  # a file, not a folder: not its row
    _, _, _, (_, _, d) = script(binary, work, 60, ['rest', 'key centre', 'rest', 'rows @rows.txt'], *home, '--card', card, queue=True)
    rows = (d/'rows.txt').read_text().splitlines() if (d/'rows.txt').exists() else []
    good &= check("With the card's Podcasts and Audiobooks folders (any case), the Library has their rows after Most Played",
                  rows[-3:] == ['Most Played', 'Podcasts', 'Audiobooks'], str(rows))
    bare = pathlib.Path(tempfile.mkdtemp(dir=work))
    (bare/'Podcasts.mp3').write_text('')
    _, _, _, (_, _, d) = script(binary, work, 60, ['rest', 'key centre', 'rest', 'rows @rows.txt'], *home, '--card', bare, queue=True)
    rows = (d/'rows.txt').read_text().splitlines() if (d/'rows.txt').exists() else []
    good &= check('without those folders, neither row', rows[-1:] == ['Most Played'] and 'Podcasts' not in rows, str(rows))
    for ticks, page in ((9, 'podcasts_page'), (10, 'audiobooks_page')):
        _, _, _, (sent, _, d) = script(binary, work, 60, ['rest', 'key centre', 'rest', f'tick {ticks}', 'rest', 'key centre', 'run 100'],
                                       *home, '--card', card, code=3, queue=True)
        asked = (d/'ask').read_text() if (d/'ask').exists() else ''
        good &= check(f"Centre on its row asks demo for {page}", asked == page + '\n' and sent == [], repr(asked))
    return good


def now_cycle(binary, work, home):
    """Now Playing's Centre is demo's iPod Centre cycle (patch/nav/now_playing.c np_centre): a press scrubs, the wheel
    moving the place 5 s a tick (more on a fast spin) with a playing song following it at most every 200 ms; the next
    press seeks there and rings Shuffle; the wheel walks Shuffle, Repeat and the heart, staying at the ends; Centre
    steps the ringed one down the queue ("mode"); 3 s with no key or Return ends the cycle; a radio leaves only the
    heart. Centre never plays or pauses: that is the Play/Pause key's. A second press within 250 ms of the one that
    started the scrub is the double that turns the screen off, so presses meant as two are 300 ms apart."""
    good = True
    words = lambda sent: [line.split(' ', 1)[1] for line in sent]  # noqa: E731
    to_now = ['rest', 'key centre', 'rest']
    # slow ticks (300 ms apart, each heard), then a fast spin of 6: 1, 1, 1 steps until 100 ms of spin, then 2 and more
    lines = to_now + ['key centre', 'run 50', 'tick 1', 'run 300', 'tick 1', 'run 300', 'tick -1', 'run 300']
    trace, _, _, (sent, _, _) = script(binary, work, 60, lines, *home, now=NOW, queue=True)
    good &= check('Centre starts the scrub at the song\'s place, each slow tick moves it 5 s and a playing song follows',
                  trace[-1]['scrub'] == 1 and trace[-1]['to'] == 19 and words(sent) == ['seek 19', 'seek 24', 'seek 19'],
                  f"{trace[-1]} {sent}")
    trace, _, _, (sent, _, _) = script(binary, work, 60, to_now + ['key centre', 'run 50'] + ['tick 1', 'run 30'] * 8,
                                       *home, now=NOW, queue=True)
    good &= check('a fast spin steps further each tick (patch/navigation.c ramp: 1 until 100 ms, then 2 and up)',
                  trace[-1]['to'] > 14 + 8 * 5, str(trace[-1]))
    lines = to_now + ['key centre', 'run 50', 'tick 2', 'run 50', 'key centre', 'run 50', 'tick 1', 'run 50', 'tick 1',
                      'run 50', 'tick 1', 'run 50', 'tick -1', 'run 50', 'key centre', 'run 50', 'key return', 'run 50']
    trace, _, _, (sent, _, _) = script(binary, work, 60, lines, *home, now=NOW, queue=True)
    stages = [int(t['stage']) for t in trace if 'stage' in t]  # Home's lines first
    good &= check("the next Centre seeks there and rings Shuffle; ticks walk Repeat, the heart and stay; Centre steps "
                  "Repeat Off to All; Return ends the ring and the page stays",
                  words(sent)[-2:] == ['seek 24', 'mode -1 2'] and 'toggle' not in words(sent) and 1 in stages
                  and stages[-1] == 0 and 3 in stages and trace[-1]['scrub'] == 0, f'{sent} {sorted(set(stages))}')
    # repeat All steps to One, then Off; shuffle on goes off
    for now, ticks, want in ((NOW.replace('id=5', 'id=5\nrepeat=2'), 1, 'mode -1 1'), (NOW.replace('id=5', 'id=5\nrepeat=1'), 1, 'mode -1 0'),
                             (NOW.replace('id=5', 'id=5\nshuffle=1'), 0, 'mode 0 -1'), (NOW.replace('id=5', 'id=5\nliked=0'), 2, 'like 5'),
                             (NOW.replace('id=5', 'id=5\nliked=1'), 2, 'like 5')):
        _, _, _, (sent, _, _) = script(binary, work, 60, to_now + ['key centre', 'run 300', 'key centre', 'run 50'] +
                                       ['tick 1', 'run 50'] * ticks + ['key centre', 'run 50'], *home, now=now, queue=True)
        good &= check(f'Centre on the ring steps it: {want}', words(sent)[-1:] == [want], str(sent))
    trace, _, _, (sent, _, _) = script(binary, work, 60, to_now + ['key centre', 'run 3100'], *home, now=NOW, queue=True)
    good &= check('3 s with no key ends a scrub the wheel never moved, seeking nothing',
                  trace[-1]['scrub'] == 0 and trace[-1]['stage'] == 0 and sent == [], f'{trace[-1]} {sent}')
    trace, _, _, _ = script(binary, work, 60, to_now + ['key centre', 'run 300', 'key centre', 'run 50', 'run 3100'], *home,
                            now=NOW, queue=True)
    good &= check('and a ring with no key goes after 3 s too', trace[-1]['stage'] == 0, str(trace[-1]))
    trace, _, _, (sent, _, _) = script(binary, work, 60, to_now + ['key centre', 'run 300', 'key centre', 'run 50', 'tick -1',
                                                                   'run 50'], *home, now=NOW + 'radio=1\n', queue=True)
    good &= check('while a radio plays the ring stands on the heart alone', trace[-1]['stage'] == 3, str(trace[-1]))
    # the screen off as demo's (np_centre): Centre held 400 ms (short of More's 600) with no scrub, or a second press within
    # 250 ms of the release that started a scrub with the wheel still; neither seeks, both end the cycle
    for name, keys, off, scrub in (('held 450 ms', ['down centre', 'run 450', 'up centre'], True, 0),
                                   ('held 300 ms', ['down centre', 'run 300', 'up centre'], False, 1),
                                   ('pressed twice 100 ms apart', ['key centre', 'run 100', 'key centre'], True, 0),
                                   ('pressed twice 300 ms apart', ['key centre', 'run 300', 'key centre'], False, 0),
                                   ('pressed twice, the wheel turned between', ['key centre', 'run 30', 'tick 1', 'key centre'], False, 0),
                                   ('held 450 ms while scrubbing', ['key centre', 'run 300', 'tick 1', 'down centre', 'run 450', 'up centre'],
                                    False, 0)):
        trace, _, _, (sent, _, _), said = script(binary, work, 60, to_now + keys + ['run 50'], *home, now=NOW, queue=True, ctl=True)
        rang = trace[-1]['stage'] != 0
        good &= check(f"Now Playing's Centre {name}: " + ('the screen off, unseeked, the cycle ended' if off else 'no screen off'),
                      (said == ['screenoff']) == off and (not off or ('seek' not in ' '.join(sent) and not rang)) and
                      trace[-1]['scrub'] == scrub, f'{said} {sent} {trace[-1]}')
    _, pics, _ = script(binary, work, 60, to_now + ['key centre', 'run 50', 'tick 2', 'run 50', 'shot @scrub.ppm'], *home,
                        now=NOW, queue=True)[:3]
    # a radio plays: demo's pill, 92 x 34 in the accent between x 112 and 204 (patch/np_bar.c np_modes), grown in 200 ms
    _, radio, _ = script(binary, work, 60, to_now + ['run 300', 'shot @r.ppm'], *home, now=NOW + 'radio=1\n')
    _, plain, _ = script(binary, work, 60, to_now + ['run 300', 'shot @r.ppm'], *home, now=NOW)
    pill = [radio['r'].at(x, 286) for x in (116, 200)] + [radio['r'].at(158, 271)]
    good &= check("while a radio plays its button is demo's pill in the accent, 112 to 204 across, 34 high",
                  pill == [ACCENT] * 3 and radio['r'].at(110, 286) != ACCENT and plain['r'].at(116, 286) != ACCENT, str(pill))
    # 24 s of 180 on the bar from x 24, 327 px long: the knob's 14 px white disc centred on the fill's end
    kx = round(24 + 4 + (327 - 4) * 24 / 180)
    good &= check("the scrub shows demo's white knob on the fill's end", pics['scrub'].at(kx, 231) == (255, 255, 255)
                  and pics['scrub'].at(kx + 9, 231) != (255, 255, 255), str(pics['scrub'].at(kx, 231)))
    return good


def art_key(artist, album):
    """patch/coverflow.c tags_key: the name of an album's thumbnail in Cover Flow's folder."""
    def fnv(h, text):
        for b in text.encode():
            h = (h ^ b) * 16777619 & 0xffffffff
        return h * 16777619 & 0xffffffff
    return fnv(fnv(2166136261, artist), album)


def playlists(binary, work, home):
    """Library > Playlists (ui/page_library.c): stock's table playlist, On-The-Go first while it has songs, then the
    lists in the order made; a list's songs in its own order, and Centre plays them from the row."""
    def made(d):
        db = sqlite3.connect(d/'library.db')
        songs = db.execute('select id, fileurl from songtable order by name collate nocase desc limit 3').fetchall()
        db.execute("insert into playlist(id, filename) values (1, 'Road')")
        for k, (_, url) in enumerate(songs):  # the songs in reverse title order: not the library's
            db.execute('insert into playlist(id, cd_num, fileurl) values (?, 1, ?)', (101 + k, url))
        db.execute('insert into playlist(id, cd_num, fileurl) values (110, 100, ?)', (songs[0][1],))
        db.commit()
        return [str(i) for i, _ in songs]
    # script() makes its own folder: its library is made-up the same every time, so the ids are known from a probe
    want = made(folder(work, 60))
    lines = ['rest', 'key centre', 'rest', 'tick 1', 'rest', 'key centre', 'rest', 'tick 1', 'rest', 'key centre', 'rest',
             'tick 1', 'rest', 'key centre', 'run 200']
    d = folder(work, 60)
    made(d)
    _, _, _, (sent, ids, _) = script(binary, work, 60, lines, *home, '--db', d/'library.db', queue=True)
    return check("Playlists lists On-The-Go and then Road; Centre on Road's second song plays Road's songs in its order from it",
                 len(sent) == 1 and sent[0].split()[1:3] == ['play', '1'] and ids == want, f'{sent} {ids} for {want}')


def genres_recent(binary, work, home):
    """Library > Genres and Recently Added (ui/page_library.c, ui/lib.c), q2ui's own from stock's songtable: the
    genres (its style) by name, case folded, the songs with none last as demo's Unknown row (patch: getAllGenre's
    trailing id -1); a genre's songs by title with each artist inline, as demo shows a genre's songs on Songs' page;
    Recently Added every song, the newest the scan found first and songs of one second in the list's order (demo's
    getAllMusic(3), time_create descending over its index); Centre plays the list from the row."""
    good = True
    styles = ('Rock', 'jazz', 'Ambient', '')

    def made(d):
        db = sqlite3.connect(d/'library.db')
        ids = [i for (i,) in db.execute('select id from songtable order by id')]
        for i in ids:  # times out of id order, with pairs of one second
            db.execute('update songtable set style = ?, time_create = ? where id = ?', (styles[i % 4], 1794857326 + (i * 37) % 23, i))
        db.commit()
        jazz = [str(i) for (i,) in db.execute("select id from songtable where style = 'jazz' order by name collate nocase, id")]
        recent = [str(i) for (i,) in db.execute('select id from songtable order by time_create desc, id')]
        return jazz, recent
    jazz, recent = made(folder(work, 60))  # the made-up library is the same every time
    lib = ['rest', 'key centre', 'rest']  # Home > Library

    def run(lines):
        d = folder(work, 60)
        made(d)
        _, _, _, (sent, ids, d) = script(binary, work, 60, lines, *home, '--db', d/'library.db', queue=True)
        rows = [r.split('\t')[0] for r in (d/'rows.txt').read_text().splitlines()] if (d/'rows.txt').exists() else []
        laid = [r.split('\t') for r in (d/'layout.txt').read_text().splitlines()] if (d/'layout.txt').exists() else []
        return sent, ids, rows, laid
    sent, _, rows, _ = run(lib + ['tick 4', 'rest', 'key centre', 'rest', 'rows @rows.txt'])
    good &= check('Genres lists each genre once by name, case folded, and the songs with none last as Unknown Genre',
                  rows == ['Ambient', 'jazz', 'Rock', 'Unknown Genre'], str(rows))
    sent, ids, rows, laid = run(lib + ['tick 4', 'rest', 'key centre', 'rest', 'tick 1', 'rest', 'key centre', 'rest', 'rows @rows.txt',
                                       'layout @layout.txt', 'key centre', 'run 200'])
    inline = [float(r[2].split()[1]) > 0 for r in laid]
    good &= check("a genre's songs by title, each with its artist inline; Centre on the first plays the genre's songs from it",
                  len(sent) == 1 and ids == jazz and len(rows) == len(jazz) and inline and all(inline), f'{sent} {ids} for {jazz} {inline}')
    sent, ids, rows, _ = run(lib + ['tick 7', 'rest', 'key centre', 'rest', 'rows @rows.txt', 'key centre', 'run 200'])
    good &= check('Recently Added lists every song, the newest first and one second\'s songs in id order; Centre plays them from the row',
                  len(sent) == 1 and ids == recent and len(rows) == 60, f'{sent} {ids[:6]} for {recent[:6]} {len(rows)}')
    return good


def display(binary, work, home):
    """Settings > Display, q2ui's own (ui/page_display.c): Light Mode and Reduce Motion as config.ini has them, set
    through demo, and applied when demo writes the file; the rest of demo's Display page by its path."""
    good = True
    ini = pathlib.Path(tempfile.mkdtemp(dir=work))/'config.ini'
    ini.write_text('[IPOD]\nLIGHT=0\nREDUCEMOTION=0\n')
    to = ['rest', 'tick 6', 'rest', 'key centre', 'rest', 'tick 6', 'rest', 'key centre', 'rest', 'tick 1', 'rest']  # Home > Settings > Display, Light Mode
    lines = to + ['key centre', 'run 100', 'key centre', 'run 100', 'tick 1', 'rest', 'key centre', 'run 100']
    _, _, _, (sent, _, _), said = script(binary, work, 60, lines, *home, '--config', ini, queue=True, ctl=True)
    good &= check('Light Mode goes Off to On, then on to Auto before demo has written it; Reduce Motion goes on, each '
                  "down q2ui's own pipe and none down the queue", said == ['set light 1', 'set light 2', 'set motion 1'] and sent == [],
                  f'{said} {sent}')
    _, _, _, (sent, _, d) = script(binary, work, 60, to + ['tick 6', 'rest', 'key centre', 'run 100'], *home, '--config', ini, code=3, queue=True)
    asked = (d/'ask').read_text() if (d/'ask').exists() else ''
    good &= check("its last row opens the rest of demo's Display page", asked == 'systemset/display_page\n', repr(asked))
    # the song rows' options after Warmth (greyed with Night Shift off, so passed over), as config.ini has them, each
    # Centre the next value down q2ui's pipe
    (ini.parent/'songs.ini').write_text('[IPOD]\nLIGHT=0\nSONGARTIST=3\nSONGLENGTH=1\n')
    lines = to + ['tick 4', 'rest', 'rows @rows.txt', 'key centre', 'run 100', 'key centre', 'run 100', 'tick 1', 'rest', 'key centre', 'run 100']
    _, _, _, (_, _, d), said = script(binary, work, 60, lines, *home, '--config', ini.parent/'songs.ini', queue=True, ctl=True)
    shown = (d/'rows.txt').read_text().splitlines()[5:8] if (d/'rows.txt').exists() else []
    good &= check("Home, Song Artist and Song Length follow Warmth at config.ini's values; Centre steps each on, Off to Inline "
                  "and on to Selected Row before demo has written it, All Lists to Off",
                  shown == ['Home\tSplit', 'Song Artist\tOff', 'Song Length\tAll Lists'] and
                  said == ['set songartist 0', 'set songartist 1', 'set songlength 2'], f'{shown} {said}')
    _, _, _, _, said = script(binary, work, 60, to + ['tick 3', 'rest', 'key centre', 'run 100'], *home, '--config', ini, queue=True, ctl=True)
    good &= check("Home's row asks demo for Full", said == ['set home 1'], str(said))
    # Brightness first, as on demo's page: an inline slider at demo's level, set as Control Center's slider sets it
    told = cc_told(work)
    lines = to + ['tick -1', 'rest', 'rows @rows.txt', 'key centre', 'run 50', 'tick 2', 'run 50', 'tick -1', 'run 50', 'key centre', 'rest']
    _, _, _, (_, _, d), said = script(binary, work, 60, lines, *home, '--config', ini, '--told', told, queue=True, ctl=True)
    first = (d/'rows.txt').read_text().splitlines()[:2] if (d/'rows.txt').exists() else []
    good &= check("Brightness leads Display at demo's level; grabbed, it goes up two and back one down q2ui's pipe",
                  first == ['Brightness\t40%', 'Light Mode\tOff'] and said == ['set bright 41', 'set bright 42', 'set bright 41'], f'{first} {said}')
    run = Run(binary, work, 60, '--config', ini, '--clock', '12:00')
    try:
        run.rest()
        dark = shot.pixel(run.picture(), 5, 200)
        (ini.parent/'config.tmp').write_text('[IPOD]\nLIGHT=1\n')
        (ini.parent/'config.tmp').rename(ini)
        run.rest()
        light = shot.pixel(run.picture(), 5, 200)
        good &= check('demo writing Light Mode on turns q2ui light as the file lands', dark == (0, 0, 0) and light == (255, 255, 255), f'{dark} {light}')
    finally:
        run.end()
    return good


def playback(binary, work, home):
    """Settings > Playback, q2ui's own (ui/page_playback.c): EQ first, as demo's Playback has it, opening demo's EQ
    page; Gapless and Smart Crossfade as config.ini has them, each set through demo (Smart
    Crossfade on turns Gapless on, as demo's row does); the Sleep Timer and the rest of demo's Playback page by their
    paths."""
    good = True
    d = pathlib.Path(tempfile.mkdtemp(dir=work))
    (d/'config.ini').write_text('[PLAYSET]\nGAPLESS=1\n[Q2POD]\nXFADE=0\n')
    (d/'told').write_text('eq=1\n')
    to = ['rest', 'tick 6', 'rest', 'key centre', 'rest', 'tick 3', 'rest', 'key centre', 'rest']  # Home > Settings > Playback
    lines = to + ['rows @playback.txt', 'tick 1', 'rest', 'key centre', 'run 100', 'tick 1', 'rest', 'key centre', 'run 100',
                  'tick -1', 'rest', 'key centre', 'run 100']
    opts = (*home, '--config', d/'config.ini', '--told', d/'told')
    _, _, _, (sent, _, out), said = script(binary, work, 60, lines, *opts, queue=True, ctl=True)
    rows = (out/'playback.txt').read_text().splitlines() if (out/'playback.txt').exists() else []
    good &= check("Playback's rows: EQ, the two switches, the Sleep Timer, the rest of demo's page",
                  rows == ['EQ', 'Gapless', 'Smart Crossfade', 'Sleep Timer', 'More Playback Settings'], str(rows))
    good &= check('Gapless (on in the file) goes off, Smart Crossfade on, and Gapless shows on with it again, each '
                  "down q2ui's own pipe and none down the queue",
                  said == ['set gapless 0', 'set xfade 1', 'set gapless 0'] and sent == [], f'{said} {sent}')
    for ticks, page in ((0, 'playset/equalizer_page'), (3, 'systemset/sleepshutdown_page'), (4, 'playset/playset_page')):
        _, _, _, (sent, _, out) = script(binary, work, 60, to + [f'tick {ticks}', 'rest', 'key centre', 'run 100'], *opts,
                                         code=3, queue=True)
        asked = (out/'ask').read_text() if (out/'ask').exists() else ''
        good &= check(f"its row {ticks + 1} opens demo's {page}", asked == page + '\n', repr(asked))
    return good


CONTROLS_ROWS = ['Wheel Sensitivity\t50%', 'Clicker\tBoth', 'Buttons Lock', 'Wake\tAny Button']


def controls(binary, work):
    """Settings > Controls on Vamp OS, q2ui's own (ui/page_controls.c), as today's payload's (patch/nav/settings_display.c
    ringnav_display, DISPLAY_CONTROLS), in its order: Wheel Sensitivity, an inline slider in tens; Hold Return hidden (q2ui's
    Return held opens Control Center, and VampOS's pipe has no word for it); the Clicker, Key Tone's row; Buttons Lock,
    its Off and On page; and Wake, with today's captions. Each choice goes down q2ui's pipe as VampOS's docs/gate.md
    (The pipe) words it (set wheel, set clicker, set lock, set wake) and shows at once. Today's Vamp opens demo's page.
    q2ui's wheel ticks by Wheel Sensitivity on both systems, as the payload's (patch/playback.c wheel_apply)."""
    good = True
    held = []
    base = '[IPOD]\nLIGHT=0\n[SYSSET]\nKEYTONE=1\nLOCKFLAG=0\nLOCKMODE=2\n[Q2POD]\nWAKEDOUBLE=0\n'

    def services(config=base):
        def svc(d):
            (d/'vamp').mkdir()
            (d/'config.ini').write_text(config)
            held.append(Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [SIDE_CAPS], 'now': [PLAY_NOW]}))
            held.append(Service(d/'vamp/sys.sock', 'Q2SYS/1', {'caps': [SYS_CAPS], 'battery': [SYS_BATTERY], 'jack': ['jack po=0 bal=0'],
                                                                'screen': ['screen on'], 'watch': ['ok']}))
        return svc

    def run(lines, config=base, api=True, code=0):
        """q2ui on Home (Vamp OS's with api), then lines: (trace, stats, folder, said down the pipe)"""
        held.clear()
        try:
            trace, _, stats, (_, _, d), said = script(binary, work, 60, lines, '--page', 'home', *(('--api-dir', '@vamp') if api else ()),
                                                      code=code, queue=True, ctl=True, before=services(config))
            return trace, stats, d, said
        finally:
            for s in held:
                s.close()

    def dumped(d, name):
        return (d/name).read_text().splitlines() if (d/name).exists() else []

    def to(label, rows):
        return [f'tick {[r.split(chr(9))[0] for r in rows].index(label)}', 'rest']

    lead = ['api', 'rest']
    try:
        _, _, d, _ = run(lead + ['rows @home.txt'])
        lead += to('Settings', dumped(d, 'home.txt')) + ['key centre', 'rest']
        _, _, d, _ = run(lead + ['rows @set.txt'])
        sets = dumped(d, 'set.txt')
        lead += to('Controls', sets) + ['key centre', 'rest']
    except (RuntimeError, ValueError) as e:
        return check("On Vamp OS Home > Settings > Controls is reached by its rows' titles", False, str(e))

    trace, stats, d, said = run(lead + ['rows @rows.txt', 'captions @caps.txt'])
    good &= check("On Vamp OS Settings > Controls is q2ui's own page, today's rows in its order at config.ini's values (no "
                  'Wheel Sensitivity: 50%; no Clicker with Key Tone on: Both), nothing asked of demo, no toast',
                  dumped(d, 'rows.txt') == CONTROLS_ROWS and not (d/'ask').exists() and not stats.get('toast_text') and not said,
                  f"{dumped(d, 'rows.txt')} {stats.get('toast_text')!r} {said}")
    good &= check("Wake's caption is today's (patch/settings_pages.c pod_caption), the others have none",
                  dumped(d, 'caps.txt') == ['', '', '',
                                            'Any Button: every button wakes it. Double Press: Center twice'], str(dumped(d, 'caps.txt')))

    _, _, d, said = run(lead + to('Wheel Sensitivity', CONTROLS_ROWS) + ['key centre', 'run 50', 'tick 2', 'run 50', 'tick -1', 'run 50',
                                                                           'rows @rows.txt', 'key centre', 'rest'])
    good &= check("Wheel Sensitivity grabbed goes up two tens and back one, each down q2ui's pipe, shown at once",
                  said == ['set wheel 60', 'set wheel 70', 'set wheel 60'] and dumped(d, 'rows.txt')[:1] == ['Wheel Sensitivity\t60%'],
                  f"{said} {dumped(d, 'rows.txt')[:1]}")
    _, _, d, said = run(lead + to('Wheel Sensitivity', CONTROLS_ROWS) + ['key centre', 'run 50', 'tick -9', 'run 50', 'rows @rows.txt'],
                        config=base + 'WHEELSENSITIVITY=20\n')
    good &= check('At 20% it stops at 10%, the payload\'s least, saying set wheel 10 once',
                  said == ['set wheel 10'] and dumped(d, 'rows.txt')[:1] == ['Wheel Sensitivity\t10%'], f"{said} {dumped(d, 'rows.txt')[:1]}")
    _, _, d, _ = run(lead + ['rows @rows.txt'], config=base + 'WHEELSENSITIVITY=55\n')
    good &= check('A WHEELSENSITIVITY off its tens reads 50%, as the payload\'s wheel_pct', dumped(d, 'rows.txt')[:1] == ['Wheel Sensitivity\t50%'],
                  str(dumped(d, 'rows.txt')[:1]))
    good &= check('On Vamp OS Controls has no Hold Return row (hidden: Return held opens Control Center, the pipe has no word)',
                  not any(r.startswith('Hold Return') for r in dumped(d, 'rows.txt')), str(dumped(d, 'rows.txt')))
    _, _, d, said = run(lead + to('Clicker', CONTROLS_ROWS) + ['key centre', 'run 100', 'rows @a.txt', 'key centre', 'run 100', 'rows @b.txt'])
    shown = [next((r for r in dumped(d, f) if r.startswith('Clicker\t')), '') for f in ('a.txt', 'b.txt')]
    good &= check("the Clicker steps Both to Off and on to Speaker before q2gate has written it, as patch/clicker.c's cycle",
                  said == ['set clicker 0', 'set clicker 1'] and shown == ['Clicker\tOff', 'Clicker\tSpeaker'], f'{said} {shown}')
    _, _, d, said = run(lead + to('Clicker', CONTROLS_ROWS) + ['rows @rows.txt'], config=base + '[IPOD]\nCLICKER=2\n')
    good &= check('Key Tone on with CLICKER 2 reads Headphones', [r for r in dumped(d, 'rows.txt') if r.startswith('Clicker\t')] == ['Clicker\tHeadphones'],
                  str(dumped(d, 'rows.txt')))
    _, _, d, said = run(lead + ['rows @rows.txt'], config=base.replace('KEYTONE=1', 'KEYTONE=0') + '[IPOD]\nCLICKER=1\n')
    good &= check('Key Tone off reads Off whatever CLICKER says', [r for r in dumped(d, 'rows.txt') if r.startswith('Clicker\t')] == ['Clicker\tOff'],
                  str(dumped(d, 'rows.txt')))
    _, _, d, said = run(lead + ['rows @rows.txt'], config=base.replace('KEYTONE=1\n', ''))
    good &= check('No Key Tone in config.ini reads Off (gate.md: a file without the key is silent)',
                  [r for r in dumped(d, 'rows.txt') if r.startswith('Clicker\t')] == ['Clicker\tOff'], str(dumped(d, 'rows.txt')))
    trace, _, d, said = run(lead + to('Buttons Lock', CONTROLS_ROWS) + ['key centre', 'rest'], config=base.replace('LOCKFLAG=0', 'LOCKFLAG=1'))
    opened = [(t['sel'], t['checked']) for t in trace if 'checked' in t]
    good &= check('With LOCKFLAG 1 Buttons Lock opens on On, ticked', opened[-1:] == [(1, 1)] and not said, f'{opened[-1:]} {said}')
    _, _, d, said = run(lead + to('Wake', CONTROLS_ROWS) + ['key centre', 'run 100', 'rows @rows.txt'])
    good &= check('Wake goes Any Button to Double Press, set wake 1', said == ['set wake 1'] and dumped(d, 'rows.txt')[-1:] == ['Wake\tDouble Press'],
                  f"{said} {dumped(d, 'rows.txt')[-1:]}")
    trace, _, d, said = run(lead + to('Buttons Lock', CONTROLS_ROWS) + ['key centre', 'rest', 'rows @a.txt', 'tick 1', 'rest', 'key centre',
                                                                      'run 100', 'rows @b.txt'])
    a, b = dumped(d, 'a.txt'), dumped(d, 'b.txt')
    marks = [t['checked'] for t in trace if 'checked' in t]
    good &= check("Buttons Lock opens its page on its choice, Off and On, Off ticked (LOCKFLAG 0); On picked goes down "
                  "q2ui's pipe as set lock 1, ticked at once, and the page stays", a == ['Off', 'On'] == b and said == ['set lock 1'] and
                  marks[:1] == [0] and marks[-1:] == [1] and trace[-1]['sel'] == 1, f'{a} {b} {said} {marks[:1]} {marks[-1:]}')

    # today's Vamp: the row is demo's page, through the gate (code 3), its name in ui/pages.c ui_demo_today
    try:
        _, _, d, _ = run(['rest', 'rows @home.txt'], api=False)
        home = dumped(d, 'home.txt')
        today = ['rest'] + to('Settings', home) + ['key centre', 'rest'] + to('Controls', sets) + ['key centre', 'rest']
        _, _, d, said = run(today, api=False, code=3)
        asked = (d/'ask').read_text().strip() if (d/'ask').exists() else ''
        good &= check("On today's Vamp Settings > Controls is still demo's page (ask controls_page, exit 3)", asked == 'controls_page', repr(asked))
    except (RuntimeError, ValueError) as e:
        good &= check("On today's Vamp Settings > Controls is still demo's page (ask controls_page, exit 3)", False, str(e))

    # q2ui's wheel follows the setting on both systems: the same slow turn, 56 units, is two ticks at 50% (no key),
    # four at 100% and none at 20% (70 units a tick)
    for api in (False, True):
        moved = {}
        for pct in (None, 100, 20):
            trace, _, _, _ = run((['api', 'rest'] if api else ['rest']) + ['wheel 8 7', 'wheel lift', 'rest'],
                                 config=base + (f'WHEELSENSITIVITY={pct}\n' if pct else ''), api=api)
            moved[pct] = trace[-1]['sel'] - trace[0]['sel'] if trace else None
        good &= check(f"On {'Vamp OS' if api else 'today' + chr(39) + 's Vamp'} q2ui's wheel ticks by Wheel Sensitivity as the payload's "
                      '(patch/playback.c wheel_apply): 56 units are 2 ticks at 50%, 4 at 100%, none at 20%', moved == {None: 2, 100: 4, 20: 0}, str(moved))
    return good


# Settings > Display on Vamp OS (ui/page_display.c): today's payload's page with its Appearance and Cover Flow rows laid
# out in it, in its order (patch/nav/settings_display.c ringnav_display), as a config.ini with LIGHT 0 alone shows them
DISPLAY_VAMP = ['Brightness', 'Screen Off Time\t30 seconds', 'Smart Awake', 'Night Shift\tOff', 'Warmth', 'Light Mode\tOff',
                'Accent\tArterial', 'Home\tSplit', 'Battery\tIcon', 'Song Artist\tInline', 'Song Length\tAlbums',
                'Track Time\tRemaining', 'Fast Navigation', 'Position Bar', 'Enlarged Album Art', 'Reduce Motion']
LIGHT_TIMES = ['15 seconds', '30 seconds', '1 minute', '2 minutes', '5 minutes', '30 minutes']


def display_vamp(binary, work):
    """Settings > Display on Vamp OS, q2ui's own with no demo page behind it: Brightness, Screen Off Time (stock's six
    times on their page), Smart Awake, Night Shift and Warmth, Light Mode, Accent, Home, Battery, Song Artist, Song
    Length, Track Time, Fast Navigation, Position Bar, Enlarged Album Art and Reduce Motion, no More row. Each choice
    goes down q2ui's pipe in VampOS's docs/gate.md words (The pipe: set lighttime, keeplit, accent, battery, nptime,
    biglib, cfposition, covermode) and shows at once; no toast, nothing asked of demo."""
    good = True
    held = []
    base = '[IPOD]\nLIGHT=0\n'

    def services(config):
        def svc(d):
            (d/'vamp').mkdir()
            (d/'config.ini').write_text(config)
            held.append(Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [SIDE_CAPS], 'now': [PLAY_NOW]}))
            held.append(Service(d/'vamp/sys.sock', 'Q2SYS/1', {'caps': [SYS_CAPS], 'battery': [SYS_BATTERY], 'jack': ['jack po=0 bal=0'],
                                                                'screen': ['screen on'], 'watch': ['ok']}))
        return svc

    def run(lines, config=base):
        held.clear()
        try:
            trace, _, stats, (_, _, d), said = script(binary, work, 60, lines, '--page', 'home', '--api-dir', '@vamp', queue=True,
                                                      ctl=True, before=services(config))
            return trace, stats, d, said
        finally:
            for s in held:
                s.close()

    def dumped(d, name):
        return (d/name).read_text().splitlines() if (d/name).exists() else []

    def to(label, rows):
        """the ticks from the top row to label's; Warmth, greyed with Night Shift off, is passed over (list.c)"""
        rows = [r.split(chr(9))[0] for r in rows]
        return [f"tick {[r for r in rows if r != 'Warmth'].index(label)}", 'rest']

    lead = ['api', 'rest']
    try:
        _, _, d, _ = run(lead + ['rows @home.txt'])
        lead += to('Settings', dumped(d, 'home.txt')) + ['key centre', 'rest']
        _, _, d, _ = run(lead + ['rows @set.txt'])
        lead += to('Display', dumped(d, 'set.txt')) + ['key centre', 'rest']
    except (RuntimeError, ValueError) as e:
        return check("On Vamp OS Home > Settings > Display is reached by its rows' titles", False, str(e))
    _, stats, d, said = run(lead + ['rows @rows.txt', 'captions @caps.txt'])
    rows = [r if r.split('\t')[0] not in ('Brightness', 'Warmth') else r.split('\t')[0] for r in dumped(d, 'rows.txt')]
    good &= check("On Vamp OS Settings > Display has today's rows in its order at config.ini's values, no More row, nothing "
                  'asked of demo, no toast', rows == DISPLAY_VAMP and not (d/'ask').exists() and not stats.get('toast_text') and not said,
                  f"{rows} {stats.get('toast_text')!r} {said}")
    caps = dict(zip([r.split('\t')[0] for r in dumped(d, 'rows.txt')], dumped(d, 'caps.txt')))
    good &= check("Smart Awake's caption names what VampOS holds lit (the lyrics), Position Bar's is today's, Fast Navigation "
                  'and Enlarged Album Art have none',
                  caps.get('Smart Awake') == 'Keeps the screen on for lyrics while playing' and
                  caps.get('Position Bar') == 'Shows your place in the covers while you browse' and
                  caps.get('Fast Navigation') == '' and caps.get('Enlarged Album Art') == '', str(caps))
    for label, word, shown in (('Smart Awake', 'set keeplit 0', None), ('Accent', 'set accent 10', 'Accent\tBlue'),
                               ('Battery', 'set battery 1', 'Battery\tPercent'), ('Track Time', 'set nptime 1', 'Track Time\tTotal'),
                               ('Fast Navigation', 'set biglib 1', None), ('Position Bar', 'set cfposition 1', None),
                               ('Enlarged Album Art', 'set covermode 1', None)):
        try:
            trace, _, d, said = run(lead + to(label, DISPLAY_VAMP) + ['key centre', 'run 100', 'rows @rows.txt'])
            after = next((r for r in dumped(d, 'rows.txt') if r.split('\t')[0] == label), '')
            good &= check(f"{label}'s Centre says {word} down q2ui's pipe and shows it at once",
                          said == [word] and (after == shown if shown else True), f'{said} {after!r}')
        except (RuntimeError, ValueError) as e:
            good &= check(f"{label}'s Centre says {word}", False, str(e))
    # the switches shown at once: on in the file, each turns off
    _, _, d, said = run(lead + to('Position Bar', DISPLAY_VAMP) + ['key centre', 'run 100', 'tick -1', 'rest', 'key centre', 'run 100'],
                        config=base + '[Q2POD]\nCFPOSITION=1\nBIGLIBRARY=1\n')
    good &= check('Position Bar and Fast Navigation on in config.ini go off: set cfposition 0, set biglib 0', said == ['set cfposition 0', 'set biglib 0'],
                  str(said))
    # Screen Off Time: its page of stock's six, the file's ticked; a pick goes down the pipe, ticked at once, and stays
    _, _, d, said = run(lead + to('Screen Off Time', DISPLAY_VAMP) + ['key centre', 'rest', 'rows @a.txt'],
                        config=base + '[SYSSET]\nLIGHTTIME=4\n')
    trace = run(lead + to('Screen Off Time', DISPLAY_VAMP) + ['key centre', 'rest'], config=base + '[SYSSET]\nLIGHTTIME=4\n')[0]
    marks = [t['checked'] for t in trace if 'checked' in t]
    good &= check("Screen Off Time opens stock's six times, LIGHTTIME 4 (5 minutes) ticked and selected, nothing said",
                  dumped(d, 'a.txt') == LIGHT_TIMES and marks[-1:] == [4] and trace[-1]['sel'] == 4 and not said,
                  f"{dumped(d, 'a.txt')} {marks[-1:]} {said}")
    trace, _, d, said = run(lead + to('Screen Off Time', DISPLAY_VAMP) + ['key centre', 'rest'] + to('2 minutes', LIGHT_TIMES[1:]) +
                            ['key centre', 'run 100', 'key centre', 'run 100'])
    marks = [t['checked'] for t in trace if 'checked' in t]
    good &= check("From 30 seconds (no key: 1) 2 minutes picked says set lighttime 3, ticked at once, the page stays; picked "
                  'again it says nothing', said == ['set lighttime 3'] and marks[-1:] == [3] and 'checked' in trace[-1],
                  f'{said} {marks[-1:]}')
    _, _, d, _ = run(lead + ['rows @rows.txt'], config=base + '[SYSSET]\nLIGHTTIME=9\n[IPOD]\nOLED_ACCENT=10\nBATTERY=1\nNPTIME=1\nKEEPLIT=0\n')
    shown = dumped(d, 'rows.txt')
    good &= check("config.ini's values shown: LIGHTTIME 9 (q2sysd never turns the screen off) Never, Blue, Percent, Total",
                  'Screen Off Time\tNever' in shown and 'Accent\tBlue' in shown and 'Battery\tPercent' in shown and 'Track Time\tTotal' in shown,
                  str(shown))
    return good


# Settings > Playback on Vamp OS (ui/page_playback.c): today's payload's page in its order (patch/nav/rows_settings.c
# playset_order) with no demo behind it, as a config.ini with none of its keys shows it; USB Audio, Volume and
# Headphones Required not there
PLAYSET_VAMP = ['EQ', 'Library', 'Play Mode', 'Gapless', 'Smart Crossfade', 'Memory Playback',
                'Resume Songs\t30 min', 'Sleep Timer', 'Max Volume\t100', 'Default Volume', 'Gain\tLow', 'ReplayGain',
                'Balance\tCenter', 'Mono Audio', 'Swap L/R', 'Digital Filters', 'DSD Output Mode']  # the five choice rows show no value, as today's
PLAY_MODES = ['In Order', 'Repeat One', 'Shuffle', 'Repeat All']  # [PLAYSET] PLAYMODE 0 to 3 (VampOS's docs/gate.md)


def playset_vamp(binary, work):
    """Settings > Playback on Vamp OS, q2ui's whole (playset_page's rows laid out in it): Play Mode and Memory Playback
    on pages of their choices, Gapless and Smart Crossfade, Resume Songs, Max Volume and Default Volume's Level as
    inline sliders, Default Volume, Mono Audio and Swap L/R as switches, each value from config.ini where VampOS keeps
    it and each choice down q2ui's pipe in VampOS's docs/gate.md words (The pipe: set playmode, memplay, resumemin,
    maxvol, bootvol, bootlevel, mono, swaplr, gapless, xfade), shown at once; the DAC's five (set gain, replaygain,
    balance, filter, dsdmode): ReplayGain, Digital Filters and DSD Output on pages of their choices, Balance an inline
    slider, Gain High or Low flipped on Centre only while Q2BT/1 says output=dac (on Bluetooth nothing sent, no
    toast, the value kept); EQ with no eq-state in caps toasting (eq runs EQ's page; sleep_vamp the Sleep Timer's);
    no USB Audio row. Now Playing's volume stops at Max Volume there too."""
    good = True
    held = []
    base = '[IPOD]\nLIGHT=0\n'
    gate = git('show', f'{vamp_pin()}:docs/gate.md').stdout if vamp_page('system') else ''
    if gate:
        good &= check("gate.md at the pin has Playback's words and Smart Crossfade's Gapless",
                      '`set playmode` (0 to 3), `memplay` (0 to 2), `resumemin` (0, or 20 to 120 in fives), `mono`, `swaplr` '
                      '(0, 1), `maxvol` (0 to 100), `bootvol` (0, 1), `bootlevel` (0 to 100)' in gate
                      and '`xfade 1` with Gapless off writes `GAPLESS=1` too' in gate and '`xfade 0` leaves Gapless' in gate
                      and '`set replaygain` (0 to 2), `dsdmode` (0 to 2)' in gate
                      and '`set balance` (-10 to 10), `gain` (0, 1), `filter` (0 to 3)' in gate
                      and "Playback's USB Audio (a USB DAC output's volume mode" in gate, '')

    def services(config, now=PLAY_NOW, bt=None):
        def svc(d):
            (d/'vamp').mkdir()
            (d/'config.ini').write_text(config)
            held.append(Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [SIDE_CAPS], 'now': [now]}))
            held.append(Service(d/'vamp/sys.sock', 'Q2SYS/1', {'caps': [SYS_CAPS], 'battery': [SYS_BATTERY], 'jack': ['jack po=0 bal=0'],
                                                                'screen': ['screen on'], 'watch': ['ok']}))
            if bt:
                held.append(Service(d/'vamp/bt.sock', 'Q2BT/1', {'caps': [BT_CAPS], 'status': [bt], 'watch': ['ok']}))
        return svc

    def run(lines, config=base, page='home', now=PLAY_NOW, bt=None):
        held.clear()
        try:
            trace, _, stats, (_, _, d), said = script(binary, work, 60, lines, '--page', page, '--api-dir', '@vamp', queue=True,
                                                      ctl=True, before=services(config, now, bt))
            return trace, stats, d, said, [x for x in held[0].lines if x.startswith('volume ')]
        finally:
            for s in held:
                s.close()

    def dumped(d, name):
        return (d/name).read_text().splitlines() if (d/name).exists() else []

    def to(label, rows=PLAYSET_VAMP):
        return [f"tick {[r.split(chr(9))[0] for r in rows].index(label)}", 'rest']

    lead = ['api', 'rest']
    try:
        _, _, d, _, _ = run(lead + ['rows @home.txt'])
        lead += to('Settings', dumped(d, 'home.txt')) + ['key centre', 'rest']
        _, _, d, _, _ = run(lead + ['rows @set.txt'])
        lead += to('Playback', dumped(d, 'set.txt')) + ['key centre', 'rest']
    except (RuntimeError, ValueError) as e:
        return check("On Vamp OS Home > Settings > Playback is reached by its rows' titles", False, str(e))

    _, stats, d, said, _ = run(lead + ['rows @rows.txt'])
    good &= check("On Vamp OS Settings > Playback has today's rows in its order at config.ini's values (none set), no More "
                  'row, no USB Audio, nothing asked of demo, no toast',
                  dumped(d, 'rows.txt') == PLAYSET_VAMP and not (d/'ask').exists() and not stats.get('toast_text') and not said,
                  f"{dumped(d, 'rows.txt')} {stats.get('toast_text')!r} {said}")
    set_ini = base + ('[PLAYSET]\nPLAYMODE=2\nMEMORYPLAY=2\nMAXVOLUME=60\nBOOTVOLFLAG=1\nBOOTVOLUME=25\nBALANCE=-3\n'
                      'GAIN=1\nREPLAYGAIN=2\nFILTER=3\nDSDMODE=1\n'
                      '[Q2POD]\nRESUMEMIN=45\n')
    _, _, d, _, _ = run(lead + ['rows @rows.txt'], config=set_ini)
    shown = dumped(d, 'rows.txt')
    good &= check("config.ini's values shown: 45 min, Max Volume 60, Default Volume's Level 25 under it, Balance L 30%, "
                  'Gain High; the five choice rows show no value (today\'s page shows none)',
                  all(r in shown for r in ('Resume Songs\t45 min', 'Max Volume\t60', 'Balance\tL 30%', 'Gain\tHigh'))
                  and shown[shown.index('Default Volume') + 1:][:1] == ['Level\t25']
                  and all(r in shown for r in ('Play Mode', 'Memory Playback', 'ReplayGain', 'Digital Filters', 'DSD Output Mode')),
                  str(shown))

    def ticked(label, ini, rows=PLAYSET_VAMP):
        trace, _, _, _, _ = run(lead + to(label, rows) + ['key centre', 'rest'], config=base + ini)
        return [t['checked'] for t in trace if 'checked' in t][-1:]
    got = [ticked(label, set_ini[len(base):], shown) for label in ('Play Mode', 'Memory Playback', 'ReplayGain', 'Digital Filters',
                                                            'DSD Output Mode')]
    good &= check("config.ini's choices ticked on their pages: Shuffle, Location, Album, Low Delay Slow Roll-off, DOP",
                  got == [[2], [2], [2], [3], [1]], str(got))
    _, _, d, _, _ = run(lead + ['rows @rows.txt'], config=base + '[PLAYSET]\nGAIN=2\n')
    got = [ticked(label, '[PLAYSET]\nREPLAYGAIN=7\nFILTER=-1\nDSDMODE=3\n') for label in ('ReplayGain', 'Digital Filters',
                                                                                          'DSD Output Mode')]
    good &= check('A DAC value outside its page\'s rows reads as 0, as q2playd reads it: Gain Low, and Off, Fast Roll-off '
                  'and D2P ticked', 'Gain\tLow' in dumped(d, 'rows.txt') and got == [[0], [0], [0]], f"{got} {dumped(d, 'rows.txt')}")
    for ini, want in (('[Q2POD]\nRESUMEMIN=0\n', 'Off'), ('[Q2POD]\nRESUMEMIN=47\n', '30 min'), ('[Q2POD]\nRESUMEMIN=125\n', '30 min')):
        _, _, d, _, _ = run(lead + ['rows @rows.txt'], config=base + ini)
        good &= check(f"RESUMEMIN {ini.split('=')[1].strip()} reads {want}, as patch/crossfade.c resume_min",
                      f'Resume Songs\t{want}' in dumped(d, 'rows.txt'), str(dumped(d, 'rows.txt')))

    # Play Mode's and Memory Playback's pages: their choices, the file's ticked; a pick down the pipe, ticked at once
    for label, choices, ini, was, pick, word in (('Play Mode', PLAY_MODES, '[PLAYSET]\nPLAYMODE=1\n', 1, 'Repeat All', 'set playmode 3'),
                                                 ('Memory Playback', ['Off', 'Track', 'Location'], '', 0, 'Track', 'set memplay 1'),
                                                 ('ReplayGain', ['Off', 'Song', 'Album'], '[PLAYSET]\nREPLAYGAIN=1\n', 1, 'Album',
                                                  'set replaygain 2'),
                                                 ('Digital Filters', ['Fast Roll-off', 'Slow Roll-off', 'Low Delay Fast Roll-off', 'Low Delay Slow Roll-off'],
                                                  '', 0, 'Low Delay Fast Roll-off', 'set filter 2'),
                                                 ('DSD Output Mode', ['D2P', 'DOP', 'Native'], '[PLAYSET]\nDSDMODE=1\n', 1, 'Native',
                                                  'set dsdmode 2')):
        trace, _, d, said, _ = run(lead + to(label) + ['key centre', 'rest', 'rows @a.txt'], config=base + ini)
        marks = [t['checked'] for t in trace if 'checked' in t]
        good &= check(f"{label} opens its page of {', '.join(choices)}, the file's ({choices[was]}) ticked and selected, nothing said",
                      dumped(d, 'a.txt') == choices and marks[-1:] == [was] and trace[-1]['sel'] == was and not said,
                      f"{dumped(d, 'a.txt')} {marks[-1:]} {said}")
        trace, _, d, said, _ = run(lead + to(label) + ['key centre', 'rest'] + to(pick, choices[was:]) + ['key centre', 'run 100'],
                                   config=base + ini)
        marks = [t['checked'] for t in trace if 'checked' in t]
        good &= check(f"... {pick} picked says {word}, ticked at once, the page stays",
                      said == [word] and marks[-1:] == [choices.index(pick)] and 'checked' in trace[-1], f'{said} {marks[-1:]}')

    # the sliders: Centre grabs, the wheel steps, each step down the pipe
    for label, ini, ticks, words, shown in (
            ('Resume Songs', '', [2, -1], ['set resumemin 35', 'set resumemin 40', 'set resumemin 35'], 'Resume Songs\t35 min'),
            ('Resume Songs', '[Q2POD]\nRESUMEMIN=20\n', [-1, 1], ['set resumemin 0', 'set resumemin 20'], 'Resume Songs\t20 min'),
            ('Resume Songs', '[Q2POD]\nRESUMEMIN=115\n', [3], ['set resumemin 120'], 'Resume Songs\t120 min'),
            ('Max Volume', '', [1, -2], ['set maxvol 99', 'set maxvol 98'], 'Max Volume\t98'),
            ('Balance', '[PLAYSET]\nBALANCE=-3\n', [-1, 3], ['set balance -4', 'set balance -3', 'set balance -2', 'set balance -1'],
             'Balance\tL 10%'),
            ('Balance', '[PLAYSET]\nBALANCE=9\n', [2], ['set balance 10'], 'Balance\tR 100%'),
            ('Balance', '[PLAYSET]\nBALANCE=-10\n', [-1], [], 'Balance\tL 100%')):
        lines = lead + to(label) + ['key centre', 'run 50']
        for t in ticks:
            lines += [f'tick {t}', 'run 50']
        _, _, d, said, _ = run(lines + ['rows @rows.txt'], config=base + ini)
        good &= check(f"{label} grabbed from {ini.split('=')[1].strip() if ini else 'unset'} turned {ticks} says {', '.join(words)}, "
                      f'showing {shown.split(chr(9))[1]}', said == words and shown in dumped(d, 'rows.txt'), f"{said} {dumped(d, 'rows.txt')}")

    # Balance's track has a 12 px mark at its centre and no fill (patch/inline_slider.c track), as today's page draws it;
    # Max Volume's fills from the left (a 4 px band of the accent at x 210). Balance at L 30% sits four rows under it.
    held.clear()
    try:
        _, pics, _, _, _ = script(binary, work, 60, lead + to('Mono Audio') + ['rest', 'shot @bal.ppm'], '--page', 'home',
                                  '--api-dir', '@vamp', queue=True, ctl=True, before=services(base + '[PLAYSET]\nBALANCE=-3\n'))
    finally:
        for sv in held:
            sv.close()
    pic = pics['bal']
    thin, y = [], 44
    while y < 300:  # the accent's runs at x 210 a few rows high: a slider's fill, not the platter
        top = y
        while y < 300 and pic.at(210, y) == ACCENT:
            y += 1
        if 0 < y - top <= 6:
            thin.append(top + (y - top) / 2)
        y += 1
    mark = bool(thin) and any(pic.at(x, int(thin[0] + 4 * ROW_H) - 5) != (0, 0, 0) for x in (236, 237, 238, 239))
    good &= check('Balance at L 30% has no accent fill (Max Volume\'s is the one band at x 210) and a mark above its centre',
                  len(thin) == 1 and mark, f'accent bands at {thin}, mark {mark}')

    # Default Volume: on, its Level (VOLUME's when BOOTVOLUME is absent) under it, the Level a slider of its own
    _, _, d, said, _ = run(lead + to('Default Volume') + ['key centre', 'run 100', 'rows @rows.txt'], config=base + '[PLAYSET]\nVOLUME=40\n')
    shown = dumped(d, 'rows.txt')
    good &= check("Default Volume's Centre says set bootvol 1 and its Level row shows under it at once, at VOLUME's 40",
                  said == ['set bootvol 1'] and 'Default Volume' in shown and shown[shown.index('Default Volume') + 1:][:1] == ['Level\t40'],
                  f'{said} {shown}')
    on = base + '[PLAYSET]\nBOOTVOLFLAG=1\nBOOTVOLUME=25\n'
    shown_on = PLAYSET_VAMP[:10] + ['Level\t25'] + PLAYSET_VAMP[10:]
    _, _, d, said, _ = run(lead + to('Level', shown_on) + ['key centre', 'run 50', 'tick 1', 'run 50', 'key centre', 'run 50',
                                                           'tick -1', 'rest', 'key centre', 'run 100', 'rows @rows.txt'], config=on)
    good &= check("Its Level grabbed and turned says set bootlevel 26; Default Volume off says set bootvol 0 and the Level row goes",
                  said == ['set bootlevel 26', 'set bootvol 0'] and dumped(d, 'rows.txt') == PLAYSET_VAMP, f"{said} {dumped(d, 'rows.txt')}")

    # the switches
    for label, ini, words in (('Mono Audio', '', ['set mono 1']), ('Swap L/R', '[Q2POD]\nSWAPLR=1\n', ['set swaplr 0']),
                              ('Gapless', '[PLAYSET]\nGAPLESS=1\n', ['set gapless 0'])):
        _, _, d, said, _ = run(lead + to(label) + ['key centre', 'run 100'], config=base + ini)
        good &= check(f"{label}'s Centre says {words[0]}", said == words, str(said))
    _, _, d, said, _ = run(lead + to('Smart Crossfade') + ['key centre', 'run 100', 'tick -1', 'rest', 'key centre', 'run 100'])
    good &= check('Smart Crossfade on (set xfade 1) shows Gapless on with it, as q2gate writes it: Gapless then says set gapless 0',
                  said == ['set xfade 1', 'set gapless 0'], str(said))

    # Gain: on the DAC Centre flips it down the pipe, shown at once; on Bluetooth stock's row changes nothing and q2gate
    # refuses the word, so nothing is sent, no toast, Low kept
    for bt, words, shown in ((None, ['set gain 1'], 'Gain\tHigh'), (BT_OFF, ['set gain 1'], 'Gain\tHigh'),
                             (BT_BUDS, [], 'Gain\tLow')):
        _, stats, d, said, _ = run(lead + to('Gain') + ['key centre', 'run 100', 'rows @rows.txt'], bt=bt)
        where = 'no Q2BT/1' if not bt else 'output=' + bt.split('output=')[1].split()[0]
        good &= check(f"Gain's Centre with {where} says {words or 'nothing'}, showing {shown.split(chr(9))[1]}, no toast",
                      said == words and shown in dumped(d, 'rows.txt') and not stats.get('toast_text'),
                      f"{said} {dumped(d, 'rows.txt')} {stats.get('toast_text')!r}")

    # EQ under caps with no eq-state (SIDE_CAPS; the eq group runs its page): a toast, nothing sent or asked; the Sleep
    # Timer's page is battery's sleep_vamp
    for label in ('EQ',):
        _, stats, d, said, _ = run(lead + to(label) + ['key centre', 'run 100'])
        good &= check(f"{label}'s Centre toasts \"{NOT_YET}\", sends nothing and asks demo for nothing",
                      stats.get('toast_text') == NOT_YET and not said and not (d/'ask').exists(), f"{stats.get('toast_text')!r} {said}")

    # Now Playing's volume stops at Max Volume (config.ini's, told as volmax): the wheel's levels on Q2PLAY/1 and the fill
    box = []

    def rec(d):
        (d/'rec').mkdir()
        box.append(d)
        services(base + '[PLAYSET]\nMAXVOLUME=33\n', PLAY_NOW.replace('volume=40', 'volume=30'))(d)
    held.clear()
    try:
        _, _, _, _ = script(binary, work, 5, ['api', 'rest', 'record @rec', 'tick 6', 'run 400', 'tick -1', 'run 100'], '--page', 'now',
                            '--api-dir', '@vamp', queue=True, before=rec)
        vols = [int(x.split()[-1]) for x in held[0].lines if x.startswith('volume ')]
    finally:
        for s in held:
            s.close()
    pics = [Picture(f) for f in sorted((box[0]/'rec').glob('f*.ppm'))] if box else []
    most, top = max([vol_fill(p) for p in pics] or [0]), 4 + 33 * VOL_UNIT
    good &= check('On Vamp OS six ticks up from 30 on Now Playing stop at Max Volume (33) on Q2PLAY/1, the fill with them, '
                  'and one back down goes under it', vols == [31, 32, 33, 33, 33, 33, 32] and pics and most < top + 4,
                  f'{vols}, the fill at most {most:.1f} px (33 is {top:.1f})')
    return good


EQ_STOCK = ['Pop', 'Rock', 'Dance', 'Blues', 'Metal', 'Vocal', 'Classical', 'Jazz']  # playback.md's `eq preset list`


class EqStandIn:
    """Q2PLAY/1's EQ words as docs/platform/playback.md (at test/vamp_docs.pin) gives them, as a Service answer for
    the word `eq`: the state `eq state` reads back, each change kept to the ranges the page names (an `err` and the
    whole line otherwise, nothing changed), and the presets: card None is no card (a save and a rename then err, as
    the page's transcript has them), else the card's names; bad maps a card name to (line, why), skipped to (N, what);
    hidden names a file the card has that no listing gave (a save of it is `err exists`)."""

    def __init__(self, card=None, bad=None, skipped=None, hidden=(), **state):
        self.card, self.bad, self.skipped, self.hidden = (list(card) if card is not None else None), bad or {}, skipped or {}, set(hidden)
        self.reset()
        self.mode, self.name = state.pop('mode', 'off'), state.pop('name', '')
        for k, v in state.items():
            setattr(self, k, v)

    def reset(self):
        self.preamp, self.auto, self.balance, self.count, self.name = 0, 1, 0, 10, ''
        freqs = [31, 63, 125, 250, 500, 1000, 2000, 4000, 8000, 16000] + [1000] * 20
        self.bands = [dict(on=0, type=0, freq=f, gain=0, q=1.41) for f in freqs]
        self.eq3 = getattr(self, 'eq3', [0, 0, 0])

    @staticmethod
    def num(v):
        return f'{v:.15g}'

    @staticmethod
    def halves(v, lo, hi):  # a 0.5 dB step in range, else None
        try:
            f = float(v)
        except ValueError:
            return None
        return f if lo <= f <= hi and f * 2 == int(f * 2) else None

    def state(self):
        n = self.num
        out = [f"eq on={int(self.mode != 'off')} mode={self.mode} preamp={n(self.preamp)} auto={self.auto} "
               f'balance={n(self.balance)} bands={self.count} name={urllib.parse.quote(self.name, safe="")}']
        out += [f"band i={i} on={b['on']} type={b['type']} freq={n(b['freq'])} gain={n(b['gain'])} q={n(b['q'])}"
                for i, b in enumerate(self.bands[:self.count])]
        return out + [f'eq3 low={n(self.eq3[0])} mid={n(self.eq3[1])} high={n(self.eq3[2])} preamp=0', 'ok']

    def band(self, line, w):
        try:
            i = int(w[2])
        except (IndexError, ValueError):
            return ['err ' + line]
        if not 0 <= i < 30 or (i >= 10 and i > self.count):
            return ['err ' + line]
        b = dict(self.bands[i])
        for part in w[3:]:
            k, _, v = part.partition('=')
            try:
                if k == 'on' and v in '0123' and v:
                    b['on'] = int(v)
                elif k == 'type' and v in '01234567' and v:
                    b['type'] = int(v)
                    b['q'] = min(b['q'], 30 if b['type'] == 6 else 10)
                elif k == 'freq':
                    b['freq'] = min(max(float(v), 20), 20000)
                elif k == 'q':
                    b['q'] = min(max(float(v), 0.1), 30 if b['type'] == 6 else 10)
                elif k == 'gain' and b['type'] <= 2 and self.halves(v, -24, 24) is not None:
                    b['gain'] = self.halves(v, -24, 24)
                    b['on'] = b['on'] or 1
                else:
                    return ['err ' + line]
            except ValueError:
                return ['err ' + line]
        self.bands[i], self.count, self.name = b, max(self.count, i + 1), ''
        return ['ok']

    def preset(self, line, w):
        verb, args = (w[2] if len(w) > 2 else ''), [urllib.parse.unquote(x) for x in w[3:]]
        if verb == 'list':
            return [f'preset card={urllib.parse.quote(c, safe="")}' for c in self.card or []] + \
                   [f'preset stock={s}' for s in EQ_STOCK] + ['ok']
        if verb == 'load' and args:
            where, _, name = args[0].partition('=')
            if where == 'card' and name in self.bad:
                return [f'err eq preset load line={self.bad[name][0]} why={urllib.parse.quote(self.bad[name][1], safe="")}']
            if (where == 'stock' and name in EQ_STOCK) or (where == 'card' and name in (self.card or [])):
                self.name = name
                self.bands[0] = dict(self.bands[0], on=1, gain=3)
                n, what = self.skipped.get(name, (0, ''))
                return [f'eq loaded skipped={n} what={urllib.parse.quote(what, safe="")}']
            return ['err ' + line]
        if self.card is None:
            return ['err ' + line]
        if verb == 'save' and args:
            if (args[0] in self.card or args[0] in self.hidden) and args[1:] != ['replace']:
                return ['err exists']
            if args[0] not in self.card:
                self.card.append(args[0])
            return ['ok']
        if verb == 'rename' and len(args) == 2 and args[0] in self.card:
            if args[1] in self.card:
                return ['err exists']
            self.card[self.card.index(args[0])] = args[1]
            return ['ok']
        if verb == 'delete' and len(args) == 1 and args[0] in self.card:
            self.card.remove(args[0])
            return ['ok']
        return ['err ' + line]

    def __call__(self, line):
        w = line.split(' ')
        verb = w[1] if len(w) > 1 else ''
        if line == 'eq':
            return [f"eq on={int(self.mode != 'off')} mode={self.mode}"]
        if line == 'eq state':
            return self.state()
        if line in ('eq on', 'eq off'):
            self.mode = ('peq' if self.mode == 'off' else self.mode) if verb == 'on' else 'off'
            return ['ok']
        if verb == 'mode' and len(w) == 3 and w[2] in ('off', '3eq', 'peq'):
            self.mode = w[2]
            return ['ok']
        if verb == 'band':
            return self.band(line, w)
        if verb == 'preamp' and len(w) == 3:
            if w[2] == 'auto':
                self.auto = 1
                return ['ok']
            p = self.halves(w[2], -24, 12)
            if p is not None:
                self.preamp, self.auto = p, 0
                return ['ok']
        if verb == 'balance' and len(w) == 3 and self.halves(w[2], -12, 12) is not None:
            self.balance = self.halves(w[2], -12, 12)
            return ['ok']
        if verb == '3eq' and len(w) == 5 and all(self.halves(x, -6, 6) is not None for x in w[2:]):
            self.eq3 = [self.halves(x, -6, 6) for x in w[2:]]
            self.mode = '3eq' if self.mode == 'peq' else self.mode
            return ['ok']
        if line == 'eq reset':
            self.reset()
            return ['ok']
        if verb == 'preset':
            return self.preset(line, w)
        return ['err ' + line]


# Settings > Playback > EQ on Vamp OS (ui/page_eq.c) as the stand-in's default state shows it: Simple's rows, then Advanced's
# (the other tab)
EQ_SIMPLE = ['Enabled', 'Presets', 'Reset']  # its rows; Low, Mid and High are vertical sliders under them
EQ_STOPS = ['Enabled', 'Presets', 'Reset', 'Low', 'Mid', 'High']  # Simple's wheel stops under the tabs; it opens on Low
EQ_ADVANCED = (['Reset to defaults', 'Enabled', 'EQ per Output\tOff', 'Balance\tCenter', 'Preamp\tAuto', 'Presets']
               + [f'{i + 1}  Peaking {f} Hz\tOff' for i, f in enumerate([31, 63, 125, 250, 500, 1000, 2000, 4000, 8000, 16000, 1000])])
EQ_PRESETS = ['Stock presets', 'Save editor preset', 'Rename a preset', 'Delete a preset']


def eq_vamp(binary, work):
    """Settings > Playback > EQ on Vamp OS, q2ui's own of today's EQ page (ui/page_eq.c over Q2PLAY/1's eq words, the
    stand-in held to playback.md's EQ transcript at the pin): opened with `eq state`'s answer, toasting with no
    eq-state in caps; Simple's Enabled, Presets, Reset and Low, Mid and High; Advanced's Reset to defaults (the danger
    card), Enabled, EQ per Output (a toast, nothing sent), Balance, Preamp (Auto past +12), Presets and the bands, each
    band's switch, Channels, Type, Frequency, Gain and Q; the presets' load, save (Replace on the danger card), rename
    and delete. Each step one word, clamped to the service's ranges."""
    good = True
    page = vamp_page('playback')
    blocks = [b for b in transcripts(page) if ('>', 'eq state') in b] if page else []
    if not blocks:
        print('  (no pinned Vamp OS docs here: the EQ stand-in is not checked against playback.md)')
    for block in blocks:
        path = pathlib.Path(tempfile.mkdtemp(dir=work))/'play.sock'
        svc = Service(path, 'Q2PLAY/1', {'eq': EqStandIn()})
        try:
            said = replay(path, block)
        finally:
            svc.close()
        good &= check("The EQ stand-in holds playback.md's EQ transcript at the pin", not said, said)
    caps_line = next((t for b in transcripts(page) for k, t in b if k == '<' and t.startswith('caps ')), NP_CAPS) if page else NP_CAPS
    good &= check('The caps the EQ page is run under are playback.md\'s, its eq-* words among them',
                  all(f' {w}' in caps_line for w in ('eq-state', 'eq-mode', 'eq-band', 'eq-preamp', 'eq-balance', 'eq-3eq',
                                                     'eq-reset', 'eq-preset')), caps_line)
    held = []

    def run(lines, eq=None, caps=caps_line, config='[IPOD]\nLIGHT=0\n'):
        stand = eq or EqStandIn()

        def svc(d):
            (d/'vamp').mkdir()
            (d/'config.ini').write_text(config)
            held.append(Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [caps], 'now': [PLAY_NOW], 'eq': stand}, threads=True))
        held.clear()
        try:
            trace, pics, stats, (_, _, d), said = script(binary, work, 60, ['api', 'rest'] + lines + ['api', 'rest'], '--page', 'home',
                                                      '--api-dir', '@vamp', queue=True, ctl=True, before=svc)
            words = [x for x in held[0].lines if x.startswith('eq')]
            # Advanced's graph heads its list as rows of no words (ui/page_eq.c GRAPH_ROWS): left out here
            rows = {p.stem: list(itertools.dropwhile(lambda r: r == '', p.read_text().splitlines())) for p in d.glob('r*.txt')}
            return dict(trace=trace, pics=pics, stats=stats, d=d, said=said, words=words, rows=rows, eq=stand)
        finally:
            for s in held:
                s.close()

    def to(label, rows):
        """Ticks from the first selectable row to label's (a header first is passed over)"""
        first = 1 if rows and rows[0].startswith('Band ') and '\t' not in rows[0] else 0
        return [f"tick {[r.split(chr(9))[0] for r in rows].index(label) - first}", 'rest']

    def on_simple(label, at='Low'):
        """Ticks on Simple from its stop at to label's (it opens on Low, as today's page)"""
        n = EQ_STOPS.index(label) - EQ_STOPS.index(at)
        return [f'tick {n}', 'rest'] if n else []

    def advanced(at='Low'):
        """From Simple's stop at: up to the tabs, the wheel opening Advanced, then its first row"""
        return [f'tick {-1 - EQ_STOPS.index(at)}', 'rest', 'tick 1', 'rest', 'tick 1', 'rest']

    # Home > Settings > Playback > EQ, by the rows' titles
    lead = []
    try:
        for name, label in (('home', 'Settings'), ('set', 'Playback'), ('play', 'EQ')):
            out = run(lead + [f'rows @r{name}.txt'])
            lead += to(label, out['rows'][f'r{name}']) + ['key centre', 'api', 'rest']
    except (RuntimeError, ValueError, KeyError) as e:
        return check('On Vamp OS Home > Settings > Playback > EQ is reached by its rows\' titles', False, str(e))

    out = run(lead + ['rows @rs.txt'])
    good &= check("On Vamp OS Playback's EQ opens q2ui's EQ page over `eq state`: Simple's rows, no toast, nothing to demo",
                  out['rows'].get('rs') == EQ_SIMPLE and out['words'] == ['eq state'] and not out['stats'].get('toast_text')
                  and not out['said'] and not (out['d']/'ask').exists(), f"{out['rows'].get('rs')} {out['words']} {out['stats'].get('toast_text')!r}")
    out = run(lead + ['rows @rs.txt'], caps=SIDE_CAPS)
    good &= check(f'With no eq-state in caps EQ toasts "{NOT_YET}" and sends no eq word', out['stats'].get('toast_text') == NOT_YET
                  and not out['words'] and out['rows'].get('rs') != EQ_SIMPLE, f"{out['stats'].get('toast_text')!r} {out['words']}")

    # today's tabs (patch/slider_page.c eq_tabs_paint): a segmented control from x 20, 34 px high, centred in the 48 px
    # under the status row (y 65), Simple's rows under it from y 106 (peq.h EQ_ROWS_Y); the wheel reaches it past the
    # first row, opens each tab as it gets there, and goes into Advanced's rows past it
    def near(px, rgb):
        return all(abs(a - b) <= 6 for a, b in zip(px, ((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255)))

    out = run(lead + ['shot @s.ppm', 'tick -4', 'rest', 'shot @b.ppm', 'tick 1', 'rest', 'rows @ra.txt', 'shot @a.ppm',
                      'tick 1', 'rest', 'tick -1', 'rest', 'tick -1', 'rest', 'rows @rs.txt'])
    s, b, a = (out['pics'].get(k) for k in 'sba')
    good &= check("Simple opens on Low under today's tabs: Simple's segment raised (Off) at x 100, the track (Raised) at x 270, "
                  "black above y 65 and left of x 20, Low's knob ringed in the accent (x 62, y 226), no row lit",
                  s is not None and near(s.at(100, 69), 0x3a3a3c) and near(s.at(270, 69), 0x1c1c1e) and near(s.at(100, 62), 0)
                  and near(s.at(12, 82), 0) and s.platter(70, 226) and near(s.at(62, 226), 0xffffff) and not s.platter(40, 186)
                  and not s.platter(40, 122),
                  s and f'{s.at(100, 69)} {s.at(270, 69)} {s.at(100, 62)} {s.at(12, 82)} {s.at(70, 226)} {s.at(62, 226)}')
    good &= check("Up past Enabled the wheel is on the tabs: Simple's segment in the accent, no row lit; on to Advanced its "
                  "segment is, Advanced's rows under it; then into its first row, and up twice back on Simple's tabs and rows",
                  b is not None and a is not None and b.platter(100, 69) and not b.platter(70, 226) and not b.platter(40, 122)
                  and a.platter(270, 69) and near(a.at(100, 69), 0x1c1c1e) and out['rows'].get('ra') == EQ_ADVANCED
                  and out['rows'].get('rs') == EQ_SIMPLE and out['trace'] and out['trace'][-1].get('eqtab') == 0
                  and out['trace'][-1].get('eqbar') == 1, f"{out['rows'].get('ra')} {out['rows'].get('rs')} "
                  f"{out['trace'][-1] if out['trace'] else None}")
    out = run(lead + ['tick -4', 'rest', 'key next', 'rest', 'rows @ra.txt', 'key prev', 'rest', 'rows @rs.txt', 'touch 270 82',
                      'rest', 'lift', 'rest', 'rows @rt.txt', 'tick 1', 'rest', 'key return', 'rest', 'rows @rp.txt'])
    good &= check('On the tabs Next opens Advanced and Previous Simple; a tap on the right half opens Advanced; Return there '
                  'leaves the page, back on Playback, and no word but eq state is sent',
                  out['rows'].get('ra') == EQ_ADVANCED and out['rows'].get('rs') == EQ_SIMPLE and out['rows'].get('rt') == EQ_ADVANCED
                  and 'EQ' in [r.split('\t')[0] for r in out['rows'].get('rp', [])] and out['words'] == ['eq state'],
                  f"{out['rows'].get('ra')} {out['rows'].get('rs')} {out['rows'].get('rt')} {out['rows'].get('rp')} {out['words']}")

    adv = lead + advanced()
    played = EqStandIn(mode='peq', name='Rock', preamp=-3.5, auto=0, balance=1, count=12, eq3=[1, 0, -1.5])
    played.bands[0].update(on=1, gain=3)
    played.bands[1].update(on=2, type=3)
    played.bands[11].update(on=1, type=6, freq=50, q=30)
    out = run(lead + ['rows @rs.txt'] + advanced() + ['rows @ra.txt'], eq=played,
              config='[IPOD]\nLIGHT=0\n[Q2POD]\nEQOUTPUT=1\n')
    want_a = (['Reset to defaults', 'Enabled', 'EQ per Output\tOn', 'Balance\tR 1', 'Preamp\t-3.5', 'Presets\tRock',
               '1  Peaking 31 Hz\t+3.0 dB', '2  Low pass 63 Hz L\tOn'] + EQ_ADVANCED[8:15] + ['10  Peaking 16000 Hz\tOff',
               '11  Peaking 1000 Hz\tOff', '12  Notch 50 Hz\tOn', '13  Peaking 1000 Hz\tOff'])
    good &= check("`eq state`'s values shown: Simple's Presets the PEQ playing (Rock) and its gains, Advanced's Balance R 1, "
                  'Preamp -3.5, EQ per Output On, the bands to one past the 12 in use',
                  out['rows'].get('rs') == ['Enabled', 'Presets\tRock', 'Reset'] and out['rows'].get('ra') == want_a
                  and [out['trace'][-1].get(k) for k in ('low', 'mid', 'high')] == [2, 0, -3],
                  f"{out['rows'].get('rs')} {out['rows'].get('ra')} {out['trace'][-1] if out['trace'] else None}")

    # the switches: Simple's on (the 3EQ), Advanced's on (the PEQ) and off
    out = run(lead + on_simple('Enabled') + ['key centre', 'run 100'] + advanced('Enabled') + to('Enabled', EQ_ADVANCED)
              + ['key centre', 'run 100', 'key centre', 'run 100'])
    good &= check("Simple's Enabled says eq mode 3eq; Advanced's Enabled then eq mode peq and eq mode off",
                  out['words'][1:] == ['eq mode 3eq', 'eq mode peq', 'eq mode off'] and out['eq'].mode == 'off', str(out['words']))

    # Simple's sliders: a word a step, clamped; R sends only with a gain set
    high = EqStandIn(eq3=[0, 0, 5.5])
    out = run(lead + ['key centre', 'run 50', 'tick 2', 'run 50', 'tick -1', 'run 50', 'key centre', 'run 50']
              + ['tick 2', 'rest', 'key centre', 'run 50', 'tick 3', 'run 50', 'key centre', 'run 50', 'rows @rs.txt'], eq=high)
    good &= check('Low grabbed and turned 2 then -1 says eq 3eq 0.5 0 5.5, eq 3eq 1 0 5.5, eq 3eq 0.5 0 5.5; High at 5.5 turned 3 '
                  'says eq 3eq 0.5 0 6 alone, showing +6',
                  out['words'][1:] == ['eq 3eq 0.5 0 5.5', 'eq 3eq 1 0 5.5', 'eq 3eq 0.5 0 5.5', 'eq 3eq 0.5 0 6']
                  and out['trace'] and out['trace'][-1].get('high') == 12, f"{out['words']} {out['trace'][-1] if out['trace'] else None}")

    # Simple's vertical sliders (patch/slider_page.c eq_rows_paint, in the page under the status row's 58 px): columns at
    # x 62, 187 and 312, a 4 px Track line from y 208 to 244, 0 dB at y 226 and 3 px a dB; the fill from 0 dB to the gain
    # in the accent (Text Tertiary while no EQ plays), a 14 px white knob, ringed 2 px in the accent on the wheel's; the
    # name centred on y 258 and the gain on 274 in 15 px, Text Tertiary, Text Primary on the wheel's band (its gain while held)
    def ink(pic, x0, x1, y0, y1):
        return max(max(pic.at(x, y)) for x in range(x0, x1) for y in range(y0, y1))

    on = run(lead + ['shot @v.ppm', 'key centre', 'rest', 'shot @g.ppm'], eq=EqStandIn(mode='3eq', eq3=[3, 0, -6]))
    off = run(lead + ['shot @v.ppm'], eq=EqStandIn(eq3=[3, 0, -6]))
    v, g, o = on['pics'].get('v'), on['pics'].get('g'), off['pics'].get('v')
    good &= check("Simple's sliders as today's: Low at +3 its knob at y 217 ringed, Mid's at 226 on the Track line (y 210), "
                  "High at -6 filled down to 244 in the accent (grey with the EQ off), names and gains Text Tertiary but "
                  "Low's name, Low's gain Text Primary once Centre holds it",
                  v is not None and g is not None and o is not None and near(v.at(62, 217), 0xffffff) and v.platter(70, 217)
                  and near(v.at(187, 226), 0xffffff) and near(v.at(187, 210), 0x333333) and v.platter(311, 231)
                  and near(o.at(311, 231), 0x858585) and ink(v, 30, 95, 250, 266) > 230 and 110 < ink(v, 155, 220, 250, 266) < 150
                  and 110 < ink(v, 20, 105, 266, 282) < 150 and ink(g, 20, 105, 266, 282) > 230,
                  v and f'{v.at(62, 217)} {v.at(70, 217)} {v.at(187, 226)} {v.at(187, 210)} {v.at(311, 231)} {o.at(311, 231)} '
                  f'{ink(v, 30, 95, 250, 266)} {ink(v, 155, 220, 250, 266)} {ink(v, 20, 105, 266, 282)} {ink(g, 20, 105, 266, 282)}')
    out = run(lead + ['tick 1', 'rest', 'tick 2', 'rest', 'tick -3', 'rest', 'rows @rs.txt', 'touch 62 214', 'rest',
                      'move 62 232', 'rest', 'lift', 'rest'])
    t = out['trace']
    good &= check('The wheel goes Low, Mid, High and stops there, then up onto Reset; a finger on Low sets it to its height '
                  '(y 214 +4 dB, y 232 -2 dB), a word each: eq 3eq 4 0 0, eq 3eq -2 0 0',
                  out['words'][1:] == ['eq 3eq 4 0 0', 'eq 3eq -2 0 0'] and t and t[-1].get('low') == -4
                  and any(f.get('eqstop') == 2 for f in t) and any(f.get('eqstop') == -1 and f.get('sel') == 2 for f in t),
                  f"{out['words']} {t[-1] if t else None}")
    out = run(lead + on_simple('Reset') + ['key centre', 'run 100', 'key centre', 'run 100'], eq=EqStandIn(eq3=[2, 0, 0]))
    good &= check("Simple's Reset with Low at 2 says eq 3eq 0 0 0 once, and again with all at 0 nothing",
                  out['words'][1:] == ['eq 3eq 0 0 0'], str(out['words']))

    # Advanced's Balance and Preamp: Auto past +12, -24 the floor
    out = run(adv + to('Balance', EQ_ADVANCED) + ['key centre', 'run 50', 'tick -3', 'run 50', 'key centre', 'run 50', 'tick 1',
                                                   'rest', 'key centre', 'run 50', 'tick -2', 'run 50', 'tick 2', 'run 50',
                                                   'key centre', 'run 50', 'rows @ra.txt'])
    good &= check('Balance turned -3 says eq balance -0.5, -1, -1.5 (L 1.5); Preamp from Auto -2 then 2 says eq preamp 12, '
                  '11.5, 12 and eq preamp auto', out['words'][1:] == ['eq balance -0.5', 'eq balance -1', 'eq balance -1.5',
                                                                      'eq preamp 12', 'eq preamp 11.5', 'eq preamp 12', 'eq preamp auto']
                  and 'Balance\tL 1.5' in out['rows'].get('ra', []) and 'Preamp\tAuto' in out['rows'].get('ra', []),
                  f"{out['words']} {out['rows'].get('ra')}")
    low = EqStandIn(preamp=-24, auto=0, balance=12)
    out = run(adv + to('Balance', EQ_ADVANCED) + ['key centre', 'run 50', 'tick 2', 'run 50', 'key centre', 'run 50', 'tick 1',
                                                   'rest', 'key centre', 'run 50', 'tick -2', 'run 50', 'key centre'], eq=low)
    good &= check('Balance at 12 turned up and Preamp at -24 turned down say nothing', out['words'][1:] == [], str(out['words']))

    # the band graph heading Advanced's rows (patch/peq_ui.c peq_paint, graph_x, graph_y; offsets.inc PEQ_GRAPH_*): 96 px
    # from y 106 (graph_head, three rows), x 16 to 358 from 20 Hz to 20 kHz, its plot y 6 to 78 for +15 to -15 dB (0 dB
    # at 148); the grid at 0 dB (#4a4a4a), +-6 and +-12 dB and at 100 Hz, 1 kHz and 10 kHz (x 95, 209, 323, #262626),
    # labelled under the plot in 12 px; the response a 2 px line in the accent's light tone over its fill, fading to clear
    # at 0 dB, grey with no fill while the PEQ is off; a ring on each band in use. The rows from y 202.
    def boost(mode):
        s = EqStandIn(mode=mode, count=1)
        s.bands[0].update(on=1, gain=6, freq=1000, q=1.41)
        return s
    def tone(px):
        return px[0] > 150 and px[0] - px[1] > 80 and px[0] - px[2] > 60
    on = run(adv + ['shot @g.ppm'], eq=boost('peq'))
    off = run(adv + ['shot @g.ppm'], eq=boost('off'))
    g, o = on['pics'].get('g'), off['pics'].get('g')
    col = lambda pic, x, y0, y1: [pic.at(x, y) for y in range(y0, y1)]  # noqa: E731
    good &= check('Advanced is headed by the band graph: a +6 dB peak at 1 kHz drawn to y 134 at x 209, ringed, its fill red '
                  'under it, the line flat at 0 dB at 109 Hz (x 100), the grid and its labels where the payload puts them, the '
                  'first row lit at y 202; with the PEQ off the line grey and no fill',
                  g is not None and o is not None and any(tone(c) for c in col(g, 213, 131, 137)) and near(g.at(209, 134), 0)
                  and any(tone(c) for c in col(g, 100, 145, 151)) and g.at(205, 141)[0] - g.at(205, 141)[1] >= 8
                  and near(g.at(50, 133), 0x262626) and near(g.at(95, 115), 0x262626)
                  and ink(g, 195, 225, 187, 201) > 120 and g.platter(20, 218) and not g.platter(20, 186)
                  and any(near(c, 0x666666) for c in col(o, 100, 145, 151)) and not any(tone(c) for c in col(o, 100, 120, 200))
                  and abs(o.at(205, 141)[0] - o.at(205, 141)[1]) < 8,
                  g and f"{col(g, 213, 131, 137)} {g.at(209, 134)} {col(g, 100, 145, 151)} {g.at(205, 141)} {g.at(50, 133)} "
                  f"{g.at(95, 115)} {ink(g, 195, 225, 187, 201)} {g.platter(20, 218)} {g.platter(20, 186)} {col(o, 100, 145, 151)} "
                  f"{[c for c in col(o, 100, 120, 200) if tone(c)]} {o.at(205, 141)}")

    # a band's page
    band = ['Band 1', 'Band', 'Type\tPeaking', 'Frequency\t98', 'Gain\t0', 'Q\t1.41']
    def one():  # a stand-in of its own each run: a run's changes stay in it
        s = EqStandIn()
        s.bands[0].update(freq=98)
        return s
    rows1 = list(EQ_ADVANCED)
    rows1[6] = '1  Peaking 98 Hz\tOff'
    on_band = adv + to('1  Peaking 98 Hz', rows1) + ['key centre', 'rest', 'rows @rb.txt']
    out = run(on_band + to('Gain', band) + ['key centre', 'run 50', 'tick 1', 'run 50', 'key centre', 'run 50', 'rows @rc.txt'], eq=one())
    good &= check("A band's page: Band, Type, Frequency, Gain and Q; Gain turned 1 says eq band 0 gain=0.5 and the band is on, "
                  'Channels under its switch', out['rows'].get('rb') == band and out['words'][1:] == ['eq band 0 gain=0.5']
                  and out['rows'].get('rc', [])[1:3] == ['Band', 'Channels\tBoth'], f"{out['rows'].get('rb')} {out['words']} {out['rows'].get('rc')}")
    out = run(on_band + to('Frequency', band) + ['key centre', 'run 50', 'tick 3', 'run 50', 'tick -2', 'run 50', 'key centre',
                                                  'run 50', 'tick 2', 'rest', 'key centre', 'run 50', 'tick 1', 'run 50', 'key centre',
                                                  'run 50', 'rows @rc.txt'], eq=one())
    good &= check('Frequency at 98 turned 3 then -2 says freq=99, 100, 110, 100, 99 (1 Hz under 100, 10 to 1000); Q turned 1 '
                  'says q=1.46', out['words'][1:] == [f'eq band 0 freq={f}' for f in (99, 100, 110, 100, 99)] + ['eq band 0 q=1.46']
                  and 'Q\t1.46' in out['rows'].get('rc', []), f"{out['words']} {out['rows'].get('rc')}")
    out = run(on_band + ['key centre', 'run 100', 'rows @rc.txt', 'tick 1', 'rest', 'key centre', 'run 100', 'tick 1', 'rest',
                         'key centre', 'rest'] + to('Notch', ['Peaking', 'Low shelf', 'High shelf', 'Low pass', 'High pass', 'Band pass', 'Notch'])
              + ['key centre', 'rest', 'rows @rd.txt'], eq=one())
    good &= check("The band's switch says on=1, Channels on=2 (Left), Type's Notch type=6, its page gone and Gain with it",
                  out['words'][1:] == ['eq band 0 on=1', 'eq band 0 on=2', 'eq band 0 type=6']
                  and out['rows'].get('rd') == ['Band 1', 'Band', 'Channels\tLeft', 'Type\tNotch', 'Frequency\t98', 'Q\t1.41'],
                  f"{out['words']} {out['rows'].get('rd')}")
    # typing a Frequency or Q (today's keyboard on its 123 page, peq_ui.c numbers): Centre held on the row opens the strip
    # in its number mode, the value selected so the first key replaces it; submitted, clamped as a step is, one word
    out = run(on_band + to('Frequency', band) + ['down centre', 'hold centre', 'let centre', 'rest', 'tick 1', 'rest', 'key centre',
                                                  'run 300', 'tick 1', 'rest', 'key centre', 'run 300', 'tick 3', 'rest', 'key centre',
                                                  'run 300', 'key play', 'api', 'rest', 'rows @rc.txt', 'tick 2', 'rest', 'down centre',
                                                  'hold centre', 'let centre', 'rest', 'tick 4', 'rest', 'key centre', 'run 300',
                                                  'tick 1', 'rest', 'key centre', 'run 300', 'key play', 'api', 'rest', 'rows @rd.txt',
                                                  'down centre', 'hold centre', 'let centre', 'rest', 'key centre', 'run 300',
                                                  'tick 10', 'rest', 'key centre', 'run 300', 'tick -5', 'rest', 'key centre', 'run 300',
                                                  'key play', 'api', 'rest', 'rows @re.txt'], eq=one())
    t = out['trace']
    good &= check('Frequency held opens the strip on 0 to 9 and a point (123, no switch); 1, 2, 5 typed over 98 says freq=125; '
                  'Q typed 45 says q=10 (a peak\'s most), then 0.5 says q=0.5',
                  out['words'][1:] == ['eq band 0 freq=125', 'eq band 0 q=10', 'eq band 0 q=0.5']
                  and 'Frequency\t125' in out['rows'].get('rc', []) and 'Q\t10.00' in out['rows'].get('rd', [])
                  and 'Q\t0.50' in out['rows'].get('re', []) and any(f.get('strip') == 1 and f.get('set') == 2 for f in t)
                  and max(f.get('stop', 0) for f in t if 'strip' in f) <= 12,
                  f"{out['words']} {out['rows'].get('rc')} {out['rows'].get('rd')} {out['rows'].get('re')}")
    out = run(adv + to('10  Peaking 16000 Hz', EQ_ADVANCED) + ['key centre', 'rest', 'rows @rb.txt'])
    good &= check("A slider's value fits its room: band 10's Frequency reads 16000, no unit", 'Frequency\t16000' in out['rows'].get('rb', []),
                  str(out['rows'].get('rb')))
    out = run(adv + to('EQ per Output', EQ_ADVANCED) + ['key centre', 'run 100'])
    good &= check(f'EQ per Output toasts "{NOT_YET}" and sends nothing', out['stats'].get('toast_text') == NOT_YET and out['words'][1:] == [],
                  f"{out['stats'].get('toast_text')!r} {out['words']}")

    # Reset to defaults: the danger card, on Cancel first
    out = run(adv + ['key centre', 'rest', 'key centre', 'rest', 'key centre', 'rest', 'tick 1', 'rest', 'key centre', 'api', 'rest'])
    good &= check('Reset to defaults asks on the danger card, opening on Cancel (nothing sent); Reset says eq reset, then eq state',
                  out['words'][1:] == ['eq reset', 'eq state'], str(out['words']))

    # the presets
    card = lambda **k: EqStandIn(card=['Mine', 'Bass Boost', 'Manual 01'], **k)  # noqa: E731
    presets = adv + to('Presets', EQ_ADVANCED) + ['key centre', 'api', 'rest']
    out = run(presets + ['rows @rp.txt'] + to('Bass Boost', EQ_PRESETS + ['Mine', 'Bass Boost']) + ['key centre', 'api', 'rest',
                                                                                                  'rows @ra.txt'], eq=card())
    good &= check("Presets lists today's four rows and the card's; Bass Boost says eq preset load card=Bass%20Boost, back on "
                  'Advanced with it as Presets\' value', out['rows'].get('rp') == EQ_PRESETS + ['Mine', 'Bass Boost', 'Manual 01']
                  and out['words'][1:] == ['eq preset list', 'eq preset load card=Bass%20Boost', 'eq state']
                  and 'Presets\tBass Boost' in out['rows'].get('ra', []), f"{out['rows'].get('rp')} {out['words']} {out['rows'].get('ra')}")
    for kw, toast in ((dict(skipped={'Mine': (3, 'Device')}), 'Loaded; skipped Device, 2 more'),
                      (dict(bad={'Mine': (4, 'unknown filter type')}), 'Line 4: unknown filter type')):
        out = run(presets + to('Mine', EQ_PRESETS + ['Mine']) + ['key centre', 'api', 'rest'], eq=card(**kw))
        good &= check(f'A load\'s answer is today\'s toast: "{toast}"', out['stats'].get('toast_text') == toast, repr(out['stats'].get('toast_text')))
    simple_stock = lead + on_simple('Presets') + ['key centre', 'api', 'rest', 'rows @rk.txt'] + to('Rock', EQ_STOCK)
    out = run(simple_stock + ['key centre', 'api', 'rest', 'rows @rs.txt'])
    good &= check("Simple's Presets lists stock's eight; Rock says eq preset load stock=Rock and eq mode peq, back on Simple, "
                  'Presets reading Rock', out['rows'].get('rk') == EQ_STOCK and out['words'][1:3] == ['eq preset list', 'eq preset load stock=Rock']
                  and 'eq mode peq' in out['words'] and out['rows'].get('rs', [])[1:2] == ['Presets\tRock'],
                  f"{out['rows'].get('rk')} {out['words']} {out['rows'].get('rs')}")
    out = run(presets + to('Save editor preset', EQ_PRESETS) + ['key centre', 'rest', 'key play', 'api', 'rest', 'rows @rp.txt'], eq=card())
    good &= check('Save editor preset opens the strip on the first free Manual NN; submitted it says eq preset save Manual%2002, '
                  'toasting "Saved as Manual 02", and the list has it', 'eq preset save Manual%2002' in out['words']
                  and out['stats'].get('toast_text') == 'Saved as Manual 02' and 'Manual 02' in out['rows'].get('rp', []),
                  f"{out['words']} {out['stats'].get('toast_text')!r} {out['rows'].get('rp')}")
    out = run(presets + to('Save editor preset', EQ_PRESETS) + ['key centre', 'rest', 'key play', 'api', 'rest', 'key centre', 'rest',
                                                                 'key centre', 'rest', 'key play', 'api', 'rest', 'tick 1', 'rest',
                                                                 'key centre', 'api', 'rest'], eq=card(hidden={'Manual 02'}))
    saves = [w for w in out['words'] if w.startswith('eq preset save')]
    good &= check("A name taken asks Replace on the danger card, opening on Cancel (nothing sent); Replace says ... replace",
                  saves == ['eq preset save Manual%2002', 'eq preset save Manual%2002', 'eq preset save Manual%2002 replace'], str(saves))
    out = run(presets + to('Rename a preset', EQ_PRESETS) + ['key centre', 'rest', 'key centre', 'rest', 'key centre', 'key play',
                                                              'api', 'rest'], eq=card())
    good &= check('Rename a preset, Mine, the strip on its name with a typed: eq preset rename Mine Minea, "Renamed to Minea"',
                  'eq preset rename Mine Minea' in out['words'] and out['stats'].get('toast_text') == 'Renamed to Minea',
                  f"{out['words']} {out['stats'].get('toast_text')!r}")
    out = run(presets + to('Delete a preset', EQ_PRESETS) + ['key centre', 'rest', 'key centre', 'rest', 'key centre', 'rest',
                                                              'key centre', 'rest', 'tick 1', 'rest', 'key centre', 'api', 'rest'], eq=card())
    dels = [w for w in out['words'] if 'delete' in w]
    good &= check('Delete a preset, Mine: the danger card on Cancel sends nothing; Delete says eq preset delete Mine, '
                  '"Deleted Mine; active EQ unchanged"', dels == ['eq preset delete Mine'] and out['eq'].card == ['Bass Boost', 'Manual 01']
                  and out['stats'].get('toast_text') == 'Deleted Mine; active EQ unchanged', f"{dels} {out['stats'].get('toast_text')!r}")
    return good


def display_keys(binary, work):
    """The Display settings' config.ini keys q2ui honours on Vamp OS, as today's payload does on today's Vamp, with no
    demo to tell it: 24-Hour Time ([SYSSET] TIME24H, the status row's clock), the accent ([IPOD] OLED_ACCENT), Track
    Time ([IPOD] NPTIME), the battery's look ([IPOD] BATTERY), Smart Awake ([IPOD] KEEPLIT), Cover Flow's Position Bar
    ([Q2POD] CFPOSITION) and Fast Navigation ([Q2POD] BIGLIBRARY), and Enlarged Album Art ([PLAYSET] COVERMODE)."""
    good = True
    held = []

    def svc(config, now=PLAY_NOW):
        def before(d):
            (d/'vamp').mkdir()
            (d/'config.ini').write_text(config)
            held.append(Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [SIDE_CAPS], 'now': [now]}))
            held.append(Service(d/'vamp/sys.sock', 'Q2SYS/1', {'caps': [SYS_CAPS], 'battery': [SYS_BATTERY], 'jack': ['jack po=0 bal=0'],
                                                                'screen': ['screen on'], 'watch': ['ok']}))
        return before

    def vamp(lines, config, *options, n=5):
        """q2ui on Vamp OS over config.ini's text: (pictures, stats, folder, Q2SYS/1's lines)"""
        held.clear()
        try:
            _, pics, stats, (_, _, d) = script(binary, work, n, ['api', 'rest'] + lines, '--api-dir', '@vamp', *options,
                                               queue=True, before=svc(config))
            return pics, stats, d, list(held[1].lines) if len(held) > 1 else []
        finally:
            for s in held:
                s.close()

    # 24-Hour Time: Vamp OS's clock in its form from config.ini (ui/api.c api_told's clock24=), as demo tells it today.
    # Light Mode's Auto and Night Shift read the time (ui/config.c config_light_now), and a run given no time reads the
    # wall clock, so both runs fix Light Mode (LIGHT=0 and 1) and the time (--clock-at; the reference's text after it
    # keeps it): the picture is the same at any hour and in any zone the suite runs in. The times are 22:13 UTC and
    # local midnight and noon, where the 12-hour form reads 12.
    local = time.mktime((2023, 11, 14, 0, 30, 0, 0, 0, -1))
    for light in ('0', '1'):
        for at in (1700000000, int(local), int(local) + 12 * 3600):
            t = time.localtime(at)
            for h24, want in (('0', f'{(t.tm_hour + 11) % 12 + 1}:{t.tm_min:02d}'), ('1', f'{t.tm_hour:02d}:{t.tm_min:02d}')):
                what = f'On Vamp OS TIME24H {h24}, LIGHT {light}'
                try:
                    got = vamp(['shot @row.ppm'], f'[SYSSET]\nTIME24H={h24}\n[IPOD]\nLIGHT={light}\n', '--clock-at', str(at))[0]['row']
                    ref = vamp(['shot @row.ppm'], f'[IPOD]\nLIGHT={light}\n', '--clock-at', str(at), '--clock', want)[0]['row']
                    a = [got.at(x, y) for y in range(8, 34) for x in range(10, 140)]
                    b = [ref.at(x, y) for y in range(8, 34) for x in range(10, 140)]
                    good &= check(f"{what} reads the status row's clock {want}", a == b and any(max(c) > 100 for c in b),
                                  f'{sum(p != q for p, q in zip(a, b))} px differ')
                except (RuntimeError, KeyError) as e:
                    good &= check(f'{what} reads the clock {want}', False, str(e))
    # the accent, as the songs' list selects in it today (lists' check): absent Arterial, 10 Blue, 11 Arterial
    for stored, want in ((None, ACCENT), ('10', BLUE), ('11', ACCENT)):
        try:
            pic = vamp(['shot @bar.ppm'], '[IPOD]\n' + (f'OLED_ACCENT={stored}\n' if stored else ''), n=300)[0]['bar']
            bars = [pic.at(200, BAR_H + k * ROW_H + 16) for k in range(ROWS)]
            good &= check(f'On Vamp OS OLED_ACCENT {stored} selects in {want}', bars.count(want) == 1, str(bars))
        except (RuntimeError, KeyError) as e:
            good &= check(f'On Vamp OS OLED_ACCENT {stored} selects in {want}', False, str(e))
    # Track Time (patch/np_bar.c np_time_total): Now Playing's right-hand time the time left, "-3:08", unless NPTIME is
    # 1, then the song's length without a minus, "3:20" (PLAY_NOW's len=200)
    for stored, total in ((None, False), ('0', False), ('1', True), ('2', False)):
        try:
            held.clear()
            trace, _, _, _ = script(binary, work, 5, ['api', 'rest', 'run 300'], '--page', 'now', '--api-dir', '@vamp', queue=True,
                                    before=svc('[IPOD]\n' + (f'NPTIME={stored}\n' if stored else '')))
            right = next((t['right'] for t in reversed(trace) if 'right' in t), None)
            ok = right == '3:20' if total else isinstance(right, str) and right.startswith('-')
            good &= check(f"On Vamp OS NPTIME {stored} shows Now Playing's {'length, 3:20' if total else 'time left, -m:ss'} at the right",
                          ok, str(right))
        except RuntimeError as e:
            good &= check(f'On Vamp OS NPTIME {stored} sets the right-hand time', False, str(e))
        finally:
            for s in held:
                s.close()
    # the battery's look (theme.xml's battery option, patch/nav/lyrics_status_bar.c paint_battery): BATTERY 1 is the
    # percentage alone, "73%", where the slim battery stands (its grey outline gone), in the ink unless a cable charges
    # it (green); 0, absent or another value the battery
    power = pathlib.Path(tempfile.mkdtemp(dir=work))
    (power/'battery').mkdir()
    (power/'battery/capacity').write_text('73\n')
    for stored, cable in ((None, False), ('0', False), ('1', False), ('1', True), ('3', False)):
        (power/'battery/status').write_text('Charging\n' if cable else 'Discharging\n')
        try:
            pic = vamp(['shot @row.ppm'], '[IPOD]\n' + (f'BATTERY={stored}\n' if stored else ''), '--power', power)[0]['row']
            box = [pic.at(x, y) for y in range(12, 32) for x in range(270, 316)]
            grey = sum(p == (0x6e, 0x6e, 0x6e) for p in box)
            white = sum(min(p) > 200 for p in box)
            green = sum(p[1] > 150 and p[0] < 120 and p[2] < 150 for p in box)
            if stored == '1':
                ok = grey == 0 and (green > 15 if cable else white > 15)
            else:
                ok = grey > 20
            good &= check(f"On Vamp OS BATTERY {stored}{' on a cable' if cable else ''} shows the "
                          f"{'percentage' if stored == '1' else 'slim battery'} at the status row's right", ok, f'{grey} {white} {green}')
        except (RuntimeError, KeyError) as e:
            good &= check(f'On Vamp OS BATTERY {stored} sets the battery\'s look', False, str(e))
    # Smart Awake (patch/nav/now_playing.c keep_lit_poll): a song playing with its lyrics in front (or Now Playing's About,
    # ui/awake.c, not run here: it needs Q2LIB/1's about to open) is a use once a second, Q2SYS/1 `awake` (docs/platform/system.md), so the screen stays on; KEEPLIT 0 (on unless
    # chosen), a song paused or Now Playing itself in front sends none
    paused = PLAY_NOW.replace('state=1', 'state=2')
    for stored, page, now, want in ((None, 'lyrics', PLAY_NOW, True), ('1', 'lyrics', PLAY_NOW, True), ('5', 'lyrics', PLAY_NOW, True),
                                    ('0', 'lyrics', PLAY_NOW, False), (None, 'lyrics', paused, False), (None, 'now', PLAY_NOW, False)):
        held.clear()
        try:
            _, _, stats, _ = script(binary, work, 5, ['api', 'rest', 'run 3500'], '--page', page, '--api-dir', '@vamp', '--api', 'auto', queue=True,
                   before=svc('[IPOD]\n' + (f'KEEPLIT={stored}\n' if stored else ''), now))
            awake = held[1].lines.count('awake')
            what = f"KEEPLIT {stored}, {'paused' if now is paused else 'playing'}, {page} in front"
            good &= check(f"On Vamp OS {what}: {'awake once a second' if want else 'no awake'}",
                          awake >= 3 if want else awake == 0, f"{awake} {stats.get('top')} {stats.get('playing')}")
        except RuntimeError as e:
            good &= check(f'On Vamp OS Smart Awake on {page}', False, str(e))
        finally:
            for s in held:
                s.close()
    # Cover Flow's Position Bar (patch/coverflow_position.c, docs/internals.md#cover-flow-browsing-position), read from
    # config.ini as every key here on both systems (ui/config.c): with CFPOSITION 1 the covers moving show it, its thumb
    # further along the further they go, held 800 ms and faded by 300 more; off (absent or 0) never, nor before a move
    ini = pathlib.Path(tempfile.mkdtemp(dir=work))/'config.ini'
    for stored in (None, '0', '1'):
        ini.write_text('[Q2POD]\n' + (f'CFPOSITION={stored}\n' if stored else ''))
        trace, _, _ = script(binary, work, 400, ['rest', 'tick 3', 'run 400', 'tick 3', 'run 400', 'rest'], '--page', 'coverflow',
                             '--config', ini)
        bars = [(t.get('posbar'), t.get('posx')) for t in trace]
        first = next((i for i, (a, _) in enumerate(bars) if a), None)
        if stored == '1':
            xs = [x for a, x in bars if a == 255]
            ok = first is not None and first > 0 and bars[0][0] == 0 and xs and xs[-1] > xs[0] and bars[-1][0] == 0
        else:
            ok = first is None and all(a == 0 for a, _ in bars)
        good &= check(f"CFPOSITION {stored}: {'the Position Bar shows as the covers move, its thumb along with them, and fades' if stored == '1' else 'no Position Bar'}",
                      ok, f'{bars[:2]} {bars[-2:]} {first}')
    return good


# Settings > General on Vamp OS (ui/page_general.c): today's rows in their order (patch/nav/rows_settings.c sysset_order,
# then power_rows' Restart, Shut Down and Reset Settings) but Software Update, with no demo page behind them
GENERAL_VAMP = ['About', 'Storage', 'USB', 'Date & Time', 'Keyboard', 'App Store', 'Network', 'Restart', 'Shut Down', 'Reset Settings']
# no word on VampOS: toasts (Restart and Shut Down have theirs, Q2SYS/1 `reboot` and `power off`: general_vamp)
GENERAL_NOT_YET = ['Storage', 'App Store']
# General > Date & Time on Vamp OS (ui/page_datetime.c), as a config.ini with none of its keys shows it
DATETIME_ROWS = ['Set Time Automatically', '24-Hour Time', 'Automatic Time Zone', 'Time Zone\tUTC']


def dumped(d, name):
    """A script's dump (rows, captions) as its lines; none when it was not written"""
    return (d/name).read_text().splitlines() if (d/name).exists() else []


def row_ticks(rows, label):
    """the wheel's ticks from a page's first row to the row of that title (a dump's line, its title before a tab), one
    at a time past a few, slow enough that none accelerates (patch/wheel_accel.h WA_RUN_MS)"""
    n = [r.split(chr(9))[0] for r in rows].index(label)
    return ([f'tick {n}'] if n <= 8 else [x for _ in range(n) for x in ('tick 1', 'run 250')]) + ['rest']


class VampGeneral:
    """q2ui on Vamp OS at Settings > General, or a page under it, each step on the way chosen by its row's title in a
    dump of the page before. run(lines) gives (trace, stats, folder, what went down q2ui's pipe to q2gate, Q2SYS/1's
    lines, the pictures saved). sys maps Q2SYS/1 commands to their answers over the stand-in's own; net, given, is a
    Q2NET/1 status line for a stand-in of it."""

    def __init__(self, binary, work, sys=None, net=None, lead=None):
        self.binary, self.work, self.sys, self.net = binary, work, dict(sys or {}), net
        self.lead = list(lead) if lead is not None else None
        if self.lead is None:
            self.lead = ['api', 'rest']
            for label in ('Settings', 'General'):
                self.lead = self.into(label).lead

    def into(self, label, config=''):
        """the same, one page further: the row of that title on the page this one is at"""
        d = self.run(['rows @walk.txt'], config=config)[2]
        return VampGeneral(self.binary, self.work, self.sys, self.net,
                           self.lead + row_ticks(dumped(d, 'walk.txt'), label) + ['key centre', 'rest'])

    def run(self, lines, config='', code=0, opts=(), sys=None, files=None, glyphs=None):
        """files maps a name to the text written in the run's folder before it starts (q2gate's car file, `car`);
        glyphs a theme image's name (usbtoast_ejected) to the colour of a 15 px square put in the icons folder as it"""
        held = []
        answers = {'caps': [SYS_CAPS], 'battery': [SYS_BATTERY], 'jack': ['jack po=0 bal=0'], 'screen': ['screen on'],
                   'watch': ['ok'], **self.sys, **(sys or {})}

        def svc(d):
            (d/'vamp').mkdir()
            (d/'config.ini').write_text('[IPOD]\nLIGHT=0\n' + config)
            for name, text in (files or {}).items():
                (d/name).write_text(text)
            for name, rgb in (glyphs or {}).items():
                png(d/f'oled_{name}.png', 15, 15, rgb)
            held.append(Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [SIDE_CAPS], 'now': [PLAY_NOW]}))
            held.append(Service(d/'vamp/sys.sock', 'Q2SYS/1', answers))
            if self.net:
                held.append(Service(d/'vamp/net.sock', 'Q2NET/1', {'caps': [NET_CAPS], 'status': [self.net], 'watch': ['ok']}))
        try:
            trace, pics, stats, (_, _, d), said = script(self.binary, self.work, 60, self.lead + lines, '--page', 'home',
                                                          '--api-dir', '@vamp', *opts, code=code, queue=True, ctl=True,
                                                          before=svc)
            return trace, stats, d, said, list(held[1].lines), pics
        finally:
            for s in held:
                s.close()


def zone_table():
    """Today's zone table (tools/build.py TIMEZONES, read as a literal) as VampOS names its zones at the pin
    (tools/vampos.py ZONE_FOR_RULE: a POSIX rule for a zone stock's tzdata had wrong takes its name): (zones, cities),
    or None when the pin is not in this repository"""
    import ast
    tree = ast.parse((ROOT/'tools/build.py').read_text())
    table = next(ast.literal_eval(n.value) for n in tree.body if isinstance(n, ast.Assign)
                 and any(isinstance(t, ast.Name) and t.id == 'TIMEZONES' for t in n.targets))
    vampos = git('show', f'{vamp_pin()}:tools/vampos.py')
    if vampos.returncode:
        return None
    rules = ast.literal_eval(re.search(r'^ZONE_FOR_RULE = (\{.*?\})', vampos.stdout, re.S | re.M).group(1))
    return [rules.get(tz, tz) for _, tz in table], [label.split(' ', 1)[1] for label, _ in table]


USB_ROWS = ['Automatic', 'Transfer Files', 'USB Audio', 'Charge Only', 'Ask Every Time', 'USB Debugging']  # usb_pick_order


def usb_vamp(binary, work):
    """General > USB on Vamp OS, q2ui's own (ui/page_usb.c): today's picker's six rows (patch/usb_ui.c, USB Debugging
    shown as a --dev build shows it: VampOS has no release and dev images), the status file's `usb` (from [Q2POD] USBPICK) ticked and selected as it opens, that choice's note under
    the rows, a pick `set usbpick N` down q2ui's pipe in VampOS's docs/gate.md numbering, ticked at once; with a cable
    in and Q2SYS/1's `usb` saying storage, leaving Transfer Files asks first on the card (Cancel sends nothing, Switch
    the pick), as usb_pick_click asks while the computer has the card, and with the cable on adb it asks nothing;
    Control Center's USB
    stop opens the same page."""
    good = True
    try:
        page = VampGeneral(binary, work).into('USB')
    except (RuntimeError, ValueError) as e:
        return check("On Vamp OS Home > Settings > General > USB is reached by its rows' titles", False, str(e))
    trace, stats, d, said, _, _ = page.run(['rows @rows.txt'])
    rows = dumped(d, 'rows.txt')
    good &= check("USB on Vamp OS is q2ui's own: today's six rows, Automatic ticked and selected with no key, its note "
                  'under them, nothing sent, no toast', rows == USB_ROWS + ['A car plays the Q2 through its speakers.', 'A computer opens the SD card.'] and trace[-1].get('checked') == 0
                  and trace[-1]['sel'] == 0 and not said and not stats.get('toast_text'), f'{rows} {trace[-1:]} {said}')
    trace, _, d, said, _, _ = page.run(['rows @rows.txt'], config='[Q2POD]\nUSBPICK=2\n')
    good &= check('USBPICK 2 opens on Transfer Files ticked and selected, its note shown on its two lines',
                  trace[-1].get('checked') == 2 and trace[-1]['sel'] == 1 and not said and dumped(d, 'rows.txt')[6:] ==
                  ['A computer opens the SD card on every cable.', 'Stop on its page goes back to Automatic.'], f'{dumped(d, "rows.txt")} {trace[-1:]}')
    for label, n in (('USB Audio', 3), ('Charge Only', 1), ('Ask Every Time', 5), ('Transfer Files', 2), ('USB Debugging', 4)):
        trace, stats, _, said, _, _ = page.run(row_ticks(USB_ROWS, label) + ['key centre', 'run 100', 'key centre', 'run 100'])
        good &= check(f'{label} picked says set usbpick {n}, ticked at once, the page stays; picked again it says nothing',
                      said == [f'set usbpick {n}'] and trace[-1].get('checked') == n and not stats.get('toast_text'),
                      f'{said} {trace[-1:]}')
    _, _, _, said, _, _ = page.run(['key centre', 'run 100'])
    good &= check('Automatic, already the choice, picked says nothing', said == [], str(said))
    cable = {'battery': [SYS_BATTERY.replace('cable=0', 'cable=1')], 'usb': ['usb storage']}
    files = '[Q2POD]\nUSBPICK=2\n'
    to_audio = ['api', 'tick 1', 'rest']  # Q2SYS/1's usb answered, then from Transfer Files' row, where the page opens
    _, stats, _, said, _, _ = page.run(to_audio + ['key centre', 'rest'], config=files, sys=cable)
    good &= check('A cable in, Transfer Files the choice: USB Audio asks on the card first and sends nothing yet',
                  bool(stats.get('card')) and said == [], f"{stats.get('card')!r} {said}")
    _, stats, _, said, _, _ = page.run(to_audio + ['key centre', 'rest', 'key centre', 'rest'], config=files, sys=cable)
    good &= check("The card's Cancel, lit as it opens, sends nothing", said == [] and not stats.get('card'), str(said))
    trace, _, _, said, _, _ = page.run(to_audio + ['key centre', 'rest', 'tick 1', 'rest', 'key centre', 'run 100'],
                                       config=files, sys=cable)
    good &= check("The card's Switch sends set usbpick 3, ticked", said == ['set usbpick 3'] and trace[-1].get('checked') == 3,
                  f'{said} {trace[-1:]}')
    _, stats, _, said, _, _ = page.run(['api', 'tick -1', 'rest', 'key centre', 'run 100'],
                                       config=files, sys=cable)
    good &= check("Automatic (the next cable's) from Transfer Files with a cable in asks nothing: set usbpick 0",
                  said == ['set usbpick 0'] and not stats.get('card'), f"{said} {stats.get('card')!r}")
    _, stats, _, said, sys_lines, _ = page.run(to_audio + ['key centre', 'run 100'], config=files, sys={**cable, 'usb': ['usb adb']})
    good &= check("A cable in on adb (Q2SYS/1's usb, asked as the page opens), Transfer Files remembered: USB Audio asks "
                  'nothing, set usbpick 3', said == ['set usbpick 3'] and not stats.get('card') and 'usb' in sys_lines,
                  f"{said} {stats.get('card')!r} {sys_lines}")
    _, stats, _, said, _, _ = page.run(to_audio + ['key centre', 'run 100'], config=files)
    good &= check('No cable: USB Audio from Transfer Files asks nothing, set usbpick 3', said == ['set usbpick 3']
                  and not stats.get('card'), str(said))
    # Control Center's USB stop, shown while a cable is in, opens the same page: no toast, no demo page asked
    try:
        trace, stats, d, said, _, _ = VampGeneral(binary, work, lead=['api', 'rest']).run(
            ['hold return', 'rest', 'tick 1', 'run 50', 'tick 9', 'run 50', 'key centre', 'run 500', 'rows @rows.txt'], sys=cable)
        good &= check("Control Center's USB stop with a cable in opens q2ui's picker, nothing asked of demo",
                      dumped(d, 'rows.txt')[:6] == USB_ROWS and not (d/'ask').exists() and not stats.get('toast_text'),
                      f"{dumped(d, 'rows.txt')} {stats.get('toast_text')!r}")
    except (RuntimeError, ValueError) as e:
        good &= check("Control Center's USB stop opens q2ui's picker", False, str(e))
    return good


# Car Remote's fixture values: a pairing code and a q2-iroh endpoint id that are no device's (the real ones are the
# owner's secrets and appear in no test)
CAR_CODE, CAR_IROH, CAR_ADDR = '123456', 'A' * 64, '10.0.0.5'
CAR_ONE, CAR_TWO = '0102030405060708', '1112131415161718'
CAR_PAIRED = 1700000000


def car_text(on=1, ble=0, code='-', iroh='-', relay='-', addr='-', phones=()):
    """q2gate's /tmp/q2ui.car as VampOS's docs/gate.md (Car Remote) words it at the pin: the six state lines, then a
    phone a line (id, connected, link, paired, last connected, the name escaped)"""
    head = [f'on {on}', f'ble {ble}', f'code {code}', f'iroh {iroh}', f'relay {relay}', f'addr {addr}']
    return '\n'.join(head + [' '.join(str(x) for x in p) for p in phones]) + '\n'


def car_vamp(binary, engine, work):
    """Settings > Car Remote on Vamp OS, q2ui's own (ui/page_carremote.c, today's patch/carremote_page.c) over q2gate's
    car file and words (VampOS's docs/gate.md at the pin): the switch alone while off (`set car 0|1`, shown at once), its
    caption; on, Pair a Phone and a row a phone with its state, or with none the note and Pair a Phone selected; a
    phone's page (Status, Paired, Last Connected, Rename, Forget Phone) opening on Rename, Rename sending `carrename ID
    NAME` escaped and Forget asking first and sending `carforget ID`; Pair a Phone sending `carpair` and `carpairend`
    and showing the QR code, the code alone or the steps by what the file says, its QR code the payload's text module for
    module; the pages following the file as it changes; Control Center's Car held opening the page; and the fixture's
    code and id in no trace or stats file."""
    import time as _time
    good = True
    now = DARK_AT  # the time every run is given (base_args), so Today and Yesterday are the same on any day
    yesterday = now - 86400
    wifi_phone = (CAR_ONE, 1, 0, CAR_PAIRED, 0, 'Test Phone')
    bt_phone = (CAR_TWO, 0, 1, CAR_PAIRED, yesterday, 'Back\\\\slash')  # the name Back\slash, escaped
    two = car_text(phones=(wifi_phone, bt_phone))
    paired = _time.localtime(CAR_PAIRED)
    paired_said = f"{_time.strftime('%b', paired)} {paired.tm_mday}" + (
        f', {paired.tm_year}' if paired.tm_year != _time.localtime(now).tm_year else '')
    dot = '·'
    try:
        page = VampGeneral(binary, work, lead=['api', 'rest']).into('Settings').into('Car Remote')
    except (RuntimeError, ValueError) as e:
        return check("On Vamp OS Home > Settings > Car Remote is reached by its rows' titles", False, str(e))

    def run(lines, car, files=None, **kw):
        trace, stats, d, said, _, pics = page.run(lines, files={'car': car, **(files or {})}, **kw)
        return trace, stats, d, said, pics

    def secret_free(d):
        text = (d/'trace').read_text() + ((d/'stats.json').read_text() if (d/'stats.json').exists() else '')
        return CAR_CODE not in text and CAR_IROH not in text

    trace, stats, d, said, _ = run(['rows @rows.txt', 'captions @caps.txt'], car_text(on=0))
    good &= check("Car Remote on Vamp OS is q2ui's own: off, the switch alone with today's caption, nothing sent, no toast",
                  dumped(d, 'rows.txt') == ['Car Remote'] and trace[-1].get('cpage') == 1 and trace[-1].get('con') == 0
                  and dumped(d, 'caps.txt')[:1] == ['Control your Vamp from Android Auto with the Vamp app.']
                  and not said and not stats.get('toast_text') and not (d/'ask').exists(),
                  f"{dumped(d, 'rows.txt')} {dumped(d, 'caps.txt')} {trace[-1:]} {said} {stats.get('toast_text')!r}")
    trace, _, d, said, _ = run(['key centre', 'run 100', 'rows @rows.txt'], car_text(on=0))
    good &= check('Centre on the switch while off sends set car 1, and the page shows the on rows at once',
                  said == ['set car 1'] and trace[-1].get('con') == 1 and dumped(d, 'rows.txt')[-1] == 'Pair a Phone',
                  f"{said} {dumped(d, 'rows.txt')} {trace[-1:]}")
    trace, _, d, said, _ = run(['rows @rows.txt'], car_text())
    good &= check('On with none paired: the note, then Pair a Phone, selected as the page opens',
                  dumped(d, 'rows.txt') == ['Car Remote', 'No Paired Phones', 'Open the Vamp app on your phone to pair',
                                            'Pair a Phone'] and trace[-1]['sel'] == 2 and not said,
                  f"{dumped(d, 'rows.txt')} {trace[-1:]} {said}")
    trace, _, d, said, _ = run(['rows @rows.txt'], two)
    want_rows = ['Car Remote', 'Pair a Phone', f'Test Phone\tConnected {dot} Wi-Fi', 'Back\\slash\tLast seen Yesterday']
    good &= check('On with two phones: Pair a Phone, then each phone in the file\'s order with its state, the switch '
                  'selected, its name unescaped', dumped(d, 'rows.txt') == want_rows and trace[-1]['sel'] == 0
                  and trace[-1].get('phones') == 2, f"{dumped(d, 'rows.txt')} {trace[-1:]}")
    trace, _, d, said, _ = run(['key centre', 'run 100', 'rows @rows.txt'], two)
    good &= check('Centre on the switch while on sends set car 0, the phones gone at once',
                  said == ['set car 0'] and dumped(d, 'rows.txt') == ['Car Remote'] and trace[-1].get('con') == 0,
                  f"{said} {dumped(d, 'rows.txt')}")

    # a phone's page
    trace, _, d, said, _ = run(['tick 2', 'run 300', 'key centre', 'run 400', 'rows @rows.txt'], two)
    good &= check("A phone's page: Status, Paired, Last Connected, Rename with its name, Forget Phone, opening on Rename",
                  dumped(d, 'rows.txt') == [f'Status\tConnected {dot} Wi-Fi', f'Paired\t{paired_said}', 'Last Connected\tNow',
                                            'Rename\tTest Phone', 'Forget Phone'] and trace[-1].get('cpage') == 2
                  and trace[-1]['sel'] == 3 and not said, f"{dumped(d, 'rows.txt')} {trace[-1:]} {said}")
    trace, _, d, _, _ = run(['tick 3', 'run 300', 'key centre', 'run 400', 'rows @rows.txt'], two)
    good &= check("The Bluetooth phone not connected: Not connected, last connected Yesterday",
                  dumped(d, 'rows.txt')[:3] == ['Status\tNot connected', f'Paired\t{paired_said}', 'Last Connected\tYesterday'],
                  str(dumped(d, 'rows.txt')))
    trace, stats, d, said, _ = run(['tick 3', 'run 300', 'key centre', 'run 400', 'key centre', 'run 400', 'key play', 'run 300'], two)
    good &= check("Rename opens the letter strip on the name; submitted it sends carrename ID NAME, the backslash escaped",
                  said == [f'carrename {CAR_TWO} Back\\\\slash'] and not stats.get('toast_text'), f"{said} {stats.get('toast_text')!r}")
    # the payload's cr_rename_done: the name's edge spaces gone, 31 bytes at most (gate.md's carrename, search_strip_text's
    # max), "Name can't be empty" and "Could not rename the phone"
    to_rename = ['tick 2', 'run 300', 'key centre', 'run 400', 'key centre', 'run 400', 'key play', 'run 300']
    for name, want, toast in (('  Road Pad ', ['Road Pad'], None), ('x' * 40, ['x' * 31], None), ('   ', [], "Name can't be empty"),
                              ('\\\\' * 31, [], 'Could not rename the phone')):
        one = car_text(phones=((CAR_ONE, 1, 0, CAR_PAIRED, 0, name),))
        trace, stats, d, said, _ = run(to_rename, one)
        good &= check(f"Rename of {name[:12]!r}: {want[0] if want else toast} (the payload's words), as cr_rename_done",
                      said == [f'carrename {CAR_ONE} {w}' for w in want] and (stats.get('toast_text') or None) == toast,
                      f"{said} {stats.get('toast_text')!r}")
    to_forget = ['tick 2', 'run 300', 'key centre', 'run 400', 'tick 1', 'run 300', 'key centre', 'run 400']
    trace, stats, d, said, _ = run(to_forget, two)
    good &= check('Forget Phone asks on the card first and sends nothing yet', bool(stats.get('card')) and said == [],
                  f"{stats.get('card')!r} {said}")
    trace, stats, d, said, _ = run(to_forget + ['key centre', 'run 400'], two)
    good &= check("The card's Cancel, lit as it opens, sends nothing and stays on the phone's page",
                  said == [] and not stats.get('card') and trace[-1].get('cpage') == 2, f"{said} {trace[-1:]}")
    trace, stats, d, said, _ = run(to_forget + ['tick 1', 'run 300', 'key centre', 'run 600'], two)
    good &= check("The card's Forget Phone sends carforget ID and goes back to Car Remote",
                  said == [f'carforget {CAR_ONE}'] and trace[-1].get('cpage') == 1, f"{said} {trace[-1:]}")
    gone = car_text(phones=(bt_phone,))
    trace, _, d, said, _ = run(['tick 2', 'run 300', 'key centre', 'run 400', 'carfile @gone', 'run 700', 'rows @rows.txt'],
                               two, files={'gone': gone})
    good &= check("A phone gone from the file (forgotten elsewhere) closes its page, back on Car Remote's rows without it",
                  trace[-1].get('cpage') == 1 and dumped(d, 'rows.txt') == ['Car Remote', 'Pair a Phone',
                                                                             'Back\\slash\tLast seen Yesterday'],
                  f"{trace[-1:]} {dumped(d, 'rows.txt')}")
    trace, _, d, _, _ = run(['carfile @two', 'run 700', 'rows @rows.txt'], car_text(), files={'two': two})
    good &= check('A phone paired while the page is open shows at the next look', dumped(d, 'rows.txt') == want_rows,
                  str(dumped(d, 'rows.txt')))

    # Pair a Phone: its words, the mode by what the file says
    pair = ['tick 1', 'run 300', 'key centre', 'run 400']
    for name, car, mode in (('neither link', car_text(phones=(wifi_phone,), code=CAR_CODE), 0),
                            ('the Wi-Fi', car_text(phones=(wifi_phone,), code=CAR_CODE, addr=CAR_ADDR), 1),
                            ('Bluetooth', car_text(phones=(wifi_phone,), ble=1), 1),
                            ('q2-iroh with no address or relay', car_text(phones=(wifi_phone,), code=CAR_CODE,
                                                                          iroh=CAR_IROH, ble=1), 1),
                            ('q2-iroh and the Wi-Fi', car_text(phones=(wifi_phone,), code=CAR_CODE, iroh=CAR_IROH,
                                                               addr=CAR_ADDR), 2)):
        trace, _, d, said, _ = run(pair, car)
        good &= check(f'Pair a Phone with {name}: carpair sent, its mode {("the steps", "the code", "the QR code")[mode]}',
                      said == ['carpair'] and trace[-1].get('cpage') == 3 and trace[-1].get('mode') == mode
                      and (trace[-1].get('qr', 0) > 0) == (mode == 2) and secret_free(d), f"{said} {trace[-1:]}")
    qr_car = car_text(phones=(wifi_phone,), code=CAR_CODE, iroh=CAR_IROH.lower(), addr=CAR_ADDR)
    _, _, d, said, pics = run(pair + ['shot @pair.ppm', 'key return', 'run 400'], qr_car)
    text = f'Q2MUSE:1:{CAR_CODE}:{CAR_IROH}:{CAR_ADDR}:'
    ok, why = qr_sampled(engine, pics['pair'], text, 20, 58, 180) if pics.get('pair') else (False, 'no picture')
    good &= check("Its QR code is the payload's text in capitals (Q2MUSE:1:CODE:IROH:ADDR:RELAY), module for module, on "
                  "the 180 px plate at (20, 58); Return closes it with carpairend", ok and said == ['carpair', 'carpairend']
                  and secret_free(d), f'{why} {said}')
    later = car_text(phones=(wifi_phone,), code=CAR_CODE, iroh=CAR_IROH, addr=CAR_ADDR)
    trace, _, d, _, _ = run(pair + ['carfile @later', 'run 700'], car_text(phones=(wifi_phone,), addr=CAR_ADDR),
                            files={'later': later})
    modes = [t.get('mode') for t in trace if t.get('cpage') == 3]
    good &= check('Pair a Phone follows the file: the code alone until q2gate has made a code and q2-iroh is up, then '
                  'the QR code', bool(modes) and modes[0] == 1 and modes[-1] == 2, str(modes[:1] + modes[-1:]))
    # a phone paired while Pair a Phone is up (a new id, or a phone's paired time changed: paired again): the page
    # closes; the toast naming it is q2carrd's (`toast icon=positive NAME%20paired` on Q2UI/1), not q2ui's
    waiting = car_text(phones=(wifi_phone,), addr=CAR_ADDR, code=CAR_CODE)
    again = car_text(phones=((CAR_ONE, 1, 0, CAR_PAIRED + 60, 0, 'Test Phone'),), addr=CAR_ADDR, code=CAR_CODE)
    left = car_text(phones=((CAR_ONE, 0, 0, CAR_PAIRED, now, 'Test Phone'),), addr=CAR_ADDR, code=CAR_CODE)
    for what, later in (('A phone added', two), ('A phone paired again', again)):
        trace, stats, d, said, pics = run(pair + ['carfile @paired', 'run 800'], waiting, files={'paired': later})
        good &= check(f'{what} to the file while Pair a Phone is up has paired: the page closes with carpairend, and q2ui '
                      "toasts nothing of its own (the pairing's toast is q2carrd's)", said == ['carpair', 'carpairend']
                      and trace[-1].get('cpage') == 1 and not stats.get('toast_text') and secret_free(d),
                      f"{said} {trace[-1:]} {stats.get('toast_text')!r}")
    trace, stats, d, said, _ = run(pair + ['carfile @left', 'run 800'], waiting, files={'left': left})
    good &= check('A phone leaving (connected 1 to 0) while Pair a Phone is up has not paired: the page stays, no toast',
                  said == ['carpair'] and trace[-1].get('cpage') == 3 and not stats.get('toast_text'),
                  f"{said} {trace[-1:]} {stats.get('toast_text')!r}")

    # Control Center's Car stop held opens the same page, nothing asked of demo
    try:
        trace, stats, d, said, _, _ = VampGeneral(binary, work, lead=['api', 'rest']).run(
            # Car the third stop on Vamp OS, past Bluetooth with no AirPlay circle (ui/page_control.c stop_shown)
            ['hold return', 'rest', 'tick 1', 'run 50', 'tick 2', 'run 50', 'hold centre', 'run 500', 'rows @rows.txt'],
            files={'car': two})
        good &= check("Control Center's Car held opens q2ui's Car Remote, nothing asked of demo",
                      dumped(d, 'rows.txt') == want_rows and not (d/'ask').exists() and not stats.get('toast_text'),
                      f"{dumped(d, 'rows.txt')} {stats.get('toast_text')!r}")
    except (RuntimeError, ValueError) as e:
        good &= check("Control Center's Car held opens q2ui's Car Remote", False, str(e))
    return good


def datetime_vamp(binary, work):
    """Settings > General on Vamp OS, today's rows in their order but Software Update, with no demo page behind them,
    each VampOS has no word for toasting "Not on VampOS yet"; and its Date & Time, q2ui's own (ui/page_datetime.c): Set Time Automatically and
    24-Hour Time down q2ui's pipe as VampOS's docs/gate.md (The pipe) words them (`set autotime`, `set clock24`), the
    second the same setting the status row's clock follows; Automatic Time Zone shown and toasting, as nothing on
    VampOS honours it; Time Zone, today's zone page (`set timezone N`, the index into today's table), a pick turning
    Automatic Time Zone off at once as q2gate does in the file."""
    good = True
    try:
        gen = VampGeneral(binary, work)
        dt = gen.into('Date & Time')
    except (RuntimeError, ValueError) as e:
        return check("On Vamp OS Home > Settings > General > Date & Time is reached by its rows' titles", False, str(e))

    _, stats, d, said, _, _ = gen.run(['rows @rows.txt'])
    good &= check("On Vamp OS Settings > General is today's rows in their order, nothing asked of demo, no toast",
                  dumped(d, 'rows.txt') == GENERAL_VAMP and not (d/'ask').exists() and not stats.get('toast_text') and not said,
                  f"{dumped(d, 'rows.txt')} {stats.get('toast_text')!r} {said}")
    for label in GENERAL_NOT_YET:
        _, stats, d, said, sys_lines, _ = gen.run(row_ticks(GENERAL_VAMP, label) + ['key centre', 'run 50'])
        good &= check(f'General\'s {label} (no word on VampOS) toasts "{NOT_YET}", sends nothing and asks demo for nothing',
                      stats.get('toast_text') == NOT_YET and said == [] and not (d/'ask').exists()
                      and not any(x.startswith(('set ', 'reset', 'about')) for x in sys_lines), f"{stats.get('toast_text')!r} {said}")

    _, stats, d, said, _, _ = dt.run(['rows @rows.txt'])
    good &= check("Date & Time on Vamp OS is q2ui's own: Set Time Automatically, 24-Hour Time, Automatic Time Zone and Time "
                  'Zone (UTC with no key), nothing sent, no toast', dumped(d, 'rows.txt') == DATETIME_ROWS
                  and not stats.get('toast_text') and not said and not (d/'ask').exists(),
                  f"{dumped(d, 'rows.txt')} {stats.get('toast_text')!r} {said}")
    for config, zone in (('[SYSSET]\nTIMEZONE=7\n', 'New York'), ('[SYSSET]\nTIMEZONE=44\n', 'Shanghai'),
                         ('[SYSSET]\nTIMEZONE=-1\n', 'Shanghai')):
        _, _, d, _, _, _ = dt.run(['rows @rows.txt'], config=config)
        good &= check(f'{config.split(chr(10))[1]} shows Time Zone {zone} (an index past the table, or under 0, is 22, as q2sysd '
                      'takes it)', dumped(d, 'rows.txt')[3:] == [f'Time Zone\t{zone}'], str(dumped(d, 'rows.txt')))
    # the switches: each Centre its gate.md word, from the file's value (a switch's state is in no dump: the word says it)
    for label, word, config, a, b in (('Set Time Automatically', 'autotime', '', 0, 1),
                                      ('Set Time Automatically', 'autotime', '[SYSSET]\nAUTOSYNCTIME=0\n', 1, 0),
                                      ('Set Time Automatically', 'autotime', '[SYSSET]\nAUTOSYNCTIME=2\n', 1, 0),
                                      ('24-Hour Time', 'clock24', '', 0, 1), ('24-Hour Time', 'clock24', '[SYSSET]\nTIME24H=0\n', 1, 0)):
        _, stats, _, said, _, _ = dt.run(row_ticks(DATETIME_ROWS, label) + ['key centre', 'run 50', 'key centre', 'run 50'],
                                         config=config)
        good &= check(f"{label} with {config.strip().replace(chr(10), ' ') or 'no key'}: Centre sends `set {word} {a}`, then `set {word} {b}`, "
                      'shown at once, no toast', said == [f'set {word} {a}', f'set {word} {b}'] and not stats.get('toast_text'),
                      str(said))
    _, stats, d, said, sys_lines, _ = dt.run(row_ticks(DATETIME_ROWS, 'Automatic Time Zone') + ['key centre', 'run 50'])
    good &= check(f'Automatic Time Zone\'s Centre toasts "{NOT_YET}" and sends nothing: nothing on VampOS looks the zone up',
                  stats.get('toast_text') == NOT_YET and said == [] and not any(x.startswith('set ') for x in sys_lines),
                  f"{stats.get('toast_text')!r} {said}")
    _, _, d, _, _, _ = dt.run(row_ticks(DATETIME_ROWS, 'Automatic Time Zone') + ['captions @caps.txt'])
    good &= check("No caption carries over from today's Vamp (its Automatic Time Zone names a lookup VampOS has not got)",
                  dumped(d, 'caps.txt') == ['', '', '', ''], str(dumped(d, 'caps.txt')))

    # 24-Hour Time and the status row's clock read the same setting: on unless TIME24H is 0. 17:13 local, where the
    # two forms differ ("5:13", "17:13"): at a morning hour they read alike and the check could not tell them apart.
    at = int(time.mktime((2023, 11, 14, 17, 13, 20, 0, 0, -1)))
    t = time.localtime(at)
    h12, h24 = f'{(t.tm_hour + 11) % 12 + 1}:{t.tm_min:02d}', f'{t.tm_hour:02d}:{t.tm_min:02d}'
    to24 = row_ticks(DATETIME_ROWS, '24-Hour Time')

    def band(pic):
        return [pic.at(x, y) for y in range(8, 34) for x in range(10, 140)]
    refs = {}
    try:
        for form in (h12, h24):
            refs[form] = band(dt.run(to24 + ['shot @row.ppm'], opts=('--clock-at', str(at), '--clock', form))[5]['row'])
        for stored, on in ((None, 1), ('0', 0), ('1', 1), ('2', 1)):
            config = f'[SYSSET]\nTIME24H={stored}\n' if stored else ''
            _, _, _, said, _, pics = dt.run(to24 + ['shot @row.ppm', 'key centre', 'run 50'], config=config,
                                            opts=('--clock-at', str(at)))
            form = h24 if on else h12
            good &= check(f"With {config.strip().replace(chr(10), ' ') or 'no TIME24H'} 24-Hour Time reads {'on' if on else 'off'} (its Centre "
                          f"`set clock24 {1 - on}`) and the status row's clock agrees, {form}",
                          said == [f'set clock24 {1 - on}'] and band(pics['row']) == refs[form] and refs[h12] != refs[h24],
                          f"{said} {sum(p != q for p, q in zip(band(pics['row']), refs[form]))} px differ")
    except (RuntimeError, KeyError) as e:
        good &= check("24-Hour Time and the status row's clock agree", False, str(e))

    # the zone page: today's, the saved zone first and ticked, every zone its city and its offset now
    table = zone_table()
    into = row_ticks(DATETIME_ROWS, 'Time Zone') + ['key centre', 'rest']
    trace, _, d, said, _, _ = dt.run(into + ['rows @zones.txt'], config='[SYSSET]\nTIMEZONE=7\n')
    zones = [r.split('\t') for r in dumped(d, 'zones.txt')]
    marks = [(t['sel'], t['checked']) for t in trace if 'checked' in t]
    good &= check("Time Zone opens today's zone page: New York (TIMEZONE 7) first, ticked and selected, then every other "
                  "zone of today's table once, each with its offset now (UTC-5, UTC+5:30), nothing sent",
                  table is not None and zones[:1] and zones[0][0] == 'New York' and marks[-1:] == [(0, 7)]
                  and sorted(z[0] for z in zones) == sorted(table[1])
                  and all(len(z) == 2 and re.fullmatch(r'UTC[+-]\d{1,2}(:\d\d)?', z[1]) for z in zones) and not said,
                  f'{zones[:2]} {marks[-1:]} {len(zones)} {said}')
    rows = [z[0] for z in zones]
    try:
        trace, _, _, said, _, _ = dt.run(into + row_ticks(rows, 'Tokyo') + ['key centre', 'run 100'], config='[SYSSET]\nTIMEZONE=7\n')
        marks = [t['checked'] for t in trace if 'checked' in t]
        good &= check('Tokyo picked says `set timezone 23` (its index in the table), ticked at once, the page stays',
                      said == ['set timezone 23'] and marks[-1:] == [23] and 'checked' in trace[-1], f'{said} {marks[-1:]}')
        # a zone picked by hand turns Automatic Time Zone off at once, as q2gate writes AUTOZONE 0 first: the page
        # after the pick is the one the file with both says
        back = into + row_ticks(rows, 'Tokyo') + ['key centre', 'run 100', 'key return', 'rest', 'rows @rows.txt', 'shot @after.ppm']
        _, _, d, said, _, pics = dt.run(back, config='[SYSSET]\nTIMEZONE=7\n')
        off = dt.run(row_ticks(DATETIME_ROWS, 'Time Zone') + ['shot @after.ppm'], config='[SYSSET]\nTIMEZONE=23\n[Q2POD]\nAUTOZONE=0\n')[5]
        on = dt.run(row_ticks(DATETIME_ROWS, 'Time Zone') + ['shot @after.ppm'], config='[SYSSET]\nTIMEZONE=23\n')[5]
        good &= check('Back on Date & Time after the pick, Time Zone reads Tokyo and Automatic Time Zone is off, the page as '
                      'the file q2gate writes (TIMEZONE 23, AUTOZONE 0) shows it',
                      dumped(d, 'rows.txt')[3:] == ['Time Zone\tTokyo'] and pics['after'].rgb == off['after'].rgb
                      and off['after'].rgb != on['after'].rgb, f"{dumped(d, 'rows.txt')} {said}")
    except (RuntimeError, ValueError, KeyError) as e:
        good &= check('A zone picked on the zone page', False, str(e))

    # the table and the words against the trees they come from: today's tools/build.py and VampOS's docs at the pin
    src = (ROOT/'ui/page_datetime.c').read_text()

    def c_list(name):
        return re.findall(r'"([^"]*)"', src.split(f'{name}[] = {{', 1)[1].split('};', 1)[0])
    good &= check("ui/page_datetime.c's zones and cities are today's table (tools/build.py TIMEZONES), its zones named as "
                  "VampOS's tools/vampos.py names them at the pin", table is not None and (c_list('zones'), c_list('cities')) == table,
                  '' if table is None else f'{len(c_list("zones"))} {len(table[0])}')
    gate = git('show', f'{vamp_pin()}:docs/gate.md').stdout
    sysd = git('show', f'{vamp_pin()}:docs/sysd.md').stdout
    if gate:
        good &= check('gate.md has the words the page sends, and sysd.md the defaults it shows (43 UTC, 22 past the table)',
                      '`set autotime`, `clock24`, `autozone` (0, 1), `timezone`' in gate and 'honoured by none' in gate
                      and 'is 22, Asia/Shanghai' in sysd and '43 (UTC' in sysd, '')
    return good


# Q2SYS/1 `about`'s answer as docs/platform/system.md shapes it: a beta's version, a commit, a card and /mnt/data
SYS_ABOUT = ('about product=Vamp version=9.8.7%20beta%202 firmware=V1.36 commit=0123456789abcdef0123456789abcdef01234567 '
             'card_total=64000000000 card_free=12345678901 data_total=209715200 data_free=104857600 serial=FIXTURE0001')
FIXTURE_MAC = '02:00:00:00:00:99'  # a Wi-Fi MAC no device has: the locally administered range
ABOUT_VAMP = ['Vamp\t9.8.7 beta 2', 'Firmware\tV1.36', 'Build\t0123456789ab', 'Songs\t60', 'Capacity\t64.00 GB',
              'Available\t12.34 GB', 'Internal Capacity\t0.20 GB', 'Internal Available\t0.10 GB', 'Wi-Fi Address\tUnknown',
              'IP Address\t10.0.0.2', 'Serial Number\tFIXTURE0001']


def about_vamp(binary, work):
    """General > About on Vamp OS (ui/page_general.c): Q2SYS/1 `about` asked as it opens, its answer shown (the product
    and version, the stock firmware, the commit as Build, the card's room and /mnt/data's as Internal), "Unknown" where
    the image says none and "No Card" for a card not mounted; the songs the Library's and the Wi-Fi address Q2NET/1
    status's ip= (IP Address, after Wi-Fi Address as today's About has them; Wi-Fi Address is the MAC, Unknown until Q2NET/1 says it); Serial Number last, as today's About ends, `about`'s serial= (a fixture value, never a device's), shown
    and written to no trace, stats or file of the run."""
    good = True
    try:
        about = VampGeneral(binary, work, sys={'about': [SYS_ABOUT]}, net=NET_ON + ' mac=' + FIXTURE_MAC).into('About')
    except (RuntimeError, ValueError) as e:
        return check("On Vamp OS Home > Settings > General > About is reached by its rows' titles", False, str(e))
    _, stats, d, said, sys_lines, _ = about.run(['api', 'rest', 'rows @rows.txt'])
    good &= check("About on Vamp OS asks Q2SYS/1 `about` once and shows its answer: Vamp and its version, Firmware, Build "
                  "(the commit's first 12), Songs, the card's Capacity and Available, Internal Capacity and Available "
                  "(/mnt/data), Wi-Fi Address Unknown (no MAC is served yet), IP Address from Q2NET/1, Serial Number last; nothing else sent, no toast",
                  dumped(d, 'rows.txt') == ABOUT_VAMP and sys_lines.count('about') == 1 and not said
                  and not stats.get('toast_text'), f"{dumped(d, 'rows.txt')} {sys_lines.count('about')} {said}")
    _, stats, d, _, _, _ = about.run(['api', 'rest'])
    secrets = (b'FIXTURE0001', FIXTURE_MAC.encode(), b'10.0.0.2')  # the device's own: its serial, Wi-Fi MAC and address
    seen = [(str(f), s) for f in d.rglob('*') if f.is_file() for s in secrets if s in f.read_bytes()]
    good &= check("The serial, the Wi-Fi MAC (a fixture's, in the status line though no row shows it) and the address reach no trace, "
                  "stats or other file of the run (the `rows` dump, a test script's, aside)",
                  not seen and not any(s.decode() in str(stats) for s in secrets), str(seen))
    plain = SYS_ABOUT.replace('version=9.8.7%20beta%202', 'version=none') \
        .replace('commit=0123456789abcdef0123456789abcdef01234567', 'commit=none') \
        .replace('card_total=64000000000 card_free=12345678901', 'card_total=0 card_free=0') \
        .replace('serial=FIXTURE0001', 'serial=none')
    _, _, d, _, _, _ = VampGeneral(binary, work, sys={'about': [plain]}, lead=about.lead).run(['api', 'rest', 'rows @rows.txt'])
    rows = dumped(d, 'rows.txt')
    good &= check('Where the image says none the row reads Unknown, a card not mounted (0 and 0) No Card, '
                  'a serial of none Unknown, with no Q2NET/1 address IP Address reads Not connected (as About words it), and Wi-Fi Address, whose MAC no service says yet, Unknown',
                  rows == ['Vamp\tUnknown', 'Firmware\tV1.36', 'Build\tUnknown', 'Songs\t60', 'Capacity\tNo Card',
                           'Available\tNo Card', 'Internal Capacity\t0.20 GB', 'Internal Available\t0.10 GB',
                           'Wi-Fi Address\tUnknown', 'IP Address\tNot connected', 'Serial Number\tUnknown'], str(rows))
    page = vamp_page('system')
    if page:
        shape = re.search(r'^< ~ (about .*)$', page, re.M)
        good &= check("The stand-in's answer has system.md's shape (its example's pattern, serial= at its end) and `about` "
                      'is among SYS_CAPS', shape is not None and re.fullmatch(shape.group(1), SYS_ABOUT) is not None
                      and re.fullmatch(shape.group(1), plain) is not None and ' about ' in SYS_CAPS + ' ', '')
    return good


# General > Reset Settings on Vamp OS (ui/page_reset.c): stock's reset_page's three rows
RESET_ROWS = ['Reset Settings Only', 'Reset Database', 'Full Factory Reset']
CANT_RESET = "Can't reset while running from the card"


def reset_vamp(binary, work):
    """General > Reset Settings on Vamp OS (ui/page_reset.c), against a stand-in Q2SYS/1 only (no check here or anywhere
    sends `reset` to a Q2): each row asks on the danger card first, opening on Cancel, so Centre at once sends nothing;
    the verb chosen sends `reset settings`, `reset database` or `reset all`; `err reset card` is the toast "Can't reset
    while running from the card", any other err "Couldn't reset"; a Q2SYS/1 without `reset` toasts and sends nothing.
    The card's look as the owner ruled: the lit answer gray whichever it is, red only the unlit verb, never the accent."""
    good = True
    try:
        page = VampGeneral(binary, work).into('Reset Settings')
    except (RuntimeError, ValueError) as e:
        return check("On Vamp OS Home > Settings > General > Reset Settings is reached by its rows' titles", False, str(e))
    _, stats, d, said, sys_lines, _ = page.run(['rows @rows.txt'])
    good &= check("Reset Settings on Vamp OS is q2ui's own: stock's three rows, nothing sent, no toast",
                  dumped(d, 'rows.txt') == RESET_ROWS and not said and not stats.get('toast_text')
                  and not any(x.startswith('reset') for x in sys_lines), f"{dumped(d, 'rows.txt')} {sys_lines}")
    for label, word in zip(RESET_ROWS, ('reset settings', 'reset database', 'reset all')):
        to = row_ticks(RESET_ROWS, label) + ['key centre', 'rest']
        _, stats, _, said, sys_lines, _ = page.run(to + ['key centre', 'rest'])
        good &= check(f'{label}: the card opens on Cancel, so Centre at once resets nothing and the card goes',
                      not any(x.startswith('reset') for x in sys_lines) and not stats.get('card') and not said, str(sys_lines))
        _, stats, _, said, sys_lines, _ = page.run(to + ['tick 1', 'rest', 'key centre', 'api', 'rest'])
        good &= check(f'{label}: the verb chosen sends Q2SYS/1 `{word}` once, nothing down the pipe, no toast at its ok',
                      [x for x in sys_lines if x.startswith('reset')] == [word] and not said and not stats.get('toast_text'),
                      f"{sys_lines} {stats.get('toast_text')!r}")
    verb = row_ticks(RESET_ROWS, 'Full Factory Reset') + ['key centre', 'rest', 'tick 1', 'rest', 'key centre', 'api', 'rest']
    for answer, toast in (('err reset card', CANT_RESET), ('err reset', "Couldn't reset")):
        _, stats, _, _, sys_lines, _ = page.run(verb, sys={'reset all': [answer]})
        good &= check(f'`{answer}` to `reset all` is the toast "{toast}"', stats.get('toast_text') == toast and 'reset all' in sys_lines,
                      repr(stats.get('toast_text')))
    _, stats, _, _, sys_lines, _ = page.run(verb, sys={'caps': [SYS_CAPS.replace(' reset', '')]})
    good &= check(f'A Q2SYS/1 without `reset` in its caps: the verb toasts "{NOT_YET}" and sends nothing',
                  stats.get('toast_text') == NOT_YET and not any(x.startswith('reset') for x in sys_lines), str(sys_lines))

    # the card's look, Dark: Cancel lit on the gray platter as it opens, the verb under it in Negative; the verb lit on
    # the same gray in Text Primary, no Negative and no accent (ui/notice.c, docs/oled-design.md#confirmation-card)
    negative, platter, primary = (0xff, 0x45, 0x3a), (0x3a, 0x3a, 0x3c), (255, 255, 255)
    try:
        pics = page.run(row_ticks(RESET_ROWS, 'Reset Settings Only') + ['key centre', 'rest', 'shot @ask.ppm', 'tick 1', 'rest',
                                                                      'shot @lit.ppm'])[5]
        ask, lit = pics['ask'], pics['lit']
        cancel = [y for y in range(44, 302) if ask.at(55, y) == platter]
        top = cancel[-1] + 1 if cancel else 0

        def band(pic, y0, y1):
            return {pic.at(x, y) for y in range(y0, y1) for x in range(60, 316)}

        def inked(colours, ink):
            return any(sum(abs(a - b) for a, b in zip(c, ink)) <= 24 for c in colours)
        unlit, lit_row, cancel_row = band(ask, top + 2, top + 30), band(lit, top + 2, top + 30), band(ask, top - 30, top - 2)
        good &= check('The card opens on Cancel, lit on the gray platter in Text Primary, never the accent; the verb under '
                      'it unlit in Negative', len(cancel) >= 28 and inked(cancel_row, primary) and ACCENT not in cancel_row | unlit
                      and inked(unlit, negative), f'{len(cancel)} gray rows, negative {inked(unlit, negative)}')
        good &= check('The verb lit is on the same gray in Text Primary: no Negative ink, no accent',
                      lit.at(55, top + 16) == platter and inked(lit_row, primary) and not inked(lit_row, negative)
                      and ACCENT not in lit_row, f'{lit.at(55, top + 16)}')
    except (RuntimeError, KeyError) as e:
        good &= check("The reset card's look", False, str(e))

    sysp = vamp_page('system')
    if sysp:
        good &= check("system.md has the three words, `err reset card` and the `reset` capability the page uses",
                      '`reset settings`, `reset database`, `reset all`' in sysp and '`err reset card`' in sysp
                      and 'capability word `reset`' in sysp and ' reset ' in SYS_CAPS + ' ', '')
    return good


def general_vamp(binary, work):
    """General's Restart and Shut Down on Vamp OS (ui/page_general.c), against a stand-in Q2SYS/1 alone: no check here
    or anywhere sends `reboot` or `power off` to a Q2. Each asks first as today's (patch/power_rows.c, feedback.c
    asks[]: the consequential card, Cancel then the verb), opening on Cancel lit in the accent, so Centre at once sends
    nothing and the card goes; the verb sends `reboot` or `power off` once, nothing down the pipe, no toast; a Q2SYS/1
    whose caps lack `reboot` or `power-off` toasts "Not on VampOS yet", asks nothing and sends nothing."""
    good = True
    try:
        page = VampGeneral(binary, work)
        _, _, d, _, _, _ = page.run(['rows @rows.txt'])
        rows = dumped(d, 'rows.txt')
    except (RuntimeError, ValueError) as e:
        return check("On Vamp OS Home > Settings > General is reached by its rows' titles", False, str(e))
    power = lambda lines: [x for x in lines if x in ('reboot', 'power off')]  # noqa: E731
    for label, word, cap in (('Restart', 'reboot', 'reboot'), ('Shut Down', 'power off', 'power-off')):
        to = row_ticks(rows, label) + ['key centre', 'rest']
        _, stats, _, said, sys_lines, _ = page.run(to)
        good &= check(f'{label}: Centre opens the card, nothing sent yet, and the card names no asker (today\'s has no name line)',
                      bool(stats.get('card')) and stats.get('card_from') == '' and not power(sys_lines)
                      and not said and not stats.get('toast_text'), f"{stats.get('card')!r} {stats.get('card_from')!r} {sys_lines}")
        _, stats, _, said, sys_lines, pics = page.run(row_ticks(rows, label) + ['shot @before.ppm', 'key centre', 'rest',
                                                                                 'shot @ask.ppm', 'key centre', 'rest'])
        lit = {k: [y for y in range(44, 302) if p.at(55, y) == ACCENT] for k, p in pics.items()}
        # the accent's platter moved off the row onto the card's Cancel
        accent = bool(lit.get('ask')) and lit.get('ask') != lit.get('before')
        good &= check(f'{label}: the card opens on Cancel lit in the accent (the consequential kind, no danger gray), so '
                      'Centre at once sends nothing and the card goes', accent and not power(sys_lines) and not stats.get('card')
                      and not said, f'accent {accent} {sys_lines}')
        _, stats, _, said, sys_lines, _ = page.run(to + ['tick 1', 'rest', 'key centre', 'api', 'rest'])
        good &= check(f'{label}: the verb chosen sends Q2SYS/1 `{word}` once, nothing down the pipe, no toast',
                      power(sys_lines) == [word] and not said and not stats.get('toast_text'), f"{sys_lines} {stats.get('toast_text')!r}")
        _, stats, _, said, sys_lines, _ = page.run(row_ticks(rows, label) + ['key centre', 'rest', 'tick 1', 'rest', 'key centre', 'rest'],
                                                   sys={'caps': [SYS_CAPS.replace(' ' + cap, '')]})
        good &= check(f'{label} with a Q2SYS/1 without `{cap}` in its caps toasts "{NOT_YET}", asks nothing, sends nothing',
                      stats.get('toast_text') == NOT_YET and not power(sys_lines) and not said, f"{stats.get('toast_text')!r} {sys_lines}")
    sysp = vamp_page('system')
    if sysp:
        good &= check("system.md has `power off` and `reboot` with their capability words `power-off` and `reboot`",
                      'Capability word `power-off`' in sysp and 'Capability word `reboot`' in sysp
                      and ' power-off ' in SYS_CAPS + ' ' and ' reboot ' in SYS_CAPS + ' ', '')
    return good


# General > Network on Vamp OS (ui/page_network.c): stock's netservice rows VampOS has words for, AirPlay's hidden
NETWORK_ROWS = ['DLNA', 'LocalSend']
LOCALSEND_ROWS = ['Ready to Receive', 'Send songs from LocalSend on a phone or computer while this page is open.']


def network_vamp(binary, work):
    """General > Network on Vamp OS (ui/page_network.c): DLNA, stock's [SYSSET] DLNA switch (on only at 1), down q2ui's
    pipe as `set dlna 0|1`; AirPlay's switch hidden, not toasted (VampOS has no AirPlay receiver: gate.md, Not here
    yet); LocalSend, its page sending `localsend 1` as it opens and `localsend 0` as it closes (q2sendd up meanwhile)."""
    good = True
    try:
        page = VampGeneral(binary, work).into('Network')
    except (RuntimeError, ValueError) as e:
        return check("On Vamp OS Home > Settings > General > Network is reached by its rows' titles", False, str(e))
    _, stats, d, said, _, _ = page.run(['rows @rows.txt', 'captions @caps.txt'])
    good &= check("Network on Vamp OS is q2ui's own: DLNA and LocalSend, no AirPlay row (hidden, not toasted), no captions, "
                  'nothing sent, no toast', dumped(d, 'rows.txt') == NETWORK_ROWS and dumped(d, 'caps.txt') == ['', '']
                  and not said and not stats.get('toast_text') and not (d/'ask').exists(), f"{dumped(d, 'rows.txt')} {said}")
    for config, a, b in (('', 1, 0), ('[SYSSET]\nDLNA=1\n', 0, 1), ('[SYSSET]\nDLNA=2\n', 1, 0)):
        _, stats, _, said, _, _ = page.run(row_ticks(NETWORK_ROWS, 'DLNA') + ['key centre', 'run 50', 'key centre', 'run 50'],
                                           config=config)
        good &= check(f"DLNA with {config.strip().replace(chr(10), ' ') or 'no key'}: Centre sends `set dlna {a}`, then "
                      f'`set dlna {b}`, shown at once, no toast', said == [f'set dlna {a}', f'set dlna {b}']
                      and not stats.get('toast_text'), str(said))
    to = row_ticks(NETWORK_ROWS, 'LocalSend') + ['key centre', 'rest']
    _, stats, d, said, _, _ = page.run(to + ['rows @ls.txt'])
    good &= check("LocalSend opens its page, receive-only as q2sendd is, saying `localsend 1` as it opens, no toast",
                  dumped(d, 'ls.txt') == LOCALSEND_ROWS and said == ['localsend 1'] and not stats.get('toast_text'),
                  f"{dumped(d, 'ls.txt')} {said}")
    _, _, d, said, _, _ = page.run(to + ['key return', 'rest', 'rows @back.txt'])
    good &= check('Return closes it with `localsend 0`, back on Network', said == ['localsend 1', 'localsend 0']
                  and dumped(d, 'back.txt') == NETWORK_ROWS, f"{said} {dumped(d, 'back.txt')}")
    gate = git('show', f'{vamp_pin()}:docs/gate.md').stdout
    services = git('show', f'{vamp_pin()}:docs/vamp-os-services.md').stdout
    if gate:
        good &= check("gate.md has `set dlna` and `localsend 1`/`localsend 0`, and AirPlay's switch among what is not here; "
                      "vamp-os-services.md has q2sendd receive-only (the send side not here yet)",
                      '`set dlna` (0, 1)' in gate and '`localsend 1`, `localsend 0`' in gate
                      and "General > Network's AirPlay switch" in gate.split('## Not here yet', 1)[1]
                      and 'Not here yet: the send side and the page' in services, '')
    return good


# Streaming on Vamp OS (ui/page_stream.c): the fixed rows' Show in Streaming keys (VampOS's docs/gate.md, `streamhide`),
# each a row VampOS's scope leaves out (TIDAL, Spotify, Tidal Downloads, Internet Radio, AirPlay), and the card apps the
# stand-in card below lists, by name
STREAM_KEYS = ('TIDAL', 'SPOTIFY', 'DOWNLOADS', 'RADIO', 'AIRPLAY')
STREAM_GONE = ('TIDAL', 'Spotify', 'Tidal Downloads', 'Internet Radio', 'AirPlay')
STREAM_APPS = ['Navi', 'Radio', 'Subsonic']
AHEAD_WORDS = ['Off', '1 Song', '2 Songs', '3 Songs']  # Download Ahead's values, [Q2POD] AHEAD 0 to 3


def stream_card(work, page):
    """A card holding the pinned packages.md's example apps (its ```q2app blocks: the folder, then each file beside the
    manifest), its transcript's .navi (an API 0 app with a catalogue=1 manifest and a run script, named here), and
    folders Streaming lists none of: a name that is no id, an API 0 manifest with no name=, a hidden and a game card app
    (today's q2app words), one with nothing to run, and Rockbox's folder (no manifest)"""
    card = pathlib.Path(tempfile.mkdtemp(dir=work))/'card'
    card.mkdir()

    def app(folder, manifest, *files):
        (card/folder).mkdir()
        if manifest is not None:
            (card/folder/'q2app').write_text(manifest)
        for f in files:
            (card/folder/f).write_text('#!/bin/sh\n')
    for m in re.finditer(r'```q2app (\S+) (?:ok|refused)([^\n]*)\n(.*?)```', page, re.S):
        app(m.group(1), m.group(3), *m.group(2).split())
    app('.navi', 'name=Navi\ncatalogue=1\n', 'run')
    app('.Bad_Id', 'name=Bad\n', 'run')
    app('.nameless', 'catalogue=1\n', 'run')
    app('.secret', 'name=Secret\nhidden=1\n', 'run')
    app('.snake', 'name=Snake\ngame=1\n', 'run')
    app('.norun', 'name=Nothing\n', 'q2-norun')
    app('.rockbox', None, 'rockbox', 'config.cfg')
    return card


class VampStream:
    """q2ui on Vamp OS at Settings > Streaming, or a page under it, each step chosen by its row's title in a dump of the
    page before, with the stand-in card's apps (--app-card) and, given pkg (its answers), a Q2PKG/1 stand-in. run(lines)
    gives (trace, stats, folder, what went down q2ui's pipe to q2gate, the lines Q2PKG/1 heard)."""

    def __init__(self, binary, work, card, pkg, lead=None, config='', now=None):
        self.binary, self.work, self.card, self.pkg, self.config = binary, work, card, pkg, config
        self.now, self.play_heard = now or PLAY_NOW, []  # Q2PLAY/1's now line; what it heard in the last run
        self.lead = list(lead) if lead is not None else None
        if self.lead is None:
            self.lead = ['api', 'rest']
            for label in ('Settings', 'Streaming'):
                self.lead = self.into(label).lead

    def into(self, label):
        """the same, one page further: the row of that title on the page this one is at"""
        d = self.run(['rows @walk.txt'])[2]
        return VampStream(self.binary, self.work, self.card, self.pkg,
                          self.lead + row_ticks(dumped(d, 'walk.txt'), label) + ['key centre', 'rest'], self.config, self.now)

    def run(self, lines, code=0):
        held = []

        def svc(d):
            (d/'vamp').mkdir()
            (d/'config.ini').write_text('[IPOD]\nLIGHT=0\n' + self.config)
            held.append(Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [SIDE_CAPS], 'now': [self.now]}))
            if self.pkg is not None:
                held.append(Service(d/'vamp/pkg.sock', 'Q2PKG/1', dict(self.pkg)))
        try:
            trace, _, stats, (_, _, d), said = script(self.binary, self.work, 60, self.lead + lines, '--page', 'home',
                                                      '--api-dir', '@vamp', '--app-card', self.card, code=code, queue=True,
                                                      ctl=True, before=svc)
            return trace, stats, d, said, list(held[1].lines) if self.pkg is not None else []
        finally:
            self.play_heard = list(held[0].lines) if held else []
            for s in held:
                s.close()


def conf_ticks(rows, label):
    """row_ticks on Configuration, whose Show in Streaming header the wheel passes over (ui/list.c: never selected)"""
    titles = [r.split(chr(9))[0] for r in rows]
    n = titles.index(label) - (titles.index('Show in Streaming') < titles.index(label))
    return [f'tick {n}', 'rest']


def stop_streaming(binary, work, card, pkg, conf, crows):
    """Configuration's Stop Streaming Services on Vamp OS (packages.md's `streaming stop` at the pin; today's
    stream_config.c sc_click): a stream's queue (now's source=url) playing or paused stopped first on Q2PLAY/1, then
    Q2PKG/1 `streaming stop`, whose ok N toasts "Streaming stopped"; without `streaming` in caps, today's NOT_YET."""
    good = True
    press = conf_ticks(crows, 'Stop Streaming Services') + ['key centre', 'api', 'run 300', 'api', 'run 300']
    extra = lambda lines: [x for x in lines if x not in ('Q2PLAY/1', 'caps', 'now', 'rating 0', 'watch')]  # noqa: E731
    for state, stops in ((1, True), (2, True), (0, False)):
        st = VampStream(binary, work, card, dict(pkg, **{'streaming stop': ['ok 1']}), conf.lead)
        st.now = np_now(source='url', state=state)
        if not state:  # nothing playing: Home has no Now Playing row, so the walk to Configuration is its own
            st = VampStream(binary, work, card, st.pkg, now=st.now).into('Configuration')
        _, stats, _, said, heard = st.run(press)
        good &= check(f'Stop Streaming Services with a source=url queue in state {state}: '
                      + ('Q2PLAY/1 `stop` first, then' if stops else 'no Q2PLAY/1 stop, and')
                      + ' Q2PKG/1 `streaming stop`, its ok 1 toasting "Streaming stopped"; nothing down the pipe',
                      extra(st.play_heard) == (['stop'] if stops else []) and heard[4:] == ['streaming stop']
                      and stats.get('toast_text') == 'Streaming stopped' and not said,
                      f'{st.play_heard} {heard} {stats.get("toast_text")!r} {said}')
    st = VampStream(binary, work, card, dict(pkg, **{'streaming stop': ['ok 0']}), conf.lead)
    _, stats, _, _, heard = st.run(press)
    good &= check('... a card song playing (no source=) is not stopped: only `streaming stop`, ok 0 still "Streaming stopped"',
                  extra(st.play_heard) == [] and heard[4:] == ['streaming stop'] and stats.get('toast_text') == 'Streaming stopped',
                  f'{st.play_heard} {heard} {stats.get("toast_text")!r}')
    st = VampStream(binary, work, card, dict(pkg, **{'streaming stop': ['err stop']}), conf.lead)
    _, stats, _, _, heard = st.run(press)
    good &= check('... an err stop toasts nothing', heard[4:] == ['streaming stop'] and not stats.get('toast_text'),
                  f'{heard} {stats.get("toast_text")!r}')
    st = VampStream(binary, work, card, dict(pkg, caps=['caps start stop status front uicaps watch']), conf.lead)
    st.now = np_now(source='url', state=1)
    _, stats, _, said, heard = st.run(press)
    good &= check(f'A q2pkgd whose caps lack `streaming`: Centre toasts "{NOT_YET}" and sends nothing anywhere',
                  stats.get('toast_text') == NOT_YET and not said and heard[4:] == [] and extra(st.play_heard) == [],
                  f'{stats.get("toast_text")!r} {said} {heard} {st.play_heard}')
    return good


def streaming_vamp(binary, work):
    """Settings > Streaming on Vamp OS, q2ui's own (ui/page_stream.c): the card apps VampOS's packages page (docs/platform/
    packages.md at the pin) says an app is, a folder .<id> with a q2app manifest, those today's Streaming lists (an API 0
    app with a run script, not hidden, not a game) and API 1's browse apps, by name; Centre on one asks Q2PKG/1 `start ID`
    and toasts its answer. TIDAL, Spotify, Tidal Downloads, Internet Radio and AirPlay are hidden, not toasted (out of
    VampOS's scope). Configuration: Stop Streaming Services (Q2PKG/1 `streaming stop`), Download Ahead ([Q2POD] AHEAD, `set ahead
    N`) and a Show in Streaming switch per card app (`streamhide KEY 0|1`, [Q2POD] STREAMHIDE), as gate.md words them.
    Today's Vamp still opens demo's Streaming page; Home on Vamp OS has no Rockbox row."""
    good = True
    page, gate = vamp_page('packages'), git('show', f'{vamp_pin()}:docs/gate.md').stdout
    if not page or not gate:
        return check('The pinned packages.md and gate.md are in this repository (test/vamp_docs.pin)', False, vamp_pin())
    caps, starts = None, {}
    for block in transcripts(page):
        for (k1, t1), (k2, t2) in zip(block, block[1:]):
            if k1 == '>' and k2 == '<' and t1 == 'caps':
                caps = t2
            if k1 == '>' and k2 == '<' and t1.startswith('start '):
                starts[t1] = [t2]
    good &= check("packages.md's Q2PKG/1 transcript gives the stand-in its caps and start answers: ok, err not-added, err app",
                  caps == 'caps start stop status streaming front uicaps watch' and starts.get('start navi') == ['ok']
                  and starts.get('start radio') == ['err not-added'] and starts.get('start dusk') == ['err app'], f'{caps} {starts}')
    good &= check("gate.md has Download Ahead's `set ahead` (0 to 3) and Show in Streaming's `streamhide KEY 0|1` with the "
                  "fixed rows' keys", '`set ahead` (0 to 3)' in gate and '`streamhide KEY 0\\|1`' in gate
                  and all(f'`{k}`' in gate for k in STREAM_KEYS), '')
    card = stream_card(work, page)
    pkg = {'caps': [caps], **starts}

    # today's Vamp: Settings > Streaming asks demo for its page, as before
    def today(lines, code=0):
        return script(binary, work, 60, lines, '--page', 'home', '--api', 'demo', '--app-card', card, code=code, queue=True)
    try:
        d = today(['rest', 'rows @h.txt'])[3][2]
        to = ['rest'] + row_ticks(dumped(d, 'h.txt'), 'Settings') + ['key centre', 'rest']
        d = today(to + ['rows @s.txt'])[3][2]
        d = today(to + row_ticks(dumped(d, 's.txt'), 'Streaming') + ['key centre', 'run 100'], code=3)[3][2]
        asked = (d/'ask').read_text() if (d/'ask').exists() else ''
        good &= check("On today's Vamp Settings > Streaming asks demo for its page (stream_page), as before", asked == 'stream_page\n',
                      repr(asked))
    except (RuntimeError, ValueError) as e:
        good &= check("On today's Vamp Settings > Streaming asks demo for its page", False, str(e))

    try:
        good &= streaming_vamp_os(binary, work, card, pkg)
    except (RuntimeError, ValueError) as e:
        good &= check("On Vamp OS Home > Settings > Streaming and its Configuration are reached by their rows' titles", False,
                      str(e))
    return good


def streaming_vamp_os(binary, work, card, pkg):
    """streaming_vamp's runs on Vamp OS"""
    good = True
    st = VampStream(binary, work, card, pkg)
    _, stats, d, said, heard = st.run(['run 120', 'rows @rows.txt', 'captions @caps.txt'])
    rows = dumped(d, 'rows.txt')
    good &= check("Streaming on Vamp OS is q2ui's own: the card's apps by name (API 0 with a run script, API 1 browse) then "
                  'Configuration; no TIDAL, Spotify, Tidal Downloads, Internet Radio or AirPlay row; nothing sent, no toast',
                  rows == STREAM_APPS + ['Configuration'] and not set(rows) & set(STREAM_GONE) and not said
                  and not stats.get('toast_text') and not (d/'ask').exists(), f'{rows} {said} {stats.get("toast_text")!r}')
    good &= check('Q2PKG/1 is connected to at the start and told its words and watched, and nothing else is said to it in two '
                  'seconds on Home and Streaming (uicaps, watch)', heard == ['Q2PKG/1', 'caps', 'uicaps sort', 'watch'], str(heard))
    good &= check("The app rows have no caption: Centre opens the app's page (card_open), as today's",
                  dumped(d, 'caps.txt') == [''] * 4, str(dumped(d, 'caps.txt')))
    old = VampStream(binary, work, card, dict(pkg, caps=['caps start stop status']), st.lead)  # a q2pkgd before `front`
    for label, toast, word in (('Navi', 'Navi started', 'start navi'), ('Radio', 'Radio is not installed', 'start radio')):
        _, stats, d, said, heard = old.run(row_ticks(rows, label) + ['key centre', 'api', 'run 30'])
        good &= check(f'With no `front` in its caps, Centre on {label} asks Q2PKG/1 `{word}` and toasts its answer, {toast!r}; nothing down the pipe',
                      heard[-1:] == [word] and stats.get('toast_text') == toast and not said, f'{heard} {stats.get("toast_text")!r}')
    _, stats, _, _, _ = VampStream(binary, work, card, None, st.lead).run(row_ticks(rows, 'Navi') + ['key centre', 'api', 'run 30'])
    good &= check("With no Q2PKG/1 to ask, Centre on Navi toasts \"Couldn't start Navi\"", stats.get('toast_text') == "Couldn't start Navi",
                  repr(stats.get('toast_text')))
    hid = VampStream(binary, work, card, pkg, st.lead, config='[Q2POD]\nSTREAMHIDE=TIDAL,radio,AIRPLAY\n')
    d = hid.run(['rows @rows.txt'])[2]
    good &= check('STREAMHIDE=TIDAL,radio,AIRPLAY leaves Radio out of Streaming', dumped(d, 'rows.txt') == ['Navi', 'Subsonic', 'Configuration'],
                  str(dumped(d, 'rows.txt')))

    conf = st.into('Configuration')
    _, stats, d, said, _ = conf.run(['rows @rows.txt'])
    want = ['Stop Streaming Services', 'Download Ahead\t2 Songs', 'Show in Streaming'] + STREAM_APPS
    crows = dumped(d, 'rows.txt')
    good &= check("Configuration on Vamp OS: Stop Streaming Services, Download Ahead (2 Songs with no key), then Show in "
                  "Streaming's switches, one per card app; no TIDAL or Spotify rows, no switch for a row VampOS leaves out",
                  crows == want and not said and not stats.get('toast_text'), f'{crows} {said}')
    for value, shown in (('0', 'Off'), ('3', '3 Songs'), ('7', '2 Songs'), ('-1', '2 Songs')):
        c = VampStream(binary, work, card, pkg, conf.lead, config=f'[Q2POD]\nAHEAD={value}\n')
        d = c.run(['rows @rows.txt'])[2]
        good &= check(f'AHEAD={value} reads Download Ahead {shown}', dumped(d, 'rows.txt')[1:2] == [f'Download Ahead\t{shown}'],
                      str(dumped(d, 'rows.txt')[1:2]))
    _, stats, d, said, _ = conf.run(conf_ticks(crows, 'Download Ahead') + ['key centre', 'run 30', 'rows @a.txt', 'key centre',
                                                                          'run 30', 'rows @b.txt'])
    good &= check('Download Ahead steps 2 Songs to 3, then Off, each `set ahead N` down the pipe and shown at once, no toast',
                  said == ['set ahead 3', 'set ahead 0'] and dumped(d, 'a.txt')[1:2] == ['Download Ahead\t3 Songs']
                  and dumped(d, 'b.txt')[1:2] == ['Download Ahead\tOff'] and not stats.get('toast_text'), f'{said}')
    good &= stop_streaming(binary, work, card, pkg, conf, crows)
    _, stats, d, said, _ = conf.run(conf_ticks(crows, 'Navi') + ['key centre', 'run 30', 'key centre', 'run 30', 'key centre',
                                                                'run 30', 'key return', 'rest', 'rows @back.txt'])
    good &= check("Navi's switch hides it (`streamhide navi 1`), shows it, hides it again, each at once; back on Streaming "
                  'Navi is gone, before config.ini says so', said == ['streamhide navi 1', 'streamhide navi 0', 'streamhide navi 1']
                  and dumped(d, 'back.txt') == ['Radio', 'Subsonic', 'Configuration'] and not stats.get('toast_text'),
                  f"{said} {dumped(d, 'back.txt')}")
    hconf = hid.into('Configuration')
    _, _, d, said, _ = hconf.run(['rows @rows.txt'] + conf_ticks(crows, 'Radio') + ['key centre', 'run 30'])
    good &= check("A hidden app keeps its switch in Configuration, and Centre shows it again (`streamhide radio 0`)",
                  dumped(d, 'rows.txt') == want and said == ['streamhide radio 0'], f"{dumped(d, 'rows.txt')} {said}")

    # Home on Vamp OS: no Rockbox row, though Rockbox's folder is on the card
    _, _, d, _, _ = VampStream(binary, work, card, pkg, ['api', 'rest']).run(['rows @home.txt'])
    home = [r.split('\t')[0] for r in dumped(d, 'home.txt')]
    good &= check("Home on Vamp OS has no Rockbox row (out of VampOS's scope), though .rockbox is on the card",
                  'Settings' in home and 'Rockbox' not in home, str(home))
    return good


# A card app's page on Vamp OS (ui/q2spot.c, ui/page_app.c; docs/ui-rewrite.md#card-app-pages), against a stand-in app
def spot_field(s):
    """A Q2SPOT/1 field escaped (docs/librespot.md, Framing)"""
    return s.replace('%', '%25').replace('\t', '%09').replace('\n', '%0A').replace('\r', '%0D')


def spot_unescape(s):
    return re.sub(r'%([0-9A-Fa-f]{2})', lambda m: chr(int(m.group(1), 16)), s)


def spot_reply(rid, rows=(), status='ok', message='', cursor=''):
    """A reply's bytes: the Q2SPOT/1 line, the header, a line a row of six fields"""
    lines = ['Q2SPOT/1', '\t'.join(spot_field(x) for x in (rid, status, message, cursor))]
    lines += ['\t'.join(spot_field(f) for f in (list(r) + [''] * 6)[:6]) for r in rows]
    return ('\n'.join(lines) + '\n').encode()


class SpotApp:
    """A card app standing in on its browse socket (docs/librespot.md, Transport): each connection's request read to
    the end of its write side and kept, then answered by ops[op](id, args) and the connection closed. An answer is a
    reply's bytes, None (closed with nothing), or a function of the connection and the stop event that misbehaves on
    it (a reply that never ends). An op it has no answer for is an error reply."""

    def __init__(self, path, ops, listen=True):
        """listen False: the socket is there but refuses (ECONNREFUSED, an app still starting) until listen()"""
        self.ops, self.requests, self.stop = ops, [], threading.Event()
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.bind(str(path))
        if listen:
            self.listen()

    def listen(self):
        self.s.listen(8)
        threading.Thread(target=self.serve, daemon=True).start()

    def serve(self):
        while True:
            try:
                c, _ = self.s.accept()
            except OSError:
                return
            threading.Thread(target=self.talk, args=(c,), daemon=True).start()

    def talk(self, c):
        with c:
            data = b''
            try:
                while chunk := c.recv(65536):
                    data += chunk
            except OSError:
                return
            self.requests.append(data)
            fields = (data.decode('utf-8', 'surrogateescape').split('\n') + ['', ''])[1].split('\t')
            rid, op, args = fields[0], spot_unescape(fields[1]) if len(fields) > 1 else '', [spot_unescape(a) for a in fields[2:]]
            answer = self.ops.get(op)
            out = answer(rid, args) if answer else spot_reply(rid, status='error', message=f'no op {op}')
            try:
                if callable(out):
                    out(c, self.stop)
                elif out is not None:
                    c.sendall(out)
            except OSError:  # q2ui gave the ask up first
                pass

    def asked(self):
        """each request as (id, op, args)"""
        out = []
        for data in self.requests:
            f = data.decode('utf-8', 'surrogateescape').split('\n')[1].split('\t')
            out.append((f[0], spot_unescape(f[1]), [spot_unescape(a) for a in f[2:]]))
        return out

    def close(self):
        self.stop.set()
        try:
            self.s.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self.s.close()


def never_ends(c, stop):
    c.sendall(b'Q2SPOT/1\n')
    stop.wait(60)


def late(seconds, reply):
    """an answer sent `seconds` of real time after the request"""
    def send(c, stop):
        if not stop.wait(seconds):
            c.sendall(reply)
    return send


APP_MENU = [('list', 'sub', '100% Sure', '', 'c\tx%'), ('action', 'ping', 'Ping', '', 'p1'), ('info', '', 'Version', '1.2.0'),
            ('list', 'err', 'Errors'), ('list', 'dead', 'Dead'), ('list', 'never', 'Never'), ('list', 'slowlist', 'Slow List'),
            ('action', 'slowact', 'Slow Action'), ('local', '/mnt/mmc/Music/a.flac', 'Inside'),
            ('local', '/mnt/mmc/../etc/passwd', 'Outside'), ('info', '', 'After'), ('action', 'stop', 'Stop')]
APP_TITLES = [r[2] for r in APP_MENU]
APP_SUB = [('list', f's{i}', f'Sub {i}') for i in range(3)]
# replies that break a rule each of today's parser (patch/spotify.c spot_reply), which ui/q2spot.c holds them to
APP_HOSTILE = {
    'huge': lambda rid: b'Q2SPOT/1\n' + rid.encode() + b'\tok\t\t\n' + b'x' * (64 << 10),
    'rows51': lambda rid: spot_reply(rid, [('info', '', f'R{i}') for i in range(51)]),
    'badesc': lambda rid: spot_reply(rid, [('info', '', 'A')]).replace(b'\tA\t', b'\tA%zz\t'),
    'nul': lambda rid: spot_reply(rid, [('info', '', 'A')]).replace(b'\tA\t', b'\tA\0B\t'),
    'otherid': lambda rid: spot_reply(rid + '0', [('info', '', 'Wrong')]),
    'noheader': lambda rid: spot_reply(rid, [('info', '', 'A')])[9:],
    'shortline': lambda rid: spot_reply(rid, [('info', '', 'A')]).replace(b'\tA\t\t\t\n', b'\tA\n'),
}


def app_ops(**over):
    ops = {
        'menu': lambda rid, args: spot_reply(rid, APP_MENU),
        'sub': lambda rid, args: spot_reply(rid, APP_SUB),
        'ping': lambda rid, args: spot_reply(rid, message='Pong'),
        'err': lambda rid, args: spot_reply(rid, status='error', message='Server down'),
        'dead': lambda rid, args: None,
        'never': lambda rid, args: never_ends,
        'slowlist': lambda rid, args: late(1.0, spot_reply(rid, APP_SUB)),
        'slowact': lambda rid, args: late(3.0, spot_reply(rid, message='Done')),
        'stop': lambda rid, args: spot_reply(rid),
    }
    for k, f in APP_HOSTILE.items():
        ops[k] = (lambda f: lambda rid, args: f(rid))(f)
    ops.update(over)
    return ops


def app_run(binary, work, lines, ops=None, app='test', name='Test App', extra=()):
    """q2ui at Home with card app `app` (its manifest naming it) opened over it (--then app.ID, until Streaming opens
    it), its socket the stand-in's: (trace, pictures, stats, folder, the stand-in)"""
    held = []

    def before(d):
        (d/'socks').mkdir()
        (d/f'.{app}').mkdir()
        (d/f'.{app}'/'q2app').write_text(f'name={name}\n')
        held.append(SpotApp(d/'socks'/'q2-test.browse.sock', ops if ops is not None else app_ops()))
    try:
        trace, pictures, stats, (_, _, d) = script(binary, work, 1, lines, '--page', 'home', '--app-socks', '@socks', '--then',
                                                   f'app.{app}', *extra, before=before, queue=True)
        return trace, pictures, stats, d, held[0]
    finally:
        for s in held:
            s.close()


def app_to(label, rows=APP_TITLES):
    """the ticks to a row by its title, then Centre and the answer in"""
    return row_ticks(rows, label) + ['key centre', 'api', 'rest']


def shown_after(trace, frames):
    """frames shown among the last `frames` of the trace"""
    return sum(int(t.get('shown', 0)) for t in trace[-frames:])


def c_bytes(b):
    """text (UTF-8) or bytes as a C string literal, every byte octal"""
    b = b.encode() if isinstance(b, str) else b
    return '"' + ''.join(f'\\{c:03o}' for c in b) + '"'


def today_requests(work, calls):
    """What today's payload sends for each call, from its own code: patch/spotify.c spot_escape, patch/addon.c put,
    its level's op and args sizes (lv_t) and req_send's format, compiled for this machine. A call is ('level', id, op,
    ctx) (open_list, push, then the level's fetch: op cut to the level's op, ctx its one argument), ('action', id, op,
    ctx) (send_act: op whole), or ('more', id, op, ctx, cursor) (a level's More…: cursor_args over the level's args).
    Each is the request's bytes, or None where today sends nothing (an argument past the level's args)."""
    spot, addon = (ROOT/'patch/spotify.c').read_text(), (ROOT/'patch/addon.c').read_text()
    escape = re.search(r'^int spot_escape\(.*?^}\n', spot, re.M | re.S).group(0)
    put = re.search(r'^static int put\(.*?^}\n', addon, re.M | re.S).group(0)
    sizes = re.search(r'char title\[\d+\], note\[\d+\], op\[(\d+)\], args\[(\d+)\];', addon)
    fmt = re.search(r'tk_snprintf\(req\.buf, REQ_MAX, ("Q2SPOT/1[^"]*"), req\.id, op, tail\)', addon).group(1)
    req_max = re.search(r'#define REQ_MAX \((\d+) << (\d+)\)', addon)
    body = []
    for c in calls:
        kind, rid, op, ctx = c[:4]
        if kind == 'level':
            body.append(f'{{ char a[ARGS] = "", o[OP]; if (!*{c_bytes(ctx)} || put(a, ARGS, {c_bytes(ctx)})) '
                        f'snprintf(o, OP, "%s", {c_bytes(op)}), req({rid}, o, a); else none(); }}')
        elif kind == 'action':
            body.append(f'{{ char a[ARGS] = ""; if (!*{c_bytes(ctx)} || put(a, ARGS, {c_bytes(ctx)})) req({rid}, {c_bytes(op)}, a); else none(); }}')
        else:
            body.append(f'{{ char l[ARGS] = "", o[OP], a[ARGS]; if (*{c_bytes(ctx)}) put(l, ARGS, {c_bytes(ctx)}); snprintf(o, OP, "%s", {c_bytes(op)}); '
                        f'snprintf(a, ARGS, "%.*s", (int)strlen(l), l); if (!*{c_bytes(c[4])} || put(a, ARGS, {c_bytes(c[4])})) req({rid}, o, a); else none(); }}')
    src = (f'#include <stdio.h>\n#include <string.h>\n#define tk_snprintf snprintf\n#define OP {sizes.group(1)}\n#define ARGS {sizes.group(2)}\n'
           f'#define REQ_MAX ({req_max.group(1)} << {req_max.group(2)})\n{escape}{put}'
           f'static void req(unsigned id, const char *op, const char *tail) {{ static char buf[REQ_MAX]; '
           f'int n = snprintf(buf, REQ_MAX, {fmt}, id, op, tail); if (n > 0 && n < REQ_MAX) fwrite(buf, 1, (size_t)n, stdout); putchar(1); }}\n'
           f'static void none(void) {{ putchar(2), putchar(1); }}\nint main(void) {{ {" ".join(body)} return 0; }}\n')
    d = pathlib.Path(tempfile.mkdtemp(dir=work))
    (d/'today.c').write_text(src)
    subprocess.run(['cc', '-w', '-o', d/'today', d/'today.c'], check=True)  # -w: today's own op cut warns as it cuts
    out = subprocess.run([d/'today'], capture_output=True, check=True).stdout.split(b'\1')[:-1]
    return [None if o == b'\2' else o for o in out]


# the rows whose presses the wire check compares: a level op with a tab in it and an escaped context, one past the
# level's 15-byte op, actions whose op holds a raw % and a raw LF, and arguments past the level's 400 bytes
WIRE_MENU = [('list', 'a\tb', 'Tab Op', '', 'x%y\tz'), ('list', 'abcdefghijklmnopqrst', 'Long Op'),
             ('action', 'act%op', 'Percent Op', '', 'p\r1'), ('action', 'act\nnl', 'LF Op', '', 'q'),
             ('action', 'abcdefghijklmnopqrstuvwxyz', 'Long Action', '', 'c'), ('list', 'big', 'Big Arg', '', 'w' * 500),
             ('action', 'bigact', 'Big Action', '', 'v' * 500)]


def card_app_wire(binary, work):
    """The request q2ui sends a card app is byte for byte what today's payload sends (ui/q2spot.c, patch/addon.c
    req_send): the op raw, each argument escaped, a level's op cut to today's 15 bytes, an argument past today's 400
    bytes sending nothing; and a reply today's parser takes is taken (no field bounds past the 64 KiB and 50 rows)."""
    good = True
    titles = [r[2] for r in WIRE_MENU]

    def tab_level(rid, args):  # the Tab Op level (its op seen as "a"), a cursor so its More… asks with the level's args
        return spot_reply(rid, [('list', 'x', 'Under')], cursor='n%2')
    ops = app_ops(menu=lambda rid, args: spot_reply(rid, WIRE_MENU, cursor='c%1\t'), a=tab_level,
                  **{k: (lambda rid, args: spot_reply(rid, [('list', 'x', 'X')])) for k in ('abcdefghijklmno', 'big', 'menu2')})
    got, calls = [], []
    for title in titles + ['More…']:
        lines = ['api', 'rest'] + row_ticks(titles + ['More…'], title) + ['key centre', 'api', 'rest']
        if title == 'Tab Op':
            lines += row_ticks(['Under', 'More…'], 'More…') + ['key centre', 'api', 'rest']
        _, _, _, _, app = app_run(binary, work, lines, ops)
        sent = app.requests[1:]
        row = next((r for r in WIRE_MENU if r[2] == title), None)
        rid = lambda k: (sent[k].split(b'\n')[1].split(b'\t')[0].decode() if k < len(sent) else '0')
        if title == 'More…':
            calls.append(('more', rid(0), 'menu', '', 'c%1\t'))
            got.append(sent[0] if sent else None)
            continue
        kind = 'level' if row[0] == 'list' else 'action'
        calls.append((kind, rid(0), row[1], row[4] if len(row) > 4 else ''))
        got.append(sent[0] if sent and sent[0].split(b'\n')[1].split(b'\t')[1:2] != [b'menu'] else None)
        if title == 'Tab Op':
            more = [s for s in sent[1:] if b'n%252' in s]
            calls.append(('more', rid(len(sent) - 1) if more else '0', 'a\tb', 'x%y\tz', 'n%2'))
            got.append(more[0] if more else None)
    want = today_requests(work, calls)
    for c, g, w in zip(calls, got, want):
        good &= check(f'{c[0]} {c[2]!r}: q2ui sends what today\'s payload sends ({"nothing" if w is None else len(w)} bytes)',
                      g == w, f'q2ui {g!r}, today {w!r}')

    legal = [('list', 'u' * 2000, 'T' * 300, 'S' * 300, 'c' * 1500, 'p' * 20), ('kindofrowlongerthan15', 'x', 'Odd Kind')]
    _, _, stats, d, _ = app_run(binary, work, ['api', 'rest', 'rows @legal.txt'],
                                app_ops(menu=lambda rid, args: spot_reply(rid, legal, status='ok', message='M' * 200, cursor='k' * 1500)))
    rows = dumped(d, 'legal.txt')
    good &= check("A reply today's parser takes is taken: fields past librespot.md's lengths (a 2000-byte uri, 300-byte "
                  'title and subtitle, 1500-byte context and cursor, a 200-byte message, 20-byte kind and position)',
                  rows[:1] == ['T' * 300] and rows[1:2] == ['Odd Kind'] and rows[2:] == ['More…'], str([r[:12] for r in rows]))
    return good


# The open of a card app's page on Vamp OS (ui/page_app.c app_open): Q2NET/1's link, Q2PKG/1's front, then Q2SPOT/1
OPEN_NET_DOWN = 'status state=searching ssid= ip= smart=1 held=0'
OPEN_NET_UP = 'status state=connected ssid=Home ip=10.0.0.9 smart=1 held=1800'
OPEN_PKG_CAPS = 'caps start stop status streaming front uicaps watch'  # packages.md's at the pin


class OpenRig:
    """q2ui on Vamp OS with stand-ins for Q2PLAY/1 (now: its now line), Q2NET/1 (connected: its status as the run
    starts; connects: whether `wake` brings a connected status to its watch), Q2PKG/1 (front: `front ID`'s answer; caps)
    and the card app navi's own socket (ops; listen False: refusing until the script makes @go). run(lines) gives the
    trace, stats, folder, every peer's words in order as ('net'|'pkg'|'app', words) and the app's stand-in."""

    def __init__(self, binary, work, card, lead, now=None, connected=False, connects=True, front='ok', caps=OPEN_PKG_CAPS,
                 ops=None, listen=True, page='home', app='navi', hold_front=False, hold_stop=False, pkg_pushes=None, play_says='ok', play_caps=None):
        self.binary, self.work, self.card, self.lead, self.now = binary, work, card, lead, now
        self.connected, self.connects, self.front, self.caps, self.ops = connected, connects, front, caps, ops
        self.listen, self.page, self.app, self.hold_front, self.hold_stop = listen, page, app, hold_front, hold_stop
        # pkg_pushes: file name -> the watch line q2pkgd's stand-in says once a script has made @name (None: it ends the
        # connection); pkg: the stand-in after run
        self.pkg_pushes, self.pkg = pkg_pushes or {}, None
        self.play_says, self.play_caps = play_says, play_caps or NS_CAPS + ' play-paths play-folder'  # `play folder`'s answer; Q2PLAY/1's caps

    def run(self, lines):
        held, log = {}, []
        net_state = [OPEN_NET_UP if self.connected else OPEN_NET_DOWN]

        def svc(d):
            (d/'vamp').mkdir()
            (d/'socks').mkdir()
            def play(line):
                log.append(('play', line))
                return [self.play_says]
            held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [self.play_caps], 'now': [self.now or PLAY_NOW],
                                                                    'play': play}, threads=True)

            def wake(line):
                log.append(('net', line))
                if self.connects:
                    net_state[0] = OPEN_NET_UP
                    held['net'].watch(OPEN_NET_UP)
                return ['ok']

            def hold(line):
                log.append(('net', line))
                return ['ok']
            held['net'] = Service(d/'vamp/net.sock', 'Q2NET/1', {'caps': [NET_CAPS], 'status': lambda line: [net_state[0]],
                                                                 'wake': wake, 'hold': hold, 'networks': ['ok']}, threads=True)

            def front(line):
                log.append(('pkg', line))
                return ['ok'] if line == 'front -' else [self.front]
            held['pkg'] = Service(d/'vamp/pkg.sock', 'Q2PKG/1', {'caps': [self.caps], 'front': front,
                                                                 'start': lambda line: log.append(('pkg', line)) or ['ok'],
                                                                 'stop': lambda line: log.append(('pkg', line)) or ['ok']},
                                  hold=({f'front {self.app}': str(d/'gofront')} if self.hold_front else {})
                                  | ({f'stop {self.app}': str(d/'gostop')} if self.hold_stop else {}))
            self.pkg = held['pkg']
            if self.pkg_pushes:
                def pusher():
                    todo = dict(self.pkg_pushes)
                    for _ in range(6000):
                        for name, line in list(todo.items()):
                            if (d/name).exists():
                                del todo[name]
                                if line is None:
                                    held['pkg'].conn.shutdown(socket.SHUT_RDWR)
                                else:
                                    held['pkg'].watch(line)
                        time.sleep(0.01)
                threading.Thread(target=pusher, daemon=True).start()
            ops = dict(self.ops or app_ops(menu=lambda rid, args: spot_reply(rid, APP_SUB)))
            for op in list(ops):
                ops[op] = (lambda f, op: lambda rid, args: log.append(('app', op)) or f(rid, args))(ops[op], op)
            held['app'] = SpotApp(d/'socks'/f'q2-{self.app}.browse.sock', ops, listen=self.listen)
            if not self.listen:
                def later():
                    for _ in range(3000):
                        if (d/'go').exists():
                            held['app'].listen()
                            return
                        time.sleep(0.01)
                threading.Thread(target=later, daemon=True).start()
        try:
            trace, _, stats, (_, _, d) = script(self.binary, self.work, 60, self.lead + lines, '--page', self.page,
                                                '--api-dir', '@vamp', '--app-card', self.card, '--app-socks', '@socks',
                                                queue=True, before=svc, code=None)
            return trace, stats, d, log, held['app']
        finally:
            for s in held.values():
                s.close()


def open_ok(trace, d, rows):
    return dumped(d, 'page.txt') == rows and trace[-1].get('app_state') == 'ready'


def card_local(binary, work):
    """A card app's `local` rows (ui/page_app_local.c, today's patch/addon.c `local` and library_lists.c songs_open): a song's
    row plays its folder from it, Q2PLAY/1 `play folder PATH [order=name] app=ID` and then Now Playing; a folder's row
    opens a page of its songs, newest first (by name for an "album" context), each played as a song row is."""
    good = True
    page = vamp_page('packages')
    card = stream_card(work, page)
    lead = VampStream(binary, work, card, {'caps': ['caps start stop status']}).lead
    navi = row_ticks(STREAM_APPS + ['Configuration'], 'Navi') + ['key centre']
    songs = card/'.navi/Downloads'
    songs.mkdir()
    for k, name in enumerate(('b.flac', 'a.flac', 'c.txt', '.hidden.flac')):
        (songs/name).write_text('x')
        os.utime(songs/name, (1000 + k, 1000 + k))
    os.utime(songs/'b.flac', (2000, 2000))  # b newer than a: newest first b, a; by name a, b
    outside = pathlib.Path(tempfile.mkdtemp(dir=work))/'outside'  # a folder off the card, a symlink on it leading there
    outside.mkdir()
    (outside/'x.flac').write_text('x')
    os.symlink(outside, card/'.navi/Link')
    for folder, name in (('.other', 'y.flac'), ('.q2pod', 'z.flac'), ('tidal', 't.flac')):  # another app's, and the firmware's own
        (card/folder).mkdir(exist_ok=True)
        (card/folder/name).write_text('x')
    os.symlink('../.other', card/'.navi/Other')  # a symlink on the card into another app's folder
    (card/'.navi/Many').mkdir()
    for k in range(2100):  # past the 2000 rows a listing keeps
        (card/'.navi/Many'/f'm{k:04d}.flac').write_text('')
    base = '/mnt/mmc/.navi/Downloads/'
    rows = [('local', base, 'Downloads'), ('local', base, 'Album', '', 'album'), ('local', base + 'a.flac', 'One'),
            ('local', base + 'b.flac', 'Two', '', 'album'), ('local', base + 'a b.flac', 'Spaced'),
            ('local', base + './a.flac', 'DotSong'), ('local', base + './', 'DotFolder'), ('local', '/mnt/mmc/.navi/Link/', 'Link'),
            ('local', '/mnt/mmc/.navi/Other/', 'OtherLink'), ('local', '/mnt/mmc/.other/', 'OtherFolder'),
            ('local', '/mnt/mmc/tidal/', 'Reserved'), ('local', '/mnt/mmc/.q2pod/', 'ReservedDot'), ('local', base + 'a.flac/', 'NotDir'),
            ('local', '/mnt/mmc/.navi/Many/', 'Many'), ('local', '/mnt/mmc/.other/y.flac', 'OtherSong'),
            ('local', '/mnt/mmc/tidal/t.flac', 'ReservedSong'), ('local', '/mnt/mmc/.navi/Link/x.flac', 'LinkSong'),
            ('local', '/mnt/mmc/.navi/Downloads/../../.other/', 'DotDot'), ('local', '/mnt/data/x.flac', 'Off'), ('info', '', 'End')]
    titles = [r[2] for r in rows]
    ops = app_ops(menu=lambda rid, args: spot_reply(rid, rows))

    def run(*lines, **kw):
        rig = OpenRig(binary, work, card, lead, connected=True, ops=ops, **kw)
        trace, stats, d, log, _ = rig.run(navi + ['api', 'run 50', 'api', 'rest'] + list(lines))
        return stats, d, [w[1] for w in log if w[0] == 'play']
    pick = lambda title: row_ticks(titles, title) + ['key centre', 'api', 'run 100', 'api', 'rest']
    stats, d, play = run(*pick('One'))
    good &= check("A `local` song row sends `play folder PATH app=navi` and opens Now Playing (newest first: no order)",
                  play == [f'play folder {base}a.flac app=navi'] and stats.get('top') == 'now', f"{play} {stats.get('top')}")
    stats, d, play = run(*pick('Two'))
    good &= check('... its "album" context sends order=name', play == [f'play folder {base}b.flac order=name app=navi'], str(play))
    stats, d, play = run(*pick('One'), play_says='err play')
    good &= check('An err play (the song gone from the card): the toast "It isn\'t on the card any more", the page stays',
                  stats.get('toast_text') == "It isn't on the card any more" and stats.get('top') == 'app', f"{stats.get('toast_text')!r} {stats.get('top')}")
    stats, d, play = run(*pick('Spaced'))
    good &= check('A path with a space (q2playd reads the song up to one) is not sent: the toast "Not on VampOS yet"',
                  play == [] and stats.get('toast_text') == NOT_YET, f"{play} {stats.get('toast_text')!r}")
    stats, d, play = run(*pick('One'), play_caps=NS_CAPS)
    good &= check('Without `play-folder` in Q2PLAY/1\'s caps: the toast, nothing sent', play == [] and stats.get('toast_text') == NOT_YET, f'{play}')
    # what an app may name is held to q2playd's rule (playd.md's An app's queue, at the pin): a hostile reply names each way off
    for title in ('DotFolder', 'Link', 'OtherLink', 'OtherFolder', 'Reserved', 'ReservedDot', 'NotDir'):
        stats, d, play = run(*pick(title), 'rows @f.txt')
        good &= check(f'A folder row {title!r} (a "." segment, a symlink off the card or into another app\'s folder, another app\'s '
                      'folder, a firmware folder, a dot folder, or a file) lists nothing: the empty state, nothing sent',
                      dumped(d, 'f.txt') == ['No Songs'] and play == [], f"{dumped(d, 'f.txt')[:3]} {play}")
    for title in ('DotSong', 'OtherSong', 'ReservedSong', 'LinkSong'):
        stats, d, play = run(*pick(title))
        good &= check(f'A song row {title!r} (a "." segment, another app\'s file, a firmware folder\'s, a symlink off the card) is '
                      'not sent: the toast "It isn\'t on the card any more", no Now Playing',
                      play == [] and stats.get('top') == 'app' and stats.get('toast_text') == "It isn't on the card any more",
                      f"{play} {stats.get('top')} {stats.get('toast_text')!r}")
    stats, d, play = run(*pick('DotDot'), 'rows @f.txt')
    good &= check('A folder row with ".." (greyed, so the wheel passes it; the page is the app\'s still) opens nothing',
                  dumped(d, 'f.txt') == titles and play == [], f"{dumped(d, 'f.txt')[:3]} {play}")
    stats, d, play = run(*pick('Many'), 'rows @f.txt')
    good &= check('A folder of 2100 songs lists 2000 (the cap), so a huge folder cannot stall the loop',
                  len(dumped(d, 'f.txt')) == 2000, str(len(dumped(d, 'f.txt'))))
    gen = ROOT/'ui/build/host/reserved.inc'
    res = gen.read_text() if gen.exists() else ''
    ours = set(re.findall(r'"([^"]+)"', res))
    mine = set(re.findall(r'"([^"]+)"', re.search(r'reserved\[\] = \{(.*?)\};', (ROOT/'patch/netupdate.c').read_text(), re.S).group(1)))
    served = git('show', f'{vamp_pin()}:playd/q2playd.c').stdout
    theirs = set(re.findall(r'"([^"]+)"', re.search(r'reserved_ids\[\] = \{(.*?)\}', served, re.S).group(1)))
    good &= check("q2ui's reserved folder names (made at build time from patch/netupdate.c) are the payload's list and the "
                  "service's copy at the pin (playd/q2playd.c reserved_ids): no drift", ours == mine == theirs and len(ours) >= 8,
                  f'{sorted(ours)} {sorted(mine)} {sorted(theirs)}')
    stats, d, play = run(*pick('Downloads'), 'rows @f.txt')
    good &= check("A `local` folder row opens a page of its songs, newest first, by file name without the extension, no hidden "
                  'file and no file the player does not play', dumped(d, 'f.txt') == ['b', 'a'], str(dumped(d, 'f.txt')))
    stats, d, play = run(*pick('Album'), 'rows @f.txt')
    good &= check('... by name for an "album" context', dumped(d, 'f.txt') == ['a', 'b'], str(dumped(d, 'f.txt')))
    stats, d, play = run(*pick('Downloads'), 'key centre', 'api', 'run 100', 'api', 'rest')
    good &= check("Centre on its first song plays it as a song row does: `play folder` of that file, then Now Playing",
                  play == [f'play folder {base}b.flac app=navi'] and stats.get('top') == 'now', f"{play} {stats.get('top')}")
    stats, d, play = run(*pick('Album'), 'key centre', 'api', 'run 100', 'api', 'rest')
    good &= check('... in an album folder with order=name', play == [f'play folder {base}a.flac order=name app=navi'], str(play))
    return good


def card_words(binary, work):
    """Q2PKG/1's `uicaps` (packages.md's The UI's words, at the pin): q2ui names the card-app row kinds it draws,
    at each connect, and only those. The words that gate a row kind (docs/librespot.md) are `progress` (a bar), `window`
    (page rows), `sort` and `field`; the Row kind table of docs/ui-rewrite.md#card-app-pages says which q2ui draws."""
    good = True
    page = vamp_page('packages')
    card = stream_card(work, page)
    lead = VampStream(binary, work, card, {'caps': ['caps start stop status']}).lead
    navi = row_ticks(STREAM_APPS + ['Configuration'], 'Navi') + ['key centre']
    gated = {'progress': 'progress', 'window': 'page', 'sort': 'sort', 'field': 'field'}
    table = {}  # kind -> whether the table says q2ui draws it (more than a toast or nothing)
    text = (ROOT/'docs/ui-rewrite.md').read_text()
    for line in text[text.index('| Row kind | On q2ui |'):].split('\n\n')[0].split('\n')[2:]:
        first, second = line.strip('|').split('|', 1)
        for kind in re.findall(r'`([a-z]+)`', first):
            table[kind] = 'Not on VampOS yet' not in second and 'does nothing' not in second
    drawn = sorted(w for w, kind in gated.items() if table.get(kind))
    rig = OpenRig(binary, work, card, lead, connected=True, pkg_pushes={'drop': None})
    _, _, d, log, _ = rig.run(navi + ['api', 'run 50', 'rest', 'told @drop', 'sleep 200', 'run 50', 'sleep 1200', 'run 50', 'api', 'run 50', 'rows @a.txt'])
    said = [l for l in rig.pkg.lines if l.startswith('uicaps')]
    good &= check("docs/ui-rewrite.md's Row kind table reads as expected: sort drawn, progress, page and field not",
                  table.get('sort') and not table.get('progress') and not table.get('page') and not table.get('field'), str(table))
    good &= check('q2ui sends `uicaps` with the words of the rows it draws and no other: ' + ' '.join(drawn) + ' (a kind the '
                  'table does not draw is not named), in the words packages.md allows (1 to 16 bytes of a-z 0-9 -, 40 words, 320 bytes)',
                  said[:1] == ['uicaps ' + ' '.join(drawn)] and all(re.fullmatch(r'[a-z0-9-]{1,16}', w) for w in said[0].split()[1:])
                  and len(said[0]) <= 320, str(said))
    good &= check('q2pkgd gone and back (its connection ended): the words are sent again to the new connection',
                  len(said) == 2 and said[0] == said[1] and rig.pkg.conns == 2, f'{said} {rig.pkg.conns}')
    good &= check("q2ui sends `watch` to q2pkgd (packages.md's Watch), once a connection, after its uicaps",
                  rig.pkg.lines[:4] == ['Q2PKG/1', 'caps', 'uicaps sort', 'watch'], str(rig.pkg.lines[:5]))

    # the page hears its app stop (docs/ui-rewrite.md#card-app-pages): today's poll_one lets a stopped app go (no hold of
    # the link, nothing for Retry to stop) and leaves the page as it is
    rows = [r[2] for r in APP_SUB]
    rig = OpenRig(binary, work, card, lead, connected=True, pkg_pushes={'ended': 'status navi stopped', 'back': 'status navi running'})
    _, _, d, log, _ = rig.run(navi + ['api', 'run 50', 'api', 'run 300', 'told @ended', 'sleep 300', 'run 100', 'run 125000',
                                      'rows @a.txt'])
    good &= check('The watch says the open app stopped: its page stays as it is, and the link is no longer held (no `hold 60` '
                  'in two minutes more)', dumped(d, 'a.txt') == rows and ('net', 'hold 60') not in log, str(log))
    _, _, d, log, _ = rig.run(navi + ['api', 'run 50', 'api', 'run 300', 'told @ended', 'sleep 300', 'run 100', 'told @back',
                                      'sleep 300', 'run 125000'])
    good &= check('... and running again, the link is held again', ('net', 'hold 60') in log, str(log))
    gone = OpenRig(binary, work, card, lead, connected=True, listen=False, pkg_pushes={'ended': 'status navi stopped'})
    _, _, d, log, _ = gone.run(navi + ['api', 'run 50', 'run 9500', 'rest', 'told @ended', 'sleep 300', 'run 100',
                                       'key centre', 'api', 'run 400', 'told @go', 'sleep 300', 'run 1200', 'api', 'rest',
                                       'rows @page.txt'])
    good &= check('Retry once the watch said it stopped sends `front navi` alone, no `stop navi` (today: launch, no app_stop), '
                  'and the page opens', [w[1] for w in log if w[0] == 'pkg'] == ['front navi', 'front navi']
                  and dumped(d, 'page.txt') == rows, str(log))
    return good


def card_open(binary, work):
    """A card app's page opened as Streaming's row opens it on Vamp OS (ui/page_app.c app_open, today's addon_open):
    Q2NET/1 `wake` and, with the link down, "Connecting to Wi-Fi…" and a wait for a connected status (15 s at most,
    then on), Q2PKG/1 `front ID`, the spinner over Streaming throughout, then the page over Q2SPOT/1; a socket not
    there yet looked for again for 10 s; `front -` as the page closes or the open is given up; `hold 60` each minute
    while it is open; an err from `front` today's start toast. And Now Playing More's AirPlay row opening the sender's
    page when its manifest serves one, else saying why."""
    good = True
    page = vamp_page('packages')
    card = stream_card(work, page)
    lead = VampStream(binary, work, card, {'caps': ['caps start stop status']}).lead
    navi = row_ticks(STREAM_APPS + ['Configuration'], 'Navi') + ['key centre']
    sub = [r[2] for r in APP_SUB]
    good &= check("packages.md at the pin has `front ID`, `front -` and the caps line the rig serves",
                  '`front ID [popup=P]`' in page and '`front -`' in page and OPEN_PKG_CAPS in page, '')

    trace, stats, d, log, _ = OpenRig(binary, work, card, lead).run(navi + ['api', 'run 50', 'api', 'rest', 'rows @page.txt'])
    good &= check("Centre on an app: Q2NET/1 `wake`, the link's connected status waited for, Q2PKG/1 `front navi`, then "
                  "`menu` to the app and its page open; \"Connecting to Wi-Fi…\" while the link was down",
                  log[:3] == [('net', 'wake'), ('pkg', 'front navi'), ('app', 'menu')] and open_ok(trace, d, sub)
                  and stats.get('toast_text') == 'Connecting to Wi-Fi…', f"{log} {dumped(d, 'page.txt')} {stats.get('toast_text')!r}")

    trace, stats, d, log, _ = OpenRig(binary, work, card, lead, connected=True).run(navi + ['api', 'run 50', 'api', 'rest',
                                                                                             'rows @page.txt'])
    first = sorted(log[:2])  # sent one after the other with nothing to wait for: two peers, heard in either order
    good &= check('With the link up already: `wake` still (its 30 minutes held), no toast, the page at once',
                  first == [('net', 'wake'), ('pkg', 'front navi')] and log[2:3] == [('app', 'menu')] and open_ok(trace, d, sub)
                  and not stats.get('toast_text'), f"{log} {stats.get('toast_text')!r}")

    rig = OpenRig(binary, work, card, lead, connects=False)
    _, _, d, log, _ = rig.run(navi + ['api', 'run 14500', 'rows @a.txt'])
    trace, _, d2, log2, _ = rig.run(navi + ['api', 'run 15200', 'api', 'run 50', 'api', 'rest', 'rows @page.txt'])
    good &= check('A link that never comes: nothing put in front for 15 s (today\'s SMART_CONNECT_MS), Streaming shown, '
                  'then on anyway: `front navi` and the page', [w for w in log if w[0] != 'net'] == []
                  and dumped(d, 'a.txt') == STREAM_APPS + ['Configuration'] and ('pkg', 'front navi') in log2
                  and open_ok(trace, d2, sub), f'{log} {log2}')

    _, _, d, log, _ = rig.run(navi + ['api', 'run 300', 'key return', 'run 16000', 'rows @a.txt'])
    good &= check('Return while the link is waited for gives the open up: nothing put in front, Streaming as it was',
                  [w for w in log if w[0] != 'net'] == [] and dumped(d, 'a.txt') == STREAM_APPS + ['Configuration'], str(log))

    for answer, toast in (('err not-added', 'Navi is not installed'), ('err app', "Couldn't start Navi")):
        _, stats, d, log, _ = OpenRig(binary, work, card, lead, connected=True, front=answer).run(
            navi + ['api', 'run 50', 'rest', 'rows @a.txt'])
        good &= check(f'`front navi` answered {answer}: the toast {toast!r}, no page, nothing asked of the app',
                      stats.get('toast_text') == toast and not [w for w in log if w[0] == 'app']
                      and dumped(d, 'a.txt') == STREAM_APPS + ['Configuration'], f"{log} {stats.get('toast_text')!r}")

    up = OpenRig(binary, work, card, lead, connected=True)
    trace, _, d, log, _ = up.run(navi + ['api', 'run 50', 'api', 'rest', 'key return', 'api', 'rest', 'rows @a.txt'])
    good &= check('Return from the page puts none in front (`front -`) and Streaming is back',
                  log[-1:] == [('pkg', 'front -')] and dumped(d, 'a.txt') == STREAM_APPS + ['Configuration'], str(log))

    _, _, _, log, _ = up.run(navi + ['api', 'run 50', 'api', 'run 300', 'run 61000'])
    good &= check('While the page is open the link is held a minute more each minute (`hold 60`)',
                  ('net', 'hold 60') in log, str(log))

    slow = OpenRig(binary, work, card, lead, connected=True,
                   ops=app_ops(menu=lambda rid, args: late(3.0, spot_reply(rid, APP_SUB))))  # past `api`'s 2 s
    _, _, d, log, _ = slow.run(navi + ['api', 'run 50', 'run 400', 'shot @spin.ppm', 'key return', 'api', 'run 2000', 'rows @a.txt'])
    spin = Picture(d/'spin.ppm').at(165, 140)
    good &= check('A slow app: the spinner over Streaming (the Raised square centred), and Return there gives the open up, '
                  '`front -` after `front navi`, Streaming as it was', spin == (0x1c, 0x1c, 0x1e)
                  and [w for w in log if w[0] == 'pkg'] == [('pkg', 'front navi'), ('pkg', 'front -')]
                  and dumped(d, 'a.txt') == STREAM_APPS + ['Configuration'], f"{spin} {log}")

    held = OpenRig(binary, work, card, lead, connected=True, hold_front=True)
    _, _, d, log, _ = held.run(navi + ['run 200', 'key return', 'run 100', 'told @gofront', 'api', 'run 100', 'api',
                                       'run 500', 'rows @a.txt'])
    good &= check('Return while `front navi` is unanswered gives the open up: once it answers ok, `front -`; no page, '
                  'nothing asked of the app', [w for w in log if w[0] != 'net'] == [('pkg', 'front navi'), ('pkg', 'front -')]
                  and dumped(d, 'a.txt') == STREAM_APPS + ['Configuration'], str(log))

    gone = OpenRig(binary, work, card, lead, connected=True, listen=False)
    trace, _, d, log, _ = gone.run(navi + ['api', 'run 50', 'run 9500', 'rows @a.txt', 'run 700', 'rest', 'rows @b.txt'])
    good &= check('No socket after `front`: looked for again for 10 s (today\'s ADDON_START_MS) under the spinner, then '
                  '"Navi isn\'t running"', dumped(d, 'a.txt') == STREAM_APPS + ['Configuration']
                  and dumped(d, 'b.txt') == ['Retry', 'Cancel'] and trace[-1].get('app_note') == 'Navi%20isn%27t%20running',
                  f"{dumped(d, 'a.txt')[:1]} {dumped(d, 'b.txt')} {trace[-1].get('app_note')}")
    trace, _, d, log, _ = gone.run(navi + ['api', 'run 50', 'run 1200', 'told @go', 'sleep 300', 'run 600', 'api', 'rest',
                                           'rows @page.txt'])
    good &= check('A socket that comes while the app starts is found at the next look, and the page opens',
                  open_ok(trace, d, sub) and ('app', 'menu') in log, f"{dumped(d, 'page.txt')} {log}")

    # Retry on a running app whose socket is gone (today's addon.c l_chosen: app_stop(restart), launch once its loop is gone)
    good &= check("packages.md at the pin has `stop ID` and caps the rig serves", '`stop ID`' in page, '')
    held = OpenRig(binary, work, card, lead, connected=True, listen=False, hold_stop=True)
    _, _, d, log, _ = held.run(navi + ['api', 'run 50', 'run 9500', 'rest', 'key centre', 'api', 'run 400', 'rows @a.txt',
                                       'told @go', 'sleep 300', 'told @gostop', 'api', 'sleep 300', 'run 1200', 'api', 'rest', 'rows @page.txt'])
    pkg = [w[1] for w in log if w[0] == 'pkg']
    good &= check('Retry on an app that was put in front and has no socket: `stop navi` first, `front navi` only once the stop '
                  'is answered (the loading wait over the error page meanwhile), then the page when the socket is there',
                  pkg == ['front navi', 'stop navi', 'front navi'] and dumped(d, 'a.txt') == ['Retry', 'Cancel']
                  and dumped(d, 'page.txt') == sub, f"{pkg} {dumped(d, 'a.txt')[:2]} {dumped(d, 'page.txt')[:2]}")
    between = OpenRig(binary, work, card, lead, connected=True, listen=False, hold_stop=True)
    _, _, d, log, _ = between.run(navi + ['api', 'run 50', 'run 9500', 'rest', 'key centre', 'api', 'run 1500'])
    good &= check('... and no second `front navi` while the stop is unanswered, however long (the held stop is logged once '
                  'it answers)', [w[1] for w in log if w[0] == 'pkg'] == ['front navi'], str(log))

    # Now Playing More's AirPlay row (today's patch/airplay.c air_open): the sender's page when it serves one
    more = ['api', 'rest', 'down centre', 'hold centre', 'rest', 'api', 'run 50', 'rest']
    speaking = np_now(speaker='Kitchen')
    for manifest, files, want in ((None, (), 'install'), ('name=AirPlay\napi=1\nkind=service\nentry=q2-airplay\n', (), 'none'),
                                  ('name=AirPlay\nhidden=1\n', ('run', 'q2-airplay'), 'page')):
        air = pathlib.Path(tempfile.mkdtemp(dir=work))/'card'
        air.mkdir()
        if manifest is not None:
            (air/'.airplay').mkdir()
            (air/'.airplay/q2app').write_text(manifest)
            for f in files:
                (air/'.airplay'/f).write_text('#!/bin/sh\n')
        rig = OpenRig(binary, work, air, [], now=speaking, connected=True, page='now', app='airplay')
        trace, stats, d, log, _ = rig.run(more + ['rows @more.txt', 'key centre', 'run 600', 'api', 'run 50', 'api', 'run 50', 'api',
                                                  'rest', 'rows @page.txt'])  # the sheet away first, then the open
        first = dumped(d, 'more.txt')[:1]
        if want == 'install':
            ok = stats.get('toast_text') == 'Install AirPlay in System settings → App Store' and not log[1:]
        elif want == 'none':
            ok = stats.get('toast_text') == 'AirPlay has no page here' and not [w for w in log if w[0] != 'net']
        else:
            ok = [w for w in log if w[0] != 'net'][:2] == [('pkg', 'front airplay'), ('app', 'menu')] and open_ok(trace, d, sub)
        good &= check(f"More's AirPlay row ({want}: {'none on the card' if manifest is None else manifest.split(chr(10))[1]}) "
                      + {'install': "says today's install toast", 'none': 'says it has no page, nothing put in front',
                         'page': "opens the sender's page as Streaming's row does"}[want],
                      first[:1] and first[0].startswith('AirPlay') and ok, f"{first} {log} {stats.get('toast_text')!r}")
    return good


def card_app(binary, work):
    """A card app's page drawn by q2ui over Q2SPOT/1 (ui/page_app.c), steps 1 and 2 of docs/ui-rewrite.md#card-app-pages:
    the request's bytes and escapes, list, action, info and More… rows, the error page and its Retry and Cancel, Return,
    the loading wait over the page pressed, and every hostile reply refused. The client's own checks and its fuzz pass
    are ui/test_q2spot.c's, under the sanitizers."""
    good = True
    harness = ui.build('host', 'q2spot-test')
    r = subprocess.run([str(harness)], capture_output=True, text=True, timeout=300)
    fails = [l for l in r.stdout.splitlines() if l.startswith('FAIL')]
    fuzz = re.search(r'fuzz (\d+) cases, (\d+) parsed', r.stdout)
    good &= check('ui/q2spot.c under the address and undefined-behaviour sanitizers: the parser held to today\'s rules, '
                  f'{fuzz.group(1) if fuzz else "no"} fuzzed replies, the client against misbehaving servers',
                  r.returncode == 0 and not fails and fuzz is not None, (fails + [r.stderr[-400:]])[0] if fails or r.stderr else '')

    trace, _, stats, d, app = app_run(binary, work, ['api', 'rest', 'rows @menu.txt'])
    good &= check('The page opens once the app answers `menu`: the request is exactly Q2SPOT/1, id 1, menu; its rows by '
                  'title, an escaped % in a title shown as %', app.requests[:1] == [b'Q2SPOT/1\n1\tmenu\n'] and
                  dumped(d, 'menu.txt') == APP_TITLES and trace[-1].get('app_state') == 'ready', f"{app.requests[:1]} {dumped(d, 'menu.txt')}")

    trace, _, _, d, app = app_run(binary, work, ['api', 'rest'] + app_to('100% Sure') + ['rows @sub.txt', 'key return', 'api',
                                                                                         'rest', 'rows @back.txt'])
    good &= check("A list row opens its level: `sub` with its context escaped (%09, %25) as the one argument, id 2; Return "
                  "is back on the menu as it was, asked again (id 3)", app.requests[1:2] == [b'Q2SPOT/1\n2\tsub\tc%09x%25\n']
                  and dumped(d, 'sub.txt') == [r[2] for r in APP_SUB] and dumped(d, 'back.txt') == APP_TITLES
                  and [a[:2] for a in app.asked()] == [('1', 'menu'), ('2', 'sub'), ('3', 'menu')], f'{app.requests}')

    # Back's reply, the same as shown, draws nothing; a changed one does (the control)
    back = ['api', 'rest'] + app_to('100% Sure') + ['key return', 'run 600', 'api', 'run 300']
    trace, _, _, _, _ = app_run(binary, work, back)
    same = shown_after(trace, 18)
    asks = []

    def menu_changes(rid, args):
        asks.append(rid)
        return spot_reply(rid, APP_MENU if len(asks) == 1 else APP_MENU[:-1] + [('info', '', 'Changed')])
    trace, _, _, _, _ = app_run(binary, work, back, app_ops(menu=menu_changes))
    good &= check('Back asks the level again behind the scenes: a reply the same as shown draws no frame, a changed one '
                  'draws', same == 0 and shown_after(trace, 18) > 0, f'{same} frames, changed {shown_after(trace, 18)}')

    trace, _, stats, d, app = app_run(binary, work, ['api', 'rest'] + row_ticks(APP_TITLES, 'Ping') +
                                      ['key centre', 'run 100', 'key centre', 'api', 'api', 'rest', 'rows @after.txt'])
    good &= check('An action row sends its uri with its context once, though Centre went twice; its message is the toast '
                  '"Pong"; then the level is asked again in place', [a for a in app.asked() if a[1] == 'ping'] == [('2', 'ping', ['p1'])]
                  and stats.get('toast_text') == 'Pong' and [a[1] for a in app.asked()] == ['menu', 'ping', 'menu']
                  and dumped(d, 'after.txt') == APP_TITLES, f"{app.asked()} {stats.get('toast_text')!r}")

    _, _, _, d, _ = app_run(binary, work, ['api', 'rest'] + row_ticks(APP_TITLES, 'Slow Action') +
                            ['key centre', 'run 300', 'rows @a.txt', 'run 150', 'rows @b.txt'])
    slow = APP_TITLES.index('Slow Action')
    good &= check('An action unanswered at 400 ms reads Working… on its row, not before', dumped(d, 'a.txt')[slow:slow + 1] == ['Slow Action']
                  and dumped(d, 'b.txt')[slow:slow + 1] == ['Working…'], f"{dumped(d, 'a.txt')[slow:slow + 1]} {dumped(d, 'b.txt')[slow:slow + 1]}")

    _, _, stats, _, app = app_run(binary, work, ['api', 'rest'] + row_ticks(APP_TITLES, 'Version') + ['key centre', 'api', 'run 200'])
    good &= check('An info row is inert: Centre sends nothing and toasts nothing', [a[1] for a in app.asked()] == ['menu']
                  and not stats.get('toast_text'), f"{app.asked()} {stats.get('toast_text')!r}")

    def paged(rid, args):
        return spot_reply(rid, [('list', 'p2', 'Page 2')]) if args == ['c1'] else spot_reply(rid, APP_SUB, cursor='c1')
    _, _, _, d, app = app_run(binary, work, ['api', 'rest', 'rows @one.txt'] + app_to('More…', [r[2] for r in APP_SUB] + ['More…']) +
                              ['rows @two.txt'], app_ops(menu=paged))
    good &= check('A reply with a cursor ends in More…, which asks the level\'s op with the cursor last and opens its rows',
                  dumped(d, 'one.txt') == [r[2] for r in APP_SUB] + ['More…'] and app.asked()[1:] == [('2', 'menu', ['c1'])]
                  and dumped(d, 'two.txt') == ['Page 2'], f"{dumped(d, 'one.txt')} {app.asked()}")

    trace, pics, _, d, app = app_run(binary, work, ['api', 'rest'] + app_to('Errors') + ['rows @err.txt', 'shot @err.ppm',
                                                                                         'key centre', 'api', 'rest'])
    note = pics['err']
    inked = sum(1 for y in range(190, 214) for x in range(60, 316) if max(note.at(x, y)) > 90)  # the note's band: (122 + 282) / 2 - 12
    good &= check("An error reply opens its level's error page: Retry and Cancel, its message the note under them; Retry "
                  "asks the level again", dumped(d, 'err.txt') == ['Retry', 'Cancel'] and inked > 40
                  and [a[1] for a in app.asked()] == ['menu', 'err', 'err'] and trace[-1].get('app_note') == 'Server%20down',
                  f"{dumped(d, 'err.txt')} {inked} px {app.asked()} {trace[-1].get('app_note')}")
    _, _, _, d, _ = app_run(binary, work, ['api', 'rest'] + app_to('Errors') + ['tick 1', 'rest', 'key centre', 'api', 'rest', 'rows @back.txt'])
    good &= check('Cancel leaves the error page as Return does', dumped(d, 'back.txt') == APP_TITLES, str(dumped(d, 'back.txt')))

    trace, _, _, d, _ = app_run(binary, work, ['api', 'rest'] + app_to('Dead') + ['rows @dead.txt'])
    good &= check('An app that closes with no reply: the error page, "Test App didn\'t answer"', dumped(d, 'dead.txt') == ['Retry', 'Cancel']
                  and trace[-1].get('app_note') == 'Test%20App%20didn%27t%20answer', str(trace[-1].get('app_note')))

    trace, _, _, d, _ = app_run(binary, work, ['api', 'rest'] + row_ticks(APP_TITLES, 'Never') +
                                ['key centre', 'api', 'run 14500', 'rows @a.txt', 'run 1000', 'rest', 'rows @b.txt'])
    good &= check('A reply that never ends is given up at 15 s on the frame\'s clock: the wait before it, the error page '
                  'after', dumped(d, 'a.txt') == APP_TITLES and dumped(d, 'b.txt') == ['Retry', 'Cancel']
                  and trace[-1].get('app_note') == 'Test%20App%20didn%27t%20answer', f"{dumped(d, 'a.txt')[:2]} {dumped(d, 'b.txt')}")

    trace, _, _, d, _ = app_run(binary, work, ['api', 'rest', 'rows @none.txt'], app='nobody', name='Nobody')
    good &= check('No socket: the error page at once, "Nobody isn\'t running"', dumped(d, 'none.txt') == ['Retry', 'Cancel']
                  and trace[-1].get('app_note') == 'Nobody%20isn%27t%20running', str(trace[-1].get('app_note')))

    hostile = [('list', k, k) for k in APP_HOSTILE]
    for k in APP_HOSTILE:
        trace, _, _, d, _ = app_run(binary, work, ['api', 'rest'] + app_to(k, list(APP_HOSTILE)) + ['rows @h.txt'],
                                    app_ops(menu=lambda rid, args: spot_reply(rid, hostile)))
        good &= check(f'A hostile reply ({k}) is refused whole: the error page, "didn\'t answer", nothing of it drawn',
                      dumped(d, 'h.txt') == ['Retry', 'Cancel'] and trace[-1].get('app_note') == 'Test%20App%20didn%27t%20answer',
                      f"{dumped(d, 'h.txt')} {trace[-1].get('app_note') if trace else ''}")

    inside = APP_TITLES.index('Inside')
    trace, _, stats, _, app = app_run(binary, work, ['api', 'rest'] + row_ticks(APP_TITLES, 'Inside') +
                                      ['key centre', 'run 100', 'tick 1', 'rest'])
    good &= check('A local row off the card (/mnt/mmc/../etc/passwd) is refused, greyed so the wheel passes it; one on the '
                  f'card with no Q2PLAY/1 to play it is "{NOT_YET}"', int(trace[-1]['sel']) == inside + 2 and stats.get('toast_text') == NOT_YET
                  and [a[1] for a in app.asked()] == ['menu'], f"sel {trace[-1]['sel']} {stats.get('toast_text')!r}")

    trace, pics, _, d, app = app_run(binary, work, ['api', 'rest'] + row_ticks(APP_TITLES, 'Slow List') +
                                     ['key centre', 'run 200', 'shot @early.ppm', 'run 200', 'shot @spin.ppm', 'key centre',
                                      'key return', 'api', 'run 1500', 'rest', 'rows @after.txt'])
    raised = (0x1c, 0x1c, 0x1e)
    good &= check('A level loading shows the spinner over the page pressed from 300 ms (a Raised square centred on the '
                  'screen), Centre held meanwhile; Return gives it up, the page as it was and the late answer dropped',
                  pics['early'].at(165, 140) != raised and pics['spin'].at(165, 140) == raised and pics['spin'].at(187, 160) == raised
                  and dumped(d, 'after.txt') == APP_TITLES and [a[1] for a in app.asked()] == ['menu', 'slowlist']
                  and trace[-1].get('app_levels') == 1.0, f"{pics['spin'].at(165, 140)} {dumped(d, 'after.txt')[:2]} {app.asked()}")

    trace, _, _, d, app = app_run(binary, work, ['api', 'rest'] + row_ticks(APP_TITLES, 'Stop') + ['key centre', 'api', 'rest',
                                                                                                    'rows @home.txt'])
    home = [r.split('\t')[0] for r in dumped(d, 'home.txt')]
    good &= check("`stop` answered ok: the app ended, its page leaves", 'Settings' in home and 'app_state' not in trace[-1],
                  str(home))
    return good


def clicks(binary, work):
    """The key click: q2ui reads the wheel and keys itself, so demo's click for them (Key Tone, the Clicker's route:
    patch/q2ui_gate.c ctl) is asked for down q2ui's pipe, "click 0" for a tick and "click 1" for a press, as demo would
    click: a list's tick that moves the selection (none at an end, where it stays), every volume tick on Now Playing,
    every Centre and Return as it goes down."""
    ticks = (1, -1, -1, -1, -1, 1)
    lines = ['rest'] + [w for d in ticks for w in (f'tick {d}', 'rest')] + ['key centre', 'run 300', 'tick 1', 'run 100', 'key return', 'run 300']
    trace, _, _, _, said = script(binary, work, 60, lines, now=NOW, queue=True, ctl=True, clicks=True)
    sel, moves = int(trace[0]['sel']) if trace else 0, 0
    for d in ticks:  # the list's, from the row it opened on (Shuffle, row 0, is the top)
        moves += max(0, sel + d) != sel
        sel = max(0, sel + d)
    want = ['click 0'] * moves + ['click 1', 'click 0', 'click 1']
    return check('a tick that moves the selection clicks and one at the top does not; Centre, a volume tick on Now Playing '
                 'and Return each click', said == want and 0 < moves < len(ticks), f'{said} {moves}')


def wireless(binary, work, home):
    """Settings > Wi-Fi and Settings > Bluetooth, q2ui's own (ui/page_wifi.c, ui/page_bluetooth.c): each page's switch
    stands as demo says (wifi=, bton= in its status file) and is set through demo ("set wifi|bt 0|1"); off, the switch is
    the page, as on demo's pages; on, the rows under it open demo's pages for the networks, the devices and their
    settings."""
    good = True
    d = pathlib.Path(tempfile.mkdtemp(dir=work))
    told = d/'told'
    wifi = ['rest', 'tick 6', 'rest', 'key centre', 'rest', 'key centre', 'rest']  # Home > Settings > Wi-Fi
    bt = ['rest', 'tick 6', 'rest', 'key centre', 'rest', 'tick 1', 'rest', 'key centre', 'rest']  # Home > Settings > Bluetooth
    opts = (*home, '--told', told)
    for name, to, key, on_rows in (
            ('Wi-Fi', wifi, 'wifi', ['Wi-Fi', 'Networks', 'No Networks', 'Search Again', 'More Wi-Fi Settings']),
            ('Bluetooth', bt, 'bt', ['Bluetooth', 'My Devices', 'Other Devices', 'No Devices', 'Quality', 'Bluetooth Headset Volume Control', 'More Bluetooth Settings'])):
        flag = 'wifi' if key == 'wifi' else 'bton'
        told.write_text(f'{flag}=0\n')
        _, _, _, (sent, _, out), said = script(binary, work, 60, to + ['rows @off.txt', 'key centre', 'run 100', 'rest',
                                                                       'rows @on.txt'], *opts, queue=True, ctl=True)
        off = (out/'off.txt').read_text().splitlines() if (out/'off.txt').exists() else []
        on = (out/'on.txt').read_text().splitlines() if (out/'on.txt').exists() else []
        searched = ['scan'] if key == 'wifi' else ['btscan']  # coming on asks demo for a search (wifi_networks, bt_devices)
        good &= check(f"{name} off is its switch alone; Centre turns it on down q2ui's own pipe and its rows come at once",
                      off == [name] and said == [f'set {key} 1'] + searched and sent == [] and on == on_rows,
                      f'{off} {said} {sent} {on}')
        told.write_text(f'{flag}=1\n')
        _, _, _, (_, _, out), said = script(binary, work, 60, to + ['key centre', 'run 100', 'rest', 'rows @off.txt'], *opts,
                                            queue=True, ctl=True)
        off = (out/'off.txt').read_text().splitlines() if (out/'off.txt').exists() else []
        good &= check(f'{name} on by demo goes off, its rows going with it',
                      said == searched + [f'set {key} 0'] and off == [name], f'{said} {off}')
    # past the headers and the grey "No Networks" or "No Devices" row (and Wi-Fi's Search Again)
    pages = (('Wi-Fi', wifi, 2, 'systemset/wifi_page'), ('Bluetooth', bt, 1, 'systemset/btquality_page'),
             ('Bluetooth', bt, 2, 'systemset/btadjustvol_page'), ('Bluetooth', bt, 3, 'systemset/bluetooth_page'))
    told.write_text('wifi=1\nbton=1\n')
    for name, to, ticks, page in pages:
        _, _, _, (_, _, out) = script(binary, work, 60, to + [f'tick {ticks}', 'rest', 'key centre', 'run 100'], *opts,
                                      code=3, queue=True)
        asked = (out/'ask').read_text() if (out/'ask').exists() else ''
        good &= check(f"{name}'s row {ticks} down opens demo's {page}", asked == page + '\n', repr(asked))
    return good


NETWORKS = 'scan 0\n4 1 2 Home\n3 0 0 Cafe\n1 1 4 Back\\\\sl\\nash\n2 0 3 Far\n'


def wifi_networks(binary, work, home):
    """Settings > Wi-Fi's networks (ui/page_wifi.c), as demo lists them (--networks, patch/wifi_flows.c
    wifi_flows_networks): each with its signal and lock at the right column and its join's state after its name, in
    demo's order; the page asks for a search as it opens; Centre on a network joins it by its name, escaped as demo
    reads it; a new list keeps the selection on its network; Search Again searches again."""
    good = True
    d = pathlib.Path(tempfile.mkdtemp(dir=work))
    (d/'told').write_text('wifi=1\n')
    (d/'nets').write_text(NETWORKS)
    (d/'later').write_text('scan 1\n3 0 1 Cafe\n4 1 0 Home\n')  # Far and the other gone, Cafe joining first
    to = ['rest', 'tick 6', 'rest', 'key centre', 'rest', 'key centre', 'rest']  # Home > Settings > Wi-Fi
    lines = to + ['rows @rows.txt', 'tick 3', 'rest', 'key centre', 'rest', 'tick -1', 'rest', 'key centre', 'rest',
                  f'networks {d/"later"}', 'rest', 'rows @later.txt', 'key centre', 'rest', 'tick 2', 'rest',
                  'key centre', 'rest']
    _, _, _, (_, _, out), said = script(binary, work, 60, lines, *home, '--told', d/'told', '--networks', d/'nets',
                                        queue=True, ctl=True)
    got = (out/'rows.txt').read_text().splitlines() if (out/'rows.txt').exists() else []
    rows = ['Wi-Fi', 'Networks', 'Home\t\tConnected\twifi_3 lock', 'Cafe\t\t\twifi_2',
            'Back\\sl', 'ash\t\tWrong password\twifi_1 lock', "Far\t\tCouldn't connect\twifi_1",
            'Search Again', 'More Wi-Fi Settings']  # a name's newline splits its line here
    good &= check("Wi-Fi's networks as demo lists them, each with its signal, its lock and its join's state",
                  got == rows, repr(got))
    good &= check('opening the page asks for a search; Centre joins a network by its name, escaped',
                  said[:3] == ['scan', 'join Back\\\\sl\\nash', 'join Cafe'], repr(said))
    later = (out/'later.txt').read_text().splitlines() if (out/'later.txt').exists() else []
    good &= check("a new list from demo is shown and keeps the selection on its network (Cafe, now first); Search "
                  "Again after the networks asks for a search", later[2:4] == ['Cafe\t\tConnecting\u2026\twifi_2',
                  'Home\t\t\twifi_3 lock'] and said[3:] == ['join Cafe', 'scan'], f'{later} {said}')
    return good


DEVICES = ('scan 1\n1 2 AA:BB:CC:DD:EE:01 Fixture Phones\n1 0 AA:BB:CC:DD:EE:02 Fixture Car\n'
           '0 0 AA:BB:CC:DD:EE:03 Fixture Back\\\\sl\\nash\n')


def bt_devices(binary, work, home):
    """Settings > Bluetooth's devices (ui/page_bluetooth.c), as demo lists them (--bt-devices, patch/bt_ui.c
    bt_q2ui_devices): My Devices with each one's state, Other Devices the ones a scan heard; the page asks for a scan as
    it opens; a paired device opens its own page, whose Disconnect or Connect and Forget go down the pipe by its MAC;
    Centre on a found one connects it; a new list keeps the selection on its device."""
    good = True
    d = pathlib.Path(tempfile.mkdtemp(dir=work))
    (d/'told').write_text('bton=1\n')
    (d/'devs').write_text(DEVICES)
    # the car forgotten, the found one paired and connected: it moves up into My Devices
    (d/'later').write_text('scan 0\n1 0 AA:BB:CC:DD:EE:01 Fixture Phones\n1 2 AA:BB:CC:DD:EE:03 Fixture Back\\\\sl\\nash\n')
    to = ['rest', 'tick 6', 'rest', 'key centre', 'rest', 'tick 1', 'rest', 'key centre', 'rest']  # Settings > Bluetooth
    # Phones' page: Disconnect; the found one; Car's page: Forget; then the found one selected as demo's new list comes
    lines = to + ['rows @rows.txt', 'shot @page.ppm', 'tick 1', 'rest', 'key centre', 'rest', 'rows @phones.txt',
                  'shot @phones.ppm', 'key centre', 'rest',
                  'tick 2', 'rest', 'key centre', 'rest', 'tick -1', 'rest', 'key centre', 'rest', 'rows @car.txt', 'shot @car.ppm',
                  'tick 1', 'rest', 'key centre', 'rest', 'tick 1', 'rest', 'key centre', 'rest', 'tick 1', 'rest',
                  f'btdevices {d/"later"}', 'rest', 'rows @later.txt', 'key centre', 'rest', 'rows @again.txt']
    _, pics, _, (_, _, out), said = script(binary, work, 60, lines, *home, '--told', d/'told', '--bt-devices', d/'devs',
                                           queue=True, ctl=True, before=bt_glyphs)

    def rows(name):
        return (out/name).read_text().splitlines() if (out/name).exists() else []
    want = ['Bluetooth', 'My Devices', 'Fixture Phones\tConnected', 'Fixture Car\tNot Connected', 'Other Devices',
            'Fixture Back\\sl', 'ash', 'Quality', 'Bluetooth Headset Volume Control', 'More Bluetooth Settings']
    good &= check("Bluetooth's devices as demo lists them: paired with their state, then the ones a scan heard",
                  rows('rows.txt') == want, repr(rows('rows.txt')))
    good &= check("a connected device's page offers Disconnect and Forget, a paired one's Connect",
                  rows('phones.txt') == ['Disconnect', 'Forget This Device'] and
                  rows('car.txt') == ['Connect', 'Forget This Device'], f"{rows('phones.txt')} {rows('car.txt')}")
    good &= check('the page scans as it opens; Disconnect, a found device and Forget (asked, then Forget Device) go down '
                  'the pipe by MAC',
                  said[:4] == ['btscan', 'btlink AA:BB:CC:DD:EE:01', 'btlink AA:BB:CC:DD:EE:03',
                               'btforget AA:BB:CC:DD:EE:02'], repr(said))
    good &= check('a new list from demo is shown and keeps the selection on its device (moved up into My Devices)',
                  rows('later.txt')[:4] == ['Bluetooth', 'My Devices', 'Fixture Phones\tNot Connected', 'Fixture Back\\sl']
                  and rows('again.txt') == ['Disconnect', 'Forget This Device'], f"{rows('later.txt')} {rows('again.txt')}")
    # demo's list says no kind, so each device row leads with the Bluetooth rune, as the payload's with no Class known
    page, phones, car = pics.get('page'), pics.get('phones'), pics.get('car')
    kinds = [glyph_band(page, 58 + 32 * k + 16) if page else None for k in (2, 3)]
    good &= check("demo's device rows lead with the Bluetooth rune (no kind in demo's list)",
                  kinds == [BT_GLYPH_BANDS['bt']] * 2, kinds)
    heads = [bt_head(p) if p else None for p in (phones, car)]
    good &= check("a device's page opens under its head, as the payload's (patch/bt_detail.c): \"Q2 -> name\" in Text "
                  "Primary, nothing on the codec line while connected (demo's list says no codec), \"Not Connected\" while not",
                  all(heads) and all(BT_PATH_W[0] <= h['path'][1] - h['path'][0] <= BT_PATH_W[1] and h['path'][0] <= TEXT_LEFT + 4
                                     for h in heads) and heads[0]['codec'] is None and heads[1]['codec'] is not None
                  and heads[1]['codec'][1] - heads[1]['codec'][0] >= NOT_CONNECTED_MIN_W, heads)
    good &= check("Forget This Device is in Negative while not selected (the car's page, on Connect)",
                  car is not None and ink_count(car, 170, NEGATIVE) >= 20, car and ink_count(car, 170, NEGATIVE))
    return good


# Settings > Bluetooth's kind glyphs (ui/page_bluetooth.c, tools/art.py BT_ROW_GLYPHS: oled_btdev_<kind>_w.png), each made
# up here as a white glyph whose ink is a band of its own height, so a row's glyph is told by its ink's height at x 34
BT_GLYPH_BANDS = {'headphones': 6, 'car': 9, 'speaker': 12, 'phone': 15, 'bt': 18}
TEXT_LEFT = 24  # the text column (ui/list.c TEXT_X)
# a device page's head (patch/bt_detail.c BD_HEAD): the path's line in 17 px from y 68 and the codec line in 14 px from
# y 94, above rows that start at y 122
BT_PATH_BAND, BT_CODEC_BAND, BT_DEV_TOP = (68, 91), (94, 117), 122
BT_PATH_W = (105, 175)        # "Q2 -> Fixture Phones" and "Q2 -> Fixture Car" at 17 px, not the Q2's name before them
NOT_CONNECTED_MIN_W = 70      # "Not Connected" at 14 px
SBC_MAX_W = 40                # "SBC" at 14 px
NEGATIVE, NEGATIVE_L = (0xff, 0x45, 0x3a), (0xd7, 0x00, 0x15)


def bt_glyphs(d):
    for kind, band in BT_GLYPH_BANDS.items():
        png_band(d/f'oled_btdev_{kind}_w.png', 20, 20, band)


def glyph_band(pic, cy):
    """The height of the ink at x 34 in the row centred at cy: the glyph's band (BT_GLYPH_BANDS)."""
    return sum(1 for y in range(cy - 12, cy + 13) if max(pic.at(34, y)) > 60)


def ink_extent(pic, band, near):
    """The x range of the pixels in rows band[0] to band[1] that near(rgb) takes, None for none."""
    xs = [x for y in range(*band) for x in range(W) if near(pic.at(x, y))]
    return (min(xs), max(xs)) if xs else None


def bt_head(pic, light=False):
    """A device page's head as drawn: its path's ink (Text Primary) and its codec line's (Text Tertiary), each as an x
    range, None when not drawn."""
    primary = (lambda c: max(c) < 60) if light else (lambda c: min(c) > 200)
    tertiary = (lambda c: max(c) - min(c) < 6 and 70 < c[0] < 0x90) if not light else (lambda c: max(c) - min(c) < 6 and 0x60 < c[0] < 0x80)
    return {'path': ink_extent(pic, BT_PATH_BAND, primary), 'codec': ink_extent(pic, BT_CODEC_BAND, tertiary)}


def ink_count(pic, cy, rgb, x0=TEXT_LEFT, x1=250):
    """The pixels of exactly rgb in the row centred at cy, between x0 and x1."""
    return sum(1 for y in range(cy - 12, cy + 13) for x in range(x0, x1) if pic.at(x, y) == rgb)


TRASH = (0x12, 0x34, 0x56)  # the card's trash glyph, made up here as one colour (tools/art.py cardtrash_d and _l)


def danger_card(binary, work, home):
    """Forget This Device asks first (ui/page_bluetooth.c, demo's bt_detail.c forget_ask), on the confirmation card's
    destructive kind (ui/notice.c, docs/oled-design.md#confirmation-card, the owner's ruling 2026-11-28): it opens on
    Cancel, so Centre at once forgets nothing; the verb has the trash before it whether lit or not and does not move;
    unlit the verb is Negative (#FF453A, #D70015 on Light's white card); the lit answer, Cancel as it opens or the verb,
    sits on a gray platter (#3A3A3C, Light #E5E5EA) in Text Primary, never the accent. Before/after PNGs with Q2UI_KEEP."""
    good = True
    car = ['rest', 'tick 6', 'rest', 'key centre', 'rest', 'tick 1', 'rest', 'key centre', 'rest',  # Settings > Bluetooth
           'tick 2', 'rest', 'key centre', 'rest', 'tick 1', 'rest', 'key centre', 'rest']  # Car's page, Forget This Device
    for half, light, negative, platter, primary in (('dark', 0, (0xff, 0x45, 0x3a), (0x3a, 0x3a, 0x3c), (255, 255, 255)),
                                                     ('light', 1, (0xd7, 0x00, 0x15), (0xe5, 0xe5, 0xea), (0, 0, 0))):
        def before(d, light=light):
            (d/'told').write_text('bton=1\n')
            (d/'devs').write_text(DEVICES)
            (d/'config.ini').write_text(f'[IPOD]\nLIGHT={light}\n')
            for k in 'dl':
                png(d/f'oled_cardtrash_{k}.png', 18, 18, TRASH)
        lines = car + ['shot @ask.ppm', 'tick 1', 'rest', 'shot @lit.ppm', 'tick -1', 'rest', 'key centre', 'rest', 'rows @after.txt']
        _, pics, _, (_, _, out), said = script(binary, work, 60, lines, *home, '--told', '@told', '--bt-devices', '@devs',
                                               queue=True, ctl=True, before=before)
        ask, lit = pics['ask'], pics['lit']
        if os.environ.get('Q2UI_KEEP'):
            for name, pic in (('ask', ask), ('lit', lit)):
                pathlib.Path(f"{os.environ['Q2UI_KEEP']}/danger-{half}-{name}.ppm").write_bytes(b'P6\n%d %d\n255\n' % (W, H) + pic.rgb)
        cancel = [y for y in range(44, 302) if ask.at(55, y) == platter]
        top = cancel[-1] + 1 if cancel else 0  # the verb's row is the 32 px under Cancel's bar

        def row(pic):
            return {pic.at(x, y) for y in range(top + 2, top + 30) for x in range(60, 316)}

        def inked(colours, ink):  # a glyph's core in ink: text's edges blend into the ground, its cores do not
            return any(sum(abs(a - b) for a, b in zip(c, ink)) <= 24 for c in colours)

        def trash_x(pic):
            xs = [x for x in range(60, 316) if sum(abs(a - b) for a, b in zip(pic.at(x, top + 16), TRASH)) <= 3]  # blend rounding
            return (xs[0], xs[-1]) if xs else None
        unlit, lit_row = row(ask), row(lit)
        cancel_row = {ask.at(x, y) for y in range(top - 30, top - 2) for x in range(60, 316)}
        good &= check(f'({half}) the card opens on Cancel, lit on the same gray platter {platter} in Text Primary, never the '
                      'accent, the verb under it unlit', len(cancel) >= 28 and inked(cancel_row, primary) and
                      ACCENT not in cancel_row | unlit, f'{len(cancel)} gray rows, primary {inked(cancel_row, primary)}')
        good &= check(f'({half}) unlit, the verb is Negative {negative} after the trash', inked(unlit, negative) and trash_x(ask) is not None,
                      f'negative {inked(unlit, negative)}, trash {trash_x(ask)}')
        good &= check(f'({half}) lit, a gray platter {platter} and the verb in Text Primary, no accent and no Negative ink',
                      lit.at(55, top + 16) == platter and inked(lit_row, primary) and ACCENT not in lit_row
                      and not inked(lit_row, negative),
                      f'platter {lit.at(55, top + 16)}, primary {inked(lit_row, primary)}, accent {ACCENT in lit_row}')
        good &= check(f'({half}) the trash shows lit and unlit in the same place', trash_x(ask) == trash_x(lit) and trash_x(lit) is not None,
                      f'{trash_x(ask)} {trash_x(lit)}')
        after = (out/'after.txt').read_text().splitlines() if (out/'after.txt').exists() else []
        good &= check(f'({half}) Cancel forgets nothing and the device page stays', not any('btforget' in x for x in said)
                      and after == ['Connect', 'Forget This Device'], f'{said} {after}')
    return good


def az_index(binary, work):
    """The A-Z index (docs/oled-design.md#a-z-index): on a list sorted by title of more than 50 rows, a fast spin shows
    the folded column at x 362 with the selected row's letter lit on it and the bubble beside it, the right column 4 px
    in; a second after the last fast tick it is gone. Slow ticks, or a list of 50 rows or fewer, show none."""
    good = True
    fast = ['rest', 'tick 30', 'shot @spin.ppm']
    trace, pics, _ = script(binary, work, 300, fast + ['run 400', 'shot @still.ppm', 'run 700', 'shot @gone.ppm'])
    spun = [t for t in trace if t.get('az', -1) >= 0]
    last = trace[-1]
    sel_letter = int(spun[-1]['az']) if spun else -1
    good &= check('a fast spin on 300 songs shows the index, the right column 4 px in, and it goes a second after',
                  bool(spun) and spun[-1]['azin'] == 4 and last['az'] == -1 and last['azin'] == 0 and 0 <= sel_letter <= 26,
                  f'{len(spun)} frames with it, last {last}')
    col = [pics['spin'].at(362, y) for y in range(78, 83)]  # '#' at the column's top
    lit_y = round(80 + sel_letter * 160 / 26)
    disc = pics['spin'].at(362 - 6, lit_y)  # the lit letter's white disc, beside its black letter
    bubble = pics['spin'].at(362 - 8 - 18 - 26, lit_y)  # the bubble's middle while it spins
    good &= check('the column is drawn, the lit letter a white disc at its place, the bubble beside it while it spins, and '
                  'the bubble gone once the spin has stopped', any(c[0] > 150 for c in col) and disc == (255, 255, 255) and
                  bubble == (0x2c, 0x2c, 0x2e) and pics['still'].at(362 - 8 - 18 - 26, lit_y) != (0x2c, 0x2c, 0x2e) and
                  all(pics['gone'].at(362, y)[0] < 40 for y in range(78, 83)),
                  f"col {col} disc {disc} bubble {bubble} still {pics['still'].at(362 - 8 - 18 - 26, lit_y)}")
    slow, _, _ = script(binary, work, 300, ['rest'] + ['tick 1', 'run 300'] * 6)
    few, _, _ = script(binary, work, 50, ['rest', 'tick 30'])
    good &= check('slow ticks, or a list of 50 rows, show no index', all(t.get('az', -1) == -1 for t in slow + few))
    return good


def captions(binary, work, home):
    """A captioned row (docs/oled-design.md#list-row): its caption shows only while it is selected, the row growing over
    150 ms to hold it in the bar, Inter 13 in Caption On Accent from the title's column, 17 px a line and 5 px under the
    last, the rows below moved down by as much; it shrinks back as the selection leaves. Under Reduce Motion it is at
    its end at once. A grown row near a list's end scrolls the list by whole rows to keep its foot on the list end."""
    good = True
    to = ['rest', 'tick 6', 'rest', 'key centre', 'rest', 'tick 6', 'rest', 'key centre', 'rest', 'tick 1', 'rest']  # Home > Settings > Display, Light Mode
    lines = to + ['shot @before.ppm', 'tick 1', 'rest', 'shot @grown.ppm', 'tick 1', 'rest', 'shot @shut.ppm']
    trace, pics, _ = script(binary, work, 60, lines, *home)
    D = ROW_H  # Reduce Motion is Display's third row, under Brightness and Light Mode
    caps = [t.get('cap', -1) for t in trace]
    good &= check('Reduce Motion grows by one line (22 px) when selected, over frames between, and back to 0 as the selection '
                  'leaves', max(caps) == 22 and caps[-1] == 0 and sum(1 for c in caps if 0 < c < 22) >= 3, str(sorted(set(caps))))
    ink = sum(1 for y in range(124 + D, 140 + D) for x in range(24, 340) if (lambda c: c[1] > 120 and c[0] - c[1] > 12)(pics['grown'].at(x, y)))  # Caption on accent's tint
    gone = sum(1 for y in range(124 + D, 140 + D) for x in range(24, 340) if pics['before'].platter(x, y))
    good &= check("its caption is drawn in the bar under the title, the bar grown to hold it",
                  ink > 60 and pics['grown'].platter(30, 141 + D) and gone == 0, f'{ink} ink px, platter at 141 {pics["grown"].platter(30, 141 + D)}')
    below = [pics['before'].ink_y(24, 300, 120 + D, 156 + D)[0], pics['grown'].ink_y(24, 300, 142 + D, 178 + D)[0]]
    good &= check('the row below moves down by the caption', 20.5 < below[1] - below[0] < 23.5, str(below))
    back = pics['shut'].ink_y(24, 300, 116 + D, 164 + D)[0]
    good &= check('the selection moved on to it, the row below is back in its place', abs(back - below[0]) < 1.5, f'{back} {below[0]}')
    trace, _, _ = script(binary, work, 60, to + ['tick 1', 'rest'], *home, '--reduce-motion')
    caps = [t.get('cap', -1) for t in trace]
    good &= check('under Reduce Motion the row is grown at once', max(caps) == 22 and not any(0 < c < 22 for c in caps), str(sorted(set(caps))))
    # the gallery's last row has a caption of two lines: selected, the list scrolls two rows more than for a plain row
    trace, _, _ = script(binary, work, 1, ['rest', 'tick 14', 'rest'], '--page', 'gallery')
    good &= check("a two-line caption on a list's last row: 39 px grown, the list scrolled to keep its foot on the list end",
                  trace[-1]['sel'] == 13 and trace[-1]['cap'] == 39 and trace[-1]['scroll'] == 9 * ROW_H, str(trace[-1]))
    return good


def edit_library(binary, work, home):
    """Edit Library (docs/oled-design.md#edit-library), q2ui's own (ui/page_edit.c): Centre held on the Library opens
    it, every row listed with its check circle and grip and the hint under them; Centre lifts a row onto a raised card,
    the wheel carries it a row a click while the row it passes slides aside over 150 ms, Centre puts it down and saves;
    Return puts a carried row back; Play/Pause hides or shows a row, saved at once; Return or Centre held leaves, the
    hidden rows leaving the Library. Saved as demo's file (patch/library_edit.c lr_store: every row's letter in order,
    each led by + or - once shown or hidden, the rows the editor does not list keeping their places)."""
    good = True
    lib = ['rest', 'key centre', 'rest']  # Home > Library
    enter = lib + ['down centre', 'hold centre', 'rest']

    def run(lines, *options):
        order = pathlib.Path(tempfile.mkdtemp(dir=work))/'ringnav-library-order'
        trace, pics, _, (_, _, d) = script(binary, work, 60, lines, *home, '--library-order', order, *options, queue=True)
        saved = order.read_bytes().rstrip(b'\0').decode() if order.exists() else None
        rows = (d/'rows.txt').read_text().splitlines() if (d/'rows.txt').exists() else []
        carried = (d/'carried.txt').read_text().splitlines() if (d/'carried.txt').exists() else []
        return trace, pics, saved, rows, carried

    every = ['Songs', 'Playlists', 'Artists', 'Albums', 'Genres', 'Years', 'Ratings', 'Recently Added', 'Most Played']
    trace, pics, saved, rows, _ = run(enter + ['shot @edit.ppm', 'rows @rows.txt'])
    good &= check('Centre held on the Library opens Edit Library on its rows, nothing saved by opening it',
                  rows == every and saved is None, f'{rows} {saved!r}')
    e = pics['edit']
    near = lambda c, rgb: all(abs(a - b) <= 12 for a, b in zip(c, rgb))
    good &= check("each row's check circle at x 34 (the accent's disc; white on the selection) and its grip at the "
                  'right column in Text Tertiary, the hint under the rows',
                  near(e.at(28, 106), ACCENT) and near(e.at(28, 74), (255, 255, 255)) and near(e.at(342, 106), (0x85, 0x85, 0x85))
                  and any(e.at(x, y)[0] > 60 for x in range(240, 330) for y in range(293, 304)) and not e.platter(340, 74 + 36),
                  f'{e.at(28, 106)} {e.at(28, 74)} {e.at(342, 106)}')
    trace, pics, saved, rows, _ = run(enter + ['key centre', 'run 40', 'shot @lifted.ppm', 'tick 1', 'run 50', 'shot @mid.ppm', 'rest',
                                            'key centre', 'rest', 'rows @rows.txt'])
    slides = [t.get('slide', -1) for t in trace]
    good &= check('Centre lifts Songs onto the raised card (#2C2C2E, not the accent), the wheel carries it below '
                  'Playlists, Centre puts it down and saves the order over the places they held',
                  near(pics['lifted'].at(300, 66), (0x2c, 0x2c, 0x2e)) and rows[:2] == ['Playlists', 'Songs']
                  and saved == 'hpsalgerfncmqiLPAvUu', f"{pics['lifted'].at(300, 66)} {rows[:3]} {saved!r}")
    good &= check('the row it passes slides aside over frames, and is at rest after',
                  sum(1 for v in slides if 0 < v < 32) >= 3 and slides[-1] == 0, str(sorted(set(slides))[:8]))
    trace, _, _, _, carried = run(enter + ['key centre', 'tick 1', 'rest', 'rows @carried.txt'], '--reduce-motion')
    good &= check('under Reduce Motion it is in its place at once', carried[:2] == ['Playlists', 'Songs'] and
                  not any(0 < t.get('slide', -1) < 32 for t in trace), str(carried[:2]))
    trace, _, saved, rows, carried = run(enter + ['key centre', 'tick 2', 'rest', 'rows @carried.txt', 'key return', 'rest', 'rows @rows.txt'])
    good &= check('Return puts a carried row back where it was, still in the editor, nothing saved',
                  carried[:3] == ['Playlists', 'Artists', 'Songs'] and rows == every and saved is None and trace[-1]['sel'] == 0,
                  f'{carried[:3]} {rows} {saved!r}')
    trace, _, saved, rows, _ = run(enter + ['tick 1', 'rest', 'key play', 'rest', 'key return', 'rest', 'rows @rows.txt'])
    good &= check('Play/Pause hides Playlists, saved at once; Return leaves and the Library goes without it',
                  saved == 'hs-palgerfncmqiLPAvUu' and rows == [r for r in every if r != 'Playlists'], f'{rows} {saved!r}')
    trace, _, saved, rows, _ = run(enter + ['tick 1', 'rest', 'key play', 'rest', 'key play', 'rest', 'down centre', 'hold centre', 'rest',
                                         'rows @rows.txt'])
    good &= check('Play/Pause again shows it (the mark kept), and Centre held leaves', saved == 'hs+palgerfncmqiLPAvUu' and rows == every,
                  f'{rows} {saved!r}')
    _, _, _, _, said = script(binary, work, 60, enter + ['key return', 'rest'], *home, queue=True, ctl=True)
    good &= check("it asks demo for Play/Pause as it opens and gives it back as it closes (patch/q2ui_gate.c playkey)",
                  said == ['playkey 1', 'playkey 0'], str(said))
    return good


def hold_menu(binary, work):
    """A song's hold menu (docs/oled-design.md#menus, ui/page_menu.c): Centre held on a song opens the menu sheet over
    the receding page, rising from the foot, with its grab bar, the song's header and its rows; Play Next and Play
    Last add the song to demo's queue ("queue next|last 1", patch/coda_rc_shim.c) and toast it; Go to Album opens the
    song's album; Return closes the sheet back to the list. Under Reduce Motion it stands at once."""
    good = True
    grab = (0x5a, 0x5a, 0x5e)
    near = lambda c, rgb: all(abs(a - b) <= 10 for a, b in zip(c, rgb))
    lines = ['rest', 'rows @songs.txt', 'down centre', 'hold centre', 'run 90', 'shot @rising.ppm', 'rest', 'shot @menu.ppm',
             'rows @menu.txt', 'key centre', 'rest', 'run 300']
    trace, pics, _, (sent, ids, d) = script(binary, work, 60, lines, queue=True)
    menu = [r.split('\t')[0] for r in (d/'menu.txt').read_text().splitlines()] if (d/'menu.txt').exists() else []
    songs = (d/'songs.txt').read_text().splitlines() if (d/'songs.txt').exists() else []
    raw = (d/'trace').read_text()
    m, r = pics.get('menu'), pics.get('rising')
    good &= check("Centre held on a song opens its menu: Play Next, Play Last, Go to Album, Go to Artist",
                  menu == ['Play Next', 'Play Last', 'Go to Album', 'Go to Artist'], str(menu))
    good &= check('the sheet rises (its grab bar not yet up 90 ms in) to rest with the grab bar at y 46, the page behind '
                  'receded and dimmed above it, the header beside the cover',
                  m is not None and near(m.at(187, 48), grab) and not near(r.at(187, 48), grab)
                  and 60 < max(max(m.at(x, y)) for x in range(55, 115) for y in range(4, 38)) < 140 and any(m.at(x, y)[0] > 200 for x in range(88, 200) for y in range(58, 84)),
                  f"{m and m.at(187, 48)} {r and r.at(187, 48)} {m and max(max(m.at(x, y)) for x in range(55, 115) for y in range(4, 38))}")
    good &= check('Play Next adds the song to the queue and says so', len(sent) == 1 and sent[0].split()[1:] == ['queue', 'next', '1']
                  and len(ids) == 1 and 'toast=on' in raw, f'{sent} {ids}')
    lines = ['rest', 'down centre', 'hold centre', 'rest', 'tick 2', 'rest', 'key centre', 'rest', 'rows @album.txt',
             'key return', 'rest', 'rows @back.txt', 'down centre', 'hold centre', 'rest', 'key return', 'rest', 'run 50', 'rows @closed.txt']
    trace, _, _, (sent, _, d) = script(binary, work, 60, lines, queue=True)
    album = (d/'album.txt').read_text().splitlines() if (d/'album.txt').exists() else []
    back = (d/'back.txt').read_text().splitlines() if (d/'back.txt').exists() else []
    closed = (d/'closed.txt').read_text().splitlines() if (d/'closed.txt').exists() else []
    good &= check("Go to Album opens the song's album, its songs with the held one among them; Return gives the list "
                  'back; Return on the menu closes it', songs[1] in album and album != songs and back == songs and closed == songs
                  and sent == [], f'{album[:3]} {back[:2]} {closed[:2]}')
    for row, column in ((2, 'album'), (3, 'songer')):  # the held song's album, then its artist (stock's songtable)
        _, _, _, (_, _, d) = script(binary, work, 60, ['rest', 'down centre', 'hold centre', 'rest', f'tick {row}', 'rest', 'key centre',
                                                       'rest', 'run 50', 'rows @group.txt'], queue=True)
        group = sorted((d/'group.txt').read_text().splitlines()) if (d/'group.txt').exists() else []
        with sqlite3.connect(d/'library.db') as db:
            want = sorted(t for (t,) in db.execute(f'select name from songtable where {column} = (select {column} from songtable '
                                                   'where name = ?)', (songs[1],)))
        good &= check(f"{'Go to Album' if column == 'album' else 'Go to Artist'} opens the page of the held song's "
                      f"{'album' if column == 'album' else 'artist'}", group == want and len(want) >= 1, f'{group[:3]} {want[:3]}')
    _, pics, _ = script(binary, work, 60, ['rest', 'down centre', 'hold centre', 'run 20', 'shot @at_once.ppm'], '--reduce-motion')
    good &= check('under Reduce Motion the sheet stands at once', near(pics['at_once'].at(187, 48), grab), str(pics['at_once'].at(187, 48)))
    return good


def clock(binary, work):
    """The status row's clock in demo's zone and form (nav/lyrics_status_bar.c clock_show; demo says them in
    /tmp/q2ui.status, patch/status_row.c clock24 and tz): 24-hour "17:13", else "5:13" with no AM or PM, as demo's
    status row has it; in the zone demo names, read for every localtime, and 24-hour until demo says."""
    good = True

    def row(told, *options):
        d = pathlib.Path(tempfile.mkdtemp(dir=work))
        (d/'told').write_text(told)
        _, pics, _ = script(binary, work, 5, ['rest', 'shot @row.ppm'], '--told', d/'told', *options)
        return [pics['row'].at(x, y) for y in range(8, 34) for x in range(55, 140)]
    at = '1700000000'  # 22:13:20 UTC
    for told, want in (('tz=EST5\nclock24=0\n', '5:13'), ('tz=EST5\nclock24=1\n', '17:13'), ('tz=<+09>-9\nclock24=0\n', '7:13'),
                       ('tz=<+09>-9\n', '07:13')):
        # the reference's time is noon UTC, light under Auto as every zone's hour here is: never the wall clock's theme
        got, ref = row(told, '--clock-at', at), row('', '--clock-at', '1699964000', '--clock', want)
        good &= check(f'told {told.strip()!r}, the clock reads {want}', got == ref and any(max(c) > 100 for c in ref),
                      f'{sum(a != b for a, b in zip(got, ref))} px differ')
    return good


def light_default(binary, work, home):
    """Light Mode with no [IPOD] LIGHT in config.ini is Auto (the owner, 2026-11-27: "going forward default ui to Auto"):
    light at noon and dark at night by the clock, and Display shows Auto."""
    good = True
    d = pathlib.Path(tempfile.mkdtemp(dir=work))
    (d/'config.ini').write_text('[IPOD]\nKEEPLIT=1\n')
    (d/'told').write_text('tz=UTC0\n')
    for at, want, what in (('1699964000', (255, 255, 255), 'light at 12:13'), ('1700000000', (0, 0, 0), 'dark at 22:13')):
        _, pics, _ = script(binary, work, 5, ['rest', 'run 50', 'shot @p.ppm'], '--config', d/'config.ini', '--told', d/'told',
                            '--clock-at', at)
        good &= check(f'with no LIGHT key, Light Mode is Auto: {what}', pics['p'].at(5, 200) == want, str(pics['p'].at(5, 200)))
    to = ['rest', 'tick 6', 'rest', 'key centre', 'rest', 'tick 6', 'rest', 'key centre', 'rest', 'rows @rows.txt']  # Display
    _, _, _, (_, _, f) = script(binary, work, 60, to, *home, '--config', d/'config.ini', queue=True)
    rows = (f/'rows.txt').read_text().splitlines() if (f/'rows.txt').exists() else []
    good &= check("and Display's Light Mode row, under Brightness, says Auto", rows[1:2] == ['Light Mode\tAuto'], str(rows[:2]))
    return good


def night_shift(binary, work, home):
    """Night Shift (docs/internals.md#night-shift), q2ui's own: while on, every pixel turned to the panel keeps its red
    and has green and blue scaled to the temperature's (patch/night_scale.h), as demo's lcd end_frame warms its frames;
    Auto is on from 19:00 to 7:00 by the clock; read from demo's [Q2POD] NIGHTSHIFT and NIGHTK. Display's Night Shift row
    cycles Off, On, Auto and its Warmth slider sets the temperature, each through demo ("set night", "set nightk")."""
    good = True

    def panel(ini_text, *options):
        d = pathlib.Path(tempfile.mkdtemp(dir=work))
        (d/'config.ini').write_text(ini_text)
        (d/'told').write_text('tz=UTC0\n')
        _, _, stats, (_, _, f) = script(binary, work, 5, ['rest', 'run 50'], '--config', d/'config.ini', '--light', '--told', d/'told',
                                        *options, queue=True)
        return shot.pixel(shot.page(f/'fb', stats['page']), 5, 200)
    cases = (('NIGHTSHIFT=1\nNIGHTK=3400\n', (), (255, 190, 135), 'On at 3400 K'),
             ('NIGHTSHIFT=1\nNIGHTK=5000\n', (), (255, 228, 206), 'On at 5000 K'),
             ('NIGHTSHIFT=0\nNIGHTK=3400\n', (), (255, 255, 255), 'Off'),
             ('NIGHTSHIFT=2\nNIGHTK=2000\n', ('--clock-at', '1700000000'), (255, 137, 14), 'Auto at 22:13'),
             ('NIGHTSHIFT=2\nNIGHTK=2000\n', ('--clock-at', '1699964000'), (255, 255, 255), 'Auto at 12:13'))
    for ini, options, want, what in cases:
        got = panel('[Q2POD]\n' + ini, *options)
        good &= check(f'Night Shift {what}: white on the panel is {want}', got == want, str(got))
    to = ['rest', 'tick 6', 'rest', 'key centre', 'rest', 'tick 6', 'rest', 'key centre', 'rest', 'tick 1', 'rest']  # Home > Settings > Display, Light Mode
    lines = to + ['tick 2', 'rest', 'key centre', 'run 100', 'tick 1', 'rest', 'key centre', 'run 50', 'tick 2', 'run 50', 'key centre',
                  'run 50']
    _, _, _, (sent, _, _), said = script(binary, work, 60, lines, *home, queue=True, ctl=True)
    good &= check("Display's Night Shift row goes Off to On, and its Warmth slider two steps warmer to cooler, each down "
                  "q2ui's own pipe", said == ['set night 1', 'set nightk 3500', 'set nightk 3600'] and sent == [], f'{said} {sent}')
    return good


def comebacks(binary, work, home):
    """A page of demo's opened from a page of q2ui's: q2ui, started again when demo's page is left, is back on the page
    that opened it, on its row, under the pages it had (main.c state_restore), for every page that opens one."""
    good = True
    d = pathlib.Path(tempfile.mkdtemp(dir=work))
    (d/'told').write_text('wifi=1\nbton=1\n')
    settings = ['rest', 'tick 6', 'rest', 'key centre', 'rest']
    for name, to, rows in (
            ('Wi-Fi', settings + ['key centre', 'rest', 'tick 2'], ['Wi-Fi', 'Networks', 'No Networks', 'Search Again',
                                                                   'More Wi-Fi Settings']),
            ('Bluetooth', settings + ['tick 1', 'rest', 'key centre', 'rest', 'tick 2'], ['Bluetooth', 'My Devices', 'Other Devices', 'No Devices', 'Quality', 'Bluetooth Headset Volume Control', 'More Bluetooth Settings']),
            ('General', settings + ['tick 2', 'rest', 'key centre', 'rest', 'tick 2'], ['About', 'Keyboard', 'More General Settings']),
            ('Playback', settings + ['tick 3', 'rest', 'key centre', 'rest'],
             ['EQ', 'Gapless', 'Smart Crossfade', 'Sleep Timer', 'More Playback Settings'])):
        state = d/f'state-{len(name)}'
        opts = (*home, '--told', d/'told', '--state', state)
        script(binary, work, 60, to + ['rest', 'key centre', 'run 100'], *opts, code=3, queue=True)
        trace, _, _, (_, _, out) = script(binary, work, 60, ['rest', 'rows @top.txt', 'rest'], *opts, queue=True)
        got = (out/'top.txt').read_text().splitlines() if (out/'top.txt').exists() else []
        sel = int(trace[-1]['sel']) if trace else -1
        want_sel = int(to[-1].split()[1]) if to[-1].startswith('tick') else 0
        if name == 'Wi-Fi':
            want_sel = 4  # two ticks pass over the header and the grey "No Networks" row
        if name == 'Bluetooth':
            want_sel = 5  # past both headers and the grey "No Devices" row
        ok = got == rows
        good &= check(f"back from the page of demo's that {name} opened, q2ui is on {name} on the row it was on",
                      ok and sel == want_sel, f'{got} sel {sel}')
    # left for demo's Search strip with nothing playing, whose result then played: demo's Now Playing is up as q2ui
    # starts again (--then now), and Home has gained its Playing row since the row was kept
    state = d/'state-search'
    opts = (*home, '--state', state)
    script(binary, work, 20, ['rest', 'tick 5', 'rest', 'key centre', 'run 100'], *opts, code=3, queue=True)
    tops = []
    for lines in (['rest'], ['rest', 'key return', 'rest', 'rows @top.txt']):
        trace, _, stats, (_, _, out) = script(binary, work, 20, lines, *opts, '--then', 'now', now=NOW, queue=True)
        tops.append(stats['top'])
    rows = (out/'top.txt').read_text().splitlines() if (out/'top.txt').exists() else []
    sel = int(trace[-1]['sel']) if trace else -1
    on = rows[sel].split('\t')[0] if 0 <= sel < len(rows) else None
    good &= check("left for demo's Search strip whose result played, q2ui comes back on its own Now Playing (--then now), "
                  "and Return goes back to Home on the Search row, Home's Playing row come since",
                  tops == ['now', 'home'] and on == 'Search', f'{tops} on {on!r} ({sel} of {rows})')
    return good


def general(binary, work, home):
    """Settings > General, q2ui's own (ui/page_general.c): About first, then the rest of demo's General page by its
    path. About lists the product and its version and the stock firmware's as demo says them (its status file), the
    library's songs, the card's capacity and room left, and Wi-Fi's address."""
    good = True
    d = pathlib.Path(tempfile.mkdtemp(dir=work))
    (d/'card').mkdir()
    (d/'told').write_text('product=Vamp\nversion=9.8.7 dev test\nfirmware=V1.36\n')
    to = ['rest', 'tick 6', 'rest', 'key centre', 'rest', 'tick 2', 'rest', 'key centre', 'rest']  # Home > Settings > General
    opts = (*home, '--told', d/'told', '--card', d/'card')
    _, _, _, (_, _, out) = script(binary, work, 60, to + ['rows @general.txt', 'key centre', 'rest', 'rows @about.txt'], *opts,
                                  queue=True)
    rows = (out/'general.txt').read_text().splitlines() if (out/'general.txt').exists() else []
    good &= check("General's rows are About, q2ui's Keyboard, then the rest of demo's page",
                  rows == ['About', 'Keyboard', 'More General Settings'], str(rows))
    about = [r.split('\t') for r in ((out/'about.txt').read_text().splitlines() if (out/'about.txt').exists() else [])]
    want = [['Vamp', '9.8.7 dev test'], ['Firmware', 'V1.36'], ['Songs', '60']]
    sized = [r for r in about[3:5] if len(r) == 2 and re.fullmatch(r'\d+\.\d\d GB', r[1])]
    good &= check('About: the product and both versions as demo says them, the songs, the card in GB and Wi-Fi off',
                  about[:3] == want and [r[0] for r in sized] == ['Capacity', 'Available'] and
                  about[5:] == [['Wi-Fi Address', 'Not connected']], str(about))
    _, _, _, (_, _, out) = script(binary, work, 60, to + ['tick 2', 'rest', 'key centre', 'run 100'], *opts, code=3, queue=True)
    asked = (out/'ask').read_text() if (out/'ask').exists() else ''
    good &= check("its last row opens demo's General page", asked == 'systemset/sysset_page\n', repr(asked))
    return good


RAISED, OFF, FILL, GRAB = (0x1c, 0x1c, 0x1e), (0x3a, 0x3a, 0x3c), (0xe5, 0xe5, 0xea), (0x5a, 0x5a, 0x5e)
# the toggles' circles' centres (docs/oled-design.md#control-center): Wi-Fi, Bluetooth / AirPlay, Car / Smart Wi-Fi, EQ
CIRCLES = [(66, 68), (132, 68), (66, 134), (132, 134), (66, 200), (132, 200)]
CC_TOLD = 'out=other\nwifi=1\nbton=0\nairplay=1\ncar=0\nsmart=0\neq=1\nusb=Automatic\nbright=40\nvol=30\nvolmax=33\ncable=0\n'


def cc_told(work, text=CC_TOLD):
    told = pathlib.Path(tempfile.mkdtemp(dir=work))/'told'
    told.write_text(text)
    return told


def control_center(binary, work, home):
    """Control Center (ui/page_control.c) as demo's two-column sheet (docs/oled-design.md#control-center): six circles lit
    as demo says its switches stand (the told file, patch/control_center.c q2ui_cc_state), Now Playing, two pill sliders,
    the USB row while a cable is in, the grab bar. The wheel's ring is not there on opening; the first tick shows it on
    Wi-Fi without moving, and it goes 5 s after the last input. Centre flips a switch down q2ui's own pipe, at once."""
    good = True
    told = cc_told(work)
    lines = ['rest', 'tick 2', 'rest', 'hold return', 'rest', 'shot @open.ppm', 'tick 1', 'run 100', 'shot @ring.ppm', 'key centre',
             'run 100', 'shot @flipped.ppm', 'tick 1', 'run 100', 'key centre', 'run 5200', 'shot @gone.ppm']
    # any exit: a fault that has Centre land on a page of demo's is these checks' to report
    trace, pics, stats, (sent, _, _), said = script(binary, work, 60, lines, *home, '--told', told, code=None, queue=True, ctl=True)
    p = pics['open']
    lit = [p.at(x + 15, y) for x, y in CIRCLES]
    good &= check('Return held opens the sheet: the toggles block, Wi-Fi, AirPlay and EQ lit as demo says, Bluetooth, Car '
                  'and Smart Wi-Fi off', p.at(25, 100) == RAISED and lit == [ACCENT, OFF, ACCENT, OFF, OFF, ACCENT], f'{p.at(25, 100)} {lit}')
    good &= check('Now Playing beside it, a grey square for no cover, and no ring anywhere on opening',
                  p.at(300, 45) == RAISED and p.at(226, 76) == OFF and p.at(87, 68) == RAISED, f'{p.at(300, 45)} {p.at(226, 76)} {p.at(87, 68)}')
    good &= check("the sliders fill #E5E5EA to demo's levels, Brightness 40, Volume 30, on #3A3A3C",
                  [p.at(230, 181), p.at(262, 181), p.at(225, 229), p.at(245, 229)] == [FILL, OFF, FILL, OFF],
                  str([p.at(230, 181), p.at(262, 181), p.at(225, 229), p.at(245, 229)]))
    good &= check('no cable, no USB row; the grab bar on the foot', p.at(100, 277) == (0, 0, 0) and p.at(187, 311) == GRAB,
                  f'{p.at(100, 277)} {p.at(187, 311)}')
    ring = pics['ring'].at(87, 68)
    good &= check("the first tick shows the white ring on Wi-Fi and does not move", ring == (255, 255, 255) and
                  trace[-1]['sel'] == 1 and any(t['sel'] == 0 and t.get('ring') == 1 for t in trace), str(ring))
    good &= check("Centre on Wi-Fi turns its circle off at once, before demo says so", pics['flipped'].at(81, 68) == OFF,
                  str(pics['flipped'].at(81, 68)))
    good &= check("Wi-Fi goes off, then the next stop, Bluetooth, on, each down q2ui's own pipe and none down the queue",
                  said == ['set wifi 0', 'set bt 1'] and sent == [], f'{said} {sent}')
    good &= check('the ring goes 5 s after the last input', trace[-1]['ring'] == 0 and pics['gone'].at(153, 68) == RAISED,
                  f"{trace[-1]['ring']} {pics['gone'].at(153, 68)}")
    trace, _, _, (sent, _, _) = script(binary, work, 60, lines, *home, '--told', told, queue=True)
    good &= check('with no pipe (q2ui not started by demo) a switch sends nothing', sent == [], str(sent))
    # Bluetooth flipped while its stack is still starting (about 3 s on a Q2): demo queues the flip and says btbusy=1
    # until the stack is up and the flip done (patch/control_center.c q2ui_cc_set); a demo that slow stands in here, its
    # word unchanged for 3 s. The circle shows the flip all that time, and lets go after WANT_HOLD_US only once demo is
    # not busy and still says otherwise.
    walk = ['rest', 'hold return', 'rest', 'tick 1', 'run 50', 'tick 1', 'run 50', 'key centre', 'run 3000', 'shot @late.ppm']
    bt = (CIRCLES[1][0] + 15, CIRCLES[1][1])
    for busy, want in ((1, OFF), (0, ACCENT)):
        slow = cc_told(work, CC_TOLD.replace('bton=0', 'bton=1') + ('btbusy=1\n' if busy else ''))
        _, pics, _, (sent, _, _), said = script(binary, work, 60, walk, *home, '--told', slow, queue=True, ctl=True)
        good &= check('Bluetooth flipped off while demo is busy starting its stack stays off on the sheet 3 s on' if busy else
                      'not busy, a flip demo never takes is let go after 2 s', said == ['set bt 0'] and pics['late'].at(*bt) == want,
                      f"{said} {pics['late'].at(*bt)}")
    # the stops that open a page: AirPlay by Centre, the USB row (only with a cable in) by Centre, and the toggles held
    cable = cc_told(work, CC_TOLD.replace('cable=0', 'cable=1'))
    asks = []
    for ticks, key, told_file in ((2, 'key centre', told), (9, 'key centre', cable), (5, 'hold centre', told), (3, 'hold centre', told)):
        walk = ['rest', 'hold return', 'rest', 'tick 1', 'run 50', f'tick {ticks}', 'run 50', 'shot @at.ppm', key, 'run 100']
        _, pics, _, (sent, _, d) = script(binary, work, 60, walk, *home, '--told', told_file, code=3, queue=True)
        asks.append(((d/'ask').read_text().strip() if (d/'ask').exists() else '', sent))
        if ticks == 9:
            u = pics['at']
            good &= check('with a cable in, the USB row under the blocks, ringed white 2 px wide 5 px out when the wheel is on it',
                          u.at(100, 277) == RAISED and u.at(24, 277) == (255, 255, 255), f'{u.at(100, 277)} {u.at(24, 277)}')
    good &= check("AirPlay's Centre, the USB row's Centre, EQ held and Car held each open demo's page for it",
                  asks == [('systemset/netservice_page', []), ('usbpick_page', []), ('playset/equalizer_page', []), ('carremote_page', [])], str(asks))
    rows = {}
    for name, ticks in (('wifi', 0), ('smart', 4), ('bt', 1)):
        walk = ['rest', 'hold return', 'rest', 'tick 1', 'run 50', f'tick {ticks}', 'run 50', 'hold centre', 'rest', 'rows @rows.txt']
        _, _, stats, (sent, _, d) = script(binary, work, 60, walk, *home, '--told', told, queue=True)
        rows[name] = (d/'rows.txt').read_text().splitlines()[:1] if (d/'rows.txt').exists() else []
    good &= check("Wi-Fi and Smart Wi-Fi held open q2ui's Wi-Fi page, Bluetooth held its Bluetooth page",
                  rows == {'wifi': ['Wi-Fi'], 'smart': ['Wi-Fi'], 'bt': ['Bluetooth']}, str(rows))
    return good


def control_center_touch(binary, work, home):
    """Control Center by a finger, as demo's sheet takes one (patch/control_center.c, docs/oled-design.md#control-center):
    a swipe down from the top edge opens it on any page (stock's pull-down: a touch landing above y 31 that goes 20 px
    down), a tap flips a circle or presses the transport, a finger on a slider sets the level where it is, a toggle held
    550 ms opens its settings, the Now Playing block opens Now Playing, and a swipe up closes the sheet."""
    good = True
    told = cc_told(work)
    tops = []
    for walk in (['rest', 'swipe 187 2 187 150 300', 'rest'], ['rest', 'swipe 187 40 187 200 300', 'rest'],
                 ['rest', 'key centre', 'rest', 'swipe 100 5 100 120 200', 'rest']):
        _, _, stats = script(binary, work, 60, walk, *home, '--told', told)
        tops.append(stats['top'])
    good &= check('a finger pulled down from the top edge opens Control Center, on Home and in the Library; one landing '
                  'under the edge does not', tops == ['control', 'home', 'control'], str(tops))
    opened = ['rest', 'swipe 187 2 187 150 300', 'rest']
    walk = opened + ['touch 132 68', 'run 50', 'lift', 'run 100', 'shot @tapped.ppm', 'touch 289 181', 'lift', 'run 100']
    trace, pics, _, (sent, _, _), said = script(binary, work, 60, walk, *home, '--told', told, queue=True, ctl=True)
    good &= check("a tap on Bluetooth turns it on at once down q2ui's pipe; a tap on Brightness 60% along sets 60",
                  said == ['set bt 1', 'set bright 60'] and pics['tapped'].at(147, 68) == ACCENT, f"{said} {pics['tapped'].at(147, 68)}")
    good &= check('touch brings no ring', all(t.get('ring', 0) == 0 for t in trace), '')
    walk = opened + ['touch 200 229', 'move 215 229', 'move 230 229', 'move 260 229', 'run 50', 'lift', 'run 100', 'shot @dragged.ppm']
    _, pics, _, (sent, _, _), said = script(binary, work, 60, walk, *home, '--told', told, queue=True, ctl=True)
    verbs = [line.split(' ', 1)[1] for line in sent]
    good &= check("a finger dragged along Volume sets it where it is, up to demo's top (33), down the queue",
                  verbs and verbs[-1] == 'volume 33' and 'volume 16' in verbs and said == [], f'{verbs} {said}')
    walk = opened + ['touch 271 125', 'lift', 'run 50', 'touch 317 125', 'lift', 'run 50', 'touch 225 125', 'lift', 'run 50']
    _, _, stats, (sent, _, _) = script(binary, work, 60, walk, *home, '--told', told, now=NOW, queue=True)
    verbs = [line.split(' ', 1)[1] for line in sent]
    good &= check('the transport: Play/Pause, Next and Previous by their taps, the sheet staying',
                  verbs == ['toggle', 'next', 'previous'] and stats['top'] == 'control', f"{verbs} {stats['top']}")
    _, _, stats = script(binary, work, 60, opened + ['touch 300 60', 'lift', 'rest'], *home, '--told', told, now=NOW)
    good &= check('a tap on the Now Playing block opens Now Playing', stats['top'] == 'now', stats['top'])
    _, _, _, (_, _, d) = script(binary, work, 60, opened + ['touch 132 200', 'run 700', 'lift', 'run 100'], *home, '--told', told,
                                code=None, queue=True)
    asked = (d/'ask').read_text().strip() if (d/'ask').exists() else ''
    good &= check("EQ held 550 ms by a finger opens demo's EQ page", asked == 'playset/equalizer_page', repr(asked))
    _, _, stats, _, said = script(binary, work, 60, opened + ['touch 132 200', 'run 300', 'lift', 'run 100'], *home, '--told', told,
                                  code=None, queue=True, ctl=True)
    good &= check('a shorter touch on EQ is a tap: it flips EQ off and the sheet stays', said == ['set eq 0'] and stats['top'] == 'control',
                  f"{said} {stats['top']}")
    shut = []
    for swipe in ('swipe 187 300 187 200 200', 'swipe 288 181 288 100 200'):
        _, _, stats, _, said = script(binary, work, 60, opened + [swipe, 'rest'], *home, '--told', told, queue=True, ctl=True)
        shut.append((stats['top'], said))
    good &= check('a swipe up closes the sheet, from the grab bar or over the Brightness slider, which it leaves alone',
                  shut == [('home', []), ('home', [])], str(shut))
    good &= control_center_motion(binary, work, home, told)
    good &= control_center_lift(binary, work, home, told)
    good &= control_center_lift_device(binary, work, home, told)
    good &= control_center_usb(binary, work, home)
    return good


def control_center_motion(binary, work, home, told):
    """Control Center comes down from the top edge (the owner's, 2026-11-27: "control center is not sliding down, it's
    coming in from the side"): pulled by a finger, its foot follows the finger (an interactive transition) and on the
    lift settles open, or back up when let go short of a third of the way moving slowly; Return held drops it from the
    top and Return sends it back up. A finger on a slider has the fill under it each frame (direct manipulation, no
    ease while it is down: the owner's "sliders actually move with the finger vs. trailing to catch up"), measured
    here as input to photon in frames. Two taps on a circle 300 ms apart each flip it."""
    good = True
    grab_at = lambda pic: [y for y in range(0, 320) if pic.at(187, y) == GRAB]
    walk = ['rest', 'shot @home.ppm', 'touch 187 2', 'move 187 30', 'move 187 120', 'run 50', 'shot @at120.ppm', 'move 187 200',
            'run 50', 'shot @at200.ppm', 'lift', 'rest', 'shot @open.ppm']
    _, pics, stats = script(binary, work, 60, walk, *home, '--told', told)
    g120, g200, gopen = grab_at(pics['at120']), grab_at(pics['at200']), grab_at(pics['open'])
    home_px = [pics['home'].at(x, 260) for x in range(20, 160, 20)]  # the list's side: the art pane pans
    good &= check("pulled from the top edge the sheet's foot is under the finger: its grab bar's middle 9 px above it at y 120 and "
                  'at y 200, the page still there below', 111 in g120 and 311 not in g120 and 191 in g200 and 311 not in g200
                  and [pics['at120'].at(x, 260) for x in range(20, 160, 20)] == home_px, f'{g120} {g200}')
    good &= check('let go two thirds down, it settles open, the grab bar on the foot', stats['top'] == 'control' and
                  311 in gopen and len(gopen) <= 5, f"{stats['top']} {gopen}")
    _, pics, stats = script(binary, work, 60, ['rest', 'touch 187 2', 'move 187 30', 'run 200', 'move 187 60', 'run 300', 'lift', 'rest'],
                            *home, '--told', told)
    good &= check('let go a fifth of the way down, moving slowly, it goes back up and the page is left as it was',
                  stats['top'] == 'home', stats['top'])
    trace, pics, _ = script(binary, work, 60, ['rest', 'hold return', 'run 80', 'shot @drop.ppm', 'rest', 'shot @dropped.ppm',
                                              'key return', 'run 80', 'shot @rise.ppm', 'rest'], *home, '--told', told)
    feet = [t['reveal'] for t in trace if 'reveal' in t]
    good &= check('Return held drops it from the top: its foot goes down frame by frame to rest open, and Return sends it '
                  'back up', 311 in grab_at(pics['dropped']) and len(grab_at(pics['dropped'])) <= 5 and 0 < len(grab_at(pics['drop'])) and
                  grab_at(pics['drop'])[0] < 300 and feet and max(feet) == 320 and
                  all(b >= a for a, b in zip(feet[:feet.index(320)], feet[1:feet.index(320) + 1])) and
                  0 < len(grab_at(pics['rise'])) and grab_at(pics['rise'])[0] < 300 and feet[-1] < 320,
                  f"{grab_at(pics['drop'])} {grab_at(pics['rise'])} {feet[:12]} {feet[-3:]}")
    # a finger dragged along Brightness: the fill's end against the finger, frame by frame
    walk = ['rest', 'swipe 187 2 187 150 300', 'rest', 'touch 200 181', 'move 215 181', 'move 230 181', 'move 300 181', 'run 300',
            'lift', 'rest']
    trace, _, _, _, _ = script(binary, work, 60, walk, *home, '--told', told, queue=True, ctl=True)
    want = round((300 - 188) * 1000 / 167)
    asked = next((i for i, t in enumerate(trace) if t.get('finger') == want), None)
    shown = next((i for i, t in enumerate(trace) if i >= (asked or 0) and abs(t.get('fill0', -99) - want) <= 6), None)
    frames = None if asked is None or shown is None else shown - asked
    print(f'     slider input to photon: {frames} frames after the frame that took the move, '
          f'{"-" if frames is None else round((frames + 1) * 16.7, 1)} ms to its flip')
    good &= check('a dragged slider has its fill under the finger in the frame that takes the move (within 1 px)',
                  frames == 0, f'{frames} frames, asked at {asked}, shown at {shown}')
    # two taps on Bluetooth 300 ms apart: each flips it, on and back off
    walk = ['rest', 'swipe 187 2 187 150 300', 'rest', 'touch 132 68', 'lift', 'run 300', 'touch 132 68', 'lift', 'run 100',
            'shot @twice.ppm']
    _, pics, _, _, said = script(binary, work, 60, walk, *home, '--told', told, queue=True, ctl=True)
    good &= check("two taps on Bluetooth 300 ms apart each flip it down q2ui's pipe, on then off, and the circle shows off",
                  said == ['set bt 1', 'set bt 0'] and pics['twice'].at(147, 68) == OFF, f"{said} {pics['twice'].at(147, 68)}")
    return good



def control_center_lift(binary, work, home, told):
    """The open sheet held by a finger (the owner's, 2026-11-28: "control center drag should move WITH finger up and
    down and have a trigger point to collapse"): a drag up or down anywhere on it moves its foot with the finger, in the
    frame that takes the move, and the lift closes it past a third of the way up or on a fast flick up, else it springs
    back open; a tap still acts and a slider dragged sideways is still a slider."""
    good = True
    opened = ['rest', 'hold return', 'rest']
    lines = opened + ['touch 187 250', 'move 187 240', 'move 187 200', 'move 187 150', 'move 187 230', 'move 187 245', 'run 300',
                      'lift', 'rest']
    trace, _, stats, _, said = script(binary, work, 60, lines, *home, '--told', told, queue=True, ctl=True)
    feet = [int(r['reveal']) for r in trace if 'reveal' in r]
    want = [320 - 10, 320 - 50, 320 - 100, 320 - 20, 320 - 5]  # the foot 320 + (finger - 250) after each move
    rest = feet.index(320) if 320 in feet else len(feet)  # open: the drop is over
    lifted = feet[rest:]
    at = next((i for i in range(len(lifted)) if lifted[i:i + len(want)] == want), None)
    good &= check("dragged up and back down, the open sheet's foot is where the finger is in each move's own frame, up and down",
                  at is not None, lifted[:20])
    good &= check('let go a sixth of the way up, held still, it springs back open; the circle under the finger is not flipped',
                  stats['top'] == 'control' and feet[-1] == 320 and said == [], f"{stats['top']} {feet[-3:]} {said}")
    _, _, stats = script(binary, work, 60, opened + ['touch 187 250', 'move 187 200', 'move 187 130', 'run 300', 'lift', 'rest'], *home,
                         '--told', told)
    good &= check('let go more than a third of the way up, held still, it closes', stats['top'] == 'home', stats['top'])
    _, _, stats = script(binary, work, 60, opened + ['touch 187 250', 'move 187 238', 'move 187 226', 'lift', 'rest'], *home,
                         '--told', told)
    good &= check('flicked up fast a tenth of the way, it closes', stats['top'] == 'home', stats['top'])
    _, _, stats = script(binary, work, 60, opened + ['touch 187 250', 'move 187 100', 'run 200', 'move 187 120', 'move 187 140', 'lift', 'rest'], *home,
                         '--told', told)
    good &= check('dragged past the third, then flung back down short of it, it stays open', stats['top'] == 'control', stats['top'])
    trace, _, stats = script(binary, work, 60, opened + ['touch 200 181', 'move 230 181', 'move 300 181', 'lift', 'rest'], *home,
                             '--told', told)
    good &= check('a slider dragged sideways moves its level and the sheet stays put',
                  stats['top'] == 'control' and all(int(r.get('reveal', 320)) == 320 for r in trace[[int(r.get('reveal', 0)) for r in trace].index(320):]),
                  stats['top'])
    return good



def device_strokes(path):
    """A Q2's hyn_ts capture (16-byte input_events: a 32-bit timeval, type, code, value) as strokes, each a list of (ms
    from its start, x, y) upright: x is the panel's ABS_Y, y 319 minus its ABS_X; a finger is ABS_PRESSURE 1 to 0."""
    data = pathlib.Path(path).read_bytes()
    strokes, cur, ax, ay, t0 = [], None, 0, 0, 0
    for i in range(0, len(data) - 15, 16):
        sec, usec, kind, code, value = struct.unpack_from('<IIHHi', data, i)
        ms = sec * 1000 + usec // 1000
        if kind == EV_ABS and code == ABS_X:
            ax = value
        elif kind == EV_ABS and code == ABS_Y:
            ay = value
        elif kind == EV_ABS and code == ABS_PRESSURE:
            if value:
                cur, t0 = [], ms
            elif cur is not None:
                strokes.append(cur)
                cur = None
        elif kind == EV_SYN and cur is not None:
            cur.append((ms - t0, ay, 319 - ax))
    return strokes


def control_center_lift_device(binary, work, home, told):
    """The owner's own drags closing the open sheet, recorded on a Q2 (test/data/ccdrag-20261127.bin; the owner's,
    2026-11-28: "its just closing after i finish drag vs. moving with my thumb"): each starts at the screen's foot
    and goes sideways before it goes up. Replayed at their own times, the sheet's foot is under the finger (320 px
    below where it went down, moved as far as the finger) in the frame of every move once the finger has gone 10 px
    up, and the lift closes it."""
    good = True
    for n, stroke in enumerate([s for s in device_strokes(ROOT/'test/data/ccdrag-20261127.bin') if s[0][2] > 200]):
        lines, t = ['rest', 'hold return', 'rest'], 0
        x0, y0 = stroke[0][1], stroke[0][2]
        lines.append(f'touch {x0} {y0}')
        for ms, x, y in stroke[1:]:
            if ms > t + 1:
                lines.append(f'run {ms - t}')
                t = ms
            lines.append(f'move {x} {y}')
        lines += ['lift', 'rest']
        trace, _, stats = script(binary, work, 60, lines, *home, '--told', told)
        feet = [int(r['reveal']) for r in trace if 'reveal' in r]
        rest = feet.index(320) if 320 in feet else len(feet)
        want = [max(0, 320 + y - y0) for _, _, y in stroke[1:] if y0 - y >= 10]
        moved = [f for f in feet[rest:] if f < 320]
        good &= check(f"the owner's drag {n + 1} up from the foot: the sheet's foot follows the finger move by move, and it closes",
                      want and all(w in moved for w in want) and stats['top'] == 'home', (len(want), want[:5], moved[:8]))
    return good

def control_center_usb(binary, work, home):
    """The USB row (a cable in) inside the glass's rounded corners (oled-design.md#corners: GLASS_R, CORNER_SLACK more for
    text and icons; the owner's, 2026-11-28: "the USB row is currently running off the rounded edge a bit"), at rest, with
    the wheel's ring round it, and through the landing's overshoot."""
    sys.path.insert(0, str(ROOT/'tools'))
    import ipod
    r, slack = ipod.CORNER_R, ipod.CORNER_SLACK
    told = cc_told(work, CC_TOLD.replace('cable=0', 'cable=1').replace('usb=Automatic', 'usb=Ask Every Time'))
    lines = ['rest', 'hold return', 'run 270'] + [f'run 17\nshot @f{k}.ppm' for k in range(20)] + ['rest', 'tick 9', 'run 50', 'shot @ring.ppm']
    _, pics, _ = script(binary, work, 60, lines, *home, '--told', told)
    out = []
    for name, pic in pics.items():
        for y in range(320 - r, 320):
            for x in list(range(0, r)) + list(range(375 - r, 375)):
                cx = r if x < r else 374 - r
                cy = 319 - r
                if (x - cx) ** 2 + (y - cy) ** 2 > (r - slack) ** 2 and pic.at(x, y) != (0, 0, 0):
                    out.append((name, x, y))
    return check("the USB row, its ring and its landing's overshoot stay inside the glass's corners, slack included", not out,
                 out[:6] + [len(out)])

# A Q2's own hyn_ts, recorded from /dev/input/event2 on the owner's Q2 (2026-11-27) while a finger pulled down from the
# screen's top edge: (ms from the first, type, code, value). The panel says a finger only by ABS_PRESSURE 1 and 0, never
# BTN_TOUCH, on its portrait axes: ABS_X from 320 at the upright screen's top edge, ABS_Y across it.
HYN_PULL = [(0, 3, 0, 308), (0, 3, 1, 73), (0, 3, 24, 1), (0, 0, 0, 0), (11, 3, 0, 303), (11, 0, 0, 0), (22, 3, 0, 292),
            (22, 3, 1, 74), (22, 0, 0, 0), (34, 3, 0, 274), (34, 0, 0, 0), (45, 3, 0, 245), (45, 0, 0, 0), (56, 3, 0, 216),
            (56, 0, 0, 0), (68, 3, 0, 180), (68, 0, 0, 0), (78, 3, 24, 0), (78, 0, 0, 0)]


def list_touch(binary, work, home):
    """A finger on a list (ui/list.c list_touch, docs/ui-rewrite.md#the-toolkit): a tap on Home's Library row opens the
    Library and a tap on a song plays it; a drag moves the rows with the finger and, let go fast, flings them on to rest
    on whole rows; a slow one only settles; past the top the rows give and spring back; a still finger held on a song
    opens its hold menu; and a pull down from the status row opens Control Center with no tap on the row under it."""
    good = True
    rows = lambda d, name: [r.split('\t')[0] for r in (d/name).read_text().splitlines()] if (d/name).exists() else []
    # Home's rows from y 40, 32 px each: Library is the first when nothing plays
    _, _, _, (_, _, d) = script(binary, work, 60, ['rest', 'rows @home.txt', 'touch 60 56', 'lift', 'rest', 'rows @after.txt'], *home,
                                queue=True)
    home_rows, after = rows(d, 'home.txt'), rows(d, 'after.txt')
    good &= check('a tap on Home\'s Library row opens the Library', home_rows[:1] == ['Library']
                  and 'Songs' in after and after != home_rows, f'{home_rows[:3]} {after[:3]}')
    # Songs: Shuffle pinned at y 58, the songs from y 90; a tap on the second song (y 138) plays it
    _, _, _, (sent, ids, d) = script(binary, work, 60, ['rest', 'rows @songs.txt', 'touch 150 138', 'lift', 'rest'], queue=True)
    songs = rows(d, 'songs.txt')
    good &= check('a tap on a song plays it', any(' play' in f' {s}' for s in sent), str(sent))
    # a fast drag up 150 px over 100 ms: the rows follow, then fling on and come to rest on whole rows
    trace, _, _ = script(binary, work, 400, ['rest', 'swipe 150 260 150 110 100', 'rest'])
    at_lift = [t['scroll'] for t in trace]
    peak, end = max(at_lift), at_lift[-1]
    good &= check('a fast drag up flings the rows past where the finger left them, to rest on a whole row',
                  end > 160 and end % 32 == 0 and any(120 <= s <= 150 for s in at_lift), f'end {end} trace {at_lift[:12]}')
    trace, _, _ = script(binary, work, 400, ['rest', 'swipe 150 260 150 110 1500', 'rest'])
    end = trace[-1]['scroll']
    good &= check('a slow drag of 150 px settles on the nearest whole row, no fling', end in (128.0, 160.0), str(end))
    trace, _, _ = script(binary, work, 400, ['rest', 'touch 150 120', 'move 150 140', 'move 150 220', 'rest'])
    given = min(t['scroll'] for t in trace)
    trace2, _, _ = script(binary, work, 400, ['rest', 'touch 150 120', 'move 150 140', 'move 150 220', 'lift', 'rest'])
    good &= check('dragged down past the top the rows give, less than the finger, and spring back on the lift',
                  -80 < given < -10 and trace2[-1]['scroll'] == 0, f'{given} {trace2[-1]["scroll"]}')
    _, _, _, (sent, _, d) = script(binary, work, 60, ['rest', 'touch 150 138', 'run 700', 'lift', 'rest', 'rows @menu.txt'], queue=True)
    good &= check('a still finger held on a song opens its hold menu, and plays nothing', rows(d, 'menu.txt')[:2] == ['Play Next', 'Play Last']
                  and not sent, f'{rows(d, "menu.txt")[:2]} {sent}')
    trace, _, _, (sent, _, d) = script(binary, work, 60, ['rest', 'swipe 150 10 150 200 300', 'rest', 'rows @cc.txt'], queue=True)
    good &= check('a pull from the status row opens Control Center, and the list under it neither scrolls nor plays',
                  not sent and all(t['scroll'] == 0 for t in trace if 'scroll' in t), f'{sent}')
    return good


def touch_tuning(binary, work):
    """The finger's three tunings on a list (ui/list.c list_touch), each an option so the owner can compare on a Q2, its
    default the measured behaviour: --touch-slop N, the px a finger goes before the rows follow (10, AWTK's and
    Control Center's); --touch-catchup on, the rows closing the slop's gap after it so they sit under the finger, eased
    over CATCHUP_MS with no overshoot and at once under Reduce Motion (off: they trail it by the slop for the whole
    drag); --edge-give F, the share of the finger the rows follow past either end (0.35). Measured from q2ui's own
    trace: the scroll each frame against the finger's travel the script gave it, a frame (16.7 ms) a move."""
    good = True

    def drag(y0, step, n, *options):
        """touch at (150, y0), then n moves of step px (negative: up), a frame each; per move the finger's travel
        and the rows' (scroll since the touch, signed as the finger's)."""
        lines = ['rest', f'touch 150 {y0}'] + [f'move 150 {y0 + step * (k + 1)}' for k in range(n)]
        trace, _, _ = script(binary, work, 400, lines, *options)
        tail = trace[-(n + 1):]
        s0 = tail[0]['scroll']
        return [(step * (k + 1), -(t['scroll'] - s0)) for k, t in enumerate(tail[1:])]

    def first_moved(moves):
        return next((abs(f) for f, r in moves if r), None)

    for slop, opts in ((10, ()), (4, ('--touch-slop', '4')), (20, ('--touch-slop', '20'))):
        got = first_moved(drag(260, -1, 40, *opts))
        good &= check(f'with {" ".join(opts) or "no option"} the rows first move with the finger {slop + 1} px on',
                      got == slop + 1, f'first moved at {got} px')
    # a steady drag up, 6 px a frame (360 px/s): the trail is the finger's travel less the rows'
    off = [f - r for f, r in drag(260, -6, 30)]
    good &= check('by default the rows trail the finger by the slop for the whole drag (12 px: the move that passed it)',
                  all(t == -12 for t in off[2:]), str(off[:12]))
    on_moves = drag(260, -6, 30, '--touch-catchup', 'on')
    on = [f - r for f, r in on_moves]
    late = next((k for k in range(2, len(on)) if all(abs(t) <= 1 for t in on[k:])), None)
    good &= check('--touch-catchup on closes the gap: the rows under the finger within 80 ms (5 frames) of the slop, '
                  'and stay there', late is not None and late - 1 <= 5, f'trail px {on[:12]}')
    good &= check('--touch-catchup on eases the gap in (no frame jumps it whole) and never overshoots the finger',
                  on[1] == -12 and -12 < on[2] < -0.5 and all(t <= 0.5 for t in on), str(on[:12]))
    rm = [f - r for f, r in drag(260, -6, 30, '--touch-catchup', 'on', '--reduce-motion')]
    good &= check('--touch-catchup on under Reduce Motion jumps the gap at the slop', all(abs(t) <= 0.5 for t in rm[1:]),
                  str(rm[:8]))
    # past the top: Songs at rest is at the top; a drag down 100 px gives 90 px past the slop
    # 0 is today's Vamp: the payload stops a drag at an end (docs/internals.md#list-ends)
    for give, opts in ((0.35, ()), (0.6, ('--edge-give', '0.6')), (0.0, ('--edge-give', '0'))):
        moves = drag(120, 10, 10, *opts)
        r = moves[-1][1]
        good &= check(f'with {" ".join(opts) or "no option"} the rows follow {give} of the finger past the top',
                      abs(r - 90 * give) <= 1, f'rows {r} px for 90 px of finger past the slop')
    return good


def list_touch_device(binary, work, home):
    """List touch through q2ui's own reader (ui/input.c), events as a Q2's panel sends them (ABS_PRESSURE alone, the
    panel's portrait axes: upright (x, y) is ABS_X 319 - y, ABS_Y x): a tap on Home's Library row opens the Library, and
    a drag on Songs moves its rows. The device read of the same is ~/.cache/q2-xfer/q2touch.py tap and drag."""
    good = True

    def stroke(run, points, gap=0.016):
        for k, (x, y) in enumerate(points):
            run.touch.write(event(3, 0, 319 - y) + event(3, 1, x) + (event(3, 24, 1) if not k else b'') + event(0, 0, 0))
            time.sleep(gap)
        run.touch.write(event(3, 24, 0) + event(0, 0, 0))

    run = Run(binary, work, 60, *home, '--clock', '12:00')
    try:
        run.rest()
        stroke(run, [(60, 56)])
        top = run.rest().get('top')
        good &= check("a tap the panel's way on Home's Library row opens the Library", top == 'list', str(top))
    finally:
        run.proc.kill()
        run.proc.wait(timeout=5)
        os.close(run.queue)
    run = Run(binary, work, 400, '--clock', '12:00')
    try:
        run.rest()
        before = run.picture()
        stroke(run, [(150, 260 - 10 * k) for k in range(16)], gap=0.03)
        run.rest()
        after = run.picture()
        changed = sum(shot.pixel(before, x, y) != shot.pixel(after, x, y) for x in range(10, 300, 10) for y in range(100, 280, 4))
        good &= check("a drag the panel's way on Songs moves its rows", changed > 300, str(changed))
    finally:
        run.proc.kill()
        run.proc.wait(timeout=5)
        os.close(run.queue)
    return good


def touch_device(binary, work, home):
    """The touch panel as a Q2's own sends it (HYN_PULL, recorded on one): a finger is ABS_PRESSURE alone, no
    BTN_TOUCH. Replayed through q2ui's reader (ui/input.c), the pull down from the top edge opens Control Center, and
    a tap made the same way (Bluetooth's circle, upright (132, 68): ABS_X 251, ABS_Y 132) flips Bluetooth."""
    good = True
    told = cc_told(work)
    r, w = os.pipe()
    os.set_blocking(r, False)
    run = Run(binary, work, 60, *home, '--told', told, '--ctl', str(w), '--clock', '12:00', fds=(w,))
    os.close(w)

    def send(events):
        t = 0
        for ms, kind, code, value in events:
            if ms > t:
                time.sleep((ms - t) / 1000)
                t = ms
            run.touch.write(event(kind, code, value))
    try:
        run.rest()
        before = run.picture()
        send(HYN_PULL)
        run.rest()
        after = run.picture()
        # the sheet over Home: most of the screen changed (the live stats are written as a list rests, not the sheet)
        changed = sum(shot.pixel(before, x, y) != shot.pixel(after, x, y) for x in range(5, 375, 10) for y in range(40, 320, 10))
        good &= check("the recorded pull down from the top edge opens Control Center over Home", changed > 500, str(changed))
        send([(0, 3, 0, 251), (0, 3, 1, 132), (0, 3, 24, 1), (0, 0, 0, 0), (60, 3, 24, 0), (60, 0, 0, 0)])
        run.rest()
        try:
            said = os.read(r, 4096).decode().split('\n')
        except BlockingIOError:
            said = []
        said = [line for line in said if line and not line.startswith('click ')]
        good &= check("a tap the panel's way on Bluetooth's circle turns it on", said == ['set bt 1'], str(said))
    finally:
        run.proc.kill()
        run.proc.wait(timeout=5)
        os.close(run.queue)
        os.close(r)
    return good


def control_center_sheet(binary, work, home):
    """The sheet's Wi-Fi circle is the link as the status row reads it, its landing springs, Light Mode inks it, and the
    Now Playing block opens Now Playing."""
    good = True
    icons = pathlib.Path(tempfile.mkdtemp(dir=work))
    inks = {'wifi_slash': (200, 0, 0), 'wifi_0': (0, 200, 0), 'wifi_3': (0, 0, 200), 'wifi_x': (200, 200, 0)}
    for name, rgb in inks.items():
        png(icons/f'oled_cc_{name}.png', 22, 22, rgb)
    seen = {}
    for case, text, link in (('off', 'wifi=0\n', None), ('on', 'wifi=1\n', None), ('joined', 'wifi=1\n', 60),
                             ('joined, no internet', 'wifi=1\nnet=0\n', 60), ('joined, switch off', 'wifi=0\n', 60)):
        d = pathlib.Path(tempfile.mkdtemp(dir=work))
        (d/'told').write_text(text)
        opts = ['--told', d/'told', '--icons', icons]
        if link:
            (d/'wifi').write_text('up\n')
            (d/'wireless').write_text(f'Inter-| sta\n face | tus\n wlan0: 0000   {link}.  -40.  -256\n')
            opts += ['--wifi', d/'wifi', '--wireless', d/'wireless']
        _, pics, _ = script(binary, work, 60, ['rest', 'hold return', 'rest', 'shot @cc.ppm'], *home, *opts)
        seen[case] = (pics['cc'].at(66, 68), pics['cc'].at(81, 68))
    want = {'off': (inks['wifi_slash'], OFF), 'on': (inks['wifi_0'], ACCENT), 'joined': (inks['wifi_3'], ACCENT),
            'joined, no internet': (inks['wifi_x'], ACCENT), 'joined, switch off': (inks['wifi_3'], ACCENT)}
    good &= check("the Wi-Fi circle's glyph is the link's (slash off, none on, the fan joined, x with no internet), lit "
                  'whenever joined', seen == want, str(seen))
    told = cc_told(work)
    trace, _, _ = script(binary, work, 60, ['rest', 'hold return', 'rest'], *home, '--told', told)
    land = [t['land'] for t in trace if 'land' in t]
    good &= check('landing open, the blocks overshoot 8 px down, spring back to 2 px short and are still',
                  land and 7.5 <= max(land) <= 8.5 and -2.5 <= min(land) <= -1.5 and land[-1] == 0, f'{max(land, default=0)} {min(land, default=0)}')
    trace, _, _ = script(binary, work, 60, ['rest', 'hold return', 'rest'], *home, '--told', told, '--reduce-motion')
    good &= check('under Reduce Motion they land still', all(t.get('land', 0) == 0 for t in trace), '')
    _, pics, _ = script(binary, work, 60, ['rest', 'hold return', 'rest', 'shot @light.ppm'], *home, '--told', told, '--light')
    p = pics['light']
    good &= check("Light Mode: the block in Raised's light half and the sliders' fill dark, as demo's flip makes them",
                  p.at(25, 100) == (0xe3, 0xe3, 0xe1) and p.at(230, 181) == (0x1a, 0x1a, 0x15), f'{p.at(25, 100)} {p.at(230, 181)}')
    # the sliders: Centre on one gives it the wheel (its ring the accent), clockwise is more (demo's cc_wheel), Centre or
    # Return gives it back
    lines = ['rest', 'hold return', 'rest', 'tick 1', 'run 50', 'tick 6', 'run 50', 'shot @on.ppm', 'key centre', 'run 50', 'shot @grabbed.ppm',
             'tick 2', 'tick -1', 'key centre', 'run 50', 'tick 1', 'run 50', 'key centre', 'run 50', 'tick 5', 'key return', 'run 300',
             'shot @set.ppm', 'tick 1', 'run 50']
    trace, pics, stats, (sent, _, _), said = script(binary, work, 60, lines, *home, '--told', told, queue=True, ctl=True)
    verbs = [line.split(' ', 1)[1] for line in sent]
    good &= check("Brightness, grabbed, goes up two clockwise and down one back down the pipe; Volume, grabbed, clockwise up to demo's top (33) down the "
                  'queue and no further', said == ['set bright 41', 'set bright 42', 'set bright 41'] and
                  verbs == ['volume 31', 'volume 32', 'volume 33'], f'{said} {verbs}')
    good &= check('Return gave Volume back and the sheet stayed; with no cable the next tick stays on Volume, the last stop',
                  trace[-1]['grab'] == 0 and trace[-1]['sel'] == 8 and stats['top'] == 'control', f"{trace[-1]} {stats['top']}")
    rings = (pics['on'].at(186, 181), pics['grabbed'].at(186, 181))
    good &= check('a slider the wheel is on is ringed white, and in the accent once it has the wheel', rings == ((255, 255, 255), ACCENT), str(rings))
    q = pics['set']
    fills = [q.at(250, 181), q.at(262, 181), q.at(240, 229), q.at(250, 229)]
    good &= check('each fill shows the level set at once: Brightness 41, Volume 33', fills == [FILL, OFF, FILL, OFF], str(fills))
    walk = ['rest', 'hold return', 'rest', 'shot @np.ppm', 'tick 1', 'run 50', 'tick 6', 'run 50', 'key centre', 'rest']
    trace, pics, stats = script(binary, work, 60, walk, *home, '--told', told, now=NOW)
    _, ink = pics['np'].ink_y(250, 350, 60, 82)
    good &= check("while something plays, the Now Playing block shows its title and is the stop after EQ; Centre on it "
                  'opens Now Playing', ink > 0 and stats['top'] == 'now', f"{ink} {stats['top']}")
    return good


def wheel_volume(binary, work):
    """The wheel's volume steps by its speed, as demo's (patch/volume.c vol_accel, Rockbox's iPod curve): (speed / 270)^4
    a tick, 1 to 10, the speed measured as demo's wheel thread does (patch/playback.c wheel_speed_sample). The owner's
    report (2026-11-27): q2ui's volume had lost the acceleration demo's has. Control Center's and the lists' sliders step
    the same way."""
    good = True
    seen = {}
    for name, walk in (('slow', ['rest', 'tick 3', 'run 100']), ('fast', ['rest', 'spin 3 1000', 'run 100']),
                       ('400', ['rest', 'spin 1 400', 'run 100']), ('270', ['rest', 'spin 1 270', 'run 100'])):
        _, _, _, (sent, _, _) = script(binary, work, 5, walk, '--page', 'now', now=NOW, queue=True)
        seen[name] = [line.split(' ', 1)[1] for line in sent]
    good &= check("Now Playing's volume: a slow turn 1 a tick, a fast spin 10, 400 degrees a second 5, 270 still 1",
                  seen == {'slow': ['volume 41', 'volume 42', 'volume 43'], 'fast': ['volume 50', 'volume 60', 'volume 70'],
                           '400': ['volume 45'], '270': ['volume 41']}, str(seen))
    levels = {}
    for gap in (0.3, 0.02):
        r = Run(binary, work, 5, '--page', 'now')
        try:
            (r.dir/'now').write_text(NOW)
            r.rest()
            r.sent()
            r.ticks(8, gap)
            time.sleep(0.5)
            got = [int(line.split()[-1]) for line in r.sent() if ' volume ' in f' {line} ']
            levels[gap] = got[-1] if got else None
        finally:
            r.proc.kill()
            r.proc.wait(timeout=5)
            os.close(r.queue)
    good &= check('live, eight ticks spun fast take the volume further than the same eight turned slowly, which go 1 a tick',
                  levels[0.3] == 48 and (levels[0.02] or 0) > 60, str(levels))
    return good


VOL_X0, VOL_Y, VOL_W = 48, 231, W - 96  # Now Playing's volume track (ui/page_now.c BAR_X + VOL_INSET, BAR_Y + 2)
VOL_UNIT = (VOL_W - 4) / 100  # the fill's pixels a volume step (its length BAR_H + (w - BAR_H) * level)


def vol_fill(p):
    """The volume bar's drawn length on Now Playing, in pixels to a tenth: each pixel of the track's middle row counted
    by how far it is from the track's grey to white, so an eased fill's soft end reads between pixels."""
    track = p.at(VOL_X0 + VOL_W - 1, VOL_Y)[0]
    return sum(max(0, min(1, (p.at(x, VOL_Y)[0] - track) / max(1, 255 - track))) for x in range(VOL_X0, VOL_X0 + VOL_W))


def recorded(binary, work, walk, now=NOW):
    """Now Playing over walk with every shown frame saved from its 'record @rec' on: the pictures in order, the volumes
    sent and the folder."""
    box = []

    def before(d):
        (d/'rec').mkdir()
        box.append(d)
    _, _, _, (sent, _, _) = script(binary, work, 5, walk, '--page', 'now', now=now, queue=True, before=before)
    return [Picture(f) for f in sorted((box[0]/'rec').glob('f*.ppm'))], [int(s.split()[-1]) for s in sent if ' volume ' in f' {s} '], box[0]


def vol_shown(p):
    """Now Playing's volume is up: its track starts VOL_INSET in, so the song bar's first 24 px (filled from the left,
    the song under way) are bare, and its track is drawn."""
    return all(max(p.at(x, VOL_Y)) < 30 for x in range(26, 44)) and max(p.at(VOL_X0 + VOL_W - 10, VOL_Y)) > 30


def vol_level_at(x):
    """The level a finger at x sets on Now Playing's volume track (ui/page_now.c vol_at), rounded."""
    return int(min(1, max(0, (x - VOL_X0) / VOL_W)) * 100 + 0.5)


def volume_bar_cap(binary, work):
    """Now Playing's volume stops at the owner's Max Volume, as Control Center's does (demo's told volmax, its vol_cap:
    Max Volume and a Bluetooth device's Volume Limit): the wheel, a drag and a tap all stop there, and the fill is never
    drawn past it. demo (patch/coda_rc_shim.c) and q2playd cap what they are sent anyway, so before this the sound held
    at the cap while the bar ran on past it, and a turn back down sent levels still over it."""
    good = True
    told = cc_told(work)
    now = NOW.replace('volume=40', 'volume=30')
    top = 4 + 33 * VOL_UNIT  # vol_fill reads about 3 px more, the round end's soft pixels; 34 would read 2.75 px further

    def walk(lines):
        box = []

        def before(d):
            (d/'rec').mkdir()
            box.append(d)
        _, _, _, (sent, _, _) = script(binary, work, 5, ['rest'] + lines, '--page', 'now', '--told', told, now=now, queue=True,
                                       before=before)
        pics = [Picture(f) for f in sorted((box[0]/'rec').glob('f*.ppm'))]
        return [int(x.split()[-1]) for x in sent if ' volume ' in f' {x} '], max([vol_fill(p) for p in pics] or [0])

    sent, most = walk(['record @rec', 'tick 6', 'run 400', 'tick -1', 'run 100'])
    good &= check('six ticks up from 30 stop at Max Volume (33), and one back down goes under it', sent == [31, 32, 33, 33, 33, 33, 32] and most < top + 4,
                  f'{sent}, the fill at most {most:.1f} px (33 is {top:.1f} and its end)')
    sent, most = walk(['tick 1', 'run 200', 'record @rec', 'swipe 150 231 372 231 300', 'run 100'])
    good &= check('a drag past the end of the bar stops at Max Volume, the fill with it', sent[-1:] == [33] and max(sent) == 33 and most < top + 4,
                  f'{sent}, the fill at most {most:.1f} px')
    sent, _ = walk(['tick 1', 'run 200', 'touch 280 231', 'lift', 'run 100'])
    good &= check('a tap past Max Volume on the bar sets Max Volume', sent == [31, 33], str(sent))
    return good


def cc_slider_motion(binary, work):
    """Control Center's Volume slider, grabbed and turned by the wheel, eases to each level over several frames as its
    fill does under a finger's tap, not a step at once: its fill's spring was in shares of the track, where a tick's
    0.01 fell under spring_step's rest test (0.01) on the first frame and landed. Measured from the trace's fill1."""
    told = cc_told(work)
    lines = ['rest', 'hold return', 'rest', 'tick 1', 'run 50', 'tick 7', 'run 50', 'key centre', 'run 200'] + \
        ['tick 1', 'run 150'] * 4
    trace, _, _, (sent, _, _) = script(binary, work, 60, lines, '--page', 'home', '--told', told, queue=True)
    fills = [t['fill1'] for t in trace if 'fill1' in t]
    steps = [b - a for a, b in zip(fills, fills[1:]) if b != a]
    return check("Control Center's Volume, grabbed, eases each wheel tick over several frames, none more than three quarters "
                 'of the step', len(sent) >= 3 and len(steps) > 2 * len(sent) and max(steps or [99]) < 7.5,
                 f'{len(sent)} sent, {len(steps)} frames move: {steps[:16]} (thousandths of the track)')


def volume_unknown(binary, work):
    """A tick on Now Playing before the level is known is dropped, never applied to a default. The level is unknown
    while demo's now file is missing (patch/coda_rc_shim.c unlinks it when Car Remote stops) or says no volume: a
    tick then once took 0 as the level and sent "volume 1" (a Q2 went from 39 to 10 on a fast first turn). Once the
    file says the level, the next tick is one step from it."""
    def sent_of(now, lines):
        _, _, _, (sent, _, _) = script(binary, work, 5, ['rest'] + lines, '--page', 'now', now=now, queue=True,
                                       before=lambda d: (d/'known').write_text(NOW))
        return [x.split(' ', 1)[1] for x in sent if ' volume ' in f' {x} ']
    quiet = NOW.replace('volume=40\n', '')
    missing, silent = sent_of(None, ['tick 1', 'run 200']), sent_of(quiet, ['tick 1', 'run 200'])
    good = check('a tick with no now file, or one that says no volume, sends no level', missing == [] and silent == [],
                 f'no file {missing}, no volume line {silent}')
    later = sent_of(quiet, ['tick 1', 'run 200', 'plays @known', 'run 50', 'tick 1', 'run 200'])
    return good & check('once the file says the level a tick is a step from it', later == ['volume 41'], str(later))


ABS_SHIM = r"""#define _GNU_SOURCE
#include <dlfcn.h>
#include <linux/input.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
/* EVIOCGABS answered for a FIFO standing in for an evdev device: Q2_ABS is "eventN:CODE:VALUE,...", the value the
 * kernel holds for that axis; every other request goes to the real ioctl */
int ioctl(int fd, unsigned long req, ...) {
    va_list ap;
    va_start(ap, req);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    static int (*real)(int, unsigned long, ...);
    if (!real) real = (int (*)(int, unsigned long, ...))dlsym(RTLD_NEXT, "ioctl");
    const char *seeds = getenv("Q2_ABS");
    if (seeds && (req & ~0x3fUL) == (EVIOCGABS(0) & ~0x3fUL)) {
        char link[64], path[256], dev[32];
        int code = (int)(req & 0x3f), at, value, n;
        snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
        ssize_t len = readlink(link, path, sizeof path - 1);
        if (len > 0) {
            path[len] = 0;
            const char *base = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
            for (const char *s = seeds; sscanf(s, "%31[^:]:%d:%d%n", dev, &at, &value, &n) == 3; s += n + 1) {
                if (!strcmp(dev, base) && at == code) {
                    memset(arg, 0, sizeof(struct input_absinfo));
                    ((struct input_absinfo *)arg)->value = value;
                    return 0;
                }
                if (s[n] != ',') break;
            }
        }
    }
    return real(fd, req, arg);
}
"""


def abs_seeded(binary, work):
    """The input core sends an ABS value only when it changes, so after q2ui restarts, a finger's first sample at an
    axis's last value carries none of it (on a Q2, 2026-11-28: a touch on Now Playing's volume bar read y 319 for a
    whole drag, and the first wheel turn after a restart came in as three fast ticks the wrong way, the volume 39 to
    10). q2ui takes each axis's value from the device when it opens it (EVIOCGABS), here a preloaded ioctl's."""
    shim, src = pathlib.Path(work)/'absseed.so', pathlib.Path(work)/'absseed.c'
    src.write_text(ABS_SHIM)
    subprocess.run(['cc', '-shared', '-fPIC', '-o', shim, src, '-ldl'], check=True)
    env = {**os.environ, 'LD_PRELOAD': str(shim), 'Q2_ABS': 'event3:0:100,event2:0:88,event2:1:150'}
    r = Run(binary, work, 20, env=env, finger=False)
    try:
        # the wheel: down at 100 (no ABS_X, unchanged), then 44 units clockwise: one tick down
        r.wheel.write(event(EV_ABS, ABS_PRESSURE, 1) + event(EV_KEY, BTN_TOUCH, 1) + event(EV_SYN, 0, 0))
        for x in (89, 78, 67, 56):
            time.sleep(0.02)
            r.wheel.write(event(EV_ABS, ABS_X, x) + event(EV_SYN, 0, 0))
        r.wheel.write(event(EV_ABS, ABS_PRESSURE, 0) + event(EV_KEY, BTN_TOUCH, 0) + event(EV_SYN, 0, 0))
        time.sleep(0.3)
        # the panel: a tap at upright (200, 231), its ABS_X (319 - 231 = 88) unchanged and so not sent
        r.touch.write(event(EV_ABS, ABS_Y, 200) + event(EV_ABS, ABS_PRESSURE, 1) + event(EV_SYN, 0, 0))
        time.sleep(0.05)
        r.touch.write(event(EV_ABS, ABS_PRESSURE, 0) + event(EV_SYN, 0, 0))
        log = r.rest().get('input_log', [])
    finally:
        r.proc.kill(), r.proc.wait(timeout=5), os.close(r.queue)
    ticks = [e for e in log if e.startswith('t ')]
    downs = [e.split()[1] for e in log if e.startswith('d ')]
    return check('after a restart, an axis a sample leaves out is the device\'s own value, not 0: a turn from where the '
                 'wheel was is one tick, a tap whose y was unchanged lands at (200, 231)',
                 len(ticks) == 1 and downs == ['200,231'], f'{len(ticks)} ticks, downs {downs}')


def volume_bar_touch(binary, work):
    """The owner's report (2026-11-28): the volume bar Now Playing shows after a wheel turn "is not possible to
    control with touch". While it shows, a finger on it sets the level as Control Center's slider takes one: dragged
    sideways it follows the finger (to 0 and 100 past either end), a tap sets the level where it lands, the bar stays
    while the finger is down and goes VOLUME_SHOW_US after the lift. Its touch target is 36 px tall round the 4 px
    track. Not shown, the same drag is not the volume's, and a drag up or down on it is never the volume's."""
    good = True

    def walk(lines):
        trace, pics, _, (sent, _, _) = script(binary, work, 5, ['rest'] + lines, '--page', 'now', now=NOW, queue=True)
        return [int(x.split()[-1]) for x in sent if ' volume ' in f' {x} '], pics

    up = ['tick 1', 'run 200']  # the bar up at 41
    sent, pics = walk(up + ['swipe 150 231 300 231 300', 'run 100', 'shot @after.ppm'])
    good &= check('a finger dragged along the shown volume bar sets the level under it, sent as it goes, and the bar stays',
                  sent[:1] == [41] and len(sent) > 3 and sent == sorted(sent) and sent[-1] == vol_level_at(300) and vol_shown(pics['after']),
                  f'{sent}, wanted ...{vol_level_at(300)}, shown {vol_shown(pics["after"])}')
    ends = {}
    for name, x in (('right', 372), ('left', 2)):
        sent, pics = walk(up + [f'swipe 150 231 {x} 231 200', 'run 100', 'shot @after.ppm'])
        ends[name] = (sent[-1:], vol_shown(pics['after']))
    good &= check('dragged past either end the volume is 100 and 0, and a drag to the left on it does not open the lyrics',
                  ends == {'right': ([100], True), 'left': ([0], True)}, str(ends))
    sent, pics = walk(['tick 1', 'run 2600', 'shot @tick.ppm', 'run 600', 'shot @tickgone.ppm'])
    good &= check('the bar a tick brings up stays 3 s, as stock\'s volume dialog does (time to reach from the wheel to the '
                  'glass): up 2.6 s after the tick, gone at 3.2 s', vol_shown(pics['tick']) and not vol_shown(pics['tickgone']),
                  f"2.6 s {vol_shown(pics['tick'])}, 3.2 s {vol_shown(pics['tickgone'])}")
    sent, pics = walk(up + ['touch 150 231', 'run 3500', 'shot @held.ppm', 'lift', 'run 2600', 'shot @after.ppm', 'run 600',
                            'shot @gone.ppm'])
    good &= check('a finger held on the bar keeps it up past its 3 s; it goes 3 s after the lift',
                  vol_shown(pics['held']) and vol_shown(pics['after']) and not vol_shown(pics['gone']),
                  f"held {vol_shown(pics['held'])}, 2.6 s after the lift {vol_shown(pics['after'])}, 3.2 s {vol_shown(pics['gone'])}")
    sent, _ = walk(up + ['touch 200 231', 'lift', 'run 100'])
    good &= check('a tap on the bar sets the level where it lands', sent == [41, vol_level_at(200)], f'{sent}, wanted 41, {vol_level_at(200)}')
    sent, _ = walk(up + ['touch 200 216', 'lift', 'run 100'])
    good &= check('the touch target is taller than the drawn bar: a tap 15 px above the track sets the level', sent == [41, vol_level_at(200)], str(sent))
    sent, _ = walk(up + ['touch 200 250', 'lift', 'run 100'])
    good &= check('a tap 19 px below the track is not the volume', sent == [41], str(sent))
    sent, _ = walk(['swipe 150 231 300 231 300', 'run 100'])
    good &= check('with the bar not shown, the same drag over the song bar sends no volume', sent == [], str(sent))
    sent, _ = walk(up + ['swipe 150 231 156 300 200', 'run 100'])
    good &= check('a drag down from the shown bar is not the volume', sent == [41], str(sent))
    return good


def volume_bar_motion(binary, work):
    """The owner's report (2026-11-28): Now Playing's volume bar was "very jumpy, not smooth like" Control Center's
    sliders. Measured frame by frame over a paced turn it held still between ticks and jumped the whole step at each
    (2.7 px a volume step, 8 px at three), and it came up snapped to the new level. It eases now as Control Center's
    fills do (page_control.c LEVEL_EASE): it comes up short of the tick's level and goes on to it over the next frames,
    each tick of a steady turn moves it over several frames, no frame takes more than three quarters of a tick's change,
    and at rest it is the exact picture of its level (as the same level set from elsewhere and settled draws it)."""
    good = True
    walk = ['rest', 'record @rec', 'wheel 60 4', 'wheel lift', 'run 500', 'record off']
    pics, sent, _ = recorded(binary, work, walk)
    fills = [vol_fill(p) for p in pics]
    song = fills[0]  # the song's bar before the first tick
    shown = [f for f in fills if f > song + 20]
    steps = [b - a for a, b in zip(shown, shown[1:])]
    biggest = max([b - a for a, b in zip([40] + sent, sent)] or [0]) * VOL_UNIT
    rim = fills[-1] - (4 + sent[-1] * VOL_UNIT) if sent else 0  # what vol_fill reads past the length: the round end's soft pixels
    good &= check('the volume bar comes up short of the level the tick set and goes on to it on the next frames',
                  len(shown) > 2 and shown[0] < shown[1] < shown[2] and shown[0] < 4 + sent[0] * VOL_UNIT + rim,
                  f'first {[round(f, 1) for f in shown[:3]]} px, sent {sent[:1]}, that level {4 + sent[0] * VOL_UNIT + rim:.1f} px')
    moving = sum(1 for d in steps if abs(d) > 0.05)
    good &= check(f'a steady turn ({len(sent)} ticks) moves the volume bar over several frames a tick, each frame within '
                  "three quarters of a tick's change", len(sent) >= 6 and moving > 2 * len(sent) and max(steps or [0]) < 0.75 * biggest,
                  f'{moving} of {len(steps)} frames move, the largest {max(steps or [0]):.1f} px, a tick up to {biggest:.1f} px; '
                  f'{[round(d, 1) for d in steps[:28]]}')
    # at rest: the same pixels as the level set from elsewhere (the side buttons) and left to settle
    loud = pathlib.Path(work)/'loud-now'
    loud.write_text(NOW.replace('seq=3', 'seq=4').replace('volume=40', f'volume={sent[-1]}'))
    _, pics_b, _ = script(binary, work, 5, ['rest', f'plays {loud}', 'run 1000', 'shot @still.ppm'], '--page', 'now', now=NOW)
    row = lambda p: [p.at(x, y) for y in range(229, 233) for x in range(VOL_X0, VOL_X0 + VOL_W)]  # noqa: E731
    good &= check('at rest after the turn the bar is the exact picture of its level', row(pics[-1]) == row(pics_b['still']),
                  f'{fills[-1]:.1f} px against {vol_fill(pics_b["still"]):.1f} px at volume {sent[-1]}')
    return good


def playing_row(binary, work):
    """The playing song's row (docs/oled-design.md): in a song list the song playing or paused, known by its id (demo's
    now file's id=, never its title), has its title in the accent and four level bars on the right column; Centre on it
    opens Now Playing and sends nothing, the song playing on. Nothing playing, no row is marked."""
    good = True
    probe = folder(work, 60)
    db = sqlite3.connect(probe/'library.db')
    order = [r[0] for r in db.execute('select id from songtable order by name collate nocase, id')]
    k = 3  # row 0 is Shuffle, row 1 the selected first song: the third song plays
    now = NOW.replace('id=5', f'id={order[k - 1]}')
    bars = lambda p: sum(1 for x in range(325, 352) if p.at(x, BAR_H + k * ROW_H + 16) == ACCENT)  # noqa: E731 (across the bars' middle row)
    _, pics, _ = script(binary, work, 60, ['rest', 'shot @list.ppm'], now=now)
    _, idle, _ = script(binary, work, 60, ['rest', 'shot @list.ppm'], now=now.replace('state=1', 'state=0'))
    good &= check("the playing song's row has the level bars in the accent on the right; with nothing playing none",
                  bars(pics['list']) >= 6 and bars(idle['list']) == 0,
                  f"{bars(pics['list'])} {bars(idle['list'])}")
    walk = ['rest', f'tick {k - 1}', 'rest', 'key centre', 'rest']
    _, _, stats, (sent, _, _) = script(binary, work, 60, walk, now=now, queue=True)
    good &= check('Centre on it opens Now Playing and sends no play', stats['top'] == 'now' and sent == [], f"{stats['top']} {sent}")
    _, _, stats, (sent, _, _) = script(binary, work, 60, walk, now=now.replace('state=1', 'state=0'), queue=True)
    good &= check('with nothing playing Centre on the same row plays it', stats['top'] == 'now' and len(sent) == 1, f"{stats['top']} {sent}")
    return good


def fnv64(text):
    h = 0xcbf29ce484222325
    for b in text.encode():
        h = ((h ^ b) * 0x100000001b3) & 0xffffffffffffffff
    return h


def durations(path, seconds):
    """demo's durations cache (patch/durations.c): "Q2DUR2" and its NUL, then a record a file ascending by its path's
    FNV-1a 64 (the key, the file's size, mtime and ns, and its seconds)."""
    recs = sorted((fnv64(p), s) for p, s in seconds.items())
    pathlib.Path(path).write_bytes(b'Q2DUR2\0\0' + b''.join(struct.pack('<QIIIi', k, 1000, 1, 0, s) for k, s in recs))


def layout(text):
    """A script's layout FILE (list.c list_layout_dump), by row: title, detail and length as (x0, x1), the bars' end,
    and the length shown."""
    out = {}
    for line in text.splitlines():
        i, title, detail, length, bars, words = line.split('\t')
        pair = lambda f: tuple(float(v) for v in f.split()) if f != '0.0 0.0' else ()  # noqa: E731 (a part it has not: empty)
        out[int(i)] = (pair(title), pair(detail), pair(length), float(bars), words)
    return out


def song_rows(binary, work, home):
    """Song rows by the Song Artist and Song Length options (docs/oled-design.md#song-rows, [IPOD] SONGARTIST and
    SONGLENGTH as demo writes them): a song's length from a CUE track's start and end or its file's record in demo's
    durations cache, as Now Playing writes one, on the right column of an album's tracks (Albums, the default) or every
    song list (All Lists), or none (Off); the artist inline after the title, on the right column (Right, and Selected
    Row on the selection alone), inline again beside a length, or not at all (Off)."""
    good = True
    d = pathlib.Path(tempfile.mkdtemp(dir=work))
    fixture.make(60, d/'library.db')
    db = sqlite3.connect(d/'library.db')
    order = [r for r in db.execute('select id, fileurl from songtable order by name collate nocase, id')]
    secs = {url: 100 + k for k, (_, url) in enumerate(order)}
    secs[order[0][1]], secs[order[1][1]], secs[order[4][1]], secs[order[5][1]] = 225, 3725, 0, 200
    del secs[order[2][1]]  # no record: no length
    db.execute('update songtable set time = 30, time_end = 100 where id = ?', (order[3][0],))  # a CUE track, 30 s to 100 s
    db.execute('update songtable set time = 20, time_end = 0 where id = ?', (order[5][0],))  # the last of a CUE: to the file's end
    db.commit()
    durations(d/'durations', secs)
    want = ['3:45', '1:02:05', '', '1:10', '', '3:00', '1:46']

    def ran(ini, lines=('rest', 'layout @layout.txt'), *more, now=None):
        (d/'config.ini').write_text('[IPOD]\nLIGHT=0\n' + ini)
        _, _, _, (_, _, folder_) = script(binary, work, 60, list(lines), '--db', d/'library.db', '--durations', d/'durations',
                                          '--config', d/'config.ini', *more, now=now, queue=True)
        return layout((folder_/'layout.txt').read_text()) if (folder_/'layout.txt').exists() else {}

    rows = ran('')
    good &= check('Songs by default: no lengths (Albums), the artist inline after each title',
                  bool(rows) and all(not r[2] for r in rows.values()) and sum(bool(r[1]) for r in rows.values()) >= 5 and
                  all(0 < r[1][0] - r[0][1] < 12 for r in rows.values() if r[1]),
                  str(rows.get(1)))
    rows = ran('SONGLENGTH=1\n')
    got = [rows[i][4] for i in range(1, 8)] if all(i in rows for i in range(1, 8)) else rows
    good &= check("All Lists: Songs' lengths on the right column, a CUE track's by its start and end, none for a file "
                  'with no record or a length of nothing, as Now Playing writes them', got == want, f'{got}')
    good &= check('... the length ends at the right column and the artist stays inline before it',
                  bool(rows) and rows[1][2][1] == 347 and rows[1][1][1] < rows[1][2][0] - 11, str(rows.get(1)))
    rows = ran('SONGARTIST=2\nSONGLENGTH=2\n')
    good &= check('Right: the artist ends at the right column, the title before it',
                  bool(rows) and all(r[1] and r[1][1] > 340 and r[1][0] > r[0][1] for i, r in rows.items() if i), str(rows.get(2)))
    rows = ran('SONGARTIST=2\nSONGLENGTH=1\n')
    good &= check('Right beside a length: inline after the title again',
                  bool(rows and rows[1][1] and rows[1][2]) and rows[1][1][0] - rows[1][0][1] < 12, str(rows.get(1)))
    rows = ran('SONGARTIST=1\nSONGLENGTH=2\n', ('rest', 'layout @layout.txt'))
    after = ran('SONGARTIST=1\nSONGLENGTH=2\n', ('rest', 'tick 1', 'rest', 'layout @layout.txt'))
    good &= check('Selected Row: the artist on the right column of the selected row alone, and it moves with the selection',
                  bool(rows and after and rows[1][1] and after[2][1]) and rows[1][1][1] > 340 and not rows[2][1] and not after[1][1],
                  f'{rows.get(1)} {rows.get(2)} / {after.get(1)} {after.get(2)}')
    rows = ran('SONGARTIST=3\n')
    good &= check('Off: no artist on any row', bool(rows) and all(not r[1] for r in rows.values()), str(rows.get(1)))
    rows = ran('SONGARTIST=9\nSONGLENGTH=7\n')
    good &= check('a value outside an option reads as its default: the artist inline, no lengths',
                  bool(rows and rows[1][1]) and 0 < rows[1][1][0] - rows[1][0][1] < 12 and not rows[1][2], str(rows.get(1)))
    # the playing song beside its length (B), its bars SONG_COL_GAP before it and the title 12 px before them
    now = NOW.replace('id=5', f'id={order[0][0]}')
    rows = ran('SONGLENGTH=1\n', ('rest', 'layout @layout.txt'), now=now)
    good &= check("the playing song's bars stand 12 px before its length, the title ending before them (B)",
                  bool(rows) and rows[1][3] == rows[1][2][0] - 12 and rows[1][0][1] <= rows[1][3] - 16 - 12, str(rows.get(1)))
    # an album's tracks: lengths under the default (Albums), none under Off
    to_album = ['rest', 'key centre', 'rest', 'tick 3', 'rest', 'key centre', 'rest', 'key centre', 'rest', 'layout @layout.txt']
    album = db.execute('select album from songtable order by album collate nocase limit 1').fetchone()[0]
    text = lambda t: '' if t <= 0 else f'{t // 3600}:{t // 60 % 60:02d}:{t % 60:02d}' if t >= 3600 else f'{t // 60}:{t % 60:02d}'  # noqa: E731
    lengths = sorted(text(secs.get(url, 0) - start if time_end <= start else time_end - start)
                     for url, start, time_end in db.execute('select fileurl, time, time_end from songtable where album = ?', (album,)))
    rows = ran('', to_album, *home)
    shown = sorted(r[4] for r in rows.values())
    good &= check("an album's tracks have their lengths by default (Albums)", bool(rows) and any(shown) and shown == lengths[:8],
                  f'{shown} {lengths}')
    rows = ran('SONGLENGTH=2\n', to_album, *home)
    good &= check("... and none under Off", bool(rows) and not any(r[4] for r in rows.values()), str(rows))
    return good


def home_glyphs(binary, work):
    """Home's status glyphs over the art (docs/oled-design.md#status-row): in one ink for the row, white or black by
    the WCAG contrast against the art under them (its top darkened by the pane's vignette), held 0.03 past the bound
    against flicker; a status colour keeps its hue; and in Light Mode too, over a dark cover, white. Also Home's
    eighth row standing under the seventh, fading into the screen's foot."""
    good = True
    power = pathlib.Path(tempfile.mkdtemp(dir=work))
    (power/'battery').mkdir()
    (power/'battery/status').write_text('Discharging\n')

    def charge(level, rgb, light='0'):
        (power/'battery/capacity').write_text(f'{level}\n')
        cover = pathlib.Path(tempfile.mkdtemp(dir=work))/'cover.png'
        png(cover, 300, 300, rgb)
        ini = cover.parent/'config.ini'
        ini.write_text(f'[IPOD]\nLIGHT={light}\n')
        _, pics, _ = script(binary, work, 60, ['rest', 'shot @home.ppm'], '--page', 'home', '--cover', cover, '--power', power,
                            '--config', ini, now=NOW)
        return pics['home'].at(293 if level > 30 else 288, 22), pics['home']  # inside the charge's fill
    WHITE, BLACK, RED = (255, 255, 255), (0, 0, 0), (0xff, 0x45, 0x3a)
    over_white, _ = charge(60, (255, 255, 255))
    over_dark, home = charge(60, (20, 20, 30))
    good &= check("over a white cover the battery's charge is black, over a dark one white", over_white == BLACK and over_dark == WHITE,
                  f'{over_white} {over_dark}')
    light, _ = charge(60, (20, 20, 30), '1')
    good &= check('in Light Mode over a dark cover the glyphs are white too', light == WHITE, str(light))
    low, _ = charge(12, (255, 255, 255))
    good &= check('a low charge stays red over the art, whatever the ink', low == RED, str(low))
    # the eighth row (Old Menus, with something playing the ninth) under the seventh, fading into the foot
    ink = lambda y: max(max(home.at(x, y)) for x in range(24, 150))  # noqa: E731
    good &= check("Home's eighth row stands under the seventh and fades into the screen's foot",
                  ink(280) > 60 and ink(280) < 255 and ink(300) < ink(280) and ink(314) == 0, f'{ink(280)} {ink(300)} {ink(314)}')
    # held against flicker: a cover between the bounds keeps the ink the row had, black from white and white from dark
    d = folder(work, 60)
    (d/'now').write_text(NOW)
    (d/'input').mkdir()
    for k in (1, 2, 3):
        os.mkfifo(d/'input'/f'event{k}')
    os.mkfifo(d/'cmdq')
    cover = d/'cover.png'
    (power/'battery/capacity').write_text('60\n')

    def cover_now(rgb):
        png(d/'next.png', 300, 300, rgb)
        (d/'next.png').rename(cover)
        time.sleep(1.5)
        return shot.pixel(run.picture(), 293, 22)
    png(cover, 300, 300, (255, 255, 255))
    run = Run(binary, work, 60, '--page', 'home', '--cover', cover, '--power', power, '--clock', '12:00', at=d)
    try:
        run.rest()
        seen = [shot.pixel(run.picture(), 293, 22), cover_now((218, 218, 218)), cover_now((20, 20, 30)), cover_now((218, 218, 218))]
        good &= check('a grey cover between the bounds keeps black after white and white after dark',
                      seen == [BLACK, BLACK, WHITE, WHITE], str(seen))
    finally:
        run.proc.kill()
        run.proc.wait(timeout=5)
        os.close(run.queue)
    return good


def edit_home(binary, work, home):
    """Home's rows in the user's order with the user's choice of them, demo's Edit Home file (patch/library_edit.c:
    /mnt/data/ringnav-home-order against lr_home "pltgfcqS"; Settings always shown, Playing only while something is
    loaded), Old Menus, q2ui's own, last; Centre held on Home opens Edit Home on its rows, saved as demo saves it. And
    Home's Full layout ([IPOD] HOME 1): the list across the screen from under the status row, no pane."""
    good = True

    def run(lines, saved=None, ini='', now=None, *more):
        d = pathlib.Path(tempfile.mkdtemp(dir=work))
        order = d/'ringnav-home-order'
        if saved is not None:
            order.write_bytes(saved.encode().ljust(64, b'\0'))
        (d/'config.ini').write_text('[IPOD]\nLIGHT=0\n' + ini)
        _, pics, _, (sent, _, f) = script(binary, work, 60, lines, *home, '--home-order', order, '--config', d/'config.ini', *more,
                                          now=now, queue=True)
        got = order.read_bytes().rstrip(b'\0').decode() if order.exists() else None
        rows = (f/'rows.txt').read_text().splitlines() if (f/'rows.txt').exists() else []
        return rows, got, pics, sent
    every = ['Library', 'Radio', 'Games', 'Folders', 'Cover Flow', 'Search', 'Settings', 'Old Menus']
    rows, _, _, _ = run(['rest', 'rows @rows.txt'])
    good &= check("with no order saved Home's rows are demo's default order, Old Menus last", rows == every, str(rows))
    rows, _, _, _ = run(['rest', 'rows @rows.txt'], '-Sl-tgfcqp')
    good &= check("the saved order: Radio hidden, Settings shown though marked hidden, Old Menus last",
                  rows == ['Settings', 'Library', 'Games', 'Folders', 'Cover Flow', 'Search', 'Old Menus'], str(rows))
    rows, _, _, _ = run(['rest', 'rows @rows.txt'], 'lStgfcqp', now=NOW)
    good &= check('the Playing row in its place in the order while something plays',
                  rows == ['Library', 'Settings', 'Radio', 'Games', 'Folders', 'Cover Flow', 'Search', 'Playing', 'Old Menus'], str(rows))
    rows, _, _, _ = run(['rest', 'rows @rows.txt'], '-plStgfcq', now=NOW)
    good &= check('... and not while the user hides it', 'Playing' not in rows and rows[0] == 'Library', str(rows))
    enter = ['rest', 'down centre', 'hold centre', 'rest']
    rows, got, _, _ = run(enter + ['rows @rows.txt'])
    good &= check('Centre held on Home opens Edit Home on every row of the order, Playing among them, not Old Menus',
                  rows == ['Playing'] + every[:-1] and got is None, f'{rows} {got!r}')
    rows, got, _, _ = run(enter + ['tick 2', 'rest', 'key play', 'rest', 'key return', 'rest', 'rows @rows.txt'])
    good &= check('Play/Pause hides Radio, saved as demo saves it; Return leaves and Home goes without it',
                  got == 'pl-tgfcqS' and rows == [r for r in every if r != 'Radio'], f'{rows} {got!r}')
    rows, got, _, _ = run(enter + ['tick 7', 'rest', 'key play', 'rest', 'key return', 'rest', 'rows @rows.txt'])
    good &= check('Settings cannot be hidden', '-S' not in (got or '') and 'Settings' in rows, f'{rows} {got!r}')
    rows, got, _, _ = run(enter + ['tick 1', 'rest', 'key centre', 'tick 1', 'rest', 'key centre', 'rest', 'key return', 'rest',
                                   'rows @rows.txt'])
    good &= check('Library carried below Radio and put down: saved, and Home in that order',
                  got == 'ptlgfcqS' and rows[:2] == ['Radio', 'Library'], f'{rows} {got!r}')
    # the Full layout
    _, _, split, _ = run(['rest', 'shot @home.ppm'])
    rows, _, full, _ = run(['rest', 'shot @home.ppm', 'rows @rows.txt'], ini='HOME=1\n')
    s, f = split['home'], full['home']
    good &= check('Full: the selection across the screen from y 58, no pane; Split: from y 40 beside the pane',
                  f.platter(300, 74) and f.platter(30, 74) and not f.platter(30, 52) and s.platter(30, 52) and not s.platter(300, 56) and
                  rows == every, f'{f.at(300, 74)} {f.at(30, 52)} {s.at(30, 52)}')
    return good


def album_covers(binary, work, home):
    """Albums' rows lead with their covers (ui/art.c), found as Cover Flow names them; one it has not made shows the
    placeholder. Read in place by a script, and by the worker in a live run."""
    good = True
    probe = folder(work, 60)
    db = sqlite3.connect(probe/'library.db')
    album = db.execute('select album from songtable order by album collate nocase limit 1').fetchone()[0]
    artist = db.execute('select songer from songtable where album = ? order by track, name collate nocase, id', (album,)).fetchone()[0]
    art = pathlib.Path(tempfile.mkdtemp(dir=work))
    png(art/f'{art_key(artist, album):08x}.jpg', 160, 160, (200, 40, 40))  # stb reads it by its bytes
    walk = ['rest', 'key centre', 'rest', 'tick 3', 'rest', 'key centre', 'rest', 'shot @albums.ppm']
    _, pics, _ = script(binary, work, 60, walk, *home, '--art', art)
    p = pics['albums']
    good &= check("the first album's row is led by its cover and the second, with none made, by the placeholder",
                  p.at(44, 84) == (200, 40, 40) and p.at(44, 136) == (0x2c, 0x2c, 0x2e), f'{p.at(44, 84)} {p.at(44, 136)}')
    run = Run(binary, work, 60, *home, '--art', art, '--clock', '12:00')
    try:
        run.rest()
        run.key(KEY_CENTRE)
        run.rest()
        run.ticks(3)
        run.rest()
        run.key(KEY_CENTRE)
        run.rest()
        got = shot.pixel(run.picture(), 44, 84)
        good &= check('live, the worker reads it and the row is drawn again with it', got == (200, 40, 40), str(got))
    finally:  # Home's Return opens no way out: the program is ended
        run.proc.kill()
        run.proc.wait(timeout=5)
        os.close(run.queue)
    # Cover Flow makes its thumbnails after q2ui has looked (a fresh card: demo builds them once its Cover Flow page
    # opens, the emulator's m29 walk): the rows on screen take the cover once it is written, with no key pressed
    late = pathlib.Path(tempfile.mkdtemp(dir=work))
    run = Run(binary, work, 60, *home, '--art', late, '--clock', '12:00')
    try:
        run.rest()
        run.key(KEY_CENTRE)
        run.rest()
        run.ticks(3)
        run.rest()
        run.key(KEY_CENTRE)
        run.rest()
        before = shot.pixel(run.picture(), 44, 84)
        png(late/f'{art_key(artist, album):08x}.jpg', 160, 160, (200, 40, 40))
        time.sleep(4)
        after = shot.pixel(run.picture(), 44, 84)
        good &= check('a cover Cover Flow writes after the row was drawn with the placeholder is drawn within seconds',
                      before == (0x2c, 0x2c, 0x2e) and after == (200, 40, 40), f'{before} then {after}')
    finally:
        run.proc.kill()
        run.proc.wait(timeout=5)
        os.close(run.queue)
    return good


def now_covers(binary, work, home):
    """Now Playing's art is the file demo names for the playing song (cover= in its status file, patch/q2ui_gate.c
    tell, from coverflow.c song_cover_url): the player's embedded picture (/tmp/coverpic.jpg), a folder image or a
    download (/tmp/externpic.jpg), or a card app's cover of a server song's album. None named is the placeholder,
    whatever file the player left from the song before; demo saying nothing leaves --cover's file."""
    good = True
    d = pathlib.Path(tempfile.mkdtemp(dir=work))
    embedded, folder_image, stale = d/'coverpic.png', d/'externpic.png', d/'stale.png'
    png(embedded, 300, 300, (200, 40, 40))  # stb reads them by their bytes, whatever the name
    png(folder_image, 300, 300, (40, 160, 40))
    png(stale, 300, 300, (40, 40, 200))

    def art(told):
        (d/'told').write_text(told)
        _, pics, _ = script(binary, work, 5, ['rest', 'shot @now.ppm'], '--page', 'now', '--cover', stale,
                            '--told', d/'told', now=NOW)
        return pics['now'].at(99, 133)  # the middle of the art's card (ui/page_now.c ART)

    def near(got, rgb):
        return all(abs(a - b) <= 8 for a, b in zip(got, rgb))
    got = art(f'out=other\ncover={embedded}\n')
    good &= check("Now Playing shows the embedded picture demo names, not the player's other file", near(got, (200, 40, 40)), str(got))
    got = art(f'out=other\ncover={folder_image}\n')
    good &= check('... and a folder image or a download the same way', near(got, (40, 160, 40)), str(got))
    got = art('out=other\ncover=\n')
    good &= check("no cover named is the placeholder, not the file a song before left", not near(got, (40, 40, 200)) and
                  not near(got, (200, 40, 40)), str(got))
    got = art('out=other\n')
    good &= check("demo naming none leaves --cover's file", near(got, (40, 40, 200)), str(got))
    # live: the next song's cover named while Now Playing is up is drawn as the file lands
    (d/'told').write_text(f'out=other\ncover={embedded}\n')
    (d/'now').write_text(NOW)
    run = Run(binary, work, 5, *home, '--now', d/'now', '--cover', stale, '--told', d/'told', '--clock', '12:00')
    try:
        run.rest()
        run.key(KEY_CENTRE)  # Home's Playing row
        run.rest()
        before = shot.pixel(run.picture(), 99, 133)
        (d/'told.tmp').write_text(f'out=other\ncover={folder_image}\n')
        (d/'told.tmp').rename(d/'told')
        run.rest()
        after = shot.pixel(run.picture(), 99, 133)
        good &= check("live, demo's new cover is drawn as its file lands", near(before, (200, 40, 40)) and near(after, (40, 160, 40)),
                      f'{before} {after}')
    finally:  # Home's Return opens no way out: the program is ended
        run.proc.kill()
        run.proc.wait(timeout=5)
        os.close(run.queue)
    return good


def routes(binary, work):
    """Ended and started again, q2ui opens the pages it had open, each on its row."""
    good = True
    r = Run(binary, work, 60, '--page', 'home')
    r.rest()
    r.key(KEY_CENTRE)   # Library
    time.sleep(0.6)
    r.ticks(2)          # Artists
    r.key(KEY_CENTRE)
    time.sleep(0.6)
    r.ticks(3)          # the fourth artist
    before = r.rest()
    was = r.picture()
    r.proc.terminate()
    r.proc.wait(timeout=5)
    os.close(r.queue)
    again = Run(binary, work, 60, '--page', 'home', at=r.dir)
    again.rest()
    now = again.picture()
    # below the status row, whose clock may have turned a minute between the two
    same = all(shot.pixel(was, x, y) == shot.pixel(now, x, y) for y in range(BAR_H, 320, 3) for x in range(0, 375, 5))
    good &= check('started again, it is on the page and the row it was ended on', same and before['ticks'] == 5, f"{before['ticks']} ticks")
    again.key(KEY_RETURN)
    time.sleep(0.6)
    again.key(KEY_RETURN)
    time.sleep(0.6)
    home = again.rest()
    good &= check('and Return goes back through the pages under it to Home, which Return does not leave',
                  again.proc.poll() is None and home['frames'] > 0)
    again.proc.terminate()
    again.proc.wait(timeout=5)
    os.close(again.queue)

    # what plays changes while q2ui runs: demo writes its file beside it and renames it into place, and Home shows it
    r = Run(binary, work, 60, '--page', 'home')
    idle = r.rest()
    first = [shot.pixel(r.picture(), x, 40 + 16) for x in range(20, 120)]
    (r.dir/'now.tmp').write_text(NOW)
    os.rename(r.dir/'now.tmp', r.dir/'now')
    time.sleep(0.5)
    playing = r.rest()
    row = [shot.pixel(r.picture(), x, 40 + 16) for x in range(20, 120)]
    good &= check('a song starting while Home is shown puts Playing on its first row, with no key pressed',
                  playing['frames'] > idle['frames'] and row != first, f"{idle['frames']} frames, then {playing['frames']}")
    woke, drew, _ = r.quiet_second(playing)
    good &= check('and Home is then at rest again', woke == 0 and drew == 0, f'{woke} wakes, {drew} frames in 1 s')
    r.proc.terminate()
    r.proc.wait(timeout=5)
    os.close(r.queue)
    return good


def status(binary, work):
    """The status row's glyphs (ui/status.c): the battery by its level and its cable, the play state, Wi-Fi's fan."""
    good = True

    def row(level=None, state='Discharging', wifi=None, now=None):
        d = pathlib.Path(tempfile.mkdtemp(dir=work))
        if level is not None:
            (d/'battery').mkdir()
            (d/'battery/capacity').write_text(f'{level}\n')
            (d/'battery/status').write_text(state + '\n')
        if wifi is not None:
            (d/'operstate').write_text('up\n')
            (d/'wireless').write_text(f'Inter-| sta-|\n face | tus |\n wlan0: 0000   {wifi}.  -50.  -256\n')
        _, pics, _ = script(binary, work, 5, ['rest', 'shot @row.ppm'], '--power', d, '--wifi', d/'operstate', '--wireless', d/'wireless', now=now)
        return pics['row']
    WHITE, GREEN, RED = (255, 255, 255), (0x34, 0xc7, 0x59), (0xff, 0x45, 0x3a)
    none, half = row(), row(50)
    lit = [x for x in range(280, 313) if half.at(x, 22) == WHITE]
    good &= check('with no battery to read, nothing stands at the right of the row', all(none.at(x, 22) == (0, 0, 0) for x in range(230, 320)))
    good &= check("half a charge fills the battery's left half in the text's ink", lit and min(lit) < 292 and 296 < max(lit) < 302, str(lit))
    good &= check('under a fifth it is red, and on a cable green',
                  any(row(12).at(x, 22) == RED for x in range(284, 292)) and any(row(60, 'Charging').at(x, 22) == GREEN for x in range(284, 296)))
    playing, paused = row(50, now=NOW), row(50, now=NOW.replace('state=1', 'state=2'))
    box = lambda p: [(x, y) for y in range(16, 29) for x in range(266, 281) if p.at(x, y) == WHITE]  # noqa: E731
    good &= check('a song playing puts three bars left of the battery, a paused one two wider bars, nothing stopped',
                  len({x for x, _ in box(playing)}) == 6 and len({x for x, _ in box(paused)}) == 6 and box(playing) != box(paused) and not box(half),
                  f'{sorted({x for x, _ in box(playing)})} {sorted({x for x, _ in box(paused)})}')
    # the volume changed from elsewhere (a side button): its level shows in the row for a moment, on a list
    d = pathlib.Path(tempfile.mkdtemp(dir=work))
    (d/'louder').write_text(NOW.replace('volume=40', 'volume=80'))
    _, pics, _ = script(binary, work, 5, ['rest', 'shot @before.ppm', f'plays {d}/louder', 'run 200', 'shot @shown.ppm', 'run 2000', 'shot @after.ppm'], now=NOW)
    bar = lambda p: [x for x in range(150, 226) if p.at(x, 23) == WHITE]  # noqa: E731
    good &= check('a volume change shows its level in the status row, four fifths of the track, and then goes',
                  not bar(pics['before']) and 55 <= len(bar(pics['shown'])) <= 64 and not bar(pics['after']),
                  f"{len(bar(pics['before']))} {len(bar(pics['shown']))} {len(bar(pics['after']))}")
    strong, weak = row(50, wifi=60), row(50, wifi=10)
    fan = lambda p: sum(1 for y in range(16, 29) for x in range(250, 281) if p.at(x, y) == WHITE)  # noqa: E731
    good &= check("Wi-Fi's fan is lit by its signal: all of it strong, its dot alone weak, none when not connected",
                  fan(strong) > fan(weak) * 2 > 0 and fan(half) == 0, f'{fan(strong)} {fan(weak)} {fan(half)}')
    # the bands the signal does not light are the fan's own ink at 30% (iOS's rule), white's 30% over black here: grey
    # 77 inside them, and nothing of another hue
    rest = [weak.at(x, y) for y in range(16, 29) for x in range(250, 281) if weak.at(x, y) not in ((0, 0, 0), WHITE)]
    faint = sum(1 for c in rest if max(abs(v - 77) for v in c) <= 1)
    good &= check("the fan's unlit bands are its ink at 30% (grey 77 on black), no other grey", faint >= 6 and all(len(set(c)) == 1 for c in rest),
                  f'{faint} {sorted(set(rest))[:6]}')
    # tools/art.py STATUS_FAN, the owner's by eye on a Q2 (2026-11-27): up its centre from the apex on row 28, the dot to
    # radius 3, a band from 5 to 7 and one from 9 to 11, 2 px of wholly dark ground between
    lit, dark = (17, 18, 21, 22, 25, 26), (19, 20, 23, 24)  # row 27, the point, is cut by the sector's sides
    # dark: no ink to see, under 3% (the bands' smoothed edges reach a hundredth of a pixel into a gap off the centre)
    centre = [x for x in range(250, 281) if all(strong.at(x, y)[0] >= 200 for y in lit) and all(max(strong.at(x, y)) <= 8 for y in dark)]
    good &= check("the fan's dot and bands are 2 px apart, the gaps dark, up its centre", bool(centre),
                  str([[strong.at(x, y)[0] for y in range(16, 29)] for x in range(250, 281) if strong.at(x, 17)[0] > 100]))
    return good & told(binary, work)


# the status glyphs demo's word draws (tools/art.py status_images), made up here as a colour each, at their boxes' sizes
TOLD_ART = {'status_wired_d': (14, (0, 200, 0)), 'status_noaudio_d': (10, (200, 0, 0)), 'status_bt_d': (9, (0, 0, 200)),  # the ear: never drawn
            'status_btdim_d': (9, (0, 0, 100)), 'status_car_d': (19, (100, 0, 100)), 'status_headphones_d': (14, (200, 200, 0)),
            'keylock_d': (14, (0, 200, 200)), 'status_offline_d': (14, (200, 0, 200)), 'status_wifi_x_d': (16, (100, 100, 0))}


def told(binary, work):
    """What only demo knows for the status row (patch/status_row.c status_row_state, written by q2ui_gate.c to
    /tmp/q2ui.status): where the sound goes, Bluetooth, the lock, a card app's sync and server, Wi-Fi's internet."""
    good = True
    icons = pathlib.Path(tempfile.mkdtemp(dir=work))
    for name, (w, rgb) in TOLD_ART.items():
        png(icons/f'oled_{name}.png', w, 14, rgb)
    for f in range(30):  # the sync arrows' frames, a colour each
        png(icons/f'oled_status_sync_{f}_d.png', 14, 14, (10 + f * 8, 50, 50))
    for f in range(30):  # a download's arrow's frames, a colour each, 10 rows tall to leave its tray (rows 11, 12) clear
        png(icons/f'oled_status_drop_{f}_d.png', 14, 10, (50, 10 + f * 8, 50))

    def row(said, wifi=False):
        d = pathlib.Path(tempfile.mkdtemp(dir=work))
        (d/'battery').mkdir()
        (d/'battery/capacity').write_text('50\n')
        (d/'battery/status').write_text('Discharging\n')
        (d/'told').write_text(''.join(f'{k}={v}\n' for k, v in said.items()))
        if wifi:
            (d/'operstate').write_text('up\n')
            (d/'wireless').write_text(' wlan0: 0000   60.  -50.  -256\n')
        _, pics, _ = script(binary, work, 5, ['rest', 'shot @row.ppm'], '--power', d, '--told', d/'told', '--icons', icons,
                            '--wifi', d/'operstate', '--wireless', d/'wireless')
        return pics['row']
    colour = lambda name: TOLD_ART[name][1]  # noqa: E731
    # the battery's body starts at 285.5, so the slots end at 279, GAP (6) left of it
    wire, ear, other = row({'out': 'wire'}), row({'out': 'none'}), row({'out': 'other'})
    good &= check('wired headphones in their box by the battery; with no output, or any other, nothing there (no deaf ear: '
                  "the owner's, 2026-11-27)",
                  wire.at(272, 22) == colour('status_wired_d') and wire.at(264, 22) == (0, 0, 0) and
                  all(r.at(x, 22) == (0, 0, 0) for r in (ear, other) for x in range(200, 280)),
                  f"{wire.at(272, 22)} {[x for x in range(200, 280) if ear.at(x, 22) != (0, 0, 0)]}")
    rune, dim = row({'out': 'none', 'bt': 'rune'}), row({'out': 'none', 'bt': 'connecting'})
    good &= check('the Bluetooth rune stands by the battery with no output, the slots closing up, and dim while a device connects',
                  rune.at(274, 22) == colour('status_bt_d') and dim.at(274, 22) == colour('status_btdim_d') and
                  rune.at(258, 22) == (0, 0, 0), f'{rune.at(274, 22)} {dim.at(274, 22)} {rune.at(258, 22)}')
    headset = row({'out': 'other', 'bt': 'rune', 'btbatt': 19})
    good &= check("a headset is the rune alone (option A): a level in the word draws no battery beside it",
                  headset.at(274, 22) == colour('status_bt_d') and all(headset.at(x, 22) == (0, 0, 0) for x in range(240, 268)),
                  f'{headset.at(274, 22)} {[x for x in range(240, 268) if headset.at(x, 22) != (0, 0, 0)]}')
    many = row({'out': 'other', 'sync': 2, 'syncpm': 500, 'lock': 1, 'offline': 1})
    arrow = many.at(272, 20)
    good &= check("a download (option A): its arrow over a 12 x 2 tray half filled in Status Blue from the left, the rest the "
                  'ink at 30%; then the padlock, then the cloud',
                  many.at(268, 27) == many.at(268, 28) == (0x21, 0x60, 0xd8) and many.at(276, 27) == many.at(276, 28) and many.at(276, 27) in ((76, 76, 76), (77, 77, 77)) and
                  many.at(272, 29) == (0, 0, 0) and arrow[0] == arrow[2] == 50 and many.at(264, 27) == (0, 0, 0) and
                  many.at(252, 22) == colour('keylock_d') and many.at(233, 22) == colour('status_offline_d'),
                  f'{many.at(268, 27)} {many.at(276, 27)} {many.at(272, 29)} {arrow} {many.at(264, 27)} {many.at(252, 22)} {many.at(233, 22)}')
    crossed = row({'out': 'other', 'net': 0}, wifi=True)
    good &= check('Wi-Fi linked with no internet is the fan crossed out', crossed.at(271, 22) == colour('status_wifi_x_d'), str(crossed.at(271, 22)))
    # the arrows turn while a card app checks its server: a frame of theirs every 33 ms
    d = pathlib.Path(tempfile.mkdtemp(dir=work))
    (d/'told').write_text('out=other\nsync=1\n')
    lines = ['run 300'] + [f'shot @s{k}.ppm\nrun 70' for k in range(6)]  # no rest: the arrows never stop
    _, pics, _ = script(binary, work, 5, lines, '--told', d/'told', '--icons', icons)
    frames = {pics[f's{k}'].at(306, 23) for k in range(6)}  # no battery here: the arrows end at the row's right, 313
    good &= check('the sync arrows turn, a frame of theirs every 33 ms', len(frames) >= 5, str(frames))
    (d/'told').write_text('out=other\nsync=2\nsyncpm=500\n')
    _, pics, _ = script(binary, work, 5, lines, '--told', d/'told', '--icons', icons)
    frames = {pics[f's{k}'].at(306, 20) for k in range(6)}  # the arrow's box ends at the row's right too, 313
    good &= check("a download's arrow falls, a frame of its every 33 ms", len(frames) >= 5, str(frames))
    (d/'told').write_text('out=other\nsync=1\n')
    # and live, where only the loop's own wake-up moves them: both panel pages read, as a page is never at rest
    run = Run(binary, work, 5, '--told', d/'told', '--icons', icons, '--clock', '12:00')
    try:
        seen = set()
        for _ in range(8):
            time.sleep(0.07)
            seen |= {shot.pixel(shot.page(run.dir/'fb', k), 306, 23) for k in (0, 1)}
        good &= check('live, the arrows turn by themselves', len(seen) >= 5, str(len(seen)))
    finally:
        run.end()
    # demo writing the file anew is drawn at once, by the watch of its folder: a live run
    (d/'told').write_text('out=other\n')
    run = Run(binary, work, 5, '--told', d/'told', '--icons', icons, '--clock', '12:00')
    try:
        run.rest()
        before = shot.pixel(run.picture(), 306, 22)
        (d/'told.tmp').write_text('out=wire\n')
        (d/'told.tmp').rename(d/'told')
        after = shot.pixel(run.picture() if run.rest() else b'', 306, 22)
        good &= check("demo's new file is drawn as it lands", before == (0, 0, 0) and after == colour('status_wired_d'), f'{before} {after}')
    finally:
        run.end()
    return good


def panel(binary, work):
    """The panel told to take 24 bits a pixel (ui/panel.c), against a file standing in for the DSI host's registers:
    sent only to a link that reads as the Q2's, only when its FIFOs have room, and never with --panel-mode keep."""
    good = True
    CODING, PKT, HDR, PLD, STATUS = 0x10, 0x3c, 0x6c, 0x70, 0x74

    def run(words, *options):
        d = pathlib.Path(tempfile.mkdtemp(dir=work))
        regs = bytearray(4096)
        for at, value in words.items():
            struct.pack_into('<I', regs, at, value)
        (d/'dsi').write_bytes(regs)
        script(binary, work, 1, ['rest'], '--panel-mem', d/'dsi', *options)
        after = (d/'dsi').read_bytes()
        changed = {at for at in range(0, 4096, 4) if after[at:at + 4] != bytes(regs[at:at + 4])}
        return struct.unpack_from('<I', after, PLD)[0], struct.unpack_from('<I', after, HDR)[0], changed
    q2 = {CODING: 5, PKT: 0x140}
    pld, hdr, changed = run(q2)
    good &= check('the panel is sent COLMOD 0x77 as one DCS long write, and no other register is written',
                  (pld, hdr) == (0x773a, 0x239) and changed == {PLD, HDR}, f'{pld:#x} {hdr:#x} {sorted(changed)}')
    for what, words, options in (('a link that is not the Q2\'s', {CODING: 0, PKT: 0x140}, ()),
                                 ('a line of another length', {CODING: 5, PKT: 0x1e0}, ()),
                                 ('FIFOs that stay full', {**q2, STATUS: 0x0a}, ()),
                                 ('--panel-mode keep', q2, ('--panel-mode', 'keep'))):
        _, _, changed = run(words, *options)
        good &= check(f'with {what} nothing is written', not changed, str(sorted(changed)))
    return good


def early_hup(binary, work):
    """A SIGHUP that comes while q2ui is still starting (q2libd's `sv hup` after its first library write, in Vamp OS) is
    held until the loop runs and then starts it again in place: it neither ends the program nor is lost."""
    d = folder(work, 20)
    proc = subprocess.Popen(base_args(binary, d) + ['--page', 'home'])
    time.sleep(0.005)  # long before the loop: fonts, the library, the panel and input are still opening
    proc.send_signal(signal.SIGHUP)
    try:
        code = proc.wait(timeout=2.5)
    except subprocess.TimeoutExpired:
        code = None
    alive = code is None and (d/'stats.json').exists()
    if code is None:
        proc.kill()
        proc.wait(timeout=5)
    return check('a SIGHUP in the first milliseconds is held until q2ui runs, and does not end it', alive, f'exit {code}')


def reload(binary, work):
    """kill -HUP: q2ui starts itself again in place, the same process, on the pages it had open, with demo's settings
    pipe (--ctl) still open: it has no other way back."""
    pipe = os.pipe()
    r = Run(binary, work, 20, '--page', 'home', '--ctl', str(pipe[1]), fds=pipe[1:])
    os.close(pipe[1])
    end = f'/proc/{r.proc.pid}/fd/{pipe[1]}'
    held = os.path.exists(end)
    r.rest()
    r.key(KEY_CENTRE)  # Library
    time.sleep(0.6)
    r.ticks(1)
    before = r.rest()
    was = r.picture()
    r.proc.send_signal(signal.SIGHUP)
    time.sleep(1.0)
    after = r.rest()
    now = r.picture()
    same = all(shot.pixel(was, x, y) == shot.pixel(now, x, y) for y in range(BAR_H, 320, 3) for x in range(0, 375, 5))
    good = check('SIGHUP starts q2ui again in place: the same process, counting from nothing, on the page and row it had',
                 r.proc.poll() is None and before['ticks'] == 1 and after['ticks'] == 0 and same,
                 f"exit {r.proc.poll()}, ticks {before['ticks']} then {after['ticks']}, same picture {same}")
    kept = os.path.exists(end) and os.readlink(end) == f'pipe:[{os.fstat(pipe[0]).st_ino}]'
    good &= check("demo's settings pipe is open in q2ui before SIGHUP and still after", held and kept, f'{held} {kept}')
    r.hold(KEY_RETURN)  # Control Center, in the program started again
    r.rest()
    r.key(KEY_CENTRE)   # the wheel's ring, on Wi-Fi
    r.rest()
    r.key(KEY_CENTRE)   # its Wi-Fi switch, off as no told file says otherwise
    r.rest()
    os.set_blocking(pipe[0], False)
    try:
        said = [s for s in os.read(pipe[0], 4096).decode().splitlines() if not s.startswith('click ')]  # its settings
    except BlockingIOError:
        said = []
    good &= check("after SIGHUP a Control Center switch still reaches demo down that pipe", said == ['set wifi 1'], str(said))
    r.proc.terminate()
    r.proc.wait(timeout=5)
    os.close(r.queue)
    os.close(pipe[0])
    return good


def swap(binary, work):
    """A newer program put at q2ui's path is what runs after SIGHUP: the path is run again, not the file the process
    was started from (a `vamp ui-push` mounts the new one there)."""
    d = folder(work, 5)
    path = d/'q2ui'
    shutil.copy(binary, path)
    (d/'input').mkdir()
    for k in (1, 3):
        os.mkfifo(d/'input'/f'event{k}')
    proc = subprocess.Popen(base_args(path, d) + ['--input', d/'input'])
    for _ in range(50):  # until it has drawn and come to rest: its loop is where the signal is acted on
        if (d/'stats.json').exists():
            break
        time.sleep(0.1)
    time.sleep(0.3)
    stand_in = d/'q2ui.new'  # stands in for the newer q2ui: it says it ran, with what it was given, and stays
    stand_in.write_text(f'#!/bin/sh\necho "$@" > {d}/ran\nexec sleep 20\n')
    stand_in.chmod(0o755)
    os.rename(stand_in, path)
    proc.send_signal(signal.SIGHUP)
    for _ in range(50):  # up to five seconds: this machine may be busy
        if (d/'ran').exists() and (d/'ran').read_text():
            break
        time.sleep(0.1)
    ran = (d/'ran').read_text() if (d/'ran').exists() else None
    good = check('after SIGHUP the program now at the path runs, in the same process, with the same arguments',
                 ran is not None and '--input' in ran and proc.poll() is None, f'ran: {ran!r}, exit {proc.poll()}')
    proc.kill()
    proc.wait(timeout=5)
    return good


CLOCK_BOX = (62, 14, 64, 18)  # the clock's mark at the minute (ui/status.c INSET, CLOCK_Y, CLOCK_W and its 18 px line)


def at_rest(r, moved):
    """A list at rest draws no frame: none in a quiet second, and none since moved (the stats at the motion's end) but
    the clock's when the minute turned since, which is one frame that draws the clock's box and no more
    (px_drawn_total: a frame's own damage, the page flip's catch-up left out), and changes the screen inside it alone
    (when quiet_second saw the screen before the turn). Its wakes in the quiet second come back with the result, for live()'s own check."""
    woke, drew, minute = r.quiet_second(moved)
    good = check('a list at rest draws no frame', drew == 0 and r.stats()['frames'] == moved['frames'] + (minute[0] if minute else 0),
                 f"{moved['frames']} then {r.stats()['frames']}, {drew} in the quiet second, the minute's {minute}")
    if minute:
        x0, y0, w, h = CLOCK_BOX
        outside = [(x, y) for x, y in minute[1] or [] if not (x0 <= x < x0 + w and y0 <= y < y0 + h)]
        good &= check("the minute's turn at rest is one frame, drawing and changing the clock's box alone",
                      minute[0] == 1 and (minute[1] is None or (minute[1] and not outside)) and minute[2] <= w * h,
                      f'{minute[0]} frames, {minute[2]} px drawn (the box is {w * h}), {len(minute[1] or [])} px changed, '
                      f'{len(outside)} outside the box {outside[:6]}')
    return good, woke


def live_minute(binary, work):
    """live()'s rest check across the minute's turn, made to happen (up to two minutes' wait; not in the default run):
    the list stops at :56, so quiet_second waits over the turn; then it stops at :58 and the check starts at :01, the
    turn's frame drawn before it. Before the check counted the clock's frame apart, the first failed every time ("52
    then 53"), as live() did once in a while; before quiet_second waited on q2ui's clock rather than a fixed window, the
    second failed every time ("0 frames", vd52's first try)."""
    r = Run(binary, work, 300)
    try:
        r.rest()
        time.sleep((56.0 - time.time() % 60) % 60)
        r.ticks(3)
        moved = r.rest()
        good = at_rest(r, moved)[0]
        # the check called just after the turn, its frame already drawn (vd52's "0 frames" under a complete run's
        # load): the list stops before the turn and the check starts at :01
        time.sleep((58.0 - time.time() % 60) % 60)
        r.ticks(3)
        moved = r.rest()
        time.sleep((61.0 - time.time() % 60) % 60)
        return good & at_rest(r, moved)[0]
    finally:
        r.proc.kill()
        r.proc.wait(timeout=5)
        os.close(r.queue)


def fallback_readahead(binary, work):
    """The fallback face (default.ttf) read into the page cache on a thread of its own after the first frame
    (ui/text.c text_readahead): the first glyph a list takes from it no longer waits on the flash (the cold drag after a
    boot, docs/ui-rewrite.md). Its faces are on a disk here, not tmpfs, where every page is in memory always, and
    dropped from the cache first; the stats' fallback_resident (mincore, percent) reads all of it in after a moment.
    The device's root is squashfs, where MADV_WILLNEED reads nothing, so the second run has a preloaded madvise that
    ignores MADV_WILLNEED: the face must still be read in. The stand-in face is padded to default.ttf's size (about
    9.7 MB) and a drag runs while it is read, beside the same drag with the face already in memory: the frames' work
    and spacing are printed for both."""
    disk = pathlib.Path.home()/'.cache/q2-pytest'
    disk.mkdir(parents=True, exist_ok=True)
    fonts = pathlib.Path(tempfile.mkdtemp(dir=disk))
    shim = pathlib.Path(work)/'nowillneed.so'
    src = pathlib.Path(work)/'nowillneed.c'
    src.write_text('#define _GNU_SOURCE\n#include <dlfcn.h>\n#include <stddef.h>\n#include <sys/mman.h>\n'
                   'int madvise(void *a, size_t n, int advice) {\n'
                   '    static int (*real)(void *, size_t, int);\n'
                   '    if (advice == MADV_WILLNEED) return 0; /* squashfs: the hint is taken and nothing is read */\n'
                   '    if (!real) real = (int (*)(void *, size_t, int))dlsym(RTLD_NEXT, "madvise");\n'
                   '    return real(a, n, advice);\n}\n')
    subprocess.run(['cc', '-shared', '-fPIC', '-o', shim, src, '-ldl'], check=True)

    def drop():
        fd = os.open(fonts/'default.ttf', os.O_RDONLY)
        os.fsync(fd)
        os.posix_fadvise(fd, 0, 0, os.POSIX_FADV_DONTNEED)
        os.close(fd)

    def run(n, env=None):
        r = Run(binary, work, n, '--fonts', fonts, '--frame-log', '256', env=env)
        try:
            r.ticks(12, 0.05)  # a drag while the face is read
            first = r.rest()
            time.sleep(1.0)
            r.ticks(1)  # a move so the stats are written again, at the next rest
            return first, r.rest()
        finally:
            r.proc.kill()
            r.proc.wait(timeout=5)
            os.close(r.queue)

    def frames(s):
        work_us = sorted(w for w in s.get('frame_log_work_us', []) if w is not None)
        dt = [d for d in s.get('frame_log_dt_us', []) if d is not None]
        return (f"work median {work_us[len(work_us) // 2] if work_us else '-'} us, max {max(work_us, default='-')} us; "
                f"{sum(d > 25000 for d in dt)} of {len(dt)} frames more than 25 ms after the one before")
    try:
        shutil.copy(ROOT/'assets/fonts/Inter-Regular.ttf', fonts/'inter.ttf')
        shutil.copy(ROOT/'assets/fonts/Inter-Medium.ttf', fonts/'inter-medium.ttf')
        face = (ROOT/'assets/fonts/Inter-Regular.ttf').read_bytes()  # a stand-in: its size is what counts
        (fonts/'default.ttf').write_bytes(face + bytes(9_700_000 - len(face)))
        good = True
        for name, env in (('MADV_WILLNEED honoured', None),
                          ('MADV_WILLNEED ignored, as on squashfs', {**os.environ, 'LD_PRELOAD': str(shim)})):
            drop()
            first, s = run(31 if env is None else 32, env)
            print(f"     {name}: first frame {first['first_frame_ms']} ms; fallback face resident "
                  f"{first.get('fallback_resident')} % at the first rest, {s.get('fallback_resident')} % a few seconds in")
            print(f"     the drag during the read: {frames(first)}")
            good &= check(f'the fallback face is read into memory after the first frame, all of it, off the UI thread ({name})',
                          s.get('fallback_resident') == 100, f"{s.get('fallback_resident')} % resident")
        first, _ = run(33)  # the face in memory already: the same drag with nothing to read
        print(f"     the drag with the face in memory: {frames(first)}")
        return good
    finally:
        shutil.rmtree(fonts)


def input_log(binary, work):
    """The stats' input_log (ui/ui.c input_logged): the last inputs the loop dispatched, each with what took it and the
    top page's trace after it, for reading a gesture on a Q2. A drag along Now Playing's shown volume bar, written as
    a Q2's hyn_ts writes it (tools of the device read, 16 ms a step), sets the volume under the finger, and the log
    shows the finger's down, moves and lift taken by the page with the bar dragging."""
    def finger(x, y):
        return event(EV_ABS, ABS_X, 319 - y) + event(EV_ABS, ABS_Y, x)
    r = Run(binary, work, 5, '--page', 'now')
    try:
        (r.dir/'now').write_text(NOW)
        time.sleep(1.0)
        r.ticks(1)  # the bar shows
        time.sleep(0.3)
        r.touch.write(finger(156, 231) + event(EV_ABS, ABS_PRESSURE, 1) + event(EV_SYN, 0, 0))
        for i in range(1, 9):
            time.sleep(0.016)
            r.touch.write(finger(156 + (300 - 156) * i // 8, 231) + event(EV_SYN, 0, 0))
        time.sleep(0.016)
        r.touch.write(event(EV_ABS, ABS_PRESSURE, 0) + event(EV_SYN, 0, 0))
        time.sleep(0.4)
        r.ticks(1)  # a move so the stats are written, at the next rest
        log = r.rest().get('input_log', [])
        sent = os.read(r.queue, 65536).decode().split()
    finally:
        r.proc.kill()
        r.proc.wait(timeout=5)
        os.close(r.queue)
    touch = [x for x in log if x[0] in 'dmu']
    kinds = ''.join(x[0] for x in touch)
    return check('the input log shows a drag on the volume bar as the page took it: down, moves, lift, the bar dragging',
                 kinds[:1] == 'd' and 'm' in kinds and kinds.endswith('u') and all(' g ' in x for x in touch)
                 and any('vol_touch=2' in x for x in touch) and 'volume' in sent, f'{log[-12:]} {sent[-6:]}')


def live(binary, work):
    good = True
    # the first frame, three ticks, a rest
    r = Run(binary, work, 300)
    first = r.rest()
    good &= check('the first frame shows the platter on the first song', bar_rows(r.picture()) == [1], str(bar_rows(r.picture())))
    good &= check('300 songs were read', first['rows'] == 300, str(first['rows']))
    r.ticks(3)
    moved = r.rest()
    good &= check('three ticks are three rows', moved['ticks'] == 3 and bar_rows(r.picture()) == [4],
                  f"{moved['ticks']} ticks, platter on {bar_rows(r.picture())}")
    # asleep in poll until input or the clock's next minute, which this second is clear of
    rested, woke = at_rest(r, moved)
    good &= rested
    good &= check('a list at rest does not wake', woke == 0, f'{woke} wakes in 1 s')
    r.ticks(-2)
    back = r.rest()
    good &= check('two ticks back are two rows up', bar_rows(r.picture()) == [2], str(bar_rows(r.picture())))
    good &= check('a frame turns only what changed', back['px_turned_per_frame'] < 375 * 320 // 2, str(back['px_turned_per_frame']))
    r.ticks(12)
    paced = r.rest()
    # by CPU time: this machine's other work can hold a frame up, which says nothing of the frame
    good &= check('no frame of twelve glides took a refresh of CPU', paced['cpu_over_budget'] == 0 and paced['frames'] - back['frames'] >= 40,
                  f"{paced['cpu_over_budget']} over, {paced['frames'] - back['frames']} frames, worst draw {paced['draw_us_max']} us")
    code, last = r.end()
    good &= check('Return ends it cleanly', code == 0 and last['ticks'] == 17, f'exit {code}, {last["ticks"]} ticks')

    # the touchscreen read on its own axes: a finger pulled down from the top edge opens Control Center
    r = Run(binary, work, 40)
    r.rest()
    r.swipe([(187, 2 + 10 * k) for k in range(15)])
    time.sleep(1.5)  # the sheet polls the link every second, so it never rests to write its stats: read the panel's pages
    blocks = [shot.pixel(shot.page(r.dir/'fb', k), 25, 100) for k in (0, 1)]
    good &= check('a finger pulled down on the glass from the top edge opens Control Center (its toggles block)',
                  RAISED in blocks, str(blocks))
    r.proc.kill()
    r.proc.wait(timeout=5)
    os.close(r.queue)

    # Centre plays the row through the player's queue: the list is the queue, from the song chosen
    r = Run(binary, work, 40)
    r.rest()
    r.ticks(2)
    r.key(KEY_CENTRE)
    time.sleep(0.4)
    lines, ids = r.sent(), (r.dir/'list').read_text().split() if (r.dir/'list').exists() else []
    want = [row[0] for row in sqlite3.connect(r.dir/'library.db').execute('select id from songtable order by name collate nocase, id')]
    good &= check('Centre on the third song sends one play, from that song, unshuffled',
                  len(lines) == 1 and lines[0].split()[1:] == ['play', '2', '0', '40'], str(lines))
    good &= check("the list it names is every song's id in the list's order", ids == [str(i) for i in want], f'{len(ids)} ids')
    r.key(KEY_RETURN)  # Now Playing, which the play opened, gives the list back
    time.sleep(0.6)
    r.ticks(-3)
    r.key(KEY_CENTRE)
    time.sleep(0.4)
    lines = r.sent()
    good &= check('Centre on Shuffle sends the same list shuffled', len(lines) == 1 and lines[0].split()[1:] == ['play', '0', '1', '40'], str(lines))
    r.key(KEY_RETURN)
    time.sleep(0.6)
    # ended from outside, as demo ends it for a window of its own: the next start opens on the row it rested on
    r.ticks(5)
    r.rest()
    r.proc.terminate()
    r.proc.wait(timeout=5)
    os.close(r.queue)
    again = Run(binary, work, 40, at=r.dir)
    again.rest()
    good &= check('started again, it opens on the row it was ended on', bar_rows(again.picture()) == [5], str(bar_rows(again.picture())))
    # a dark screen: the press that wakes it moves nothing
    light = again.dir/'backlight/panel'
    light.mkdir(parents=True)
    (light/'bl_power').write_text('4\n')
    (light/'brightness').write_text('80\n')
    again.proc.terminate()
    again.proc.wait(timeout=5)
    os.close(again.queue)
    dark = Run(binary, work, 40, at=again.dir)
    dark.rest()
    dark.ticks(2)
    quiet = dark.rest()['ticks']
    (light/'bl_power').write_text('0\n')
    time.sleep(0.6)
    dark.ticks(2)
    lit = dark.rest()['ticks']
    good &= check('with the backlight off the wheel moves nothing; lit again, it does', quiet == 0 and lit == 2, f'{quiet} then {lit} ticks')
    dark.end()

    # a server library's catalogue (docs/server-library.md): its songs are listed with the card's
    cat = pathlib.Path(work)/'catalogue.db'
    db = sqlite3.connect(cat)
    # songtable's columns that are read (servertable has them all: patch/catalogue.c makes it from serverall)
    db.execute('create table servertable(id integer, name, songer, album, track integer, fileurl, time integer, time_end integer, '
               'style, time_create integer)')
    db.executemany("insert into servertable values (?, ?, ?, ?, ?, ?, 0, 0, '', 0)",
                   [(0x40000000 + i, f'Server {i}', 'Artist', 'Album', i + 1, f'http://server/{i}') for i in range(50)])
    db.commit()
    db.close()
    r = Run(binary, work, 300, '--catalogue', cat)
    rows = r.rest()['rows']
    good &= check("a catalogue's 50 songs are listed with the card's 300", rows == 350, str(rows))
    r.end()
    return good


class Client:
    """A connection to q2ui's Q2UI/1 socket (ui/notice.c), its lines read with a time limit."""

    def __init__(self, path, hello=True):
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.connect(str(path))
        self.buf = b''
        if hello:
            self.say('Q2UI/1')
            assert self.line() == 'Q2UI/1 ok'

    def say(self, line):
        self.s.sendall(line.encode() + b'\n')

    def line(self, timeout=3.0):
        """The next line; None when none came in timeout, '' when the connection ended."""
        self.s.settimeout(timeout)
        while b'\n' not in self.buf:
            try:
                got = self.s.recv(4096)
            except socket.timeout:
                return None
            if not got:
                return ''
            self.buf += got
        line, self.buf = self.buf.split(b'\n', 1)
        return line.decode()

    def ask(self, line):
        self.say(line)
        return self.line()

    def close(self):
        self.s.close()


def transcripts(text):
    """A page's conformance blocks (```conformance, or the protocol page's unnamed block under its Conformance
    heading), each a list of (kind, text): '>' sent, '<' the next answer exactly, '<~' the next answer matching, '<*~'
    any number of lines matching (the Vamp API 1 pages' event lines)."""
    out, cur, under = [], None, False
    for line in text.splitlines():
        if line.startswith('## '):
            under = line.startswith('## Conformance')
        if cur is None and (line.strip() == '```conformance' or (under and line.strip() == '```')):
            cur = []
        elif cur is not None and line.strip() == '```':
            out.append(cur)
            cur = None
        elif cur is not None and line:
            kind, _, rest = line.partition(' ')
            if kind in ('<', '<*') and rest.startswith('~ '):
                kind, rest = kind + '~', rest[2:]
            assert kind in ('>', '<', '<~', '<*', '<*~'), line
            cur.append((kind, rest))
    return out


def replay(path, block):
    """One transcript against the socket at path; '' when it held, else the step that differed."""
    c = Client(path, hello=False)
    try:
        for n, (kind, text) in enumerate(block, 1):
            if kind == '>':
                c.say(text)
                continue
            got = c.line()
            if (got != text) if kind == '<' else (got is None or not re.fullmatch(text, got)):
                return f'step {n}: expected {text!r}, said {got!r}'
        return ''
    finally:
        c.close()



VAMP_BRANCH = 'feat/vamp-os-base'
VAMP_PIN_FILE = ROOT/'test/vamp_docs.pin'


def git(*args):
    # safe.directory: the Mac's container (tools/mac/q2env) runs git as a user that does not own the mounted tree
    return subprocess.run(['git', '-c', 'safe.directory=*', *args], cwd=ROOT, capture_output=True, text=True)


def vamp_pin():
    """The feat/vamp-os-base commit test/vamp_docs.pin names: the one the stand-ins below are written against"""
    return next(w for w in (x.split('#')[0].strip() for x in VAMP_PIN_FILE.read_text().splitlines()) if w)


_vamp_missing = []


def vamp_page(name):
    """A Vamp API 1 protocol page (docs/platform/NAME.md) at the pinned commit (test/vamp_docs.pin), not the branch's tip,
    so a push to feat/vamp-os-base changes no result here until the pin is moved with the stand-ins. None, said once,
    when this repository lacks that commit."""
    pin = vamp_pin()
    if git('cat-file', '-e', f'{pin}^{{commit}}').returncode != 0:
        if not _vamp_missing:
            _vamp_missing.append(pin)
            print(f'  (test/vamp_docs.pin names {pin[:12]}, not in this repository: fetch {VAMP_BRANCH} to check the '
                  'stand-ins against its protocol pages)')
        return None
    got = git('show', f'{pin}:docs/platform/{name}.md')
    return got.stdout if got.returncode == 0 else None


def vamp_docs_drift(strict):
    """How far feat/vamp-os-base's tip is past the pin and which of its docs/platform pages differ from the pin's: a
    notice, failing only with --docs-latest (strict), so another branch's push never turns an unrelated change red"""
    pin = vamp_pin()
    have_pin = git('cat-file', '-e', f'{pin}^{{commit}}').returncode == 0
    tip = git('rev-parse', '--verify', '-q', f'{VAMP_BRANCH}^{{commit}}').stdout.strip()
    if not have_pin or not tip:
        print(f'  (vampdocs: {"no " + VAMP_BRANCH if not tip else "the pin " + pin[:12] + " is not"} in this repository: '
              'drift not measured)')
        return not strict
    ahead = int(git('rev-list', '--count', f'{pin}..{tip}').stdout.strip() or 0)
    behind = int(git('rev-list', '--count', f'{tip}..{pin}').stdout.strip() or 0)
    pages = git('diff', '--name-only', pin, tip, '--', 'docs/platform').stdout.split()
    print(f'  vampdocs: pin {pin[:12]}, {VAMP_BRANCH} at {tip[:12]}: {ahead} commit{"" if ahead == 1 else "s"} past it'
          + (f', {behind} of the pin\'s not on it' if behind else '')
          + (f'; pages that differ: {", ".join(p.removeprefix("docs/platform/") for p in pages)}' if pages
             else '; no protocol page differs'))
    return check(f'The pinned Vamp OS docs are {VAMP_BRANCH}\'s latest (test/vamp_docs.pin)', not pages, pages) if strict else True


class Service:
    """A stand-in for one of Vamp OS's services on its socket (docs/platform/README.md's common shape): the hello, an
    answer a line from answers (a command's first word, or the whole command, to its lines; 'ok' otherwise), and a
    command's id lines taken after it when its last word is their count (play, queue); an answer may be a function of
    the command, called for its lines. Every line kept in order. on, given, maps a command's first word to a function
    run before its answer goes (another service's watch line, push).
    hold maps a whole command to a file: its answer waits until that file exists (a script's `told FILE` lets it go,
    30 s at most), each connection is then served on a thread of its own so the next is heard meanwhile, and as each
    held answer goes, at_release() (given) is called and what it returns kept in released. With threads each connection
    has its thread too, so a client's second connection (ui/libask.c play_ask) is heard beside its first. The id lines
    are taken after `play AT SHUFFLE N [from=KIND:NAME]`, `queue next N` and `queue last N` alone (playback.md), and kept in ids for an
    answer that is a function; watch() pushes to the connection that last sent `watch`.
    A Q2LIB/1 stand-in is always threaded: q2ui's ui/api.c holds a connection to it open for the library's watch
    (hello, caps, watch, then only listening), and lines leaves that connection's three out, so a test of what q2ui
    asks of Q2LIB/1 sees its asks alone."""

    def __init__(self, path, proto, answers, hold=None, at_release=None, on=None, threads=False):
        self.proto, self.answers, self.on, self.conn = proto, answers, on or {}, None
        self.said, self.quiet, self.conns = [], set(), 0  # (connection, line) in order; the library watch's connections
        self.ids, self.watcher = [], None
        self.threads = threads or proto == 'Q2LIB/1'
        self.hold, self.at_release, self.released = hold or {}, at_release, []
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.bind(str(path))
        self.s.listen(4)
        threading.Thread(target=self.serve, daemon=True).start()

    def serve(self):
        while True:
            try:
                c, _ = self.s.accept()
            except OSError:
                return
            if self.hold or self.threads:
                threading.Thread(target=self.talk, args=(c,), daemon=True).start()
            else:
                self.talk(c)

    @property
    def lines(self):
        """Every line said to the stand-in in order, the library watch's connection's left out"""
        return [line for k, line in self.said if k not in self.quiet]

    def talk(self, c):
        self.conn = c
        self.conns += 1
        me, mine = self.conns, []
        f = c.makefile('rb')
        try:
            for raw in f:
                line = raw.decode().rstrip('\n')
                self.said.append((me, line))
                mine.append(line)
                if self.proto == 'Q2LIB/1' and mine == ['Q2LIB/1', 'caps', 'watch']:
                    self.quiet.add(me)  # ui/api.c's watch of the library, held open
                if len(mine) == 1 or line.startswith('Q2'):
                    c.sendall(f'{self.proto} ok\n'.encode() if line == self.proto else b'err version\n')
                    continue
                word = line.split(' ')[0]
                self.ids = []
                if word == 'play' and line.split(' ')[1:2] == ['folder']:  # playback.md's `play folder SONG ...`: no lines follow
                    pass
                elif word == 'play' or line.split(' ')[:2] in (['queue', 'next'], ['queue', 'last']):  # playback.md's N id lines
                    for _ in range(int(line.split()[(4 if line.split()[1] == 'paths' else 3) if word == 'play' else -1])):  # play [paths] AT SHUFFLE N [from=...]
                        self.ids.append(f.readline().decode().rstrip('\n'))
                        self.said.append((me, self.ids[-1]))
                if line == 'watch':
                    self.watcher = c
                if line in self.hold:
                    for _ in range(3000):
                        if os.path.exists(self.hold[line]):
                            break
                        time.sleep(0.01)
                    self.released.append(self.at_release() if self.at_release else None)
                out = self.answers.get(line, self.answers.get(word, ['ok']))
                if callable(out):  # an answer that depends on what was said before
                    out = out(line)
                if out and isinstance(out[0], list):  # answers in turn, the last kept
                    out = out.pop(0) if len(out) > 1 else out[0]
                if word in self.on:
                    self.on[word]()
                c.sendall(''.join(x + '\n' for x in out).encode('utf-8', 'surrogateescape'))  # raw bytes as \udcXX
        except OSError:  # the client hung up mid-answer (a question it dropped for a newer one): on to the next
            pass
        finally:  # the client's gone: its descriptor goes too, or a full run holds one per connection
            f.close()
            c.close()

    def push(self, line):
        """A line between answers, as a watch sends one, to the last connection"""
        if self.conn:
            self.conn.sendall((line + '\n').encode())

    def watch(self, line):
        """A watch's line to the connection that asked for it (a client's other connections, its asks, are not)"""
        if self.watcher:
            try:
                self.watcher.sendall((line + '\n').encode())
            except OSError:
                pass

    def close(self):
        """Linux leaves a thread in accept() parked on a socket closed under it, so shutdown wakes serve() first: a
        full run left two such threads a script, and about a thousand of them ran it out of descriptors (EMFILE with
        ten open)."""
        try:
            self.s.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self.s.close()


PLAY_CAPS ='caps play toggle pause resume next previous seek volume stop now watch source focus output rating rate like album click'
PLAY_NOW = 'now title=Alpha%20One%25 artist=Ann album=First state=1 pos=12 len=200 volume=40 id=2'
# the same song in the now file q2playd and demo write (ui/now.c), under another title: Q2PLAY/1's word is taken over it
PLAY_FILE = 'title=File Title\nartist=Ann\nalbum=First\nstate=1\npos=12000\nlen=200\nvolume=40\nid=2\nshuffle=0\nrepeat=0\nhearts=3\nliked=1\n'


def api_play(binary, work):
    """Q2PLAY/1 spoken to directly (ui/api.c) when Vamp OS's services are there: the hello and caps, what plays read
    from its now lines (percent-decoded) and its rating, the verbs a list's song, Now Playing's wheel and heart send
    on the socket as the same verbs demo's queue took, a word caps does not name (mode) still down the FIFO, a long
    list windowed to Q2PLAY/1's 1000, and with --api demo, or no services, nothing on the socket."""
    good = True
    page = vamp_page('playback')
    if page:  # the stand-in speaks as the protocol page says
        blocks = transcripts(page)
        sent = {text.split(' ')[0] for b in blocks for kind, text in b if kind == '>'}
        caps = [text for b in blocks for kind, text in b if kind == '<' and text.startswith('caps ')]
        nows = [text for b in blocks for kind, text in b if kind == '<~' and text.startswith('now ')]
        play_caps = caps[0] if caps else PLAY_CAPS  # the page's own: the service gains words (queue, mode)
        keys = [[part.split('=')[0] for part in r.split(' ')[1:]] for r in nows]
        play_now = PLAY_NOW + ''.join(f' {k}=0' for k in (keys[0] if keys else [])[8:])  # shuffle=, repeat= where it has them
        good &= check("The stand-in's now line has playback.md's now fields, in their order",
                      keys and all(k == [part.split('=')[0] for part in play_now.split(' ')[1:]] for k in keys), keys)
    else:
        print('  (no pinned Vamp OS docs here: the stand-in is not checked against playback.md)')
        sent, play_caps, play_now = None, PLAY_CAPS, PLAY_NOW
    answers = {'caps': [play_caps], 'now': [play_now], 'rating 0': ['rating id=2 stars=3 liked=1']}
    lines = ['api', 'rest', 'tick 2', 'rest', 'key centre', 'api', 'rest', 'run 600',
             'tick 1', 'api', 'run 600',  # the wheel's volume
             'key centre', 'run 600', 'key centre', 'run 600',  # a scrub begun and ended: shuffle's stop
             'key centre', 'run 600',  # shuffle flipped (mode: the FIFO's)
             'tick 1', 'tick 1', 'run 100', 'key centre', 'api', 'run 600']  # the heart
    runs = {}
    for name, opts, vamp in (('vamp', ('--api', 'auto'), True), ('demo', ('--api', 'demo'), True), ('none', ('--api', 'auto'), False)):
        held = {}

        def start(d, vamp=vamp, held=held):
            (d/'vamp').mkdir()
            if vamp:
                held['svc'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', answers)
            else:
                os.rmdir(d/'vamp')
        _, _, stats, (fifo, ids, d) = script(binary, work, 60, lines, '--api-dir', '@vamp', *opts, queue=True, now=PLAY_FILE,
                                              before=lambda d, s=start: s(d))
        svc = held.get('svc')
        runs[name] = (stats, [f.split(' ', 1)[1] for f in fifo], ids, svc.lines if svc else [])
        if svc:
            svc.close()
    return good & api_checks(runs, sent, ' mode ' in play_caps + ' ') & api_window(binary, work, play_caps)


GUEST_CAPS = 'caps status trusted watch on off open close answer stop key name allow leave hotspot forget ask rename'
# guest.md's conformance status, every field in its order; guest_line() changes some
GUEST_IDLE = ('status state=idle enabled=1 name=Test%20Q2 allow=ask leave=resume window=0 guest= mac= trusted=0 code= '
              'countdown=0 new= newmac= in= out=jack outmac= outcodec= title= artist= album= genre= track=0 tracks=0 duration=0 '
              'position=0 status= hotspot=0 hotspot_up=0 hotspot_name=Test%20Q2 hotspot_pass=tulip-river-42 hotspot_ip= '
              'hotspot_clients=0 hotspot_qr=WIFI:T:WPA;S:Test%20Q2;P:tulip-river-42;; source= newsource=')
ALEX = "Alex's%20Pixel"


def guest_line(**fields):
    """GUEST_IDLE with fields changed (their values as they go on the wire)."""
    parts = GUEST_IDLE.split(' ')
    for i, part in enumerate(parts[1:], 1):
        k = part.split('=')[0]
        if k in fields:
            parts[i] = f'{k}={fields.pop(k)}'
    assert not fields, fields
    return ' '.join(parts)


GUEST_ASK = guest_line(state='asking', guest=ALEX, mac='AA:BB:CC:DD:EE:01', code='482913', countdown='30')
GUEST_PLAYS = guest_line(state='playing', guest=ALEX, mac='AA:BB:CC:DD:EE:01', title='Made-Up%20Tune', artist='Some%20Band',
                         status='playing', duration='200000', position='12', **{'in': 'AAC%2044100%20256'})


def guest_play(binary, work):
    """Guest Play over Q2GUEST/1 (ui/guest.c, docs/platform/guest.md): the guest's question on the confirmation card with
    its code and the service's countdown, answered by Centre (Allow Once), Return (Decline) or its own 30 s (Decline);
    a question the service settled taken off the card; the Replace question's Keep and Replace; the guest's Now Playing
    opening as a phone's guest starts, the owner's music paused through Q2PLAY/1 and resumed when the guest goes, Home's
    first row reading Guest Play meanwhile, Centre stopping the guest and its keys going to the guest's phone; a toast
    for each event, Couldn't Connect for a failed pairing; and the status row's guest slot."""
    good = True
    page = vamp_page('guest')
    if page:
        said = [text for b in transcripts(page) for kind, text in b if kind == '<']
        doc_keys = [part.split('=')[0] for part in next(t for t in said if t.startswith('status ')).split(' ')[1:]]
        good &= check("The stand-in's caps and status fields are guest.md's, in their order",
                      GUEST_CAPS in said and doc_keys == [p.split('=')[0] for p in GUEST_IDLE.split(' ')[1:]], doc_keys)
    else:
        print('  (no pinned Vamp OS docs here: the stand-in is not checked against guest.md)')
    keep = os.environ.get('Q2UI_PAGES')  # the pictures for the owner, under this folder
    told = []

    def run(name, status, lines, answers=None, watch=('ok',), now=PLAY_FILE):
        held = {}

        def start(d):
            (d/'vamp').mkdir()
            got = {'caps': [GUEST_CAPS], 'status': [status], 'watch': list(watch),
                   'trusted': ["guest mac=AA:BB:CC:DD:EE:03 ask=0 last=1700000000 name=Sam's%20iPhone", 'ok']}
            got.update(answers or {})
            held['guest'] = Service(d/'vamp/guest.sock', 'Q2GUEST/1', got)
            held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [PLAY_CAPS], 'now': [PLAY_NOW]})
            held['d'] = d
        trace, pics, _ = script(binary, work, 20, lines, '--page', 'home', '--api-dir', '@vamp', now=now, before=start)[:3]
        rows = (held['d']/'rows').read_text() if (held['d']/'rows').exists() else ''
        held['told'] = (held['d']/'told').read_text() if (held['d']/'told').exists() else ''
        for k in ('guest', 'play'):
            held[k].close()
        if keep:
            for pic in pics:
                save_png(pics[pic], pathlib.Path(keep)/f'guest-{name}-{pic}.png')
        text = (held['d']/'trace').read_text()
        told.append(held['told'])
        return text, pics, held['guest'].lines, held['play'].lines, rows

    # Allow Once by Centre; the guest plays; Return to Home, whose first row is Guest Play; Return opens the guest's
    # Now Playing again; its keys; Centre stops the guest
    stopped = guest_line(state='idle')
    text, pics, glines, plines, rows = run('allow', GUEST_ASK, [
        'api', 'run 600', 'shot @ask.ppm', 'key centre', 'api', 'rest', 'shot @np.ppm', 'told @told', 'key return', 'rest', 'rows @rows',
        'key return', 'rest', 'key play', 'key next', 'key prev', 'api', 'key centre', 'api', 'rest', 'shot @toast.ppm'],
        {'answer once': ['ok', GUEST_PLAYS], 'stop': ['ok', 'event what=stopped name=' + ALEX, stopped]})
    frames = text.splitlines()
    asked = [i for i, f in enumerate(frames) if ' notice card=q2ui-' in f]
    good &= check('A guest asking puts the question on the card at once, the code and the countdown drawn on it',
                  bool(asked) and asked[0] < 5 and pics['ask'].at(W // 2, 160) != pics['np'].at(W // 2, 160), asked[:3])
    sent = [g for g in glines if g.split(' ')[0] in ('answer', 'stop', 'key')]
    good &= check('Centre answers Allow Once; Play/Pause, Next and Previous go to the phone; Centre stops the guest',
                  sent == ['answer once', 'key toggle', 'key next', 'key prev', 'stop'], sent)
    np = [f for f in frames if 'guestnp=' in f]
    good &= check("The guest's Now Playing opens as the guest starts, and closes as it goes", bool(np) and 'guestnp=' not in frames[-1]
                  and 'guestnp=' not in [f for f in frames if 'sel=' in f][-1], frames[-1])
    good &= check("While a guest plays to the jack the status row's Bluetooth slot is the guest's phone, no relay",
                  'bt=guest\n' in told[-1] and 'relay=none\n' in told[-1], told[-1][:80])
    good &= check("Home's first row reads Guest Play while a guest plays", rows.splitlines()[:1] and 'Guest Play' in rows.splitlines()[0],
                  rows.splitlines()[:2])
    owner = [p for p in plines if p in ('pause', 'resume', 'toggle')]
    good &= check("The owner's music is paused as the guest starts and resumed as it stops (leave=resume)", owner == ['pause', 'resume'],
                  owner)
    good &= check('The stop is told as a toast', any('toast=on' in f for f in frames[-60:]), frames[-1])
    # Return declines
    text, _, glines, plines, _ = run('return', GUEST_ASK, ['api', 'run 600', 'key return', 'api', 'rest'])
    sent = [g for g in glines if g.startswith('answer')]
    good &= check('Return on the question declines it', sent == ['answer decline'], sent)
    # the card's own 30 s (the service's countdown said 12: the card counts from it) declines
    twelve = GUEST_ASK.replace('countdown=30', 'countdown=12')
    _, pics, early, _, _ = run('timeout', twelve, ['api', 'run 11500', 'shot @late.ppm', 'api'])
    _, _, glines, _, _ = run('timeout2', twelve, ['api', 'run 12500', 'api'])
    sent = [[g for g in lines if g.startswith('answer')] for lines in (early, glines)]
    good &= check("Unanswered, the card answers Decline when the service's countdown (12 s) runs out, not before",
                  sent == [[], ['answer decline']], sent)
    # settled by the service (its watch says idle and timeout at once): off the card, no answer sent, the toast
    text, _, glines, _, _ = run('settled', GUEST_IDLE, ['api', 'run 1000', 'api'],
                                watch=('ok', GUEST_ASK, guest_line(state='idle'), 'event what=timeout name=' + ALEX))
    up = [f for f in text.splitlines() if 'card=q2ui' in f]
    good &= check('A question the service settled is taken off the card at once, unanswered, and told as a toast',
                  not [g for g in glines if g.startswith('answer')] and len(up) < 20
                  and any('toast=on' in f for f in text.splitlines()), f'{len(up)} frames with the card')
    # the Replace question: Keep lit, then Replace by the wheel
    replace = guest_line(state='replace', guest=ALEX, mac='AA:BB:CC:DD:EE:01', new="Sam's%20iPhone", newmac='AA:BB:CC:DD:EE:03',
                         countdown='30')
    _, pics, glines, _, _ = run('replace', replace, ['api', 'run 600', 'shot @replace.ppm', 'tick 1', 'key centre', 'api', 'rest'])
    sent = [g for g in glines if g.startswith('answer')]
    good &= check('The Replace question opens on Keep; the wheel and Centre answer Replace', sent == ['answer replace'], sent)
    # a failed pairing: Couldn't Connect, Try Again opening the window
    text, pics, glines, _, _ = run('failed', GUEST_IDLE, ['api', 'rest', 'shot @failed.ppm', 'key centre', 'api', 'rest'],
                                   watch=('ok', 'event what=failed name=' + ALEX))
    good &= check("A failed pairing opens Couldn't Connect, and its Try Again sends open", 'guestfail=' in text and 'open' in glines,
                  [g for g in glines if not g.startswith(('Q2', 'caps', 'status', 'watch', 'trusted'))])
    return good


# the refusal of a name with one of the four characters the shell and dbus-send would take as other than themselves (ui/guest_set.c)
NAME_CHARS_TOAST = "Names can't use ' \" \\ or `"
SAM = "guest mac=AA:BB:CC:DD:EE:03 ask=0 last=1700000000 name=Sam's%20iPhone"  # guest.md's conformance guest
GUEST_HOT = guest_line(hotspot='1', hotspot_up='1')
BT_PAGE = ['api', 'rest', 'tick 7', 'rest', 'key centre', 'rest', 'tick 1', 'rest', 'key centre', 'api', 'rest']  # Settings > Bluetooth, on its switch
GS_TO_BT = BT_PAGE + ['btrow Guest Play', 'rest']  # ... on Guest Play
_bt_rows = {}


def bt_row(binary, work, label):
    """A script's `btrow LABEL` (script() expands it; q2ui has no such line): the ticks from the Bluetooth page's switch
    to the row titled LABEL, so a row Q2BT/1's caps add above it (Name, selectable once caps say alias) moves no test
    that goes there. One probe run per label, with the services the pages' tests hold (BT_CAPS, no devices, Q2GUEST/1
    idle), ticks down the page a row at a time; the page's trace (its sel=, its frames the ones with relay=) is read
    against the rows file's titles."""
    if label not in _bt_rows:
        held = {}

        def start(d):
            (d/'vamp').mkdir()
            held['guest'] = Service(d/'vamp/guest.sock', 'Q2GUEST/1', {'caps': [GUEST_CAPS], 'status': [GUEST_IDLE],
                                                                       'watch': ['ok'], 'trusted': [SAM, 'ok']})
            held['bt'] = Service(d/'vamp/bt.sock', 'Q2BT/1', {'caps': [BT_CAPS], 'status': [GS_BT]})
            held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [PLAY_CAPS], 'now': [PLAY_NOW]})
            held['d'] = d
        trace = script(binary, work, 20, BT_PAGE + ['rows @bt.txt'] + ['tick 1', 'rest'] * 12, '--page', 'home',
                       '--api-dir', '@vamp', now=PLAY_FILE, before=start, code=None)[0]
        for k in ('guest', 'bt', 'play'):
            held[k].close()
        rows = (held['d']/'bt.txt').read_text().splitlines() if (held['d']/'bt.txt').exists() else []
        sels = []
        for f in trace:
            if 'relay' in f and 'limit' not in f and (not sels or sels[-1] != f['sel']):
                sels.append(f['sel'])
        at = next((i for i, r in enumerate(rows) if r.split('\t')[0] == label), None)
        if at in sels:
            _bt_rows[label] = [f'tick {sels.index(at)}'] if sels.index(at) else []
        else:  # the tests that go there fail on the rows they find; this says why
            print(f'  (btrow: no row {label!r} reached on the Bluetooth page: rows {rows}, selected in turn {sels})')
            _bt_rows[label] = []
    return _bt_rows[label]
GS_ROWS_ON = ['Guest Play', 'Name\tTest Q2', 'Let a Guest Connect', 'Allow', 'Ask Every Time', 'Trusted Guests Only',
              'When a Guest Leaves', 'Resume My Music', 'Stay Paused', 'Trusted Guests', "Sam's iPhone", 'Hotspot\tOff',
              'Guests play through the Q2 to what it plays to.']
GC_QR_X, GC_QR_Y, HS_QR_X, HS_QR_Y = 24, 160, 24, 186  # ui/guest_set.c's codes' corners (QR_PX 86 a side)
BT_OFF_GREY = (0xab, 0xab, 0xab)  # tools/art.py's bttoast_bt_off ink


def qr_sampled(engine, picture, text, x0, y0, side_px=86):
    """Whether the QR code in picture at (x0, y0) is ui/qr.c's code of text, module for module: a dark module black, a light
    one white, at each module's middle (the plate's 2-module quiet zone and whole-pixel modules, patch/ui_kit.c ui_qr's)."""
    rows = subprocess.run([str(engine), '--qr', text], capture_output=True, text=True, timeout=10).stdout.split()
    if not rows:
        return False, 'no code'
    cells = len(rows) + 4
    m = side_px // cells
    off = (side_px - m * cells) // 2
    wrong = [(c, r) for r, row in enumerate(rows) for c, bit in enumerate(row)
             if picture.at(x0 + off + (c + 2) * m + m // 2, y0 + off + (r + 2) * m + m // 2) != ((0, 0, 0) if bit == '1' else (255, 255, 255))]
    return not wrong, f'{len(wrong)} of {len(rows) ** 2} modules wrong, first {wrong[:3]}'


def guest_settings(binary, engine, work):
    """Guest Play's settings (ui/guest_set.c, patch/guest_ui.c's settings pages, docs/platform/guest.md's verbs): the
    Bluetooth page's Guest Play row and its value; the settings' rows on and off, the choices checked as the status line
    says and each row's verb (on|off, allow ask|trusted, leave resume|stay); the rows drawn again when the line changes;
    Let a Guest Connect's open, its ring and code, and close on Done by Centre, Return or a tap; a Trusted Guest's page with
    Ask Before Playing (ask MAC 0|1) and Forget asked on the danger card (forget MAC only at Forget); Hotspot's switch
    (hotspot on|off) and its code while it runs; and Name, Password and Rename opening the letter strip, which Return shuts
    and a second Return leaves, sending nothing (the strip group types on it); and the Bluetooth glyph before "in Bluetooth
    settings" on Let a Guest Connect, in its file's own ink.
    Pictures of each page to $Q2UI_PAGES when set."""
    good = True
    keep = os.environ.get('Q2UI_PAGES')

    seen = {}  # the last run's every trace line, a strip's among them

    def run(name, status, lines, answers=None, bt=GS_BT):
        held = {}

        def start(d):
            (d/'vamp').mkdir()
            got = {'caps': [GUEST_CAPS], 'status': [status], 'watch': ['ok'], 'trusted': [SAM, 'ok']}
            got.update(answers or {})
            held['guest'] = Service(d/'vamp/guest.sock', 'Q2GUEST/1', got)
            held['bt'] = Service(d/'vamp/bt.sock', 'Q2BT/1', {'caps': [BT_CAPS], 'status': [bt]})
            held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [PLAY_CAPS], 'now': [PLAY_NOW]})
            held['d'] = d
            png(d/'oled_bttoast_bt_off.png', 15, 15, BT_OFF_GREY)  # the icons folder is the run's (base_args)
        _, pics, seen['stats'] = script(binary, work, 20, lines, '--page', 'home', '--api-dir', '@vamp', now=PLAY_FILE, before=start,
                                        code=None)[:3]  # any exit: a wrong row may open a page of demo's (exit 3), and the checks say so
        for k in ('guest', 'bt', 'play'):
            held[k].close()
        d = held['d']
        if keep:
            pathlib.Path(keep).mkdir(parents=True, exist_ok=True)
            for pic in pics:
                save_png(pics[pic], pathlib.Path(keep)/f'{name}-{pic}.png')
        rows = {p.stem: p.read_text().splitlines() for p in d.glob('*.txt')}
        frames = [dict(part.split('=', 1) for part in f.split() if '=' in part) for f in (d/'trace').read_text().splitlines()]
        verbs = [g for g in held['guest'].lines[1:] if g.split(' ')[0] not in ('caps', 'status', 'watch', 'trusted')]
        seen['frames'] = frames
        return rows, pics, verbs, [f for f in frames if 'gpage' in f]

    def last(frames, page, **want):
        """The last frame of that page's (1 settings, 2 a Trusted Guest's, 3 Hotspot, 4 Let a Guest Connect) holding want."""
        got = [f for f in frames if f['gpage'] == str(page) and all(f.get(k) == v for k, v in want.items())]
        return got[-1] if got else {}

    def first(frames, page):
        got = [f for f in frames if f['gpage'] == str(page)]
        return got[0] if got else {}

    def bits(*rows):
        return str(sum(1 << r for r in rows))

    # the settings, on: each choice's verb, and the rows following the service's answers; then off
    trusted = guest_line(allow='trusted')
    stay = guest_line(allow='trusted', leave='stay')
    off = guest_line(state='off', enabled='0', allow='trusted', leave='stay')
    rows, pics, verbs, frames = run('guestset', GUEST_IDLE, GS_TO_BT + [
        'rows @bt.txt', 'key centre', 'rest', 'rows @on.txt', 'shot @on.ppm',
        'tick 3', 'rest', 'key centre', 'api', 'rest', 'tick 1', 'rest', 'key centre', 'api', 'rest',
        'tick 1', 'rest', 'key centre', 'api', 'rest', 'tick 1', 'rest', 'key centre', 'api', 'rest', 'rows @after.txt',
        'tick -5', 'rest', 'key centre', 'run 100', 'key return', 'key return', 'rest',  # Name's strip, shut and left
        'tick -20', 'rest', 'key centre', 'api', 'rest', 'rows @off.txt', 'shot @off.ppm', 'key return', 'rest', 'rows @bt2.txt'],
        {'allow trusted': ['ok', trusted], 'leave stay': ['ok', stay], 'off': ['ok', off]})
    good &= check("Bluetooth's first row after the devices is Guest Play, its value Ask (allow=ask), then Off once switched off",
                  'Guest Play\tAsk' in rows.get('bt', [])
                  and rows['bt'].index('Guest Play\tAsk') == rows['bt'].index('Relay to Computer') - 1
                  and 'Guest Play\tOff' in rows.get('bt2', []), f"{rows.get('bt')} {rows.get('bt2')}")
    good &= check("Guest Play's settings on: the switch, Name, Let a Guest Connect, Allow, When a Guest Leaves, the Trusted Guests, "
                  'Hotspot and the note', rows.get('on') == GS_ROWS_ON, rows.get('on'))
    good &= check('Ask Every Time and Resume My Music are checked as the line says (allow=ask leave=resume), the switch on',
                  first(frames, 1).get('gchk') == bits(4, 7) and first(frames, 1).get('gon') == bits(0), first(frames, 1))
    good &= check("Each choice sends its verb, and Name's strip left by Return twice sends nothing",
                  verbs == ['allow ask', 'allow trusted', 'leave resume', 'leave stay', 'off'], verbs)
    good &= check("The checks move as the service's lines say allow=trusted and leave=stay",
                  [f.get('gchk') for f in frames if f['gpage'] == '1' and f.get('gon') == bits(0)][-1:] == [bits(5, 8)],
                  sorted({f.get('gchk') for f in frames if f['gpage'] == '1'}))
    good &= check('Off, the page is the switch and the note saying what turning it on does',
                  rows.get('off') == ['Guest Play', "Turn on to let a friend's phone play through the Q2."]
                  and last(frames, 1).get('gon') == '0', rows.get('off'))

    # Let a Guest Connect: open as it opens; Done by Centre, Return and a tap each closing it
    window = guest_line(state='open', window='95', hotspot='1', hotspot_up='1')
    to_gc = ['tick 2', 'rest', 'key centre', 'api', 'rest']
    rows, pics, verbs, frames = run('guestconnect', GUEST_HOT, GS_TO_BT + ['key centre', 'rest'] + to_gc + [
        'shot @window.ppm', 'key centre', 'api', 'rest', 'rows @back.txt', 'key centre', 'api', 'rest', 'key return', 'api', 'rest',
        'key centre', 'api', 'rest', 'touch 150 200', 'lift', 'api', 'rest', 'touch 187 284', 'lift', 'api', 'rest', 'rows @end.txt'],
        {'open': ['ok', window], 'close': ['ok', GUEST_HOT]})
    good &= check('Let a Guest Connect sends open as it opens and close at Done (Centre, Return, a tap on Done, not elsewhere), '
                  'leaving to the settings', verbs == ['open', 'close', 'open', 'close', 'open', 'close']
                  and rows.get('back', [''])[0] == 'Guest Play' and rows.get('end', [''])[0] == 'Guest Play', f"{verbs} {rows.get('end')}")
    w = pics.get('window')
    if w:
        top = w.at(316, 106 - 26)
        ok, why = qr_sampled(engine, w, 'WIFI:T:WPA;S:Test Q2;P:tulip-river-42;;', GC_QR_X, GC_QR_Y)
        good &= check("Let a Guest Connect's ring starts at its top in the accent (window=95), the hotspot's code under it",
                      top[0] > 140 and top[0] - top[1] > 60 and ok, f'ring {top}, {why}')
        glyph = w.at(GC_QR_X + 7, 134)  # ui/guest_set.c GC_X, GC_BT_Y: the glyph's middle
        good &= check('The Bluetooth glyph is drawn before "in Bluetooth settings", in its own ink', glyph == BT_OFF_GREY, glyph)
    else:
        good &= check("Let a Guest Connect's picture was taken", False, sorted(pics))

    # Guest Play with no name of its own: the Q2's Bluetooth name (Q2BT/1's alias=) on Name, its strip and the page
    rows, pics, verbs, frames = run('guestalias', guest_line(name=''), GS_TO_BT + [
        'key centre', 'rest', 'rows @on.txt', 'tick 1', 'rest', 'key centre', 'run 100', 'key return', 'key return', 'rest',
        'tick 1', 'rest', 'key centre', 'api', 'rest', 'shot @connect.ppm'], {'open': ['ok', guest_line(name='', state='open')]}, bt=GS_BT_ALIAS)
    strip = [f for f in seen['frames'] if f.get('strip') == '1']
    good &= check("With Guest Play's name empty, Name shows the Q2's Bluetooth name (alias=), its strip starts with it (10 bytes) "
                  "and Let a Guest Connect names it, the alias read past a connected device's 248-byte name; "
                  "set, Guest Play's own name shows (the other runs, alias=Fixture%20Adapter)",
                  'Name\tFixture Q2' in rows.get('on', []) and bool(strip) and strip[-1].get('len') == '10'
                  and last(frames, 4).get('gname') == '10', f"{rows.get('on')} {strip[-1:] } {last(frames, 4)}")

    # a Trusted Guest's page: Rename (nothing yet), Ask Before Playing, Forget on the danger card
    asked = SAM.replace('ask=0', 'ask=1')
    rows, pics, verbs, frames = run('guesttrust', GUEST_IDLE, GS_TO_BT + [
        'key centre', 'rest', 'tick 7', 'rest', 'key centre', 'rest', 'rows @trust.txt', 'shot @trust.ppm',
        'key centre', 'run 100', 'key return', 'key return', 'rest', 'tick 1', 'rest', 'key centre', 'api', 'rest', 'api', 'rest',
        'tick 1', 'rest', 'key centre', 'rest', 'shot @forget.ppm', 'key centre', 'rest', 'rows @kept.txt',
        'key centre', 'rest', 'tick 1', 'rest', 'key centre', 'api', 'rest', 'rows @gone.txt'],
        {'ask AA:BB:CC:DD:EE:03 1': ['ok', 'trusted changed'], 'trusted': [[SAM, 'ok'], [asked, 'ok']]})
    good &= check("A Trusted Guest's page: Rename with the short name, Ask Before Playing, Forget and the note",
                  rows.get('trust') == ['Rename\tSam', 'Ask Before Playing', 'Forget', 'Trusted guests play without a prompt.'],
                  rows.get('trust'))
    good &= check("Ask Before Playing sends ask MAC 1 and its switch follows the new Trusted Guests; Rename's strip left sends nothing; "
                  'Cancel forgets nothing; Forget sends forget MAC and leaves', verbs == ['ask AA:BB:CC:DD:EE:03 1', 'forget AA:BB:CC:DD:EE:03']
                  and last(frames, 2).get('gon') == bits(1) and rows.get('kept', [''])[0] == 'Rename\tSam'
                  and rows.get('gone', [''])[0] == 'Guest Play', f"{verbs} {last(frames, 2).get('gon')} {rows.get('kept')} {rows.get('gone')}")

    # a Trusted Guest's name with an apostrophe, resubmitted unchanged: the toast says why, and Return leaves with nothing sent
    rows, pics, verbs, frames = run('guestbad', GUEST_IDLE, GS_TO_BT + [
        'key centre', 'rest', 'tick 7', 'rest', 'key centre', 'rest', 'key centre', 'run 100', 'key play', 'rest', 'rows @refused.txt',
        'key return', 'key return', 'rest', 'rows @left.txt'], {'trusted': [SAM, 'ok']})
    good &= check("A Trusted Guest's Rename submitted unchanged with Sam's apostrophe is refused with the reason (" + NAME_CHARS_TOAST + '), '
                  'and Return then leaves the strip with nothing sent and the old name kept',
                  seen['stats'].get('toast_text') == NAME_CHARS_TOAST and verbs == [] and rows.get('left', [''])[0] == 'Rename\tSam',
                  f"{seen['stats'].get('toast_text')!r} {verbs} {rows.get('left')}")

    # Hotspot: its switch, its code while it runs; Name and Password send nothing
    rows, pics, verbs, frames = run('hotspot', GUEST_IDLE, GS_TO_BT + [
        'key centre', 'rest', 'tick 8', 'rest', 'key centre', 'rest', 'rows @hot.txt', 'shot @off.ppm',
        'tick 1', 'rest', 'key centre', 'run 100', 'key return', 'key return', 'rest', 'tick 1', 'rest', 'key centre', 'run 100',
        'key return', 'key return', 'rest', 'tick -2', 'rest',
        'key centre', 'api', 'rest', 'shot @up.ppm', 'key centre', 'api', 'rest'],
        {'hotspot on': ['ok', GUEST_HOT], 'hotspot off': ['ok', GUEST_IDLE]})
    good &= check("Hotspot's rows: the switch, its name and password as the line says",
                  rows.get('hot') == ['Hotspot', 'Name\tTest Q2', 'Password\ttulip-river-42'], rows.get('hot'))
    good &= check("Its switch sends hotspot on, then hotspot off once the line says it is on; Name's and Password's strips left send nothing",
                  verbs == ['hotspot on', 'hotspot off'], verbs)
    up, down = pics.get('up'), pics.get('off')
    if up and down:
        ok, why = qr_sampled(engine, up, 'WIFI:T:WPA;S:Test Q2;P:tulip-river-42;;', HS_QR_X, HS_QR_Y)
        good &= check('While the hotspot runs its code is drawn under the rows, and not before', ok and down.at(HS_QR_X + 4, HS_QR_Y + 4) != (255, 255, 255),
                      why)
    else:
        good &= check("Hotspot's pictures were taken", False, sorted(pics))
    return good


# Settings > Bluetooth on VampOS (bt_device): an adapter, two paired fixtures (headphones connected and sending their
# battery, a car not connected) and a speaker a scan heard; a key fob a scan hears once the watch is on
BTD_STATUS = ('status power=1 state=connected device=AA:BB:CC:DD:EE:11 name=Fixture%20Phones kind=headphones codec=SBC '
              'battery=70 output=bluetooth alias=Fixture%20Vamp')
BTD_OFF = 'status power=0 state=off device= name= kind= codec= battery=-1 output=dac alias=Fixture%20Vamp'
BTD_DEVICES = ['device addr=AA:BB:CC:DD:EE:13 name=Fixture%20Speaker kind=speaker paired=0 connected=0 battery=-1',
               'device addr=AA:BB:CC:DD:EE:11 name=Fixture%20Phones kind=headphones paired=1 connected=1 battery=70',
               'device addr=AA:BB:CC:DD:EE:12 name=Fixture%20Car kind=car paired=1 connected=0 battery=-1', 'ok']
BTD_FOUND = 'found addr=AA:BB:CC:DD:EE:14 name=Fixture%20Keys kind=other'
BTD_ROWS = ['Bluetooth', 'Name\tFixture Vamp', 'My Devices', 'Fixture Phones\tConnected', 'Fixture Car\tNot Connected',
            'Other Devices', 'Fixture Speaker', 'Fixture Keys', 'Relay to Computer']
BTD_DEV_ROWS = ['Battery\t70%', 'Disconnect', 'Volume Limit\tNo Limit', 'Volume Curve\tEven', 'Rename\tFixture Phones',
                'Forget This Device']
# today's file (patch/bt_vol_limit.c): the car's limit and curve, and the headphones' limit in lower case
BTD_LIMITS = 'AA:BB:CC:DD:EE:12 40\naa:bb:cc:dd:ee:11 50\nAA:BB:CC:DD:EE:12 gentle\n'
# Relay to Computer's caption (ui/page_bluetooth.c RELAY_CAPTION): q2btd holds the device paged at startup while the
# relay is on, as today's payload holds its saved link (patch/bt_relay.c), so today's warning is true on VampOS too
BTD_RELAY_CAPTION = ("Lets a computer receive the Q2's sound. A headset you pair while this is on won't reconnect at "
                     "startup until you turn this off and connect it again.")
# a Q2BT/1 without the words for names, the relay and the limits (the page's fallbacks: Name and Rename grayed, the
# relay not changed here, the limits in today's file), and one with them (docs/platform/bt.md on feat/vamp-os-btverbs)
BTD_CAPS_OLD = 'caps status power scan devices pair connect disconnect forget codec watch'
BTV_CAPS = 'caps status power scan devices pair connect disconnect forget codec alias rename relay limit curve watch'
# that service's lines: the status line with rate=, kbps= and relay=, and the devices with their limit= and curve=
BTV_STATUS = ('status power=1 state=connected device=AA:BB:CC:DD:EE:11 name=Fixture%20Phones kind=headphones '
              'codec=aptX-HD rate=48000 kbps=576 battery=70 output=bluetooth relay=0 alias=Fixture%20Vamp')
BTV_PHONES = ('device addr=AA:BB:CC:DD:EE:11 name=Fixture%20Phones kind=headphones paired=1 connected=1 battery=70 '
              'limit=60 curve=gentle')
BTV_DEVICES = ['device addr=AA:BB:CC:DD:EE:13 name=Fixture%20Speaker kind=speaker paired=0 connected=0 battery=-1 '
               'limit=100 curve=even', BTV_PHONES,
               'device addr=AA:BB:CC:DD:EE:12 name=Fixture%20Car kind=car paired=1 connected=0 battery=-1 limit=100 '
               'curve=even', 'ok']
# paired devices of the kinds the main fixtures lack, each in sight on the page: rows 3 to 6
BTD_KINDS = ['device addr=AA:BB:CC:DD:EE:21 name=Fixture%20Headset kind=headset paired=1 connected=0 battery=-1',
             'device addr=AA:BB:CC:DD:EE:22 name=Fixture%20Phone kind=phone paired=1 connected=0 battery=-1',
             'device addr=AA:BB:CC:DD:EE:23 name=Fixture%20Laptop kind=computer paired=1 connected=0 battery=-1',
             'device addr=AA:BB:CC:DD:EE:24 name=Fixture%20Stereo kind=audio paired=1 connected=0 battery=-1', 'ok']


def bt_device(binary, work):
    """Settings > Bluetooth and a device's page on VampOS over Q2BT/1 (ui/page_bluetooth.c, docs/platform/bt.md), as
    today's payload has them (patch/bt_ui.c, patch/bt_detail.c, patch/bt_name.c, patch/bt_relay.c): the switch, Name
    (alias=, grayed: no rename word), My Devices and Other Devices from `devices` with a scan's `found` added, Relay to
    Computer with its caption; `scan` as the page opens, `power on` from the switch, `pair ADDR` from a found row; a
    device's page with Battery, Disconnect (`disconnect ADDR`), Volume Limit (an inline slider writing today's file),
    Volume Curve (its picker, Gentle a line of the file), Rename (grayed) and Forget This Device on the danger card
    (Cancel sends nothing, Forget Device `forget ADDR`, the device's lines dropped, every other line kept). Also each
    device row's kind glyph, the device page's head (the path and the codec line), Forget's danger inks in both halves
    and Relay to Computer's caption. Those runs speak as a Q2BT/1 without the later words (BTD_CAPS_OLD); then with them
    (BTV_CAPS): the limit and curve read from the device line and sent as `limit ADDR N` and `curve ADDR even|gentle`,
    today's file never touched, Forget setting them back first; the codec line with rate= and kbps=; Name and Rename on
    the letter strip (`alias NAME`, `rename ADDR NAME`, today's name rule first, the service's err its toast, the status
    line's alias= and a watch's device line taken over the rows); Relay to Computer sending `relay on|off`, following
    relay=. Pictures to $Q2UI_PAGES/bluetooth when set."""
    good = True
    keep = os.environ.get('Q2UI_PAGES')
    to_bt = BT_PAGE

    def run(name, lines, status=BTD_STATUS, limits=None, relay=None, devices=BTD_DEVICES, light=0, caps=BTD_CAPS_OLD,
            answers=None):
        held = {}

        def start(d):
            (d/'vamp').mkdir()
            bt_glyphs(d)
            said = {'caps': [caps], 'status': [status], 'devices': devices, 'watch': ['ok', BTD_FOUND]}
            said.update(answers or {})
            held['bt'] = Service(d/'vamp/bt.sock', 'Q2BT/1', said)
            held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [PLAY_CAPS], 'now': [PLAY_NOW]})
            if limits is not None:
                (d/'btlimits').write_text(limits)
            if relay is not None or light:
                (d/'config.ini').write_text(f'[IPOD]\nLIGHT={light}\n[Q2POD]\nBTRELAY={relay or 0}\n')
            held['d'] = d
        trace, pics, stats = script(binary, work, 20, lines, '--page', 'home', '--api-dir', '@vamp', '--bt-limits', '@btlimits',
                                    now=PLAY_FILE, before=start, code=None)[:3]
        for k in ('bt', 'play'):
            held[k].close()
        d = held['d']
        if keep:
            pathlib.Path(keep, 'bluetooth').mkdir(parents=True, exist_ok=True)
            for pic in pics:
                save_png(pics[pic], pathlib.Path(keep, 'bluetooth', f'{name}-{pic}.png'))
        rows = {f.stem: f.read_text().splitlines() for f in d.glob('*.txt')}
        verbs = [v for v in held['bt'].lines[1:] if v.split(' ')[0] not in ('caps', 'status', 'watch', 'devices')]
        frames = [dict(part.split('=', 1) for part in f.split() if '=' in part) for f in (d/'trace').read_text().splitlines()]
        left = (d/'btlimits').read_text() if (d/'btlimits').exists() else None
        return rows, pics, verbs, frames, stats, left

    # the page, a device's page and its rows' verbs; the limit and the curve into today's file
    rows, pics, verbs, frames, stats, left = run('page', to_bt + [
        'rows @bt.txt', 'shot @bluetooth.ppm',
        'tick 1', 'rest', 'key centre', 'rest', 'rows @dev.txt', 'shot @device.ppm',
        'key centre', 'api', 'rest',  # Disconnect, selected as the page opens
        'tick 1', 'rest', 'key centre', 'rest', 'tick -1', 'rest', 'tick -1', 'rest', 'key centre', 'rest', 'rows @limit.txt',
        'shot @limit.ppm', 'tick 1', 'rest', 'key centre', 'rest', 'rows @curve.txt', 'tick 1', 'rest', 'key centre', 'rest',
        'shot @curve.ppm', 'key return', 'rest', 'rows @after.txt'], limits=BTD_LIMITS)
    good &= check("Bluetooth on VampOS: the switch, Name (alias=), My Devices (the paired, with their state), Other Devices "
                  "(the speaker `devices` gives and the keys a scan's found line adds) and Relay to Computer",
                  rows.get('bt') == BTD_ROWS, rows.get('bt'))
    good &= check("The page asks for a scan as it opens, and the headphones' Disconnect sends disconnect ADDR",
                  verbs[:2] == ['scan', 'disconnect AA:BB:CC:DD:EE:11'], verbs)
    good &= check("A connected device's page: Battery, Disconnect, Volume Limit (No Limit), Volume Curve (Even), Rename and "
                  "Forget This Device, as patch/bt_detail.c's; the file's lower-case line read as its limit (50)",
                  rows.get('dev', [None])[:1] == ['Battery\t70%'] and rows.get('dev', [])[1:2] == ['Disconnect']
                  and rows.get('dev', [])[2:] == [BTD_DEV_ROWS[2].replace('No Limit', '50')] + BTD_DEV_ROWS[3:], rows.get('dev'))
    page, device = pics.get('bluetooth'), pics.get('device')
    kinds = [glyph_band(page, 58 + 32 * k + 16) if page else None for k in (3, 4, 6)]
    good &= check("Device rows lead with their kind's glyph (kind=): the headphones', the car's and the speaker's",
                  kinds == [BT_GLYPH_BANDS[k] for k in ('headphones', 'car', 'speaker')], kinds)
    head = bt_head(device) if device else None
    good &= check("A device's page opens under its head, as the payload's (patch/bt_detail.c): \"Q2 -> Fixture Phones\" "
                  "in Text Primary, and the codec the status line gives (SBC) in Text Tertiary; its rows from y 122",
                  head is not None and head['path'] is not None and head['path'][0] <= TEXT_LEFT + 4
                  and BT_PATH_W[0] <= head['path'][1] - head['path'][0] <= BT_PATH_W[1] and head['codec'] is not None
                  and head['codec'][0] <= TEXT_LEFT + 4 and head['codec'][1] - head['codec'][0] <= SBC_MAX_W
                  and device.at(200, BT_DEV_TOP + 48) == ACCENT and device.at(200, BT_DEV_TOP + 16) != ACCENT, head)
    good &= check("Volume Limit is an inline slider: two ticks down from 50 read 48 on the row and in today's file, "
                  "the old lower-case line gone and the car's lines kept",
                  'Volume Limit\t48' in rows.get('limit', []) and left is not None and 'AA:BB:CC:DD:EE:11 48' in left.splitlines()
                  and 'aa:bb:cc:dd:ee:11 50' not in left and 'AA:BB:CC:DD:EE:12 40' in left and 'AA:BB:CC:DD:EE:12 gentle' in left,
                  f"{rows.get('limit')} {left!r}")
    curve = [f for f in frames if 'checked' in f]
    good &= check("Volume Curve's picker: Even and Gentle, Even checked as the page opens, Gentle checked once picked and "
                  "saved as the device's gentle line, the device's page then reading Gentle",
                  rows.get('curve') == ['Even', 'Gentle'] and curve[:1] and curve[0]['checked'] == '0' and curve[-1]['checked'] == '1'
                  and left is not None and 'AA:BB:CC:DD:EE:11 gentle' in left.splitlines()
                  and 'Volume Curve\tGentle' in rows.get('after', []), f"{rows.get('curve')} {curve[:1]} {curve[-1:]} {left!r}")

    # Forget This Device on the danger card: Cancel keeps it, Forget Device forgets it and its lines
    to_car = to_bt + ['tick 2', 'rest', 'key centre', 'rest']  # the car's page, on Connect
    to_forget = to_car + ['tick 3', 'rest']  # ... on Forget This Device
    rows, pics, verbs, frames, stats, left = run('forget', to_car + ['shot @carpage.ppm', 'tick 3', 'rest', 'shot @carforget.ppm',
        'rows @car.txt', 'key centre', 'rest', 'shot @ask.ppm', 'key centre', 'api', 'rest', 'rows @kept.txt',
        'key centre', 'rest', 'tick 1', 'rest', 'shot @lit.ppm', 'key centre', 'api', 'rest', 'rows @gone.txt'], limits=BTD_LIMITS)
    good &= check("A device not connected: Connect first, no Battery", rows.get('car', [None])[0] == 'Connect', rows.get('car'))
    gray = (0x3a, 0x3a, 0x3c)  # the danger card's lit row (ui/notice.c), whichever row is lit
    ask, lit = pics.get('ask'), pics.get('lit')
    lit_gray = [sum(1 for y in range(44, 302) if pic.at(55, y) == gray) for pic in (ask, lit) if pic]
    good &= check("Forget asks on the danger card, Cancel lit on the gray platter as it opens and Forget Device lit on it "
                  "after a tick, never the accent", len(lit_gray) == 2 and all(n >= 28 for n in lit_gray)
                  and all(ACCENT not in {pic.at(x, 150) for x in range(20, 355)} for pic in (ask, lit)), lit_gray)
    good &= check("Cancel forgets nothing; Forget Device sends forget ADDR, toasts Device Forgotten and leaves for the "
                  "Bluetooth page", verbs == ['scan', 'forget AA:BB:CC:DD:EE:12'] and rows.get('kept', [''])[0] == 'Connect'
                  and rows.get('gone', [''])[0] == 'Bluetooth' and stats.get('toast_text') == 'Device Forgotten',
                  f"{verbs} {rows.get('kept')} {rows.get('gone', [''])[:1]} {stats.get('toast_text')}")
    good &= check("Its limit and curve lines go with it, the headphones' kept", left == 'aa:bb:cc:dd:ee:11 50\n', repr(left))
    # the danger rule on the device page's Forget This Device (docs/oled-design.md#bluetooth): Negative while not
    # selected; selected, the danger card's gray platter (#3A3A3C, Light #E5E5EA) with its words in Text Primary, never
    # the accent, in each half
    forget_y = BT_DEV_TOP + 4 * 32 + 16  # the car's page: Connect, Volume Limit, Volume Curve, Rename, Forget This Device
    for half, light, negative, platter, primary in (('dark', 0, NEGATIVE, (0x3a, 0x3a, 0x3c), (255, 255, 255)),
                                                     ('light', 1, NEGATIVE_L, (0xe5, 0xe5, 0xea), (0, 0, 0))):
        if light:
            pics = run('forget-light', to_car + ['shot @carpage.ppm', 'tick 3', 'rest', 'shot @carforget.ppm'], light=1)[1]
        rest, sel = pics.get('carpage'), pics.get('carforget')
        head = bt_head(rest, light) if rest else None
        good &= check(f"{half}: the car's page's head reads \"Q2 -> Fixture Car\" and \"Not Connected\" (not connected)",
                      head is not None and head['path'] is not None and BT_PATH_W[0] <= head['path'][1] - head['path'][0] <= BT_PATH_W[1]
                      and head['codec'] is not None and head['codec'][1] - head['codec'][0] >= NOT_CONNECTED_MIN_W, head)
        unlit = ink_count(rest, forget_y, negative) if rest else 0
        lit = (sel.at(55, forget_y), ink_count(sel, forget_y, primary, 60, 250), ink_count(sel, forget_y, negative),
               any(sel.at(x, forget_y) == ACCENT for x in range(20, 355))) if sel else None
        good &= check(f"{half}: Forget This Device in Negative while not selected; selected, on the gray platter in Text "
                      "Primary, no Negative and no accent in its row",
                      unlit >= 20 and lit is not None and lit[0] == platter and lit[1] >= 20 and lit[2] == 0 and not lit[3],
                      f'unlit {unlit} lit {lit}')

    # off: the switch and Name; the switch sends power on
    rows, pics, verbs, frames, stats, left = run('off', to_bt + ['rows @off.txt', 'shot @off.ppm', 'key centre', 'api', 'rest'],
                                                 status=BTD_OFF)
    good &= check("Off, the page is the switch and Name (alias=, there with the radio off); the switch sends power on, "
                  "then the scan as Bluetooth comes on", rows.get('off') == ['Bluetooth', 'Name\tFixture Vamp']
                  and verbs == ['power on', 'scan'], f"{rows.get('off')} {verbs}")

    # a found row pairs; Relay to Computer shows BTRELAY with its caption and is not changed here
    rows, pics, verbs, frames, stats, left = run('relay', to_bt + [
        'tick 3', 'rest', 'key centre', 'api', 'rest', 'tick 2', 'rest', 'shot @relay.ppm', 'captions @caps.txt', 'key centre',
        'rest'], relay=1)
    relay = [f for f in frames if 'relay' in f]
    good &= check("Centre on a found device sends pair ADDR", verbs == ['scan', 'pair AA:BB:CC:DD:EE:13'], verbs)
    good &= check("Relay to Computer's switch is on as config.ini's [Q2POD] BTRELAY=1 says, its caption shown while "
                  "selected, and Centre says it can't be changed on VampOS",
                  relay[-1:] and relay[-1]['relay'] == '1' and float(relay[-1].get('cap', 0)) > 0
                  and stats.get('toast_text') == "Can't change this on VampOS yet", f"{relay[-1:]} {stats.get('toast_text')}")
    good &= check("Relay to Computer's caption is today's whole: a headset paired while it is on won't reconnect at startup",
                  rows.get('caps', [None])[-1:] == [BTD_RELAY_CAPTION], rows.get('caps', [None])[-1:])

    # the other kinds: a headset leads with the headphones' glyph and a phone with the phone's, as the payload's
    # (patch/bt_ui.c bt_kind); a computer and another audio device with the Bluetooth rune, the payload having no glyph
    # of their own
    pics = run('kinds', to_bt + ['shot @kinds.ppm'], devices=BTD_KINDS)[1]
    kinds = [glyph_band(pics['kinds'], 58 + 32 * k + 16) if 'kinds' in pics else None for k in (3, 4, 5, 6)]
    good &= check("Kind glyphs: a headset the headphones', a phone the phone's, a computer and another audio device the rune",
                  kinds == [BT_GLYPH_BANDS[k] for k in ('headphones', 'phone', 'bt', 'bt')], kinds)

    # connected with no codec said: no codec line, never a made-up one
    pics = run('nocodec', to_bt + ['tick 1', 'rest', 'key centre', 'rest', 'shot @dev.ppm'],
               status=BTD_STATUS.replace('codec=SBC', 'codec='))[1]
    head = bt_head(pics['dev']) if 'dev' in pics else None
    good &= check("Connected with codec= empty, the head has its path and no codec line",
                  head is not None and head['path'] is not None and head['codec'] is None, head)

    # With Q2BT/1's alias, rename, relay, limit and curve (BTV_CAPS). The rows: the switch, Name (now chosen, not
    # passed), My Devices, the phones, the car, Other Devices, the speaker, the keys, Relay to Computer
    def heads(frames):
        return [urllib.parse.unquote(f['head']) for f in frames if 'head' in f]
    to_phones = to_bt + ['tick 2', 'rest', 'key centre', 'rest']  # the phones' page, on Disconnect

    # the limit and curve read from the device line and sent as verbs; today's file, there with another limit, never
    # read or written
    kept = 'aa:bb:cc:dd:ee:11 50\n'
    rows, pics, verbs, frames, stats, left = run('verbs', to_phones + [
        'rows @dev.txt', 'tick 1', 'rest', 'key centre', 'rest', 'tick -1', 'rest', 'tick -1', 'rest', 'key centre', 'rest',
        'rows @limit.txt', 'tick 1', 'rest', 'key centre', 'rest', 'rows @curve.txt', 'tick -1', 'rest', 'key centre', 'rest',
        'key return', 'rest', 'rows @after.txt'], status=BTV_STATUS, devices=BTV_DEVICES, caps=BTV_CAPS, limits=kept)
    curve = [f for f in frames if 'checked' in f]
    good &= check("With limit and curve in caps, a device's page reads its Volume Limit (60) and Curve (Gentle) from its "
                  "device line, not today's file (50)", 'Volume Limit\t60' in rows.get('dev', [])
                  and 'Volume Curve\tGentle' in rows.get('dev', []) and curve[:1] and curve[0]['checked'] == '1', rows.get('dev'))
    good &= check("Two ticks down send limit ADDR 59 and 58, and Even picked sends curve ADDR even, the page reading 58 and Even",
                  verbs == ['scan', 'limit AA:BB:CC:DD:EE:11 59', 'limit AA:BB:CC:DD:EE:11 58', 'curve AA:BB:CC:DD:EE:11 even']
                  and 'Volume Limit\t58' in rows.get('limit', []) and 'Volume Curve\tEven' in rows.get('after', []),
                  f"{verbs} {rows.get('limit')} {rows.get('after')}")
    good &= check("... and today's limits file is left as it was", left == kept, repr(left))
    good &= check("The codec line has the rate and the bit rate the status line gives: aptX HD · 48 kHz · 576 kbps",
                  heads(frames)[:1] == ['aptX HD · 48 kHz · 576 kbps'], heads(frames)[:1])

    # kbps 0 (SBC, AAC, LDAC for now): the rate alone
    frames = run('aac', to_phones, status=BTV_STATUS.replace('codec=aptX-HD rate=48000 kbps=576', 'codec=AAC rate=44100 kbps=0'),
                 devices=BTV_DEVICES, caps=BTV_CAPS)[3]
    good &= check("With kbps=0 the codec line has no bit rate: AAC · 44.1 kHz", heads(frames)[:1] == ['AAC · 44.1 kHz'],
                  heads(frames)[:1])

    # Forget: the limit and curve set back first by the verbs (no file), then forget
    rows, pics, verbs, frames, stats, left = run('vforget', to_phones + [
        'tick 4', 'rest', 'key centre', 'rest', 'tick 1', 'rest', 'key centre', 'api', 'rest'],
        status=BTV_STATUS, devices=BTV_DEVICES, caps=BTV_CAPS)
    good &= check("Forget with the verbs sends limit ADDR 100 and curve ADDR even, then forget ADDR, and creates no limits file",
                  verbs == ['scan', 'limit AA:BB:CC:DD:EE:11 100', 'curve AA:BB:CC:DD:EE:11 even', 'forget AA:BB:CC:DD:EE:11']
                  and left is None, f'{verbs} {left!r}')

    # Name: the letter strip, alias NAME sent, the new alias= of the status line that follows on the row
    renamed = BTV_STATUS.replace('alias=Fixture%20Vamp', 'alias=Fixture%20Vampa')
    to_name = to_bt + ['tick 1', 'rest', 'rows @bt.txt', 'key centre', 'run 100', 'key centre', 'key play', 'api', 'rest']
    rows, pics, verbs, frames, stats, left = run('name', to_name + ['rows @named.txt'], status=BTV_STATUS, devices=BTV_DEVICES,
                                                 caps=BTV_CAPS, answers={'alias': ['ok', renamed]})
    good &= check("With alias in caps, Name is chosen (not passed) and opens the strip: a typed sends alias Fixture%20Vampa, "
                  "Renamed, and the status line's new alias= is the row's",
                  rows.get('bt', [None, None])[1] == 'Name\tFixture Vamp' and verbs == ['scan', 'alias Fixture%20Vampa']
                  and stats.get('toast_text') == 'Renamed' and rows.get('named', [None, None])[1] == 'Name\tFixture Vampa',
                  f"{verbs} {stats.get('toast_text')} {rows.get('named', [])[:2]}")
    rows, pics, verbs, frames, stats, left = run('nameerr', to_name + ['rows @named.txt'], status=BTV_STATUS,
                                                 devices=BTV_DEVICES, caps=BTV_CAPS, answers={'alias': ['err alias']})
    good &= check("err alias is shown: Can't rename it now, the row keeping its name",
                  verbs == ['scan', 'alias Fixture%20Vampa'] and stats.get('toast_text') == "Can't rename it now"
                  and rows.get('named', [None, None])[1] == 'Name\tFixture Vamp', f"{verbs} {stats.get('toast_text')}")
    rows, pics, verbs, frames, stats, left = run('badname', to_name, status=BTV_STATUS.replace('Fixture%20Vamp', 'Fixture%22Vamp'),
                                                 devices=BTV_DEVICES, caps=BTV_CAPS)
    good &= check("A name today's Vamp would not take (a double quote) is turned away on the strip with the reason, nothing sent",
                  verbs == ['scan'] and stats.get('toast_text') == NAME_CHARS_TOAST, f"{verbs} {stats.get('toast_text')}")
    # Sam's iPhone submitted unchanged, then Return: the toast names the characters, nothing is sent, the old name kept
    to_open = to_bt + ['tick 1', 'rest', 'key centre', 'run 100']
    rows, pics, verbs, frames, stats, left = run('apos', to_open + ['key play', 'rest', 'key return', 'key return', 'rest', 'rows @left.txt'],
                                                 status=BTV_STATUS.replace('Fixture%20Vamp', 'Sam%27s%20iPhone'), devices=BTV_DEVICES,
                                                 caps=BTV_CAPS)
    good &= check("\"Sam's iPhone\" resubmitted unchanged is refused with the reason, then Return leaves with nothing sent and the name kept",
                  verbs == ['scan'] and stats.get('toast_text') == NAME_CHARS_TOAST and rows.get('left', [None, None])[1] == "Name\tSam's iPhone",
                  f"{verbs} {stats.get('toast_text')!r} {rows.get('left', [])[:2]}")

    # Rename: rename ADDR NAME, and the device line that follows (outside a devices answer) updates its row
    to_rename = to_phones + ['tick 3', 'rest', 'key centre', 'run 100', 'key centre', 'key play', 'api', 'rest']
    rows, pics, verbs, frames, stats, left = run('rename', to_rename + ['rows @renamed.txt', 'key return', 'rest', 'rows @back.txt'],
                                                 status=BTV_STATUS, devices=BTV_DEVICES, caps=BTV_CAPS,
                                                 answers={'rename': ['ok', BTV_PHONES.replace('Phones', 'Phonesa')]})
    good &= check("With rename in caps, Rename opens the strip and sends rename ADDR NAME; the device line after it renames "
                  "the device's page and its row", verbs == ['scan', 'rename AA:BB:CC:DD:EE:11 Fixture%20Phonesa']
                  and stats.get('toast_text') == 'Renamed' and 'Rename\tFixture Phonesa' in rows.get('renamed', [])
                  and 'Fixture Phonesa\tConnected' in rows.get('back', []),
                  f"{verbs} {stats.get('toast_text')} {rows.get('renamed')} {rows.get('back')}")
    rows, pics, verbs, frames, stats, left = run('renameerr', to_rename, status=BTV_STATUS, devices=BTV_DEVICES, caps=BTV_CAPS,
                                                 answers={'rename': ['err name']})
    good &= check("err name from the service is shown: Can't use that name",
                  stats.get('toast_text') == "Can't use that name", stats.get('toast_text'))

    # Relay to Computer: relay on sent, the switch following the status line's relay=; err relay shown, the switch back
    to_relay = to_bt + ['tick 6', 'rest', 'captions @caps.txt', 'key centre', 'api', 'rest']
    rows, pics, verbs, frames, stats, left = run('vrelay', to_relay, status=BTV_STATUS, devices=BTV_DEVICES, caps=BTV_CAPS,
                                                 answers={'relay': ['ok', BTV_STATUS.replace('relay=0', 'relay=1')]})
    relay = [f for f in frames if 'relay' in f]
    good &= check("With relay in caps, Relay to Computer sends relay on, no toast, and is on as the status line's relay=1 says",
                  verbs == ['scan', 'relay on'] and stats.get('toast_text') != "Can't change this on VampOS yet"
                  and relay[-1:] and relay[-1]['relay'] == '1' and rows.get('caps', [None])[-1:] == [BTD_RELAY_CAPTION],
                  f"{verbs} {stats.get('toast_text')} {relay[-1:]} {rows.get('caps', [None])[-1:]}")
    rows, pics, verbs, frames, stats, left = run('vrelayerr', to_relay, status=BTV_STATUS, devices=BTV_DEVICES, caps=BTV_CAPS,
                                                 answers={'relay': ['err relay']}, relay=1)
    relay = [f for f in frames if 'relay' in f]
    good &= check("err relay is shown (Couldn't Change) and the switch stays as the status line says (relay=0, over "
                  "config.ini's 1)", verbs == ['scan', 'relay on'] and stats.get('toast_text') == "Couldn't Change"
                  and relay[-1:] and relay[-1]['relay'] == '0', f"{verbs} {stats.get('toast_text')} {relay[-1:]}")
    return good


STRIP_Y, STRIP_CELL, STRIP_RUN_X = 254, 19, 106  # ui/kb_strip.c: the strip's top, a cell, the run's first cell
GS_BT = 'status power=1 state=on device= name= kind= codec= battery=-1 output=dac alias=Fixture%20Adapter'
# the alias last on the longest line Q2BT/1 can send: a connected device's 248-byte name (BlueZ's most), every byte
# percent-encoded, so the alias is read only when the whole line is kept
GS_BT_ALIAS = ('status power=1 state=connecting device=AA:BB:CC:DD:EE:01 name=' + '%C3%A9' * 124 + ' kind=headphones '
               'codec=aptX-HD battery=100 output=bluetooth alias=Fixture%20Q2')
TO_NAME = GS_TO_BT + ['key centre', 'rest', 'tick 1', 'rest', 'key centre', 'run 100']  # Guest Play > Name, on the strip
TO_RENAME = GS_TO_BT + ['key centre', 'rest', 'tick 7', 'rest', 'key centre', 'rest', 'key centre', 'run 100']  # Sam's Rename
TO_PASS = GS_TO_BT + ['key centre', 'rest', 'tick 8', 'rest', 'key centre', 'rest', 'tick 2', 'rest', 'key centre', 'run 100']


def strip_run(binary, work, name, lines, answers=None, options=(), told=None):
    """A script on Guest Play's settings with its services answering (answers over the usual ones): the pictures (also
    to $Q2UI_PAGES/strip as NAME-PIC.png when set), the Q2GUEST/1 verbs sent, the strip's trace lines (each a dict,
    its frame's time t in microseconds among them) and the whole trace."""
    held = {}
    keep = os.environ.get('Q2UI_PAGES')

    def start(d):
        (d/'vamp').mkdir()
        got = {'caps': [GUEST_CAPS], 'status': [GUEST_IDLE], 'watch': ['ok'], 'trusted': [SAM, 'ok']}
        got.update(answers or {})
        held['guest'] = Service(d/'vamp/guest.sock', 'Q2GUEST/1', got)
        held['bt'] = Service(d/'vamp/bt.sock', 'Q2BT/1', {'caps': [BT_CAPS], 'status': ['status power=1 state=on device= name= '
                                                                                      'kind= codec= battery=-1 output=dac']})
        held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [PLAY_CAPS], 'now': [PLAY_NOW]})
        held['d'] = d
        if told is not None:  # Vamp OS composes the status text itself: the gate's words are a file of q2gate's
            (d/'words').write_text('tick\n' if 'tick=1' in told else '')
    # with told (the status file's text), q2ui has its pipe too and what it wrote down it is kept (strip_run.said)
    got = script(binary, work, 20, lines, '--page', 'home', '--api-dir', '@vamp', '--gate-words', '@words', *options, now=PLAY_FILE, before=start,
                 code=None, queue=told is not None, ctl=told is not None, clicks=None)
    _, pics, stats = got[:3]
    strip_run.said = got[4] if told is not None else []
    strip_run.stats = stats  # the run's stats, for a check of its cost (kb_cost)
    strip_run.dir = held['d']  # ... and its folder
    for k in ('guest', 'bt', 'play'):
        held[k].close()
    if keep:
        (pathlib.Path(keep)/'strip').mkdir(parents=True, exist_ok=True)
        for pic in pics:
            save_png(pics[pic], pathlib.Path(keep)/'strip'/f'{name}-{pic}.png')
    text = (held['d']/'trace').read_text()
    frames = [{k: int(v) for k, v in (p.split('=', 1) for p in f.split())} for f in text.splitlines() if ' strip=' in f]
    verbs = [g for g in held['guest'].lines[1:] if g.split(' ')[0] not in ('caps', 'status', 'watch', 'trusted')]
    return pics, verbs, frames, text


def strip_entry(binary, work):
    """The letter strip (ui/entry.c and ui/kb_strip.c, patch/search_strip.c's for a name's or a box's page), on Guest Play's Name, a
    Trusted Guest's Rename and the hotspot's Password (ui/guest_set.c, patch/guest_ui.c), each sending its Q2GUEST/1 verb
    with the text typed: a word by the wheel and Centre, the set switch and the space, the cursor moved and a character put
    in the middle, Previous held erasing sooner each time, one turn stopping at either end, Return shutting the strip and
    then leaving with nothing sent, the return key and Play/Pause submitting, done's error kept on the strip as a toast,
    the most bytes, a password's dots, taps and a drag on the strip, a tap in the text, the key pop and the cursor's blink.
    Pictures to $Q2UI_PAGES/strip when set."""
    good = True

    def run(name, lines, answers=None):
        return strip_run(binary, work, name, lines, answers)

    # a word by the wheel and Centre: Previous held erases "Test Q2" to "Te" (five erases in 2.1 s, the gaps 500, 425,
    # 361 and 306 ms; even gaps of 500 make four), Previous puts the cursor after T, Centre types a there; Next, three
    # ticks to d; a turn back stops on the switcher, Centre picks ABC; B; a turn on stops on the return key, one tick
    # back is the space, one more Z; Play/Pause submits. The hold goes as the Q2's keys send it (ui/input.c): down, the
    # hold at KEY_HOLD_MS, and its release as a let, not a key up
    pics, verbs, frames, _ = run('type', TO_NAME + [
        'shot @open.ppm', 'down prev', 'run 600', 'hold prev', 'run 1500', 'let prev', 'run 100', 'key prev', 'key centre', 'key next', 'tick 3', 'run 400',
        'key centre', 'tick -10', 'run 400', 'key centre', 'tick 2', 'run 400', 'key centre', 'shot @typed.ppm', 'tick 30', 'run 400',
        'tick -1', 'run 400', 'key centre', 'tick -1', 'run 400', 'key centre', 'key play', 'api', 'rest'])
    good &= check('Typed on the strip: Previous held erases sooner each time, Previous moves the cursor and Centre types there, '
                  'a turn stops at the switcher (Centre: ABC) and at the return key, the space; Play/Pause sends name TEXT',
                  verbs == ['name TaedB%20Z'], verbs)
    good &= check('The strip opens on a, the cursor after the name, and closes as the name is sent',
                  bool(frames) and frames[0]['stop'] == 1 and frames[0]['cur'] == 7 and frames[0]['len'] == 7 and frames[-1]['strip'] == 1,
                  frames[:1])

    # Return shuts the strip (the ticks then move nothing, Centre opens it again and types nothing), the next Return leaves
    pics, verbs, frames, text = run('return', TO_NAME + [
        'key centre', 'key return', 'run 100', 'shot @shut.ppm', 'tick 2', 'run 100', 'key centre', 'run 100', 'key return',
        'key return', 'api', 'rest', 'rows @back.txt'])
    shut = [f for f in frames if not f['strip']]
    good &= check('Return shuts the strip, never a submit: the wheel moves nothing while it is shut, Centre opens it again '
                  'without typing, and Return twice leaves with nothing sent',
                  not verbs and bool(shut) and all(f['stop'] == 1 and f['len'] == 8 for f in shut) and frames[-1]['len'] == 8
                  and frames[-1]['strip'] == 0 and any(f['strip'] for f in frames[frames.index(shut[0]):]),
                  f'{verbs} {[(f["strip"], f["stop"], f["len"]) for f in frames[::20]]}')
    good &= check('... back on the settings', 'gpage=1' in text.splitlines()[-1], text.splitlines()[-1][:80])

    # done's error stays on the strip: an empty Rename is not a name; then a by the return key, reached by one turn
    pics, verbs, frames, text = run('rename', TO_RENAME + [
        'down prev', 'run 4000', 'up prev', 'run 100', 'key play', 'api', 'run 200', 'shot @error.ppm', 'key centre', 'tick 40',
        'run 400', 'shot @onret.ppm', 'key centre', 'api', 'rest'])
    after = text[text.index('len=0'):] if 'len=0' in text else ''
    good &= check("done's error keeps the strip open with the reason as a toast (an empty Rename); the return key, one turn "
                  'away, then sends rename MAC TEXT', verbs == ['rename AA:BB:CC:DD:EE:03 a'] and 'toast=on' in after
                  and bool(frames) and frames[-1]['stop'] == 28, f'{verbs} {frames[-1:]}')

    # the most bytes: Guest Play's name takes 30
    _, verbs, frames, _ = run('max', TO_NAME + ['key centre'] * 30 + ['key play', 'api', 'rest'])
    good &= check('The name takes 30 bytes at most, the rest of the presses typing nothing', verbs == ['name Test%20Q2' + 'a' * 23]
                  and max(f['len'] for f in frames) == 30, f'{verbs} {max(f["len"] for f in frames) if frames else None}')

    # the hotspot's password: dots (the picture 700 ms open, the cursor's blink unlit); a tap types a, a tap on the switcher picks ABC, a drag of 95 px to the left moves the
    # highlight five cells on (to E) and types nothing, Centre types E, a tap at the text's start puts the cursor there,
    # Centre types E again, and a tap on the return key submits
    pics, verbs, frames, _ = run('password', TO_PASS + [
        'run 600', 'shot @dots.ppm', f'touch {STRIP_RUN_X + 9} 271', 'lift', 'run 50', 'touch 60 271', 'lift',
        'swipe 250 271 155 271 300', 'run 50', 'key centre', 'touch 56 128', 'lift', 'key centre', 'touch 318 271', 'lift', 'api', 'rest'])
    good &= check('Taps type a character, cycle the set and submit; a drag along the strip moves the highlight a cell per 19 px '
                  'and types nothing; a tap in the text puts the cursor at its start: hotspot pass TEXT sent',
                  verbs == ['hotspot pass Etulip-river-42aE'], verbs)
    dots = pics.get('dots')
    if dots:
        ink = lambda y0, y1: sum(1 for y in range(y0, y1) for x in range(56, 300) if dots.at(x, y)[0] > 120)
        good &= check("The password shows as dots: ink on the dots' line, none where tulip's t and l rise",
                      ink(125, 132) > 40 and ink(114, 121) == 0, f'{ink(125, 132)} on the line, {ink(114, 121)} above')
    else:
        good &= check('The password picture was taken', False, sorted(pics))

    # the character just typed shows in place of its dot, whatever frame the press falls on (odd or even us in)
    peeks = []
    for extra in ([], ['run 1']):
        _, _, frames, _ = run('peek', TO_PASS + ['run 100'] + extra + ['key centre', 'run 100'])
        peeks.append(frames[-1].get('peek') if frames else None)
    good &= check("A password's character just typed shows for a second, on frames an odd and an even number of us in",
                  peeks == [1, 1], peeks)

    # a password under 8 bytes is turned away, the strip staying open
    _, verbs, frames, text = run('short', TO_PASS + [
        'down prev', 'run 4000', 'up prev', 'key centre', 'key centre', 'key centre', 'key play', 'api', 'run 300', 'key return',
        'key return', 'api', 'rest'])
    good &= check('A password under 8 bytes is not sent: its toast, and the strip still open after it',
                  not verbs and 'toast=on' in text and any(f['strip'] and f['len'] == 3 for f in frames[-30:]), verbs)

    # the key pop: a tick lands on b, its bubble up at once and gone 300 ms on; inside a spin none until it stops, then one
    pics, verbs, frames, _ = run('pop', TO_NAME + ['run 400', 'tick 1', 'run 100', 'shot @pop.ppm', 'run 400', 'shot @nopop.ppm',
                                                   'tick 8', 'run 1000', 'run 1300'])
    lit = next((i for i, f in enumerate(frames) if f['stop'] == 2), None)
    if lit is None:
        good &= check('A tick moved the highlight to b', False, frames[-1:])
    else:
        up = [f['pop'] for f in frames[lit:lit + 30]]
        spin = next(i for i, f in enumerate(frames) if f['stop'] == 3)
        during = [f['pop'] for f in frames[spin + 1:spin + 8]]
        later = [f['pop'] for f in frames[spin + 8:spin + 60]]
        good &= check('The pop shows as the wheel lands on a character and goes 300 ms after',
                      up[0] == 1 and 16 <= up.count(1) <= 20 and up[-1] == 0, up)
        good &= check('A spin shows no pop until it stops, then one', during == [0] * 7 and 1 in later and later[-1] == 0, f'{during} {later}')
        blink = [f['lit'] for f in frames[spin + 60:]]
        flips = [i for i in range(1, len(blink)) if blink[i] != blink[i - 1]]
        good &= check('The cursor blinks, 530 ms on and 530 off', len(flips) >= 2 and all(29 <= b - a <= 34 for a, b in zip(flips, flips[1:])),
                      flips)
    shot, gone = pics.get('pop'), pics.get('nopop')
    head = (STRIP_RUN_X + STRIP_CELL - 6 + 3, STRIP_Y + 5 + 24 - 66 + 15)  # b's bubble: its head, left of the big b
    good &= check("The pop's bubble is drawn in the accent over the strip, and gone after",
                  bool(shot and gone) and shot.at(*head) == ACCENT and gone.at(*head) != ACCENT,
                  f'{shot.at(*head) if shot else None} {gone.at(*head) if gone else None}')
    return good


# Q2NET/1's caps with join (network.md's since 3b09f775, as NET_CAPS below), and a Q2NET/1's from before join
NET_CAPS_JOIN = 'caps status scan networks add forget join wake hold off smart time watch'
NET_CAPS_NO_JOIN = 'caps status scan networks add forget wake hold off smart time watch'
NET_ON = 'status state=connected ssid=Fixture%20Home ip=10.0.0.2 smart=1 held=300'
NET_OFF = 'status state=off ssid= ip= smart=1 held=0'
NET_SEARCH = 'status state=searching ssid= ip= smart=1 held=300'  # on, joined to none
# a scan: Fixture Net heard twice (its stronger kept), an open network, the connected one, a name with a space and a %
NET_SCAN = ['ap ssid=Fixture%20Cafe signal=-70 secure=0', 'ap ssid=Fixture%20Home signal=-50 secure=1',
            'ap ssid=Fixture%20Net signal=-80 secure=1', 'ap ssid=Fixture%20Net signal=-60 secure=1', 'ok']
NET_SAVED = ['network ssid=Fixture%20Home', 'ok']
TO_WIFI = ['api', 'rest', 'tick 7', 'rest', 'key centre', 'rest', 'key centre', 'api', 'rest', 'api', 'rest']  # Settings > Wi-Fi


def wifi_net(binary, work):
    """Settings > Wi-Fi on Vamp OS over Q2NET/1 (ui/page_wifi.c, docs/platform/network.md): the page asks for the saved
    networks and a scan as it opens; the rows are the switch, the networks heard (a name once, at its strongest) with
    the connected one first and its state, each signal's glyph and a lock for secure=1, and Search Again (scan); the
    switch stands as status says and sends off and wake; Centre on an open network sends add SSID; on a secure one not
    saved the letter strip opens for its password (dots, a field of its own) and its submit sends add SSID PASSPHRASE,
    an err kept on the strip as its toast and an ok closing it with the network joining first; Centre on a saved one
    sends join SSID (wake without join in caps), a watch's join failed showing Wrong password or Couldn't connect on it,
    an err a toast; a name in wpa_supplicant's \\xNN escapes is drawn decoded; Centre held on a saved network asks
    Forget on the danger card (its lit row gray, never the accent), forget SSID sent only at its Forget. Pictures to
    $Q2UI_PAGES/wifi when set."""
    good = True
    keep = os.environ.get('Q2UI_PAGES')
    toasts = []  # each run's last toast (ui/notice.c toast_text), None for none

    def run(name, lines, answers=None, status=NET_ON, caps=NET_CAPS_JOIN):
        held = {}

        def start(d):
            (d/'vamp').mkdir()
            got = {'caps': [caps], 'status': [status], 'watch': ['ok'], 'scan': NET_SCAN, 'networks': NET_SAVED}
            got.update(answers or {})
            held['net'] = Service(d/'vamp/net.sock', 'Q2NET/1', got)
            held['bt'] = Service(d/'vamp/bt.sock', 'Q2BT/1', {'caps': [BT_CAPS], 'status': [GS_BT]})
            held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [PLAY_CAPS], 'now': [PLAY_NOW]})
            held['d'] = d
        _, pics, stats = script(binary, work, 20, lines, '--page', 'home', '--api-dir', '@vamp', now=PLAY_FILE, before=start,
                                code=None)[:3]
        for k in ('net', 'bt', 'play'):
            held[k].close()
        d = held['d']
        if keep:
            (pathlib.Path(keep)/'wifi').mkdir(parents=True, exist_ok=True)
            for pic in pics:
                save_png(pics[pic], pathlib.Path(keep)/'wifi'/f'{name}-{pic}.png')
        rows = {p.stem: p.read_text(encoding='utf-8').splitlines() for p in d.glob('*.txt')}
        toasts.append(stats.get('toast_text'))
        text = (d/'trace').read_text()
        strip = [{k: int(v) for k, v in (p.split('=', 1) for p in f.split()) if k != 't'} for f in text.splitlines()
                 if ' strip=' in f]
        verbs = [v for v in held['net'].lines[1:] if v.split(' ')[0] not in ('caps', 'status', 'watch')]
        return rows, pics, verbs, strip, text

    # the rows; Search Again; then the switch off, its rows, and on again
    rows, pics, verbs, _, _ = run('networks', TO_WIFI + [
        'rows @rows.txt', 'shot @rows.ppm', 'tick 4', 'rest', 'key centre', 'api', 'rest', 'tick -9', 'rest', 'key centre', 'api',
        'rest', 'rows @off.txt', 'shot @off.ppm', 'key centre', 'api', 'rest'], {'off': ['ok', NET_OFF], 'wake': ['ok', NET_ON]})
    want = ['Wi-Fi', 'Networks', 'Fixture Home\t\tConnected\twifi_3 lock', 'Fixture Cafe\t\t\twifi_1',
            'Fixture Net\t\t\twifi_2 lock', 'Search Again']
    good &= check("Wi-Fi's rows from Q2NET/1: the switch, the connected network first with its state, each network once with "
                  'its signal and a lock for secure=1, then Search Again', rows.get('rows') == want, rows.get('rows'))
    good &= check('Opening the page asks for the saved networks and a scan; Search Again scans; the switch sends off, then '
                  'wake and a scan', verbs == ['networks', 'scan', 'scan', 'off', 'wake', 'scan'], verbs)
    good &= check('Off (status state=off), the page is the switch', rows.get('off') == ['Wi-Fi'], rows.get('off'))
    rows, _, verbs, _, _ = run('off', TO_WIFI + ['rows @off.txt'], status=NET_OFF)
    good &= check('Opened while status says state=off, the page is the switch, standing off, and nothing is scanned',
                  rows.get('off') == ['Wi-Fi'] and verbs == ['networks'], f"{rows.get('off')} {verbs}")

    # joined to none (Cafe, Home saved, Net): Centre on the open network saves it, joining first; a secure one's password
    # on the strip, an err staying on it as the toast, then ok closing it with that network joining; Centre on the saved
    # one asks for the radio, it joining
    pw = TO_WIFI + ['rows @none.txt', 'tick 1', 'rest', 'key centre', 'api', 'rest', 'rows @added.txt', 'tick 2', 'rest',
                    'key centre', 'run 400', 'tick 1', 'run 400'] + ['key centre'] * 8 + ['key prev'] * 8 + [
        'run 100', 'shot @dots.ppm', 'key play', 'api', 'run 200', 'shot @err.ppm', 'key play', 'api', 'rest', 'rows @joining.txt',
        'tick 2', 'rest', 'key centre', 'api', 'rest', 'rows @saved.txt']
    rows, pics, verbs, strip, text = run('password', pw, {'add': [['ok'], ['err network'], ['ok']]}, status=NET_SEARCH)
    joining = '\t\tConnecting…\t'
    good &= check("Joined to none, the networks in the scan's order, none with a state", rows.get('none') ==
                  ['Wi-Fi', 'Networks', 'Fixture Cafe\t\t\twifi_1', 'Fixture Home\t\t\twifi_3 lock', 'Fixture Net\t\t\twifi_2 lock',
                   'Search Again'], rows.get('none'))
    good &= check('Centre on an open network sends add SSID and asks for the saved networks again; it is joining, first',
                  verbs[2:4] == ['add Fixture%20Cafe', 'networks'] and
                  rows.get('added', [''] * 3)[2:3] == [f'Fixture Cafe{joining}wifi_1'], f"{verbs} {rows.get('added')}")
    good &= check('Centre on a secure network not saved opens the strip for its password and each submit sends add SSID '
                  'PASSPHRASE percent-encoded', verbs[4:7] == ['add Fixture%20Net bbbbbbbb', 'add Fixture%20Net bbbbbbbb',
                                                               'networks'] and bool(strip), f'{verbs} {strip[:1]}')
    after = text[text.index('strip=1'):] if 'strip=1' in text else ''
    good &= check("The err answer keeps the strip open (a second submit) with its toast; the ok closes it and the network "
                  'is joining, first', 'toast=on' in after and verbs.count('add Fixture%20Net bbbbbbbb') == 2 and
                  ' strip=' not in text.splitlines()[-1] and
                  rows.get('joining', [''] * 3)[2:3] == [f'Fixture Net{joining}wifi_2 lock'], rows.get('joining'))
    good &= check('Centre on a saved network not joined sends join SSID, it joining first',
                  verbs[7:] == ['join Fixture%20Home'] and rows.get('saved', [''] * 3)[2:3] == [f'Fixture Home{joining}wifi_3 lock'],
                  f"{verbs} {rows.get('saved')}")
    rows, _, verbs, _, _ = run('wake', TO_WIFI + ['tick 2', 'rest', 'key centre', 'api', 'rest', 'rows @saved.txt'],
                               status=NET_SEARCH, caps=NET_CAPS_NO_JOIN)
    good &= check("With a Q2NET/1 whose caps has no join, Centre on a saved network sends wake, it joining first",
                  verbs[2:] == ['wake'] and rows.get('saved', [''] * 3)[2:3] == [f'Fixture Home{joining}wifi_3 lock'],
                  f"{verbs} {rows.get('saved')}")

    # a join that fails, told to watchers: Wrong password for reason=key, Couldn't connect for reason=other, the network
    # first with it; a second Centre joins again
    failed = [['ok', 'join failed ssid=Fixture%20Home reason=key'], ['ok', 'join failed ssid=Fixture%20Home reason=other']]
    rows, _, verbs, _, _ = run('joinfail', TO_WIFI + ['tick 2', 'rest', 'key centre', 'api', 'rest', 'rows @key.txt',
                                                      'key centre', 'api', 'rest', 'rows @other.txt'], {'join': failed},
                               status=NET_SEARCH)
    good &= check("A join failed with reason=key shows Wrong password on that network, first",
                  rows.get('key', [''] * 3)[2:3] == ['Fixture Home\t\tWrong password\twifi_3 lock'], rows.get('key'))
    good &= check("Centre on it joins again; reason=other shows Couldn't connect, first",
                  verbs[2:] == ['join Fixture%20Home'] * 2 and
                  rows.get('other', [''] * 3)[2:3] == ["Fixture Home\t\tCouldn't connect\twifi_3 lock"],
                  f"{verbs} {rows.get('other')}")

    # a join refused: err card boot a toast, the network not joining; err no such network the toast Network not saved,
    # the saved networks asked again
    none = ['Wi-Fi', 'Networks', 'Fixture Cafe\t\t\twifi_1', 'Fixture Home\t\t\twifi_3 lock', 'Fixture Net\t\t\twifi_2 lock',
            'Search Again']
    rows, _, verbs, _, _ = run('cardboot', TO_WIFI + ['tick 2', 'rest', 'key centre', 'api', 'rest', 'rows @boot.txt'],
                               {'join': ['err card boot']}, status=NET_SEARCH)
    good &= check("join's err card boot is the toast Can't join on a card boot, the network not joining",
                  verbs[2:] == ['join Fixture%20Home'] and rows.get('boot') == none and toasts[-1] == "Can't join on a card boot",
                  f"{verbs} {rows.get('boot')} {toasts[-1]}")
    rows, _, verbs, _, _ = run('notsaved', TO_WIFI + ['tick 2', 'rest', 'key centre', 'api', 'rest', 'rows @gone.txt'],
                               {'join': ['err no such network']}, status=NET_SEARCH)
    good &= check("join's err no such network is the toast Network not saved, the saved networks asked again",
                  verbs[2:] == ['join Fixture%20Home', 'networks'] and rows.get('gone') == none
                  and toasts[-1] == 'Network not saved', f"{verbs} {rows.get('gone')} {toasts[-1]}")

    # a name past ASCII: status and a scan's ap lines carry wpa_supplicant's \xNN escapes (q2netd passes its text on),
    # networks and join percent-encoded UTF-8; each drawn as the same name, the joined one once
    cafe_on = r'status state=connected ssid=Caf\xc3\xa9%20Test ip=10.0.0.3 smart=1 held=300'
    esc = {'scan': [r'ap ssid=Caf\xc3\xa9%20Test signal=-50 secure=1', 'ap ssid=Fixture%20Cafe signal=-70 secure=0', 'ok'],
           'networks': ['network ssid=Caf%C3%A9%20Test', 'ok'], 'join': ['ok', cafe_on]}
    rows, _, verbs, _, _ = run('escapes', TO_WIFI + ['rows @heard.txt', 'tick 1', 'rest', 'key centre', 'api', 'rest',
                                                     'rows @joined.txt'], esc, status=NET_SEARCH)
    good &= check("A scan's \\xNN-escaped name is drawn decoded, and is the saved network of that name",
                  rows.get('heard', [''] * 3)[2:4] == ['Café Test\t\t\twifi_3 lock', 'Fixture Cafe\t\t\twifi_1'],
                  rows.get('heard'))
    good &= check("Centre on it sends join with the name percent-encoded UTF-8; status's \\xNN-escaped name is the same "
                  "network, Connected, once", verbs[2:] == ['join Caf%C3%A9%20Test'] and
                  rows.get('joined', [''] * 5)[2:4] == ['Café Test\t\tConnected\twifi_3 lock', 'Fixture Cafe\t\t\twifi_1'],
                  f"{verbs} {rows.get('joined')}")
    dots = pics.get('dots')
    if dots:  # the field's text line (ui/entry.c's field, y 106 to 150): dots on it, nothing where b's ascender would rise
        ink = lambda y0, y1: sum(1 for y in range(y0, y1) for x in range(62, 300) if dots.at(x, y)[0] > 120)  # the cursor at 56
        good &= check("The password shows as dots: ink on the dots' line, none where b's ascenders rise",
                      ink(125, 132) > 40 and ink(114, 121) == 0, f'{ink(125, 132)} on the line, {ink(114, 121)} above')
    else:
        good &= check('The password picture was taken', False, sorted(pics))

    # Centre held on the saved network: the danger card, its lit row gray; Cancel forgets nothing, Forget Network does
    rows, pics, verbs, _, text = run('forget', TO_WIFI + [
        'tick 1', 'rest', 'down centre', 'hold centre', 'rest', 'shot @cancel.ppm', 'key centre', 'rest',
        'down centre', 'hold centre', 'rest', 'tick 1', 'rest', 'shot @forget.ppm', 'key centre', 'api', 'rest'],
        {'forget': ['ok'], 'networks': [NET_SAVED, ['ok']]})
    good &= check('Centre held on a saved network asks first: Cancel sends nothing, Forget Network sends forget SSID and '
                  'asks for the saved networks again', verbs[2:] == ['forget Fixture%20Home', 'networks'], verbs)
    lit = pics.get('forget')
    platter = (0x3a, 0x3a, 0x3c)
    grey = [y for y in range(44, 302) if lit and lit.at(55, y) == platter]
    accent = lit and any(lit.at(x, y) == ACCENT for y in range(44, 302, 2) for x in range(42, 333, 3))
    good &= check("On the danger card the lit row, Forget Network, is the gray platter, never the accent",
                  len(grey) >= 28 and not accent, f'{len(grey)} gray rows, accent {accent}')
    return good


def strip_first(frames, test, start=0):
    """The index of the first frame from start that passes test, else None."""
    return next((i for i in range(start or 0, len(frames)) if test(frames[i])), None)


PASS_LEN, LOUPE_TOP, LOUPE_LINE = 14, 50, (0x6e, 0x6e, 0x6e)  # tulip-river-42; the loupe's top over the field (ui/entry.c lay)
NAME_Y = 106  # Guest Play's Name row: its box y 90 to 122, the text's line


def strip_touch(binary, work):
    """The letter strip's touch and holds (ui/entry.c and ui/kb_strip.c, the payload's ss_grab, ss_hold_* and search_strip_close). On the
    hotspot's Password field, a finger held still in the text puts the cursor at the press and shows the loupe 250 ms on,
    grown from half size over 100 ms (whole at once under Reduce Motion), drawn over the status row; a drag shows it at
    once and the cursor follows; held at an edge that cuts the text it nudges the cursor a character every 150 ms until
    that end is in view. On Guest Play's Name, a double tap selects a word (the accent behind it, a handle at either end)
    and a triple tap the text; typing replaces it, Previous held deletes it, Previous and Next collapse it; a drag on
    from the double tap or on a handle moves an end. Return held shows its card at 200 ms and closes the page at 600 ms,
    never Control Center; let go sooner it is a press. A swipe right from the left edge shuts the open strip. Times are
    q2ui's own, the trace's t. Pictures to $Q2UI_PAGES/strip when set."""
    good = True

    # held still at x 120: the cursor there, the loupe 250 ms on and grown 100 ms later; the lift leaves the cursor
    pics, _, frames, _ = strip_run(binary, work, 'loupe', TO_PASS + ['run 600', 'touch 120 128', 'run 400', 'shot @loupe.ppm', 'lift',
                                                                     'run 100', 'shot @after.ppm'])
    press = strip_first(frames, lambda f: f['cur'] != PASS_LEN)
    shown = strip_first(frames, lambda f: f['loupe'] >= 0, press)
    if press is None or shown is None:
        good &= check('A finger held in the text moved the cursor and showed the loupe', False, frames[-1:])
    else:
        at, whole = frames[press]['cur'], strip_first(frames, lambda f: f['loupe'] == 100, shown)
        dt = (frames[shown]['t'] - frames[press]['t']) / 1000
        grow = [f['loupe'] for f in frames[shown:(whole or shown) + 1]]
        good &= check('A finger held still in the text puts the cursor at the press and shows the loupe 250 ms on',
                      0 < at < PASS_LEN and 250 <= dt < 267 and all(f['cur'] == at for f in frames[press:]), f'cur {at}, {dt} ms')
        good &= check('The loupe grows in from half its size over 100 ms, a step each frame',
                      whole is not None and grow[0] == 0 and grow == sorted(set(grow)) and
                      100 <= (frames[whole]['t'] - frames[shown]['t']) / 1000 < 117, grow)
        good &= check('The lift takes the loupe away and leaves the cursor', frames[-1]['loupe'] == -1 and frames[-1]['cur'] == at,
                      frames[-1:])
    up, gone = pics.get('loupe'), pics.get('after')
    if up and gone:
        line = [x for x in range(W) if up.at(x, LOUPE_TOP) == LOUPE_LINE]
        lens = sum(up.at(x, LOUPE_TOP + 2) == RAISED for x in line) >= len(line) - 3  # the zoomed cursor's 3 px reach that high
        ink = sum(1 for y in range(LOUPE_TOP + 6, LOUPE_TOP + 40) for x in line if up.at(x, y)[0] > 150)
        good &= check("The loupe's lens is drawn over the status row, its #6E6E6E line and raised ground, the text large in it, "
                      'and gone after the lift', len(line) >= 70 and lens and ink > 60 and
                      not any(gone.at(x, LOUPE_TOP) == LOUPE_LINE for x in range(W)), f'{len(line)} px of line, lens {lens}, ink {ink}')
    else:
        good &= check("The loupe's pictures were taken", False, sorted(pics))

    # a drag: the loupe at once, the cursor following the finger right
    _, _, frames, _ = strip_run(binary, work, 'drag', TO_PASS + ['run 600', 'touch 100 128', 'move 112 128', 'move 160 128',
                                                                 'move 220 128', 'lift', 'run 100'])
    press = strip_first(frames, lambda f: f['cur'] != PASS_LEN)
    curs = [f['cur'] for f in frames[press:]] if press is not None else []
    good &= check('A drag in the text shows the loupe at once and the cursor follows the finger; the lift leaves it',
                  bool(curs) and frames[press]['loupe'] == -1 and frames[press + 1]['loupe'] >= 0 and curs == sorted(curs)
                  and curs[-1] >= curs[0] + 4 and frames[-1]['loupe'] == -1, curs)

    # Reduce Motion: whole at once
    _, _, frames, _ = strip_run(binary, work, 'still', TO_PASS + ['run 600', 'touch 120 128', 'run 400', 'lift'],
                                options=('--reduce-motion',))
    shown = strip_first(frames, lambda f: f['loupe'] >= 0)
    good &= check('Under Reduce Motion the loupe shows whole at once', shown is not None and frames[shown]['loupe'] == 100,
                  frames[shown:shown + 1] if shown is not None else frames[-1:])

    # the nudge: 26 more characters cut the field's left; held at x 58 the cursor steps left every 150 ms, the text
    # scrolling under it, until the start is in view, when it goes to the finger's boundary
    _, _, frames, _ = strip_run(binary, work, 'nudge', TO_PASS + ['key centre'] * 26 + ['run 1100', 'touch 62 128', 'run 300',
                                                                                       'move 58 128', 'run 3000', 'lift'])
    start = strip_first(frames, lambda f: f['nudge'] == -1)
    steps = [frames[i]['t'] / 1000 for i in range(start or 0, len(frames)) if start is not None and frames[i]['nudge'] == -1
             and frames[i]['cur'] != frames[i - 1]['cur']]
    gaps = [b - a for a, b in zip(steps, steps[1:])]
    end = frames[-1]
    good &= check('Held at an edge that cuts the text, the finger nudges the cursor a character every 150 ms, the text '
                  'scrolling, until the start is in view',
                  start is not None and frames[start - 1]['scroll'] > 0 and len(gaps) >= 4 and all(133 < g < 167 for g in gaps)
                  and 145 <= sum(gaps) / len(gaps) <= 155 and end['scroll'] == 0 and end['nudge'] == 0 and end['cur'] == 0,
                  f'gaps {gaps}, end {end}')

    # selecting, on Guest Play's Name, "Test Q2" right-aligned in its box (y 90 to 122): a double tap on Test selects it
    # (the accent behind it, a handle at either end) and Centre's a replaces it
    tap = lambda x: [f'touch {x} {NAME_Y}', 'lift']
    pics, verbs, frames, _ = strip_run(binary, work, 'select', TO_NAME + ['run 600', 'shot @none.ppm'] + tap(291) + ['run 100'] + tap(291)
                                       + ['run 600', 'shot @word.ppm', 'key centre', 'key play', 'api', 'rest'])
    word = strip_first(frames, lambda f: f['mark'] >= 0)
    good &= check('A double tap selects the word there; typing replaces it: name a%20Q2 sent',
                  word is not None and (frames[word]['mark'], frames[word]['cur']) == (0, 4) and verbs == ['name a%20Q2'],
                  f'{frames[word:word + 1] if word is not None else None} {verbs}')
    none, sel = pics.get('none'), pics.get('word')
    if none and sel:
        lit = lambda p, ys: sum(1 for y in ys for x in range(262, 352) if p.at(x, y)[0] > p.at(x, y)[1] + 40)
        near = lambda p, ys: sum(1 for y in ys for x in range(262, 352) if all(abs(a - b) <= 12 for a, b in zip(p.at(x, y), ACCENT)))
        # the dots ride the box's 2 px accent line (y 90 and 120): seen past it, above and below
        band, lines, over, under = range(NAME_Y - 8, NAME_Y + 9), range(95, 118), range(86, 89), range(123, 125)
        good &= check("The selection is the accent behind the word, a handle's line at either end, its dot over the start "
                      'and under the end', lit(sel, band) > 80 and lit(none, band) == 0 and near(sel, lines) >= 30
                      and near(none, lines) == 0 and near(sel, over) >= 2 and near(sel, under) >= 2
                      and near(none, over) == near(none, under) == 0,
                      f'{lit(sel, band)} lit ({lit(none, band)} before), lines {near(sel, lines)}, dots {near(sel, over)} {near(sel, under)}')
    else:
        good &= check("The selection's pictures were taken", False, sorted(pics))

    # a triple tap selects the text; Previous held deletes it (and erases nothing more by 500 ms): name a sent
    _, verbs, frames, _ = strip_run(binary, work, 'all', TO_NAME + ['run 600'] + tap(291) * 3 + [
        'run 400', 'down prev', 'run 500', 'up prev', 'key centre', 'key play', 'api', 'rest'])
    whole = strip_first(frames, lambda f: f['mark'] == 0 and f['cur'] == 7)
    good &= check('A triple tap selects all of the text; Previous held deletes it, and typing goes in its place: name a sent',
                  whole is not None and verbs == ['name a'], verbs)

    # Next collapses a selection to its end, Previous to its start: then a typed at the start
    _, verbs, frames, _ = strip_run(binary, work, 'collapse', TO_NAME + ['run 600'] + tap(291) * 2 + ['run 400', 'key next', 'run 100']
                                    + tap(291) * 2 + ['run 400', 'key prev', 'key centre', 'key play', 'api', 'rest'])
    ends = [(f['mark'], f['cur']) for f in frames]
    nexted = strip_first(frames, lambda f: f['mark'] == -1 and f['cur'] == 4, strip_first(frames, lambda f: f['mark'] >= 0))
    good &= check('Next puts the cursor at a selection\'s end and Previous at its start: name aTest%20Q2 sent',
                  nexted is not None and verbs == ['name aTest%20Q2'], f'{verbs} {sorted(set(ends))}')

    # a drag on from a double tap on Q2 keeps the word and takes the end on the finger's side to the text's start; a
    # press on that end's handle then drags it right; Centre's a replaces what is left selected
    _, verbs, frames, _ = strip_run(binary, work, 'handle', TO_NAME + ['run 600'] + tap(335) + ['run 100', f'touch 335 {NAME_Y}',
                                    f'move 300 {NAME_Y}', f'move 276 {NAME_Y}', 'lift', 'run 400', f'touch 276 {NAME_Y}', f'move 287 {NAME_Y}',
                                    f'move 297 {NAME_Y}', 'lift', 'run 100', 'key centre', 'key play', 'api', 'rest'])
    dragged = strip_first(frames, lambda f: (f['mark'], f['cur']) == (7, 0))
    last = frames[-1] if frames else {}
    held = next((f for f in reversed(frames) if f['mark'] == 7 and f['cur'] > 0), None)
    good &= check("A drag on from a double tap keeps the word and moves the end on the finger's side; a handle drags its end; "
                  'typing replaces what is selected', dragged is not None and held is not None and 0 < held['cur'] < 5
                  and verbs == ['name ' + 'Test Q2'[:held['cur']] + 'a'], f'{verbs} {held} {last}')

    # Return held: Previous first marks the frame before Return goes down; the card 200 ms into the hold, its ring filling
    # a step each frame, and the page closed at 600 ms with nothing sent; the hold's own IN_KEY_HOLD after it opens no
    # Control Center on the settings under
    pics, verbs, frames, text = strip_run(binary, work, 'hold', TO_NAME + ['key prev', 'down return', 'run 300', 'shot @hold.ppm',
                                                                           'run 400', 'hold return', 'run 300', 'api', 'rest'])
    prev = strip_first(frames, lambda f: f['cur'] == 6)
    shown = strip_first(frames, lambda f: f['held'] >= 0)
    if prev is None or shown is None:
        good &= check('Return held showed its card', False, frames[-1:])
    else:
        down = frames[prev]['t'] + 16667
        ring = [f['held'] for f in frames[shown:]]
        good &= check('Return held shows its card 200 ms into the hold, the ring filling a step each frame, and closes the page '
                      'at 600 ms with nothing sent', 200 <= (frames[shown]['t'] - down) / 1000 < 217 and ring == sorted(set(ring))
                      and ring[0] < 10 and ring[-1] > 90 and 583 <= (frames[-1]['t'] - down) / 1000 < 600 and not verbs,
                      f"{(frames[shown]['t'] - down) / 1000} ms, ring {ring[:3]}..{ring[-2:]}, closed {(frames[-1]['t'] - down) / 1000} ms, {verbs}")
        good &= check("... back on the settings, the hold's own IN_KEY_HOLD opening no Control Center there",
                      'gpage=1' in text.splitlines()[-1] and 'fill0=' not in text, text.splitlines()[-1][:80])
    card = pics.get('hold')
    if card:
        near = lambda xy, rgb, d=14: all(abs(a - b) <= d for a, b in zip(card.at(*xy), rgb))
        white = sum(1 for y in range(182, 201) for x in range(90, 286) if min(card.at(x, y)) > 200)
        dim = card.at(305, 271)  # the return key's accent under the scrim, left of its check
        good &= check("The hold's card: the screen dimmed (the return key's accent too), the #1C1C1E card, the accent arc a quarter "
                      'round from the top, the #3A3A3C track still empty at the foot, its line in white',
                      near((80, 160), RAISED, 2) and near((203, 127), ACCENT, 40) and near((188, 165), OFF, 6) and white > 60
                      and 70 <= dim[0] <= 95, f'{card.at(80, 160)} {card.at(203, 127)} {card.at(188, 165)} {white} {dim}')
    else:
        good &= check("The hold's picture was taken", False, sorted(pics))

    # let go at 300 ms: the card goes and the release is Return's press, the strip shut, the page kept; Return leaves
    _, verbs, frames, text = strip_run(binary, work, 'letgo', TO_NAME + ['down return', 'run 300', 'up return', 'run 100', 'key return',
                                                                         'api', 'rest'])
    card = strip_first(frames, lambda f: f['held'] >= 0)
    after = strip_first(frames, lambda f: f['held'] == -1, card)
    good &= check('Let go before 600 ms, the card goes and the release shuts the strip, the page kept; Return then leaves',
                  card is not None and after is not None and frames[after]['strip'] == 0 and len(frames) > after + 3
                  and not verbs and 'gpage=1' in text.splitlines()[-1] and 'fill0=' not in text, f'{frames[after:after + 1]} {verbs}')

    # a press of Return shuts the strip whatever frame it falls on: a frame's time is odd or even by turns (16667 us)
    kept = []
    for extra in ([], ['run 1']):
        _, verbs, frames, text = strip_run(binary, work, 'press', TO_NAME + extra + ['key return', 'run 100'])
        kept.append(' strip=0 ' in text.splitlines()[-1] and not verbs)
    good &= check('A press of Return shuts the strip and keeps the page, on frames an odd and an even number of us in', kept == [True, True],
                  kept)

    # a hold whose press the strip never saw leaves at once
    _, verbs, frames, text = strip_run(binary, work, 'unseen', TO_NAME + ['hold return', 'run 300', 'api', 'rest'])
    good &= check("A Return hold whose press the strip never saw closes its page at once, not Control Center",
                  'gpage=1' in text.splitlines()[-1] and 'fill0=' not in text and not verbs, text.splitlines()[-1][:80])

    # the edge swipe: a drag right from x 60, and one down from the edge, leave the strip open; one right from the edge
    # shuts it as Return does (the ticks then move nothing); a second, on the shut strip, does nothing; Return leaves
    _, verbs, frames, text = strip_run(binary, work, 'swipe', TO_NAME + [
        'swipe 60 170 180 170 200', 'run 100', 'swipe 6 140 26 230 200', 'run 100', 'swipe 6 170 120 170 200', 'run 100', 'tick 2',
        'run 100', 'swipe 6 170 120 170 200', 'run 100', 'key return', 'api', 'rest'])
    shut = strip_first(frames, lambda f: f['strip'] == 0)
    after = frames[shut:] if shut is not None else []
    swipes = (shut or 0) > 30 and all(f['strip'] for f in frames[:shut])
    good &= check('A swipe right from the left edge shuts the open strip, the page kept, the ticks moving nothing after; a drag '
                  'from further in, or down from the edge, does not; a second swipe on the shut strip does nothing, and Return '
                  'leaves with nothing sent', swipes and len(after) > 30 and all(f['strip'] == 0 and f['stop'] == 1 for f in after)
                  and not verbs and 'gpage=1' in text.splitlines()[-1] and 'fill0=' not in text,
                  f'shut at {shut} of {len(frames)}, {verbs}, {text.splitlines()[-1][:60]}')
    return good


def save_png(picture, path):
    """A script's picture as a PNG (no Pillow here)."""
    import zlib

    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    rows = b''.join(b'\0' + picture.rgb[y * W * 3:(y + 1) * W * 3] for y in range(H))
    pathlib.Path(path).write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', W, H, 8, 2, 0, 0, 0)) +
                                   chunk(b'IDAT', zlib.compress(rows)) + chunk(b'IEND', b''))


GB18030 = b'\xc4\xe3\xba\xc3'  # two Han characters in GB18030: ill-formed as UTF-8, as q2libd sends a file it could not convert
LYRICS = {
    'word': ['lyrics id=2 kind=word source=file lines=3', 'line at=500 text=Hello%20world words=500:0,1500:6',
             'line at=2000 text=' + GB18030.decode('utf-8', 'surrogateescape') + ' words=', 'line at=4000 text=Again words=', 'ok'],
    'line': ['lyrics id=2 kind=line source=file lines=3', 'line at=0 text=First%20line words=',
             'line at=1000 text=Second%20line%2C%20long%20enough%20to%20wrap%20onto%20another%20row words=',
             'line at=3000 text=Third%20line words=', 'ok'],
    'plain': ['lyrics id=2 kind=plain source=tag lines=2', 'line at=-1 text=Line%20one words=', 'line at=-1 text=Line%20two words=', 'ok'],
    'none': ['err none'],
}


def lyrics_page(binary, work):
    """The lyrics page (ui/page_lyrics.c) over Q2LIB/1's `lyrics ID` (ui/lyrics.c), the song paused one second in: the
    playing line is the last started, a word-timed one lit part way between its word marks, line-timed whole; untimed
    lyrics have no playing line; a song with none says so; text that is not UTF-8 is drawn as one U+FFFD each ill-formed
    sequence. A swipe to the left on Now Playing opens it. Q2UI_PAGES=DIR saves the pictures there as lyrics-KIND.png."""
    good = True
    now = 'now title=Song artist=Ann album=First state=2 pos=1 len=200 volume=40 id=2'
    want_fffd = GB18030.decode('utf-8', 'replace').count('\ufffd')
    rows = {}
    for kind, answer in LYRICS.items():
        held = {}

        def start(d, held=held, answer=answer):
            (d/'vamp').mkdir()
            held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [PLAY_CAPS], 'now': [now], 'rating 0': ['err none']})
            held['lib'] = Service(d/'vamp/lib.sock', 'Q2LIB/1', {'lyrics 2': answer})
        trace, pictures, _, _ = script(binary, work, 20, ['api', 'rest', 'run 300', 'api', 'run 300', 'rest', 'shot @lyrics.ppm'], '--api-dir', '@vamp',
                                       '--api', 'auto', '--page', 'lyrics', queue=True, before=start)
        rows[kind] = trace[-1] if trace else {}
        asked = [x for x in held['lib'].lines if x.startswith('lyrics')]
        good &= check(f'the lyrics page asks Q2LIB/1 for the playing song\'s lyrics once ({kind})', asked == ['lyrics 2'], asked)
        for svc in held.values():
            svc.close()
        if os.environ.get('Q2UI_PAGES') and 'lyrics' in pictures:
            save_png(pictures['lyrics'], pathlib.Path(os.environ['Q2UI_PAGES'])/f'lyrics-{kind}.png')
    w, ln, pl, no = (rows[k] for k in ('word', 'line', 'plain', 'none'))
    good &= check('word-timed lyrics: three lines, the first playing one second in, lit part way between its word marks',
                  w.get('kind') == 4 and w.get('lines') == 3 and w.get('sel') == 0 and 0 < w.get('lit', 0), str(w))
    good &= check(f'a line that is not UTF-8 is drawn with one U+FFFD each ill-formed sequence ({want_fffd})',
                  w.get('fffd') == want_fffd, str(w.get('fffd')))
    good &= check('line-timed lyrics: the second line playing one second in, lit whole',
                  ln.get('kind') == 3 and ln.get('sel') == 1 and ln.get('lit', 0) > 100, str(ln))
    good &= check('untimed lyrics have no playing line and stand from the top', pl.get('kind') == 2 and pl.get('sel') == -1
                  and pl.get('scroll') == 0 and pl.get('lines') == 2, str(pl))
    good &= check("a song with no lyrics: none held, the page says so", no.get('kind') == 0 and no.get('lines') == 0, str(no))
    held = {}

    def start(d, held=held):
        (d/'vamp').mkdir()
        held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [PLAY_CAPS], 'now': [now], 'rating 0': ['err none']})
        held['lib'] = Service(d/'vamp/lib.sock', 'Q2LIB/1', {'lyrics 2': LYRICS['line']})
    trace, _, _, _ = script(binary, work, 20, ['api', 'rest', 'swipe 300 160 100 160 200', 'rest', 'run 300', 'api', 'run 300', 'rest'],
                            '--api-dir', '@vamp', '--api', 'auto', '--page', 'now', queue=True, before=start)
    for svc in held.values():
        svc.close()
    good &= check('a swipe to the left on Now Playing opens the lyrics', bool(trace) and trace[-1].get('lines') == 3, str(trace[-1:]))
    return good


def first_song(d):
    """The library's first song by the Songs page's order (ui/lib.c: name case aside, then id), held at row 1 under
    the Shuffle row: its id, title and album."""
    with sqlite3.connect(d/'library.db') as db:
        return db.execute('select id, name, album from songtable order by name collate nocase, id limit 1').fetchone()


def lyrics_fetch(binary, work):
    """Get Lyrics and Get Album Lyrics (ui/lyrics.c, Q2LIB/1's `lyrics fetch`, patch/onlinematch.c's words): on Vamp
    OS a card song's hold menu ends with them; each sends `watch`, then the fetch, on a connection of its own, and the
    outcome's watch line is said in a toast; a server song's menu has neither. A saved song's lyrics, held as none,
    are asked again when the lyrics page opens on it."""
    import urllib.parse
    good = True
    now = 'now title=Song artist=Ann album=First state=2 pos=1 len=200 volume=40 id=2'
    menu_lines = ['rest', 'down centre', 'hold centre', 'rest', 'rows @menu.txt']

    def fetched(pick, answers_for):
        held = {}

        def start(d):
            (d/'vamp').mkdir()
            held['song'] = first_song(d)
            held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [PLAY_CAPS], 'now': [now], 'rating 0': ['err none']})
            held['lib'] = Service(d/'vamp/lib.sock', 'Q2LIB/1', answers_for(*held['song']))
        _, pictures, stats, (_, _, d) = script(binary, work, 60, menu_lines + [f'tick {pick}', 'rest', 'shot @menu.ppm', 'key centre', 'rest',
                                                                       'api', 'run 30', 'shot @toast.ppm', 'rest'],
                                               '--api-dir', '@vamp', '--api', 'auto', queue=True, before=start)
        held['pictures'] = pictures
        menu = [r.split('\t')[0] for r in (d/'menu.txt').read_text().splitlines()] if (d/'menu.txt').exists() else []
        lines = list(held['lib'].lines)
        for svc in ('play', 'lib'):
            held[svc].close()
        return menu, lines, stats.get('toast_text'), held['song'], held['pictures']

    def keep(pictures, name):  # Q2UI_PAGES=DIR saves the pictures there as lyrics-NAME.png
        for shot_name, picture in pictures.items():
            if os.environ.get('Q2UI_PAGES'):
                save_png(picture, pathlib.Path(os.environ['Q2UI_PAGES'])/f'lyrics-{name}-{shot_name}.png')

    words = {'saved': 'Lyrics saved', 'none': 'Lyrics not found', 'offline': "Can't reach LRCLIB",
             'busy': 'LRCLIB stopped answering', 'unwritable': "Can't write to the card"}
    for state, said in words.items():
        menu, lines, toast, (sid, _, _), pictures = fetched(4, lambda sid, t, a, state=state: {f'lyrics fetch {sid}': ['ok', f'lyrics id={sid + 1} state=saved',
                                                                                                          f'lyrics id={sid} state={state}']})
        if state == 'saved':
            keep(pictures, 'fetch')
            good &= check('on Vamp OS a card song\'s hold menu ends with Get Lyrics and Get Album Lyrics',
                          menu == ['Play Next', 'Play Last', 'Go to Album', 'Go to Artist', 'Get Lyrics', 'Get Album Lyrics'], str(menu))
            good &= check('Get Lyrics sends watch, then lyrics fetch ID, on a connection of its own',
                          lines == ['Q2LIB/1', 'watch', f'lyrics fetch {sid}'], str(lines))
        good &= check(f'the song\'s outcome {state} (another song\'s passed over) says "{said}"', toast == said, repr(toast))
    album_cases = (
        ('done', lambda q, s: ['ok', f'lyrics id={s} state=saved', f'lyrics id={s + 1} state=had',
                               f'lyrics album={q}Other artist= state=done saved=9 none=0 had=0 failed=0',
                               f'lyrics album={q} artist= state=done saved=1 none=0 had=1 failed=0'], 'Album lyrics: 1 saved, 1 already had lyrics'),
        ('offline', lambda q, s: ['ok', f'lyrics id={s} state=offline', f'lyrics album={q} artist= state=offline saved=0 none=0 had=0 failed=2'],
         "Can't reach LRCLIB"),
        ('stopped', lambda q, s: ['ok', f'lyrics album={q} artist= state=offline saved=1 none=1 had=0 failed=2'],
         'LRCLIB stopped answering: 1 saved, 1 not found, 2 failed'),
        ('empty', lambda q, s: ['ok', f'lyrics album={q} artist= state=done saved=0 none=0 had=0 failed=0'],
         'Album lyrics: no songs on the card'),
        ('none', lambda q, s: ['err none'], 'No album songs on the card'))
    for name, answer, said in album_cases:
        menu, lines, toast, (sid, _, album), pictures = fetched(5, lambda sid, t, a, answer=answer: {
            f'lyrics fetch album={urllib.parse.quote(a, safe="")}': answer(urllib.parse.quote(a, safe=''), sid)})
        if name == 'done':
            keep(pictures, 'album')
            good &= check('Get Album Lyrics sends watch, then lyrics fetch album=AL, the album percent-encoded',
                          lines == ['Q2LIB/1', 'watch', f'lyrics fetch album={urllib.parse.quote(album, safe="")}'], str(lines))
        good &= check(f'the album\'s end ({name}) is summed up as Get Album Lyrics\' toast: "{said}"', toast == said, repr(toast))

    # a server song held first (its title sorts before the card's): no lyrics rows
    cat = pathlib.Path(work)/'lyrics-catalogue.db'
    db = sqlite3.connect(cat)
    db.execute('create table servertable(id integer, name, songer, album, track integer, fileurl, time integer, time_end integer, '
               'style, time_create integer)')
    db.execute("insert into servertable values (?, '0 Fixture Server Song', 'Artist', 'Album', 1, 'http://server/0', 0, 0, '', 0)", (0x40000000,))
    db.commit()
    db.close()
    held = {}

    def start(d):
        (d/'vamp').mkdir()
        held['lib'] = Service(d/'vamp/lib.sock', 'Q2LIB/1', {})
    _, _, _, (_, _, d) = script(binary, work, 60, ['rest', 'rows @songs.txt'] + menu_lines[1:], '--api-dir', '@vamp', '--api', 'auto', '--catalogue', cat,
                                queue=True, before=start)
    held['lib'].close()
    menu = [r.split('\t')[0] for r in (d/'menu.txt').read_text().splitlines()] if (d/'menu.txt').exists() else []
    songs = (d/'songs.txt').read_text().splitlines() if (d/'songs.txt').exists() else []
    good &= check("a server song's hold menu has no lyrics rows", songs[1:2] == ['0 Fixture Server Song'] and
                  menu == ['Play Next', 'Play Last', 'Go to Album', 'Go to Artist'], f'{songs[1:2]} {menu}')

    # lyrics held as none for the playing song, then saved: the lyrics page asks again
    held = {}

    def start(d):
        (d/'vamp').mkdir()
        sid = first_song(d)[0]
        held['sid'] = sid
        held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [PLAY_CAPS], 'now': [now.replace('id=2', f'id={sid}')],
                                                                 'rating 0': ['err none']})
        held['lib'] = Service(d/'vamp/lib.sock', 'Q2LIB/1', {f'lyrics {sid}': [['err none'], LYRICS['line']],
                                                             f'lyrics fetch {sid}': ['ok', f'lyrics id={sid} state=saved']})
    to_lyrics = ['key centre', 'rest', 'swipe 300 160 100 160 200', 'rest', 'api', 'run 300', 'api', 'run 300', 'rest']
    trace, _, _, _ = script(binary, work, 60, ['rest'] + to_lyrics + ['key return', 'rest', 'key return', 'rest', 'down centre', 'hold centre',
                                                                      'rest', 'tick 4', 'rest', 'key centre', 'rest', 'api', 'rest'] + to_lyrics,
                            '--api-dir', '@vamp', '--api', 'auto', queue=True, before=start)
    asked = [x for x in held['lib'].lines if x.startswith('lyrics')]
    for svc in ('play', 'lib'):
        held[svc].close()
    sid = held['sid']
    good &= check('a song whose lyrics the page held as none, saved, is asked again: its lyrics show',
                  asked == [f'lyrics {sid}', f'lyrics fetch {sid}', f'lyrics {sid}'] and bool(trace) and trace[-1].get('lines') == 3,
                  f'{asked} {trace[-1:]}')
    return good


def lyrics_tap(binary, work):
    """A tap on a timed line of the lyrics page other than the playing one seeks the song to its start, a whole second
    (Q2PLAY/1 `seek`, patch/nav/now_playing.c np_lyric_line); a tap on the playing line seeks nothing. Four one-row
    lines 51 px apart (page_lyrics.c: PITCH 30 and GAP 21), the second playing one second in, centred."""
    now = 'now title=Song artist=Ann album=First state=2 pos=1 len=200 volume=40 id=2'
    answer = ['lyrics id=2 kind=line source=file lines=4'] + [f'line at={ms} text=Line%20{i} words=' for i, ms in enumerate((0, 1000, 3000, 5000))] + ['ok']
    held = {}

    def start(d):
        (d/'vamp').mkdir()
        held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [PLAY_CAPS], 'now': [now], 'rating 0': ['err none']})
        held['lib'] = Service(d/'vamp/lib.sock', 'Q2LIB/1', {'lyrics 2': answer})
    view_y, step = 36, 51
    scroll = step + 30 / 2 - (320 - view_y) / 2  # the second line centred
    mid = lambda i: int(view_y + i * step - scroll + 15)
    trace, _, _, _ = script(binary, work, 20, ['api', 'rest', 'run 300', 'api', 'run 300', 'rest', f'touch 100 {mid(1)}', 'lift', 'rest', 'api',
                                               f'touch 100 {mid(2)}', 'lift', 'rest', 'api'],
                            '--api-dir', '@vamp', '--api', 'auto', '--page', 'lyrics', queue=True, before=start)
    seeks = [x for x in held['play'].lines if x.startswith('seek')]
    for svc in held.values():
        svc.close()
    return check('a tap on the third line seeks to its 3 s, one on the playing line nothing',
                 seeks == ['seek 3'] and [t.get('scroll') for t in trace if t.get('lines') == 4][:1] == [scroll], f'{seeks} {trace[-1:]}')


def lyrics_server(binary, work):
    """A server song's lyrics (an id from 0x40000000, docs/platform/library.md) are asked of Q2LIB/1 as a card song's
    are: its answer (source=server) is the page's lines; err offline, its server never answering, is No Lyrics."""
    now = 'now title=Song artist=Ann album=First state=2 pos=1 len=200 volume=40 id=1073741824'
    server = ['lyrics id=1073741824 kind=line source=server lines=2', 'line at=0 text=First%20line words=',
              'line at=5000 text=Second%20line words=', 'ok']
    good = True
    for name, answer in (('server', server), ('offline', ['err offline'])):
        held = {}

        def start(d):
            (d/'vamp').mkdir()
            held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [PLAY_CAPS], 'now': [now], 'rating 0': ['err none']})
            held['lib'] = Service(d/'vamp/lib.sock', 'Q2LIB/1', {'lyrics': answer})
        trace, _, _, _ = script(binary, work, 20, ['api', 'rest', 'run 300', 'api', 'run 300', 'rest'], '--api-dir', '@vamp',
                                '--api', 'auto', '--page', 'lyrics', queue=True, before=start)
        asked = [x for x in held['lib'].lines if x.startswith('lyrics')]
        for svc in held.values():
            svc.close()
        last = trace[-1] if trace else {}
        if name == 'server':
            good &= check("a server song's lyrics are asked with lyrics ID; its source=server answer is the page's lines",
                          asked == ['lyrics 1073741824'] and last.get('kind') == 3 and last.get('lines') == 2, f'{asked} {last}')
        else:
            good &= check("a server song's err offline: the page says it has none",
                          asked == ['lyrics 1073741824'] and last.get('kind') == 0 and last.get('lines') == 0, f'{asked} {last}')
    return good


def api_checks(runs, sent, mode):
    good = True
    stats, fifo, ids, sock = runs['vamp']
    demo_stats, demo_fifo, demo_ids, demo_sock = runs['demo']
    good &= check("With Vamp OS there, q2ui opens with the hello, caps and now, the song's rating, then watch",
                  sock[:5] == ['Q2PLAY/1', 'caps', 'now', 'rating 0', 'watch'], sock[:6])
    good &= check("What plays is Q2PLAY/1's now line, percent-decoded, with its rating's stars and like",
                  stats.get('api_vamp') == 1 and stats.get('api_play') == 1 and stats.get('title') == 'Alpha One%'
                  and stats.get('hearts') == 3 and stats.get('liked') == 1, {k: stats.get(k) for k in ('api_play', 'title', 'hearts', 'liked')})
    plays = [i for i, line in enumerate(sock) if line.startswith('play ')]
    demo_play = [f for f in demo_fifo if f.startswith('play ')]
    good &= check("A song chosen is Q2PLAY/1's play with the ids demo's list file got, naming Songs as its source "
                  "(from=page:Songs, for Up Next's From), and nothing down the FIFO",
                  len(plays) == 1 and demo_play and sock[plays[0]] == demo_play[0] + ' from=page:Songs'
                  and sock[plays[0] + 1:plays[0] + 1 + len(demo_ids)] == demo_ids and not [f for f in fifo if f.startswith('play')],
                  (sock[plays[0]] if plays else None, demo_play, fifo))
    vols, demo_vols = [x for x in sock if x.startswith('volume ')], [f for f in demo_fifo if f.startswith('volume ')]
    good &= check("The wheel's volume on Now Playing is Q2PLAY/1's volume, as demo's queue had it",
                  vols and vols == demo_vols, (vols, demo_vols))
    on_fifo, on_sock = [f for f in fifo if f.startswith('mode ')], [x for x in sock if x.startswith('mode')]
    if mode:
        good &= check("Shuffle's flip is Q2PLAY/1's mode, its caps naming it", on_sock == ['mode 1 -1'] and not on_fifo, (on_sock, fifo))
    else:
        good &= check("Shuffle's flip, a word Q2PLAY/1's caps lack, still goes down q2playd's FIFO", on_fifo == ['mode 1 -1'] and not on_sock,
                      fifo)
    likes = [x for x in sock if x.startswith('like ')]
    good &= check("The heart's flip of a liked song is Q2PLAY/1's like 0 for it, then its rating asked again",
                  likes == ['like 0 2'] and sock[sock.index('like 0 2') + 1] == 'rating 0'
                  and [f for f in demo_fifo if f.startswith('like ')] == ['like 2'], (likes, demo_fifo))
    if sent is not None:
        words = {x.split(' ')[0] for x in sock if not x.lstrip('-').isdigit()}
        good &= check("Every command q2ui sent is one playback.md's transcripts send", words <= sent, words - sent)
    good &= check('With --api demo, or no /run/vamp, nothing is said on the socket and the FIFO has the verbs',
                  demo_sock == [] and runs['none'][3] == [] and demo_stats.get('api_vamp') == 0
                  and runs['none'][0].get('api_vamp') == 0 and runs['none'][1] == demo_fifo, (demo_sock, runs['none'][1], demo_fifo))
    return good


def api_window(binary, work, caps):
    """A list of 1500 songs: Q2PLAY/1's play of every one from the song chosen, as demo's queue takes them."""
    held = {}
    lines = ['api', 'rest', 'tick 1300', 'rest', 'key centre', 'api', 'rest']
    out = {}
    for name in ('vamp', 'demo'):
        def start(d, name=name):
            (d/'vamp').mkdir()
            held[name] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [caps], 'now': [PLAY_NOW]})
        _, _, _, (fifo, ids, _) = script(binary, work, 1500, lines, '--api-dir', '@vamp', '--api', 'auto' if name == 'vamp' else 'demo',
                                         queue=True, before=start)
        out[name] = (fifo, ids, held[name].lines)
        held[name].close()
    demo_play = [f.split(' ', 1)[1] for f in out['demo'][0] if ' play ' in f]
    sock = out['vamp'][2]
    i = next((k for k, x in enumerate(sock) if x.startswith('play ')), None)
    return check("A list of 1500 is Q2PLAY/1's play of all 1500 from the song chosen, as demo's queue had it",
                 demo_play and i is not None and sock[i] == demo_play[0] + ' from=page:Songs' and demo_play[0].endswith(' 1500')
                 and sock[i + 1:i + 1501] == out['demo'][1], (demo_play, sock[i] if i is not None else None))


SYS_BATTERY = 'battery level=73 mv=3912 status=Discharging cable=0'  # docs/platform/system.md's stand-in
BT_BUDS = ('status power=1 state=connected device=AA:BB:CC:DD:EE:01 name=Fixture%20Buds kind=headphones codec=SBC rate=48000 kbps=0 '
           'battery=80 output=bluetooth relay=0 alias=Vamp')  # docs/platform/bt.md's stand-in
BT_OFF = 'status power=0 state=off device= name= kind= codec= battery=-1 output=dac'
NET_HOME = 'status state=connected ssid=Home ip=192.168.1.5 smart=1 held=0'
SYS_CAPS = 'caps screen awake brightness usb usb-dac usb-car standby power-off reboot sleep heat jack battery battery-history time find click hold about reset watch'
BT_CAPS = 'caps status power scan devices pair connect disconnect forget codec alias rename relay limit curve watch'
NET_CAPS = 'caps status scan networks add forget join wake hold off smart time watch'


def told_text(out, bt, btbatt, wifi, bton, cable, vol):
    """/tmp/q2ui.status as q2gate writes it (docs/gate.md, The files) for a config.ini with none of its keys"""
    return (f'out={out}\nbt={bt}\nbtbatt={btbatt}\nrelay=none\nlock=0\nsync=0\nsyncpm=0\noffline=0\nnet=1\nclock24=1\n'
            f'wifi={wifi}\nbton={bton}\nbtbusy=0\nairplay=0\ncar=0\nsmart=0\neq=0\nusb=Automatic\ncable={cable}\nbright=50\n'
            f'vol={vol}\nvolmax=100\n')


def api_status(binary, work):
    """The status row's states from Q2SYS/1, Q2BT/1 and Q2NET/1 (ui/api.c api_told) on Vamp OS: q2gate's file, byte for
    byte, for a headset playing with a jack plugged, Bluetooth off, on and idle, connecting, a car, and a headset linked
    while the wire takes the sound; a plug told by Q2SYS/1's watch asked again;
    and the status row drawn from them as from demo's file of the same text."""
    good = True
    pages = {name: vamp_page(name) for name in ('system', 'bt', 'network')}
    if all(pages.values()):
        lines = {name: [text for b in transcripts(page) for kind, text in b if kind == '<'] for name, page in pages.items()}
        good &= check("The stand-ins' battery and headset lines are system.md's and bt.md's",
                      SYS_BATTERY in lines['system'] and BT_BUDS in lines['bt'], '')
        good &= check("The stand-ins answer caps as system.md, bt.md and network.md do",
                      SYS_CAPS in lines['system'] and BT_CAPS in lines['bt'] and NET_CAPS in lines['network'], '')
        good &= check("The stand-in network's status has network.md's fields",
                      all(re.fullmatch(r, NET_HOME) for b in transcripts(pages['network']) for k, r in b
                          if k == '<~' and r.startswith('status ')), '')
    # the Bluetooth word by demo's rule (patch/status_row.c bt_slot) and q2gate's: none while off, on and idle, or the
    # sound goes to the wire; connecting; a car; any other connected device the rune; btbatt always -1
    idle = 'status power=1 state=on device= name= kind= codec= battery=-1 output=dac'
    out = ['jack po=0 bal=0']  # the jack's first answer, and its second (after the watch) when none is plugged
    cases = (('buds', BT_BUDS, told_text('other', 'rune', -1, 1, 1, 0, 40), ['jack po=1 bal=0']),
             ('off', BT_OFF, told_text('wire', 'none', -1, 1, 0, 0, 40), ['jack po=1 bal=0']),
             ('idle', idle, told_text('other', 'none', -1, 1, 1, 0, 40), out),
             ('connecting', idle.replace('state=on', 'state=connecting'), told_text('other', 'connecting', -1, 1, 1, 0, 40), out),
             ('car', BT_BUDS.replace('kind=headphones', 'kind=car'), told_text('other', 'car', -1, 1, 1, 0, 40), out),
             ('wire', BT_BUDS.replace('output=bluetooth', 'output=dac'), told_text('wire', 'none', -1, 1, 1, 0, 40), ['jack po=1 bal=0']))
    for name, bt_line, want, after in cases:
        held = {}

        def start(d, bt_line=bt_line, after=after):
            (d/'vamp').mkdir()
            held['sys'] = Service(d/'vamp/sys.sock', 'Q2SYS/1', {'caps': [SYS_CAPS], 'battery': [SYS_BATTERY], 'jack': [out, after],
                                                                 'watch': ['ok', 'jack po 1']})
            held['bt'] = Service(d/'vamp/bt.sock', 'Q2BT/1', {'caps': [BT_CAPS], 'status': [bt_line]})
            held['net'] = Service(d/'vamp/net.sock', 'Q2NET/1', {'caps': [NET_CAPS], 'status': [NET_HOME]})
            held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [PLAY_CAPS], 'now': [PLAY_NOW]})
        _, pics, _ = script(binary, work, 20, ['api', 'api', 'rest', 'told @told', 'shot @row.ppm'], '--page', 'home',
                            '--api-dir', '@vamp', before=start)[:3]
        d = pathlib.Path(held['sys'].s.getsockname()).parent.parent
        got = (d/'told').read_text()
        for s in held.values():
            s.close()
        good &= check(f"On Vamp OS ({name}) the status states are q2gate's file for the services' lines, byte for byte",
                      got == want, got)
        good &= check(f'A plug Q2SYS/1 told ({name}) was asked again: jack after the watch', held['sys'].lines[-1:] == ['jack'],
                      held['sys'].lines)
        _, demo_pics, _ = script(binary, work, 20, ['rest', 'shot @row.ppm'], '--page', 'home', '--api', 'demo',
                                 before=lambda d, w=want: ((d/'told').write_text(w), (d/'now').write_text(PLAY_FILE.replace('File Title', 'Alpha One%'))))[:3]
        a, b = pics['row'], demo_pics['row']
        diff = [(x, y) for y in range(BAR_H) for x in range(W) if a.at(x, y) != b.at(x, y)]
        same = not diff
        if diff and os.environ.get('Q2UI_KEEP'):
            for pic, side in ((a, 'vamp'), (b, 'demo')):
                pathlib.Path(f"{os.environ['Q2UI_KEEP']}/{name}-{side}.ppm").write_bytes(b'P6\n%d %d\n255\n' % (W, H) + pic.rgb)
        good &= check(f"The status row ({name}) is drawn from them as from demo's file of the same text", same,
                      diff and (min(diff), max(diff), len(diff)))
    return good


def screen_dark(binary, work):
    """The Q2 has no backlight device (its light is stock's PWM), so the screen's state is its owner's word: Q2SYS/1's
    screen on Vamp OS, demo's dark= in its status file otherwise. Dark, a press only wakes: no tick moves, Centre plays
    nothing, and on Vamp OS a key other than Centre (116, the power key: q2sysd lights at its release dark) asks Q2SYS/1
    for `screen on`; lit again, the same press acts. Lit on Vamp OS, Now Playing's Centre hold asks `screen off`, a Centre
    held toward q2sysd's 3 s power off selects nothing at its release, and 116 from the other two devices that send it
    (event0 the PMIC's key, event2 the touch panel's dark double tap) does nothing: Centre is read from event1 alone."""
    good = True

    def start(before):
        d = folder(work, 40)
        (d/'input').mkdir()
        for k in (0, 1, 2, 3):
            os.mkfifo(d/'input'/f'event{k}')
        os.mkfifo(d/'cmdq')
        return before(d), d

    # Vamp OS: q2sysd says the screen is off; its answer to `screen on` is its watchers' event
    def vamp(d):
        (d/'vamp').mkdir()
        return Service(d/'vamp/sys.sock', 'Q2SYS/1', {'caps': [SYS_CAPS], 'battery': [SYS_BATTERY], 'jack': ['jack po=0 bal=0'],
                                                       'screen': ['screen off'], 'screen on': [['ok'], ['ok', 'screen on']]})
    sys_svc, d = start(vamp)
    r = Run(binary, work, 40, '--api-dir', d/'vamp', '--api', 'auto', at=d)
    try:
        r.rest()
        r.ticks(2)
        r.key(KEY_CENTRE)
        time.sleep(0.6)
        quiet, played, asked = r.rest()['ticks'], r.sent(), [x for x in sys_svc.lines if x == 'screen on']
        # a question asked dark lights the screen through Q2SYS/1 (q2sysd answers ok and, this once, stays dark)
        c = Client(d/'ui.sock')
        c.ask('ask q-1 Title Body Yes')
        time.sleep(0.5)
        question = [x for x in sys_svc.lines if x == 'screen on']
        c.ask('withdraw q-1'), c.line()
        c.close()
        r.key(KEY_RETURN)
        time.sleep(0.8)
        woke = [x for x in sys_svc.lines if x == 'screen on']
        r.ticks(2)
        r.key(KEY_CENTRE)
        time.sleep(0.6)
        lit, played_lit = r.rest()['ticks'], r.sent()
        good &= check('On Vamp OS with Q2SYS/1 saying the screen is off, the wheel and Centre do nothing and Centre asks '
                      'nothing (the power key is q2sysd\'s)', quiet == 0 and played == [] and asked == [], f'{quiet} ticks, {played}, {asked}')
        good &= check('A question asked dark asks Q2SYS/1 for screen on', question == ['screen on'], sys_svc.lines)
        good &= check('Return pressed dark asks Q2SYS/1 for screen on, once', woke == ['screen on'] * 2, sys_svc.lines)
        good &= check('Lit again by its event, the wheel moves and Centre plays', lit == 2 and len(played_lit) == 1, f'{lit} ticks, {played_lit}')
        # Now Playing (the play opened it). Centre held toward the power off (q2sysd's, at 3 s): nothing at its release,
        # where a release taken would be Now Playing's hold, the screen off. Then held 450 ms: Q2SYS/1's screen off
        r.hold(KEY_CENTRE, 3.2)
        time.sleep(0.4)
        held = r.sent() + [x for x in sys_svc.lines if x == 'screen off']
        r.hold(KEY_CENTRE, 0.45)
        time.sleep(0.4)
        good &= check("Now Playing's Centre hold asks Q2SYS/1 for screen off", 'screen off' in sys_svc.lines, sys_svc.lines[-3:])
        r.key(KEY_RETURN)
        time.sleep(0.8)
        r.sent()
        # 116 from the PMIC's key (event0, axp2101-pek) and the touch panel's dark double tap (event2, hyn_ts): q2ui reads
        # Centre from md-gpio-keys (event1) alone, so neither selects, and one press seen on both counts once
        other = [os.open(d/'input/event0', os.O_RDWR), os.open(d/'input/event2', os.O_RDWR)]
        for fd in other:
            os.write(fd, event(EV_KEY, KEY_CENTRE, 1) + event(EV_SYN, 0, 0) + event(EV_KEY, KEY_CENTRE, 0) + event(EV_SYN, 0, 0))
        time.sleep(0.6)
        others = r.sent()
        for fd in other:
            os.close(fd)
        good &= check('Lit, Centre held 3.2 s on Now Playing does nothing at its release (no screen off, no seek), and 116 on '
                      'event0 (axp2101-pek) or event2 (hyn_ts) plays nothing on Songs', held == [] and
                      not any(' play ' in f' {x} ' for x in others), f'{held} {others}')
    finally:
        r.proc.kill(), r.proc.wait(timeout=5), os.close(r.queue), sys_svc.close()

    # demo: dark= in its status file (patch/q2ui_gate.c tell)
    _, d = start(lambda d: (d/'told').write_text('dark=1\n'))
    r = Run(binary, work, 40, at=d)
    try:
        r.rest()
        r.ticks(2)
        r.key(KEY_CENTRE)
        time.sleep(0.6)
        quiet, played = r.rest()['ticks'], r.sent()
        (d/'told').write_text('dark=0\n')
        time.sleep(0.6)
        r.ticks(2)
        r.key(KEY_CENTRE)
        time.sleep(0.6)
        lit, played_lit = r.rest()['ticks'], r.sent()
        good &= check("With demo's dark=1 the wheel and Centre do nothing; at dark=0 they act",
                      quiet == 0 and played == [] and lit == 2 and len(played_lit) == 1, f'{quiet}/{played} then {lit}/{played_lit}')
    finally:
        r.proc.kill(), r.proc.wait(timeout=5), os.close(r.queue)
    return good


def stats_rests(binary, work):
    """dropped counts refreshes a motion missed, not the rests between motions (a device read, 2026-11-28: 294 dropped
    against 180 frames, every motion frame one refresh after the last): ticks a rest apart, each glide played out,
    report no drop and no gap over a refresh. Home's ticks, and a page opened with Centre and closed with Return after a
    rest, are the same: the motion that ends in a step that draws nothing, or in a wait at rest, has ended, and the next
    one's first frame is no late frame (the device's 290 dropped were one such gap, 'more' of 4.9 s, its pre-drag rest).
    A host run can be late now and then under load, so those two read the longest gap counted, under any rest's 0.8 s."""
    run = Run(binary, work, 400)
    try:
        run.rest()
        base = run.stats()
        for _ in range(4):
            run.ticks(1)
            time.sleep(0.8)
        s = run.rest()
        gaps = s.get('gap_hist_refreshes', {})
        moved = s['frames'] - base['frames']
        good = check('four ticks a rest apart: frames drawn, none dropped, no gap past one refresh, the rests not counted',
                     moved > 8 and s['dropped'] == base['dropped'] and gaps.get('more', 0) == base.get('gap_hist_refreshes', {}).get('more', 0),
                     f"{moved} frames, dropped {base['dropped']} -> {s['dropped']}, gaps {gaps}")
        run.key(KEY_CENTRE)
        run.rest()
        run.key(KEY_RETURN)
        s = run.rest()
        good &= check('a page opened, a rest, the page closed: the rest is no gap of a motion',
                      s['gap_max_us'] < 400000 and s['dropped'] - base['dropped'] < 30,
                      f"longest gap {s['gap_max_us']} us (flags {s['gap_max_flags']}), dropped {base['dropped']} -> {s['dropped']}")
    finally:
        run.proc.kill(), run.proc.wait(timeout=5), os.close(run.queue)
    run = Run(binary, work, 400, '--page', 'home')
    try:
        run.rest()
        for _ in range(4):
            run.ticks(1)
            time.sleep(0.8)
        s = run.rest()
        good &= check("Home's ticks a rest apart: no rest counted as a gap",
                      s['frames'] > 8 and s['gap_max_us'] < 400000 and s['dropped'] < 30,
                      f"{s['frames']} frames, longest gap {s['gap_max_us']} us (flags {s['gap_max_flags']}), dropped {s['dropped']}")
    finally:
        run.proc.kill(), run.proc.wait(timeout=5), os.close(run.queue)
    run = Run(binary, work, 400, '--pan-blocks')  # the pan waits for the refresh, as the Q2's FBIOPAN_DISPLAY
    try:
        run.rest()
        run.ticks(30, 0.05)
        s = run.rest()
        good &= check('a pan that waits for the refresh is not work over budget',
                      s['frames'] > 30 and s['pan_us_per_frame'] > 4000 and s['over_budget'] == 0,
                      f"{s['frames']} frames, over_budget {s['over_budget']}, pan {s['pan_us_per_frame']} us a frame")
    finally:
        run.proc.kill(), run.proc.wait(timeout=5), os.close(run.queue)
    return good


def lcd_site(binary, work):
    """--lcd-site reads the display controller's DC_LAY0_SITE (the DDR address it reads layer 0's pixels from) around
    each turn, and counts the turns that wrote into the page it was reading: tearing from the turn, told apart from
    the panel's own (docs/ui-rewrite.md#the-frame). A file stands in for /dev/mem here, its word at 0x100 the site,
    and a file panel's pages stand at LCD_FILE_PHYS (ui/fb.c)."""
    good, page = True, 320 * 375 * 4
    for name, site, expect in (('page 1', 0x10000000 + page + 4096, 'some'), ('none', 0, 'outside')):
        path = pathlib.Path(tempfile.mkdtemp(dir=work))/'site'
        path.write_bytes(bytes(0x100) + struct.pack('<I', site) + bytes(4096 - 0x104))
        run = Run(binary, work, 400, '--lcd-site', path)
        try:
            run.rest()
            run.ticks(8, 0.05)
            s = run.rest()
            reads, into, out = (s.get('lcd_site_' + k) for k in ('reads', 'into', 'outside'))
            if expect == 'some':
                ok = isinstance(reads, int) and reads > 4 and 0 < into < reads // 2 and out == 0  # two readings a turn, half the turns onto page 1
                what = ('a site inside page 1 counts the turns onto page 1 as into the page being read, and only those'
                        f' ({name})')
            else:
                ok = isinstance(reads, int) and reads > 4 and into == 0 and out == reads
                what = f'a site outside both pages is counted apart, never as into ({name})'
            good &= check(what, ok, f'reads {reads}, into {into}, outside {out}')
        finally:
            run.proc.kill(), run.proc.wait(timeout=5), os.close(run.queue)
    return good


def frame_log(binary, work):
    """--frame-log keeps the last frames shown for a device read of judder (the scroll a frame drew, against the one
    before) and the latency from the wheel's input to the first frame shown after it (docs/ui-rewrite.md#the-frame)."""
    run = Run(binary, work, 400, '--frame-log', '256')
    try:
        run.rest()
        run.ticks(12, 0.05)
        s = run.rest()
        dt, sc, fl = (s.get('frame_log_' + k, []) for k in ('dt_us', 'scroll16', 'flags'))
        good = check('the frame log has a time, a scroll and flags for each frame shown, up to its length',
                     0 < len(dt) == len(sc) == len(fl) <= 256 and len(dt) == min(s['frames'], 256), f'{len(dt)} {len(sc)} {len(fl)} of {s["frames"]}')
        moved = [b - a for a, b in zip(sc, sc[1:]) if a is not None and b is not None and b != a]
        good &= check("twelve ticks down 400 songs scroll the list on, frame by frame", len(moved) > 5 and all(m > 0 for m in moved), str(moved[:12]))
        work_us, made, slowest, faults = (s.get('frame_log_' + k, []) for k in ('work_us', 'glyphs', 'glyph_max_us', 'faults'))
        good &= check("each frame logged has its work time, the glyphs it made, its slowest glyph's time and its major faults; text scrolled "
                      'in makes glyphs, and a frame that made none has no slowest',
                      len(work_us) == len(made) == len(slowest) == len(faults) == len(dt) and all(w > 0 for w in work_us) and
                      any(m > 0 and g > 0 for m, g in zip(made, slowest)) and all(g == 0 for m, g in zip(made, slowest) if not m),
                      f'{len(work_us)} {len(made)} {len(slowest)} of {len(dt)}; made {sum(made)}, slowest {max(slowest or [0])} us')
        pan = s.get('frame_log_pan_us', [])
        good &= check("each frame logged has its pan's time (the refresh wait in it), inside its work time, so a late frame's own "
                      'cost is its work less its pan',
                      len(pan) == len(work_us) and any(p > 0 for p in pan) and all(p <= w for p, w in zip(pan, work_us)),
                      f'{len(pan)} of {len(work_us)}; pan max {max(pan or [0])} us')
        run.ticks(30, 0.05)  # a second and a half of motion: the once-a-second stats write lands between two frames
        s = run.rest()
        loop, fl = s.get('frame_log_loop_us', []), s.get('frame_log_flags', [])
        second = [u for u, f in zip(loop, fl) if f & 64]  # FRAME_SECOND
        good &= check("each frame logged has the loop's own work before it, and a frame after the once-a-second stats write is "
                      'flagged so, with that write in its loop time',
                      len(loop) == len(fl) > 0 and bool(second) and all(u > 0 for u in second),
                      f'{len(loop)} of {len(fl)}; after the stats write {second[:6]} us')
        good &= check("a gap in the first turns after the start is counted apart (start_late), not as a motion's late frame",
                      isinstance(s.get('start_late'), int), str(s.get('start_late')))
        good &= check('each tick is timed to the first frame shown after it, inside a refresh or two on the host',
                      s['latency_n'] >= 10 and 0 < s['latency_us_mean'] < 40000 and sum(s['latency_hist_ms'].values()) == s['latency_n'],
                      f"{s['latency_n']} inputs, mean {s['latency_us_mean']} us, max {s['latency_us_max']}, {s['latency_hist_ms']}")
    finally:
        run.proc.kill(), run.proc.wait(timeout=5), os.close(run.queue)
    return good


def stats_window(binary, work):
    """A measurement's own window (docs/ui-rewrite.md#the-frame): the stats' maxima, counters and frame log start
    again at the script verb `stats reset` and at SIGUSR2, and with --frame-log a frame over a refresh says which
    phase of the loop ran long and its page faults, minor as well as major."""
    stats = lambda *lines: script(binary, work, 400, ['tick 6', 'rest', *lines], '--frame-log', '64')[2]
    ran = stats()
    ended = stats('stats reset')
    again = stats('stats reset', 'tick 3', 'rest')
    good = check('a script that ends right after `stats reset` has no frame, tick, maximum or log entry left, where without it the '
                 'run had them', ran['frames'] > 0 and ran['ticks'] == 6 and ran['work_us_max'] > 0 and len(ran['frame_log_dt_us']) > 0 and
                 ended['frames'] == 0 and ended['ticks'] == 0 and ended['work_us_max'] == 0 and ended['draw_us_max'] == 0 and
                 sum(ended['work_hist_ms'].values()) == 0 and sum(ended['gap_hist_refreshes'].values()) == 0 and
                 ended['frame_log_dt_us'] == [] and ended['frame_log_slow'] == [],
                 f"ran {ran['frames']} frames {ran['ticks']} ticks, ended {ended['frames']} frames {ended['ticks']} ticks")
    good &= check('the window after a reset is its own: three ticks counted, the frames of the three alone in the log and the histogram',
                  again['ticks'] == 3 and 0 < again['frames'] < ran['frames'] and len(again['frame_log_dt_us']) == again['frames'] and
                  sum(again['work_hist_ms'].values()) == again['frames'],
                  f"{again['ticks']} ticks {again['frames']} frames of {ran['frames']}, log {len(again['frame_log_dt_us'])}")
    run = Run(binary, work, 400, '--frame-log', '256')
    try:
        run.ticks(8, 0.05)
        before = run.rest()
        run.proc.send_signal(signal.SIGUSR2)
        cleared = run.settle(lambda s: s['ticks'] == 0)  # the once-a-second write after the signal: the stats start again
        run.ticks(3, 0.1)
        after = run.settle(lambda s: s['ticks'] == 3 and s.get('resting') == 1)
        good &= check('SIGUSR2 starts the stats again while q2ui runs: its ticks before are gone, the three after counted, and it lives',
                      run.proc.poll() is None and before['ticks'] >= 8 and cleared['ticks'] == 0 and cleared['frames'] < before['frames'] and
                      cleared['work_us_max'] < before['work_us_max'] and after['ticks'] == 3 and after['frames'] < before['frames'],
                      f"before {before['ticks']} ticks {before['frames']} frames, cleared {cleared['ticks']}, after {after['ticks']} ticks {after['frames']} frames")
    finally:
        run.proc.kill(), run.proc.wait(timeout=5), os.close(run.queue)
    phases = {'loop': 1, 'input': 2, 'step': 3, 'draw': 4, 'swap': 5}
    for name, code in phases.items():
        run = Run(binary, work, 400, '--frame-log', '256', '--stall', name, '30')
        try:
            run.ticks(6, 0.1)
            s = run.settle(lambda st: st['ticks'] >= 6)
            slow, own = s.get('frame_log_slow', []), s.get('frame_log_work_us', [])
            pan, loop = s.get('frame_log_pan_us', []), s.get('frame_log_loop_us', [])
            minor, major = s.get('frame_log_minflt', []), s.get('frame_log_faults', [])
            named = [c for c in slow if c]
            good &= check(f'a frame made {name}-slow on purpose (30 ms in that phase) says so in its log entry, and is the cause named every time',
                          len(slow) == len(own) == len(minor) == len(major) > 0 and len(named) >= 3 and set(named) == {code},
                          f'{len(named)} slow frames, causes {sorted(set(named))}, expected {code}')
            good &= check('a frame named slow cost more than a refresh outside the pan or the loop, and a frame not named did not',
                          all((w - min(p, w) > 16700 or l > 16700) == bool(c) for w, p, l, c in zip(own, pan, loop, slow)),
                          f'{sum(1 for c in slow if c)} of {len(slow)} named')
            good &= check('each frame logged has its minor faults, and the run made some', sum(minor) > 0, f'{sum(minor)} minor, {sum(major)} major')
        finally:
            run.proc.kill(), run.proc.wait(timeout=5), os.close(run.queue)
    return good


def wheel_scroll(binary, work):
    """A steady turn of the wheel scrolls the list evenly, frame by frame, at the finger's speed between ticks
    (--wheel-scroll follow, the default), where tick has it surge at each tick and ease out before the next (the
    device read of 2026-11-28: steps of 10 to 40 px a frame, a tick's period apart). Either way the selection moves
    by ticks, the rows come to rest on whole rows, and a single tick from rest moves the list exactly one row
    (docs/ui-rewrite.md#motion)."""
    def steps(trace):
        sc = [t['scroll'] for t in trace]
        return [b - a for a, b in zip(sc, sc[1:])]

    def steady(d):
        """The middle half of a turn's moving frames, the steps' mean, their cv (sd over mean), and the cv of each step
        against the mean of the seven round it, one tick's frames at this pace: the pulse a tick makes, with the
        speed's own climb as the wheel's acceleration takes more rows a tick left out."""
        moving = [i for i, x in enumerate(d) if abs(x) > 1e-6]
        run = d[moving[0]:moving[-1] + 1] if moving else []
        q = len(run) // 4
        mid = run[q:3 * q]
        mean = sum(mid) / len(mid) if mid else 0
        sd = (sum((x - mean) ** 2 for x in mid) / len(mid)) ** 0.5 if mid else 0
        local = [run[i] - sum(run[i - 3:i + 4]) / 7 for i in range(max(q, 3), min(3 * q, len(run) - 3))]
        lsd = (sum(x * x for x in local) / len(local)) ** 0.5 if local else 0
        return mid, mean, sd / mean if mean else 9, lsd / mean if mean else 9

    def whole(trace, rh):
        s = trace[-1]['scroll']
        return abs(s - round(s / rh) * rh) < 0.01

    good = True
    paced = ['rest', 'wheel 150 4', 'wheel lift', 'rest']  # 4 units a frame: a tick every 7 frames, as the device read
    cvs, mids = {}, {}
    for mode in ('follow', 'tick'):
        trace, _, _ = script(binary, work, 400, paced, '--wheel-scroll', mode)
        mid, mean, cv, lcv = steady(steps(trace))
        cvs[mode], mids[mode] = (cv, lcv), [round(x, 1) for x in mid]
        rh = 32
        good &= check(f'--wheel-scroll {mode}: a paced turn comes to rest on whole rows', whole(trace, rh), str(trace[-1]['scroll']))
    good &= check("a paced turn of the wheel scrolls the list evenly: each frame's step within 0.15 of its tick's mean (cv)",
                  cvs['follow'][1] < 0.15, f"cv {cvs['follow'][1]:.3f} (over the middle half {cvs['follow'][0]:.3f}, the climb in it the "
                  f"acceleration's), steps {mids['follow'][:24]}")
    good &= check('--wheel-scroll tick keeps the surge at each tick, for an A/B', cvs['tick'][1] > 0.3,
                  f"cv {cvs['tick'][1]:.3f} (over the middle half {cvs['tick'][0]:.3f}), steps {mids['tick'][:14]}")

    # one tick from rest, the selection on the list's foot so the tick scrolls: exactly one row, no further on the way
    for lift in (True, False):
        lines = ['rest', 'tick 20', 'rest', 'wheel 4 11'] + (['wheel lift'] if lift else []) + ['run 1500']
        trace, _, _ = script(binary, work, 400, lines)
        at = next(i for i in range(len(trace) - 1, 0, -1) if trace[i - 1]['sel'] != trace[i]['sel'])
        before = trace[at - 1]['scroll']
        after = [t['scroll'] for t in trace[at:]]
        good &= check(f"a single tick from rest ({'lifted' if lift else 'the finger left on the wheel'}) moves the list "
                      'exactly one row and no further on the way',
                      trace[-1]['sel'] - trace[at - 1]['sel'] == 1 and abs(after[-1] - before - 32) < 0.01 and max(after) <= after[-1] + 0.01,
                      f"sel {trace[at - 1]['sel']}->{trace[-1]['sel']}, scroll {before}->{after[-1]}, most {max(after)}")

    # the finger stopped mid-tick, still down: the rows ease to a whole row, not held between two
    trace, _, _ = script(binary, work, 400, ['rest', 'wheel 60 4', 'run 1500'])
    good &= check('a turn stopped between ticks, the finger still down, eases to a whole row', whole(trace, 32), str(trace[-1]['scroll']))
    # turned back mid-tick
    trace, _, _ = script(binary, work, 400, ['rest', 'wheel 60 4', 'wheel 24 -4', 'wheel lift', 'rest'])
    good &= check('a turn reversed between ticks comes to rest on whole rows', whole(trace, 32), str(trace[-1]['scroll']))
    # a short list: the rows never pass the end on the way
    trace, _, _ = script(binary, work, 30, ['rest', 'wheel 200 4', 'wheel lift', 'rest'])
    most = max(t['scroll'] for t in trace)
    good &= check("a turn past a list's end never takes the rows past their last place", most <= trace[-1]['scroll'] + 0.01 and whole(trace, 32),
                  f"most {most}, rest {trace[-1]['scroll']}")
    # fast: the rows keep going one way, frame by frame
    trace, _, _ = script(binary, work, 400, ['rest', 'wheel 60 16', 'wheel lift', 'rest'])
    d = steps(trace)
    good &= check('a fast turn moves the rows one way only, and to whole rows', min(d) >= -0.01 and whole(trace, 32),
                  f'least step {min(d):.2f}, rest {trace[-1]["scroll"]}')
    return good


def ring_raw(binary, work):
    """The wheel raw (IN_RING, ui/input.c): the top page that asks for it (ui_page.ring; the test card, --page ring)
    is sent the thumb's place round the ring, whether a thumb is on it and the travel since the report before, each
    stamped with its own time, beside the ticks every page gets; a page that does not ask is sent none, and its ticks
    are the same ticks. Wheel Sensitivity scales the ticks alone."""
    good = True
    # a thumb down at 100, 30 frames of 4 units clockwise (the place falls), lifted; down again where it was, 10
    # frames of 7 the other way, lifted
    turn = ['rest', 'wheel 30 4', 'wheel lift', 'run 100', 'wheel 10 -7', 'wheel lift', 'rest']

    def run(page, config=None, lines=turn):
        def before(d):
            if config:
                (d/'config.ini').write_text(config)
        trace, _, stats = script(binary, work, 400, lines, '--page', page, before=before)
        return trace, [x[0] for x in stats.get('input_log', [])], stats.get('ticks')

    trace, kinds, ticks = run('ring')
    seen = [t for a, t in zip(trace, trace[1:]) if t.get('reports') != a.get('reports')]  # a frame a report
    first = seen[:31]
    good &= check('a page that asks is sent the ring as the thumb lands (place 100, travel 0) and at each report after: the '
                  'place falling 4 a frame clockwise, the travel +4 each, 120 in all',
                  len(first) == 31 and [t['ring'] for t in first] == [(100 - 4 * i - 1) % 200 + 1 for i in range(31)]
                  and [t['travel'] for t in first] == [0] + [4] * 30 and all(t['on'] == 1 for t in first) and first[-1]['sum'] == 120,
                  f"{[(t['ring'], t['travel'], t['on']) for t in first[:4]]} ... {len(first)} reports, sum {first[-1]['sum'] if first else None}")
    stamps = [t['ms'] for t in first]
    good &= check("each report carries its own time: a frame's 16 or 17 ms after the one before",
                  len(stamps) == 31 and all(16 <= b - a <= 17 for a, b in zip(stamps, stamps[1:])), stamps[:6])
    lift = seen[31] if len(seen) > 31 else {}
    good &= check('the thumb leaving is a report too: off the ring, the last place, no travel',
                  (lift.get('on'), lift.get('ring'), lift.get('travel')) == (0, 180, 0), lift)
    back = seen[32:43]
    good &= check('the other way round the travel is negative and the place rises, past 200 to 1 on',
                  [t['ring'] for t in back] == [(180 + 7 * i - 1) % 200 + 1 for i in range(11)]
                  and [t['travel'] for t in back] == [0] + [-7] * 10 and trace[-1]['sum'] == 50 and trace[-1]['on'] == 0
                  and trace[-1]['reports'] == 44, f"{[(t['ring'], t['travel']) for t in back]} {trace[-1]}")
    good &= check('the ticks go on beside it, a tick 28 units of travel: 4 down, then 2 back',
                  (trace[-1]['ticks'], trace[-1]['ticksum'], ticks) == (6, 2, 6) and 't' in kinds and 'r' in kinds,
                  f"{trace[-1]} {''.join(kinds)}")
    # a page that does not ask: Songs under the same turn
    plain, plain_kinds, plain_ticks = run('songs')
    good &= check('a page that does not ask is sent no report: the same turn on Songs is its ticks and tugs alone, the ticks '
                  'the same six',
                  'r' not in plain_kinds and set(plain_kinds) == {'t', 'w'} and plain_ticks == 6
                  and ''.join(plain_kinds).endswith(''.join(k for k in kinds if k != 'r')) and plain[-1]['sel'] > 0,
                  f"{''.join(plain_kinds)} against {''.join(kinds)}; {plain_ticks} ticks")
    # Wheel Sensitivity at 100%: a tick every 14 units, the reports as they were
    fast, _, _ = run('ring', '[IPOD]\nLIGHT=0\n[Q2POD]\nWHEELSENSITIVITY=100\n')
    good &= check('Wheel Sensitivity scales the ticks alone: at 100% twice the ticks, the same reports and travel',
                  (fast[-1]['ticks'], fast[-1]['reports'], fast[-1]['sum']) == (13, 44, 50)
                  and [t['travel'] for t in fast] == [t['travel'] for t in trace], fast[-1])
    # the card stops asking (Centre, ui_ring_ask) with the thumb still down: the next report is not sent, the ticks go
    # on; it asks again and the reports come back, the travel of the turn between never made up
    trace, _, _ = run('ring', lines=['rest', 'wheel 14 4', 'key centre', 'wheel 14 4', 'key centre', 'wheel 14 4', 'wheel lift', 'rest'])
    good &= check('a page that stops asking is sent no report from that moment, its ticks going on; asking again, the '
                  'reports come back with their own travel alone',
                  (trace[-1]['reports'], trace[-1]['sum'], trace[-1]['ticks']) == (15 + 14 + 1, 112, 6), trace[-1])
    # a page pushed over the one that asks (Control Center, pulled down by a finger): the page under is sent none
    trace, _, _ = run('ring', lines=['rest', 'wheel 7 4', 'swipe 180 10 180 200 200', 'rest', 'wheel 14 4', 'wheel lift', 'rest',
                                     'key return', 'rest'])
    good &= check('a page under another is sent no report: Control Center pulled over the card, the turn after it is not the '
                  "card's", trace[-1].get('reports') == 8 and trace[-1].get('sum') == 28, trace[-1])
    return good


# the words a made-up library and its queries are drawn from: common English, nothing from a real library
KB_WORDS = ('time year people way day man thing woman life child world school state family student group country problem hand '
            'part place case week company system program question work number night point home water room mother area money '
            'story fact month lot right study book eye job word business issue side kind head house service friend father '
            'power hour game line end member law car city community name team minute idea kid body back parent face level '
            'office door health person art war history party result change morning reason girl guy moment air teacher force '
            'foot boy age music love heart road river mountain summer winter light dark blue green red gold silver dream fire '
            'rain snow wind star moon sun sky ocean sea island forest garden flower stone glass paper street bridge tower '
            'train plane radio dance song voice sound echo silence shadow ghost angel devil king queen prince soldier sailor '
            'stranger lover brother sister daughter son baby honey sugar whiskey wine coffee smoke dust iron steel velvet silk '
            'cotton diamond pearl ruby crystal mirror window letter picture memory promise secret trouble mercy glory freedom '
            'fortune danger thunder lightning hurricane desert valley canyon highway midnight sunrise sunset yesterday '
            'tomorrow forever never always sometimes maybe goodbye hello wild young old new last first little big long slow '
            'fast sweet bitter lonely happy sad crazy golden broken burning falling running waiting leaving coming').split()
KB_SMALL = 'the of in a my your and to on for'.split()
KB_NAMES = ('kitchen speaker', 'living room', 'road songs', 'morning run', 'car stereo', 'bedroom', 'office desk', 'workout mix',
            'sunday morning', 'dinner party', 'guest room', 'garage', 'headphones', 'travel bag', 'rainy day', 'late night',
            'summer drive', 'study time', 'my music player', 'party speaker', 'bathroom radio', 'front porch', 'old favorites',
            'new finds', 'quiet hours', 'long flight', 'beach house', 'mountain cabin', 'camping trip', 'coffee shop', 'gym bag',
            'night shift', 'slow jams', 'loud and fast', 'calm and easy', 'family room', 'back yard', 'basement',
            'holiday songs', 'best of the year')
KB_PX_MM = 375 / 40.0  # the panel: 375 px across about 40 mm (docs/hardware.md's 2.09 in panel)
KB_SIGMAS = (1.0, 1.5, 2.0, 2.5)  # a touch's spread, mm; 1.5 is FFitts' law's finger (Bi, Li and Zhai, CHI 2013)
KB_OFFSETS = ((0.5, 0.9), (-0.5, 0.9))  # where a thumb lands from where it aims, mm: low, and to its own side
KB_MARGIN = {'search': 0.50, 'name': 0.72, 'password': 0.88}  # the decoder's errors over plain hit testing's, at most, at 1.5 mm


def kb_library(path, n=3000, seed=7):
    """A library of n made-up songs in stock's schema, its titles, artists and albums phrases of KB_WORDS."""
    rng = random.Random(seed)

    def phrase(least, most):
        words = []
        for i in range(rng.randint(least, most)):
            if i and rng.random() < 0.3:
                words.append(rng.choice(KB_SMALL))
            words.append(rng.choice(KB_WORDS))
        return ' '.join(words).title()
    artists = [phrase(1, 2) for _ in range(n // 8)]
    albums = [(phrase(1, 3), rng.choice(artists)) for _ in range(n // 6)]
    db = sqlite3.connect(path)
    db.execute(fixture.SCHEMA)
    for t in fixture.OTHERS:
        db.execute(fixture.SCHEMA.replace('songtable', t))
    names = []
    for i in range(n):
        album, artist = rng.choice(albums)
        title = phrase(1, 4)
        names += [title, artist, album]
        db.execute(f"INSERT INTO songtable ({','.join(fixture.COLUMNS)}) VALUES ({','.join('?' * len(fixture.COLUMNS))})",
                   (f'{i}.flac', f'/mnt/mmc/Music/{i}.flac', album, artist, 'Test', title, '', artist, 2000, i % 12 + 1, 1000, 0, 0,
                    1794857326 + i, ord(title[0]), 16, 44100))
    db.commit()
    db.close()
    return names


def kb_strings(kind, names, seed=11):
    """What the simulated thumb types: Search's queries (the start of a word in the library on for 4 to 10 characters),
    names, or passwords (10 letters at random)."""
    rng = random.Random(seed)
    if kind == 'name':
        return list(KB_NAMES)
    if kind == 'password':
        return [''.join(rng.choice('abcdefghijklmnopqrstuvwxyz') for _ in range(10)) for _ in range(60)]
    out = []
    while len(out) < 150:
        s = rng.choice(names).lower()
        starts = [0] + [i + 1 for i, c in enumerate(s) if c == ' ']
        a = rng.choice(starts)
        q = s[a:a + rng.randint(4, 10)].rstrip()
        if len(q) >= 3:
            out.append(q)
    return out


def kb_sim(engine, kind, strings, db, sigma, offset, seed, *switches):
    """The strings typed by a thumb whose touches land `offset` mm from each key's middle with a spread of sigma mm:
    (characters, plain hit testing's errors, the decoder's)."""
    keys = subprocess.run([str(engine), '--kbsim', kind], input='keys\n', capture_output=True, text=True, timeout=30).stdout.split('\n')
    where = {}
    for line in keys:
        f = line.split()
        if len(f) == 5 and int(f[0]):
            where[chr(int(f[0]))] = (float(f[1]), float(f[2]))
    rng = random.Random(seed)
    lines, want = [], []
    for s in strings:
        lines.append('new')
        for c in s:
            x, y = where[c]
            lines.append(f'tap {x + (offset[0] + rng.gauss(0, sigma)) * KB_PX_MM:.2f} {y + (offset[1] + rng.gauss(0, sigma)) * KB_PX_MM:.2f}')
            want.append(ord(c))
    out = subprocess.run([str(engine), '--kbsim', kind, str(db), *switches], input='\n'.join(lines) + '\n', capture_output=True,
                         text=True, timeout=120).stdout.split('\n')
    got = [tuple(int(v) for v in line.split()) for line in out if line.strip()]
    if len(got) != len(want):
        raise RuntimeError(f'--kbsim answered {len(got)} taps of {len(want)}')
    return len(want), sum(g[0] != w for g, w in zip(got, want)), sum(g[1] != w for g, w in zip(got, want))


# The corrective model (kb_decode): how often the thumb checks the bubble before it lifts, what a slide and a wheel
# tick cost. Assumptions, not measurements: stated with the numbers they give.
KB_FIX = {'see': 0.9, 'slide_s': 0.4, 'tick_s': 0.6}


def kb_fix_sim(engine, kind, strings, db, sigma, offset, seed):
    """kb_sim's touches again, each followed by the slide a thumb that saw the wrong bubble would make: to the key it
    meant, landing with half the spread (the eye is on the bubble). (characters, the decoder's first-contact errors,
    those of them the slide puts right, those that fell on the next key of the same row)."""
    keys = subprocess.run([str(engine), '--kbsim', kind], input='keys\n', capture_output=True, text=True, timeout=30).stdout.split('\n')
    where = {chr(int(f[0])): (float(f[1]), float(f[2]), float(f[3])) for f in (line.split() for line in keys) if len(f) == 5 and int(f[0])}
    rng, slide_rng = random.Random(seed), random.Random(seed + 1000)
    lines, want = [], []
    for s in strings:
        lines.append('new')
        for c in s:
            x, y, _ = where[c]
            lines.append(f'tap {x + (offset[0] + rng.gauss(0, sigma)) * KB_PX_MM:.2f} {y + (offset[1] + rng.gauss(0, sigma)) * KB_PX_MM:.2f}')
            lines.append(f'slide {x + (offset[0] + slide_rng.gauss(0, sigma / 2)) * KB_PX_MM:.2f} '
                         f'{y + (offset[1] + slide_rng.gauss(0, sigma / 2)) * KB_PX_MM:.2f}')
            want.append(c)
    out = [line.split() for line in subprocess.run([str(engine), '--kbsim', kind, str(db)], input='\n'.join(lines) + '\n',
                                                   capture_output=True, text=True, timeout=120).stdout.split('\n') if line.strip()]
    wrong = slid = beside = 0
    for i, c in enumerate(want):
        got, slide = int(out[2 * i][1]), int(out[2 * i + 1][0])
        if got == ord(c):
            continue
        wrong += 1
        slid += slide == ord(c)
        g = where.get(chr(got)) if got else None
        beside += bool(g and abs(g[1] - where[c][1]) < 1 and abs(abs(g[0] - where[c][0]) - 2 * where[c][2]) < 1 and c != ' ' and chr(got) != ' ')
    return len(want), wrong, slid, beside


def kb_decode(engine, work):
    """The QWERTY keyboard's accuracy, measured (docs/ui-rewrite.md#text-entry, "Measured"): a simulated thumb types
    Search queries, names and passwords on the real keys through the real decoder (ui/kb_decode.c, ui/kb_prior.c;
    q2ui-test --kbsim), its touches a key's middle plus a fixed offset (KB_OFFSETS, each hand's) plus a normal spread
    (KB_SIGMAS). The character error rate of plain hit testing (the key whose box holds the touch) against the
    decoder's is printed for each, and at the realistic spread, 1.5 mm, the decoder's errors must be at most KB_MARGIN
    of plain hit testing's."""
    good = True
    d = pathlib.Path(tempfile.mkdtemp(dir=work))
    names = kb_library(d/'kb.db')
    table = {}
    for kind in ('search', 'name', 'password'):
        strings = kb_strings(kind, names)
        for sigma in KB_SIGMAS:
            n = plain = decoded = 0
            for i, offset in enumerate(KB_OFFSETS):
                a, b, c = kb_sim(engine, kind, strings, d/'kb.db', sigma, offset, 100 + i)
                n, plain, decoded = n + a, plain + b, decoded + c
            table[kind, sigma] = (n, plain / n, decoded / n)
    print('     character error rate, plain hit testing -> the decoder (a thumb landing 0.5 mm to its side and 0.9 mm low):')
    for kind in ('search', 'name', 'password'):
        print(f'     {kind:9}' + ''.join(f'  {s} mm: {table[kind, s][1] * 100:4.1f}% -> {table[kind, s][2] * 100:4.1f}%' for s in KB_SIGMAS)
              + f'  ({table[kind, 1.5][0]} taps each)')
    for kind in ('search', 'name', 'password'):
        n, plain, decoded = table[kind, 1.5]
        good &= check(f"the decoder's errors on a {kind} at a 1.5 mm spread are at most {KB_MARGIN[kind]:.2f} of plain hit "
                      "testing's", plain > 0.05 and decoded <= KB_MARGIN[kind] * plain,
                      f'{decoded * 100:.1f}% against {plain * 100:.1f}%, {decoded / plain if plain else 0:.2f}')
    for kind in ('search', 'name', 'password'):
        worse = [s for s in KB_SIGMAS if table[kind, s][2] > table[kind, s][1]]
        good &= check(f'the decoder is no worse than plain hit testing on a {kind} at any spread from 1.0 to 2.5 mm', not worse, worse)
    # ---- what the bubble and the wheel buy, by a stated model over the same simulated touches (KB_FIX) ----
    fixes = {}
    for kind in ('search', 'name', 'password'):
        strings = kb_strings(kind, names)
        n = wrong = slid_ok = beside = 0
        for i, offset in enumerate(KB_OFFSETS):
            a, w, s, b = kb_fix_sim(engine, kind, strings, d/'kb.db', 1.5, offset, 100 + i)
            n, wrong, slid_ok, beside = n + a, wrong + w, slid_ok + s, beside + b
        e = wrong / n
        slide = e * (1 - KB_FIX['see'] * (slid_ok / wrong if wrong else 1))
        wheel = e * (1 - KB_FIX['see'] * (beside / wrong if wrong else 1))
        fixes[kind] = (e, slide, e * KB_FIX['see'] * KB_FIX['slide_s'], wheel, e * KB_FIX['see'] * (beside / wrong if wrong else 0) * KB_FIX['tick_s'],
                       slid_ok / wrong if wrong else 1, beside / wrong if wrong else 0)
    print(f"     corrected, at 1.5 mm, by a model: the thumb checks the bubble before lifting {KB_FIX['see']:.0%} of the time and slides to "
          f"the key it meant (the slide lands with half the spread; {KB_FIX['slide_s']} s a slide), or fixes a miss onto the next key "
          f"of the row with one wheel tick ({KB_FIX['tick_s']} s):")
    for kind, (e, slide, slide_s, wheel, wheel_s, ok, near) in fixes.items():
        print(f'     {kind:9}  first contact {e * 100:4.1f}%  bubble and slide {slide * 100:4.1f}% (+{slide_s * 1000:.0f} ms a character; '
              f'{ok:.0%} of slides land)  wheel alone {wheel * 100:4.1f}% (+{wheel_s * 1000:.0f} ms; {near:.0%} of misses are the next key)')
    good &= check("by that model the bubble and slide bring a password's errors at 1.5 mm under 5%, a slide landing on the key "
                  'meant at least 95% of the time', fixes['password'][1] < 0.05 and fixes['password'][5] >= 0.95,
                  f"{fixes['password'][1] * 100:.1f}%, {fixes['password'][5]:.0%} land")
    # ---- the Groups keyboard's keys under the same thumb: a character is one to four presses of one key ----
    gtable = {}
    sizes = {}
    for kind in ('search', 'name', 'password'):
        strings = kb_strings(kind, names)
        sim = [str(engine), '--kbsim', 'groups'] + (['search'] if kind == 'search' else [])  # Search's keys are shorter
        gkeys = [x.split() for x in subprocess.run(sim, input='keys\n', capture_output=True, text=True, timeout=30).stdout.split('\n')
                 if len(x.split()) == 5]
        group_of = {c: (i, k[0].index(c)) for i, k in enumerate(gkeys) if k[0] not in ('-', 'SPACE') for c in k[0]}
        group_of[' '] = (next(i for i, k in enumerate(gkeys) if k[0] == 'SPACE'), 0)
        sizes[kind] = (2 * float(gkeys[0][3]) / KB_PX_MM, 2 * float(gkeys[0][4]) / KB_PX_MM)
        for sigma in KB_SIGMAS:
            chars = wrong = plain = presses = 0
            for i, offset in enumerate(KB_OFFSETS):
                rng = random.Random(300 + i)
                lines, plan = [], []
                for c in ''.join(strings):
                    key, idx = group_of[c]
                    plan.append((key, idx + 1))
                    for _ in range(idx + 1):
                        lines.append(f'tap {float(gkeys[key][1]) + (offset[0] + rng.gauss(0, sigma)) * KB_PX_MM:.2f} '
                                     f'{float(gkeys[key][2]) + (offset[1] + rng.gauss(0, sigma)) * KB_PX_MM:.2f}')
                out = [tuple(int(v) for v in x.split()) for x in subprocess.run(
                    sim, input='\n'.join(lines) + '\n', capture_output=True, text=True,
                    timeout=120).stdout.split('\n') if x.strip()]
                at = 0
                for key, taps in plan:
                    plain += any(k[0] != key for k in out[at:at + taps])
                    wrong += any(k[1] != key for k in out[at:at + taps])
                    at, chars, presses = at + taps, chars + 1, presses + taps
            gtable[kind, sigma] = (wrong / chars, presses / chars, plain / chars)
    print(f"     Groups (a key {sizes['name'][0]:.1f} by {sizes['name'][1]:.1f} mm, {sizes['search'][1]:.1f} mm tall under Search), character "
          'error rate, plain hit testing -> with the learnt offset:')
    for kind in ('search', 'name', 'password'):
        print(f'     {kind:9}' + ''.join(f'  {s} mm: {gtable[kind, s][2] * 100:4.1f}% -> {gtable[kind, s][0] * 100:4.1f}%' for s in KB_SIGMAS)
              + f'  ({gtable[kind, 1.5][1]:.2f} presses a character)')
    good &= check("Groups' keys are missed by a 1.5 mm thumb for under 2% of a name's or a password's characters and under 7% of "
                  "Search's, whose keys are shorter, at about two presses a character",
                  all(gtable[k, 1.5][0] < (0.07 if k == 'search' else 0.02) and 1.5 < gtable[k, 1.5][1] < 2.6 for k in ('search', 'name', 'password')),
                  {k: gtable[k, 1.5] for k in ('search', 'name', 'password')})
    # a number's pad: the digits and a point, an erase key and a return key, each key a quarter of the panel wide or so
    pad = [x.split() for x in subprocess.run([str(engine), '--kbsim', 'number'], input='keys\n', capture_output=True, text=True,
                                             timeout=30).stdout.split('\n') if len(x.split()) == 5]
    typed = sorted(chr(int(k[0])) for k in pad if int(k[0]))
    good &= check("a number's keys are the digits and a point alone, on a pad of keys 84 px wide, with an erase and a return key",
                  ''.join(typed) == '.0123456789' and len(pad) == 13 and all(float(k[3]) > 40 for k in pad), f'{typed} {len(pad)}')
    # a deliberate press: a touch at a key's own middle (the offset learnt or not) types that key whatever is likely
    n, plain, decoded = kb_sim(engine, 'search', kb_strings('password', names), d/'kb.db', 0.05, (0, 0), 5, 'learn=0', 'offset=0')
    good &= check("a touch on a key's middle types that key whatever the library makes likely (letters at random, in Search)",
                  decoded == 0 and plain == 0, f'{decoded} of {n} wrong')
    return good


def kb_types(binary, work):
    """Text entry under each kind of keyboard (ui/entry.c, ui/kb.h; docs/ui-rewrite.md#text-entry): which kind opens
    is --keyboard's, else [Q2POD] KEYBOARD's, and the page's trace says which (kb=, a KB_KIND_*)."""
    good = True
    done = subprocess.run([str(binary), '--keyboard', 'nosuch'], capture_output=True, text=True, timeout=20)
    good &= check('--keyboard with a name no keyboard has is refused: exit 2 and a line saying so',
                  done.returncode == 2 and 'no keyboard named nosuch' in done.stderr, f'{done.returncode} {done.stderr[:80]}')
    _, _, frames, _ = strip_run(binary, work, 'kinds', TO_NAME + ['run 100'], options=('--keyboard', 'strip'))
    good &= check("a name's entry under --keyboard strip opens the letter strip: kb=3 in its trace, the highlight on a",
                  bool(frames) and frames[-1]['kb'] == 3 and frames[-1]['stop'] == 1 and frames[-1]['strip'] == 1, frames[-1:])
    good &= kb_qwerty(binary, work)
    good &= kb_cost(binary, work)
    good &= kb_groups(binary, work)
    good &= kb_ring(binary, work)
    good &= kb_sounds(binary, work)
    good &= kb_settings(binary, work)
    return good


def kb_cost(binary, work):
    """What each keyboard costs to draw (docs/ui-rewrite.md#text-entry, "Cost"): six characters typed on Guest Play's
    password under each kind, the frames' draw time from q2ui's own stats on this machine. The letter strip is the
    measure: a kind may cost more a frame, its keys being most of the screen, but not KB_COST_MOST times its worst."""
    good = True
    typing = {'strip': ['tick 1', 'run 60', 'key centre', 'run 60'] * 6,
              'qwerty': [x for k in 'qwerty' for x in (f'touch {qw(k)}', 'run 60', 'lift', 'run 60')],
              'groups': [x for k in 'adgjmp' for x in (f'touch {gr(k)}', 'run 60', 'lift', 'run 60')],
              'ring': ['wheel 0 0'] + ['wheel 1 7', 'run 60', 'key centre', 'run 60'] * 6 + ['wheel lift']}
    cost = {}
    for kind, lines in typing.items():
        strip_run(binary, work, 'cost-' + kind, TO_PASS + ['rest'] + lines + ['rest'], options=('--keyboard', kind))
        s = strip_run.stats
        cost[kind] = (s.get('draw_us_per_frame', 0), s.get('draw_us_max', 0), s.get('frames', 0))
    print('     draw time a frame on this machine, mean and worst, typing six characters: '
          + '; '.join(f'{k} {v[0]:.0f} and {v[1]:.0f} us over {v[2]} frames' for k, v in cost.items()))
    for kind in cost:
        if kind != 'strip':
            good &= check(f"{kind}'s worst frame draws in at most {KB_COST_MOST} times the letter strip's worst",
                          0 < cost[kind][1] <= KB_COST_MOST * cost['strip'][1], f'{cost[kind][1]:.0f} us against {cost["strip"][1]:.0f}')
    return good


def kb_sounds(binary, work):
    """A keyboard's key sounds (ui/kb.c ui_keytick; docs/ui-rewrite.md#text-entry, "Key sounds"): each key typed asks the
    pipe for one tick, "tick HZ MS", where the pipe's reader says it has the word (the told file's tick=1): a
    character's 4 ms and one of nine pitches from 1900 to 2100 Hz by its key, the space's, the erase key's and the
    return key's each their own; the ordinary click where it has not the word; nothing with Key Sounds off, the
    wheel's click going on. Centre on a keyboard that sounds its keys makes no click of the toolkit's as well."""
    good = True
    typing = TO_PASS + qw_tap('g', 'h', 'g', 'space', 'erase') + ['tick 1', 'run 30', 'key centre', 'run 30'] + qw_tap('return') + ['api', 'rest']

    def said(told, config=None, clicks=False):
        opts = ('--keyboard', 'qwerty') + (('--config', '@kb.ini') if config else ())

        def run():
            strip_run(binary, work, 'sounds', typing, options=opts, told=told)
        if config:  # the settings file, written into the run's folder as it is made
            orig = strip_run.__globals__['folder']

            def with_config(w, n):
                d = orig(w, n)
                (d/'kb.ini').write_text(config)
                return d
            strip_run.__globals__['folder'] = with_config
            try:
                run()
            finally:
                strip_run.__globals__['folder'] = orig
        else:
            run()
        return [x for x in strip_run.said if x.startswith('tick ') or x.startswith('click ')]
    lines = said('tick=1\n')
    nav = next((i for i, x in enumerate(lines) if x.startswith('tick ')), 0)  # the clicks of the way to the password
    lines = lines[nav:]
    ticks = [tuple(int(v) for v in x.split()[1:]) for x in lines if x.startswith('tick ')]
    good &= check('each key typed asks for one tick: g, h and g at 4 ms, the same key the same pitch and its neighbour another, '
                  'within 1900 to 2100 Hz; the space 2260 Hz for 6 ms, the erase key 1340 Hz for 7, Centre on the lit key '
                  "a character's, the return key 2700 Hz for 6",
                  len(ticks) == 7 and ticks[0] == ticks[2] and ticks[0] != ticks[1] and all(1900 <= t[0] <= 2100 and t[1] == 4 for t in ticks[:3])
                  and ticks[3:5] == [(2260, 6), (1340, 7)] and ticks[5][1] == 4 and ticks[6] == (2700, 6), ticks)
    good &= check("... and no click of a press's beside them: the wheel's tick clicks as the wheel does, Centre's press does not",
                  [x for x in lines if x.startswith('click ')] == ['click 0'], lines)
    plain = said('')[nav:]
    good &= check('a pipe that does not say tick=1 is asked for no tick: each key typed is the ordinary click of a press',
                  not [x for x in plain if x.startswith('tick ')] and plain.count('click 1') == 7 and plain.count('click 0') == 1, plain)
    off = said('tick=1\n', '[IPOD]\nLIGHT=0\n[Q2POD]\nKEYSOUND=0\n')[nav:]
    good &= check("with Key Sounds off no key sounds, by a tick or a click, and the wheel's click goes on", off == ['click 0'], off)
    return good


def kb_settings(binary, work):
    """Settings > General > Keyboard (ui/page_keyboard.c): the kinds q2ui has, the one set ticked, and Key Sounds; a
    choice goes down the pipe as "set keyboard N" and "set keysound 0|1" and holds at once; the setting is
    [Q2POD] KEYBOARD and KEYSOUND in config.ini, QWERTY and on when the file has neither."""
    good = True
    to = ['rest', 'tick 6', 'rest', 'key centre', 'rest', 'tick 2', 'rest', 'key centre', 'rest', 'tick 1', 'rest', 'key centre', 'rest']

    def run(lines, config='[IPOD]\nLIGHT=0\n'):
        def before(d):
            (d/'config.ini').write_text(config)
        _, pics, _, (_, _, d), said = script(binary, work, 20, to + lines, '--page', 'home', '--keyboard', 'auto', queue=True, ctl=True,
                                             before=before)
        return d, said, pics
    d, _, pics = run(['rows @a.txt', 'shot @page.ppm'])
    names = [r.split('\t')[0] for r in dumped(d, 'a.txt')]
    # the second kind picked, then Key Sounds, the last row, switched
    d, said, _ = run(['tick 1', 'rest', 'key centre', 'rest', f'tick {len(names) - 2}', 'rest', 'key centre', 'rest'])
    good &= check("Keyboard's rows are the kinds q2ui has, QWERTY first and Strip last, then Key Sounds",
                  names[0] == 'QWERTY' and names[-2:] == ['Strip', 'Key Sounds'] and set(names[1:-2]) <= {'Groups', 'Ring'}, names)
    good &= check('a kind picked is sent as set keyboard N (its KB_KIND number) and Key Sounds as set keysound 0|1',
                  len(names) > 2 and said == [f"set keyboard {['QWERTY', 'Groups', 'Ring', 'Strip'].index(names[1])}", 'set keysound 0'],
                  said)
    keep = os.environ.get('Q2UI_PAGES')
    if keep and 'page' in pics:
        (pathlib.Path(keep)/'strip').mkdir(parents=True, exist_ok=True)
        save_png(pics['page'], pathlib.Path(keep)/'strip'/'settings-keyboard.png')
    # the setting read: nothing in the file is QWERTY, KEYBOARD=3 the strip, a value out of range QWERTY again
    kinds = []
    for config in ('', '[Q2POD]\nKEYBOARD=3\n', '[Q2POD]\nKEYBOARD=9\n'):
        orig = strip_run.__globals__['folder']

        def with_config(w, n, config=config):
            d = orig(w, n)
            (d/'config.ini').write_text('[IPOD]\nLIGHT=0\n' + config)
            return d
        strip_run.__globals__['folder'] = with_config
        try:
            _, _, frames, _ = strip_run(binary, work, 'setting', TO_NAME + ['run 50'], options=('--keyboard', 'auto'))
        finally:
            strip_run.__globals__['folder'] = orig
        kinds.append(frames[-1]['kb'] if frames else None)
    good &= check('the setting is [Q2POD] KEYBOARD: QWERTY (0) with no key, the strip at 3, QWERTY again for a value out of range',
                  kinds == [0, 3, 0], kinds)
    return good


GR_X, GR_KEYS = (47, 141, 234, 328), ('abc', 'def', 'ghi', 'jkl', 'mno', 'pqrs', 'tuv', 'wxyz')


def gr(key):
    """Where a Groups key's middle is under a box or a field (ui/kb_groups.c build), as `X Y`: a group by one of its
    letters, or mode, space, erase, return."""
    named = {'mode': (51, 286), 'space': (155, 286), 'erase': (237, 286), 'return': (322, 286)}
    if key in named:
        return '%d %d' % named[key]
    i = next(i for i, g in enumerate(GR_KEYS) if key in g)
    return f'{GR_X[i % 4]} {143 + 78 * (i // 4)}'


def gr_tap(*keys):
    return [x for k in keys for x in (f'touch {gr(k)}', 'lift', 'run 30')]


def kb_groups(binary, work):
    """The Groups keyboard (ui/kb_groups.c), multi-tap as a phone's keypad: a press on a group types its first character
    pending, another on the same group within 900 ms its next, round and round; the time running out or a press on
    another key settles it. By touch, and by the wheel alone (the highlight moves between keys, never onto a letter;
    Centre presses). A press held is a capital, a name's words start with one, the switch reaches the digits and every
    symbol, the erase key takes the pending character, and a cursor moved under it settles it."""
    good = True

    def run(name, lines, to=TO_PASS):
        return strip_run(binary, work, 'groups-' + name, to + lines, options=('--keyboard', 'groups'))

    # abc twice is b; a second's pause settles it; abc once more a, then def settles the a and types d; abc four times
    # comes round to a
    pics, verbs, frames, _ = run('tap', gr_tap('a', 'a') + ['shot @pending.ppm', 'run 1000'] + gr_tap('a', 'd') + ['run 1000']
                                 + gr_tap('a', 'a', 'a', 'a', 'return') + ['api', 'rest'])
    good &= check('a group pressed again within its time is its next character, round to its first; its time up or another key '
                  'settles it: abc twice, a pause, abc, def, a pause, abc four times types b, a, d, a',
                  verbs == ['hotspot pass tulip-river-42bada'], verbs)
    first = next((i for i, f in enumerate(frames) if f['pend'] == 0), None)
    gone = next((i for i, f in enumerate(frames) if first is not None and i > first and f['pend'] == -1), None)
    last = max((i for i, f in enumerate(frames[:gone]) if f['idx'] == 1), default=None) if gone else None
    start = next((i for i, f in enumerate(frames) if f['idx'] == 1), None)
    held = (frames[gone]['t'] - frames[start]['t']) / 1000 if gone and start is not None else -1
    good &= check('the pending character settles 900 ms after the press that made it', last is not None and 880 <= held <= 940,
                  f'{held:.0f} ms')
    shot_ = pics.get('pending')
    line = [x for x in range(40, 360) if shot_ and shot_.at(x, 94) == ACCENT]
    good &= check('... shown meanwhile over a line in the accent under it in the text', 4 <= len(line) <= 14, line)
    # the wheel alone: the highlight to abc, Centre twice (b), on to def, Centre (the b settled, d); round the other
    # way to the return key and Centre commits. The wheel never chose a letter: only keys
    _, verbs, frames, _ = run('wheel', ['tick 1', 'run 30', 'key centre', 'run 30', 'key centre', 'run 30', 'tick 1', 'run 30', 'key centre',
                                        'run 30', 'tick -2', 'run 30', 'key centre', 'api', 'rest'])
    good &= check('the wheel alone: ticks move the highlight from key to key, Centre presses the lit key (again on a group, its '
                  'next character), Centre on the return key commits', verbs == ['hotspot pass tulip-river-42bd']
                  and max(f['gsel'] for f in frames) == 11 and frames[-1]['keys'] == 12, verbs)
    # capitals: a finger held on a group, and Centre held on the lit one
    _, verbs, _, _ = run('caps', [f'touch {gr("g")}', 'run 500', 'lift', 'run 1000', 'tick 1', 'run 30', 'down centre', 'hold centre',
                                  'let centre', 'run 1000'] + gr_tap('return') + ['api', 'rest'])
    good &= check('a press held 380 ms makes the pending character a capital, a finger\'s or Centre\'s',
                  verbs == ['hotspot pass tulip-river-42GA'], verbs)
    # the switch: 123 (its first group pressed twice is 2), #+= (its third group is # %), abc again
    _, verbs, frames, _ = run('layers', gr_tap('mode', 'a', 'a', 'mode', 'g', 'mode', 'w', 'return') + ['api', 'rest'])
    good &= check('the switch goes round abc, 123 and #+=: 2, # and w typed', verbs == ['hotspot pass tulip-river-422%23w']
                  and {f['glayer'] for f in frames} == {0, 1, 2}, verbs)
    # the erase key takes the pending character; Previous moving the cursor settles it, and the same group pressed
    # again then types a new character where the cursor is
    _, verbs, frames, _ = run('erase', gr_tap('a', 'erase', 'd') + ['key prev', 'run 30'] + gr_tap('d', 'return') + ['api', 'rest'])
    good &= check('the erase key takes the pending character, and a cursor moved from under it settles it: a erased, d, '
                  'Previous, and d again is a second d before the first', verbs == ['hotspot pass tulip-river-42dd'], verbs)
    # a name's words start with a capital: the name erased, jkl twice
    _, verbs, _, _ = run('name', [f'touch {gr("erase")}', 'run 4000', 'lift', 'run 50'] + gr_tap('j', 'j', 'return') + ['api', 'rest'], TO_NAME)
    good &= check("a name's first character is a capital by itself", verbs == ['name K'], verbs)
    # Search hears of a character when it settles, not of each one its key goes through: pqrs pressed four times asks
    # the library for s alone; and pressed twice then the return key at once, for q before the results take the wheel
    asked, _, _ = kb_search(binary, work, 'groups', ['tick 6', 'run 30'] + ['key centre', 'api', 'run 250'] * 4 + ['run 1000', 'api', 'rest'])
    quick, text, _ = kb_search(binary, work, 'groups', ['tick 6', 'run 30', 'key centre', 'run 30', 'key centre', 'run 30', 'key play',
                                                        'api', 'rest'])
    good &= check('Search is asked for a pending character once it settles, not for each its key goes through, and at once '
                  'when the text is submitted', asked == ['s'] and quick == ['q'], f'{asked} {quick}')
    return good


def ring_xy(i, n=30):
    """Where the Ring keyboard draws stop i of n (ui/kb_ring.c along): along a rounded rectangle 22 px in from the
    screen's edge with 58 px corners, clockwise from its top middle, as `X Y`."""
    left, top, right, foot, c = 22, 22, W - 22, H - 22, 58
    flat, side, arc = right - left - 2 * c, foot - top - 2 * c, math.pi * c / 2
    d = (2 * flat + 2 * side + 4 * arc) * i / n
    segs = [flat / 2, arc, side, arc, flat, arc, side, arc, flat / 2]
    k = 0
    while k < 8 and d > segs[k]:
        d -= segs[k]
        k += 1
    a = d / c
    x, y = [(W / 2 + d, top), (right - c + c * math.sin(a), top + c - c * math.cos(a)), (right, top + c + d),
            (right - c + c * math.cos(a), foot - c + c * math.sin(a)), (right - c - d, foot),
            (left + c - c * math.sin(a), foot - c + c * math.cos(a)), (left, foot - c - d),
            (left + c - c * math.cos(a), top + c - c * math.sin(a)), (left + c + d, top)][k]
    return f'{round(x)} {round(y)}'


def kb_search(binary, work, kind, lines, *options):
    """Search on Vamp OS under keyboard `kind`, its library a stand-in: (what was asked of it, the trace's lines, the
    pictures, also to $Q2UI_PAGES/strip as KIND-search-PIC.png)."""
    held = {}

    def start(d):
        (d/'vamp').mkdir()
        held['d'] = d
        held['lib'] = Service(d/'vamp/lib.sock', 'Q2LIB/1', Library(d/'library.db', {'caps': [LIB_CAPS]}, ()), threads=True)
        held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [PLAY_CAPS], 'now': [PLAY_IDLE]})
    _, pics, _ = script(binary, work, 60, TO_SEARCH + lines, '--page', 'home', '--api-dir', '@vamp', '--keyboard', kind, *options,
                        before=start, code=None)[:3]
    asked = [urllib.parse.unquote(x.split(' ')[1]) for x in held['lib'].lines if x.startswith('search ')]
    for s in ('lib', 'play'):
        held[s].close()
    keep = os.environ.get('Q2UI_PAGES')
    if keep:
        (pathlib.Path(keep)/'strip').mkdir(parents=True, exist_ok=True)
        for pic in pics:
            save_png(pics[pic], pathlib.Path(keep)/'strip'/f'{kind}-search-{pic}.png')
    return asked, (held['d']/'trace').read_text().splitlines(), pics


def kb_ring(binary, work):
    """The Ring keyboard (ui/kb_ring.c): the thumb's place on the wheel, read raw, is the stop lit (30 stops, 6.67 of the
    wheel's 200 places each, a from the place --ring-top names and on clockwise); the light stays on a stop until the
    thumb is 0.65 of a stop past its middle; lifting types nothing and puts the light back where the thumb was 40 ms
    before; Centre types (held, a capital). Ticks move the light only when no raw report comes. A tap on a stop's
    drawing types it. The text sits inside the ring, and Search's results too."""
    good = True
    opts = ('--keyboard', 'ring', '--ring-top', '100')  # a script's thumb lands at place 100: a

    def run(name, lines, to=TO_PASS, options=opts):
        return strip_run(binary, work, 'ring-' + name, to + lines, options=options)

    # the thumb lands on a (Centre: a), turns three stops clockwise to d (Centre: d), lifts (nothing typed, the light
    # stays: Centre, d again), lands where it was and turns back four stops past a to the return key (Centre commits)
    pics, verbs, frames, _ = run('type', ['wheel 0 0', 'run 30', 'shot @open.ppm', 'key centre', 'wheel 3 7', 'key centre', 'shot @typed.ppm',
                                          'wheel lift', 'run 100', 'key centre', 'wheel 4 -7', 'key centre', 'api', 'rest'])
    good &= check("the thumb's place on the wheel is the character lit and Centre types it: a where it lands, d three stops on, "
                  'nothing as it lifts, d again from the light it left, and the return key four stops back commits',
                  verbs == ['hotspot pass tulip-river-42add'] and frames[-1]['stops'] == 30 and frames[-1]['kb'] == 2, verbs)
    lit = pics.get('open')
    good &= check('the lit stop is drawn on the accent where the ring has it, a at the top middle; the text is inside the ring',
                  bool(lit) and lit.at(*[int(v) for v in ring_xy(0).split()][:1], 34) == ACCENT
                  and any(max(lit.at(x, 156)) > 150 for x in range(100, 280)), lit.at(187, 34) if lit else None)
    # the light stays on its stop until the thumb is 0.65 of a stop (4.3 places) past its middle: 4 places on is still
    # a, 5 is b, and 2 back from there (3 places from a's middle, 3.7 from b's) is still b
    _, _, frames, _ = run('stick', ['wheel 1 4', 'run 30', 'wheel 1 1', 'run 30', 'wheel 1 -2', 'run 30'])
    seen = [f['rsel'] for f in frames if f['thumb']]
    turns = [a for a, b in zip(seen, seen[1:] + [None]) if a != b]
    good &= check('the light does not flicker between two stops: it leaves a stop 0.65 of a stop past its middle, not at the '
                  'line between them', turns == [0, 1], turns)
    # a thumb drags as it lifts: a stop crossed in the last 40 ms is not kept
    _, verbs, frames, _ = run('lift', ['wheel 3 7', 'run 100', 'wheel 1 7', 'wheel lift', 'run 50', 'down centre', 'hold centre',
                                       'let centre', 'run 30', f'touch {ring_xy(29)}', 'lift', 'api', 'rest'])
    good &= check('lifting types nothing and puts the light back where the thumb was 40 ms before; Centre held types its '
                  'capital; a tap on the return key\'s drawing commits', verbs == ['hotspot pass tulip-river-42D'], verbs)
    # with no raw report (a script's ticks alone) a tick moves the light a stop; a tap on a stop's drawing types it;
    # the switch's drawing leads to the digits (0 at the top) and round to the letters
    _, verbs, frames, _ = run('touch', ['tick 2', 'run 30', 'key centre', f'touch {ring_xy(7)}', 'lift', 'run 30', f'touch {ring_xy(28)}',
                                        'lift', 'run 30', f'touch {ring_xy(1)}', 'lift', 'run 30', f'touch {ring_xy(28)}', 'lift',
                                        'run 30', f'touch {ring_xy(4)}', 'lift', 'run 30', f'touch {ring_xy(28)}', 'lift', 'run 30',
                                        f'touch {ring_xy(25)}', 'lift', 'run 30', f'touch {ring_xy(29)}', 'lift', 'api', 'rest'])
    good &= check('ticks move the light when the wheel sends no raw report, a tap on a stop types it, and the switch goes '
                  'round the digits and the symbols: c, h, 1, % and z', verbs == ['hotspot pass tulip-river-42ch1%25z']
                  and {f['rlayer'] for f in frames} == {0, 1, 2}, verbs)
    # a name: its first character a capital by itself, the text on its own line inside the ring
    pics, verbs, _, _ = run('name', ['down prev', 'run 4000', 'up prev', 'wheel 0 0', 'key centre', 'key centre', 'shot @name.ppm',
                                     'key play', 'api', 'rest'], TO_NAME)
    good &= check("a name's first character is a capital by itself", verbs == ['name Aa'], verbs)
    # Search inside the ring: h (seven stops from a) and a typed, the results listed between the query line and the
    # ring's foot, clear of its characters
    asked, text, pics = kb_search(binary, work, 'ring', ['wheel 7 7', 'key centre', 'api', 'rest', 'wheel 7 -7', 'key centre', 'api', 'rest',
                                                         'shot @typed.ppm', 'wheel lift', 'rest'], '--ring-top', '100')
    last = dict(p.split('=') for p in text[-1].split()) if text else {}
    shot_ = pics.get('typed')
    rows = sum(1 for y in range(90, 270) if shot_ and any(max(shot_.at(x, y)) > 150 for x in range(70, 250)))
    edge = sum(1 for y in range(96, 262) if shot_ and any(max(shot_.at(x, y)) > 150 for x in list(range(44, 52)) + list(range(324, 332))))
    good &= check('Search inside the ring: h and a typed ask the library for h and ha, and its results show inside the ring, '
                  "none of their ink under the ring's characters", asked[-2:] == ['h', 'ha'] and int(last.get('results', 0)) > 0
                  and rows > 40 and edge == 0, f'{asked} rows {rows} edge {edge}')
    return good


KB_COST_MOST = 3
QW_ROWS = ('qwertyuiop', 'asdfghjkl', 'zxcvbnm')


def qw(key, top=104, foot=312):
    """Where a QWERTY key's middle is (ui/kb_qwerty.c build), as `X Y`: a letter, or shift, erase, mode, space, return;
    top is the keyboard's (104 under a box or a field, 148 under Search)."""
    rh = (foot - top) / 4
    named = {'shift': (28, 2), 'erase': (347, 2), 'mode': (51, 3), 'space': (187, 3), 'return': (322, 3)}
    if key in named:
        x, row = named[key]
    else:
        row = next(i for i, r in enumerate(QW_ROWS) if key in r)
        x = (375 - len(QW_ROWS[row]) * 37.5) / 2 + (QW_ROWS[row].index(key) + 0.5) * 37.5
    return f'{round(x)} {round(top + (row + 0.5) * rh)}'


def qw_tap(*keys, **where):
    return [x for k in keys for x in (f'touch {qw(k, **where)}', 'lift', 'run 30')]


def kb_qwerty(binary, work):
    """The QWERTY keyboard (ui/kb_qwerty.c) on Guest Play's Name, Rename and hotspot password: typed by touch (a name's
    capitals, the layers, the erase key held), a finger sliding to another key before it lifts, the wheel stepping the
    character a tap typed, the wheel alone, a letter held for its capital, and the decoder reading a touch near two
    keys by what is likely where the text has a prior and by the touch alone in a password. Pictures to
    $Q2UI_PAGES/strip when set."""
    good = True

    def run(name, lines, answers=None):
        return strip_run(binary, work, 'qwerty-' + name, lines, answers, options=('--keyboard', 'qwerty'))

    # a name by touch: the erase key held clears "Test Q2"; a name's words start with capitals by themselves; 123
    # for the digit; the return key commits
    pics, verbs, frames, _ = run('name', TO_NAME + ['shot @open.ppm', f'touch {qw("erase")}', 'run 4000', 'lift', 'run 50']
                                 + qw_tap('k', 'i', 't', 'space', 'q', 'mode') + ['touch 56 130', 'lift', 'run 30', 'shot @typed.ppm']
                                 + qw_tap('return') + ['api', 'rest'])
    good &= check("QWERTY by touch: the erase key held clears the name, a name's words start with capitals, 123 has the "
                  'digits, the return key commits: name Kit Q2 sent', verbs == ['name Kit%20Q2'], verbs)
    good &= check('... the page is the entry under kind 0, its keys 31 and then 123\'s 30, the text in the box over them',
                  bool(frames) and frames[0]['kb'] == 0 and frames[0]['keys'] == 31 and any(f['keys'] == 30 and f['qlayer'] == 1 for f in frames),
                  frames[:1])
    # a finger slides before it lifts: down on g, across to h: h; down on a, up off the keyboard: nothing
    _, verbs, frames, _ = run('slide', TO_PASS + [f'touch {qw("g")}', 'run 30', f'move {qw("h")}', 'run 30', 'lift', 'run 30',
                                                  f'touch {qw("a")}', 'run 30', 'move 40 150', 'move 40 40', 'run 30', 'lift', 'run 30']
                              + qw_tap('return') + ['api', 'rest'])
    good &= check('a finger that slides to another key types the key it lifts on, and one that slides up off the keyboard '
                  'types nothing', verbs == ['hotspot pass tulip-river-42h'], verbs)
    # the wheel corrects a tap: g typed, a tick on makes it h, two back f; Centre accepts, and the next tick is the
    # wheel's own highlight, typing nothing
    _, verbs, frames, _ = run('wheelfix', TO_PASS + qw_tap('g') + ['tick 1', 'run 30', 'tick -2', 'run 30', 'key centre', 'tick 1',
                                                                   'run 30'] + qw_tap('return') + ['api', 'rest'])
    ring = [f['adjust'] for f in frames]
    good &= check('after a tap the wheel steps the character typed to the key beside it (g, h, then f) and Centre accepts it',
                  verbs == ['hotspot pass tulip-river-42f'] and 1 in ring and ring[-1] == 0, f'{verbs} {ring[-5:]}')
    # the wheel alone: the highlight from q, three keys on to r, Centre types it; round the other way to the return
    # key, Centre commits. Centre held on a letter types its capital
    _, verbs, frames, _ = run('wheel', TO_PASS + ['tick 4', 'run 30', 'key centre', 'run 30', 'down centre', 'hold centre',
                                                  'let centre', 'run 30', 'tick -4', 'run 30', 'key centre', 'api', 'rest'])
    good &= check('the wheel alone types: the highlight walks the keys, Centre presses the lit one, Centre held types its '
                  'capital, and Centre on the return key commits', verbs == ['hotspot pass tulip-river-42rR'], verbs)
    # a letter held under the finger turns to its capital; the shift's one tap is one capital, two taps lock
    _, verbs, frames, _ = run('caps', TO_PASS + [f'touch {qw("a")}', 'run 500', 'lift', 'run 30'] + qw_tap('shift', 'b', 'b')
                              + [f'touch {qw("shift")}', 'lift', 'run 30', f'touch {qw("shift")}', 'lift', 'run 30'] + qw_tap('c', 'c', 'return')
                              + ['api', 'rest'])
    good &= check('a letter held 380 ms is its capital; the shift tapped once is one capital, twice capitals until tapped again',
                  verbs == ['hotspot pass tulip-river-42ABbCC'], verbs)
    # every symbol is two switches away: 123, then #+=, then # (the fifth key of its first row)
    _, verbs, frames, _ = run('symbols', TO_PASS + qw_tap('mode') + [f'touch {qw("shift")}', 'lift', 'run 30', 'touch 169 130', 'lift',
                                                                     'run 30'] + qw_tap('mode', 'z', 'return') + ['api', 'rest'])
    good &= check('123 and then #+= reach the symbols, abc comes back to the letters', verbs == ['hotspot pass tulip-river-42%23z'], verbs)
    # the decoder: a touch 4 px on y's side of the line between y and u. After Q, English says u; in a password
    # nothing is likely and the touch alone says y. On u's own middle a touch is u either way
    edge = '221 130'
    _, verbs, frames, _ = run('prior', TO_NAME + [f'touch {qw("erase")}', 'run 4000', 'lift', 'run 50'] + qw_tap('q')
                              + [f'touch {edge}', 'lift', 'run 30'] + qw_tap('return') + ['api', 'rest'])
    primed = [f['prior'] for f in frames]
    _, plain, _, _ = run('noprior', TO_PASS + qw_tap('q') + [f'touch {edge}', 'lift', 'run 30'] + qw_tap('return') + ['api', 'rest'])
    good &= check('a touch just on y\'s side of the line between y and u types u after Q in a name, where English makes it '
                  'likely, and y in a password, which is read by the touch alone',
                  verbs == ['name Qu'] and plain == ['hotspot pass tulip-river-42qy'] and primed[-1] == 1, f'{verbs} {plain}')
    # a password's bubble stays 450 ms after the finger lifts, over the key typed; a name's goes with the finger
    _, _, frames, _ = run('echo', TO_PASS + [f'touch {qw("g")}', 'run 30', 'lift', 'run 800'])
    up = [f['t'] for f in frames if f['echo'] >= 0]
    _, _, named, _ = run('noecho', TO_NAME + [f'touch {qw("g")}', 'run 30', 'lift', 'run 800'])
    good &= check("a password's character stays in its bubble 450 ms after the finger lifts, the one look at it; a name's "
                  'bubble goes with the finger', bool(up) and 430 <= (up[-1] - up[0]) / 1000 <= 480 and frames[-1]['echo'] == -1
                  and all(f['echo'] == -1 for f in named), f'{(up[-1] - up[0]) / 1000 if up else None} ms')
    # --kb-trace: a name's touches are written for tuning the touch model, a password's never
    def traced(to):
        strip_run(binary, work, 'qwerty-trace', to + qw_tap('g', 'h') + ['run 50'], options=('--keyboard', 'qwerty', '--kb-trace', '@taps'))
        f = strip_run.dir/'taps'
        return f.read_text().splitlines() if f.exists() else []
    named, secret = traced(TO_NAME), traced(TO_PASS)
    good &= check("--kb-trace writes each touch a name's keyboard commits (where it landed, the key read) and nothing at all "
                  'while a password is typed', len(named) == 2 and all(x.startswith('tap mode=1 ') and ' x=' in x for x in named)
                  and secret == [], f'{named} {secret}')
    # Search under QWERTY: the status row gives its place to the query line while the keys show, the results between it
    # and the keys; "ha" typed by touch lists what holds it, each letter asking again
    held = {}

    def start(d):
        (d/'vamp').mkdir()
        held['d'] = d
        held['lib'] = Service(d/'vamp/lib.sock', 'Q2LIB/1', Library(d/'library.db', {'caps': [LIB_CAPS]}, ()), threads=True)
        held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [PLAY_CAPS], 'now': [PLAY_IDLE]})
    top = {'top': 148}
    _, pics, _ = script(binary, work, 60, TO_SEARCH + ['shot @empty.ppm'] + qw_tap('h', **top) + ['api', 'rest'] + qw_tap('a', **top)
                        + ['api', 'rest', 'shot @typed.ppm', f'touch {qw("mode", **top)}', 'lift', 'rest', 'shot @digits.ppm',
                           'key return', 'rest', 'shot @shut.ppm'],
                        '--page', 'home', '--api-dir', '@vamp', '--keyboard', 'qwerty', before=start, code=None)[:3]
    asked = [urllib.parse.unquote(x.split(' ')[1]) for x in held['lib'].lines if x.startswith('search ')]
    for s in ('lib', 'play'):
        held[s].close()
    text = (held['d']/'trace').read_text().splitlines()
    typed = next((x for x in reversed(text) if 'qlayer=0' in x and 'len=2' in x), '')
    found = dict(p.split('=') for p in typed.split()) if typed else {}
    good &= check('Search under QWERTY: h and then a typed by touch ask the library for h and for ha, and its results show',
                  asked[-2:] == ['h', 'ha'] and int(found.get('results', 0)) > 0 and found.get('kb') == '0', f'{asked} {typed[-120:]}')
    keep = os.environ.get('Q2UI_PAGES')
    if keep:
        for pic in pics:
            save_png(pics[pic], pathlib.Path(keep)/'strip'/f'qwerty-search-{pic}.png')
    shot_, shut = pics.get('typed'), pics.get('shut')
    rows = lambda pic: sum(1 for y in range(60, 146) if any(max(pic.at(x, y)) > 150 for x in range(24, 200)))  # noqa: E731
    good &= check('... the status row hidden while the keys show (the query line in its place) with the results between it '
                  'and the keys, and back when Return shuts the keyboard',
                  bool(shot_ and shut) and max(shot_.at(70, 22)) < 60 and max(max(shut.at(x, 22)) for x in range(55, 105)) > 150
                  and rows(shot_) > 30, f'{shot_.at(70, 22) if shot_ else None} {rows(shot_) if shot_ else None}')
    return good


# kbmatrix: every caller of text entry (ui/entry.c entry_open) under every kind of keyboard, by the wheel and keys alone
# and by touch alone. An action typed is a character or one of these
KM_ERASE, KM_RETURN, KM_SHOT = '<erase>', '<return>', '<shot>'
KM_KB = {'qwerty': 0, 'groups': 1, 'ring': 2, 'strip': 3}  # KB_KIND_* (ui/kb.h)
KM_OPTS = ('--ring-top', '100')  # the script's thumb lands at place 100, the ring's first stop (kb_ring's)
KM_NAMED = ('SPACE', 'SHIFT', 'ERASE', 'MODE', 'RETURN')
# the Trusted Guest renamed: SAM's name has an apostrophe, which no Guest Play name may hold (ui/guest_set.c unsafe), so a
# Rename that keeps it is refused whatever is typed
KM_GUEST = SAM.replace("name=Sam's%20iPhone", 'name=Fixture%20Guest')
KM_STRIP_Y, KM_STRIP_RET, KM_STRIP_SEEN = 271, 318, 10  # ui/kb_strip.c: the strip's middle, the return key's, cells in sight


@contextlib.contextmanager
def km_quiet():
    """$Q2UI_PAGES unset meanwhile: strip_run and kb_search would put this group's pictures among theirs"""
    keep = os.environ.pop('Q2UI_PAGES', None)
    try:
        yield
    finally:
        if keep is not None:
            os.environ['Q2UI_PAGES'] = keep


def km_layouts(engine):
    """Each keyboard's keys for each mode, in the order the wheel walks them: {(kind, mode): [(label, x, y)]}, a label the
    character a key types, a group's characters, or one of KM_NAMED. QWERTY's keys (its number pad's too) and Groups' letters as q2ui-test --kbsim
    reads the built keyboards (a key that types nothing is 0 or -, in their build order); Groups' number pad from
    ui/kb_groups.c build (three rows of four, the erase and the return key under them); the Ring's stops where ring_xy
    draws them; the strip's stops (the switcher, the run, the return key) with no place of their own (km_touch's)."""
    def keys(*args):
        out = subprocess.run([str(engine), '--kbsim', *args], input='keys\n', capture_output=True, text=True, timeout=30).stdout
        return [x.split() for x in out.splitlines() if len(x.split()) == 5]
    got = {}
    for mode in ('name', 'password', 'search', 'number'):
        unnamed = iter(['ERASE', 'RETURN'] if mode == 'number' else ['SHIFT', 'ERASE', 'MODE', 'RETURN'])
        got['qwerty', mode] = [(next(unnamed) if k[0] == '0' else 'SPACE' if k[0] == '32' else chr(int(k[0])),
                                round(float(k[1])), round(float(k[2]))) for k in keys(mode)]
        if mode != 'number':
            unnamed = iter(['MODE', 'ERASE', 'RETURN'])
            got['groups', mode] = [(next(unnamed) if k[0] == '-' else k[0], round(float(k[1])), round(float(k[2])))
                                   for k in keys('groups', *(['search'] if mode == 'search' else []))]
    gh, gw, c = (312 - 104 - 52) / 3, W / 4, W - 40 - 62 - 3
    got['groups', 'number'] = ([(ch, round((i % 4 + 0.5) * gw), round(104 + (i // 4 + 0.5) * gh)) for i, ch in enumerate('1234567890.')]
                               + [('ERASE', round(c / 2), 286), ('RETURN', round((c + W) / 2), 286)])
    for mode in ('name', 'password', 'search', 'number'):
        stops = (list('0123456789.') + ['ERASE', 'RETURN'] if mode == 'number'
                 else list('abcdefghijklmnopqrstuvwxyz') + ['SPACE', 'ERASE', 'MODE', 'RETURN'])
        got['ring', mode] = [(s, *map(int, ring_xy(i, len(stops)).split())) for i, s in enumerate(stops)]
        run = list('0123456789.') if mode == 'number' else list('abcdefghijklmnopqrstuvwxyz') + ['SPACE']
        got['strip', mode] = [(s, 0, 0) for s in ['MODE'] + run + ['RETURN']]
    return got


def km_key(keys, a):
    """the key that does action a, and which press of it types the character (a group's second is 1)"""
    for i, (label, _, _) in enumerate(keys):
        if a in (KM_ERASE, KM_RETURN):
            if label == a.strip('<>').upper():
                return i, 0
        elif label not in KM_NAMED and a in label:
            return i, label.index(a)
    raise ValueError(f'no key types {a!r}')


def km_shot(mode):
    """the picture of what is typed: a password's after its last character's second in place of its dot and any bubble
    (ui/entry.c peek, ui/kb_qwerty.c ECHO_MS), so no character of it is in the picture"""
    return ['run 1100' if mode == 'password' else 'run 50', 'shot @matrix.ppm']


def km_settles(kind, keys, actions, k, i):
    """Groups: the pending character settled before the next press when that press is on the same group"""
    nxt = next((a for a in actions[k + 1:] if a != KM_SHOT), None)
    return kind == 'groups' and nxt not in (None, KM_ERASE, KM_RETURN) and km_key(keys, nxt)[0] == i


def km_wheel(kind, keys, actions, mode, after=()):
    """Script lines typing actions by the wheel and the keys alone. The strip: one turn of ticks to the stop (a pause
    between turns, as a turn stops at either end), Centre; erase by Previous held past the entry's first erase (450 ms)
    and let go. QWERTY and Groups: ticks walk the keys in order from none lit (the first tick lights the first key),
    Centre presses (again on a group for its next character). The Ring: the thumb on the wheel turned to the stop's
    middle, Centre; lifted before the return key's Centre. after: lines after each action (Search's answers)."""
    lines, n = [], len(keys)
    sel = 1 if kind == 'strip' else -1
    place = 0
    if kind == 'ring':
        lines += ['wheel 0 0', 'run 30']
    for k, a in enumerate(actions):
        if a == KM_SHOT:
            lines += km_shot(mode)
            continue
        if kind == 'strip' and a == KM_ERASE:
            lines += ['down prev', 'run 600', 'hold prev', 'let prev', 'run 100'] + list(after)
            continue
        i, press = km_key(keys, a)
        if kind == 'strip':
            lines += ['run 400'] + ([f'tick {i - sel}', 'run 400'] if i != sel else []) + ['key centre', 'run 30']
        elif kind == 'ring':
            units = round((i * 200 / n - place + 100) % 200 - 100)
            q, r = divmod(abs(units), 7)
            step = 1 if units > 0 else -1
            lines += ([f'wheel {q} {7 * step}'] if q else []) + ([f'wheel 1 {r * step}'] if r else []) + ['run 50']
            place += units
            lines += (['wheel lift', 'run 50'] if a == KM_RETURN else []) + ['key centre', 'run 30']
        else:
            d = (i + 1 if i + 1 <= n - i else i - n) if sel < 0 else ((i - sel + n // 2) % n) - n // 2
            lines += ([f'tick {d}', 'run 30'] if d else []) + ['key centre', 'run 30'] * (press + 1)
            if km_settles(kind, keys, actions, k, i):
                lines += ['run 1000']
        sel = i
        lines += list(after)
    return lines


def km_strip_follow(stop, off, run):
    """ui/kb_strip.c follow: the run's first cell shown, kept so the highlight is a cell in from either edge"""
    if not 0 < stop <= run:
        return off
    r, most = stop - 1, run - KM_STRIP_SEEN
    if r < off + 1:
        off = max(r - 1, 0)
    if r > off + KM_STRIP_SEEN - 2:
        off = min(r - KM_STRIP_SEEN + 2, most)
    return max(off, 0)


def km_touch(kind, keys, actions, mode, after=()):
    """Script lines typing actions by touch alone: a tap on each key (again on a group for its next character), on a
    Ring stop's drawing, or on a strip cell, the strip dragged first (a cell a 19 px, typing nothing) when the cell is
    out of sight. None when an action has no key to touch (the strip's erase is Previous held, a key)."""
    lines = []
    off, stop, run = 0, 1, len(keys) - 2
    for k, a in enumerate(actions):
        if a == KM_SHOT:
            lines += km_shot(mode)
            continue
        if kind == 'strip':
            if a == KM_ERASE:
                return None
            if a == KM_RETURN:
                lines += [f'touch {KM_STRIP_RET} {KM_STRIP_Y}', 'lift', 'run 30'] + list(after)
                continue
            t, _ = km_key(keys, a)
            if not off <= t - 1 < off + KM_STRIP_SEEN:
                while stop != t:  # drags of ten cells at most, each kept on the screen
                    cells = max(-10, min(10, t - stop))
                    dx = STRIP_CELL * abs(cells) + 5
                    lines += ([f'swipe 320 {KM_STRIP_Y} {320 - dx} {KM_STRIP_Y} 300'] if cells > 0
                              else [f'swipe 100 {KM_STRIP_Y} {100 + dx} {KM_STRIP_Y} 300']) + ['run 50']
                    for _ in range(abs(cells)):
                        stop += 1 if cells > 0 else -1
                        off = km_strip_follow(stop, off, run)
            lines += [f'touch {STRIP_RUN_X + 9 + (t - 1 - off) * STRIP_CELL} {KM_STRIP_Y}', 'lift', 'run 30']
            stop = t
            off = km_strip_follow(stop, off, run)
        else:
            i, press = km_key(keys, a)
            _, x, y = keys[i]
            lines += [f'touch {x} {y}', 'lift', 'run 30'] * (press + 1)
            if km_settles(kind, keys, actions, k, i):
                lines += ['run 1000']
        lines += list(after)
    return lines


def km_among(want, got):
    """whether want's items come in got in want's order, others between them"""
    it = iter(got)
    return all(any(x == w for x in it) for w in want)


def km_frames(lines):
    """the trace's frame lines (those with sel=) as dicts of their words"""
    return [dict(p.split('=', 1) for p in x.split() if '=' in p) for x in lines if ' sel=' in x or x.startswith('sel=')]


def km_vamp(binary, work, kind, lines, services, *options, n=20, now=PLAY_FILE, prepare=None):
    """q2ui on Vamp OS under keyboard kind with stand-ins (services: a socket's name to its protocol, its answers and
    whether it is threaded): each stand-in's lines, the trace's lines and the pictures; the run's folder is km_vamp.dir"""
    held = {}

    def start(d):
        (d/'vamp').mkdir()
        if prepare:
            prepare(d)
        for name, (proto, answers, threads) in services.items():
            held[name] = Service(d/f'vamp/{name}.sock', proto, answers, threads=threads)
        held['d'] = d
    try:
        _, pics, _ = script(binary, work, n, lines, '--page', 'home', '--api-dir', '@vamp', '--keyboard', kind, *KM_OPTS, *options,
                            now=now, before=start, code=None)[:3]
    finally:
        for name in services:
            if name in held:
                held[name].close()
    km_vamp.dir = held['d']
    return {name: list(held[name].lines) for name in services}, (held['d']/'trace').read_text().splitlines(), pics


def km_callers(binary, work):
    """Each caller of text entry as a dict: its name, its mode, the lines that open it (to), run(kind, lines) giving what
    it sent, the trace's lines and the pictures, the text typed and the character its last is corrected to (fix),
    sent(text, typed, fixed) what it sends for text, and pic, the mode a picture of it is saved under. A caller that
    could not be reached is a dict with its name and an error."""
    quote = lambda s: urllib.parse.quote(s, safe='')  # noqa: E731  ui/api.c api_pct
    callers = []

    def guest(kind, lines):
        with km_quiet():
            pics, verbs, _, text = strip_run(binary, work, 'matrix', lines, {'trusted': [KM_GUEST, 'ok']}, ('--keyboard', kind) + KM_OPTS)
        return verbs, text.splitlines(), pics
    sam = urllib.parse.unquote(KM_GUEST.split('name=')[1])
    callers += [dict(name='Guest Play > Name', mode='name', to=TO_NAME, run=guest, pic='name',
                     sent=lambda t, *_: [f'name {quote("Test Q2" + t)}']),
                dict(name='Guest Play > Rename', mode='name', to=TO_RENAME, run=guest,
                     sent=lambda t, *_: [f'rename AA:BB:CC:DD:EE:03 {quote(sam + t)}']),
                dict(name='Guest Play > Password', mode='password', to=TO_PASS, run=guest, pic='password',
                     sent=lambda t, *_: [f'hotspot pass {quote("tulip-river-42" + t)}'])]

    def wifi(kind, lines):
        said, text, pics = km_vamp(binary, work, kind, lines, {
            'net': ('Q2NET/1', {'caps': [NET_CAPS_JOIN], 'status': [NET_SEARCH], 'watch': ['ok'], 'scan': NET_SCAN,
                                'networks': NET_SAVED, 'add': ['ok']}, False),
            'bt': ('Q2BT/1', {'caps': [BT_CAPS], 'status': [GS_BT]}, False),
            'play': ('Q2PLAY/1', {'caps': [PLAY_CAPS], 'now': [PLAY_NOW]}, False)})
        return [v for v in said['net'] if v.startswith(('add ', 'join '))], text, pics
    # joined to none, the rows are the switch, Cafe (open), Home (saved) and Net (secure, not saved): Centre on Net asks
    # for its password, at least 8 bytes
    callers.append(dict(name="Wi-Fi > a network's password", mode='password', to=TO_WIFI + ['tick 3', 'rest', 'key centre', 'run 400'],
                        run=wifi, typed='tulipsil', sent=lambda t, *_: [f'add Fixture%20Net {quote(t)}']))

    def bt(kind, lines):
        said, text, pics = km_vamp(binary, work, kind, lines, {
            'bt': ('Q2BT/1', {'caps': [BTV_CAPS], 'status': [BTV_STATUS], 'devices': BTV_DEVICES, 'watch': ['ok', BTD_FOUND],
                              'alias': ['ok'], 'rename': ['ok']}, False),
            'play': ('Q2PLAY/1', {'caps': [PLAY_CAPS], 'now': [PLAY_NOW]}, False)}, '--bt-limits', '@btlimits', prepare=bt_glyphs)
        return [v for v in said['bt'] if v.startswith(('alias ', 'rename '))], text, pics
    callers += [dict(name='Bluetooth > Name', mode='name', to=BT_PAGE + ['tick 1', 'rest', 'key centre', 'run 100'], run=bt,
                     sent=lambda t, *_: [f'alias {quote("Fixture Vamp" + t)}']),
                dict(name="Bluetooth > a device's Rename", mode='name', run=bt,
                     to=BT_PAGE + ['tick 2', 'rest', 'key centre', 'rest', 'tick 3', 'rest', 'key centre', 'run 100'],
                     sent=lambda t, *_: [f'rename AA:BB:CC:DD:EE:11 {quote("Fixture Phones" + t)}'])]

    phone = car_text(phones=((CAR_ONE, 1, 0, CAR_PAIRED, 0, 'Test Phone'),))
    try:
        page = VampGeneral(binary, work, lead=['api', 'rest']).into('Settings').into('Car Remote')

        def car(kind, lines):
            _, _, d, said, _, pics = page.run(lines, files={'car': phone}, opts=('--keyboard', kind) + KM_OPTS)
            return [s for s in said if s.startswith('carrename ')], (d/'trace').read_text().splitlines(), pics
        callers.append(dict(name="Car Remote > a phone's Rename", mode='name', run=car,
                            to=['tick 2', 'run 300', 'key centre', 'run 400', 'key centre', 'run 400'],
                            sent=lambda t, *_: [f'carrename {CAR_ONE} Test Phone{t}']))
    except (RuntimeError, ValueError) as e:
        callers.append(dict(name="Car Remote > a phone's Rename", error=str(e)))

    pinned = vamp_page('playback')
    caps = next((t for b in transcripts(pinned) for k, t in b if k == '<' and t.startswith('caps ')), NP_CAPS) if pinned else NP_CAPS

    def eq_with(stand):
        def run(kind, lines):
            said, text, pics = km_vamp(binary, work, kind, ['api', 'rest'] + lines + ['api', 'rest'], {
                'play': ('Q2PLAY/1', {'caps': [caps], 'now': [PLAY_NOW], 'eq': stand()}, True)}, n=60, now=None)
            return [w for w in said['play'] if w.startswith(('eq preset save', 'eq preset rename', 'eq band'))], text, pics
        return run

    def to(label, rows):  # eq_vamp's: ticks from the first selectable row (a band's header passed over) to label's
        first = 1 if rows and rows[0].startswith('Band ') and '\t' not in rows[0] else 0
        return [f"tick {[r.split(chr(9))[0] for r in rows].index(label) - first}", 'rest']
    lead = []
    try:  # Home > Settings > Playback > EQ by the rows' titles, as eq_vamp walks it
        for name, label in (('home', 'Settings'), ('set', 'Playback'), ('play', 'EQ')):
            eq_with(EqStandIn)('strip', lead + [f'rows @r{name}.txt'])
            rows = list(itertools.dropwhile(lambda r: r == '', dumped(km_vamp.dir, f'r{name}.txt')))
            lead += to(label, rows) + ['key centre', 'api', 'rest']
    except (RuntimeError, ValueError, KeyError) as e:
        lead = str(e)
    eq = ['EQ > Save editor preset', 'EQ > Rename a preset', "EQ > a band's Frequency", "EQ > a band's Q"]
    if isinstance(lead, str):
        callers += [dict(name=n, error=f'Home > Settings > Playback > EQ not reached: {lead}') for n in eq]
    else:
        adv = lead + ['tick -4', 'rest', 'tick 1', 'rest', 'tick 1', 'rest']  # Simple's Low up to the tabs: Advanced, its first row
        presets = adv + to('Presets', EQ_ADVANCED) + ['key centre', 'api', 'rest']
        card = lambda: EqStandIn(card=['Mine', 'Bass Boost', 'Manual 01'])  # noqa: E731

        def one():
            s = EqStandIn()
            s.bands[0].update(freq=98)
            return s
        rows1 = list(EQ_ADVANCED)
        rows1[6] = '1  Peaking 98 Hz\tOff'
        band = ['Band 1', 'Band', 'Type\tPeaking', 'Frequency\t98', 'Gain\t0', 'Q\t1.41']
        on_band = adv + to('1  Peaking 98 Hz', rows1) + ['key centre', 'rest']
        held = ['down centre', 'hold centre', 'let centre', 'rest']  # Centre held on the row: its number typed
        callers += [dict(name=eq[0], mode='name', to=presets + to('Save editor preset', EQ_PRESETS) + ['key centre', 'rest'],
                         run=eq_with(card), sent=lambda t, *_: [f'eq preset save {quote("Manual 02" + t)}']),
                    dict(name=eq[1], mode='name', to=presets + to('Rename a preset', EQ_PRESETS) + ['key centre', 'rest', 'key centre', 'rest'],
                         run=eq_with(card), sent=lambda t, *_: [f'eq preset rename Mine {quote("Mine" + t)}']),
                    dict(name=eq[2], mode='number', to=on_band + to('Frequency', band) + held, run=eq_with(one), pic='number',
                         typed='125', fix='0', sent=lambda t, *_: [f'eq band 0 freq={t}']),
                    dict(name=eq[3], mode='number', to=on_band + to('Q', band) + held, run=eq_with(one),
                         typed='2.5', fix='4', sent=lambda t, *_: [f'eq band 0 q={t}'])]

    def search(kind, lines):
        with km_quiet():
            asked, text, pics = kb_search(binary, work, kind, lines, *KM_OPTS)
        return asked, text, pics
    # each change asks the library for the text as it is: each character typed, the erase and the correction
    callers.append(dict(name='Search', mode='search', to=[], run=search, pic='search',
                        sent=lambda t, typed, fixed: [typed[:i] for i in range(1, len(typed) + 1)]
                        + ([typed[:-1], t] if fixed else [])))
    for c in callers:
        c.setdefault('typed', 'sil')
        c.setdefault('fix', 'g')
    return callers


def kb_matrix(binary, work, engine=None):
    """Every caller of text entry (ui/entry.c entry_open; docs/ui-rewrite.md#text-entry) under every kind of keyboard:
    Guest Play's Name, a Trusted Guest's Rename and the hotspot's Password, a Wi-Fi network's password, Bluetooth's Name
    and a device's Rename, a Car Remote phone's Rename, an EQ preset's Save and Rename, a band's Frequency and Q, and
    Search. For each caller and kind, once by the wheel and the keys alone and once by touch alone: a short text typed,
    its last character erased and another typed in its place, submitted by the return key, and what the caller sent
    is that text (Search: the library asked for each change); the entry opened under the kind asked for and the page
    left (Search: the keyboard shut, the results kept). The letter strip has no erase by touch (Previous held is a key),
    so by touch it is typed and submitted only. And for each, cancelled: a character typed, Return shutting the keyboard
    and Return again leaving, nothing sent. Pictures, one a kind a mode after the text is typed, to
    $Q2UI_PAGES/matrix/KIND-MODE.png when set."""
    good, start, runs = True, time.time(), 0
    keys = km_layouts(engine or ui.build('host', 'q2ui-test'))
    keep = os.environ.get('Q2UI_PAGES')
    grid = []
    for c in km_callers(binary, work):
        if 'error' in c:
            good &= check(f"{c['name']} is reached for the keyboards' checks", False, c['error'])
            continue
        search, row = c['mode'] == 'search', []
        after = ['api', 'rest'] if search else []
        for kind in KM_KB:
            k = keys[kind, c['mode']]
            typed, kb = list(c['typed']), str(KM_KB[kind])
            for way in ('wheel', 'touch'):
                plan = (km_wheel if way == 'wheel' else km_touch)(kind, k, typed + [KM_SHOT, KM_ERASE, c['fix'], KM_RETURN], c['mode'], after)
                fixed = plan is not None
                if not fixed:  # no erase to touch: typed and submitted alone
                    plan = km_touch(kind, k, typed + [KM_SHOT, KM_RETURN], c['mode'], after)
                text = c['typed'][:-1] + c['fix'] if fixed else c['typed']
                other = ('touch', 'move', 'lift', 'swipe') if way == 'wheel' else ('tick', 'key', 'down', 'up', 'hold', 'let', 'wheel')
                assert not [x for x in plan if x.split()[0] in other], f'{kind} by the {way} has lines of the other way: {plan}'
                sent, lines, pics = c['run'](kind, c['to'] + plan + ['api', 'rest'])
                runs += 1
                frames = km_frames(lines)
                kinds = sorted({f['kb'] for f in frames if 'kb' in f})
                last = frames[-1] if frames else {}
                left = (last.get('strip') == '0' and last.get('search') == '2' and int(last.get('results', 0)) > 0 if search
                        else 'strip' not in last)
                want = c['sent'](text, c['typed'], fixed)
                # Groups' pending character is the text's while it is pending, so Search is told each character a press
                # goes round (pqrs to s asks p, then s or whichever its answers had time for): the changes typed come in
                # order among them, the last the text
                asked = sent == want or (kind == 'groups' and search and km_among(want, sent) and sent[-1:] == want[-1:])
                ok = kinds == [kb] and asked and left
                what = 'typed, corrected and submitted' if fixed else 'typed and submitted (no erase by touch)'
                good &= check(f"{c['name']} under {kind} by the {way} {'and keys ' if way == 'wheel' else ''}alone: {what}, "
                              + ('the library asked for each change, the keyboard shut on the results' if search
                                 else 'sent, the page left'), ok,
                              f"kinds {kinds} (want {[kb]}), sent {sent} (want {want}), left {left}: last frame "
                              + ' '.join(f'{x}={last[x]}' for x in ('strip', 'kb', 'len', 'cur', 'search', 'results') if x in last))
                row.append(f"{kind}/{way} {'ok' if ok else 'FAIL'}{'' if fixed else ' (no fix)'}")
                if keep and way == 'wheel' and c.get('pic') and 'matrix' in pics:
                    (pathlib.Path(keep)/'matrix').mkdir(parents=True, exist_ok=True)
                    save_png(pics['matrix'], pathlib.Path(keep)/'matrix'/f"{kind}-{c['pic']}.png")
            # cancelled: a character typed, Return shuts the keyboard, Return again leaves
            plan = km_wheel(kind, k, typed[:1], c['mode'], after) + (['wheel lift', 'run 50'] if kind == 'ring' else [])
            sent, lines, _ = c['run'](kind, c['to'] + plan + ['key return', 'run 100', 'key return', 'api', 'rest'])
            runs += 1
            frames = km_frames(lines)
            entry = [f for f in frames if 'strip' in f]
            shut = any(f['strip'] == '0' for f in entry[next((i for i, f in enumerate(entry) if f['strip'] == '1'), len(entry)):])
            want = [c['typed'][0]] if search else []
            last = frames[-1] if frames else {}
            asked = sent == want or (kind == 'groups' and search and sent[-1:] == want)
            # Search's submit is no verb: it hands the wheel to the results (search=2), which a cancel never does
            listed = search and any(f.get('search') == '2' for f in entry)
            ok = sorted({f['kb'] for f in entry}) == [str(KM_KB[kind])] and shut and 'strip' not in last and asked and not listed
            good &= check(f"{c['name']} under {kind}, cancelled: a character typed, Return shuts the keyboard and Return again "
                          'leaves, ' + ('the library asked for that character alone, the results never given the wheel'
                                        if search else 'nothing sent'), ok,
                          f"kinds {sorted({f['kb'] for f in entry})}, shut {shut}, left {'strip' not in last}, sent {sent} (want {want})"
                          + (f', the results given the wheel {listed}' if search else ''))
            row.append(f"{kind}/cancel {'ok' if ok else 'FAIL'}")
        grid.append(f"     {c['name']}: " + ', '.join(row))
    print('\n'.join(grid))
    print(f'     kbmatrix: {runs} runs of q2ui in {time.time() - start:.0f} s')
    return good

def stats_default(binary, work):
    """With no --stats the stats file is on tmpfs (/tmp/q2ui-stats.json), never the internal flash: /mnt/data is UBIFS
    mounted sync on a Q2, where a write each second wore it. A stats file a q2ui before left on /mnt/data, and its
    half-written .new, are removed at the start: checked where /mnt/data can be written (a Q2, an emulator), not on a
    host that has none."""
    data, tmp = pathlib.Path('/mnt/data'), pathlib.Path('/tmp/q2ui-stats.json')
    old = [data/'q2ui-stats.json', data/'q2ui-stats.json.new']
    can = os.access(data, os.W_OK)
    for f in old if can else ():
        f.write_text('{}')
    tmp.unlink(missing_ok=True)
    run = Run(binary, work, 50, stats=False)
    try:
        run.ticks(30, 0.05)  # over a second of motion: the once-a-second write too, not only the start's and the rest's
        time.sleep(1.5)
        good = check('with no --stats, q2ui writes its stats to /tmp/q2ui-stats.json (tmpfs), live while the list moves',
                     tmp.exists() and json.loads(tmp.read_text()).get('frames', 0) > 0, f'/tmp/q2ui-stats.json {tmp.exists()}')
        if can:
            left = sorted(p.name for p in data.iterdir() if p.name.startswith('q2ui-stats'))
            good &= check('nothing of the stats under /mnt/data: the file and .new an earlier q2ui left there are removed at the start',
                          not left, str(left))
        else:
            print('skip the stale /mnt/data stats file removal: no writable /mnt/data here')
    finally:
        run.end()
        tmp.unlink(missing_ok=True)
        for f in old if can else ():
            f.unlink(missing_ok=True)
    return good


def live_stats(binary, work):
    """The stats file while the list moves, not only at rest (the coordinator's, 2026-11-28: a device read during a scroll
    saw no update): written at most once a second as the loop runs, whole each time."""
    run = Run(binary, work, 400)
    try:
        run.rest()
        seen = []
        threading = __import__('threading')
        spin = threading.Thread(target=run.ticks, args=(40, 0.07))
        spin.start()
        for _ in range(3):
            time.sleep(1.1)
            seen.append(run.stats()['frames'])
        spin.join()
        good = check('scrolling for 3 s, the stats file moves each second before the list rests', seen[0] < seen[1] < seen[2], seen)
        s = run.rest()
        gaps = s.get('gap_hist_refreshes', {})
        # a host run is paced to the refresh by the clock (fb.c): its wait is most of a frame, its pan a file's ioctl
        good &= check("the frame's pan and its wait for the refresh are timed apart, and a motion's frames counted by "
                      'the refreshes since the one before', 0 <= s.get('pan_us_per_frame', -1) < 1000
                      and s.get('vsync_wait_us_per_frame', 0) > 1000 and gaps.get('r1', 0) > 50
                      and sum(gaps.values()) <= s['frames'], f"pan {s.get('pan_us_per_frame')} wait {s.get('vsync_wait_us_per_frame')} {gaps}")
        return good
    finally:
        run.end()

def lit_folder(work, n):
    """A live run's folder made ahead (Run at=), so the backlight it reads is there from its start, lit."""
    d = folder(work, n)
    (d/'input').mkdir()
    for k in (1, 3):
        os.mkfifo(d/'input'/f'event{k}')
    os.mkfifo(d/'cmdq')
    (d/'backlight/panel').mkdir(parents=True)
    (d/'backlight/panel/bl_power').write_text('0\n')
    (d/'backlight/panel/brightness').write_text('80\n')
    return d


def notice_lines(trace_text):
    return [line.split(' ', 1)[1] for line in trace_text.splitlines() if ' said ' in line or ' notice ' in line]


def notices(binary, work):
    """Q2UI/1 (ui/notice.c, docs/ui-rewrite.md#notices): the protocol's transcripts against a live q2ui, then the
    card and the toast as the owner sees and answers them."""
    good = True
    d = lit_folder(work, 20)
    png(d/'oled_usbtoast_ejected.png', 15, 15, (0, 250, 0))  # the Positive check-circle `toast icon=positive` shows
    pipe = os.pipe()
    os.set_blocking(pipe[0], False)
    r = Run(binary, work, 20, '--ctl', str(pipe[1]), at=d, fds=pipe[1:])
    os.close(pipe[1])
    sock = d/'ui.sock'

    def wakes():
        try:
            return [x for x in os.read(pipe[0], 4096).decode().splitlines() if x == 'wake']
        except BlockingIOError:
            return []
    r.rest()
    blocks = transcripts((ROOT/'docs/ui-rewrite.md').read_text())
    spec = vamp_page('notices')
    if spec:
        blocks += transcripts(spec)
    failed = [f'block {k}: {why}' for k, b in enumerate(blocks) if (why := replay(sock, b))]
    good &= check(f'the conformance transcripts hold against q2ui ({len(blocks)} blocks, the protocol page\'s '
                  f'{"among them" if spec else "not in this repository"})', len(blocks) >= 2 and not failed, '; '.join(failed))
    r.settle(lambda st: not st['toast'] and not st['toasts_waiting'], 30)  # the last of the transcripts' toasts leaving
    # a toast with an icon (`toast icon=NAME TEXT`): a name the set has, its glyph before the words for the glyph
    # toast's time; one it has not, the words alone and no error; a plain text starting "icon" with no "=", the text
    c = Client(sock)
    for line, text, glyph in (('toast icon=positive Pixel%20paired', 'Pixel paired', 1), ('toast icon=sparkle Saved', 'Saved', 0),
                              ('toast iconic', 'iconic', 0)):
        said = c.ask(line)
        st = r.settle(lambda st, text=text: st['toast'] and st['toast_text'] == text, 10)
        good &= check(f'`{line}` is answered ok and shows "{text}" ' + ('with the Positive check-circle' if glyph else 'with no glyph'),
                      said == 'ok' and st['toast_text'] == text and st.get('toast_glyph') == glyph,
                      f"{said!r} {st['toast_text']!r} glyph {st.get('toast_glyph')}")
        r.settle(lambda st: not st['toast'] and not st['toasts_waiting'], 30)
    c.close()
    # a loaded machine, made to happen: q2ui held stopped from the last toast's leaving for longer than rest() looks
    # (the complete run's "page back False" on the card check below, which compared the page under the card with a
    # picture that still had the toast's pill); so the picture is taken once q2ui says it rests (nothing due, the
    # pill's fade done) with no toast up or waiting
    r.proc.send_signal(signal.SIGSTOP)
    threading.Timer(2.2, r.proc.send_signal, (signal.SIGCONT,)).start()
    r.settle(lambda st: st['resting'] == 1 and not st['toast'] and not st['toasts_waiting'], 30)
    wakes()
    before = r.picture()
    a = Client(sock)
    said = a.ask('ask q-1 Receive%20files? Pixel%208%20sends%203%20files Accept Decline')
    r.rest()
    st, card = r.stats(), r.picture()
    scrim = shot.pixel(before, 30, 93), shot.pixel(card, 30, 93)
    halved = all(abs(b // 2 - c) <= 2 for b, c in zip(*scrim))
    good &= check('an ask is answered ok and its card comes up: the page under black at half, the card, the first choice lit',
                  said == 'ok' and st['card'] == 'q-1' and halved and shot.pixel(card, 46, 168) == (0x1c, 0x1c, 0x1e) and
                  shot.pixel(card, 55, 196) == ACCENT and shot.pixel(card, 55, 228) == (0x1c, 0x1c, 0x1e),
                  f"said {said!r}, card {st['card']!r}, platter {scrim}, card {shot.pixel(card, 46, 168)}, "
                  f"first {shot.pixel(card, 55, 196)}, second {shot.pixel(card, 55, 228)}")
    good &= check('a question asked with the screen lit sends no wake', wakes() == [])
    r.ticks(1)
    r.rest()
    moved = shot.pixel(r.picture(), 55, 228) == ACCENT and shot.pixel(r.picture(), 55, 196) == (0x1c, 0x1c, 0x1e)
    r.key(KEY_CENTRE)
    got = a.line()
    # a loaded machine, made to happen: q2ui held stopped past the second and a half a fixed wait gave the card's fade
    # (vd51's "page back False"); the picture is taken once q2ui says it rests with the card gone
    r.proc.send_signal(signal.SIGSTOP)
    time.sleep(1.6)
    r.proc.send_signal(signal.SIGCONT)
    r.settle(lambda st: st['resting'] == 1 and st['card_drawn'] == 0)
    after = r.picture()
    same = all(shot.pixel(before, x, y) == shot.pixel(after, x, y) for y in range(BAR_H, 320, 7) for x in range(0, 375, 7))
    if not same:  # an intermittent in a complete run (vd51): what differed, and what q2ui did meanwhile
        print([(x, y, shot.pixel(before, x, y), shot.pixel(after, x, y)) for y in range(BAR_H, 320, 7) for x in range(0, 375, 7)
               if shot.pixel(before, x, y) != shot.pixel(after, x, y)][:20])
        st = r.stats()
        print({k: st.get(k) for k in ('page', 'top', 'frames', 'card', 'toast', 'toasts_waiting')}, st.get('input_log'))
    good &= check('the wheel moves the bar to the second choice and Centre answers it, from 1; the card goes and the page is '
                  'as it was, its list not moved', moved and got == 'answer q-1 2' and r.stats()['card'] == '' and same,
                  f'moved {moved}, said {got!r}, page back {same}')
    a.ask('ask q-2 Title Body Yes No')
    r.rest()
    r.key(KEY_RETURN)
    got = a.line()
    r.rest()
    good &= check('Return dismisses the card: answer 0, and Return does not end q2ui under it', got == 'answer q-2 0' and r.proc.poll() is None,
                  f'{got!r}, exit {r.proc.poll()}')
    a.ask('ask q-3 Title Body Yes No')
    r.rest()
    asking = r.picture()
    r.hold(KEY_RETURN)
    r.rest()
    held = r.picture()
    got = a.line(timeout=0.5)
    if got is None:
        r.key(KEY_RETURN)
        got = a.line()
    r.rest()
    under = all(shot.pixel(asking, x, y) == shot.pixel(held, x, y) for y in range(0, 320, 5) for x in range(0, 40, 3))
    good &= check('a held Return opens no Control Center while the card asks: the page under the scrim stays', under and
                  got == 'answer q-3 0', f'page under kept {under}, said {got!r}')
    # one card at a time, each answer to its own connection; a connection that ends takes its question
    b = Client(sock)
    first, second = a.ask('ask a-1 First Body One'), b.ask('ask b-1 Second Body Two')
    r.rest()
    on1 = r.stats()['card']
    r.key(KEY_CENTRE)
    got_a, got_b = a.line(), b.line(timeout=0.5)
    r.rest()
    on2 = r.stats()['card']
    good &= check('two questions are one card at a time in the order asked, and each answer reaches only its asker',
                  (first, second, on1, got_a, got_b, on2) == ('ok', 'ok', 'a-1', 'answer a-1 1', None, 'b-1'),
                  str((first, second, on1, got_a, got_b, on2)))
    b.close()
    time.sleep(0.3)
    r.rest()
    good &= check('a connection that ends takes its question off the card', r.stats()['card'] == '', r.stats()['card'])
    # the answers that refuse
    asked = [a.ask(f'ask w-{k} T B Yes') for k in range(5)]
    withdrawn = [(a.ask(f'withdraw w-{k}'), a.line()) for k in range(4)]
    good &= check('four questions wait at most: the fifth is err busy; each withdrawn is ok, then answer gone',
                  asked == ['ok'] * 4 + ['err busy'] and withdrawn == [('ok', f'answer w-{k} gone') for k in range(4)],
                  f'{asked} {withdrawn}')
    refused = [a.ask('ask x-1 ' + 'T' * 41 + ' B Yes'), a.ask('ask x-1 T ' + 'B' * 161 + ' Yes'), a.ask('ask x-1 T B ' + 'Y' * 17),
               a.ask('ask x-1 T B A B C D'), a.ask('ask Bad_id T B Yes'), a.ask('ask x-1 T%2 B Yes'), a.ask('toast')]
    fits = a.ask('ask x-2 ' + 'T' * 40 + ' ' + 'B' * 160 + ' ' + 'Y' * 16)
    a.ask('withdraw x-2'), a.line()
    good &= check('a title over 40 bytes, a body over 160, a choice over 16 are err text; five choices err ask; a bad id err id; '
                  'a broken % err text; and the limits themselves fit',
                  refused == ['err text', 'err text', 'err text', 'err ask', 'err id', 'err text', 'err toast'] and fits == 'ok',
                  f'{refused} {fits}')
    c = Client(sock, hello=False)
    c.say('x' * 600)
    long_line = c.line()
    c.say('Q2UI/1')
    hello_after = c.line()
    c.close()
    good &= check('a line over 512 bytes is err line and read past; the next line is taken', long_line == 'err line' and hello_after == 'Q2UI/1 ok',
                  f'{long_line!r} {hello_after!r}')
    # the screen
    light = d/'backlight/panel/bl_power'
    light.write_text('4\n')
    time.sleep(0.2)
    a.ask('toast Dark')
    time.sleep(0.5)
    toast_woke = wakes()
    a.ask('ask s-1 T B Yes')
    time.sleep(1.5)
    ask_woke = wakes()
    held_dark = r.stats()['card'] == 's-1'
    light.write_text('0\n')
    time.sleep(1.5)
    light.write_text('4\n')
    got = a.line(timeout=3)
    good &= check('a question asked with the screen dark lights it (wake down demo\'s pipe) and a toast does not; it waits while '
                  'dark until seen lit, then the screen going off answers 0',
                  toast_woke == [] and ask_woke == ['wake'] and held_dark and got == 'answer s-1 0',
                  f'toast {toast_woke}, ask {ask_woke}, held while dark {held_dark}, then {got!r}')
    light.write_text('0\n')
    time.sleep(3)
    # who asks: an app by its package's name, the system's uids as Vamp
    uid = os.getuid()
    names = []
    for apps in ('', f'radio {uid} notices,ask\n', f'radio {uid} -\n'):
        (d/'apps').write_text(apps)
        (d/'.radio').mkdir(exist_ok=True)
        (d/'.radio/q2app').write_text('name=Radio\napi=1\n')
        e = Client(sock)
        e.ask('ask n-1 T B Yes')
        time.sleep(0.4)
        names.append(r.stats()['card_from'])
        e.close()
        time.sleep(0.4)
    system = 'Vamp' if uid < 10000 else 'Unknown app'
    good &= check('the card names who asks: the app its uid is the package user of, by its q2app name=; else the system',
                  names == [system, 'Radio', system], str(names))
    # watch: the page in front, now and as it changes
    w = Client(sock)
    w.say('watch')
    now = w.line(), w.line()
    r.key(KEY_RETURN)  # Songs is the first page here: its Return ends q2ui, so the change is watched on its way out
    later = w.line()
    good &= check('watch: ok, the page in front at once, and the connection ends with q2ui', now == ('ok', 'front songs') and later == '',
                  f'{now} {later!r}')
    r.proc.wait(timeout=5)
    good &= check('q2ui ending takes its socket with it', not sock.exists())
    os.close(r.queue)
    os.close(pipe[0])

    # a watched page change, Home to the Library
    d2 = lit_folder(work, 20)
    r = Run(binary, work, 20, '--page', 'home', at=d2)
    r.rest()
    w = Client(d2/'ui.sock')
    w.say('watch')
    first = w.line(), w.line()
    r.key(KEY_CENTRE)
    r.rest()
    nxt = w.line()
    good &= check('watch tells the page in front as it changes, by its route name', first == ('ok', 'front home') and nxt == 'front library',
                  f'{first} {nxt!r}')
    r.proc.terminate()
    r.proc.wait(timeout=5)
    os.close(r.queue)

    # on the program's own clock: the toast's time and queue, the timeout, a press begun before the card
    trace_lines = []
    for lines in (['notice toast One', 'notice toast Two', 'run 2400', 'run 400', 'run 2300', 'run 500'],
                  ['notice ask t-1 T B Yes', 'run 59000', 'run 2000'],
                  ['notice ask p-1 T B Yes', 'notice toast Later', 'run 500', 'key return', 'run 600'],
                  ['down centre', 'notice ask d-1 T B Yes', 'run 300', 'up centre', 'run 300', 'key return', 'run 300']):
        dd = folder(work, 20)
        text = '\n'.join(lines) + '\n'
        (dd/'script').write_text(text)
        subprocess.run(base_args(binary, dd) + ['--script', dd/'script', '--trace', dd/'trace', '--clock', '12:00'], timeout=120)
        trace_lines.append((dd/'trace').read_text())
    tl = trace_lines[0].splitlines()

    shown = [(int(x.split()[0][2:]) - 1016667, x.split(' toast=')[1]) for x in tl if ' notice ' in x]

    def toast_at(ms):
        rows = [v for t, v in shown if t <= ms * 1000]
        return rows[-1] if rows else '-'
    gone = shown[-1][0] / 1000 if shown else 0
    good &= check('a toast lasts 2.5 s and the next waits behind it, shown as the first has gone (150 ms): both gone by 5.3 s',
                  toast_at(2450) == 'on waiting=1' and toast_at(2550) == 'leaving waiting=1' and toast_at(2700) == 'on waiting=0' and
                  toast_at(5100) == 'on waiting=0' and 5250 <= gone <= 5300,
                  f'{toast_at(2450)} | {toast_at(2550)} | {toast_at(2700)} | {toast_at(5100)} | last at {gone} ms')
    t2 = notice_lines(trace_lines[1])
    good &= check('an unanswered question answers 0 after 60 s, not before',
                  [x for x in t2 if 'answer' in x] == ['said answer t-1 0'] and
                  int(next(x for x in trace_lines[1].splitlines() if 'answer' in x).split()[0][2:]) >= 1000000 + 60000000,
                  str([x for x in trace_lines[1].splitlines() if 'said' in x]))
    t3 = trace_lines[2].splitlines()
    waited = all('toast=-' in x for x in t3 if ' card=p-1 ' in x and 'level=1.000' in x)
    shown_after = any('toast=on' in x and ' card=- ' in x for x in t3)
    good &= check('a toast sent while a question is on the card waits for the card to go', waited and shown_after,
                  f'waited {waited}, shown after {shown_after}')
    t4 = [x for x in notice_lines(trace_lines[3]) if 'answer' in x]
    good &= check('the release of a Centre pressed before the card came answers nothing; Return then answers 0',
                  t4 == ['said answer d-1 0'], str(t4))
    return good


def living(binary, work):
    """The living row (ui/list.c live, ui/cells.c): cells drift in the selected row's Arterial platter while the list
    is lit, only ever darker than the platter; they come to rest after 20 s with nothing pressed and start again on a
    tick; under Reduce Motion they are shown still; Blue's platter has none."""
    good = True
    def bar_k(p):  # the row the platter is on: the most platter-red pixels on its middle line
        counts = [sum(1 for x in range(30, 345) if p.platter(x, BAR_H + k * ROW_H + 16)) for k in range(ROWS)]
        return counts.index(max(counts))
    def cells(p, k):  # the platter's pixels at the right of the row (no text there), and those a cell darkens
        px = [p.at(x, y) for y in range(BAR_H + k * ROW_H + 4, BAR_H + (k + 1) * ROW_H - 4) for x in range(250, 330)]
        return px, [c for c in px if c != ACCENT]
    on = ('--living', '1')
    trace, pics, _ = script(binary, work, 300, ['rest', 'shot @a.ppm', 'run 500', 'shot @b.ppm', 'run 21500', 'shot @c.ppm',
                                                'run 1000', 'shot @d.ppm', 'tick 1', 'tick -1', 'run 500', 'shot @e.ppm'], *on)
    k = bar_k(pics['a'])
    a, dark_a = cells(pics['a'], k)
    b, _ = cells(pics['b'], k)
    _, plain, _ = script(binary, work, 303, ['rest', 'shot @a.ppm'])  # the same frame with no cells
    good &= check('cells darken part of the platter at rest', 30 <= len(dark_a) < len(a) // 2, f'{len(dark_a)} of {len(a)}')
    y0, y1 = BAR_H + k * ROW_H, BAR_H + (k + 1) * ROW_H
    lighter = [(x, y) for y in range(y0, y1) for x in range(W) if any(c > p for c, p in zip(pics['a'].at(x, y), plain['a'].at(x, y)))]
    good &= check('no pixel of the row is lighter than without them, in any channel (white text keeps its contrast)', not lighter,
                  f"{lighter[:3]} {[(pics['a'].at(*q), plain['a'].at(*q)) for q in lighter[:3]]}")
    good &= check('they drift: half a second later the platter differs', a != b)
    shown = [t['shown'] for t in trace]
    good &= check('the list at rest still shows frames while they drift, and none once they rest after 20 s',
                  sum(shown[40:70]) >= 25 and pics['c'].rgb == pics['d'].rgb and not any(shown[-95:-35]), f'{sum(shown[40:70])} {sum(shown[-95:-35])}')
    good &= check('a tick starts them again', pics['e'].rgb != pics['d'].rgb and any(shown[-25:]))
    trace, pics, _ = script(binary, work, 301, ['rest', 'shot @a.ppm', 'run 1000', 'shot @b.ppm'], *on, '--reduce-motion')
    k = bar_k(pics['a'])
    good &= check('Reduce Motion shows them still', len(cells(pics['a'], k)[1]) >= 30 and pics['a'].rgb == pics['b'].rgb
                  and not any(t['shown'] for t in trace[-55:]))
    ini = pathlib.Path(tempfile.mkdtemp(dir=work))/'config.ini'
    ini.write_text('[IPOD]\nOLED_ACCENT=10\n')
    trace, pics, _ = script(binary, work, 302, ['rest', 'shot @a.ppm', 'run 1000', 'shot @b.ppm'], *on, '--config', ini)
    rows = [[pics['a'].at(x, y) for y in range(BAR_H + k * ROW_H + 4, BAR_H + (k + 1) * ROW_H - 4) for x in range(30, 345)] for k in range(ROWS)]
    # a cell would show as a darker Blue (text over the platter is lighter)
    k = max(range(ROWS), key=lambda k: rows[k].count(BLUE))  # the platter's row (the Shuffle row's words are Blue too)
    darker = [(x, y, pics['a'].at(x, y)) for y in range(BAR_H + k * ROW_H + 4, BAR_H + (k + 1) * ROW_H - 4) for x in range(30, 345)
              if (lambda c: c[2] - c[0] > 100 and c[2] < BLUE[2] - 4)(pics['a'].at(x, y))]
    good &= check("Blue's platter has no cells and draws nothing at rest", rows[k].count(BLUE) > len(rows[k]) // 2 and not darker
                  and pics['a'].rgb == pics['b'].rgb and not any(t['shown'] for t in trace[-55:]),
                  f"{darker[:3]} {pics['a'].rgb == pics['b'].rgb} {sum(t['shown'] for t in trace[-55:])}")
    # live, on the clock: the cells keep q2ui drawing while the screen is lit, and it draws nothing once it is dark.
    # q2ui writes its stats once a second, so two reads a second apart can hold one write (no frames between them) on a
    # loaded machine, and one held back for a second has drawn none in it: the rate is read from the frame log's own
    # times (the frames drawn back to back, under 100 ms apart, over the seconds they took), and a dark screen is
    # waited for until q2ui says it rests
    run = Run(binary, work, 400, *on, '--frame-log', '240', at=lit_folder(work, 400))
    try:
        def drawn(st):  # (frames, seconds) of the log's frames that came right after the one before
            dt = [d for d in st.get('frame_log_dt_us', []) if 0 < d <= 100000]
            return len(dt), sum(dt) / 1e6
        st = run.settle(lambda s: drawn(s)[1] >= 1.0, deadline=20)
        frames, secs = drawn(st)
        (run.dir/'backlight/panel/bl_power').write_text('1\n')
        st = run.settle(lambda s: s['resting'] == 1, deadline=10)
        f2 = st['frames']
        time.sleep(1.2)
        f3 = run.stats()['frames']
        good &= check('the living row draws about 60 frames a second lit, and none in the dark',
                      secs >= 1.0 and frames >= 40 * secs and st['resting'] == 1 and f3 == f2,
                      f'{frames} frames in {secs:.2f} s lit, resting {st["resting"]} and {f3 - f2} in a dark second after')
    finally:
        run.proc.kill(), run.proc.wait(timeout=5), os.close(run.queue)
    return good


# Project Nayuki's QR Code generator 1.8.0 (MIT), the reference ui/qr.c's modules are held to: its C library, from
# the v1.8.0 tag's commit
QRCODEGEN = 'https://raw.githubusercontent.com/nayuki/QR-Code-generator/720f62bddb7226106071d4728c292cb1df519ceb/c/'
QRCODEGEN_FILES = {'qrcodegen.c': '300eff07ee25baaa7578f20284411638154716379437391e7e689c0e6ce81403',
                   'qrcodegen.h': 'e82df4bff37d18b5863b9e7486fe6bda1b6cda8c3b9ecebfec473907265cb589'}
QR_REFERENCE = r"""#include <stdio.h>
#include <string.h>
#include "qrcodegen.h"
int main(int argc, char **argv) {
    static uint8_t data[qrcodegen_BUFFER_LEN_MAX], qr[qrcodegen_BUFFER_LEN_MAX];
    size_t n = strlen(argv[1]);
    memcpy(data, argv[1], n);
    if (argc < 2 || !qrcodegen_encodeBinary(data, n, qr, qrcodegen_Ecc_MEDIUM, 1, 10, qrcodegen_Mask_AUTO, 0)) return 1;
    int s = qrcodegen_getSize(qr);
    for (int y = 0; y < s; ++y, putchar('\n'))
        for (int x = 0; x < s; ++x) putchar('0' + qrcodegen_getModule(qr, x, y));
    return 0;
}
"""


def qr_codes(engine, work):
    """ui/qr.c's QR code of a text is the reference encoder's, module for module (byte mode, level M, versions 1 to
    10, the mask of least penalty): a short text, the hotspot's Wi-Fi form with its escapes, one long enough for a
    version's own bits (7 on), the most version 10 holds; and one byte more is refused."""
    import thirdparty
    src = {n: thirdparty.fetch(QRCODEGEN + n, d, f'qrcodegen-1.8.0/{n}') for n, d in QRCODEGEN_FILES.items()}
    d = pathlib.Path(tempfile.mkdtemp(dir=work))
    (d/'ref.c').write_text(QR_REFERENCE)
    subprocess.run(['cc', '-std=c99', '-O1', '-I', src['qrcodegen.h'].parent, d/'ref.c', src['qrcodegen.c'], '-o', d/'ref'],
                   check=True, timeout=120)
    texts = ['Q2', r'WIFI:T:WPA;S:Vamp Guest\;1;P:pass\:word\\x;;', 'WIFI:T:WPA;S:' + 'n' * 32 + ';P:' + 'p' * 63 + ';;',
             'x' * 213]
    ok = True
    for t in texts:
        mine = subprocess.run([str(engine), '--qr', t], capture_output=True, text=True, timeout=10)
        ref = subprocess.run([str(d/'ref'), t], capture_output=True, text=True, timeout=10)
        same = mine.returncode == 0 and ref.returncode == 0 and mine.stdout == ref.stdout
        side = len(ref.stdout.split())
        print(f'{"ok  " if same else "FAIL"} a QR code of {len(t)} bytes is the reference encoder\'s, {side} modules a side')
        ok &= same
    long = subprocess.run([str(engine), '--qr', 'x' * 214], capture_output=True, text=True, timeout=10)
    refused = long.returncode != 0 and not long.stdout
    print(f'{"ok  " if refused else "FAIL"} 214 bytes, more than version 10 holds, make no QR code')
    return ok and refused


KEY_PLAY, KEY_NEXT, KEY_PREV = 108, 163, 165  # ui/q2ui.h KEY_UI_*: md-gpio-keys' Play/Pause, Next, Previous
SIDE_CAPS = PLAY_CAPS + ' scan'  # Q2PLAY/1's caps with its scan (docs/platform/playback.md on feat/vamp-os-base)
SIDE_VERBS = ('toggle', 'next', 'previous', 'scan')


def side_run(binary, work, lines, *options, state=1, clicks=False, extra=None, source=''):
    """A script over Vamp OS's Q2PLAY/1 stand-in (with --api demo it is there and must hear nothing) with what plays
    in `state` (1 playing, 2 paused, 0 nothing): the transport verbs it heard, the lines down demo's queue, the side
    keys' trace ((ms, "down KEY" or "sent VERB") at q2ui's own clock, ui/sidekeys.c side_said), the top page and,
    with clicks, the key clicks down the settings pipe. extra(d), given, starts other services and returns them; source,
    given, is the now line's source= (a stream's URL, pcm for the tuner)."""
    held = {}

    def start(d):
        (d/'vamp').mkdir()
        held['extra'] = extra(d) if extra else []
        held['svc'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [SIDE_CAPS], 'now': [PLAY_NOW.replace('state=1', f'state={state}') + (f' source={source}' if source else '')],
                                                                'rating 0': ['rating id=2 stars=3 liked=1']})
    out = script(binary, work, 40, ['api', 'rest'] + lines + ['api', 'rest'], '--api-dir', '@vamp', *options, queue=True,
                 ctl=clicks, clicks=True, now=PLAY_FILE.replace('state=1', f'state={state}'), before=start)
    stats, (fifo, _, d) = out[2], out[3]
    svc = held['svc']
    verbs = [x for x in svc.lines if x.split(' ')[0] in SIDE_VERBS]
    for x in [svc] + held['extra']:
        x.close()
    side = [(int(x.split()[0][2:]) / 1000, x.split(' side ', 1)[1]) for x in (d/'trace').read_text().splitlines() if ' side ' in x]
    return verbs, [f.split(' ', 1)[1] for f in fifo], side, stats.get('top'), (out[4] if clicks else [])


def side_keys(binary, work):
    """Play/Pause, Previous and Next on Vamp OS (ui/sidekeys.c, the payload's patch/seek.c and stock's skips): a press
    sends one verb at its release, a hold of the skips past 500 ms (SEEK_HOLD_MS) scans with `scan 1|-1` again within
    2 s while held and `scan 0` at the release, the other button meanwhile dropped; a page that keeps the keys keeps
    them; and with --api demo (today's Vamp, where demo's gate keeps these keys) q2ui sends nothing anywhere."""
    good = True
    taps = ['key next', 'api', 'key prev', 'api', 'key play', 'api']
    verbs, fifo, side, _, clicks = side_run(binary, work, taps, clicks=True)
    good &= check('On Vamp OS a press of Next, Previous and Play/Pause sends Q2PLAY/1 next, previous and toggle, one each, '
                  'nothing down demo\'s queue, and each clicks once', verbs == ['next', 'previous', 'toggle'] and fifo == []
                  and clicks == ['click 1'] * 3, f'{verbs} {fifo} {clicks}')
    verbs, fifo, side, _, clicks = side_run(binary, work, taps + ['down next', 'run 600', 'hold next', 'run 400', 'let next'],
                                            '--api', 'demo', clicks=True)
    good &= check('With --api demo (demo running) the same presses and a hold send nothing: no Q2PLAY/1 word, nothing down '
                  'the queue, no click (demo clicks its own keys)', verbs == [] and fifo == [] and side == [] and clicks == [],
                  f'{verbs} {fifo} {side} {clicks}')
    for key, word in (('next', 'scan 1'), ('prev', 'scan -1')):
        hold = [f'down {key}', 'run 600', f'hold {key}', 'run 2600', f'let {key}']
        verbs, fifo, side, _, _ = side_run(binary, work, hold)
        down = [t for t, w in side if w.startswith('down ')]
        scans = [t for t, w in side if w == f'sent {word}']
        gaps = [b - a for a, b in zip(scans, scans[1:])]
        good &= check(f'{key} held 3.2 s scans: {word} {SIDE_HOLD_FROM}-{SIDE_HOLD_FROM + 17} ms after the press (q2ui\'s clock), '
                      'again under 2 s apart while held, and scan 0 once at the release; no skip',
                      len(down) == 1 and scans and SIDE_HOLD_FROM <= scans[0] - down[0] < SIDE_HOLD_FROM + 17 and gaps and
                      all(g < 2000 for g in gaps) and verbs == [word] * len(scans) + ['scan 0'] and fifo == [],
                      f'{verbs} {fifo} down {down} scans {scans}')
    verbs, _, _, _, _ = side_run(binary, work, ['down next', 'run 480', 'up next'])
    good &= check('Next let go 480 ms after its press skips and scans nothing', verbs == ['next'], verbs)
    verbs, _, _, _, _ = side_run(binary, work, ['down next', 'run 600', 'hold next', 'run 400', 'let next'], state=2)
    good &= check('Paused, a held Next scans (the song stays paused: the service\'s)', verbs == ['scan 1', 'scan 0'], verbs)
    verbs, _, _, _, _ = side_run(binary, work, ['down next', 'run 600', 'hold next', 'run 400', 'let next'], state=0)
    good &= check('With nothing loaded a held Next is no scan: its release skips', verbs == ['next'], verbs)
    for source in ('http%3A%2F%2Fradio.example%2Fs', 'pcm'):
        verbs, _, _, _, _ = side_run(binary, work, ['down next', 'run 600', 'hold next', 'run 400', 'let next'], source=source)
        good &= check(f'With now naming a source ({source.split("%")[0]}) a held Next is no scan: its release skips', verbs == ['next'], verbs)
    verbs, _, _, _, _ = side_run(binary, work, ['down next', 'run 100', 'key prev', 'run 200', 'up next',
                                                'down prev', 'run 700', 'key next', 'run 200', 'hold prev', 'let prev'])
    good &= check('The other button pressed while one is down is dropped whole, before the hold and during a scan',
                  verbs == ['next', 'scan -1', 'scan 0'], verbs)
    verbs, _, _, _, _ = side_run(binary, work, ['down play', 'run 600', 'hold play', 'run 300', 'let play'], '--page', 'home')
    good &= check('Play/Pause held on Home toggles once, at its release', verbs == ['toggle'], verbs)
    # the payload's Play/Pause held on a song's row opens its hold menu at KEY_HOLD_MS (patch/nav/hold_menu.c
    # ringnav_keylong, qm_hold) and the release plays nothing; on Songs' Shuffle row, no song's, it toggles
    hold_play = ['down play', 'run 760', 'hold play', 'run 100', 'let play', 'rest']
    verbs, _, side, top, _ = side_run(binary, work, ['tick 1', 'rest'] + hold_play, '--page', 'songs')
    menu_at = [t for t, w in side if w == 'hold menu']
    down = [t for t, w in side if w == 'down play']
    good &= check("Play/Pause held on a song's row opens its hold menu 700-717 ms after the press (q2ui's clock), "
                  'its release toggling nothing', top == 'menu' and verbs == [] and menu_at and down and
                  700 <= menu_at[0] - down[0] < 717, f'{top} {verbs} {side}')
    verbs, _, _, top, _ = side_run(binary, work, ['down play', 'run 400', 'up play', 'rest'], '--page', 'songs')
    good &= check("let go before 700 ms on a song's row it toggles", verbs == ['toggle'] and top != 'menu', f'{top} {verbs}')
    verbs, _, _, top, _ = side_run(binary, work, ['tick -5', 'rest'] + hold_play, '--page', 'songs')
    good &= check("held on Songs' Shuffle row (no song's) it toggles at the release", verbs == ['toggle'] and top != 'menu',
                  f'{top} {verbs}')
    gs = []

    def guest(d):  # Guest Play's Name opens the strip (strip_entry's services)
        gs[:] = [Service(d/'vamp/guest.sock', 'Q2GUEST/1', {'caps': [GUEST_CAPS], 'status': [GUEST_IDLE], 'watch': ['ok'],
                                                            'trusted': [SAM, 'ok'], 'name': ['err name']}),
                Service(d/'vamp/bt.sock', 'Q2BT/1', {'caps': [BT_CAPS], 'status': ['status power=1 state=on device= name= kind= '
                                                                                   'codec= battery=-1 output=dac']})]
        return gs
    verbs, fifo, _, top, _ = side_run(binary, work, TO_NAME + ['key next', 'key prev', 'down prev', 'run 900', 'up prev', 'key play', 'api'],
                                      '--page', 'home', extra=guest)
    names = [x for x in gs[0].lines if x.startswith('name ')]
    good &= check('On the letter strip, which keeps the three keys, none sends a transport verb: Play/Pause submits the name',
                  verbs == [] and fifo == [] and len(names) == 1, f'{top} {verbs} {fifo} {names}')
    verbs, fifo, _, top, _ = side_run(binary, work, ['down centre', 'hold centre', 'rest'] + taps, '--page', 'home')
    good &= check('In Edit Home Play/Pause is the editor\'s; Next and Previous still skip', top == 'edit' and
                  verbs == ['next', 'previous'], f'{top} {verbs}')
    return good


SIDE_HOLD_FROM = 500  # ui/sidekeys.c SIDE_HOLD_MS, patch/seek.c SEEK_HOLD_MS


def side_keys_dark(binary, work):
    """The side keys with Q2SYS/1 saying the screen is off (docs/internals.md#wake, the payload's wake_key and
    keylock_holds): under Wake: Any Button a press lights the screen (one `screen on`) and acts, a hold scanning; under
    Double Press it acts and asks nothing, and Return does nothing; Buttons Lock on drops it whole and shows its card
    (lock_card_dark)."""
    good = True
    d = folder(work, 40)
    (d/'input').mkdir()
    for k in (0, 1, 2, 3):
        os.mkfifo(d/'input'/f'event{k}')
    os.mkfifo(d/'cmdq')
    (d/'vamp').mkdir()
    (d/'now').write_text(PLAY_FILE)
    sys_svc = Service(d/'vamp/sys.sock', 'Q2SYS/1', {'caps': [SYS_CAPS + ' hold'], 'battery': [SYS_BATTERY], 'jack': ['jack po=0 bal=0'],
                                                       'screen': ['screen off']})  # `screen on` answered ok: it stays dark
    play = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [SIDE_CAPS], 'now': [PLAY_NOW], 'rating 0': ['rating id=2 stars=3 liked=1']})
    r = Run(binary, work, 40, '--api-dir', d/'vamp', '--api', 'auto', at=d)

    def heard(since, want=None, wait=4.0):
        """The transport verbs and screen ons since the counts `since`, once want(verbs) holds (or wait runs out), and
        half a second more for a second send to show."""
        end = time.time() + wait
        def now():
            return ([x for x in play.lines if x.split(' ')[0] in SIDE_VERBS][since[0]:],
                    [x for x in sys_svc.lines if x == 'screen on'][since[1]:])
        while want and not want(now()[0]) and time.time() < end:
            time.sleep(0.05)
        time.sleep(0.5)
        return now()

    def counts():
        return (len([x for x in play.lines if x.split(' ')[0] in SIDE_VERBS]), len([x for x in sys_svc.lines if x == 'screen on']))
    try:
        r.rest()
        at = counts()
        r.key(KEY_NEXT)
        verbs, ons = heard(at, lambda v: v)
        good &= check('Dark, Wake: Any Button: Next lights the screen (screen on once) and skips (next once)',
                      verbs == ['next'] and ons == ['screen on'], f'{verbs} {ons}')
        at = counts()
        r.hold(KEY_NEXT, 1.3)
        verbs, ons = heard(at, lambda v: 'scan 0' in v)
        good &= check('Dark, Any Button: Next held 1.3 s lights the screen and scans: scan 1 then scan 0, no skip',
                      verbs[:1] == ['scan 1'] and verbs[-1:] == ['scan 0'] and set(verbs) == {'scan 1', 'scan 0'} and ons == ['screen on'],
                      f'{verbs} {ons}')
        (d/'config.ini').write_text('[IPOD]\nLIGHT=0\n[Q2POD]\nWAKEDOUBLE=1\n')
        at = counts()
        r.key(KEY_PREV)
        r.key(KEY_PLAY)
        verbs, ons = heard(at, lambda v: len(v) >= 2)
        good &= check('Dark, Wake: Double Press: Previous and Play/Pause act and ask for no screen on',
                      verbs == ['previous', 'toggle'] and ons == [], f'{verbs} {ons}')
        at = counts()
        r.key(KEY_RETURN)
        verbs, ons = heard(at, wait=0.5)
        # the payload's wake_gate (patch/nav/input.c) drops a dark Return under Double Press: it never wakes
        good &= check('Dark, Wake: Double Press: Return does nothing and asks for no screen on',
                      verbs == [] and ons == [], f'{verbs} {ons}')
        (d/'config.ini').write_text('[IPOD]\nLIGHT=0\n[SYSSET]\nLOCKFLAG=1\nLOCKMODE=2\n')
        good &= lock_card_dark(r, d, play, sys_svc)
    finally:
        r.proc.kill(), r.proc.wait(timeout=5), os.close(r.queue), sys_svc.close(), play.close()
    return good


LOCK_CARD = (95, 92, 185, 140)  # patch/keylock.c CARD_X, CARD_Y, CARD_W, CARD_H; ui/lockcard.c
LOCK_GLYPH = (0x12, 0x34, 0x56)  # the card's padlock, made up here as one colour (tools/art.py keylock_card_d)
LOCK_MS = 1500  # patch/keylock.c KEYLOCK_CARD_MS
LOCK_KEEP = 115  # what KEYLOCK_DIM (0x8c black over it) leaves of the page, of 255


def lock_card_dark(r, d, play, sys_svc):
    """Buttons Lock's card on Vamp OS (ui/lockcard.c, the payload's patch/keylock.c), in side_keys_dark's run with the
    lock on and the screen dark, Q2SYS/1's stand-in now telling `screen on` and `screen off` as q2sysd's set_screen
    does: a dark Return does nothing; a dark Next asks `screen on` and shows the card over the page dimmed, acting
    not; the card's 1.5 s (q2ui's own clock, its stats) ends in `screen off`; a locked key on it starts the 1.5 s
    again; a touch and the wheel on it go nowhere; Centre on it is the wake, the card gone and the screen left lit."""
    good = True
    png(d/'oled_keylock_card_d.png', 56, 56, LOCK_GLYPH)
    sys_svc.answers['screen on'] = ['screen on', 'ok']  # q2sysd's set_screen tells its watchers, then answers
    sys_svc.answers['screen off'] = ['screen off', 'ok']
    acts = ('play',) + SIDE_VERBS

    def said():
        return ([x for x in play.lines if x.split(' ')[0] in acts], [x for x in sys_svc.lines if x in ('screen on', 'screen off')])

    def drops():
        return sys_svc.lines.count('hold drop')

    def since(at):
        v, s = said()
        return v[len(at[0]):], s[len(at[1]):]

    ons = sys_svc.lines.count('screen on')  # the ones before the card's: each show asks one more

    def lock(n_shows=None, n_ends=None, n_wakes=None):
        """The stats once the card has shown, ended or been woken that often and the stand-in has heard the `screen on`
        of each show and the `screen off` of each end: q2ui counts a word as it sends it, the stand-in's thread
        records it when it next runs, which a loaded host can put well after the stats say so."""
        return r.settle(lambda s: (n_shows is None or (s.get('lock_shows', 0) >= n_shows and
                                                       sys_svc.lines.count('screen on') >= ons + n_shows)) and
                        (n_ends is None or (s.get('lock_ends', 0) >= n_ends and sys_svc.lines.count('screen off') >= n_ends)) and
                        (n_wakes is None or s.get('lock_wakes', 0) >= n_wakes), deadline=6.0)

    def timed(st):
        return st.get('lock_ended_ms', 0) - st.get('lock_armed_ms', 0)

    at = said()
    r.key(KEY_RETURN)
    time.sleep(0.6)
    verbs, screen = since(at)
    st = r.stats()
    # the payload's wake_gate drops a dark Return before keylock_gate, which never shows the card for it
    good &= check('Dark, Buttons Lock on: Return does nothing: no screen on, no card', verbs == [] and screen == [] and
                  st.get('lock_shows', 0) == 0, f'{verbs} {screen} shows {st.get("lock_shows")}')

    before = r.picture()
    at = said()
    r.key(KEY_NEXT)
    st = lock(n_shows=1)
    pic = r.picture()
    verbs, screen = since(at)
    good &= check('Dark, Buttons Lock on: Next asks Q2SYS/1 for screen on once and shows the card, skipping nothing',
                  st.get('lock_card') == 1 and st.get('lock_shows') == 1 and verbs == [] and screen == ['screen on'],
                  f'card {st.get("lock_card")} shows {st.get("lock_shows")} {verbs} {screen}')
    x0, y0, w, h = LOCK_CARD

    def near(got, want, tol):
        return all(abs(a - b) <= tol for a, b in zip(got, want))
    fill = shot.pixel(pic, x0 + 5, y0 + 70)
    glyph = [y for y in range(y0, y0 + h) if near(shot.pixel(pic, x0 + w // 2, y), LOCK_GLYPH, 2)]  # its column's rows
    title = sum(1 for x in range(x0, x0 + w) for y in range(183, 202) if min(shot.pixel(pic, x, y)) > 0xe0)
    hint = [shot.pixel(pic, x, y) for x in range(x0, x0 + w) for y in range(204, 221)]
    grey = sum(1 for c in hint if min(c) >= 0x80 and max(c) - min(c) <= 4)  # Text Secondary's #ABABAB, a 13 px stem's core
    bright = max(max(c) for c in hint)
    outside = [(x, y) for y in range(60, H, 3) for x in range(0, W, 3)
               if not (x0 - 2 <= x < x0 + w + 2 and y0 - 2 <= y < y0 + h + 2) and max(shot.pixel(before, x, y)) > 180]
    dimmed = [(shot.pixel(before, x, y), shot.pixel(pic, x, y)) for x, y in outside[:40]]
    dim_ok = bool(dimmed) and all(near(a, tuple(v * LOCK_KEEP // 255 for v in b), 6) for b, a in dimmed)
    good &= check('The card: #1C1C1E 185 x 140 at (95, 92), its padlock centred on y 140, "Buttons Locked" in white on '
                  'y 192, the hint in Text Secondary on y 212, the page round it at 45% of its light',
                  near(fill, (0x1c, 0x1c, 0x1e), 2) and glyph[:1] + glyph[-1:] == [112, 167] and title > 20 and grey > 10 and
                  bright < 0xb8 and dim_ok,
                  f'fill {fill} glyph rows {glyph[:1]}-{glyph[-1:]} title px {title} hint grey {grey} brightest {bright} dim {dimmed[:3]}')

    st = lock(n_ends=1)
    verbs, screen = since(at)
    good &= check(f'The card ends {LOCK_MS}-{LOCK_MS + 100} ms after the press (q2ui\'s clock) in one screen off',
                  st.get('lock_ends') == 1 and st.get('lock_card') == 0 and LOCK_MS <= timed(st) < LOCK_MS + 100 and
                  verbs == [] and screen == ['screen on', 'screen off'],
                  f'ends {st.get("lock_ends")} card {st.get("lock_card")} {timed(st)} ms {verbs} {screen}')

    at = said()
    r.key(KEY_NEXT)
    first = lock(n_shows=2)
    time.sleep(0.8)
    r.key(KEY_PLAY)
    st = lock(n_ends=2)
    verbs, screen = since(at)
    good &= check(f'Play/Pause on the card starts its {LOCK_MS} ms again from its press, toggling nothing',
                  st.get('lock_shows') == 2 and st.get('lock_armed_ms', 0) - first.get('lock_shown_ms', 0) >= 600 and
                  LOCK_MS <= timed(st) < LOCK_MS + 100 and verbs == [] and screen == ['screen on', 'screen off'],
                  f'armed {st.get("lock_armed_ms", 0) - first.get("lock_shown_ms", 0)} ms after the show, '
                  f'{timed(st)} ms {verbs} {screen}')

    was = r.stats()
    sel, top = was.get('trace'), was.get('top')
    at = said()
    r.key(KEY_PREV)
    lock(n_shows=3)
    r.swipe([(180, 150)])
    r.ticks(3)
    st = lock(n_ends=3)
    verbs, screen = since(at)
    good &= check('A tap and the wheel on the card go nowhere: nothing plays, the list stays where it was',
                  verbs == [] and st.get('trace') == sel and st.get('top') == top and screen == ['screen on', 'screen off'],
                  f'{verbs} {screen} {sel} -> {st.get("trace")} {top} -> {st.get("top")}')

    at, dropped = said(), drops()
    r.key(KEY_NEXT)
    lock(n_shows=4)
    r.key(KEY_CENTRE)
    st = lock(n_wakes=1)
    api_settle = time.monotonic() + 2
    while drops() == dropped and time.monotonic() < api_settle:  # the word is sent as the press is read
        time.sleep(0.02)
    good &= check("Centre taken as the card's wake sends Q2SYS/1 `hold drop` once, so holding it powers nothing off",
                  drops() == dropped + 1, str(sys_svc.lines[-4:]))
    time.sleep(LOCK_MS / 1000 + 0.5)  # past the card's end, had Centre left it
    st = r.stats()
    verbs, screen = since(at)
    good &= check('Centre on the card is the wake: the card goes, no screen off follows, and its press selects nothing',
                  st.get('lock_wakes') == 1 and st.get('lock_card') == 0 and st.get('lock_ends') == 3 and verbs == [] and
                  screen == ['screen on'] and st.get('top') == top,
                  f'wakes {st.get("lock_wakes")} card {st.get("lock_card")} ends {st.get("lock_ends")} {verbs} {screen} '
                  f'{st.get("top")}')
    return good


def pages_listed(engine):
    """Every page name in ui/*.c (a ui_page's, a list's source's) is in ui/pages.c's list, which the engine check
    walks (ui/test_engine.c pure_snapshots): a page left off it would be neither checked nor reopened by a route."""
    listed = {n.split('.')[0] for n in subprocess.run([str(engine), '--pages'], capture_output=True, text=True,
                                                     timeout=10).stdout.split()}
    named = set()
    for c in sorted((ROOT/'ui').glob('*.c')):
        text = c.read_text()
        named |= set(re.findall(r'\.name = "([a-z]+)"', text))  # a source's .name, or a copied page's
        named |= set(re.findall(r'const ui_page \w+ = \{ "([a-z]+)"', text))  # a ui_page's name, positionally
    unlisted = sorted(named - listed - {'list', 'over', 'bad', 'good'})  # the generic list page; test_engine's own
    ok = bool(listed) and not unlisted
    print(f'{"ok  " if ok else "FAIL"} every page named in ui/*.c is in ui/pages.c\'s list' +
          ('' if ok else f': {unlisted or "the list came back empty"}'))
    return ok


NS_CAPS = PLAY_CAPS + ' queue mode speed retry'  # playback.md's caps: speed and retry among them
NS_FRAME_US = 16667  # a script's frame (ui/main.c FRAME_US)


def ns_keep(pictures, name):
    """Q2UI_PAGES=DIR keeps a run's pictures as DIR/npstream/NAME-SHOT.png."""
    if os.environ.get('Q2UI_PAGES'):
        out = pathlib.Path(os.environ['Q2UI_PAGES'])/'npstream'
        out.mkdir(parents=True, exist_ok=True)
        for shot_name, picture in pictures.items():
            save_png(picture, out/f'{name}-{shot_name}.png')


def ns_run(binary, work, now, lines, answers=None, lib=None, opts=('--api', 'auto'), hold=None, seen=None):
    """Now Playing on Vamp OS (--page now) over a stand-in Q2PLAY/1 saying now, and a Q2LIB/1 given lib's answers (demo's
    now file says the same song, for --api demo): the trace, the pictures, the play socket's lines and the lib socket's
    (each after the hello), and the run's folder. hold maps a Q2LIB/1 command to a file in the run's folder ('@go.txt'),
    its answer held until the script makes it (Service's hold); seen, a list, is given the play socket's lines as each
    held answer goes."""
    held = {}

    def start(d):
        (d/'vamp').mkdir()
        got = {'caps': [NS_CAPS], 'now': [now], 'rating 0': ['err none']}
        got.update(answers or {})
        held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', got)
        held['lib'] = Service(d/'vamp/lib.sock', 'Q2LIB/1', lib or {},
                              {k: v.replace('@', str(d) + '/') for k, v in (hold or {}).items()},
                              lambda: seen.append(held['play'].lines[1:]) if seen is not None else None)
    trace, pictures, _, (_, _, d) = script(binary, work, 20, lines, '--page', 'now', '--api-dir', '@vamp', *opts, queue=True,
                                           now=PLAY_FILE, before=start, code=None)
    play, lib_lines = held['play'].lines[1:], held['lib'].lines[1:]
    held['play'].close(), held['lib'].close()
    return trace, pictures, play, lib_lines, d


def ns_ink(picture, x0, x1, y0, y1):
    """How many pixels in the box are lit above the ground (text, the spinner's spokes)."""
    return sum(1 for y in range(y0, y1) for x in range(x0, x1) if max(picture.at(x, y)) > 40)


def np_stream(binary, work):
    """A server song the queue waits for on Vamp OS (ui/page_now.c NS_*, patch/np_stream.c, playback.md's now wait= and
    down=): waiting, the spinner turns alone in the times row's middle; with the server down, why beside it, then
    exactly NS_TRYING_MS (10 s) later by q2ui's own clock why alone and Retry (selected, the accent, ringed) and Skip
    (grey) in the modes row's place; Centre at rest and a tap on Retry's half send `retry`, a tap on Skip's `next`,
    and the wheel stays the volume's."""
    good = True
    song = 'now title=Made-Up%20Stream artist=Ann album=First state=1 pos=0 len=0 volume=40 id=2 shuffle=0 repeat=0'
    trace, pics, _, _, _ = ns_run(binary, work, song + ' wait=1 down=0', ['api', 'run 600', 'shot @load.ppm'])
    ns_keep(pics, 'loading')
    spins = {f['spin'] for f in trace if 'spin' in f}
    load = pics.get('load')
    good &= check('waiting (wait=1), the spinner turns: a new head spoke every 83 ms, no Retry, no why',
                  len(spins - {0}) >= 6 and all(f.get('err', 0) == 0 and f.get('stuck', 0) == 0 for f in trace), f'{sorted(spins)}')
    good &= check('... drawn alone in the times row\'s middle (ink at x 180-194, none from x 205)',
                  load is not None and ns_ink(load, 179, 196, 240, 258) > 6 and ns_ink(load, 205, 300, 240, 258) == 0,
                  load and f'{ns_ink(load, 179, 196, 240, 258)} {ns_ink(load, 205, 300, 240, 258)}')
    lines = ['api', 'run 2000', 'shot @trying.ppm', 'run 9000', 'shot @retry.ppm', 'key centre', 'api', 'run 100',
             'touch 120 286', 'lift', 'api', 'run 100', 'touch 260 286', 'lift', 'api', 'run 100', 'tick 1', 'api', 'run 100']
    trace, pics, play, _, _ = ns_run(binary, work, song + ' wait=1 down=1', lines)
    ns_keep(pics, 'down')
    stuck = [f['t'] for f in trace if f.get('stuck') == 1]
    err = [f['t'] for f in trace if f.get('err') == 1]
    gap = err[0] - stuck[0] if stuck and err else None
    good &= check('with the server down (down=1), Retry and Skip come 10 s after the page saw it, by q2ui\'s clock (one frame)',
                  gap is not None and 10_000_000 <= gap < 10_000_000 + NS_FRAME_US, f'{gap} us')
    trying, retry = pics.get('trying'), pics.get('retry')
    good &= check('... meanwhile why goes beside the spinner (ink from x 205)',
                  trying is not None and ns_ink(trying, 205, 300, 240, 258) > 20, trying and str(ns_ink(trying, 205, 300, 240, 258)))
    ring = retry and max(max(retry.at(x, 286)) for x in range(55, 61))
    good &= check('... then Retry in the accent, ringed, and Skip grey, in the modes row\'s place',
                  retry is not None and retry.platter(75, 286) and ring > 200 and
                  max(retry.at(300, 286)) - min(retry.at(300, 286)) < 6 and 20 < retry.at(300, 286)[0] < 120,
                  retry and f'{retry.at(75, 286)} {ring} {retry.at(300, 286)}')
    verbs = [v for v in play if v.split(' ')[0] not in ('caps', 'now', 'watch', 'rating')]
    good &= check('Centre at rest and a tap on Retry send retry, a tap on Skip next, and the wheel stays the volume\'s',
                  verbs == ['retry', 'retry', 'next', 'volume 41'], str(verbs))
    return good


def np_more(binary, work):
    """Now Playing's More on Vamp OS (ui/page_now.c more_open, patch/menu_modal.c's): Centre held opens q2ui's own sheet
    with Speed, its value `speed`'s answer, and a card song's Get Lyrics and Get Album Lyrics; Speed opens the picker
    of the four on the current one, a pick sends `speed M`, `speed` is asked again and More's value follows the
    answer; Get Lyrics sends Q2LIB/1's `lyrics fetch ID`; off Vamp OS the hold still opens demo's More."""
    good = True
    song = 'now title=Made-Up%20Song artist=Ann album=First state=1 pos=12 len=200 volume=40 id=2 shuffle=0 repeat=0 wait=0 down=0'
    speed = {'speed': [['speed mode=1 folder=1'], ['speed mode=2 folder=1']], 'speed 2': ['ok']}
    held = ['api', 'rest', 'down centre', 'hold centre', 'rest', 'api', 'run 50', 'rest']  # a frame for the answer, as its line wakes q2ui
    _, _, _, _, d = ns_run(binary, work, song, held + ['rows @more.txt'], {k: list(v) for k, v in speed.items()})  # answers are used up
    more = (d/'more.txt').read_text().splitlines() if (d/'more.txt').exists() else []
    at = [r.split('\t')[0] for r in more].index('Speed') if any(r.startswith('Speed') for r in more) else 0
    lines = held + [f'tick {at}', 'rest', 'run 1000', 'shot @more.ppm', 'key centre', 'rest', 'rows @pick.txt', 'shot @pick.ppm', 'tick 1',
                    'rest', 'key centre', 'rest', 'api', 'run 50', 'rest', 'rows @after.txt', 'shot @after.ppm']
    _, pics, play, _, d = ns_run(binary, work, song, lines, speed)
    ns_keep(pics, 'speed')
    rows = lambda name: (d/name).read_text().splitlines() if (d/name).exists() else []  # noqa: E731
    pick, after = rows('pick.txt'), rows('after.txt')
    good &= check('Centre held opens q2ui\'s More in today\'s order: Get Lyrics, Get Album Lyrics, Look up Album, Look up '
                  'Artist, then Speed at its answer\'s value',
                  [r.split('\t')[0] for r in more] == ['Get Lyrics', 'Get Album Lyrics', 'Look up Album', 'Look up Artist', 'Speed']
                  and more[-1:] == ['Speed\t1.25x'], str(more))
    good &= check('Speed opens the picker of the four', pick == ['1x', '1.25x', '1.5x', '2x'], str(pick))
    verbs = [v for v in play if v.split(' ')[0] == 'speed']
    good &= check('... on the current one (a tick down from it picks 1.5x): speed asked, speed 2 sent, speed asked again',
                  verbs == ['speed', 'speed 2', 'speed'], str(verbs))
    good &= check('... and More opens again with Speed at the new answer\'s value', after[-1:] == ['Speed\t1.5x'], str(after))
    _, _, _, lib, _ = ns_run(binary, work, song, held + ['key centre', 'rest', 'api'], speed,
                             {'lyrics fetch 2': ['ok', 'lyrics id=2 state=saved']})
    good &= check('Get Lyrics sends Q2LIB/1\'s watch and lyrics fetch 2',
                  [x for x in lib if x not in ('caps', 'Q2LIB/1')] == ['watch', 'lyrics fetch 2'], str(lib))  # caps: More's rows ask
    _, _, play, _, d = ns_run(binary, work, song, held, speed, opts=('--api', 'demo'))
    asked = (d/'ask').read_text() if (d/'ask').exists() else ''
    good &= check('off Vamp OS Centre held opens demo\'s More', 'playermore_page' in asked and 'speed' not in play,
                  f'{asked!r} {play}')
    return good


# Q2PLAY/1's caps and now line as docs/platform/playback.md (at test/vamp_docs.pin) gives them: every verb, and the now
# line's fields in its order. np_doc_keys checks the stand-ins against the page.
NP_CAPS = ('caps play toggle pause resume next previous seek scan volume stop now watch source focus output rating rate '
           'like album click eq queue mode speed retry ab plays rated queue-list queue-move queue-remove queue-play queue-clear '
           'eq-state eq-mode eq-band eq-preamp eq-balance eq-3eq eq-reset eq-preset plays-min source-song play-paths play-folder')


def np_now(**over):
    """A Q2PLAY/1 now line in playback.md's field order: a made-up card song playing, each field overridable"""
    f = dict(title='Made-Up%20Song', artist='Ann', album='First', state=1, pos=12, len=200, volume=40, id=2, shuffle=0,
             repeat=0, wait=0, down=0, ab_a=-1, ab_b=-1, source='', have=0, total=0, reason='', speaker='')
    f.update(over)
    return 'now ' + ' '.join(f'{k}={v}' for k, v in f.items())


def np_doc_keys():
    """The stand-in's caps and now line against playback.md's at the pin: the same verbs, the now fields in its order"""
    page = vamp_page('playback')
    if not page:
        print('  (no pinned Vamp OS docs here: the Q2PLAY/1 stand-in is not checked against playback.md)')
        return True
    said = [text for b in transcripts(page) for kind, text in b if kind == '<'] + \
        [line[2:] for line in page.splitlines() if line.startswith('< ')]
    doc_now = next((t.lstrip('~ ') for t in said if t.lstrip('~ ').startswith('now ')), '')
    keys = lambda line: [part.split('=')[0] for part in line.split(' ')[1:]]  # noqa: E731
    return check("The Q2PLAY/1 stand-in's caps and now line are playback.md's, the now fields in its order",
                 NP_CAPS in said and keys(doc_now) == keys(np_now()), (keys(doc_now), keys(np_now())))


def np_more_rows(binary, work):
    """Now Playing's More on Vamp OS in today's order (ui/page_now.c more_open; patch/onlinematch.c more_rows and
    patch/menu_modal.c modal_more over stock's PLAYMORE_ROWS, kinds 2, 3, 4, 5, 6, 7, 0, 1 by place): AirPlay while a
    speaker plays (now's speaker=, its value), Queue while caps name queue-list (stock's first row, kind 2), Get Lyrics,
    Get Album Lyrics, Look up Album, Look up Artist, AB Repeat while caps name ab, Speed (stock's last, kind 1). AB
    Repeat is a switch, as today's: off, a scrub's end on Now Playing sends no ab;
    Centre turns it on, and then each scrub's end marks a point (ab a at the second playing, then ab b S at the second
    the scrub moved to), the points drawn on the bar as stock's repeat_dot (3 by 10 px, #4D4519); Centre on the row
    again sends ab off. Look up Album opens the song's album."""
    good = True
    held = ['api', 'rest', 'down centre', 'hold centre', 'rest', 'api', 'run 50', 'rest']
    caps = {'caps': [NP_CAPS], 'speed': ['speed mode=0 folder=1']}
    rows = lambda d, name: (d/name).read_text().splitlines() if (d/name).exists() else []  # noqa: E731
    _, _, _, _, d = ns_run(binary, work, np_now(speaker='Kitchen'), held + ['rows @more.txt'], caps)
    more = rows(d, 'more.txt')
    names = [r.split('\t')[0] for r in more]
    first = names
    good &= check('More\'s rows are today\'s in its order: AirPlay (its speaker the value), Queue, Get Lyrics, Get Album '
                  'Lyrics, Look up Album, Look up Artist, AB Repeat (a switch), Speed',
                  names == ['AirPlay', 'Queue', 'Get Lyrics', 'Get Album Lyrics', 'Look up Album', 'Look up Artist', 'AB Repeat',
                            'Speed']
                  and any(r.startswith('AirPlay\tKitchen\t') for r in more) and 'AB Repeat' in more, str(more))
    _, _, _, _, d = ns_run(binary, work, np_now(), held + ['rows @more.txt'], {'caps': [NS_CAPS]})
    names = [r.split('\t')[0] for r in rows(d, 'more.txt')]
    good &= check('... no AirPlay row with no speaker, no AB Repeat without ab in caps', 'AirPlay' not in names and
                  'AB Repeat' not in names and 'Speed' in names, str(names))
    scrub = ['key centre', 'run 300', 'key centre', 'rest', 'api', 'rest']  # a scrub begun and ended where it is
    _, _, play, _, _ = ns_run(binary, work, np_now(), ['api', 'rest'] + scrub, caps)
    good &= check('AB Repeat off (as q2ui starts): a scrub\'s end on Now Playing sends no ab', not [v for v in play if v.startswith('ab')],
                  str(play))
    at = first.index('AB Repeat') - first.index('AirPlay') - 1  # its place with no speaker, and so no AirPlay row
    steps = {'ab': [['ok', np_now(ab_a=12)], ['ok', np_now(ab_a=12, ab_b=40)], ['ok', np_now()]]}
    lines = held + [f'tick {at}', 'rest', 'key centre', 'rest', 'shot @on.ppm', 'key return', 'rest'] + scrub + \
        ['key centre', 'run 300', 'tick 3', 'run 300', 'key centre', 'rest', 'api', 'rest', 'shot @marks.ppm'] + \
        held + [f'tick {at}', 'rest', 'key centre', 'rest', 'api', 'rest']
    trace, pics, play, _, d = ns_run(binary, work, np_now(), lines, dict(caps, **steps))
    ab = [v for v in play if v.startswith('ab')]
    tos = [f['to'] for f in trace if f.get('scrub') == 1]
    good &= check('AB Repeat\'s Centre turns it on, sending nothing; then a scrub\'s end sends ab a (the second playing), '
                  'the next, moved, ab b at the second it moved to; Centre on the row again sends ab off',
                  len(ab) == 3 and ab[0] == 'ab a' and bool(tos) and ab[1] == f'ab b {int(tos[-1])}' and tos[-1] != 12 and
                  ab[2] == 'ab off', f'{ab} {tos[-1:]}')
    marks = pics.get('marks')
    dot = (0x4d, 0x45, 0x19)
    xs = [x for x in range(0, W) if marks and marks.at(x, 227) == dot]  # 2 px above the bar (y 229), inside a 10 px mark
    good &= check('... A at 0:12 and B at 0:40 of 3:20 drawn on the bar as stock\'s repeat_dot: 3 px wide in #4D4519, '
                  'centred at x 44 and x 89', xs == [43, 44, 45, 88, 89, 90], str(xs))
    at = names.index('Look up Album')
    trace, _, _, _, d = ns_run(binary, work, np_now(), held + [f'tick {at}', 'rest', 'key centre', 'rest', 'api', 'rest',
                                                                  'rows @album.txt'], {'caps': [NS_CAPS]})
    good &= check('Look up Album opens a page of the song\'s album (its rows the album\'s songs)', bool(rows(d, 'album.txt'))
                  and rows(d, 'album.txt') != rows(d, 'more.txt'), str(rows(d, 'album.txt')[:3]))
    return good


# Q2LIB/1's playlists answer as library.md's conformance gives it: a card playlist, today's Gym, a server's Mix
LIB_PLAYLISTS = ['playlist id=1 name=Road songs=2', 'playlist q2=0 name=Gym songs=1',
                 'playlist app=subsonic pid=pl1 name=Mix songs=1', 'ok']


def lib_doc_said():
    """library.md's lines at the pin, as a client is answered them ('<' lines), [] without the pinned docs"""
    page = vamp_page('library')
    return [line[2:] for line in page.splitlines() if line.startswith('< ')] if page else []  # its schema blocks are no transcript


def lib_home(binary, work, path, lib):
    """Vamp OS's Home, then its rows named by path (Library, Playlists, ...) opened in turn, each found by its label;
    the last page's rows, Q2LIB/1's lines and the toast the stats last held"""
    def start(d):
        (d/'vamp').mkdir()
        held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [NP_CAPS], 'now': [PLAY_IDLE + ' wait=0 down=0'],
                                                                'rating 0': ['err none']})
        held['lib'] = Service(d/'vamp/lib.sock', 'Q2LIB/1', {k: list(v) for k, v in lib.items()})
    lines, rows = ['api', 'rest'], []
    for name in path + [None]:
        held = {}
        _, _, _, (_, _, d) = script(binary, work, 20, lines + ['api', 'rest', 'rows @rows.txt'], '--page', 'home',
                                    '--api-dir', '@vamp', '--api', 'auto', queue=True, before=start, code=None)
        rows = (d/'rows.txt').read_text().splitlines() if (d/'rows.txt').exists() else []
        said, stats = held['lib'].lines[1:], json.loads((d/'stats.json').read_text()) if (d/'stats.json').exists() else {}
        held['play'].close(), held['lib'].close()
        titles = [r.split('\t')[0] for r in rows]
        if name is None or name not in titles:
            return rows, said, stats
        lines += [f'tick {titles.index(name)}', 'rest', 'run 1000', 'key centre', 'api', 'rest']
    return rows, said, stats


def np_playlists(binary, work):
    """Add to Playlist on Vamp OS (ui/page_now.c, ui/q2lists.c over Q2LIB/1's playlists and playlist add, patch/
    playlists.c's words): More's row, under Queue with no speaker (today's stock rows, Queue first), while caps name
    playlist-add, reached by its label; its picker New Playlist and
    the Q2's own playlists by name (not the card's or a server's); a pick sends playlist add q2=N ID or new ID once and
    toasts "Added to Gym", "Already in Gym", "Could not save playlist" for err unwritable, never asking again. The
    Library's Playlists shows the Q2's own after the card's, and Gym opens its songs (playlist q2=0)."""
    said = lib_doc_said()
    good = check("The Q2LIB/1 stand-in's caps and playlists lines are library.md's", not said or
                 (LIB_CAPS in said and all(x in said for x in LIB_PLAYLISTS[:3])), str(LIB_CAPS in said))
    held = ['api', 'rest', 'down centre', 'hold centre', 'rest', 'api', 'run 50', 'rest']
    rows = lambda d, name: (d/name).read_text().splitlines() if (d/name).exists() else []  # noqa: E731
    lib = {'caps': [LIB_CAPS], 'playlists': LIB_PLAYLISTS}
    _, _, _, _, d = ns_run(binary, work, np_now(), held + ['rows @more.txt'], {'caps': [NP_CAPS]}, dict(lib))
    names = [r.split('\t')[0] for r in rows(d, 'more.txt')]
    good &= check('More has Add to Playlist under Queue (no speaker) while Q2LIB/1 caps name playlist-add',
                  names[:3] == ['Queue', 'Add to Playlist', 'Get Lyrics'], str(names))
    to_add = [f'tick {names.index("Add to Playlist") if "Add to Playlist" in names else 0}', 'rest']
    _, _, _, _, d = ns_run(binary, work, np_now(), held + ['rows @more.txt'], {'caps': [NP_CAPS]}, {'caps': ['caps songs']})
    good &= check('... and none without it', 'Add to Playlist' not in [r.split('\t')[0] for r in rows(d, 'more.txt')],
                  str(rows(d, 'more.txt')))
    for answer, toast in ((['added q2=0 name=Gym'], 'Added to Gym'), (['err had'], 'Already in Gym'),
                          (['err unwritable'], 'Could not save playlist')):
        lines = held + to_add + ['key centre', 'rest', 'api', 'rest', 'rows @pick.txt', 'tick 1', 'rest', 'run 1000', 'key centre',
                        'rest', 'api', 'rest']
        _, _, _, said, d = ns_run(binary, work, np_now(), lines, {'caps': [NP_CAPS]}, dict(lib, **{'playlist add q2=0 2': answer}))
        stats = json.loads((d/'stats.json').read_text()) if (d/'stats.json').exists() else {}
        pick = [r.split('\t')[0] for r in rows(d, 'pick.txt')]
        adds = [x for x in said if x.startswith('playlist add')]
        good &= check(f'{answer[0]}: the picker is New Playlist and the Q2\'s Gym, Gym sends playlist add q2=0 2 once, '
                      f'toast "{toast}"', pick == ['New Playlist', 'Gym'] and adds == ['playlist add q2=0 2'] and
                      stats.get('toast_text') == toast, f'{pick} {adds} {stats.get("toast_text")}')
    lines = held + to_add + ['key centre', 'rest', 'api', 'rest', 'key centre', 'rest', 'api', 'rest']
    _, _, _, said, d = ns_run(binary, work, np_now(), lines, {'caps': [NP_CAPS]},
                              dict(lib, **{'playlist add new 2': ['added q2=1 name=New%20Playlist%202']}))
    stats = json.loads((d/'stats.json').read_text()) if (d/'stats.json').exists() else {}
    good &= check('New Playlist sends playlist add new 2 and toasts the name the service gave',
                  [x for x in said if x.startswith('playlist add')] == ['playlist add new 2'] and
                  stats.get('toast_text') == 'Added to New Playlist 2', f'{said} {stats.get("toast_text")}')
    got, said, _ = lib_home(binary, work, ['Library', 'Playlists'], lib)
    good &= check("The Library's Playlists shows the Q2's own Gym (after the card's)", 'Gym' in [r.split('\t')[0] for r in got],
                  str(got))
    got, said, _ = lib_home(binary, work, ['Library', 'Playlists', 'Gym'], dict(lib, **{'playlist q2=0': [
        'song id=3 title=x artist= albumartist= album= genre= composer= year=0 track=0 disc=0 time=1 source=card', 'ok']}))
    good &= check('... and Gym opens its songs, asked with playlist q2=0', 'playlist q2=0' in said and len(got) == 1, f'{said} {got}')
    return good


def np_delete(binary, work):
    """Delete Song on Vamp OS (ui/page_now.c MORE_DELETE, today's confirm in patch/feedback.c, library.md's delete and
    playback.md's queue drop), over stand-ins only: last in More for a card song while Q2LIB/1's caps name delete and
    Q2PLAY/1's queue; the card opens on Cancel, so Centre at once sends nothing; Delete, then the card opened and
    confirmed again while the first delete is unanswered, sends exactly one delete 2 and, on its ok, one queue drop 2;
    the switch row "Also delete source file" above Cancel, off, a stop up from it, gray when lit; the words for the
    Library and the Q2's playlist with the switch off and on (delete 2, delete 2 file, delete 3 q2=0, delete 3 file
    q2=0); err cue for file says "Can't delete a track from a CUE album" and drops nothing."""
    good = True
    held = ['api', 'rest', 'down centre', 'hold centre', 'rest', 'api', 'run 50', 'rest']
    rows = lambda d, name: (d/name).read_text().splitlines() if (d/name).exists() else []  # noqa: E731
    lib = {'caps': [LIB_CAPS]}
    _, _, _, _, d = ns_run(binary, work, np_now(), held + ['rows @more.txt'], {'caps': [NP_CAPS]}, dict(lib))
    names = [r.split('\t')[0] for r in rows(d, 'more.txt')]
    good &= check('Delete Song is More\'s last row while caps name delete and queue', names[-1:] == ['Delete Song'], str(names))
    _, _, _, _, d = ns_run(binary, work, np_now(), held + ['rows @more.txt'], {'caps': [NP_CAPS]},
                           {'caps': [LIB_CAPS.replace(' delete', '')]})
    good &= check('... and none without delete in Q2LIB/1\'s caps', 'Delete Song' not in [r.split('\t')[0] for r in rows(d, 'more.txt')],
                  str(rows(d, 'more.txt')))
    to = held + [f'tick {len(names) - 1}', 'rest', 'run 1000', 'key centre', 'rest', 'api', 'rest']
    _, _, play, said, _ = ns_run(binary, work, np_now(), to + ['key centre', 'rest', 'api', 'rest'], {'caps': [NP_CAPS]}, dict(lib))
    good &= check('The card opens on Cancel: Centre at once sends no delete and no queue drop',
                  not [x for x in said if x.startswith('delete')] and not [x for x in play if x.startswith('queue')],
                  f'{said} {play}')
    # the first delete's answer held until the script says `told @go.txt`: meanwhile More > Delete Song is opened and
    # confirmed again, which must send nothing (del.busy); the queue drop waits for the first answer
    seen = []
    again = ['down centre', 'hold centre', 'rest', 'run 50', 'rest', f'tick {len(names) - 1}', 'rest', 'run 1000',
             'key centre', 'rest', 'tick 1', 'rest', 'key centre', 'rest']
    _, _, play, said, _ = ns_run(binary, work, np_now(), to + ['tick 1', 'rest', 'key centre', 'rest'] + again +
                                 ['told @go.txt', 'api', 'rest'], {'caps': [NP_CAPS]}, dict(lib), hold={'delete 2': '@go.txt'},
                                 seen=seen)
    good &= check('Delete, then More > Delete Song > Delete again while the first is unanswered: exactly one delete 2 '
                  '(no file), no queue drop before its answer, and one queue drop 2 after',
                  [x for x in said if x.startswith('delete')] == ['delete 2'] and len(seen) == 1 and
                  not [x for x in seen[0] if x.startswith('queue')] and
                  [x for x in play if x.startswith('queue')] == ['queue drop 2'], f'{said} {seen} {play}')
    # the switch row "Also delete source file" above Cancel (patch/feedback.c's msg_delcheckbutton row): off as the card
    # opens on Cancel, a wheel stop up from it that Centre turns without answering, lit on the danger card's gray
    # (a card up wakes q2ui each second, so `rest` would run its 900 frames: steps on it run 300 ms, past its 200 ms fade)
    _, pics, _, _, d = ns_run(binary, work, np_now(), to + ['shot @ask.ppm', 'tick -1', 'run 300', 'shot @lit.ppm', 'key centre',
                                                            'run 300', 'shot @on.ppm'], {'caps': [NP_CAPS]}, dict(lib))
    cards = [dict(kv.split('=', 1) for kv in line.split(' ')[1:] if '=' in kv) for line in
             ((d/'trace').read_text().splitlines() if (d/'trace').exists() else []) if ' notice card=q2ui-' in line]
    states = [(c.get('lit'), c.get('switch')) for c in cards]
    good &= check('The card has the switch row above Cancel: it opens on Cancel (lit 0) with the switch off, a tick up '
                  'lights the switch row (lit -1), and Centre there turns it on with the card still asking',
                  bool(states) and states[0] == ('0', '0') and ('-1', '0') in states and states[-1] == ('-1', '1'), str(states[:1] + states[-1:]))
    ask, lit, on = pics.get('ask'), pics.get('lit'), pics.get('on')
    gray = [y for y in range(44, 302) if lit and lit.at(55, y) == (0x3a, 0x3a, 0x3c)]
    cancel = [y for y in range(44, 302) if ask and ask.at(55, y) == (0x3a, 0x3a, 0x3c)]
    switch = lambda pic, y0: {pic.at(x, y) for y in range(y0 + 6, y0 + 26) for x in range(270, 324)}  # noqa: E731
    good &= check('... lit, the switch row sits on the danger card\'s gray platter (#3A3A3C) 32 px above Cancel\'s, no accent '
                  'on it but the switch; turned on, the switch\'s track is the accent',
                  len(gray) >= 28 and len(cancel) >= 28 and gray[0] == cancel[0] - 32 and
                  ACCENT not in {lit.at(x, gray[0] + 16) for x in range(55, 260)} and ACCENT not in switch(lit, gray[0]) and
                  ACCENT in switch(on, gray[0]), f'{gray[:1]} {cancel[:1]}')
    # the four words: from the Library or from the Q2's playlist 0, the switch off or on (library.md's order: delete ID
    # [file] [q2=N]); the switch on is a tick up, Centre, then two ticks down to Delete
    sw_on = ['tick -1', 'run 300', 'key centre', 'run 300', 'tick 2', 'run 300', 'key centre', 'rest', 'api', 'rest']
    sw_off = ['tick 1', 'run 300', 'key centre', 'rest', 'api', 'rest']
    for how, tail, want in (('off', sw_off, 'delete 2'), ('on', sw_on, 'delete 2 file')):
        _, _, play, said, _ = ns_run(binary, work, np_now(), to + tail, {'caps': [NP_CAPS]}, dict(lib))
        good &= check(f'From the Library, the switch {how}: exactly {want}, then queue drop 2',
                      [x for x in said if x.startswith('delete')] == [want] and
                      [x for x in play if x.startswith('queue')] == ['queue drop 2'], f'{said} {play}')
    for how, tail, want in (('off', sw_off, 'delete 3 q2=0'), ('on', sw_on, 'delete 3 file q2=0')):
        said, play = np_delete_q2(binary, work, lib, tail)
        good &= check(f'Played from the Q2\'s Gym (playlist q2=0), the switch {how}: exactly {want}, then queue drop 3',
                      [x for x in said if x.startswith('delete')] == [want] and
                      [x for x in play if x.startswith('queue')] == ['queue drop 3'], f'{said} {play}')
    _, _, play, said, d = ns_run(binary, work, np_now(), to + sw_on, {'caps': [NP_CAPS]}, dict(lib, **{'delete 2 file': ['err cue']}))
    stats = json.loads((d/'stats.json').read_text()) if (d/'stats.json').exists() else {}
    good &= check('err cue for delete 2 file (the switch on, a CUE track): the toast says "Can\'t delete a track from a CUE '
                  'album" and no queue drop is sent', [x for x in said if x.startswith('delete')] == ['delete 2 file'] and
                  stats.get('toast_text') == "Can't delete a track from a CUE album" and
                  not [x for x in play if x.startswith('queue')], f'{said} {stats.get("toast_text")} {play}')
    return good


def np_delete_q2(binary, work, lib, tail):
    """Home > Library > Playlists > Gym (the Q2's playlist 0) > its song x played, so q2ui's queue is that playlist's
    (page_library.c s_chosen; Q2PLAY/1 says nothing plays until q2ui sends play), then on Now Playing More's Delete
    Song card opened and tail's lines: Q2LIB/1's and
    Q2PLAY/1's lines (each after the hello). Each row is found by its label, the song by the title the library
    gives id 3 (Gym's one row)."""
    gym = dict(lib, playlists=LIB_PLAYLISTS, **{'playlist q2=0': [
        'song id=3 title=x artist= albumartist= album= genre= composer= year=0 track=0 disc=0 time=1 source=card', 'ok']})
    lines, said, play = ['api', 'rest'], [], []
    # nothing plays until q2ui sends play, then the song does, as the watch tells it (Centre on a song already playing
    # would only open Now Playing: list.c choose)
    played = []
    answers = {'caps': [NP_CAPS], 'rating 0': ['err none'], 'play': lambda line: played.append(line) or ['ok', np_now(id=3, title='x')],
               'now': lambda line: [np_now(id=3, title='x') if played else PLAY_IDLE + ' wait=0 down=0']}
    for name in ['Library', 'Playlists', 'Gym', 'song', 'Delete Song', None]:
        held = {}

        def start(d):
            (d/'vamp').mkdir()
            played.clear()
            held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', answers)
            held['lib'] = Service(d/'vamp/lib.sock', 'Q2LIB/1', {k: list(v) for k, v in gym.items()})
        more = ['down centre', 'hold centre', 'rest', 'api', 'run 50', 'rest'] if name == 'Delete Song' else []
        _, _, _, (_, _, d) = script(binary, work, 20, lines + more + (tail if name is None else ['api', 'rest', 'rows @rows.txt']),
                                    '--page', 'home', '--api-dir', '@vamp', '--api', 'auto', queue=True, before=start, code=None)
        said, play = held['lib'].lines[1:], held['play'].lines[1:]
        held['play'].close(), held['lib'].close()
        titles = [r.split('\t')[0] for r in ((d/'rows.txt').read_text().splitlines() if (d/'rows.txt').exists() else [])]
        if name is None:
            break
        if name == 'song' and len(titles) == 1:
            name = titles[0]
        if name not in titles:
            return [f'no {name} in {titles}'], play
        lines += more + [f'tick {titles.index(name)}', 'rest', 'run 1000', 'key centre', 'api', 'rest']
    return said, play


def np_about(binary, work):
    """Now Playing More's About on Vamp OS (ui/page_about.c, today's patch/np_about.c,
    docs/oled-design.md#track-details) over the stand-ins: the row last before Delete Song while Q2LIB/1's caps name about, none without; it asks
    song ID and about ID and shows today's header, quality line and grid: a card FLAC at 24-bit / 96 kHz is Hi-Res
    Lossless, its cells Album, Year, Genre, Bit Rate ("1,978 kbps"), Size ("38.3 MB") and Location ("SD Card ·
    FOLDER"); a server MP3 with no offline copy no badge, "MP3 · 320 kbps", no Size, "Server · Streaming"; with about
    refused (err none) the song's cells alone, no quality line and no Location."""
    good = True
    held = ['api', 'rest', 'down centre', 'hold centre', 'rest', 'api', 'run 50', 'rest']
    rows = lambda d, name: (d/name).read_text().splitlines() if (d/name).exists() else []  # noqa: E731
    song = 'song id={id} title=Made-Up%20Song artist=Ann albumartist=Ann album=First genre=Rock composer= year=2001 track=1 ' \
           'disc=0 time=200 source={src}'
    card = {'caps': [LIB_CAPS], 'song 2': [song.format(id=2, src='card')],
            'about 2': ['about id=2 path=/mnt/mmc/Music/Ann/First/02%20Song.flac format=flac bits=24 rate=96000 kbps=1978 '
                        'size=40160000 copy=']}
    _, _, _, _, d = ns_run(binary, work, np_now(), held + ['rows @more.txt'], {'caps': [NP_CAPS]}, dict(card))
    names = [r.split('\t')[0] for r in rows(d, 'more.txt')]
    good &= check('More has About last before Delete Song while Q2LIB/1\'s caps name about', names[-2:] == ['About', 'Delete Song'],
                  str(names))
    _, _, _, _, d = ns_run(binary, work, np_now(), held + ['rows @more.txt'], {'caps': [NP_CAPS]},
                           dict(card, caps=[LIB_CAPS.replace(' about', '')]))
    good &= check('... and none without about', 'About' not in [r.split('\t')[0] for r in rows(d, 'more.txt')], str(rows(d, 'more.txt')))
    if 'About' not in names:
        return False  # no row to open

    def about(now, lib, at):
        trace, pics, _, said, d = ns_run(binary, work, now, held + [f'tick {at}', 'rest', 'run 1000', 'key centre', 'rest', 'api',
                                                                    'rest', 'shot @about.ppm'], {'caps': [NP_CAPS]}, lib)
        line = next((x for x in reversed((d/'trace').read_text().splitlines() if (d/'trace').exists() else [])
                     if ' about=' in x), '')
        f = {k: urllib.parse.unquote(v) for k, v in (p.split('=', 1) for p in line.split(' ')[1:] if '=' in p)}
        return f, pics.get('about'), [x for x in said if x.split(' ')[0] in ('song', 'about')]
    f, pic, said = about(np_now(), dict(card), names.index('About'))
    good &= check('About asks song 2 and about 2, and shows the header "Made-Up Song", "Ann", "3:20"',
                  sorted(said) == ['about 2', 'song 2'] and f.get('head') == 'Made-Up Song|Ann|3:20', f'{said} {f.get("head")}')
    good &= check('... a 24-bit / 96 kHz FLAC: Hi-Res Lossless, "FLAC · 24-bit / 96 kHz"',
                  f.get('badge') == 'Hi-Res Lossless' and f.get('spec') == 'FLAC \u00b7 24-bit / 96 kHz', f'{f.get("badge")} {f.get("spec")}')
    want = 'Album:First|Year:2001|Genre:Rock|Bit Rate:1,978 kbps|Size:38.3 MB|Location:SD Card \u00b7 Music/Ann/First'
    good &= check(f'... and the grid in today\'s order and words: {want}', f.get('cells') == want, str(f.get('cells')))
    good &= check('... painted: ink in the title\'s line beside the cover, the badge\'s row and the first cell\'s value',
                  pic is not None and ns_ink(pic, 92, 300, 48, 64) > 20 and ns_ink(pic, 24, 200, 112, 132) > 20 and
                  ns_ink(pic, 24, 174, 156, 172) > 20, '')
    sid = 0x40000000  # a server song (LIB_SERVER_ID, docs/platform/library.md)
    server = {'caps': [LIB_CAPS], f'song {sid}': [song.format(id=sid, src='subsonic')],
              f'about {sid}': [f'about id={sid} path=.subsonic/cat/alb1/sid1.mp3 format=mp3 bits=0 rate=0 kbps=320 size=0 copy=']}
    _, _, _, _, d = ns_run(binary, work, np_now(id=sid), held + ['rows @more.txt'], {'caps': [NP_CAPS]}, dict(server))
    snames = [r.split('\t')[0] for r in rows(d, 'more.txt')]
    f, _, _ = about(np_now(id=sid), dict(server), snames.index('About') if 'About' in snames else 0)
    good &= check('A server MP3 with no offline copy: no badge, "MP3 · 320 kbps", no Size, Location "Server · Streaming"',
                  f.get('badge') == '-' and f.get('spec') == 'MP3 \u00b7 320 kbps' and
                  f.get('cells') == 'Album:First|Year:2001|Genre:Rock|Bit Rate:320 kbps|Location:Server \u00b7 Streaming',
                  f'{snames} {f.get("badge")} {f.get("spec")} {f.get("cells")}')
    f, _, _ = about(np_now(), dict(card, **{'about 2': ['err none']}), names.index('About'))
    good &= check('about refused (err none): the song\'s cells alone, no quality line, no Location',
                  f.get('badge') == '-' and f.get('spec') == '' and f.get('cells') == 'Album:First|Year:2001|Genre:Rock',
                  f'{f.get("badge")} {f.get("spec")!r} {f.get("cells")}')
    return good


def library_media_vamp(binary, work):
    """The Library's Podcasts and Audiobooks rows on Vamp OS (ui/page_library.c media_said): each while Q2LIB/1's
    media lists its kind, as library.md says; neither with media's answer empty, nor without media in caps. media's
    kind=root line (today's Folder Root) is no row of the Library's."""
    good = True
    said = lib_doc_said()
    good &= check("The stand-in's caps are library.md's, media among them", not said or LIB_CAPS in said, str(LIB_CAPS in said))
    both = {'caps': [LIB_CAPS], 'media': ['media kind=podcasts path=/mnt/mmc/podcasts', 'media kind=audiobooks path=/mnt/mmc/AUDIOBOOKS',
                                          'media kind=root path=/mnt/mmc/Music', 'ok']}
    for lib, want, what in ((both, ['Podcasts', 'Audiobooks'], 'both listed'),
                            (dict(both, media=['media kind=audiobooks path=/mnt/mmc/Audiobooks', 'ok']), ['Audiobooks'], 'audiobooks alone'),
                            (dict(both, media=['ok']), [], 'none listed'),
                            ({'caps': [LIB_CAPS.replace(' media', '')]}, [], 'no media in caps')):
        got, said_lines, _ = lib_home(binary, work, ['Library'], lib)
        titles = [r.split('\t')[0] for r in got]
        good &= check(f'media with {what}: the Library\'s rows end {want or "with neither"}',
                      [t for t in titles if t in ('Podcasts', 'Audiobooks')] == want and bool(titles), f'{titles} {said_lines}')
    return good


def lib_walk(binary, work, path, lib, then=(), icons=()):
    """lib_home's walk (Vamp OS's Home, then the rows named by path opened in turn, each found by its label), then the
    script lines then: the last page's rows, layout and second lines, Q2LIB/1's lines, Q2PLAY/1's and the stats. icons: the theme's
    glyphs (oled_NAME_w.png) put in the icons folder, so a row's leading glyph takes its room."""
    def start(d):
        (d/'vamp').mkdir()
        for name in icons:
            png(d/f'oled_{name}_w.png', 20, 20, (255, 255, 255))
        held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [NP_CAPS], 'now': [PLAY_IDLE + ' wait=0 down=0'],
                                                                'rating 0': ['err none']})
        held['lib'] = Service(d/'vamp/lib.sock', 'Q2LIB/1', {k: (v if callable(v) else list(v)) for k, v in lib.items()})
    lines = ['api', 'rest']
    for name in list(path) + [None]:
        held = {}
        tail = list(then) if name is None else []
        _, _, _, (_, _, d) = script(binary, work, 20, lines + ['api', 'rest'] + tail + ['rows @rows.txt', 'layout @layout.txt', 'subs @subs.txt'],
                                    '--page', 'home', '--api-dir', '@vamp', '--api', 'auto', queue=True, before=start, code=None)
        read = lambda f: (d/f).read_text().splitlines() if (d/f).exists() else []  # noqa: E731
        out = {'rows': read('rows.txt'), 'subs': read('subs.txt'), 'layout': [r.split('\t') for r in read('layout.txt')], 'lib': held['lib'].lines[1:],
               'play': held['play'].lines, 'stats': json.loads((d/'stats.json').read_text()) if (d/'stats.json').exists() else {}}
        held['play'].close(), held['lib'].close()
        titles = [r.split('\t')[0] for r in out['rows']]
        if name is None or name not in titles:
            out['missing'] = name
            return out
        lines += [f'tick {titles.index(name)}', 'rest', 'run 1000', 'key centre', 'api', 'rest']
    return out


def folder_answer(tree):
    """A stand-in Q2LIB/1's `folder PATH [from=N] [count=N]` over tree (a decoded card path to its lines, library.md's
    folder, m3u and song lines in stock's order), as library.md says: from= and count= page them; a path not in tree
    is err none; one off the card, or with a name that is empty or starts with '.', err argument"""
    def answer(line):
        words = line.split(' ')
        path = urllib.parse.unquote(words[1]) if len(words) > 1 else ''
        opts = dict(w.split('=', 1) for w in words[2:] if '=' in w)
        if not (path == '/mnt/mmc' or path.startswith('/mnt/mmc/')) or any(not p or p.startswith('.') for p in path.split('/')[3:]):
            return ['err argument']
        if path not in tree:
            return ['err none']
        at, n = int(opts.get('from', 0)), int(opts.get('count', 1 << 30))
        return tree[path][at:at + n] + ['ok']
    return answer


def m3u_answer(lists):
    """A stand-in Q2LIB/1's `m3u PATH [from=N] [count=N]` over lists (a decoded playlist path to its song lines), as
    library.md says: paged as folder's; a path not in lists is err none; one off the card, through a '.' name, or not
    an .m3u or .m3u8, err argument"""
    def answer(line):
        words = line.split(' ')
        path = urllib.parse.unquote(words[1]) if len(words) > 1 else ''
        opts = dict(w.split('=', 1) for w in words[2:] if '=' in w)
        if not path.startswith('/mnt/mmc/') or any(not p or p.startswith('.') for p in path.split('/')[3:]) \
                or not path.lower().endswith(('.m3u', '.m3u8')):
            return ['err argument']
        if path not in lists:
            return ['err none']
        at, n = int(opts.get('from', 0)), int(opts.get('count', 1 << 30))
        return lists[path][at:at + n] + ['ok']
    return answer


def folder_song(i, title, track, sec):
    return (f'song id={i} title={urllib.parse.quote(title, safe="")} artist=Ann albumartist= album=First genre= composer= '
            f'year=0 track={track} disc=0 time={sec} source=card')


def folder_line(kind, path):
    q = lambda v: urllib.parse.quote(v, safe='/')  # noqa: E731
    return f'{kind} name={q(path.rsplit("/", 1)[1])} path={q(path)}'


FOLDER_TREE = {  # a made-up card, in stock's Folder view order: folders, then M3U playlists, then songs
    '/mnt/mmc': [folder_line('folder', '/mnt/mmc/Alpha Band'), folder_line('folder', '/mnt/mmc/Beta'),
                 folder_line('folder', '/mnt/mmc/Long'), folder_line('folder', '/etc'),  # a path q2libd refuses
                 folder_line('m3u', '/mnt/mmc/Gone.m3u'), folder_line('m3u', '/mnt/mmc/.hidden/Bad.m3u'),
                 folder_line('m3u', '/mnt/mmc/Road Trip.m3u'), folder_song(3, 'Loose', 0, 65)],
    '/mnt/mmc/Alpha Band': [folder_song(1, 'Opening', 1, 200), folder_song(2, 'Second Song', 2, 3725)],
    '/mnt/mmc/Beta': [],
    '/mnt/mmc/Long': [folder_song(1000 + k, f'Track {k:03d}', k + 1, 120) for k in range(450)],
}

M3U_LISTS = {'/mnt/mmc/Road Trip.m3u': [folder_song(2, 'Second Song', 2, 3725), folder_song(1, 'Opening', 1, 200)]}


def folders_vamp(binary, work):
    """Home's Folders on Vamp OS (ui/page_folder.c): q2ui's own Folder view over Q2LIB/1's folder at the card's root,
    as today's Folders opens it (docs/internals.md#folder-entry): the service's rows in its order, folders and M3U
    playlists after the folder glyph with a chevron, songs by title with their track number's column and length
    (patch/song_rows.c folder_row); Centre opens a folder, plays the folder's songs from a song and opens Now Playing,
    and opens an M3U's songs in the file's order (Q2LIB/1's m3u; "Not on VampOS yet" only with no m3u in caps);
    Return climbs, then leaves for Home. With Folder Root set (Q2LIB/1's media
    kind=root, docs/internals.md#folder-root) it opens in that folder, Return climbing to the card's root; without one,
    or with media failing or the folder gone, at the card's root. A long folder is read 200 rows at a time; an empty
    folder is No Folders, a card with no root No SD Card, a refused path a toast."""
    good = True
    page = vamp_page('library')
    if page:
        block = page.split("Folder view of the stand-in card's", 1)[1].split('```conformance', 1)[1].split('```', 1)[0]
        asks = []  # each folder command of the transcript and the lines answering it
        for line in block.strip().splitlines():
            if line.startswith('> '):
                asks.append((line[2:], []))
            elif line.startswith('< ') and asks:
                asks[-1][1].append(line[2:])
        asks = [(t, out) for t, out in asks if t.startswith('folder ')]
        doc_tree = {urllib.parse.unquote(t.split(' ')[1]): out[:-1] for t, out in asks if out[-1:] == ['ok']}
        keys = lambda line: [w.split('=', 1)[0] for w in line.split(' ')]  # noqa: E731
        doc_song = next((o for _, out in asks for o in out if o.startswith('song ')), '')
        good &= check("The folder stand-in answers library.md's Folder view transcript (folder and song lines, err none, "
                      "err argument) and its song lines have the doc's fields in order",
                      bool(asks) and all(folder_answer(doc_tree)(t) == out for t, out in asks)
                      and keys(doc_song) == keys(folder_song(1, 'a', 1, 1))
                      and all(keys(o) == ['folder', 'name', 'path'] for _, out in asks for o in out if o.startswith('folder '))
                      and 'folder' in LIB_CAPS.split(), str(asks))
    else:
        print('  (no pinned Vamp OS docs here: the folder stand-in is not checked against library.md)')
    if page:
        block = page.split("and an M3U that is not there", 1)[1].split('```conformance', 1)[1].split('```', 1)[0]
        lines = [line for line in block.strip().splitlines() if line[:2] in ('> ', '< ')]
        m3us = [(lines[i][2:], lines[i + 1][2:]) for i in range(len(lines) - 1) if lines[i].startswith('> m3u ')]
        good &= check("The m3u stand-in answers library.md's (err none for no such file, err argument for a folder) and "
                      "caps name m3u", bool(m3us) and all(m3u_answer({})(t) == [o] for t, o in m3us) and 'm3u' in LIB_CAPS.split(),
                      str(m3us))
    lib = {'caps': [LIB_CAPS], 'folder': folder_answer(FOLDER_TREE), 'm3u': m3u_answer(M3U_LISTS)}
    titles = lambda out: [r.split('\t')[0] for r in out['rows']]  # noqa: E731
    root = ['Alpha Band', 'Beta', 'Long', 'etc', 'Gone.m3u', 'Bad.m3u', 'Road Trip.m3u', 'Loose']

    out = lib_walk(binary, work, ['Folders'], lib, icons=['folder'])
    lay = {r[0]: r for r in out['layout']}
    good &= check("Home's Folders asks Q2LIB/1 for the card's root, 200 rows at most, and lists its folders, then its M3U, "
                  "then its songs, in the service's order", titles(out) == root and out['lib'][-1:] == ['folder /mnt/mmc from=0 count=200'],
                  f"{titles(out)} {out['lib']}")
    good &= check("... a folder's and the M3U's names after the folder glyph (x 54), a song's in the track number's place "
                  "(x 50) with its length", all(float(lay[str(i)][1].split()[0]) == 54.0 for i in range(7))
                  and float(lay['7'][1].split()[0]) == 50.0 and lay['7'][-1] == '1:05', str(out['layout']))
    out = lib_walk(binary, work, ['Folders', 'Alpha Band'], lib, icons=['folder'])
    lay = {r[0]: r for r in out['layout']}
    good &= check("Centre on a folder opens it (its path percent-encoded): its songs by title, each length as Now Playing's",
                  titles(out) == ['Opening', 'Second Song'] and 'folder /mnt/mmc/Alpha%20Band from=0 count=200' in out['lib']
                  and [lay[k][-1] for k in ('0', '1')] == ['3:20', '1:02:05'], f"{titles(out)} {out['lib'][-1:]} {out['layout']}")
    out = lib_walk(binary, work, ['Folders', 'Alpha Band', 'Second Song'], lib)
    at = [i for i, x in enumerate(out['play']) if x.startswith('play ')]
    good &= check("Centre on a song plays the folder's songs from it (Q2PLAY/1 play 1 0 2 with their ids, from=folder: the "
                  "folder's name for Up Next's From) and opens Now Playing",
                  len(at) == 1 and out['play'][at[0]:at[0] + 3] == ['play 1 0 2 from=folder:Alpha%20Band', '1', '2']
                  and out['stats'].get('top') == 'now',
                  f"{out['play'][at[0]:at[0] + 3] if at else None} {out['stats'].get('top')}")
    out = lib_walk(binary, work, ['Folders', 'Alpha Band'], lib, then=['key return', 'rest'])
    back = titles(out)
    out = lib_walk(binary, work, ['Folders', 'Alpha Band'], lib, then=['key return', 'rest', 'key return', 'rest'])
    good &= check('Return climbs to the folder above, and from the root leaves for Home', back == root
                  and out['stats'].get('top') == 'home', f"{back} {out['stats'].get('top')}")
    root_at = dict(lib, media=['media kind=podcasts path=/mnt/mmc/Beta', 'media kind=root path=/mnt/mmc/Alpha%20Band', 'ok'])
    if page:
        good &= check("The media stand-in's Folder Root line is library.md's shape (media kind=root path=P)",
                      'media kind=root path=P' in page and 'media' in LIB_CAPS.split(), 'media kind=root path=P')
    out = lib_walk(binary, work, ['Folders'], root_at)
    asked = [x for x in out['lib'] if x.split(' ')[0] in ('media', 'folder')]
    good &= check("With Folder Root set (media's kind=root) Home's Folders opens in that folder: media asked, then the "
                  "card's root and the folder, its rows on top", titles(out) == ['Opening', 'Second Song']
                  and asked == ['media', 'folder /mnt/mmc from=0 count=200', 'folder /mnt/mmc/Alpha%20Band from=0 count=200'],
                  f"{titles(out)} {asked}")
    out = lib_walk(binary, work, ['Folders'], root_at, then=['key return', 'rest'])
    back = titles(out)
    out = lib_walk(binary, work, ['Folders'], root_at, then=['key return', 'rest', 'key return', 'rest'])
    good &= check("... Return climbs from it to the card's root, as today's, and from there leaves for Home", back == root
                  and out['stats'].get('top') == 'home', f"{back} {out['stats'].get('top')}")
    for name, media in (('no kind=root line', ['ok']), ('a failed media', ['err permission']),
                        ('a Folder Root gone since (err none)', ['media kind=root path=/mnt/mmc/Gone', 'ok'])):
        out = lib_walk(binary, work, ['Folders'], dict(lib, media=media))
        good &= check(f"With {name} Folders opens at the card's root, no toast", titles(out) == root
                      and not out['stats'].get('toast_text'), f"{titles(out)} {out['stats'].get('toast_text')}")
    out = lib_walk(binary, work, ['Library'], dict(media_lib(), media=['media kind=root path=/mnt/mmc/Alpha%20Band'] + media_lib()['media']))
    good &= check("The Library's Podcasts and Audiobooks rows still follow media with a kind=root line in it",
                  'Podcasts' in titles(out) and 'Audiobooks' in titles(out), titles(out))
    out = lib_walk(binary, work, ['Folders', 'Beta'], lib)
    good &= check('An empty folder is one greyed row, No Folders', titles(out) == ['No Folders'], titles(out))
    out = lib_walk(binary, work, ['Folders'], {'caps': [LIB_CAPS], 'folder': folder_answer({})})
    good &= check('With no card (err none for its root) the page says No SD Card', titles(out) == ['No SD Card'], titles(out))
    out = lib_walk(binary, work, ['Folders', 'Road Trip.m3u'], lib)
    good &= check("Centre on an M3U opens its songs in the file's order (Q2LIB/1 m3u, its path percent-encoded), drawn as "
                  "a folder's songs", titles(out) == ['Second Song', 'Opening']
                  and 'm3u /mnt/mmc/Road%20Trip.m3u from=0 count=200' in out['lib'], f"{titles(out)} {out['lib'][-1:]}")
    out = lib_walk(binary, work, ['Folders', 'Road Trip.m3u', 'Opening'], lib)
    at = [i for i, x in enumerate(out['play']) if x.startswith('play ')]
    good &= check("... and Centre on one of them plays the playlist from it (play 1 0 2 with its ids in its order, from= the "
                  "file's name)", len(at) == 1 and out['play'][at[0]:at[0] + 3] == ['play 1 0 2 from=folder:Road%20Trip.m3u', '2', '1']
                  and out['stats'].get('top') == 'now',
                  f"{out['play'][at[0]:at[0] + 3] if at else None} {out['stats'].get('top')}")
    no_m3u = dict(lib, caps=[LIB_CAPS.replace(' m3u', '')])
    for row, toast, over in (('etc', "Can't open the folder", lib), ('Gone.m3u', "Can't open the playlist", lib),
                             ('Bad.m3u', "Can't open the playlist", lib), ('Road Trip.m3u', 'Not on VampOS yet', no_m3u)):
        out = lib_walk(binary, work, ['Folders', row], over)
        good &= check(f'Centre on {row} toasts "{toast}" (err none, err argument, or no m3u in caps) and the folder stays',
                      titles(out) == root
                      and out['stats'].get('toast_text') == toast, f"{titles(out)} {out['stats'].get('toast_text')}")
    out = lib_walk(binary, work, ['Folders', 'Long'], lib)
    asked = [x for x in out['lib'] if x.startswith('folder /mnt/mmc/Long')]
    good &= check('A long folder is read 200 rows at a time, each next part asked once a whole one has come: all 450 rows',
                  asked == [f'folder /mnt/mmc/Long from={k} count=200' for k in (0, 200, 400)] and len(out['rows']) == 450
                  and titles(out)[449] == 'Track 449', f"{asked} {len(out['rows'])}")
    return good


def set_walk(binary, work, path, lib, ini, then=(), api=True):
    """lib_walk with q2ui's settings pipe (--ctl) and a config.ini of the text ini: Home, then the rows named by path
    opened in turn, each found by its label, then the lines then; the last page's rows, Q2LIB/1's lines, what went
    down the pipe and the stats. api False: today's Vamp, no services."""
    cfg = pathlib.Path(tempfile.mkdtemp(dir=work))/'config.ini'

    def start(d):
        cfg.write_text(ini)
        if not api:
            return
        (d/'vamp').mkdir()
        held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [NP_CAPS], 'now': [PLAY_IDLE + ' wait=0 down=0'],
                                                                'rating 0': ['err none']})
        held['lib'] = Service(d/'vamp/lib.sock', 'Q2LIB/1', {k: (v if callable(v) else list(v)) for k, v in lib.items()})
    lines = ['api', 'rest'] if api else ['rest']
    opts = ('--page', 'home', '--config', cfg) + (('--api-dir', '@vamp', '--api', 'auto') if api else ())
    for name in list(path) + [None]:
        held = {}
        tail = list(then) if name is None else []
        _, _, stats, (_, _, d), said = script(binary, work, 20, lines + (['api', 'rest'] if api else ['rest']) + tail + ['rows @rows.txt'],
                                              *opts, queue=True, ctl=True, before=start, code=None)
        out = {'rows': (d/'rows.txt').read_text().splitlines() if (d/'rows.txt').exists() else [], 'said': said, 'stats': stats,
               'lib': held['lib'].lines[1:] if held else []}
        for svc in held.values():
            svc.close()
        titles = [r.split('\t')[0] for r in out['rows']]
        if name is None or name not in titles:
            out['missing'] = name
            return out
        lines += [f'tick {titles.index(name)}', 'rest', 'run 1000', 'key centre'] + (['api', 'rest'] if api else ['rest'])
    return out


def folder_root_vamp(binary, work):
    """Settings > Playback > Library > Folders > Folder Root on Vamp OS, today's folder_root_row (patch/nav/
    rows_settings.c root_next, docs/internals.md#folder-root): Playback's Library row second, after EQ, as today's;
    Folder Root's value the saved folder ([Q2POD] FOLDERROOT) or Card; Centre steps to the card's next top-level folder
    after it, case aside, from Q2LIB/1's folder /mnt/mmc (dot-folders, an edge space and names the gate's pipe cannot
    carry left out), Card after the last, sent down q2ui's pipe as q2gate's set folderroot NAME (docs/gate.md), the row
    showing it at once; no card is Card, as today's; a failed listing toasts and sends nothing. On today's Vamp
    Playback is as before."""
    good = True
    gate = git('show', f'{vamp_pin()}:docs/gate.md').stdout if vamp_page('system') else ''
    if gate:
        good &= check("gate.md at the pin has Folder Root's words: set folderroot NAME, and bare for the card",
                      '`set folderroot NAME`, `set folderroot`' in gate, '')
    top = [folder_line('folder', f'/mnt/mmc/{n}') for n in ('Zed', 'alpha', 'Beta', '.dot', ' lead', 'trail ', 'x' * 70)]
    lib = {'caps': [LIB_CAPS], 'folder': folder_answer({'/mnt/mmc': top + [folder_line('m3u', '/mnt/mmc/Aaa.m3u'),
                                                                          folder_song(1, 'Song', 1, 60)]})}
    to = ['Settings', 'Playback']
    rows = lambda out: [r.split('\t')[0] for r in out['rows']]  # noqa: E731
    value = lambda out: [(r.split('\t') + [''])[1] for r in out['rows']][:1]  # noqa: E731
    out = set_walk(binary, work, to, lib, '')
    good &= check("On Vamp OS Playback's rows are today's whole page (PLAYSET_VAMP), Library second after EQ",
                  rows(out) == [r.split('\t')[0] for r in PLAYSET_VAMP], rows(out))
    out = set_walk(binary, work, to + ['Library'], lib, '')
    good &= check("... Library's row on Vamp OS is Folders", rows(out) == ['Folders'], rows(out))
    for ini, was, sent, now in (('[Q2POD]\nFOLDERROOT=Beta\n', 'Beta', 'set folderroot Zed', 'Zed'),
                                ('[Q2POD]\nFOLDERROOT=Zed\n', 'Zed', 'set folderroot', 'Card'),
                                ('[IPOD]\nLIGHT=0\n', 'Card', 'set folderroot alpha', 'alpha'),
                                ('[Q2POD]\nFOLDERROOT=Gone\n', 'Gone', 'set folderroot Zed', 'Zed')):
        out = set_walk(binary, work, to + ['Library', 'Folders'], lib, ini)
        good &= check(f'Folder Root reads {was} with FOLDERROOT {ini.split("=")[1].strip() if "FOLDERROOT" in ini else "unset"}',
                      rows(out) == ['Folder Root'] and value(out) == [was], str(out['rows']))
        out = set_walk(binary, work, to + ['Library', 'Folders'], lib, ini, then=['key centre', 'api', 'rest'])
        good &= check(f'... Centre asks the card\'s folders and sends "{sent}" down the pipe, the row reading {now}',
                      out['said'] == [sent] and 'folder /mnt/mmc from=0 count=500' in out['lib'] and value(out) == [now],
                      f"{out['said']} {out['lib'][-1:]} {out['rows']}")
    out = set_walk(binary, work, to + ['Library', 'Folders'], dict(lib, folder=folder_answer({})), '[Q2POD]\nFOLDERROOT=Beta\n',
                   then=['key centre', 'api', 'rest'])
    good &= check('With no card (err none) Centre sets Card, as today\'s', out['said'] == ['set folderroot'] and value(out) == ['Card'],
                  f"{out['said']} {out['rows']}")
    out = set_walk(binary, work, to + ['Library', 'Folders'], dict(lib, folder=lambda line: ['err permission']),
                   '[Q2POD]\nFOLDERROOT=Beta\n', then=['key centre', 'api', 'rest'])
    good &= check('A failed listing toasts "Can\'t open the folder", sends nothing and the row stays',
                  out['said'] == [] and value(out) == ['Beta'] and out['stats'].get('toast_text') == "Can't open the folder",
                  f"{out['said']} {out['rows']} {out['stats'].get('toast_text')}")
    out = set_walk(binary, work, to, lib, '', api=False)
    good &= check("On today's Vamp Playback is as before: no Library row (demo's Playback page has it)",
                  rows(out) == ['EQ', 'Gapless', 'Smart Crossfade', 'Sleep Timer', 'More Playback Settings'], rows(out))
    return good


def media_lib():  # Q2LIB/1's media and the two folders it names
    return {'caps': [LIB_CAPS], 'media': ['media kind=podcasts path=/mnt/mmc/podcasts', 'media kind=audiobooks path=/mnt/mmc/AUDIOBOOKS', 'ok'],
            'folder': folder_answer({'/mnt/mmc/podcasts': [folder_line('folder', '/mnt/mmc/podcasts/Show One'),
                                                           folder_song(4, 'Episode 1', 1, 1800)],
                                     '/mnt/mmc/AUDIOBOOKS': [folder_song(5, 'Chapter 1', 1, 3600)]})}


def media_folders_vamp(binary, work):
    """The Library's Podcasts and Audiobooks on Vamp OS open their folder in q2ui's Folder view (ui/page_folder.c), as
    today's media_click opens Folder view at it: Q2LIB/1's folder on the path media named; Return goes back to the
    Library; a folder gone since (err none) toasts "No Podcasts folder on the card", as today's."""
    good = True
    titles = lambda out: [r.split('\t')[0] for r in out['rows']]  # noqa: E731
    for row, path, want in (('Podcasts', '/mnt/mmc/podcasts', ['Show One', 'Episode 1']),
                            ('Audiobooks', '/mnt/mmc/AUDIOBOOKS', ['Chapter 1'])):
        out = lib_walk(binary, work, ['Library', row], media_lib())
        good &= check(f"Centre on {row} opens Folder view at the folder media named ({path}): its rows",
                      titles(out) == want and f'folder {path} from=0 count=200' in out['lib'], f"{titles(out)} {out['lib'][-2:]}")
        out = lib_walk(binary, work, ['Library', row], media_lib(), then=['key return', 'rest'])
        good &= check(f'... Return from it goes back to the Library', row in titles(out) and 'Songs' in titles(out), titles(out))
        gone = dict(media_lib(), folder=folder_answer({}))
        out = lib_walk(binary, work, ['Library', row], gone)
        toast = f'No {row} folder on the card'
        good &= check(f'... with the folder gone since (err none) it toasts "{toast}" and the Library stays',
                      out['stats'].get('toast_text') == toast and row in titles(out), f"{out['stats'].get('toast_text')} {titles(out)}")
    return good


def decade_answer(decades, albums):
    """A stand-in Q2LIB/1's `decades` and `albums decade=D [from=N] [count=N]` (library.md): decades the lines given;
    albums decade=D a decade's album lines, paged, err argument for a D that is not a whole decade"""
    def answer(line):
        if line == 'decades':
            return decades + ['ok']
        opts = dict(w.split('=', 1) for w in line.split(' ')[1:] if '=' in w)
        if 'decade' not in opts:
            return ['ok']
        d = int(opts['decade'])
        if d % 10:
            return ['err argument']
        at, n = int(opts.get('from', 0)), int(opts.get('count', 1 << 30))
        return albums.get(d, [])[at:at + n] + ['ok']
    return answer


def decade_songs_answer(by):
    """A stand-in Q2LIB/1's `songs decade=D [from=N] [count=N]` (library.md): a decade's song lines from by, paged (100
    when count is not given, 500 at most), err argument for a D that is not a whole decade or with another filter"""
    def answer(line):
        opts = dict(w.split('=', 1) for w in line.split(' ')[1:] if '=' in w)
        if 'decade' not in opts:
            return ['ok']  # another songs listing: none here
        if set(opts) - {'decade', 'from', 'count'} or int(opts['decade']) % 10:
            return ['err argument']
        at, n = int(opts.get('from', 0)), min(int(opts.get('count', 100)), 500)
        return by.get(int(opts['decade']), [])[at:at + n] + ['ok']
    return answer


def most_played_vamp(binary, work):
    """Library > Most Played on Vamp OS (ui/page_mostplayed.c), today's most_played (patch/library_lists.c) over
    Q2PLAY/1's plays (docs/platform/playback.md): a row a song in plays' order, titled from the library, "Artist · N
    plays" under it ("1 play", the count alone with no artist), a song q2ui's library lacks left out; a server song
    whose played line ends away=1 dimmed (no song asked of Q2LIB/1 for it) and still selectable, Centre on it "Not available offline"; Centre on another
    plays the list from it; No Plays Yet when nothing is counted; a failed plays toasts; without plays in caps,
    demo's page as before; today's Vamp opens demo's mostplayed_page."""
    good = True
    server = 0x40000000  # ui/q2ui.h LIB_SERVER_ID: a server song's id
    cat = pathlib.Path(tempfile.mkdtemp(dir=work))/'catalogue.db'
    with sqlite3.connect(cat) as db:
        db.execute('create table servertable(id integer, name, songer, album, track integer, fileurl, time integer, time_end integer, '
                   'style, time_create integer)')
        db.execute("insert into servertable values (?, 'Server Song', 'Sam', 'Live', 1, 'http://server/0', 200, 0, '', 0)", (server,))
    held = {}
    names = {}

    def start(plays, caps=NP_CAPS, away=True, now=PLAY_IDLE):
        def svc(d):
            (d/'vamp').mkdir()
            with sqlite3.connect(d/'library.db') as db:
                db.execute("update songtable set songer = '' where id = 7")
                names.update({i: (t, a) for i, t, a in db.execute('select id, name, songer from songtable where id in (3, 7)')})
            told = [x + ' away=1' if away and x.startswith(f'played id={server} ') else x for x in plays]
            held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [caps], 'now': [now], 'plays': told}, threads=True)
            # the song line Q2LIB/1 would give says nothing of away: a row dimmed is the played line's say
            line = (f'song id={server} title=Server%20Song artist=Sam albumartist=Sam album=Live genre= composer= year=0 track=1 '
                    f'disc=1 time=200 source=subsonic')
            held['lib'] = Service(d/'vamp/lib.sock', 'Q2LIB/1', {'caps': [LIB_CAPS], f'song {server}': [line]})
        return svc

    def run(lines, plays, api=True, code=0, **kw):
        held.clear()
        opts = ('--api-dir', '@vamp', '--catalogue', cat) if api else ('--catalogue', cat)
        try:
            trace, _, stats, (_, _, d) = script(binary, work, 60, lines, '--page', 'home', *opts, code=code, queue=True,
                                                before=start(plays, **kw))
            return trace, stats, d, list(held['play'].lines) if held else [], list(held['lib'].lines) if held else []
        finally:
            for s in held.values():
                s.close()

    def dumped(d, name):
        return (d/name).read_text().splitlines() if (d/name).exists() else []

    def to(label, rows):
        return [f'tick {[r.split(chr(9))[0] for r in rows].index(label)}', 'rest']

    counted = ['played id=3 plays=12', f'played id={server} plays=5', 'played id=7 plays=1', 'played id=999999 plays=1', 'ok']
    lead = ['api', 'rest']
    try:
        _, _, d, _, _ = run(lead + ['rows @home.txt'], counted)
        lead += to('Library', dumped(d, 'home.txt')) + ['key centre', 'rest']
        _, _, d, _, _ = run(lead + ['rows @lib.txt'], counted)
        lead += to('Most Played', dumped(d, 'lib.txt')) + ['key centre', 'api', 'rest']
    except (RuntimeError, ValueError) as e:
        return check("On Vamp OS Home > Library > Most Played is reached by its rows' titles", False, str(e))

    trace, stats, d, said, asked = run(lead + ['rows @rows.txt', 'subs @subs.txt'], counted)
    want = [names[3][0], 'Server Song', names[7][0]]
    subs = [f'{names[3][1]} · 12 plays', 'Sam · 5 plays', '1 play']
    good &= check("Most Played is q2ui's own: plays asked of Q2PLAY/1, a row a song in its order titled from the library, "
                  '"Artist · 12 plays" under it, "1 play" alone with no artist, an id the library lacks left out, no toast',
                  dumped(d, 'rows.txt') == want and dumped(d, 'subs.txt') == subs and 'plays' in said and not stats.get('toast_text'),
                  f"{dumped(d, 'rows.txt')} {dumped(d, 'subs.txt')} {stats.get('toast_text')!r}")
    dim = [t.get('dim') for t in trace if 'dim' in t]
    good &= check("The server row whose played line ends away=1 is dimmed, the card rows not, and no song is asked of Q2LIB/1",
                  not [x for x in asked if x.startswith('song')] and dim[-1:] == [2], f'{asked} {dim[-1:]}')
    trace, stats, d, said, _ = run(lead + ['rows @rows.txt'], counted, away=False)
    dim = [t.get('dim') for t in trace if 'dim' in t]
    good &= check('... and with no away=1 nothing is dimmed', dim[-1:] == [0], str(dim[-1:]))
    playing = PLAY_IDLE.replace('state=0', 'state=1').replace('id=0', 'id=7')  # Home then has its Playing row: walked again
    _, _, d, _, _ = run(['api', 'rest', 'rows @home.txt'], counted, now=playing)
    walk = ['api', 'rest'] + to('Library', dumped(d, 'home.txt')) + ['key centre', 'rest']
    _, _, d, _, _ = run(walk + ['rows @lib.txt'], counted, now=playing)
    walk += to('Most Played', dumped(d, 'lib.txt')) + ['key centre', 'api', 'rest']
    _, _, d, _, _ = run(walk + ['layout @lay.txt'], counted, now=playing)
    bars = [float(r.split('\t')[4]) for r in dumped(d, 'lay.txt')]
    good &= check("The playing song's row is marked, its bars at the right, as today's playing_mark: the third row's alone",
                  len(bars) >= 3 and bars[2] > 0 and bars[0] == bars[1] == 0, str(bars))
    trace, stats, d, said, _ = run(lead + ['tick 1', 'rest', 'key centre', 'run 200'], counted)
    good &= check('Centre on the dimmed row toasts "Not available offline" and plays nothing, the row still selected',
                  stats.get('toast_text') == 'Not available offline' and not any(x.startswith('play ') for x in said)
                  and trace[-1]['sel'] == 1, f"{stats.get('toast_text')!r} {said} {trace[-1]['sel'] if trace else None}")
    trace, stats, d, said, _ = run(lead + ['tick 2', 'rest', 'key centre', 'run 200'], counted)
    head = 'play 2 0 3 from=page:Most%20Played'
    played = said[said.index(head):][:4] if head in said else said
    good &= check('Centre on a song plays the whole list from it, the away server song too, as q2playd drops what cannot '
                  'play (play 2 0 3, the ids in its order, from=page:Most Played) and opens Now Playing',
                  played == [head, '3', str(server), '7'] and stats.get('top') == 'now', f"{played} {stats.get('top')}")
    _, stats, d, said, _ = run(lead + ['rows @rows.txt', 'subs @subs.txt'], ['ok'])
    good &= check('Nothing counted: one greyed row, No Plays Yet, "Your most played songs show up here" under it',
                  dumped(d, 'rows.txt') == ['No Plays Yet'] and dumped(d, 'subs.txt') == ['Your most played songs show up here'],
                  f"{dumped(d, 'rows.txt')} {dumped(d, 'subs.txt')}")
    _, stats, d, said, _ = run(lead + ['rows @rows.txt'], ['err plays count=0'])
    good &= check('A failed plays toasts "Most Played unavailable" and the Library stays',
                  stats.get('toast_text') == 'Most Played unavailable' and 'Most Played' in [r.split('\t')[0] for r in dumped(d, 'rows.txt')],
                  f"{stats.get('toast_text')!r}")
    _, stats, d, said, _ = run(lead + ['rows @rows.txt'], counted, caps=NP_CAPS.replace(' plays', ''))
    good &= check("Without plays in Q2PLAY/1's caps the row is demo's page, as before: Not on VampOS yet, nothing asked",
                  stats.get('toast_text') == 'Not on VampOS yet' and 'plays' not in said, f"{stats.get('toast_text')!r} {said}")
    try:
        _, _, d, _, _ = run(['rest', 'rows @home.txt'], counted, api=False)
        today = ['rest'] + to('Library', dumped(d, 'home.txt')) + ['key centre', 'rest']
        _, _, d, _, _ = run(today + ['rows @lib.txt'], counted, api=False)
        _, _, d, _, _ = run(today + to('Most Played', dumped(d, 'lib.txt')) + ['key centre', 'rest'], counted, api=False, code=3)
        asked = (d/'ask').read_text().strip() if (d/'ask').exists() else ''
    except (RuntimeError, ValueError) as e:
        asked = str(e)
    good &= check("On today's Vamp Most Played is still demo's page (ask mostplayed_page, exit 3)", asked == 'mostplayed_page', repr(asked))
    return good


class PlayQueue:
    """A Q2PLAY/1 stand-in's queue, as docs/platform/playback.md's queue rows and its Up Next transcript (at
    test/vamp_docs.pin) have it: play AT 0 N and queue next|last N load and fill it, queue list FROM N lists places
    FROM to FROM+N-1 under its queue at= total= next= wrap= from= head (the last play's from=, and with mode's Repeat All
    in order one lap more, places 0 to at= again=1), queue move, remove, play and clear edit it with that page's errs,
    and each change sends a now line to the connection that asked for watch. Order only (no Shuffle's history).
    refuse: commands (their first two words) answered err as playback.md words it; nooutput: queue play is err
    nooutput; advance: the first queue list answered, the song after the playing one plays (a song's end), its now
    sent to the watch before the answer. shuffle: now's shuffle= (the places before at= are then the songs it played)."""

    def __init__(self, ids=(), at=0, nxt=0, refuse=(), nooutput=False, advance=False, titles=None, shuffle=0, liked=(), paths=None):
        self.q, self.at, self.next, self.shuffle = list(ids), at, nxt, shuffle
        self.refuse, self.nooutput, self.advance, self.titles = set(refuse), nooutput, advance, titles or {}
        self.svc, self.lists, self.liked = None, 0, set(liked)
        self.repeat, self.src = 0, ''  # mode's repeat (2 All); the last play's from=, as it sent it
        self.paths = paths or {}  # place -> card path: a song queued by its path (`id=0 path=PATH` in queue list, now's id=0)

    def rating(self, line):
        """playback.md's rating ID: no stars, liked as like last set it"""
        song = int(line.split()[1])
        return [f'rating id={song} stars=0 liked={int(song in self.liked)}']

    def like(self, line):
        """playback.md's like L ID"""
        _, on, song = line.split()
        (self.liked.add if on == '1' else self.liked.discard)(int(song))
        return ['ok']

    def now(self):
        song = 0 if self.at in self.paths else self.q[self.at] if self.at < len(self.q) else 0
        title = urllib.parse.quote(self.titles.get(song, ''), safe='')
        return np_now(id=song, title=title, state=1 if self.q else 0, shuffle=self.shuffle)

    def changed(self):
        if self.svc:
            self.svc.watch(self.now())

    def answer(self, line):
        w = line.split(' ')
        ids = [int(x) if x.isdigit() else x for x in self.svc.ids] if self.svc else []
        if ' '.join(w[:2]) in self.refuse:
            return [f'err {line}']
        if w[0] == 'play':
            self.q, self.at, self.next = ids, int(w[1]), 0
            self.src = w[4][5:] if len(w) > 4 and w[4].startswith('from=') else ''
            self.changed()
            return ['ok']
        if w[0] == 'mode':  # mode SHUFFLE REPEAT, -1 leaving either
            if w[1] != '-1':
                self.shuffle = int(w[1])
            if w[2] != '-1':
                self.repeat = int(w[2])
            return ['ok']
        op = w[1] if len(w) > 1 else ''
        if op in ('next', 'last'):
            if not self.q:
                self.q, self.at = ids, 0
            else:
                where = self.at + 1 + (0 if op == 'next' else self.next)
                self.q[where:where] = ids
                self.next = min(64, self.next + len(ids))
            self.changed()
            return ['ok']
        if op == 'list':
            frm, n = int(w[2]), int(w[3])
            if n < 1 or n > 500 or frm < 0:
                return [f'err {line}']
            wrap = int(bool(self.q) and self.repeat == 2 and not self.shuffle)
            out = [f'queue at={self.at} total={len(self.q)} next={self.next} wrap={wrap} from={self.src}' if self.q
                   else 'queue at=0 total=0 next=0 wrap=0 from=']
            places = len(self.q) + (self.at + 1 if wrap else 0)  # the lap: places 0 to at= once more, past the end
            out += [f'song pos={p % len(self.q)} ' + (f'id=0 path={urllib.parse.quote(self.paths[p % len(self.q)], safe="/")}'
                                                      if p % len(self.q) in self.paths else f'id={self.q[p % len(self.q)]}')
                    + (' again=1' if p >= len(self.q) else '') for p in range(frm, min(frm + n, places))] + ['ok']
            self.lists += 1
            if self.advance and self.lists == 1 and self.at + 1 < len(self.q):
                self.at, self.next = self.at + 1, max(0, self.next - 1)
                self.changed()
            return out
        if op == 'move':
            a, b = int(w[2]), int(w[3])
            if not (0 <= a < self.next and 0 <= b < self.next):
                return [f'err {line}']
            song = self.q.pop(self.at + 1 + a)
            self.q.insert(self.at + 1 + b, song)
            self.changed()
            return ['ok']
        if op == 'remove':
            p = int(w[2])
            if p == self.at or not 0 <= p < len(self.q):
                return [f'err {line}']
            self.q.pop(p)
            if p < self.at:
                self.at -= 1
            elif p <= self.at + self.next:
                self.next -= 1
            self.changed()
            return ['ok']
        if op == 'play':
            p = int(w[2])
            if self.nooutput:
                return ['err nooutput']
            if not 0 <= p < len(self.q):
                return [f'err {line}']
            if p != self.at:
                if self.at < p <= self.at + self.next:  # from Playing Next: to the place after the one playing, then on
                    self.q.insert(self.at + 1, self.q.pop(p))
                    self.at, self.next = self.at + 1, self.next - 1
                else:  # in order a pick outside it ends Playing Next, its songs where they stand
                    self.at, self.next = p, 0
            self.changed()
            return ['ok']
        if op == 'clear':
            del self.q[self.at + 1:self.at + 1 + self.next]
            self.next = 0
            self.changed()
            return ['ok']
        return ['ok']

    def service(self, path, caps=None):
        """The stand-in on path: the hello, caps, now, rating and like, and the queue's words through answer"""
        self.svc = Service(path, 'Q2PLAY/1', {'caps': [caps or NP_CAPS], 'now': lambda line: [self.now()],
                                              'rating 0': ['err none'], 'rating': self.rating, 'like': self.like,
                                              'play': self.answer, 'queue': self.answer, 'mode': self.answer},
                           threads=True)
        return self.svc


def up_next_doc(work):
    """The PlayQueue stand-in against playback.md's Up Next transcript at the pin (every line it answers, exactly) and
    the caps line's queue words"""
    page = vamp_page('playback')
    if not page:
        print('  (no pinned Vamp OS docs here: the Up Next stand-in is not checked against playback.md)')
        return True
    blocks = [b for b in transcripts(page) if any(k == '>' and t.startswith('queue list') for k, t in b)]
    d = pathlib.Path(tempfile.mkdtemp(dir=work))
    model = PlayQueue()
    svc = model.service(d/'play.sock')
    try:
        failed = [replay(d/'play.sock', b) for b in blocks]
    finally:
        svc.close()
    said = [text for b in transcripts(page) for kind, text in b if kind == '<']
    words = {'queue-list', 'queue-move', 'queue-remove', 'queue-play', 'queue-clear'}
    return check("The Q2PLAY/1 queue stand-in answers playback.md's Up Next transcript line for line, and the stand-in's "
                 'caps are its caps line with the five queue words', len(blocks) == 1 and failed == [''] and NP_CAPS in said
                 and words <= set(NP_CAPS.split()), f'{len(blocks)} {failed}')


def bump_arrows(pic):
    """The bump arrows in a picture of Up Next: the middle rows of each run of grey ink (Text Tertiary, unselected)
    where the arrow stands, 8 px left of the right column (patch/upnext.c upnext_paint: x 331 to 346)"""
    ys = [y for y in range(BAR_H, H) if pic and sum(1 for x in range(331, 347) if len(set(pic.at(x, y))) == 1 and pic.at(x, y)[0] >= 60) >= 4]
    runs = []
    for y in ys:
        if runs and y == runs[-1][-1] + 1:
            runs[-1].append(y)
        else:
            runs.append([y])
    return [(r[0] + r[-1]) // 2 for r in runs]


def up_next_source(run, into, t, shots):
    """Up Next's From heading, Repeat All's lap and the bump mark (playback.md's queue list head, from= and wrap=, and
    queue move at the pin; patch/upnext.c upnext_paint and un_bump for the look)"""
    good = True
    model = PlayQueue(nxt=2)
    model.src = 'album:First%20Light'
    _, _, rows, _, _ = run(model, into + ['rows @un.txt'])
    good &= check('A queue whose play said from=album:First%20Light heads its rest "From First Light", as today\'s "From '
                  '<source>"', rows('un.txt') == [t[0], 'Playing Next\tClear', t[1], t[2], 'From First Light'] + t[3:],
                  str(rows('un.txt')))
    model = PlayQueue(nxt=2)
    model.src = 'page:'
    _, _, rows, _, _ = run(model, into + ['rows @un.txt'])
    good &= check('... and one whose from= names no NAME (from=page:) heads it "Next in Queue", as a queue no play named',
                  rows('un.txt')[4:5] == ['Next in Queue'], str(rows('un.txt')))
    model = PlayQueue(at=2)
    model.repeat = 2  # Repeat All in order: wrap=1, places 0 to 2 listed again (again=1) past the queue's end
    _, _, rows, asked, _ = run(model, into + ['rows @un.txt'])
    good &= check("Under Repeat All the rows go on past the queue's end with its first places to the playing song's, "
                  "as today's plain_upcoming", rows('un.txt') == [t[2], 'Next in Queue'] + t[3:] + t[:3], str(rows('un.txt')))
    model = PlayQueue(at=2)
    model.repeat = 2
    _, stats, _, asked, _ = run(model, into + ['tick 6', 'rest', 'key centre', 'rest', 'api', 'rest'])
    good &= check("... and Centre on the lap's second row plays its place in the queue (queue play 1)",
                  [a for a in asked if not a.startswith('queue list')] == ['queue play 1'], str(asked))
    # the bump mark: an arrow on each Playing Next song past the first, none on the first nor on the rest
    trace, _, _, _, _ = run(PlayQueue(nxt=3), into + ['run 600', 'shot @arrows.ppm'])
    arrows = bump_arrows(shots.get('arrows'))
    good &= check("Playing Next's songs past the first have the bump arrow, Text Tertiary at the right column (today's "
                  'upnext_paint): rows 3 and 4, not row 2 (its first) nor the rest', bool(trace) and trace[-1].get('bump') == 0b11000
                  and len(arrows) == 2, f"{trace[-1:] and trace[-1].get('bump')} {arrows}")
    # a tap on an arrow bumps that song (queue move K 0) and does not play it; its ok edges Playing Next's first row
    # in the accent a moment (UN_FRESH_MS 700). The first arrow's: the second's row runs past the list's foot (y 282),
    # where a finger lands on no row
    if len(arrows) == 2:
        trace, stats, rows, asked, _ = run(PlayQueue(nxt=3), into + ['run 600', f'touch 339 {arrows[0]}', 'run 50', 'lift', 'rest', 'api',
                                                                     'rest', 'api', 'run 100', 'shot @edge.ppm', 'rows @un.txt',
                                                                     'run 1000', 'shot @after.ppm'])
        edge, after = shots.get('edge'), shots.get('after')
        lit = lambda pic: [y for y in range(BAR_H, H) if pic and all(pic.platter(x, y) for x in (16, 17, 18))  # noqa: E731
                           and not pic.platter(22, y)]
        moved = [a for a in asked if not a.startswith('queue list')]
        good &= check('A tap on the first arrow sends queue move 1 0 once, nothing played, and the rows list again with '
                      'that song first in Playing Next', moved == ['queue move 1 0'] and stats.get('top') == 'upnext'
                      and rows('un.txt')[2:5] == [t[2], t[1], t[3]], f"{moved} {stats.get('top')} {rows('un.txt')}")
        good &= check("... its ok edges Playing Next's first row in the accent, 3 px at x 16, a moment (gone a second "
                      'later), as un_bump', 30 <= len(lit(edge)) <= 42 and not lit(after) and trace[-1].get('edge') == -1,
                      f'{len(lit(edge))} lit rows, after {len(lit(after))}, {trace[-1:]}')
    return good


def up_next(binary, work):
    """Up Next on Vamp OS (ui/page_upnext.c, today's patch/upnext.c) over Q2PLAY/1's queue words (playback.md's Up
    Next at the pin), against the PlayQueue stand-in: More's Queue row, first, while caps name queue-list; its rows the
    playing song (never selected), Playing Next's heading with its Clear pill (one wheel stop, lit alone), its songs,
    Next in Queue and the rest, titled from the library;
    Centre on a song sends queue play POS once and closes onto Now Playing, err nooutput staying with no toast of
    q2ui's; Clear sends queue clear; a song's held menu, today's rows for a payload page's song (Play Next and Play Last
    sending queue next|last 1 and the id, Add to On-The-Go toasting "Not on VampOS yet", Add to Playlist's picker,
    Favorite or Unfavorite by rating ID with like L ID, Go to Album, Go to Folder by about ID, Move, Remove from Queue as
    the danger card's row); Remove sends queue remove POS, its err "Queue unchanged"; Play/Pause held bumps a Playing Next song past the first (queue move K 0); Move lifts the row and
    Centre puts it down with queue move FROM TO, a finger meanwhile only scrolling (no tap, the card kept); a watch's now lists again; the places asked 100 at a time."""
    good = up_next_doc(work)
    held = ['api', 'rest', 'down centre', 'hold centre', 'rest', 'api', 'run 50', 'rest']
    names, shots, libsaid, album_of, album_songs = {}, {}, [], {}, {}
    # Q2LIB/1's about (library.md: one about line), a card song's file under /mnt/mmc/Music/Ann/First
    about = lambda line: [f'about id={line.split()[1]} path=/mnt/mmc/Music/Ann/First/{line.split()[1]}%20Song.flac '  # noqa: E731
                          'format=flac bits=16 rate=44100 kbps=900 size=1000 copy=']

    def run(model, lines, caps=NP_CAPS, config=None):
        box = {}
        shots.clear()
        libsaid.clear()

        def start(d):
            (d/'vamp').mkdir()
            if config is not None:
                (d/'config.ini').write_text(config)
            with sqlite3.connect(d/'library.db') as db:
                names.update({i: t for i, t in db.execute('select id, name from songtable')})
                for i, al in db.execute('select id, album from songtable'):
                    album_of[i] = al
                    album_songs.setdefault(al, set()).add(names[i])
            model.titles = names
            if not model.q:
                model.q = sorted(names)[:8]
            png(d/'oled_bump_w.png', 16, 16, (255, 255, 255))  # the bump arrow's glyph (tools/art.py BUMP_PX), inked as drawn
            box['play'] = model.service(d/'vamp/play.sock', caps)
            box['lib'] = Service(d/'vamp/lib.sock', 'Q2LIB/1', {'caps': [LIB_CAPS], 'about': about, 'playlists': LIB_PLAYLISTS},
                                 threads=True)
        try:
            trace, pics, stats, (_, _, d) = script(binary, work, 20, lines, '--page', 'now', '--api-dir', '@vamp', queue=True,
                                                   now=PLAY_FILE, before=start, code=None)
            shots.update(pics)
            rows = lambda f: (d/f).read_text().splitlines() if (d/f).exists() else []  # noqa: E731
            said = list(box['play'].lines)
            libsaid.extend(box['lib'].lines)
            return trace, stats, rows, [x for x in said if x.startswith('queue')], said
        finally:
            for s in box.values():
                s.close()

    _, _, rows, _, _ = run(PlayQueue(nxt=2), held + ['rows @more.txt'])
    more = [r.split('\t')[0] for r in rows('more.txt')]
    good &= check("More has Queue, today's Queue row, first (under AirPlay alone) while Q2PLAY/1's caps name queue-list, "
                  "and Speed after it", 'Queue' in more and 'Speed' in more and
                  more.index('Queue') == (1 if more[:1] == ['AirPlay'] else 0) and more.index('Speed') > more.index('Queue'),
                  str(more))
    _, _, rows, _, _ = run(PlayQueue(nxt=2), held + ['rows @more.txt'], caps=NP_CAPS.replace(' queue-list', ''))
    good &= check('... and none without queue-list', 'Queue' not in [r.split('\t')[0] for r in rows('more.txt')],
                  str(rows('more.txt')))
    if 'Queue' not in more:
        return good
    into = held + [f'tick {more.index("Queue")}', 'rest', 'run 1000', 'key centre', 'rest', 'api', 'rest', 'api', 'rest']

    # the queue: eight songs, the first playing, the next two Playing Next
    model = PlayQueue(nxt=2)
    trace, stats, rows, asked, said = run(model, into + ['rows @un.txt', 'subs @subs.txt'])
    ids = sorted(names)[:8]
    t = [names[i] for i in ids]
    want = [t[0], 'Playing Next\tClear', t[1], t[2], 'Next in Queue'] + t[3:]
    good &= check('Queue opens Up Next: queue list 0 100 asked once, its rows the playing song, Playing Next with Clear, '
                  'its two songs, Next in Queue and the other five, titled from the library',
                  rows('un.txt') == want and asked == ['queue list 0 100'] and stats.get('top') == 'upnext',
                  f"{rows('un.txt')} {asked} {stats.get('top')}")
    # a song queued by its path (playback.md's An app's queue): `id=0 path=PATH`, drawn by its file name
    model = PlayQueue(nxt=2, paths={2: '/mnt/mmc/.navi/Downloads/The Long Title.flac', 5: '/mnt/mmc/Other/No Ext'})
    _, _, rows, asked, _ = run(model, into + ['rows @un.txt'])
    with_paths = [t[0], 'Playing Next\tClear', t[1], 'The Long Title', 'Next in Queue', t[3], t[4], 'No Ext', t[6], t[7]]
    good &= check("A song queued by its path (`id=0 path=...`) is drawn by its file name without the extension (a name with "
                  'none whole), with no artist, among the library songs', rows('un.txt') == with_paths, f"{rows('un.txt')}")
    opened = trace[-1]['sel'] if trace else None
    trace, _, _, _, _ = run(PlayQueue(nxt=2), into + ['tick -1', 'rest'])
    good &= check('... opened on the first row after the playing song (Playing Next\'s), and a tick up stays there: the '
                  'playing song is never selected', opened == 1 and bool(trace) and trace[-1]['sel'] == 1,
                  f"{opened} {trace[-1]['sel'] if trace else None}")
    # Clear is today's pill on Playing Next's heading (patch/upnext.c UN_PILL_*): 22 px tall, its right end 16 px in from
    # the screen's right, lit in the accent alone while the wheel is on it (no platter across the row), and at rest
    # Raised 2 behind its word
    run(PlayQueue(nxt=2), into + ['run 600', 'shot @lit.ppm', 'tick 1', 'rest', 'run 600', 'shot @rest.ppm'])
    lit, rest = shots.get('lit'), shots.get('rest')
    lit_ys = [y for y in range(H) if lit and sum(lit.platter(x, y) for x in range(290, W)) >= 30]
    mid = lit_ys[len(lit_ys) // 2] if lit_ys else 0
    ends = [x for x in range(290, W) if lit and lit.platter(x, mid)]
    wide = [y for y in lit_ys if sum(lit.platter(x, y) for x in range(24, 280))]
    good &= check('Clear lit: a pill 21 to 23 px tall ending at x 358 (16 px from the right), 40 to 80 px wide, no accent '
                  'across the rest of its row', bool(lit_ys) and 21 <= len(lit_ys) <= 23 and lit_ys == list(range(lit_ys[0], lit_ys[-1] + 1))
                  and ends[-1:] in ([357], [358]) and 40 <= ends[-1] - ends[0] + 1 <= 80 and not wide,
                  f"rows {lit_ys[:1]}..{lit_ys[-1:]} ({len(lit_ys)}) x {ends[:1]}..{ends[-1:]} wide {len(wide)}")
    grey = [x for x in range(290, W) if rest and all(abs(a - b) <= 8 for a, b in zip(rest.at(x, mid), (0x2c, 0x2c, 0x2e)))]
    good &= check('... at rest (the wheel a row on): Raised 2 (#2C2C2E) behind Clear on that row, no platter there',
                  bool(rest) and len(grey) >= 15 and sum(rest.platter(x, mid) for x in range(290, W)) < 30,
                  f'{len(grey)} grey px at y {mid}')
    trace, _, rows, asked, _ = run(PlayQueue(at=3, shuffle=1), into + ['rows @un.txt'])
    good &= check('Under Shuffle the songs it played stand above the playing song, most recent last, and the list opens on '
                  'the first row after it', rows('un.txt') == t[:4] + ['Next in Queue'] + t[4:] and asked == ['queue list 0 100']
                  and bool(trace) and trace[-1]['sel'] == 5, f"{rows('un.txt')} {asked} {trace[-1:]}")
    good &= up_next_source(run, into, t, shots)
    stop = lambda label: [r.split('\t')[0] for r in want].index(label)  # noqa: E731
    # the playing song is the first row, never a stop: from the opening selection (row 1) each tick is one row on,
    # Next in Queue's heading passed over
    def ticks(label):
        n = stop(label) - 1
        return n - (1 if stop(label) > stop('Next in Queue') else 0)

    trace, stats, rows, asked, said = run(PlayQueue(nxt=2), into + [f'tick {ticks(t[5])}', 'rest', 'key centre', 'rest', 'api', 'rest'])
    good &= check(f'Centre on {t[5]} (place 5) sends queue play 5 once and Up Next closes onto Now Playing',
                  [a for a in asked if not a.startswith('queue list')] == ['queue play 5'] and stats.get('top') == 'now',
                  f"{asked} {stats.get('top')}")
    trace, stats, rows, asked, said = run(PlayQueue(nxt=2, nooutput=True),
                                    into + [f'tick {ticks(t[5])}', 'rest', 'key centre', 'rest', 'api', 'rest'])
    good &= check('... with nothing to play to (err nooutput) Up Next stays and q2ui toasts nothing of its own',
                  [a for a in asked if not a.startswith('queue list')] == ['queue play 5'] and stats.get('top') == 'upnext'
                  and not stats.get('toast_text'), f"{asked} {stats.get('top')} {stats.get('toast_text')!r}")
    trace, stats, rows, asked, said = run(PlayQueue(nxt=2), into + ['key centre', 'rest', 'api', 'rest', 'api', 'rest', 'rows @un.txt'])
    good &= check('Centre on Playing Next\'s row (Clear) sends queue clear once, no confirm, and lists again: Playing Next '
                  'gone, the rest after the playing song',
                  [a for a in asked if not a.startswith('queue list')] == ['queue clear'] and asked[-1].startswith('queue list')
                  and rows('un.txt') == [t[0], 'Next in Queue'] + t[3:], f"{asked} {rows('un.txt')}")
    # Centre held on a song: today's menu for a payload page's song (patch/nav/hold_menu.c qm_open, qm_song_hold, as
    # the pooled emulator shows it on today's Up Next): Add to On-The-Go while [Q2POD] OTG is on (its default), Favorite
    # or Unfavorite as rating says, Go to Folder for a card song, Move on Playing Next's alone, Remove from Queue last
    hold = ['down centre', 'hold centre', 'rest', 'api', 'rest']
    menu_on = lambda song: [f'tick {ticks(song)}', 'rest'] + hold  # noqa: E731
    label = lambda r: r.split('\t')[0]  # noqa: E731
    rest_menu = ['Play Next', 'Play Last', 'Add to On-The-Go', 'Add to Playlist…', 'Favorite', 'Go to Album',
                 'Go to Artist', 'Go to Folder', 'Remove from Queue']
    next_menu = rest_menu[:-1] + ['Move', 'Remove from Queue']
    _, stats, rows, _, _ = run(PlayQueue(nxt=2), into + menu_on(t[1]) + ['rows @menu.txt'])
    on_next = [label(r) for r in rows('menu.txt')]
    _, _, rows, _, _ = run(PlayQueue(nxt=2), into + menu_on(t[4]) + ['rows @menu.txt'])
    on_rest = [label(r) for r in rows('menu.txt')]
    good &= check("Centre held on a Playing Next song opens today's song menu: Play Next, Play Last, Add to On-The-Go, Add "
                  'to Playlist…, Favorite, Go to Album, Go to Artist, Go to Folder, Move and Remove from Queue; on another '
                  'song the same without Move', on_next == next_menu and on_rest == rest_menu, f'{on_next} {on_rest}')
    _, _, rows, _, said = run(PlayQueue(nxt=2, liked={ids[4]}), into + menu_on(t[4]) + ['rows @menu.txt'])
    good &= check(f'... on a liked song (rating {ids[4]} says liked=1) Unfavorite in Favorite\'s place',
                  [label(r) for r in rows('menu.txt')] == [x if x != 'Favorite' else 'Unfavorite' for x in rest_menu]
                  and f'rating {ids[4]}' in said, f"{rows('menu.txt')}")
    _, _, rows, _, _ = run(PlayQueue(nxt=2), into + menu_on(t[4]) + ['rows @menu.txt'], config='[Q2POD]\nOTG=0\n')
    good &= check('... and no Add to On-The-Go with On-The-Go off ([Q2POD] OTG=0)',
                  [label(r) for r in rows('menu.txt')] == [x for x in rest_menu if x != 'Add to On-The-Go'], f"{rows('menu.txt')}")
    pick = lambda song, row, menu=rest_menu: menu_on(song) + [f'tick {menu.index(row)}', 'rest', 'key centre', 'rest', 'api',  # noqa: E731
                                                            'rest', 'api', 'rest', 'run 50']
    _, stats, rows, asked, said = run(PlayQueue(nxt=2), into + pick(t[4], 'Play Next') + ['rows @un.txt'])
    good &= check(f'Play Next on {t[4]} sends queue next 1 and its id once, toasts "Playing Next", and lists again with it '
                  'first in Playing Next', said.count('queue next 1') == 1 and said[said.index('queue next 1') + 1] == str(ids[4])
                  and stats.get('toast_text') == 'Playing Next' and rows('un.txt')[2:3] == [t[4]] and stats.get('top') == 'upnext',
                  f"{said[-6:]} {stats.get('toast_text')!r} {rows('un.txt')[:4]}")
    _, stats, rows, asked, said = run(PlayQueue(nxt=2), into + pick(t[4], 'Play Last') + ['rows @un.txt'])
    good &= check(f'Play Last on {t[4]} sends queue last 1 and its id once, toasts "Playing Last", listed after Playing '
                  "Next's two", said.count('queue last 1') == 1 and said[said.index('queue last 1') + 1] == str(ids[4])
                  and stats.get('toast_text') == 'Playing Last' and rows('un.txt')[2:5] == [t[1], t[2], t[4]],
                  f"{said[-6:]} {stats.get('toast_text')!r} {rows('un.txt')[:6]}")
    model = PlayQueue(nxt=2)
    _, stats, rows, asked, said = run(model, into + pick(t[4], 'Favorite'))
    good &= check(f'Favorite sends like 1 {ids[4]} once and toasts "Added to Favorites"', said.count(f'like 1 {ids[4]}') == 1
                  and ids[4] in model.liked and stats.get('toast_text') == 'Added to Favorites', f"{said[-4:]} {stats.get('toast_text')!r}")
    model = PlayQueue(nxt=2, liked={ids[4]})
    _, stats, rows, asked, said = run(model, into + pick(t[4], 'Favorite'))  # Unfavorite stands in Favorite's place
    good &= check(f'... Unfavorite sends like 0 {ids[4]} once and toasts "Removed from Favorites"', said.count(f'like 0 {ids[4]}') == 1
                  and ids[4] not in model.liked and stats.get('toast_text') == 'Removed from Favorites',
                  f"{said[-4:]} {stats.get('toast_text')!r}")
    _, stats, rows, asked, said = run(PlayQueue(nxt=2), into + pick(t[4], 'Add to On-The-Go'))
    good &= check('Add to On-The-Go, which no VampOS word adds to, toasts "Not on VampOS yet" and sends nothing',
                  stats.get('toast_text') == 'Not on VampOS yet' and not [a for a in asked if not a.startswith('queue list')]
                  and not [x for x in libsaid if x.startswith('playlist')], f"{stats.get('toast_text')!r} {asked} {libsaid}")
    _, stats, rows, asked, said = run(PlayQueue(nxt=2), into + pick(t[4], 'Go to Album') + ['rows @album.txt'])
    good &= check(f'Go to Album opens {t[4]}\'s album, its songs', set(rows('album.txt')) == album_songs[album_of[ids[4]]]
                  and stats.get('top') != 'upnext', f"{rows('album.txt')} {stats.get('top')}")
    _, stats, rows, asked, said = run(PlayQueue(nxt=2), into + pick(t[4], 'Go to Folder'))
    folder = [x for x in libsaid if x.startswith('folder ')]
    good &= check(f'Go to Folder asks Q2LIB/1 about {ids[4]} and opens Folder view of its folder (folder /mnt/mmc/Music/Ann/First)',
                  f'about {ids[4]}' in libsaid and bool(folder) and folder[0].startswith('folder /mnt/mmc/Music/Ann/First from='),
                  f'{libsaid}')
    _, stats, rows, asked, said = run(PlayQueue(nxt=2), into + pick(t[4], 'Add to Playlist…') + ['rows @lists.txt'])
    good &= check("Add to Playlist… asks Q2LIB/1's playlists and opens the picker, New Playlist and the Q2's Gym",
                  'playlists' in libsaid and [label(r) for r in rows('lists.txt')] == ['New Playlist', 'Gym'],
                  f"{libsaid} {rows('lists.txt')}")
    # Remove from Queue is the danger card's row (ROW_DANGER): selected, its platter is gray, never the accent
    run(PlayQueue(nxt=2), into + menu_on(t[4]) + [f'tick {rest_menu.index("Remove from Queue")}', 'rest', 'run 600', 'shot @danger.ppm'])
    danger = shots.get('danger')
    accent = [y for y in range(H) if danger and sum(danger.platter(x, y) for x in range(24, 340)) >= 250]
    good &= check('... selected, Remove from Queue has no accent platter (the danger card\'s gray one)', bool(danger) and not accent,
                  f'{len(accent)} accent rows')
    remove = [f'tick {ticks(t[4])}', 'rest'] + hold + [f'tick {rest_menu.index("Remove from Queue")}', 'rest', 'key centre',
                                                      'rest', 'api', 'rest', 'api', 'rest', 'run 50', 'rows @un.txt']  # a frame: the dump is of the list last stepped
    _, stats, rows, asked, said = run(PlayQueue(nxt=2), into + remove)
    good &= check(f'Remove from Queue on {t[4]} sends queue remove 4 once and lists again without it',
                  [a for a in asked if not a.startswith('queue list')] == ['queue remove 4'] and t[4] not in rows('un.txt')
                  and len(rows('un.txt')) == len(want) - 1 and not stats.get('toast_text'),
                  f"{asked} {rows('un.txt')} {stats.get('toast_text')!r}")
    _, stats, rows, asked, said = run(PlayQueue(nxt=2, refuse={'queue remove'}), into + remove)
    good &= check('... refused (err queue remove 4), today\'s "Queue unchanged"', stats.get('toast_text') == 'Queue unchanged'
                  and t[4] in rows('un.txt'), f"{stats.get('toast_text')!r}")
    bump = ['down play', 'run 900', 'up play', 'rest', 'api', 'rest', 'api', 'rest', 'rows @un.txt']
    _, stats, rows, asked, said = run(PlayQueue(nxt=2), into + [f'tick {ticks(t[2])}', 'rest'] + bump)
    good &= check(f'Play/Pause held on Playing Next\'s second song ({t[2]}) bumps it: queue move 1 0 once, no toggle, '
                  'listed again with it first', [a for a in asked if not a.startswith('queue list')] == ['queue move 1 0']
                  and 'toggle' not in said and rows('un.txt')[2:4] == [t[2], t[1]], f"{asked} {rows('un.txt')}")
    _, stats, rows, asked, said = run(PlayQueue(nxt=2), into + [f'tick {ticks(t[1])}', 'rest'] + bump)
    good &= check('... held on its first song, no bump: no queue word, and the release plays or pauses (toggle)',
                  not [a for a in asked if not a.startswith('queue list')] and 'toggle' in said, f'{asked} {said[-4:]}')
    move = hold + [f'tick {next_menu.index("Move")}', 'rest', 'key centre', 'rest', 'tick 1', 'rest', 'key centre', 'rest',
                   'api', 'rest', 'api', 'rest', 'rows @un.txt']
    pick = [f'tick {ticks(t[1])}', 'rest']
    _, stats, rows, asked, said = run(PlayQueue(nxt=2), into + pick + move)
    good &= check(f'Move on {t[1]} lifts it, a tick carries it below {t[2]} and Centre puts it down: queue move 0 1 once, '
                  'listed again in that order', [a for a in asked if not a.startswith('queue list')] == ['queue move 0 1']
                  and rows('un.txt')[2:4] == [t[2], t[1]], f"{asked} {rows('un.txt')}")
    back = move[:10] + ['key return', 'rest', 'api', 'rest', 'rows @un.txt']
    _, stats, rows, asked, said = run(PlayQueue(nxt=2), into + pick + back)
    good &= check('... Return while it is carried puts it back: no queue move', not [a for a in asked if a.startswith('queue move')]
                  and rows('un.txt') == want and stats.get('top') == 'upnext', f"{asked} {rows('un.txt')}")
    # a finger while a row is carried, as today's (patch/upnext.c: no finger drags a lifted row; on the pooled emulator
    # a tap on another row does nothing and a drag scrolls the sheet, the card staying on its row): it is the wheel's
    lifted = pick + move[:9]  # Move picked: t[1] on its card
    trace, _, _, _, _ = run(PlayQueue(nxt=2), into + lifted + ['run 600', 'rest'])
    below = int(trace[-1]['bar']) + 52 + 26 if trace else 0  # the middle of the row under the card (row_h 52): t[2]'s
    tap = [f'touch 180 {below}', 'run 50', 'lift', 'rest']
    _, stats, rows, asked, said = run(PlayQueue(nxt=2), into + lifted + tap + ['tick 1', 'rest', 'key centre', 'rest', 'api',
                                                                              'rest', 'api', 'rest', 'rows @un.txt'])
    good &= check(f'A tap on {t[2]} (y {below}) while {t[1]} is carried does nothing: a tick then carries it below {t[2]} and Centre '
                  'puts it down, queue move 0 1 the one word', [a for a in asked if not a.startswith('queue list')] == ['queue move 0 1']
                  and rows('un.txt')[2:4] == [t[2], t[1]], f"{asked} {rows('un.txt')}")
    drag = ['touch 180 260', 'move 180 230', 'move 180 190', 'move 180 150', 'move 180 110', 'run 30', 'lift', 'run 600', 'rest']
    trace, _, _, _, _ = run(PlayQueue(nxt=2), into + lifted + drag)
    on = trace[-1] if trace else {}
    good &= check('A finger dragged up while it is carried scrolls the rows and the card stays on its row (the selection kept)',
                  on.get('sel') == 2 and on.get('scroll', 0) > 30, str(on))
    _, stats, rows, asked, said = run(PlayQueue(nxt=2), into + lifted + drag + ['key centre', 'rest', 'api', 'rest', 'api', 'rest',
                                                                               'rows @un.txt'])
    good &= check('... and Centre then puts it down where it was: no queue word', not [a for a in asked if not a.startswith('queue list')]
                  and rows('un.txt') == want and stats.get('top') == 'upnext', f"{asked} {rows('un.txt')}")
    _, stats, rows, asked, said = run(PlayQueue(nxt=2, advance=True), into + ['api', 'rest', 'rows @un.txt'])
    lists = [a for a in asked if a.startswith('queue list')]
    good &= check('A now line the watch brings (the next song playing) lists again: the rows from the new playing song',
                  len(lists) >= 2 and rows('un.txt')[:1] == [t[1]], f"{lists} {rows('un.txt')[:3]}")
    long = PlayQueue(ids=[sorted(names)[k % len(names)] for k in range(300)])
    _, stats, rows, asked, said = run(long, into + ['tick 100', 'rest', 'api', 'rest', 'rows @un.txt'])
    good &= check('A queue of 300: queue list 0 100 first, then queue list 100 100 as the selection nears the last row, '
                  'never more than 500 asked', asked[:2] == ['queue list 0 100', 'queue list 100 100'] and
                  all(int(a.split()[3]) <= 500 for a in asked) and len(rows('un.txt')) == 201, f"{asked} {len(rows('un.txt'))}")
    _, stats, rows, asked, said = run(PlayQueue(nxt=2, refuse={'queue list'}), into)
    good &= check('A refused queue list toasts "Up Next unavailable"', stats.get('toast_text') == 'Up Next unavailable',
                  f"{stats.get('toast_text')!r} {asked}")
    return good


def ratings_vamp(binary, work):
    """Library > Ratings on Vamp OS (ui/page_ratings.c), today's ratings_menu, rated_open and rated_albums
    (patch/ratings.c) over Q2PLAY/1's rated (docs/platform/playback.md): the menu's Top Rated, Loved, Albums, All
    Rated and Disliked; a list's rows in rated's order titled from the library, the song's stars as five glyphs on
    the second line (filled to its count, none for a liked song with no stars) before "· Artist" (a space alone with
    no artist), a song the library lacks left out, a server song away=1 dimmed with Centre "Not available offline",
    Centre on another playing the list from it; No Rated Songs Yet and No Loved Songs Yet with VampOS's own captions;
    err rated toasting "Ratings unavailable"; Albums the rated albums on q2ui's Cover Flow, in rated albums' order,
    "No rated albums yet" with none; without rated in caps, or on today's Vamp, demo's ratings_page."""
    good = True
    server = 0x40000000  # ui/q2ui.h LIB_SERVER_ID
    page = vamp_page('playback')
    if page:
        said = [line[2:] for line in page.splitlines() if line.startswith('< ')]
        doc = next((x for x in said if x.startswith('rated id=')), '')
        keys = lambda line: [w.split('=', 1)[0] for w in line.split(' ')]  # noqa: E731
        good &= check("The rated stand-in's lines are playback.md's: rated id= stars= liked=, err rated for a bad range, "
                      "album first= hearts= for rated albums, and rated in caps",
                      keys(doc) == ['rated', 'id', 'stars', 'liked'] and 'err rated stars=0-5' in said
                      and '`album first=ID hearts=N`' in page and ' rated ' in NP_CAPS + ' ', doc)
    cat = pathlib.Path(tempfile.mkdtemp(dir=work))/'catalogue.db'
    with sqlite3.connect(cat) as db:
        db.execute('create table servertable(id integer, name, songer, album, track integer, fileurl, time integer, time_end integer, '
                   'style, time_create integer)')
        db.execute("insert into servertable values (?, 'Server Song', 'Sam', 'Live', 1, 'http://server/0', 200, 0, '', 0)", (server,))
    names, held, libheard = {}, {}, []
    top = ['rated id=3 stars=5 liked=0', f'rated id={server} stars=4 liked=1 away=1', 'rated id=7 stars=4 liked=0',
           'rated id=999999 stars=4 liked=0', 'ok']
    answers = {'rated stars=4-5': top, 'rated liked=1': [f'rated id={server} stars=4 liked=1', 'rated id=5 stars=0 liked=1', 'ok'],
               'rated stars=1-5': ['ok'], 'rated stars=1-1': ['err rated stars=1-1'],
               'rated albums': ['album first=7 hearts=5', 'album first=999999 hearts=3', 'album first=3 hearts=2', 'ok']}

    def start(over, caps):
        def svc(d):
            (d/'vamp').mkdir()
            png(d/'oled_rate_on_w.png', 14, 14, (255, 255, 255))  # a filled star inked whole, an outlined one clear: a cell's ink says which
            png_band(d/'oled_rate_off_w.png', 14, 14, 0)
            with sqlite3.connect(d/'library.db') as db:
                db.execute("update songtable set songer = '' where id = 7")
                names.update({i: (t, a, al) for i, t, a, al in db.execute('select id, name, songer, album from songtable where id in (3, 5, 7)')})
            held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [caps], 'now': [PLAY_IDLE], **answers, **over},
                                   threads=True)
            # the song line Q2LIB/1 would give says nothing of away: a row dimmed is the rated line's say (playback.md)
            line = (f'song id={server} title=Server%20Song artist=Sam albumartist=Sam album=Live genre= composer= year=0 track=1 '
                    f'disc=1 time=200 source=subsonic')
            held['lib'] = Service(d/'vamp/lib.sock', 'Q2LIB/1', {'caps': [LIB_CAPS], f'song {server}': [line]})
        return svc

    def run(lines, over=None, caps=NP_CAPS, api=True, code=0):
        held.clear()
        opts = ('--api-dir', '@vamp', '--catalogue', cat) if api else ('--catalogue', cat)
        try:
            trace, pics, stats, (_, _, d) = script(binary, work, 60, lines, '--page', 'home', *opts, code=code, queue=True,
                                                   before=start(over or {}, caps))
            return trace, pics, stats, d, list(held['play'].lines) if held else []
        finally:
            libheard[:] = list(held['lib'].lines) if 'lib' in held else []
            for x in held.values():
                x.close()

    dumped = lambda d, name: (d/name).read_text().splitlines() if (d/name).exists() else []  # noqa: E731
    to = lambda label, rows: [f'tick {[r.split(chr(9))[0] for r in rows].index(label)}', 'rest']  # noqa: E731
    lead = ['api', 'rest']
    try:
        _, _, _, d, _ = run(lead + ['rows @home.txt'])
        lead += to('Library', dumped(d, 'home.txt')) + ['key centre', 'rest']
        _, _, _, d, _ = run(lead + ['rows @lib.txt'])
        lead += to('Ratings', dumped(d, 'lib.txt')) + ['key centre', 'api', 'rest']
    except (RuntimeError, ValueError) as e:
        return check("On Vamp OS Home > Library > Ratings is reached by its rows' titles", False, str(e))
    menu = ['Top Rated', 'Loved', 'Albums', 'All Rated', 'Disliked']
    _, _, stats, d, _ = run(lead + ['rows @rows.txt'])
    good &= check("Ratings is q2ui's own: Top Rated, Loved, Albums, All Rated, Disliked, as today's ratings_menu, no toast",
                  [r.split('\t')[0] for r in dumped(d, 'rows.txt')] == menu and not stats.get('toast_text'),
                  f"{dumped(d, 'rows.txt')} {stats.get('toast_text')!r}")
    into = lambda row: lead + [f'tick {menu.index(row)}', 'rest', 'key centre', 'api', 'rest']  # noqa: E731

    trace, pics, stats, d, said = run(into('Top Rated') + ['rows @rows.txt', 'subs @subs.txt', 'layout @lay.txt', 'tick 2', 'rest', 'shot @a.ppm'])
    stars = [t.get('stars') for t in trace if 'stars' in t]
    dim = [t.get('dim') for t in trace if 'dim' in t]
    good &= check('Top Rated asks Q2PLAY/1 rated stars=4-5: its rows in its order titled from the library, a song the library '
                  'lacks left out, "· Artist" under each (a space alone with no artist), the stars 5, 4, 4',
                  'rated stars=4-5' in said and dumped(d, 'rows.txt') == [names[3][0], 'Server Song', names[7][0]]
                  and dumped(d, 'subs.txt') == [f'· {names[3][1]}', '· Sam', ' '] and stars[-1:] == [544],  # the trace's digits, a star count a row
                  f"{dumped(d, 'rows.txt')} {dumped(d, 'subs.txt')} {stars[-1:]}")
    good &= check("... the server row whose rated line ends away=1 dimmed, the card rows not, and no song asked of Q2LIB/1",
                  dim[-1:] == [2] and not [x for x in libheard if x.startswith('song ')], f'{dim[-1:]} {libheard}')
    x0 = float(dumped(d, 'lay.txt')[0].split('\t')[1].split()[0]) if dumped(d, 'lay.txt') else 0
    four = {'rated stars=4-5': ['rated id=3 stars=4 liked=0'] + top[1:]}
    _, pics4, _, _, _ = run(into('Top Rated') + ['tick 2', 'rest', 'shot @a.ppm'], four)
    a, b = pics.get('a'), pics4.get('a')
    diff = [(x, y) for y in range(H) for x in range(W) if a and b and a.at(x, y) != b.at(x, y)]
    xs = sorted({x for x, _ in diff})
    good &= check("The stars are drawn on the second line from the title's x, 14 px glyphs 2 px apart: a first row of 5 stars "
                  "and one of 4 differ only in the fifth star's cell (x 64 to 78 past the title's)",
                  bool(diff) and xs[0] >= x0 + 64 - 1 and xs[-1] <= x0 + 78 + 1, f'{x0} {xs[:1]} {xs[-1:]}')
    trace, _, stats, d, said = run(into('Top Rated') + ['tick 1', 'rest', 'key centre', 'run 200'])
    good &= check('Centre on the dimmed row toasts "Not available offline" and plays nothing',
                  stats.get('toast_text') == 'Not available offline' and not any(x.startswith('play ') for x in said),
                  f"{stats.get('toast_text')!r} {said}")
    _, _, stats, d, said = run(into('Top Rated') + ['tick 2', 'rest', 'key centre', 'run 200'])
    head = 'play 2 0 3 from=page:Top%20Rated'
    played = said[said.index(head):][:4] if head in said else said
    good &= check('Centre on a song plays the whole list from it, the away server song too, as q2playd drops what cannot '
                  'play (play 2 0 3, the ids in its order, from=page:Top Rated) and opens Now Playing',
                  played == [head, '3', str(server), '7'] and stats.get('top') == 'now', f"{played} {stats.get('top')}")
    trace, _, _, d, said = run(into('Loved') + ['rows @rows.txt'])
    stars = [t.get('stars') for t in trace if 'stars' in t]
    good &= check('Loved asks rated liked=1: a liked song with no stars has none drawn',
                  'rated liked=1' in said and dumped(d, 'rows.txt') == ['Server Song', names[5][0]] and stars[-1:] == [40],
                  f"{dumped(d, 'rows.txt')} {stars[-1:]}")
    for row, ask, over, title, sub in (('All Rated', 'rated stars=1-5', {}, 'No Rated Songs Yet', 'Your rated songs show up here'),
                                       ('Loved', 'rated liked=1', {'rated liked=1': ['ok']}, 'No Loved Songs Yet',
                                        'Your loved songs show up here')):
        _, _, _, d, said = run(into(row) + ['rows @rows.txt', 'subs @subs.txt'], over)
        good &= check(f'{row} with nothing ({ask}): one greyed row, {title}, "{sub}" under it',
                      ask in said and dumped(d, 'rows.txt') == [title] and dumped(d, 'subs.txt') == [sub],
                      f"{dumped(d, 'rows.txt')} {dumped(d, 'subs.txt')}")
    _, _, stats, d, said = run(into('Disliked') + ['rows @rows.txt'])
    good &= check('Disliked asks rated stars=1-1; its err rated toasts "Ratings unavailable" and the menu stays',
                  'rated stars=1-1' in said and stats.get('toast_text') == 'Ratings unavailable'
                  and [r.split('\t')[0] for r in dumped(d, 'rows.txt')] == menu, f"{stats.get('toast_text')!r}")
    trace, _, stats, d, said = run(into('Albums'))
    cf = [t for t in trace if 'albums' in t]
    good &= check("Albums asks rated albums and opens Cover Flow on the rated albums alone (an album the library lacks left out)",
                  'rated albums' in said and stats.get('top') == 'coverflow' and bool(cf) and cf[-1]['albums'] == 2,
                  f"{stats.get('top')} {cf[-1:]}")
    opened = []
    for ticks in (0, 1):
        _, _, _, d, _ = run(into('Albums') + ([f'tick {ticks}', 'rest'] if ticks else []) + ['key centre', 'rest', 'rows @rows.txt'])
        opened.append([r.split('\t')[0] for r in dumped(d, 'rows.txt')])
    good &= check("... in rated albums' order: the centre opens the first's songs (song 7's album), the next cover the second's (song 3's)",
                  names[7][2] != names[3][2] and names[7][0] in opened[0] and names[3][0] not in opened[0]
                  and names[3][0] in opened[1], str(opened))
    _, _, stats, d, _ = run(into('Albums') + ['rows @rows.txt'], {'rated albums': ['ok']})
    good &= check('Albums with none rated toasts "No rated albums yet" and the menu stays',
                  stats.get('toast_text') == 'No rated albums yet' and stats.get('top') != 'coverflow', f"{stats.get('toast_text')!r}")
    _, _, stats, d, said = run(lead + ['rows @rows.txt'], caps=NP_CAPS.replace(' rated', ''))
    good &= check("Without rated in Q2PLAY/1's caps the row is demo's page, as before: Not on VampOS yet, nothing asked",
                  stats.get('toast_text') == 'Not on VampOS yet' and not [x for x in said if x.startswith('rated')],
                  f"{stats.get('toast_text')!r} {said}")
    try:
        _, _, _, d, _ = run(['rest', 'rows @home.txt'], api=False)
        today = ['rest'] + to('Library', dumped(d, 'home.txt')) + ['key centre', 'rest']
        _, _, _, d, _ = run(today + ['rows @lib.txt'], api=False)
        _, _, _, d, _ = run(today + to('Ratings', dumped(d, 'lib.txt')) + ['key centre', 'rest'], api=False, code=3)
        asked = (d/'ask').read_text().strip() if (d/'ask').exists() else ''
    except (RuntimeError, ValueError) as e:
        asked = str(e)
    good &= check("On today's Vamp Ratings is still demo's page (ask ratings_page, exit 3)", asked == 'ratings_page', repr(asked))
    return good


def years_vamp(binary, work):
    """Library > Years on Vamp OS (ui/page_years.c), today's era_menu and era_open_decade over Q2LIB/1's decades and
    albums decade=D: a row a decade titled as era_name titles it ("60s", "90s", "2000s") with its album count under it;
    No Dated Albums Yet; a decade's Play All (its album count), Shuffle ("Every song, shuffled"), then its albums with
    "Artist \u2022 Year" under each; Centre on an album opens its songs; Play All plays Q2LIB/1's songs decade=D in its
    order (today's era_decade_songs), a server song away=1 left out, and Shuffle plays them shuffled; "Years
    unavailable" for a failed answer, "Storage unavailable" for a decade with nothing to play, "Not available offline"
    for one whose songs are all away, "Album not found" for an album q2ui has not got. A decade's albums are read 200
    at a time, its songs 500 at a time."""
    good = True
    page = vamp_page('library')
    q = lambda v: urllib.parse.quote(v, safe='')  # noqa: E731
    db = pathlib.Path(tempfile.mkdtemp(dir=work))/'library.db'
    fixture.make(20, db)  # the library lib_walk's q2ui reads (script's folder(work, 20))
    with sqlite3.connect(db) as c:
        songs = c.execute('select id, name, album, albumsonger from songtable order by id').fetchall()
    album = lambda s, year: f'album name={q(s[2])} artist={q(s[3])} year={year} songs=1 first={s[0]}'  # noqa: E731
    if page:
        said = lib_doc_said()
        doc = [x for x in said if x.startswith(('decade ', 'album name=Live'))]
        good &= check("The decades stand-in's lines are library.md's: decade year= albums=, err argument for 1995",
                      decade_answer([x for x in said if x.startswith('decade ')], {})('albums decade=1995') == ['err argument']
                      and all(x.split(' ')[0] in ('decade', 'album') for x in doc) and 'decade year=1990 albums=1' in said
                      and 'decades' in LIB_CAPS.split(), str(doc))
        block = page.split('> songs decade=1990\n', 1)[1].split('\n> ', 1)[0].splitlines() if '> songs decade=1990\n' in page else []
        doc_song = [x[2:] for x in block if x.startswith('< song ')]
        keys = lambda line: [w.split('=', 1)[0] for w in line.split(' ')]  # noqa: E731
        stand = decade_songs_answer({1990: [folder_song(1, 'a', 1, 1)]})
        good &= check("The songs decade=D stand-in answers as library.md's: song lines with the doc's fields in order, then "
                      "ok; err argument for 1995 and with another filter",
                      len(doc_song) == 1 and keys(doc_song[0]) == keys(stand('songs decade=1990')[0])
                      and stand('songs decade=1990')[-1] == 'ok' and stand('songs decade=1995') == ['err argument']
                      and stand('songs decade=1990 artist=Ann') == ['err argument'], str(doc_song))
    else:
        print('  (no pinned Vamp OS docs here: the decades stand-in is not checked against library.md)')
    nineties = [album(songs[0], 1994), album(songs[1], 1997).replace(f'artist={q(songs[1][3])}', 'artist=')]
    many = [album(songs[2 + k % 3], 2000 + k % 10) for k in range(450)]
    lib = {'caps': [LIB_CAPS], 'decades': ['decade year=1960 albums=1', 'decade year=1990 albums=2', 'decade year=2000 albums=450'],
           'albums': None}
    lib['albums'] = decade_answer(lib['decades'], {1960: [album(songs[3], 1969)], 1990: nineties, 2000: many})
    lib['decades'] = lib['albums']
    titles = lambda out: [r.split('\t')[0] for r in out['rows']]  # noqa: E731

    out = lib_walk(binary, work, ['Library', 'Years'], lib)
    good &= check('Years asks Q2LIB/1 decades and lists each decade oldest first as today\'s titles them, its count under it',
                  titles(out) == ['60s', '90s', '2000s'] and out['subs'] == ['1 album', '2 albums', '450 albums']
                  and 'decades' in out['lib'], f"{titles(out)} {out['subs']}")
    out = lib_walk(binary, work, ['Library', 'Years'], dict(lib, decades=['ok']))
    good &= check('No decade: one greyed row, No Dated Albums Yet, "Albums need a year tag" under it',
                  titles(out) == ['No Dated Albums Yet'] and out['subs'] == ['Albums need a year tag'], f"{titles(out)} {out['subs']}")
    out = lib_walk(binary, work, ['Library', 'Years'], dict(lib, decades=['err permission']))
    good &= check('A failed decades toasts "Years unavailable" and the Library stays',
                  out['stats'].get('toast_text') == 'Years unavailable' and 'Years' in titles(out), f"{out['stats'].get('toast_text')}")
    out = lib_walk(binary, work, ['Library', 'Years', '90s'], lib)
    good &= check("A decade asks albums decade=1990, 200 at most: Play All, Shuffle, then its albums, each with "
                  "\"Artist \u2022 Year\" under it (the year alone with no artist)",
                  titles(out) == ['Play All', 'Shuffle', songs[0][2], songs[1][2]]
                  and out['subs'] == ['2 albums', 'Every song, shuffled', f'{songs[0][3]} \u2022 1994', '1997']
                  and 'albums decade=1990 from=0 count=200' in out['lib'], f"{titles(out)} {out['subs']} {out['lib'][-1:]}")
    out = lib_walk(binary, work, ['Library', 'Years', '2000s'], lib)
    asked = [x for x in out['lib'] if x.startswith('albums decade=2000')]
    good &= check('A decade of 450 albums is read 200 at a time: all 450 rows after Play All and Shuffle',
                  asked == [f'albums decade=2000 from={k} count=200' for k in (0, 200, 400)] and len(out['rows']) == 452
                  and out['subs'][0] == '450 albums', f"{asked} {len(out['rows'])}")
    out = lib_walk(binary, work, ['Library', 'Years', '90s', songs[1][2]], lib)
    good &= check("Centre on an album opens its songs: the Library's own page of the album its first song is in",
                  songs[1][1] in titles(out) and out['stats'].get('top') != 'now', f"{titles(out)}")
    server = 0x40000000  # ui/q2ui.h LIB_SERVER_ID: a server song's id, one q2ui's library has not got
    srv = lambda i, away: (f'song id={i} title=Server%20Song artist=Sam albumartist=Sam album=Live genre= composer= '  # noqa: E731
                           f'year=1999 track=1 disc=1 time=200 source=subsonic' + (' away=1' if away else ''))
    # q2libd's order, not the page's albums' (q2ui's own would be songs[0], songs[1]), a server song among them
    lib['songs'] = decade_songs_answer({1990: [folder_song(songs[1][0], 'b', 1, 1), srv(server, False), srv(server + 1, True),
                                               folder_song(songs[0][0], 'a', 1, 1)],
                                        1960: [srv(server + 2, True)],
                                        2000: [folder_song(songs[2 + k % 3][0], 'c', 1, 1) for k in range(1200)]})
    want = [str(songs[1][0]), str(server), str(songs[0][0])]
    for row, shuffle in (('Play All', 0), ('Shuffle', 1)):
        out = lib_walk(binary, work, ['Library', 'Years', '90s', row], lib)
        at = [i for i, x in enumerate(out['play']) if x.startswith('play ')]
        ids = out['play'][at[0] + 1:at[0] + 4] if at else []
        good &= check(f"{row} asks Q2LIB/1 songs decade=1990 (500 at most) and plays its songs from the first (play 0 "
                      f"{shuffle} 3, from=page:90s) in its order, the server song away=1 left out" + (', shuffled by the player' if shuffle else ''),
                      'songs decade=1990 from=0 count=500' in out['lib'] and len(at) == 1
                      and out['play'][at[0]] == f'play 0 {shuffle} 3 from=page:90s'
                      and ids == want and out['stats'].get('top') == 'now',
                      f"{out['lib'][-1:]} {out['play'][at[0]:at[0] + 4] if at else None} {out['stats'].get('top')}")
    out = lib_walk(binary, work, ['Library', 'Years', '2000s', 'Play All'], lib)
    asked = [x for x in out['lib'] if x.startswith('songs decade=2000')]
    at = [x for x in out['play'] if x.startswith('play ')]
    good &= check("A decade of 1200 songs is read 500 at a time, each next part asked once a whole one has come, then played whole",
                  asked == [f'songs decade=2000 from={k} count=500' for k in (0, 500, 1000)] and at[:1] == ['play 0 0 1200 from=page:2000s']
                  and out['stats'].get('top') == 'now', f"{asked} {at[:1]}")
    out = lib_walk(binary, work, ['Library', 'Years', '60s', 'Play All'], lib)
    good &= check('A decade whose songs are all away toasts "Not available offline", plays nothing and stays',
                  out['stats'].get('toast_text') == 'Not available offline' and not [x for x in out['play'] if x.startswith('play ')]
                  and 'Play All' in titles(out), f"{out['stats'].get('toast_text')} {titles(out)[:2]}")
    for answer, toast in ((decade_songs_answer({}), 'Storage unavailable'), (lambda line: ['err argument'], 'Years unavailable')):
        out = lib_walk(binary, work, ['Library', 'Years', '90s', 'Play All'], dict(lib, songs=answer))
        good &= check(f'Play All with {"no songs" if toast[0] == "S" else "a failed songs decade=D"} toasts "{toast}", '
                      'plays nothing and the decade stays',
                      out['stats'].get('toast_text') == toast and not [x for x in out['play'] if x.startswith('play ')]
                      and 'Play All' in titles(out), f"{out['stats'].get('toast_text')} {titles(out)[:2]}")
    gone = dict(lib, albums=decade_answer(lib['decades'], {1990: [album((99999, 'x', 'Nowhere', 'Nobody'), 1990)]}))
    gone['decades'] = lib['decades']
    out = lib_walk(binary, work, ['Library', 'Years', '90s', 'Nowhere'], gone)
    good &= check('Centre on an album q2ui has not got toasts "Album not found" and the decade stays',
                  out['stats'].get('toast_text') == 'Album not found' and 'Play All' in titles(out), f"{out['stats'].get('toast_text')}")
    bad = dict(lib, albums=lambda line: ['err argument'])
    out = lib_walk(binary, work, ['Library', 'Years', '90s'], bad)
    good &= check('A failed albums decade=D toasts "Years unavailable" and opens no page: the decades stay',
                  out['stats'].get('toast_text') == 'Years unavailable' and titles(out) == ['60s', '90s', '2000s'],
                  f"{out['stats'].get('toast_text')} {titles(out)}")
    return good


def np_loading(binary, work):
    """Now Playing's loading row on Vamp OS (ui/page_now.c NS_*, today's patch/np_stream.c) over now's have=, total= and
    reason=: the bytes beside the spinner ("7.0 of 20 MB", "12.3 MB" with no size, what has come
    always in tenths); a reason gives why in
    np_stream.c's words ("Server error 502 · trying again", then alone) and, 10 s on, Retry and Skip, as down=1 does."""
    good = np_doc_keys()
    words = lambda trace: [urllib.parse.unquote(str(f.get('ns', ''))) for f in trace if 'spin' in f]  # noqa: E731
    caps = {'caps': [NP_CAPS]}
    for over, want in ((dict(wait=1, have=7000000, total=20000000), '7.0 of 20 MB'),
                       (dict(wait=1, have=12345678), '12.3 MB'),
                       (dict(wait=0, have=150000000, total=200000000), '150.0 of 200 MB')):
        trace, _, _, _, _ = ns_run(binary, work, np_now(**over), ['api', 'rest', 'run 200'], caps)
        said = words(trace)
        good &= check(f'loading ({", ".join(f"{k}={v}" for k, v in over.items())}): the spinner turns with "{want}" beside it',
                      said[-1:] == [want] and any(f.get('spin', 0) > 0 for f in trace), str(said[-1:]))
    for reason, why in (('http-502', 'Server error 502'), ('no-answer', 'Server not answering'),
                        ('not-found', 'Server not found'), ('unreachable', "Can't reach the server")):
        trace, _, play, _, _ = ns_run(binary, work, np_now(wait=1, have=7000000, total=20000000, reason=reason),
                                      ['api', 'rest', 'run 2000', 'run 9000', 'key centre', 'api', 'rest'], caps)
        said = words(trace)
        err = [f['t'] for f in trace if f.get('err') == 1]
        good &= check(f'reason={reason} (down=0): "{why} · trying again" in the bytes\' place, then "{why}" alone with '
                      'Retry and Skip, and Centre sends retry',
                      f'{why} · trying again' in said and said[-1:] == [why] and err and
                      [v for v in play if v.split(' ')[0] == 'retry'] == ['retry'], f'{sorted(set(said))} {bool(err)}')
    return good


# Q2RADIO/1's stand-ins (docs/platform/radio.md's conformance transcript): two made-up stations, 99.9 WXYZ with a
# stream and 101.1 WABC with none, the ZIP 12345
RADIO_CAPS = 'caps status stations place refresh tune seek pause resume stop watch'
RADIO_ST = ['station freq=9990 band=FM call=WXYZ name=Example%2099 city=Springfield km=12 db=55 stream=1',
            'station freq=10110 band=FM call=WABC name=WABC city=Springfield km=30 db=41 stream=0']
RADIO_READY = ['ok', 'list state=loading stations=0 why=', 'list state=ready stations=2 why=']
PLAY_IDLE = 'now title= artist= album= state=0 pos=0 len=0 volume=40 id=0'  # nothing loaded: Home has no Playing row
TO_RADIO = ['api', 'rest', 'tick 1', 'rest', 'key centre', 'api', 'rest']  # Home's second row with nothing playing


def rstatus(state='idle', freq=9990, on=True, title='', zip_='12345', receiver=None):
    """A Q2RADIO/1 status line: on 99.9's WXYZ (on) or no station, in radio.md's field order; the receiver running
    (receiver=1) in every state but idle, unless receiver says otherwise."""
    who = 'call=WXYZ name=Example%2099 city=Springfield' if on else 'call= name= city='
    return f'status state={state} freq={freq} {who} title={title} receiver={int(state != "idle") if receiver is None else receiver} zip={zip_} near=Springfield'


def radio(binary, work):
    """Radio on Vamp OS (ui/page_radio.c over Q2RADIO/1, docs/platform/radio.md; patch/radio_tuner.c's rules): Home's
    Radio row opening q2ui's page; the loading screen until the list, then the tuner on the station the dial was on,
    told with `tune`; the words waiting for the station's sound and title (or 4 s); the wheel's fine and fast steps, a
    station's detent and its capture; Next and Previous seeking; Play/Pause pausing and resuming; Centre's volume band
    (its wheel, its 3 s, a tap closing it, a double press turning the screen off) and Centre held opening the stations
    list, whose rows tune (the station sounding too, back to the tuner), `place here` and open the ZIP entry on 60601,
    which asks `place zip`; the words kept over a paused receiver when Radio is opened again, and held back over an
    ended one; a failed fetch's screen, Centre
    trying again and Return opening the ZIP entry; "No Wi-Fi" standing while Q2NET/1 is not connected; a tap and a drag
    on the dial; Return leaving with the receiver playing on. Pictures to $Q2UI_PAGES/radio when set."""
    good = True
    page = vamp_page('radio')
    if page:
        said = [text for b in transcripts(page) for kind, text in b if kind == '<'] + \
            [line[2:] for line in page.splitlines() if line.startswith('< ')]
        keys = lambda line: [part.split('=')[0] for part in line.split(' ')[1:]]  # noqa: E731
        doc_status = next((t for t in said if t.startswith('status ')), '')
        doc_station = next((t for t in said if t.startswith('station ')), '')
        good &= check("The stand-in's caps, station and status lines are radio.md's, their fields in its order",
                      RADIO_CAPS in said and keys(doc_station) == keys(RADIO_ST[0]) and keys(doc_status) == keys(rstatus()),
                      (keys(doc_station), keys(doc_status)))
        good &= check("The stand-in's stations are radio.md's own", all(st in said for st in RADIO_ST), RADIO_ST[0])
    else:
        print('  (no pinned Vamp OS docs here: the stand-in is not checked against radio.md)')
    keep = os.environ.get('Q2UI_PAGES')

    def run(name, lines, answers=None, net=None, status=None):
        held = {}

        def start(d):
            (d/'vamp').mkdir()
            got = {'caps': [RADIO_CAPS], 'status': [status or rstatus()], 'stations': [['err none'], RADIO_ST + ['ok']],
                   'refresh': RADIO_READY,
                   'tune 9990': ['ok', rstatus('connecting'), rstatus('playing'), rstatus('playing', title='Ann%20-%20Alpha')]}
            got.update(answers or {})
            held['radio'] = Service(d/'vamp/radio.sock', 'Q2RADIO/1', got)
            held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [PLAY_CAPS], 'now': [PLAY_IDLE]})
            held['sys'] = Service(d/'vamp/sys.sock', 'Q2SYS/1', {'caps': [SYS_CAPS], 'battery': [SYS_BATTERY],
                                                                  'jack': ['jack po=0 bal=0'], 'screen': ['screen on']})
            if net:
                held['net'] = Service(d/'vamp/net.sock', 'Q2NET/1', {'caps': [NET_CAPS], 'status': [net]})
            held['d'] = d
        _, pics, stats = script(binary, work, 20, lines, '--page', 'home', '--api-dir', '@vamp', before=start, code=None)[:3]
        for k in ('radio', 'play', 'sys', 'net'):
            if k in held:
                held[k].close()
        d = held['d']
        if keep:
            (pathlib.Path(keep)/'radio').mkdir(parents=True, exist_ok=True)
            for pic in pics:
                save_png(pics[pic], pathlib.Path(keep)/'radio'/f'{name}-{pic}.png')
        frames = [dict(part.split('=', 1) for part in f.split() if '=' in part) for f in (d/'trace').read_text().splitlines()]
        sent = [g for g in held['radio'].lines[1:] if g.split(' ')[0] not in ('caps', 'status', 'watch')]
        rows = {p.stem: p.read_text().splitlines() for p in d.glob('*.txt')}
        return [f for f in frames if 'radio' in f], sent, held['play'].lines, held['sys'].lines, stats, pics, rows

    # Home's Radio row opens q2ui's page: loading until the list, then the tuner on 99.9, told `tune 9990`; the words
    # once the station sounds with its title
    fr, sent, _, _, stats, pics, _ = run('open', TO_RADIO + ['shot @tuner.ppm'],
                                         {'stations': [['err none'], RADIO_ST + ['ok']]})
    good &= check("On Vamp OS Home's Radio row opens q2ui's Radio page, demo asked for nothing",
                  stats.get('top') == 'radio' and fr and fr[0]['radio'] == '0', (stats.get('top'), fr[:1]))
    good &= check('Opening Radio with no receiver asks for the list and a fresh fetch, and once the list comes tunes to the '
                  'station the dial was on (stations, refresh, stations, tune 9990)',
                  sent == ['stations', 'refresh', 'stations', 'tune 9990'], sent)
    good &= check('The tuner shows once the list has come, on 99.9 with its words (WXYZ sounding, its title in)',
                  fr and fr[-1]['radio'] == '2' and fr[-1]['freq'] == '9990' and fr[-1]['words'] == '1', fr[-1:])

    # the words wait: playing with no title, 4 s of sound before they come; the name's ink at y 84 then
    lines = TO_RADIO[:-1] + ['run 3000', 'shot @wait.ppm', 'run 1500', 'shot @words.ppm']  # no rest: its wake is the 4 s
    fr, _, _, _, _, pics, _ = run('words', lines, {'tune 9990': ['ok', rstatus('connecting'), rstatus('playing')]})
    ink = lambda p: sum(1 for x in range(120, 255) for y in range(76, 92) if max(p.at(x, y)) > 128)  # noqa: E731
    good &= check('With no title the words wait 4 s of sound, then the name is drawn at y 84',
                  'wait' in pics and 'words' in pics and ink(pics['wait']) == 0 and ink(pics['words']) > 40 and fr[-1]['words'] == '1',
                  (ink(pics['wait']) if 'wait' in pics else None, ink(pics['words']) if 'words' in pics else None))

    # the wheel: three steps held on 99.9's detent, then 0.02 a slow tick; a fast spin 0.06 a tick, captured by 101.1
    # within 0.04 and held there three steps; Next seeks up (round to 99.9), Previous down (none: it stays)
    slow = [x for _ in range(6) for x in ('tick 1', 'run 100')]
    lines = TO_RADIO + slow + ['tick 23', 'rest', 'key next', 'api', 'rest', 'key prev', 'api', 'rest']
    fr, sent, _, _, _, _, _ = run('wheel', lines, {'seek up': ['tuned freq=9990', rstatus('playing', title='Ann%20-%20Alpha')],
                                                  'seek down': ['err none']})
    tunes = [int(t.split()[1]) for t in sent if t.startswith('tune ')]
    good &= check("Six slow ticks from 99.9: three held by its detent, then 99.92, 99.94, 99.96 told and no more (the spin's "
                  "first two next, 99.98 and 100.04)", tunes[1:6] == [9992, 9994, 9996, 9998, 10004], tunes[:6])
    fast = tunes[4:]
    good &= check('A fast spin steps 0.06 a tick, lands on 101.1 from 101.06 (within 0.04), holds three, then 101.16',
                  fast[:2] == [9998, 10004] and 10110 in fast and 10106 not in fast and fast[-1] == 10116,
                  fast[:3] + fast[-3:])
    good &= check('Next sends seek up and the needle goes where it says (99.9); Previous sends seek down, err none leaves it',
                  'seek up' in sent and 'seek down' in sent and fr[-1]['freq'] == '9990', (sent[-2:], fr[-1].get('freq')))

    # Play/Pause pauses, and resumes the paused receiver; the song line reads Paused
    fr, sent, _, _, _, pics, _ = run('pause', TO_RADIO + ['key play', 'api', 'rest', 'shot @paused.ppm', 'key play', 'api', 'rest'],
                                     {'pause': ['ok', rstatus('paused', title='Ann%20-%20Alpha')],
                                      'resume': ['ok', rstatus('playing', title='Ann%20-%20Alpha')]})
    good &= check('Play/Pause on the tuner sends pause, then resume to the paused receiver',
                  [s for s in sent if s in ('pause', 'resume')] == ['pause', 'resume'], sent[-3:])
    # a receiver that could not take the player (error with receiver=0, until the next tune): Play/Pause tunes again
    _, sent, _, _, _, _, _ = run('refused', TO_RADIO + ['key play', 'api', 'rest'],
                                 {'tune 9990': [['ok', rstatus('error', receiver=0)], ['ok', rstatus('playing', title='Ann%20-%20Alpha')]]})
    good &= check('Play/Pause over a receiver in error (the player refused, receiver=0) tunes again, as pause would do nothing',
                  sent.count('tune 9990') == 2 and 'pause' not in sent, sent)
    # a running receiver whose stream will not open (error with receiver=1, retried by the service): Play/Pause pauses
    _, sent, _, _, _, _, _ = run('noopen', TO_RADIO + ['key play', 'api', 'rest'],
                                 {'tune 9990': ['ok', rstatus('error', receiver=1)], 'pause': ['ok', rstatus('paused')]})
    good &= check('Play/Pause over a stream that will not open (receiver=1) pauses it and tunes nothing more',
                  sent.count('tune 9990') == 1 and 'pause' in sent, sent)
    # the words stay with the receiver: Radio left paused and opened again shows them at once (Paused under the name);
    # left playing and found idle (the Library's Play took the player), they wait for its sound again
    again = ['key return', 'api', 'rest', 'key centre', 'api', 'rest']
    fr, _, _, _, stats, _, _ = run('reopen', TO_RADIO + ['key play', 'api', 'rest'] + again,
                                   {'pause': ['ok', rstatus('paused', title='Ann%20-%20Alpha')]})
    good &= check('Radio left paused and opened again is the tuner with the words up at once',
                  stats.get('top') == 'radio' and fr[-1]['radio'] == '2' and fr[-1]['words'] == '1', fr[-1:])
    fr, _, _, _, stats, _, _ = run('ended', TO_RADIO + again,
                                   {'stations': [['err none'], RADIO_ST + ['ok'], [rstatus('idle')] + RADIO_ST + ['ok']]})
    good &= check('Radio opened again on a receiver that has ended (idle) holds the words back',
                  stats.get('top') == 'radio' and fr[-1]['words'] == '0', fr[-1:])

    # Centre's volume band: a tap shows it, the wheel sets the volume on Q2PLAY/1, 3 s after the last turn the dial is
    # back; a tap while it shows ends it; a double press turns the screen off
    lines = TO_RADIO + ['key centre', 'run 300', 'shot @volume.ppm', 'tick 1', 'api', 'run 2900', 'shot @still.ppm', 'rest',
                        'shot @gone.ppm', 'key centre', 'run 300',
                        'key centre', 'run 300', 'key centre', 'key centre', 'api', 'run 300']
    fr, sent, plines, slines, _, pics, _ = run('volume', lines)
    vols = [f['vol'] for f in fr]
    runs_ = [v for i, v in enumerate(vols) if not i or vols[i - 1] != v]  # the band's ups and downs in turn
    good &= check('A Centre tap shows the volume band, whose tick sends volume 41 to Q2PLAY/1',
                  'volume 41' in plines and runs_[:2] == ['0', '1'], (runs_, [p for p in plines if p.startswith('volume')]))
    needle = lambda p: p.platter(187, 240)  # noqa: E731  the dial's needle, in the accent, above the band's row
    good &= check('The band stays 2.9 s after the last turn and is the dial again by 3 s; a tap opens it and a second '
                  'tap closes it', not needle(pics['still']) and needle(pics['gone']) and runs_[:5] == ['0', '1', '0', '1', '0'],
                  (needle(pics['still']), needle(pics['gone']), runs_))
    good &= check('A double press undoes its first tap and turns the screen off (Q2SYS/1 screen off)',
                  'screen off' in slines and runs_ == ['0', '1', '0', '1', '0', '1', '0'], (slines[-2:], runs_))

    # Centre held: the stations list on the station heard; its rows; Centre on 101.1 tunes there and goes back
    lines = TO_RADIO + ['down centre', 'run 700', 'up centre', 'rest', 'rows @list.txt', 'shot @list.ppm', 'tick 1', 'rest',
                        'key centre', 'api', 'rest', 'key centre', 'run 300']
    fr, sent, _, _, stats, pics, rows = run('list', lines)
    good &= check('Centre held 550 ms opens the stations list: each station and its frequency, then the two places',
                  rows.get('list') == ['Example 99\t99.9', 'WABC\t101.1', 'Use My Location', 'Enter ZIP Code…'], rows.get('list'))
    good &= check("Centre on the list's 101.1 tunes there and is the tuner again", sent[-1:] == ['tune 10110'] and
                  stats.get('top') == 'radio' and fr[-1]['freq'] == '10110', (sent[-2:], stats.get('top')))
    good &= check('Back from the list, a Centre tap on the tuner is a tap (the volume band), the hold having shown none',
                  fr[-1]['vol'] == '1' and all(f['vol'] == '0' for f in fr[:-20]), [f['vol'] for f in fr[-3:]])
    hold = ['down centre', 'run 700', 'up centre', 'rest']
    # the list opens on the station sounding (marked playing); Centre on it is the tuner again, not Now Playing
    fr, sent, _, _, stats, _, _ = run('listnow', TO_RADIO + hold + ['key centre', 'api', 'rest'])
    good &= check("Centre on the list's station sounding goes back to the tuner on it (not to Now Playing)",
                  stats.get('top') == 'radio' and fr[-1]['radio'] == '2' and fr[-1]['freq'] == '9990', (stats.get('top'), sent[-2:]))
    # Use My Location, and Enter ZIP Code... on the payload's 60601 whatever ZIP is saved (the status line's 12345):
    # the first digit turned to 7, place zip 70601
    _, sent, _, _, _, _, _ = run('here', TO_RADIO + hold + ['tick 2', 'rest', 'key centre', 'api', 'rest'])
    good &= check('Use My Location sends place here', 'place here' in sent, sent[-2:])
    fr, sent, _, _, _, pics, _ = run('zip', TO_RADIO + hold + ['tick 3', 'rest', 'key centre', 'rest', 'tick 1', 'shot @zip.ppm',
                                                                'key centre', 'key centre', 'key return', 'key centre', 'key centre',
                                                                'key centre', 'key centre', 'api', 'rest'])
    good &= check('Enter ZIP Code opens the entry on 60601 (the payload\'s start); the wheel turns a digit, Return goes back '
                  'one, and the fifth Centre asks place zip 70601', [s for s in sent if s.startswith('place')] == ['place zip 70601'],
                  [s for s in sent if s.startswith('place')])

    # a fetch that brought nothing: the error screen, Centre trying again, Return opening the ZIP entry
    fails = ['ok', 'list state=loading stations=0 why=', 'list state=failed stations=0 why=offline']
    fr, sent, _, _, _, pics, _ = run('failed', TO_RADIO + ['shot @failed.ppm', 'key centre', 'api', 'rest', 'key return', 'rest'],
                                     {'stations': ['err none'], 'refresh': fails})
    screens = [f['radio'] for f in fr]
    good &= check("A fetch that fails with no list is the error screen; Centre sends refresh again, Return opens the ZIP entry",
                  '1' in screens and sent.count('refresh') == 2 and screens[-1] == '3', (sent, screens[-1:]))

    # No Wi-Fi standing while Q2NET/1 is not connected; none while it is
    fr, _, _, _, _, pics, _ = run('nowifi', TO_RADIO + ['shot @nowifi.ppm'], net=NET_SEARCH)
    fr2, _, _, _, _, pics2, _ = run('wifi', TO_RADIO + ['shot @wifi.ppm'], net=NET_ON)
    good &= check('"No Wi-Fi" stands over the tuner while Wi-Fi is not connected (its pill at y 252), none when it is',
                  fr[-1]['nowifi'] == '1' and fr2[-1]['nowifi'] == '0' and pics['nowifi'].at(145, 252) != pics2['wifi'].at(145, 252),
                  (fr[-1].get('nowifi'), fr2[-1].get('nowifi')))

    # the dial by touch: a tap lands on 101.1 within 0.15; a drag scrubs a MHz; Return leaves, the receiver playing on
    lines = TO_RADIO + ['touch 258 262', 'lift', 'api', 'rest', 'swipe 250 262 188 262 300', 'api', 'rest', 'key return', 'api', 'rest']
    fr, sent, _, _, stats, _, _ = run('touch', lines)
    tunes = [s for s in sent if s.startswith('tune')]
    good &= check('A tap on the dial at 101.04 lands on 101.1; a drag 62 px left scrubs to 102.1',
                  tunes[1:2] == ['tune 10110'] and tunes[-1] == 'tune 10210', tunes)
    good &= check('Return leaves Radio for Home and the receiver plays on (no stop)', stats.get('top') == 'home' and 'stop' not in sent,
                  (stats.get('top'), sent[-2:]))
    return good


# Q2PLAY/1's now while q2tuner holds the player (docs/tuner.md: `source pcm title=Radio`; playback.md's field order)
PLAY_TUNER = ('now title=Radio artist= album= state={} pos=0 len=0 volume=40 id=0 shuffle=0 repeat=0 wait=0 down=0 ab_a=-1 '
              'ab_b=-1 source=pcm have=0 total=0 reason= speaker=')
RADIO_BADGE = (262, 138)  # Home's pane while Radio plays: the badge, left of its tower (screen x 196 + 89 - 23, y 138)


def radio_follow(binary, work):
    """Radio as Now Playing on Vamp OS (patch/now_source.c now_owner, home_np.c hn_click, coverflow.c SHOW_RADIO,
    radio_pane.c; docs/internals.md#radio-home): while Q2RADIO/1 says a receiver holds the player, Home's first row reads
    Playing or Paused by the receiver, it and Return on Home and Control Center's Now Playing open the Radio page, not
    Now Playing, and Split's art pane is Radio's (the red badge, the frequency under it, rings moving while it plays
    and still while paused). A song picked from the Library takes the player (focus lost: the receiver idle): the song's
    Now Playing comes up, and Home's pane and first row are the Library's again."""
    good = True
    keep = os.environ.get('Q2UI_PAGES')

    def run(name, lines, state='playing', on_play=None, now=None):
        held = {}

        def start(d):
            (d/'vamp').mkdir()
            held['radio'] = Service(d/'vamp/radio.sock', 'Q2RADIO/1', {'caps': [RADIO_CAPS], 'stations': [RADIO_ST + ['ok']],
                                                                       'status': [rstatus(state, title='Ann%20-%20Alpha')]})
            play = {'caps': [PLAY_CAPS], 'now': [now or PLAY_TUNER.format(2 if state == 'paused' else 1)],
                    'play': ['ok', PLAY_NOW]}
            ends = {'play': lambda: held['radio'].push(rstatus('idle'))}  # the Library's play takes the player: focus lost
            held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', play, on=ends if on_play else None)
            held['sys'] = Service(d/'vamp/sys.sock', 'Q2SYS/1', {'caps': [SYS_CAPS], 'battery': [SYS_BATTERY],
                                                                  'jack': ['jack po=0 bal=0'], 'screen': ['screen on']})
            held['d'] = d
        trace, pics, stats = script(binary, work, 20, lines, '--page', 'home', '--api-dir', '@vamp', before=start, code=None)[:3]
        for k in ('radio', 'play', 'sys'):
            held[k].close()
        if keep:
            (pathlib.Path(keep)/'radiofollow').mkdir(parents=True, exist_ok=True)
            for pic in pics:
                save_png(pics[pic], pathlib.Path(keep)/'radiofollow'/f'{name}-{pic}.png')
        rows = {p.stem: p.read_text().splitlines() for p in held['d'].glob('*.txt')}
        return trace, pics, stats, held['play'].lines, rows

    def to(walk, label, rows_name):
        """walk, then the ticks from where it left the selection to the row titled label, read from a probe's rows"""
        trace, _, _, _, rows = run('probe', walk + [f'rows @{rows_name}.txt'])
        titles = [r.split('\t')[0] for r in rows.get(rows_name, [])]
        sel = trace[-1]['sel'] if trace else 0
        if label not in titles:
            raise RuntimeError(f'no row {label} in {titles}')
        return walk + [f'tick {titles.index(label) - sel}', 'rest', 'key centre', 'api', 'rest']

    red = lambda p, xy: p.at(*xy)[0] > 100 and p.at(*xy)[1] < 70 and p.at(*xy)[0] > 2 * p.at(*xy)[2]  # noqa: E731
    ink = lambda p: sum(1 for x in range(240, 330) for y in range(180, 212) if min(p.at(x, y)) > 200)  # noqa: E731

    # a receiver holding the player when q2ui starts: Home's first row, the pane, the rings moving
    # (its way in over by 1.2 s: the badge from 300 ms, the frequency from 380 ms)
    _, pics, _, _, rows = run('owns', ['api', 'run 1300', 'rows @home.txt', 'shot @a.ppm', 'run 300', 'shot @b.ppm'])
    home = [r.split('\t')[0] for r in rows.get('home', [])]
    good &= check("While Radio's receiver plays, Home's first row reads Playing", home[:1] == ['Playing'], home[:3])
    good &= check("Home's art pane is Radio's: the red badge at y 138, the frequency in white under it",
                  'a' in pics and red(pics['a'], RADIO_BADGE) and ink(pics['a']) > 30,
                  (pics['a'].at(*RADIO_BADGE), ink(pics['a'])) if 'a' in pics else None)
    pane = lambda p: [p.at(x, y) for x in range(200, 375, 3) for y in range(0, 320, 3)]  # noqa: E731
    good &= check("The pane's rings move while Radio plays (two pictures 300 ms apart differ)",
                  'b' in pics and pane(pics['a']) != pane(pics['b']), '')

    # paused: Home's row reads Paused, the pane stays with its rings still
    _, pics, _, _, rows = run('paused', ['api', 'rest', 'rows @home.txt', 'shot @a.ppm', 'run 500', 'rest', 'shot @b.ppm'], 'paused')
    home = [r.split('\t')[0] for r in rows.get('home', [])]
    good &= check("While Radio is paused, Home's first row reads Paused and the pane is Radio's, its rings still once at rest",
                  home[:1] == ['Paused'] and 'b' in pics and red(pics['a'], RADIO_BADGE) and pane(pics['a']) == pane(pics['b']),
                  (home[:2], pics['a'].at(*RADIO_BADGE) if 'a' in pics else None))

    # the row is the receiver's, Q2RADIO/1's word, before Q2PLAY/1 has said anything of it (its now still idle)
    _, _, _, _, rows = run('ahead', ['api', 'rest', 'rows @home.txt'], 'paused', now=PLAY_IDLE)
    home = [r.split('\t')[0] for r in rows.get('home', [])]
    good &= check("Home's first row follows Q2RADIO/1's receiver, Paused while Q2PLAY/1's now is still idle", home[:1] == ['Paused'],
                  home[:2])

    # the ways into Now Playing open Radio while it holds the player: Home's first row, Return on Home, Control Center's
    _, _, stats, _, _ = run('row', ['api', 'run 100', 'key centre', 'api', 'run 600'])
    good &= check("Home's first row opens the Radio page while Radio plays, not Now Playing", stats.get('top') == 'radio',
                  stats.get('top'))
    _, _, stats, _, _ = run('return', ['api', 'run 100', 'key return', 'api', 'run 600'], 'paused')
    good &= check('Return on Home opens the Radio page while Radio is paused', stats.get('top') == 'radio', stats.get('top'))
    _, _, stats, _, _ = run('control', ['api', 'run 100', 'hold return', 'run 600', 'touch 300 60', 'lift', 'api', 'run 600'])
    good &= check("Control Center's Now Playing opens the Radio page while Radio plays", stats.get('top') == 'radio',
                  stats.get('top'))

    # a song picked: Q2PLAY/1's play takes the player, the receiver goes idle; the song's Now Playing, then Home the Library's
    walk = to(['api', 'run 100'], 'Library', 'home')
    walk = to(walk, 'Songs', 'library')
    rows_at = lambda w: run('probe', w + ['rows @songs.txt'])[4].get('songs', [])  # noqa: E731
    first = next(i for i, r in enumerate(rows_at(walk)) if r.split('\t')[0] not in ('Shuffle', 'Shuffle All', 'Shuffle Songs'))
    walk += [f'tick {first}', 'rest', 'key centre', 'api', 'run 600']
    _, pics, stats, plines, rows = run('pick', walk + ['key return', 'api', 'key return', 'api', 'key return', 'api', 'run 900',
                                                       'rows @home.txt', 'shot @home.ppm'], on_play=True)
    home = [r.split('\t')[0] for r in rows.get('home', [])]
    good &= check('A song picked while Radio plays is sent (play) and the receiver going idle hands Home back to the Library: '
                  "its first row Playing, the pane no longer Radio's",
                  any(x.startswith('play ') for x in plines) and home[:1] == ['Playing'] and 'home' in pics
                  and not red(pics['home'], RADIO_BADGE), (home[:2], pics['home'].at(*RADIO_BADGE) if 'home' in pics else None))
    _, _, stats, _, _ = run('picked', walk, on_play=True)
    good &= check("The song picked opens its Now Playing, not Radio's page", stats.get('top') == 'now', stats.get('top'))
    return good


# library.md's caps
LIB_CAPS = 'caps songs song albums artists genres playlists playlist search art watch lyrics lyrics-fetch playlist-add delete about media folder decades m3u scan'
TO_SEARCH = ['api', 'rest', 'tick 5', 'rest', 'key centre', 'api', 'rest']  # Home's sixth row with nothing playing
SEARCH_COUNT = 500  # Q2LIB/1's most songs a page (ui/page_search.c asks this many)


def ascii_fold(s):
    """s with ASCII letters lower-cased and the rest kept, as C's strcasecmp and strcasestr compare."""
    return ''.join(c.lower() if c.isascii() else c for c in s)


def title_key(title):
    """A title in the Library's title order as library.md's `search` says it: ASCII case aside, a leading "the", "a"
    or "an" passed over, and a run of digits by its value ("Track 9" before "Track 10")."""
    t = ascii_fold(title)
    t = re.sub('^(the|a|an) ', '', t)
    return [(0, int(x), '') if x.isdigit() else (1, 0, x) for x in re.findall('[0-9]+|[^0-9]+', t)]


class Library(dict):
    """A stand-in Q2LIB/1's answers (docs/platform/library.md) over the fixture's library.db: `search TEXT`, the songs
    whose title, artist or album holds TEXT (not the album artist), ASCII case aside, in the Library's title order (equal
    titles in its album order: album artist, album, disc, track, title, id), as `song` lines; `artists name=TEXT`, each
    song artist holding it once a name, A to Z, as `artist name=A albums=N songs=N`; `albums name=TEXT`, each album name
    holding it once a name, A to Z, as `album name=AL artist=AA year=Y songs=N first=ID` over all its songs (`first` and
    `artist` its first song's in the album order); each with `from=N` and `count=N` (100 not given). A song in away (a
    stand-in's choice of ids) ends ` away=1`, as a server song that cannot play does, and so does an artist or album
    line all of whose songs are in away (library.md: no song of its name can play now). Any other command its fixed
    answer."""

    def __init__(self, db, fixed, away=()):
        super().__init__(fixed)
        self.away = set(away)
        with sqlite3.connect(db) as c:
            self.songs = c.execute('select id, name, songer, albumsonger, album, style, year, track, cd_num from songtable').fetchall()
        self.songs.sort(key=lambda s: (ascii_fold(s[3] or s[2]), ascii_fold(s[4]), s[8], s[7], ascii_fold(s[1]), s[0]))

    @staticmethod
    def line(s, away=False):
        q = lambda v: urllib.parse.quote(str(v), safe='')  # noqa: E731
        i, title, artist, aa, album, genre, year, track, disc = s
        return (f'song id={i} title={q(title)} artist={q(artist)} albumartist={q(aa)} album={q(album)} genre={q(genre)} composer= '
                f'year={year} track={track} disc={disc} time=0 source=card' + (' away=1' if away else ''))

    @staticmethod
    def named(lines, field, text):
        """The rows of a field (2 the artist, 4 the album) holding text, once a name case aside, A to Z: (name, songs)"""
        names = {}
        for s in lines:
            if text in ascii_fold(s[field]):
                names.setdefault(ascii_fold(s[field]), (s[field], []))[1].append(s)
        return [names[k] for k in sorted(names, key=lambda k: k.encode())]

    def answer(self, line):
        """The command's rows, from= and count= aside, as the lines it answers"""
        q = lambda v: urllib.parse.quote(str(v), safe='')  # noqa: E731
        word, rest = line.split(' ', 1)
        text = ascii_fold(urllib.parse.unquote(rest.split(' ')[0].removeprefix('name=')))
        if word == 'search':
            hit = [s for s in self.songs if any(text in ascii_fold(f) for f in (s[1], s[2], s[4]))]
            return [self.line(s, s[0] in self.away) for s in sorted(hit, key=lambda s: title_key(s[1]))]  # stable: equal titles in album order
        gone = lambda songs: ' away=1' if all(s[0] in self.away for s in songs) else ''  # noqa: E731
        if word == 'artists':
            return [f'artist name={q(name)} albums={len({ascii_fold(s[4]) for s in songs if s[4]})} songs={len(songs)}' + gone(songs)
                    for name, songs in self.named(self.songs, 2, text)]
        return [f'album name={q(name)} artist={q(songs[0][3] or songs[0][2])} year={max(s[6] for s in songs)} songs={len(songs)} '
                f'first={songs[0][0]}' + gone(songs) for name, songs in self.named(self.songs, 4, text)]

    def get(self, line, default=None):
        words = line.split(' ')
        if words[0] not in ('search', 'artists', 'albums') or len(words) < 2 or \
                words[0] != 'search' and not words[1].startswith('name='):
            return super().get(line, default)
        count = int(next((w[6:] for w in words if w.startswith('count=')), 100))
        start = int(next((w[5:] for w in words if w.startswith('from=')), 0))
        return self.answer(' '.join(w for w in words if not w.startswith(('count=', 'from='))))[start:start + count] + ['ok']


def search_expected(lib, text, tab=0, group=32):
    """Search's rows for text from the stand-in's answers, as ui/page_search.c lists them (patch/search_strip.c
    ss_filter's groups): the songs as `search` sends them, then the artists, then the albums, as `artists name=` and
    `albums name=` send them; All (tab 0) the first 32 of each, a group's own tab all of it. (kind, title, id, away)
    each, an album's id its first song's."""
    t = ascii_fold(text)
    out = []
    for k, (kind, word) in enumerate((('song', 'search'), ('artist', 'artists name='), ('album', 'albums name='))):
        if tab not in (0, k + 1):
            continue
        rows = lib.answer(f'{word.split("=")[0]} {t}' if kind == 'song' else f'{word.split(" ")[0]} name={t}')
        got = []
        for r in rows:
            f = dict(w.split('=', 1) for w in r.split(' ')[1:])
            got.append((kind, urllib.parse.unquote(f.get('title', f.get('name', ''))), int(f.get('id', f.get('first', 0))),
                        f.get('away') == '1'))
        out += got[:group] if tab == 0 else got
    return out


def search_page(binary, work):
    """Search on Vamp OS (ui/page_search.c over Q2LIB/1's `search`, `artists name=` and `albums name=`,
    docs/platform/library.md; patch/search_strip.c's rules): Home's Search row opening q2ui's own page on the letter
    strip, demo asked for nothing; each character typed asking Q2LIB/1 the three again, a page at a time to the end, and
    the results following it, the songs as `search` sends them, then the artists, then the albums A to Z, 32 of each;
    the last results staying while a new answer is held, and an answer for older text never landing; a song whose line
    ends away=1 dimmed, Centre on it toasting "Not available offline" and playing nothing, and left out of the queue
    Centre on another plays; the return key or Play/Pause handing the wheel to the results; Centre playing the song
    results from the one chosen with Now Playing over them; Centre held on a song opening its hold menu; an artist's
    result opening its songs; the tabs a turn up from the first result, each picked as the wheel reaches it, a tab its
    whole list; No Matches; Return shutting the strip and the next leaving; off Vamp OS the row still asking demo for
    its page. Pictures to $Q2UI_PAGES/search when set."""
    good = True
    page = vamp_page('library')
    if page:
        said = [line[2:] for line in page.splitlines() if line.startswith('< ')]  # its conformance blocks' answers
        keys = lambda line: [part.split('=')[0] for part in line.split(' ')[1:]]  # noqa: E731
        doc_song = next((x for x in said if x.startswith('song ')), '')
        good &= check("The stand-in's caps and song lines are library.md's, its fields in its order",
                      LIB_CAPS in said and keys(doc_song) == keys(Library.line((1, 'a', 'b', 'c', 'd', 'e', 0, 0, 0))),
                      keys(doc_song))
        # the answers to the page's own `artists name=s` and `albums name=s`, against the stand-in's over a library of one
        lines = page.splitlines()
        named = {w: next((x[2:] for x in lines[lines.index(f'> {w} name=s') + 1:] if x.startswith('< ')), '')
                 if f'> {w} name=s' in lines else '' for w in ('artists', 'albums')}
        with tempfile.TemporaryDirectory() as t:
            fixture.make(1, pathlib.Path(t)/'one.db')
            one = Library(pathlib.Path(t)/'one.db', {})
            mine = {w: one.get(f'{w} name={ascii_fold(one.songs[0][2 if w == "artists" else 4])[:1]}')[0] for w in named}
        good &= check("... and its artist and album lines, answering artists name= and albums name=, are library.md's, their "
                      "fields in its order", all(named[w] and keys(named[w]) == keys(mine[w]) for w in named), (named, mine))
    else:
        print('  (no pinned Vamp OS docs here: the stand-in is not checked against library.md)')
    keep = os.environ.get('Q2UI_PAGES')

    def run(name, lines, vamp=True, n=60, away=(), hold=None, on=None):
        held = {}

        def start(d):
            held['d'] = d
            if not vamp:
                return
            (d/'vamp').mkdir()
            lib = Library(d/'library.db', {'caps': [LIB_CAPS]}, away(lib0(d)) if callable(away) else away)
            held['lib'] = Service(d/'vamp/lib.sock', 'Q2LIB/1', lib, hold={k: str(d/v) for k, v in (hold or {}).items()},
                                  on={k: (lambda f=f: f(d)) for k, f in (on or {}).items()}, threads=True)
            held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [PLAY_CAPS], 'now': [PLAY_IDLE]})
        opts = ('--page', 'home', '--api-dir', '@vamp') if vamp else ('--page', 'home')
        _, pics, stats = script(binary, work, n, lines, *opts, before=start, code=None)[:3]
        for k in ('lib', 'play'):
            if k in held:
                held[k].close()
        d = held['d']
        if keep:
            (pathlib.Path(keep)/'search').mkdir(parents=True, exist_ok=True)
            for pic in pics:
                save_png(pics[pic], pathlib.Path(keep)/'search'/f'{name}-{pic}.png')
        raw = (d/'trace').read_text()
        frames = [{k: int(v) for k, v in (p.split('=', 1) for p in f.split()[2:])} for f in raw.splitlines() if ' search=' in f]
        asked = [g for g in held['lib'].lines[1:] if g.split(' ')[0] == 'search' or g.split(' ')[1:2] and
                 g.split(' ')[1].startswith('name=')] if 'lib' in held else []
        rows = {p.stem: p.read_text().splitlines() for p in d.glob('*.txt')}
        plays = held['play'].lines if 'play' in held else []
        run.released = held['lib'].released if 'lib' in held else []
        return frames, asked, stats, pics, rows, plays, raw, d

    lib0 = lambda d: Library(d/'library.db', {})  # noqa: E731  the stand-in's answers, for the rows expected
    asks = lambda t: [f'search {t} count={SEARCH_COUNT}', f'artists name={t} count={SEARCH_COUNT}',  # noqa: E731
                      f'albums name={t} count={SEARCH_COUNT}']
    H, A = ['key centre'], ['tick 17', 'run 400', 'key centre']  # a, then r, from the strip's a
    fr, asked, stats, pics, rows, plays, raw, d = run('type', TO_SEARCH + ['shot @open.ppm'] + H + ['api', 'rest', 'rows @a.txt'] + A
                                                     + ['api', 'rest', 'shot @typed.ppm', 'rows @ar.txt', 'key play', 'rest',
                                                        'shot @results.ppm', 'key centre', 'api', 'rest'])
    good &= check("On Vamp OS Home's Search row opens q2ui's Search on the letter strip, no toast and demo asked for nothing",
                  bool(fr) and fr[0]['strip'] == 1 and fr[0]['results'] == 0 and 'toast=on' not in raw and not (d/'ask').exists(),
                  (fr[:1], 'toast=on' in raw))
    good &= check('Each character typed asks Q2LIB/1 again for the text so far: search, artists name= and albums name=, '
                  'each count=500, for a and then for ar', asked == asks('a') + asks('ar'), asked)
    want_h, want = search_expected(lib0(d), 'a'), search_expected(lib0(d), 'ar')
    kinds = {k: sum(1 for r in want if r[0] == k) for k in ('song', 'artist', 'album')}
    good &= check(f'The results follow the text: for "ar" the songs as search sends them, then the artists and the albums '
                  f'A to Z as artists name= and albums name= send them ({kinds["song"]}, {kinds["artist"]} and '
                  f'{kinds["album"]}), 32 of each at most, one row a name',
                  rows.get('a') == [r[1] for r in want_h] and rows.get('ar') == [r[1] for r in want] and all(kinds.values()),
                  (rows.get('ar', [])[:4], [r[1] for r in want][:4]))
    good &= check('... the trace counts them by kind', bool(fr) and (fr[-1]['songs'], fr[-1]['artists'], fr[-1]['albums'])
                  == (kinds['song'], kinds['artist'], kinds['album']) or stats.get('top') == 'now', fr[-1:])
    at = [i for i, x in enumerate(plays) if x.startswith('play ')]
    ids = [str(r[2]) for r in want if r[0] == 'song']
    good &= check('Play/Pause hands the wheel to the results; Centre on the first plays the song results from it (Q2PLAY/1 '
                  'play with their ids) and opens Now Playing', len(at) == 1 and plays[at[0] + 1:at[0] + 1 + len(ids)] == ids
                  and stats.get('top') == 'now', (plays[at[0]] if at else None, stats.get('top')))

    # an answer held: the last results stay until it comes; an answer for older text, let go after the newer text's, never
    # lands
    _, _, _, _, rows, _, _, d = run('held', TO_SEARCH + H + ['api', 'rest', 'rows @a.txt'] + A
                                    + ['rest', 'run 200', 'rest', 'rows @mid.txt', 'told @go.txt', 'api', 'rest', 'rows @ar.txt'],
                                    hold={f'search ar count={SEARCH_COUNT}': 'go.txt'})
    good &= check("While the answer for ar is held the results for a stay; once it comes they are ar's",
                  rows.get('a') == rows.get('mid') == [r[1] for r in want_h] and rows.get('ar') == [r[1] for r in want],
                  (rows.get('mid', [])[:3], rows.get('ar', [])[:3]))
    def let_go(d):  # a's answer let go as ar's last question comes, and given 200 ms to go before ar's answer does
        (d/'go.txt').write_text('')
        time.sleep(0.2)
    _, asked, _, _, rows, _, _, d = run('stale', TO_SEARCH + H + A + ['api', 'rest', 'run 400', 'rest', 'rows @ar.txt'],
                                        hold={f'search a count={SEARCH_COUNT}': 'go.txt'}, on={'albums': let_go})
    good &= check("The answer for a, let go before ar's has come, never lands: the results are ar's",
                  len(run.released) == 1 and rows.get('ar') == [r[1] for r in want], (len(run.released), rows.get('ar', [])[:3]))

    # songs away=1: the first and third of ar's dimmed; Centre on the first toasts and plays nothing, on the second plays
    # the song results less the dimmed
    def away(lib):
        songs = [r[2] for r in search_expected(lib, 'ar') if r[0] == 'song']
        return {songs[0], songs[2]}
    fr, _, stats, _, _, plays, _, d = run('away', TO_SEARCH + H + A + ['api', 'rest', 'key play', 'rest', 'key centre', 'rest'],
                                          away=away)
    good &= check('A song whose line ends away=1 is dimmed (the first and third song rows, and no other) and Centre on it '
                  'toasts "Not available offline" and plays nothing',
                  bool(fr) and fr[-1].get('dim') == 0b101 and stats.get('toast_text') == 'Not available offline'
                  and not any(x.startswith('play ') for x in plays) and stats.get('top') == 'search',
                  (fr[-1:], stats.get('toast_text'), stats.get('top')))
    _, _, stats, _, _, plays, _, d = run('away2', TO_SEARCH + H + A + ['api', 'rest', 'key play', 'rest', 'tick 1', 'rest',
                                                                     'key centre', 'api', 'rest'], away=away)
    gone = away(lib0(d))
    ids = [str(r[2]) for r in search_expected(lib0(d), 'ar') if r[0] == 'song' and r[2] not in gone]
    at = [i for i, x in enumerate(plays) if x.startswith('play ')]
    good &= check('Centre on the second song plays the song results less the dimmed ones, from it (play 0 0 N)',
                  len(at) == 1 and plays[at[0]] == f'play 0 0 {len(ids)} from=search:Search'
                  and plays[at[0] + 1:at[0] + 1 + len(ids)] == ids
                  and stats.get('top') == 'now', (plays[at[0]] if at else None, stats.get('top')))
    # an album none of whose songs can play: its `album` line ends away=1 (and its artist's, when that is all theirs),
    # and its row is dimmed as a song's, Centre still opening its songs (today's search_strip.c greys it, catalogue.c
    # catalogue_album_unavailable)
    def album_away(lib):
        name = next(r[1] for r in search_expected(lib, 'ar') if r[0] == 'album')
        return {s[0] for s in lib.songs if ascii_fold(s[4]) == ascii_fold(name)}
    tabs = ['api', 'rest', 'key play', 'rest', 'tick -1', 'rest']  # the results, then up onto the tabs (All)
    for tab, label in ((3, 'Albums'), (2, 'Artists')):
        fr, _, stats, _, _, _, _, d = run(f'away{tab}', TO_SEARCH + H + A + tabs + [f'tick {tab}', 'rest'], away=album_away)
        lib = lib0(d)
        lib.away = album_away(lib)
        want = search_expected(lib, 'ar', tab=tab)
        mask = sum(1 << i for i, r in enumerate(want[:30]) if r[3])
        good &= check(f"On {label}, a row whose line ends away=1 (an album none of whose songs can play, an artist only when "
                      'that album is all of theirs) is dimmed, and no other', bool(fr) and fr[-1].get('tab') == tab
                      and (mask or tab == 2) and fr[-1].get('dim') == mask, (fr[-1:] and fr[-1].get('dim'), mask))

    # a tab its whole list: 600 songs, a page of 500 and the rest asked for, the Songs tab all of them
    fr, asked, _, _, rows, _, _, d = run('pages', TO_SEARCH + H + ['api', 'rest', 'key play', 'rest', 'tick -1', 'rest', 'tick 1',
                                                                  'rest', 'rows @songs.txt'], n=600)
    whole = [r[1] for r in search_expected(lib0(d), 'a', 1)]
    good &= check(f'A tab lists all it holds: with {len(whole)} songs holding a, search a is asked from=500 after its first '
                  'page and the Songs tab lists them all',
                  len(whole) > SEARCH_COUNT and f'search a from={SEARCH_COUNT} count={SEARCH_COUNT}' in asked
                  and rows.get('songs') == whole, (asked[:3], len(rows.get('songs', []))))

    # Centre held on the second song: its hold menu; on the first artist (under the Artists tab, Next twice from All, then
    # Centre back to the results): its songs
    fr, _, stats, _, _, _, _, _ = run('hold', TO_SEARCH + H + A + ['api', 'rest', 'key play', 'rest', 'tick 1', 'rest', 'down centre',
                                                                 'hold centre', 'rest'])
    good &= check('Centre held on a song result opens its hold menu', stats.get('top') == 'menu', stats.get('top'))
    _, _, stats, _, _, plays, _, _ = run('playhold', TO_SEARCH + H + A + ['api', 'rest', 'key play', 'rest', 'down play', 'run 760',
                                                                        'hold play', 'run 100', 'let play', 'rest'])
    good &= check('Play/Pause held on a song result opens its hold menu too, and toggles nothing',
                  stats.get('top') == 'menu' and 'toggle' not in plays, (stats.get('top'), [x for x in plays if x == 'toggle']))
    fr, _, stats, _, rows, _, _, d = run('artist', TO_SEARCH + H + A + ['api', 'rest', 'key play', 'rest', 'tick -1', 'rest', 'key next',
                                                                       'key next', 'rest', 'key centre', 'rest', 'key centre', 'rest',
                                                                       'rows @songs.txt'])
    with sqlite3.connect(d/'library.db') as c:
        name = next(r[1] for r in want if r[0] == 'artist')
        theirs = [r[0] for r in c.execute('select name from songtable where songer = ? order by name collate nocase, id', (name,))]
    good &= check("Centre on an artist's result opens the artist's songs, as the Library's Artists row does",
                  stats.get('top') == 'list' and rows.get('songs') == theirs, (stats.get('top'), rows.get('songs', [])[:3]))

    # the tabs: a turn up from the first result; a tick on is Songs (its rows songs alone), Next is Artists (A to Z)
    fr, _, _, pics, rows, _, _, d = run('tabs', TO_SEARCH + H + A + ['api', 'rest', 'key play', 'rest', 'tick -1', 'rest', 'shot @tabs.ppm',
                                                                     'tick 1', 'rest', 'rows @songs.txt', 'key next', 'rest',
                                                                     'rows @artists.txt', 'tick 3', 'rest'])
    good &= check('A turn up from the first result lands on the tabs; the wheel picks Songs (its rows the songs alone), Next '
                  'Artists (A to Z), and a turn down past Albums goes back to the results',
                  rows.get('songs') == [r[1] for r in search_expected(lib0(d), 'ar', 1)]
                  and rows.get('artists') == [r[1] for r in search_expected(lib0(d), 'ar', 2)]
                  and bool(fr) and fr[-1]['tab'] == 3 and fr[-1]['search'] == 2,
                  (rows.get('songs', [])[:2], rows.get('artists', [])[:2], fr[-1:]))

    # No Matches: "az" holds nothing; Return shuts the strip, the next leaves for Home
    Z = ['tick 25', 'run 400', 'key centre']
    fr, asked, stats, pics, _, _, _, _ = run('none', TO_SEARCH + H + Z + ['api', 'rest', 'shot @none.ppm', 'key return', 'rest',
                                                                         'shot @shut.ppm', 'key return', 'rest'])
    ink = (lambda p: sum(1 for x in range(100, 275) for y in range(150, 200) if max(p.at(x, y)) > 128)) if 'none' in pics else None
    good &= check('With nothing holding the text, No Matches stands between the query and the strip',
                  bool(fr) and any(f['results'] == 0 and f['empty'] == 1 for f in fr) and ink and ink(pics['none']) > 100,
                  (fr[-1:], ink(pics['none']) if ink else None))
    good &= check('Return shuts the strip (the wheel on the query line), the next Return leaves for Home',
                  any(f['strip'] == 0 and f['search'] == 0 for f in fr) and stats.get('top') == 'home', (fr[-1:], stats.get('top')))

    # off Vamp OS the row still asks demo for its page (today's Vamp keeps demo's Search)
    _, _, _, _, _, _, _, d = run('demo', ['rest', 'tick 5', 'rest', 'key centre', 'rest'], vamp=False)
    asked_demo = (d/'ask').read_text().strip() if (d/'ask').exists() else ''
    good &= check("Off Vamp OS Home's Search row still asks demo for searchstrip_page", asked_demo == 'searchstrip_page', asked_demo)
    return good


CF_TOP_Y = 71  # the centre cover's top on the screen: the frame under the status row (58) and the shelf's top (13)
CF_FOLLOW_TAU = 0.081  # docs/internals.md#coverflow-step's follow, seconds
# the caption's lines' ink rows: the album's 27 px line centred in its 32 px box at the frame's 58 + text_y 173, the
# artist's 22 px line in its 28 px box artist_y 27 under (assets/themes/oled/theme.xml coverflow.caption, offsets.inc CF_*)
CF_NAME_ROWS, CF_ARTIST_ROWS = (233, 258), (262, 284)
TO_COVERFLOW = ['api', 'rest', 'tick 4', 'rest', 'key centre', 'api', 'rest']  # Home's fifth row with nothing playing


def jpeg_baseline(data):
    """What today's payload asks of a cache file before stb_image decodes it (patch/coverflow.c fx_fill, art_exists,
    names_of): its frame header as (width, height, components) when it is a whole baseline JPEG (SOI, an SOF0 of 8-bit
    samples, no progressive frame, EOI), else None."""
    if data[:2] != b'\xff\xd8' or data[-2:] != b'\xff\xd9':
        return None
    at, frame = 2, None
    while at + 4 <= len(data) and data[at] == 0xff:
        kind, size = data[at + 1], struct.unpack('>H', data[at + 2:at + 4])[0]
        if kind in (0xc2, 0xc1, 0xc3) or kind in range(0xc5, 0xd0) and kind not in (0xc8, 0xcc):
            return None  # progressive, extended or lossless: not what the cache holds
        if kind == 0xc0:
            p, h, w, n = struct.unpack('>BHHB', data[at + 4:at + 10])
            frame = (w, h, n) if p == 8 else None
        if kind == 0xda:  # the scan: the header is whole
            return frame
        at += 2 + size
    return None


def payload_reads(path):
    """Whether today's payload takes path as an album's cover: its name an art cache key (names_of's name_hash, 8 hex
    digits then .jpg), not the empty "no art" marker (build_art), and within stock's decoder's limits (a JPEG to 6 MB,
    4096 px a side, cf_decode)."""
    data = path.read_bytes()
    frame = jpeg_baseline(data)
    return bool(re.fullmatch('[0-9a-f]{8}\\.jpg', path.name)) and 0 < len(data) <= 6 << 20 and frame is not None and \
        max(frame[:2]) <= 4096


def cover_flow(binary, work):
    """Cover Flow, q2ui's own (ui/page_coverflow.c, docs/ui-rewrite.md#cover-flow-plan), step 1: on Vamp OS Home's Cover
    Flow row opening it (off Vamp OS still asking demo for coverflow_page); the shelf, the centre cover its texture
    pixel for pixel at rest between its neighbours mirrored; a tick moving the covers by the follow (an 81 ms time
    constant, exactly its curve) and a tick mid-run carrying the speed on; the caption naming the centre album over its
    artist, a long name the house marquee; the thumb (step 2): the wheel's own travel, 36 ticks a turn, the lists'
    momentum, the arch at speed, a turn back and a lift landing on a whole album; Centre opening the album's songs as the
    Library's Albums row does, Return going back; covers made on Vamp OS from Q2LIB/1's `art` written into the shared
    cache as today's payload reads them, never over a file there; and a held spin turning only the shelf's band, with
    no frame dropped or late by q2ui's own stats. Pictures to $Q2UI_PAGES/coverflow when set."""
    good = True
    keep = os.environ.get('Q2UI_PAGES')
    probe = folder(work, 60)
    with sqlite3.connect(probe/'library.db') as db:
        albums = [r[0] for r in db.execute('select distinct album from songtable order by album collate nocase')]
        first = [db.execute('select songer from songtable where album = ? order by track, name collate nocase, id',
                            (a,)).fetchone()[0] for a in albums]
    key = [art_key(first[i], albums[i]) for i in range(len(albums))]
    colours = [(200, 40, 40), (40, 200, 40), (40, 40, 200)]

    def run(name, lines, art, vamp=True, cover=None, page='home', longer='', config=''):
        held = {}

        def start(d):
            held['d'] = d
            if config:
                (d/'config.ini').write_text(config)
            if longer:  # every album's name made longer, its order kept
                with sqlite3.connect(d/'library.db') as db:
                    db.execute('update songtable set album = album || ?', (longer,))
            if not vamp:
                return
            (d/'vamp').mkdir()
            fixed = {'caps': [LIB_CAPS], 'art': [f'art id=1 file={cover}'] if cover else ['err none']}
            held['lib'] = Service(d/'vamp/lib.sock', 'Q2LIB/1', Library(d/'library.db', fixed))
            held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [PLAY_CAPS], 'now': [PLAY_IDLE]})
        opts = ('--page', page, '--api-dir', '@vamp', '--art', art) if vamp else ('--page', page, '--art', art)
        trace, pics, stats = script(binary, work, 60, lines, *opts, before=start, code=None)[:3]
        for k in ('lib', 'play'):
            if k in held:
                held[k].close()
        if keep:
            (pathlib.Path(keep)/'coverflow').mkdir(parents=True, exist_ok=True)
            for pic in pics:
                save_png(pics[pic], pathlib.Path(keep)/'coverflow'/f'{name}-{pic}.png')
        d = held['d']
        raw = (d/'trace').read_text()
        frames = [dict((k, float(v)) for k, v in (p.split('=', 1) for p in f.split() if '=' in p))
                  for f in raw.splitlines() if ' albums=' in f]
        asked = [g for g in held['lib'].lines[1:] if g.startswith('art ')] if 'lib' in held else []
        rows = {p.stem: p.read_text().splitlines() for p in d.glob('*.txt')}
        return frames, pics, stats, rows, asked, raw, d

    # the shelf: the first three albums' covers in the cache, the rest the placeholder
    art = pathlib.Path(tempfile.mkdtemp(dir=work))
    for i, rgb in enumerate(colours):
        png(art/f'{key[i]:08x}.jpg', 160, 160, rgb)
    fr, pics, stats, _, asked, raw, d = run('shelf', TO_COVERFLOW + ['shot @rest.ppm', 'tick 1', 'run 33', 'shot @turning.ppm', 'rest',
                                                                   'shot @next.ppm'], art)
    good &= check("On Vamp OS Home's Cover Flow row opens q2ui's Cover Flow, no toast and demo asked for nothing",
                  stats.get('top') == 'coverflow' and 'toast=on' not in raw and not (d/'ask').exists() and bool(fr),
                  (stats.get('top'), 'toast=on' in raw))
    p = pics.get('rest')
    inside = [p.at(x, y) for x in range(107 + 8, 267 - 8) for y in range(CF_TOP_Y + 8, CF_TOP_Y + 160 - 8)] if p else []
    good &= check('At rest the centre cover is its texture pixel for pixel, 160 px square from y 71, its corners rounded',
                  bool(inside) and set(inside) == {colours[0]} and p.at(107, CF_TOP_Y) != colours[0] and p.at(187, CF_TOP_Y) == colours[0]
                  and p.at(187, CF_TOP_Y - 1) == (0, 0, 0) and p.at(187, CF_TOP_Y + 160) != colours[0],
                  (set(inside), p.at(107, CF_TOP_Y) if p else None))
    right = [p.at(x, 150) for x in range(268, 330)] if p else []
    good &= check('... the next album turned and dimmed beside it on the right (192 of 256 one out)',
                  any(c[1] > 100 and c[1] < 200 and c[0] < 60 for c in right), right[::12])
    good &= check('... and the status row is not part of the band a frame turns', bool(fr) and min(f['band0'] for f in fr) >= 58
                  and max(f['band1'] for f in fr) <= 58 + 220, (min(f['band0'] for f in fr), max(f['band1'] for f in fr)) if fr else None)
    t = pics.get('turning')
    good &= check('Mid-turn the next cover is coming in: the picture differs from rest and from the next rest',
                  t and pics.get('next') and t.rgb != p.rgb and t.rgb != pics['next'].rgb and pics['next'].at(187, 151) == colours[1],
                  pics['next'].at(187, 151) if pics.get('next') else None)

    # the caption (patch/coverflow.c titles): the centre album's name over its artist under the covers, centred, named
    # again as the covers pass an album
    def inked(pic, y0, y1, least=90):
        return [(x, y) for y in range(y0, y1) for x in range(W) if pic and max(pic.at(x, y)) >= least]
    name0, artist0, name2 = inked(p, *CF_NAME_ROWS), inked(p, *CF_ARTIST_ROWS), inked(pics.get('next'), *CF_NAME_ROWS)
    whitest = max((max(p.at(x, y)) for x, y in name0), default=0), max((max(p.at(x, y)) for x, y in artist0), default=0)
    good &= check("At rest the caption names the centre album over its artist, centred under the covers: the album in "
                  "Text Primary, the artist quieter",
                  bool(name0) and bool(artist0) and abs((min(x for x, _ in name0) + max(x for x, _ in name0)) / 2 - 187.5) <= 3
                  and abs((min(x for x, _ in artist0) + max(x for x, _ in artist0)) / 2 - 187.5) <= 3
                  and whitest[0] >= 240 and 90 <= whitest[1] < 220 and fr[0].get('named') == 0,
                  (len(name0), len(artist0), whitest, fr[0].get('named') if fr else None))
    good &= check("... named again as the covers move: each frame names the album nearest the middle, the next album's "
                  "name another", bool(fr) and all(f.get('named') == round(f['pos']) % f['albums'] for f in fr)
                  and set(name2) != set(name0) and bool(name2),
                  [(f['pos'], f.get('named')) for f in fr if f.get('named') != round(f['pos']) % f['albums']][:3])
    _, pics, _, _, _, _, _ = run('marquee', TO_COVERFLOW + ['tick 1', 'run 300', 'shot @held.ppm', 'run 500', 'shot @still.ppm',
                                                            'run 1500', 'shot @ran.ppm'], art,
                                 longer=' and a name that goes on well past the width of the box')
    held, still, ran = (inked(pics.get(k), *CF_NAME_ROWS) for k in ('held', 'still', 'ran'))
    good &= check("A name wider than its box is the house marquee: held at the box's left edge for 1.5 s from being named, "
                  "then running, never drawn outside the box",
                  bool(held) and held == still and set(ran) != set(held) and 36 <= min(x for x, _ in held) <= 40
                  and all(36 <= x < 339 for x, _ in held + ran),
                  (min((x for x, _ in held), default=None), max((x for x, _ in ran), default=None), held == still))

    # the follow: one tick from rest, the position frame by frame on 1 - (1 + t / tau) e^(-t / tau), never past the goal
    fr, _, _, _, _, _, _ = run('follow', TO_COVERFLOW + ['tick 1', 'run 900'], art)
    moving = [f for f in fr if f['goal'] == 1]
    t0 = moving[0]['t'] - 1e6 / 60 if moving else 0
    err = max((abs(f['pos'] - (1 - (1 + (f['t'] - t0) / 1e6 / CF_FOLLOW_TAU) * math.exp(-(f['t'] - t0) / 1e6 / CF_FOLLOW_TAU)))
               for f in moving if f['pos'] < 1), default=9)
    good &= check('A tick moves the covers an album by the follow, a time constant of 81 ms: each frame on its curve',
                  err < 2e-3 and moving and moving[-1]['pos'] == 1 and max(f['pos'] for f in moving) <= 1,
                  f'largest error {err:.4f} albums over {len(moving)} frames')
    fr, _, _, _, _, _, _ = run('carry', TO_COVERFLOW + ['tick 1', 'run 50', 'tick 1', 'run 900'], art)
    pos = [f['pos'] for f in fr if f['goal'] >= 1]
    steps = [b - a for a, b in zip(pos, pos[1:])]
    at = next((i for i, f in enumerate([f for f in fr if f['goal'] >= 1]) if f['goal'] == 2), 0)
    good &= check('A tick mid-run carries the speed on: the covers never slow at it, never pass the goal and rest on it',
                  bool(steps) and min(steps) >= 0 and steps[at - 1] >= steps[at - 2] and pos[-1] == 2 and max(pos) <= 2,
                  [round(s, 3) for s in steps[max(0, at - 3):at + 2]])

    # the thumb (patch/coverflow_thumb.c, docs/internals.md#coverflow-thumb): the wheel's own travel, 36 ticks a turn at
    # Wheel Sensitivity's 50%, an album a tick while slow, the lists' momentum as a spin goes on, the arch at speed
    crawl = ['wheel 6 1', 'run 150'] * 10  # 60 units, each 6 a pause past WA_RUN_MS: no run, an album a tick
    fr, _, _, _, _, _, _ = run('crawl', TO_COVERFLOW + crawl + ['wheel lift', 'rest'], art)
    good &= check("A slow thumb moves the covers an album each tick of its travel, 36 ticks a turn: 60 units less the one "
                  "of shake is 10 albums, landed on and named", bool(fr) and fr[-1].get('goal') == 10 and fr[-1]['pos'] == 10
                  and fr[-1].get('named') == 10 and fr[-1].get('thumb') == 0,
                  (fr[-1].get('goal'), fr[-1]['pos'], fr[-1].get('named'), fr[-1].get('thumb')) if fr else None)
    fr, _, _, _, _, _, _ = run('crawl100', TO_COVERFLOW + crawl + ['wheel lift', 'rest'], art, config='[Q2POD]\nWHEELSENSITIVITY=100\n')
    good &= check("... and Wheel Sensitivity scales it as the payload's (coverflow_thumb.c): at 100% the same 60 units are 21 "
                  "albums, (60 - 1) x 36 x 100 / 10000", bool(fr) and fr[-1].get('goal') == 21 and fr[-1]['pos'] == 21,
                  (fr[-1].get('goal'), fr[-1]['pos']) if fr else None)
    fr, pics, _, _, _, _, _ = run('spin', TO_COVERFLOW + ['wheel 45 8', 'shot @arch.ppm', 'wheel lift', 'rest', 'shot @landed.ppm'], art)
    spun = [f for f in fr if f.get('thumb')]
    ticks = (45 * 8 - 1) * 36 * 50 // 10000
    good &= check("A fast thumb gains the lists' momentum: more than an album a tick once the spin has gone on, at most "
                  "eight, and the covers land on a whole album", bool(spun) and ticks * 1.3 < fr[-1].get('goal', 0) <= 8 * ticks
                  and fr[-1]['pos'] == fr[-1]['goal'] == round(fr[-1]['goal']), (ticks, fr[-1].get('goal') if fr else None))
    good &= check("... the caption naming the album the wheel has got to, ahead of the covers, never behind them",
                  bool(spun) and all(f['named'] == round(f['goal']) % f['albums'] for f in spun if abs(f['vel']) < 4)
                  and all((f['named'] - round(f['pos'])) % f['albums'] <= f['albums'] // 2 for f in spun)
                  and any((f['named'] - round(f['pos'])) % f['albums'] >= 2 for f in spun),
                  [(f['pos'], f['goal'], f['named']) for f in spun[-3:]])
    a = pics.get('arch')
    good &= check("... and at speed the covers arch: formed fully, the middle cover pushed back to the side covers' depth, "
                  "then gone as they land, the landing the shelf at rest to the byte",
                  bool(spun) and max(f['arch'] for f in spun) > .9 and fr[-1]['arch'] == 0 and a
                  and a.at(187, CF_TOP_Y + 2) == (0, 0, 0) and pics.get('landed') and max(pics['landed'].at(187, CF_TOP_Y + 2)) > 0,
                  (max((f['arch'] for f in spun), default=None), a.at(187, CF_TOP_Y + 2) if a else None))
    fr, _, _, _, _, _, _ = run('back', TO_COVERFLOW + ['wheel 30 8', 'wheel 1 -3', 'wheel lift', 'rest'], art)
    turn = next((i for i, f in enumerate(fr) if f.get('dir') == -1), None)
    good &= check("Turning back drops what the wheel had queued past half an album of the covers, and they come to rest "
                  "on a whole album", turn is not None and fr[turn]['goal'] <= fr[turn]['pos'] + .5
                  and fr[-1]['pos'] == fr[-1]['goal'] == round(fr[-1]['goal']),
                  (fr[turn]['pos'], fr[turn]['goal'], fr[-1]['goal']) if turn is not None else None)

    # Centre: the album's songs, as the Library's Albums row opens them; Return goes back
    _, _, stats, rows, _, _, _ = run('centre', TO_COVERFLOW + ['tick 2', 'rest', 'key centre', 'rest', 'rows @songs.txt', 'key return',
                                                            'rest', 'key return', 'rest'], art)
    _, _, _, lib_rows, _, _, _ = run('library', ['api', 'rest', 'key centre', 'rest', 'tick 3', 'rest', 'key centre', 'rest', 'tick 2',
                                                 'rest', 'key centre', 'rest', 'rows @songs.txt'], art)
    good &= check("Centre opens the centre album's songs, those the Library's Albums row opens; Return twice is Home again",
                  rows.get('songs') and rows.get('songs') == lib_rows.get('songs') and stats.get('top') == 'home',
                  (rows.get('songs', [])[:2], lib_rows.get('songs', [])[:2], stats.get('top')))

    # touch (patch/coverflow.c touch, docs/internals.md#coverflow-touch): a drag moves the covers with the finger, 90 px
    # an album; a release glides on at its speed; a tap brings a side cover to the middle or opens the middle one
    fr, _, _, _, _, _, _ = run('drag', TO_COVERFLOW + ['touch 300 150', 'move 290 150', 'move 200 150', 'move 110 150',
                                                       'run 100', 'lift', 'rest'], art)
    held = [f['pos'] for f in fr if f.get('touch')]
    good &= check('A drag moves the covers with the finger from where it passed the slop, an album each 90 px, and a '
                  'finger at rest before it lifts throws nothing', set(held) == {0.0, 1.0, 2.0} and fr[-1]['pos'] == 2
                  and fr[-1].get('named') == 2, (sorted(set(held)), fr[-1]['pos'] if fr else None))
    fr, _, _, _, _, _, _ = run('flick', TO_COVERFLOW + ['swipe 300 150 120 150 200', 'rest'], art)
    after = [f['pos'] for f in fr if not f.get('touch') and f['pos'] > 0]
    # 165 px dragged past the slop at 900 px/s: 1.83 albums under the finger, then 10 albums a second for 400 ms
    good &= check('... a flick glides on past the finger at its speed, never back against it, to a whole album',
                  bool(after) and fr[-1]['pos'] == round(fr[-1]['pos']) >= after[0] + 3 and all(b >= a for a, b in zip(after, after[1:])),
                  (after[:1], fr[-1]['pos'] if fr else None))
    _, _, stats, rows2, _, _, _ = run('tap', TO_COVERFLOW + ['touch 300 150', 'lift', 'rest', 'touch 300 150', 'lift', 'rest',
                                                            'touch 187 150', 'lift', 'rest', 'rows @songs.txt'], art)
    good &= check("A tap on a side cover brings it to the middle, one on the middle cover opens its songs, as Centre does",
                  rows2.get('songs') and rows2.get('songs') == rows.get('songs'), (rows2.get('songs', [])[:1], rows.get('songs', [])[:1]))
    fr, _, _, _, _, _, _ = run('catch', TO_COVERFLOW + ['tick 4', 'run 50', 'touch 187 150', 'run 300', 'lift', 'rest'], art)
    caught = [f['pos'] for f in fr if f.get('touch')]
    at = caught[0] if caught else None
    good &= check('A touch catches the moving covers where they are, held there while it stays, and its lift settles them '
                  'on the nearest album', at is not None and 0 < at < 3 and set(caught) == {at}
                  and fr[-1]['pos'] == fr[-1]['goal'] == round(at), (sorted(set(caught))[:3], fr[-1]['pos'] if fr else None))

    # covers made on Vamp OS: album 0 has the payload's empty "no art" marker, album 1 a cover of its own; album 2 none
    art = pathlib.Path(tempfile.mkdtemp(dir=work))
    (art/f'{key[0]:08x}.jpg').write_bytes(b'')
    png(art/f'{key[1]:08x}.jpg', 160, 160, colours[1])
    before = {q.name: (q.read_bytes(), q.stat().st_mtime_ns) for q in art.iterdir()}
    cover = pathlib.Path(tempfile.mkdtemp(dir=work))/'cover.png'
    png(cover, 240, 120, (30, 160, 220))  # wide: fitted whole, between black bars
    fr, pics, _, _, asked, _, _ = run('made', TO_COVERFLOW + ['tick 2', 'rest', 'shot @made.ppm'], art, cover=cover)
    made = art/f'{key[2]:08x}.jpg'
    good &= check("On Vamp OS a cover the cache has none of is made from Q2LIB/1's art of its album's first song",
                  bool(asked) and made.exists() and pics.get('made') and pics['made'].at(187, 151) == (30, 160, 220)
                  and pics['made'].at(187, CF_TOP_Y + 20) == (0, 0, 0), (asked[:2], made.exists()))
    good &= check("... written into the cache as today's payload reads it: <key>.jpg, a baseline 160 x 160 JPEG of three "
                  "components, whole, and no name of q2ui's own left behind",
                  made.exists() and payload_reads(made) and jpeg_baseline(made.read_bytes()) == (160, 160, 3)
                  and not list(art.glob('*.q2ui')), (sorted(q.name for q in art.iterdir())[:4]))
    after = {q.name: (q.read_bytes(), q.stat().st_mtime_ns) for q in art.iterdir() if q.name in before}
    good &= check('... and a file already in the cache, the empty "no art" marker among them, is never written over or deleted',
                  after == before, sorted(set(before) - set(after)) or [n for n in before if before[n] != after.get(n)])
    names = sorted(q.name for q in art.iterdir())
    fr, pics, _, _, _, _, _ = run('read', ['rest', 'tick 2', 'rest', 'shot @read.ppm'], art, vamp=False, page='coverflow')
    got = pics['read'].at(187, 151) if pics.get('read') else None
    good &= check("Off Vamp OS the cache is only read: the cover q2ui made is shown from its file, and nothing is written",
                  got and all(abs(a - b) <= 6 for a, b in zip(got, (30, 160, 220))) and sorted(q.name for q in art.iterdir()) == names,
                  got)

    # off Vamp OS the row still asks demo for its page (today's Vamp keeps demo's Cover Flow)
    _, _, _, _, _, _, d = run('demo', ['rest', 'tick 4', 'rest', 'key centre', 'rest'], art, vamp=False)
    asked_demo = (d/'ask').read_text().strip() if (d/'ask').exists() else ''
    good &= check("Off Vamp OS Home's Cover Flow row still asks demo for coverflow_page", asked_demo == 'coverflow_page', asked_demo)

    # a held spin, live: no frame dropped or late by q2ui's own stats, and only the shelf's band turned
    run_ = Run(binary, work, 400, '--page', 'coverflow')
    try:
        run_.rest()
        base = run_.stats()
        run_.ticks(60, 0.03)
        s = run_.rest()
        moved = s['frames'] - base['frames']
        good &= check('A held spin (60 ticks 30 ms apart): no frame dropped or late by q2ui\'s stats, under a refresh\'s work',
                      moved > 30 and s['dropped'] == base['dropped'] and s['late'] == base['late'] and s['work_us_max'] < 16667,
                      f"{moved} frames, dropped {base['dropped']} -> {s['dropped']}, late {base['late']} -> {s['late']}, "
                      f"work max {s['work_us_max']} us")
        good &= check('... each frame turning the shelf\'s band, not the screen (under 90,000 px a frame, the screen 120,000)',
                      s['px_turned_per_frame'] < 90000, s['px_turned_per_frame'])
    finally:
        run_.proc.kill(), run_.proc.wait(timeout=5), os.close(run_.queue)
    return good


def lib_reload_vamp(binary, work):
    """The library read again on Vamp OS (ui/lib.c lib_reload, docs/ui-rewrite.md#reading-it-again): the stand-in
    Q2LIB/1 writes library.db again whole (renamed over the old, as q2libd writes it) and says `changed library`, and
    the script waits on q2ui's own word that it swapped the new library in (`library 1`: the trace's lib gen=1), never
    a set time. Grown, by songs, an album and an artist that sort before every one there (so every song's and album's
    number moves) and a song put first in the album under test, each page keeps the same song or album selected and
    Centre plays or opens that one: Songs, Albums, an album's songs, Most Played, Ratings' Top Rated and its Albums
    shelf, Years' albums, Up Next, Now Playing's More (Look up Album), Folder view and Cover Flow. Shrunk under a page,
    its item gone, the page drops to its list's top and q2ui runs on (exit 0)."""
    good = True
    n = 60
    q = lambda v: urllib.parse.quote(v, safe='')  # noqa: E731
    base = pathlib.Path(tempfile.mkdtemp(dir=work))/'library.db'
    fixture.make(n, base)  # the library every run's q2ui reads first (script's folder(work, n))
    with sqlite3.connect(base) as db:
        songs = {i: (t, al, ar) for i, t, al, ar in db.execute('select id, name, album, songer from songtable')}
    seen = {}
    for t, al, _ in songs.values():
        seen[t] = seen.get(t, 0) + 1
        seen[('album', al)] = seen.get(('album', al), 0) + 1
    by_title = {t: i for i, (t, _, _) in songs.items() if seen[t] == 1}
    albums = sorted({al for _, al, _ in songs.values()}, key=str.lower)  # lib.c's album order: strcasecmp
    # the album under test: one song, its title the library's alone, a few albums in, so a move by one shows
    pick = next(k for k, al in enumerate(albums) if k >= 3 and seen[('album', al)] == 1
                and any(a == al and t in by_title for t, a, _ in songs.values()))
    album = albums[pick]
    a_id = next(i for i, (t, al, _) in songs.items() if al == album)
    a_title, _, a_artist = songs[a_id]
    others = [i for i in sorted(by_title.values()) if songs[i][1] != album][:3]  # three more songs, each of its own title
    into = '0 Into The Album'

    def add(db, title, al, ar, track):
        db.execute(f'insert into songtable({",".join(fixture.COLUMNS)}) values ({",".join("?" * len(fixture.COLUMNS))})',
                   (f'{title}.flac', f'/mnt/mmc/Music/{ar}/{al}/{title}.flac', al, ar, 'Test Tones', title, '', ar, 2001, track,
                    1000, 0, 0, 1794900000, 48, 16, 44100))

    def grow(db):  # an album, an artist and songs first in every order, and a song first in the album under test
        for k in range(3):
            add(db, f'0 New Song {k}', '0 New Album', '0 New Artist', k + 1)
        add(db, into, album, a_artist, 0)

    def shrink(*ids):
        return lambda db: db.execute(f'delete from songtable where id in ({",".join(map(str, ids))})')

    def run(lines, change=None, page='home', lib=None, play=None, model=None, now=PLAY_IDLE + ' wait=0 down=0', code=None):
        held = {}

        def start(d):
            (d/'vamp').mkdir()
            if model:
                model.titles = {i: s[0] for i, s in songs.items()}
                held['play'] = model.service(d/'vamp/play.sock')
            else:
                held['play'] = Service(d/'vamp/play.sock', 'Q2PLAY/1', {'caps': [NP_CAPS], 'now': [now], 'rating 0': ['err none'],
                                                                        **(play or {})}, threads=True)
            # no covers (art.c's worker would wait 2 s on each `art` an ok left unanswered)
            held['lib'] = Service(d/'vamp/lib.sock', 'Q2LIB/1', {'caps': [LIB_CAPS], 'art': ['err none'], **(lib or {})})
            if change:
                def rewrite():  # once the script's `told @go` has made the file (30 s at most, as Service's hold)
                    for _ in range(3000):
                        if (d/'go').exists():
                            break
                        time.sleep(0.01)
                    else:
                        return
                    shutil.copy(d/'library.db', d/'library.new')
                    db = sqlite3.connect(d/'library.new')
                    change(db)
                    db.commit()
                    db.close()
                    os.replace(d/'library.new', d/'library.db')
                    held['lib'].watch('changed library')
                threading.Thread(target=rewrite, daemon=True).start()
        try:
            trace, _, stats, (_, _, d) = script(binary, work, n, lines, '--page', page, '--api-dir', '@vamp', '--api', 'auto',
                                                queue=True, before=start, code=code)
            out = {k: dumped(d, f'{k}.txt') for k in ('rows', 'after', 'then', 'back')}
            out['cur'] = int(trace[-1]['sel']) if trace and isinstance(trace[-1].get('sel'), float) else 0
            text = (d/'trace').read_text().splitlines() if (d/'trace').exists() else []
            at = next((k for k, x in enumerate(text) if ' lib gen=' in x), None)
            out['gen'] = int(re.search(r'lib gen=(\d+)', text[at]).group(1)) if at is not None else 0
            out['sel'] = next((int(re.search(r' sel=(-?\d+)', x).group(1)) for x in text[at + 1:] if ' sel=' in x), None) \
                if at is not None else None
            out['stats'], out['play'] = stats, list(held['play'].lines)
            out['watched'] = held['lib'].watcher is not None
            return out
        finally:
            for v in held.values():
                v.close()

    def titles(rows):
        return [r.split('\t')[0] for r in rows]

    def ticks(got, label):
        """the ticks from the row selected now to the row of that title, one at a time past a few (row_ticks')"""
        k = titles(got['rows']).index(label) - got['cur']
        return ([f'tick {k}'] if abs(k) <= 8 else [x for _ in range(abs(k)) for x in (f'tick {1 if k > 0 else -1}', 'run 250')]) + ['rest']

    def walk(path, lines=('api', 'rest'), **kw):
        lines = list(lines)
        for name in path:
            got = run(lines + ['api', 'rest', 'rows @rows.txt'], **kw)
            if name not in titles(got['rows']):
                raise ValueError(f'no {name!r} among {titles(got["rows"])}')
            lines += ['api', 'rest'] + ticks(got, name) + ['run 1000', 'key centre', 'api', 'rest']
        return lines

    def played(said):
        """the id a play's list starts at (play AT SHUFFLE N, then its N ids), the last play's; None with none"""
        for k in range(len(said) - 1, -1, -1):
            m = re.fullmatch(r'play (\d+) (\d+) (\d+)', said[k])
            if m:
                ids = said[k + 1:k + 1 + int(m[3])]
                return int(ids[int(m[1])]) if int(m[1]) < len(ids) else None
        return None

    def selected(got):
        rows = titles(got['after'])
        return rows[got['sel']] if got['sel'] is not None and 0 <= got['sel'] < len(rows) else None

    tail = ['told @go', 'library 1', 'rest', 'rows @after.txt', 'key centre', 'api', 'rest', 'rows @then.txt']
    album_rows = [into, a_title]  # the album under test's songs in the grown library, by track

    def same(what, lines, label, then=None, play_id=None, **kw):
        """a reload under a page with label selected: the same row selected, and Centre plays play_id or opens then"""
        try:
            got = run(lines + tail, grow, code=0, **kw)
        except RuntimeError as e:
            return check(f'{what}: the library read again with it open', False, str(e))
        ok = got['gen'] == 1 and selected(got) == label
        ok &= (then is None or titles(got['then']) == then) and (play_id is None or played(got['play']) == play_id)
        return check(f'{what}: read again under it ({len(songs)} songs, 4 more first), {label!r} stays selected and Centre '
                     + (f'plays it (id {play_id})' if play_id else f'opens it ({then})'), ok,
                     f"gen={got['gen']} sel={got['sel']} {selected(got)!r} then={titles(got['then'])[:4]} "
                     f"played={played(got['play'])} watched={got['watched']}")

    def to_label(lines, label, **kw):
        got = run(lines + ['api', 'rest', 'rows @rows.txt'], **kw)
        if label not in titles(got['rows']):
            raise ValueError(f'no {label!r} among {titles(got["rows"])[:12]}')
        lines = lines + ['api', 'rest']
        for _ in range(3):  # a heading the wheel passes over (Up Next's) takes no tick: ticked again from where it came
            lines += ticks(got, label)
            got = run(lines + ['rows @rows.txt'], **kw)  # there, by the trace
            if 0 <= got['cur'] < len(got['rows']) and titles(got['rows'])[got['cur']] == label:
                return lines
        raise ValueError(f'{label!r} not reached: row {got["cur"]} of {titles(got["rows"])[:12]}')

    try:
        # Songs: a song a dozen rows down
        lines = walk(['Library', 'Songs'])
        rows = run(lines + ['rows @rows.txt'])['rows']
        label = next(t for t in titles(rows)[12:] if t in by_title)
        on_song = to_label(lines, label)
        good &= same('Songs', on_song, label, play_id=by_title[label])
        try:
            got = run(on_song + ['told @go', 'library 1', 'rest', 'rows @after.txt'], shrink(by_title[label], *others[:2]), code=0)
            good &= check('Songs: shrunk under it, the selected song gone, it drops to its top (the Shuffle row) and runs on',
                          got['gen'] == 1 and got['sel'] == 0 and len(got['after']) == n - 2, f"gen={got['gen']} sel={got['sel']} "
                          f"rows={len(got['after'])}")
        except RuntimeError as e:
            good &= check('Songs: shrunk under it, q2ui runs on', False, str(e))

        # Albums, and the album's songs
        on_albums = walk(['Library', 'Albums'])
        on_album = to_label(on_albums, album)
        good &= same('Albums', on_album, album, then=album_rows)
        in_album = walk([album], on_album)
        good &= same("An album's songs", in_album, a_title, play_id=a_id)
        try:
            got = run(in_album + ['told @go', 'library 1', 'rest', 'rows @after.txt', 'key return', 'rest', 'rows @back.txt'],
                      shrink(a_id), code=0)
            good &= check("An album's songs: shrunk under it, the album wholly gone, it is an empty list, and Return goes back "
                          'to Albums, which no longer has it', got['gen'] == 1 and got['after'] == [] and got['back']
                          and album not in titles(got['back']), f"gen={got['gen']} {got['after']} {titles(got['back'])[:6]}")
        except RuntimeError as e:
            good &= check("An album's songs: shrunk under it, q2ui runs on", False, str(e))

        # Most Played and Ratings' Top Rated: rows from the ids Q2PLAY/1 gave, titled from the library
        three = [others[0], a_id, others[1]]
        plays = {'plays': [f'played id={i} plays={9 - k}' for k, i in enumerate(three)] + ['ok']}
        on_mp = to_label(walk(['Library', 'Most Played'], play=plays), a_title, play=plays)
        good &= same('Most Played', on_mp, a_title, play=plays, play_id=a_id)
        got = run(on_mp + ['told @go', 'library 1', 'rest', 'rows @after.txt'], shrink(a_id), play=plays, code=0)
        good &= check('Most Played: shrunk under it, its selected song gone, the row is left out and it drops to its top',
                      got['gen'] == 1 and titles(got['after']) == [songs[others[0]][0], songs[others[1]][0]] and got['sel'] == 0,
                      f"{titles(got['after'])} sel={got['sel']}")
        rated = {'rated stars=4-5': [f'rated id={i} stars={5 - k % 2}' for k, i in enumerate(three)] + ['ok'],
                 'rated albums': [f'album name={q(songs[i][1])} artist={q(songs[i][2])} year=2001 songs=1 first={i}'
                                  for i in three] + ['ok']}
        on_rt = to_label(walk(['Library', 'Ratings', 'Top Rated'], play=rated), a_title, play=rated)
        good &= same("Ratings' Top Rated", on_rt, a_title, play=rated, play_id=a_id)
        shelf = walk(['Library', 'Ratings', 'Albums'], play=rated) + ['tick 1', 'run 250', 'rest']
        got = run(shelf + tail, grow, play=rated, code=0)
        good &= check("Ratings' Albums shelf: read again under it, it stays on the second rated album and Centre opens it",
                      got['gen'] == 1 and got['sel'] == 1 and titles(got['then']) == album_rows,
                      f"gen={got['gen']} sel={got['sel']} then={titles(got['then'])}")

        # Years: a decade's album rows hold Q2LIB/1's first ids
        era = decade_answer(['decade year=2000 albums=3'], {2000: [
            f'album name={q(songs[i][1])} artist={q(songs[i][2])} year=2001 songs=1 first={i}' for i in three]})
        decades = {'decades': era, 'albums': era}
        on_year = to_label(walk(['Library', 'Years', '2000s'], lib=decades), album, lib=decades)
        good &= same('Years', on_year, album, lib=decades, then=album_rows)

        # Folder view: a folder's songs, by Q2LIB/1's ids
        tree = {'/mnt/mmc': [folder_song(i, songs[i][0], k + 1, 100) for k, i in enumerate(three)]}
        folders = {'folder': folder_answer(tree)}
        on_folder = to_label(walk(['Folders'], lib=folders), a_title, lib=folders)
        good &= same('Folder view', on_folder, a_title, lib=folders, play_id=a_id)

        # Now Playing's More: Look up Album opens the album of the song playing, found again
        now = np_now(id=a_id, title=q(a_title), artist=q(a_artist), album=q(album))
        more = ['api', 'rest', 'down centre', 'hold centre', 'rest', 'api', 'run 50', 'rest']
        on_more = to_label(more, 'Look up Album', page='now', now=now)
        good &= same("Now Playing's More", on_more, 'Look up Album', page='now', now=now, then=album_rows)

        # Up Next: the queue's rows titled from the library by id
        queue = [others[0], others[1], a_id, others[2]] + [i for i in sorted(by_title.values()) if i not in three][:4]
        model = lambda: PlayQueue(ids=queue, nxt=1)  # noqa: E731
        got = run(more + ['rows @rows.txt'], page='now', model=model())
        on_queue = more + ticks(got, 'Queue') + ['run 1000', 'key centre', 'rest', 'api', 'rest', 'api', 'rest']
        before = run(on_queue + ['rows @rows.txt'], page='now', model=model())['rows']
        on_un = to_label(on_queue, a_title, page='now', model=model())
        m = model()
        try:
            got = run(on_un + tail, grow, page='now', model=m, code=0)
        except RuntimeError as e:
            got = {'gen': 0, 'sel': None, 'after': [], 'play': [str(e)]}
        asked = [x for x in got['play'] if x.startswith('queue play ')]
        good &= check('Up Next: read again under it, its rows are the same songs, the same one selected, and Centre plays '
                      'that place', got['gen'] == 1 and titles(got['after']) == titles(before) and selected(got) == a_title
                      and asked and queue[int(asked[-1].split()[2])] == a_id,
                      f"gen={got['gen']} {selected(got)!r} {titles(got['after'])[:5]} {asked}")

        # Cover Flow, Home's own: the album under test at the middle
        on_cf = walk(['Cover Flow']) + [x for _ in range(pick) for x in ('tick 1', 'run 250')] + ['rest']
        got = run(on_cf + tail, grow, code=0)
        good &= check('Cover Flow: read again under it, the same album stays in the middle (one place on, the new album '
                      'first) and Centre opens it', got['gen'] == 1 and got['sel'] == pick + 1 and titles(got['then']) == album_rows,
                      f"gen={got['gen']} sel={got['sel']} (was {pick}) then={titles(got['then'])}")
        got = run(on_cf + ['told @go', 'library 1', 'rest'], shrink(a_id), code=0)
        good &= check("Cover Flow: shrunk under it, the middle album gone, it rests on the shelf's first album and runs on",
                      got['gen'] == 1 and got['sel'] == 0, f"gen={got['gen']} sel={got['sel']}")
        good &= check('The stats say the reads: one read, its time, and the swap on the loop under 50 ms',
                      got['stats'].get('lib_generation') == 1 and got['stats'].get('lib_reloads') == 1
                      and 0 <= got['stats'].get('lib_swap_us', 1 << 30) < 50000, str({k: v for k, v in got['stats'].items()
                                                                                      if k.startswith('lib_')}))
    except (RuntimeError, ValueError) as e:
        good &= check('Each page is reached by its rows\' labels', False, str(e))
    return good


def main():
    flags = ('--allow-skip', '--docs-latest')
    only = [a for a in sys.argv[1:] if a not in flags]
    docs_good = True
    if not only or 'vampdocs' in only:  # the pinned protocol pages against the branch's tip; needs no q2ui
        docs_good = vamp_docs_drift('--docs-latest' in sys.argv[1:])
        if only == ['vampdocs']:
            return 0 if docs_good else 1
    try:  # the build's inputs; a compile that fails with them all there is a failure, not a skip
        ui.stb(), ui.stb_image(), ui.sqlite_include()
        if not ui.HOST_SQLITE.exists():
            raise SystemExit(f'no {ui.HOST_SQLITE}')
    except (SystemExit, OSError) as e:
        if '--allow-skip' in sys.argv[1:]:
            print(f'skipped: q2ui cannot be built here ({e})')
            return 0 if docs_good else 1
        print(f'test/ui.py: q2ui cannot be built here, missing {e} (--allow-skip to pass without it)')
        return 2
    binary, engine = ui.build('host'), ui.build('host', 'q2ui-test')
    good = docs_good
    with tempfile.TemporaryDirectory() as work:
        if not only or 'engine' in only:
            d = folder(work, 1)
            good &= subprocess.run([str(engine), d/'fb', d/'fonts', d/'library.db'], timeout=60).returncode == 0
            good &= pages_listed(engine)
        if not only or 'qr' in only:
            good &= qr_codes(engine, work)
        if not only or 'scripts' in only:
            good &= scripts(binary, work)
        if not only or 'pages' in only:
            good &= pages(binary, work)
        if not only or 'lyrics' in only:
            good &= lyrics_page(binary, work)
            good &= lyrics_fetch(binary, work)
            good &= lyrics_tap(binary, work)
            good &= lyrics_server(binary, work)
        if not only or 'live' in only:
            good &= live(binary, work)
            good &= live_stats(binary, work)
            good &= stats_default(binary, work)
            good &= stats_rests(binary, work)
            good &= frame_log(binary, work)
            good &= stats_window(binary, work)
            good &= fallback_readahead(binary, work)
            good &= input_log(binary, work)
            good &= lcd_site(binary, work)
            good &= routes(binary, work)
            good &= reload(binary, work)
            good &= early_hup(binary, work)
            good &= swap(binary, work)
        if not only or 'panel' in only:
            good &= panel(binary, work)
        if not only or 'status' in only:
            good &= status(binary, work)
        if not only or 'az' in only:
            good &= az_index(binary, work)
        if not only or 'captions' in only:
            good &= captions(binary, work, ('--page', 'home'))
        if not only or 'edit' in only:
            good &= edit_library(binary, work, ('--page', 'home'))
        if not only or 'menu' in only:
            good &= hold_menu(binary, work)
        if not only or 'clock' in only:
            good &= clock(binary, work)
        if not only or 'living' in only:
            good &= living(binary, work)
        if not only or 'night' in only:
            good &= night_shift(binary, work, ('--page', 'home'))
        if not only or 'playing' in only:
            good &= playing_row(binary, work)
        if not only or 'listtouch' in only:
            good &= list_touch(binary, work, ('--page', 'home'))
            good &= list_touch_device(binary, work, ('--page', 'home'))
        if not only or 'touchtune' in only:
            good &= touch_tuning(binary, work)
        if not only or 'touchdev' in only:
            good &= touch_device(binary, work, ('--page', 'home'))
        if not only or 'edithome' in only:
            good &= edit_home(binary, work, ('--page', 'home'))
        if not only or 'homeglyphs' in only:
            good &= home_glyphs(binary, work)
        if not only or 'songrows' in only:
            good &= song_rows(binary, work, ('--page', 'home'))
        if 'volunknown' in only:  # a tick before the level is known ('volume' runs it too)
            good &= volume_unknown(binary, work)
        if not only or 'volume' in only:
            good &= wheel_volume(binary, work)
            good &= volume_bar_motion(binary, work)
            good &= volume_unknown(binary, work)
            good &= volume_bar_touch(binary, work)
            good &= cc_slider_motion(binary, work)
            good &= volume_bar_cap(binary, work)
        if not only or 'absseed' in only:
            good &= abs_seeded(binary, work)
        if not only or 'light' in only:
            good &= light_default(binary, work, ('--page', 'home'))
        if not only or 'npstream' in only:
            good &= np_stream(binary, work) & np_more(binary, work)
        if not only or 'npmore' in only:  # Now Playing's More and its loading row over Vamp OS's words
            good &= np_loading(binary, work) & np_more_rows(binary, work) & np_playlists(binary, work) & np_delete(binary, work)
            good &= np_about(binary, work)
        if 'npmorerows' in only:  # More's rows, AB Repeat among them, alone ('npmore' runs it too)
            good &= np_more_rows(binary, work)
        if 'npabout' in only:  # About alone ('npmore' runs it too)
            good &= np_about(binary, work)
        if 'npdelete' in only:  # Delete Song alone ('npmore' runs it too)
            good &= np_delete(binary, work)
        if not only or 'librarymedia' in only:  # ... and on Vamp OS, from Q2LIB/1's media
            good &= library_media_vamp(binary, work)
            good &= media_folders_vamp(binary, work)
        if not only or 'folders' in only:  # Folder view on Vamp OS over Q2LIB/1's folder
            good &= folders_vamp(binary, work)
        if not only or 'folderroot' in only:  # Settings > Playback > Library > Folders > Folder Root on Vamp OS
            good &= folder_root_vamp(binary, work)
        if not only or 'ratings' in only:  # Library > Ratings on Vamp OS over Q2PLAY/1's rated
            good &= ratings_vamp(binary, work)
        if not only or 'years' in only:  # Library > Years on Vamp OS over Q2LIB/1's decades
            good &= years_vamp(binary, work)
        if not only or 'mostplayed' in only:  # Library > Most Played on Vamp OS over Q2PLAY/1's plays
            good &= most_played_vamp(binary, work)
        if not only or 'upnext' in only:  # Now Playing More's Queue: Up Next on Vamp OS over Q2PLAY/1's queue words
            good &= up_next(binary, work)
        if not only or 'libreload' in only:  # the library read again on Q2LIB/1's changed library, every page on its item
            good &= lib_reload_vamp(binary, work)
        if not only or 'api' in only:
            good &= api_play(binary, work) & api_status(binary, work)
        if not only or 'guest' in only:
            good &= guest_play(binary, work)
        if not only or 'radio' in only:
            good &= radio(binary, work)
        if not only or 'radiofollow' in only:
            good &= radio_follow(binary, work)
        if not only or 'search' in only:
            good &= search_page(binary, work)
        if not only or 'coverflow' in only:
            good &= cover_flow(binary, work)
        if not only or 'guestset' in only:
            good &= guest_settings(binary, engine, work)
        if not only or 'btdevice' in only:
            good &= bt_device(binary, work)
        if not only or 'strip' in only:
            good &= strip_entry(binary, work)
        if not only or 'wifinet' in only:
            good &= wifi_net(binary, work)
        if not only or 'striptouch' in only:
            good &= strip_touch(binary, work)
        if 'rests' in only:  # the stats across rests alone ('live' runs it too)
            good &= stats_rests(binary, work)
        if not only or 'kbdecode' in only:  # the QWERTY decoder's accuracy, measured
            good &= kb_decode(engine, work)
        if not only or 'kbtypes' in only:  # text entry under each kind of keyboard
            good &= kb_types(binary, work)
        if not only or 'kbmatrix' in only:  # every caller of text entry under every kind of keyboard, by the wheel and by touch
            good &= kb_matrix(binary, work, engine)
        if not only or 'ring' in only:  # the wheel raw, for a page that asks
            good &= ring_raw(binary, work)
        if not only or 'wheelscroll' in only:
            good &= wheel_scroll(binary, work)
        if 'minute' in only:  # live()'s rest check over the minute's turn, made to happen (up to a minute's wait)
            good &= live_minute(binary, work)
        if 'lcdsite' in only:  # --lcd-site alone ('live' runs it too)
            good &= lcd_site(binary, work)
        if 'inputlog' in only:  # the stats' input log alone ('live' runs it too)
            good &= input_log(binary, work)
        if 'readahead' in only:  # the fallback face's read-ahead alone ('live' runs it too)
            good &= fallback_readahead(binary, work)
        if 'framelog' in only:  # --frame-log alone ('live' runs it too)
            good &= frame_log(binary, work)
            good &= stats_window(binary, work)
        if 'btdevices' in only:  # demo's Bluetooth devices alone ('pages' runs it too)
            good &= bt_devices(binary, work, ('--page', 'home'))
        if 'danger' in only:  # the danger card alone ('pages' runs it too)
            good &= danger_card(binary, work, ('--page', 'home'))
        if not only or 'dark' in only:
            good &= screen_dark(binary, work)
        if not only or 'games' in only:  # Home > Games and the Evening Puzzle on Vamp OS
            good &= games(binary, work)
        if not only or 'vampmissing' in only:
            good &= vamp_missing(binary, work)
        if not only or 'vampset' in only:
            good &= vamp_set(binary, work)
        if not only or 'battery' in only:  # Settings > Battery on Vamp OS
            good &= battery_vamp(binary, work)
            good &= sleep_vamp(binary, work)
        if not only or 'controls' in only:  # Settings > Controls on Vamp OS
            good &= controls(binary, work)
        if not only or 'displayvamp' in only:  # Settings > Display on Vamp OS
            good &= display_vamp(binary, work)
        if not only or 'playset' in only:  # Settings > Playback on Vamp OS
            good &= playset_vamp(binary, work)
        if not only or 'eq' in only:  # Settings > Playback > EQ on Vamp OS
            good &= eq_vamp(binary, work)
        if not only or 'displaykeys' in only:  # Display's config.ini keys honoured on Vamp OS
            good &= display_keys(binary, work)
        if not only or 'datetime' in only:  # Settings > General and its Date & Time on Vamp OS
            good &= datetime_vamp(binary, work)
        if not only or 'usbvamp' in only:  # General > USB on Vamp OS
            good &= usb_vamp(binary, work)
        if not only or 'carvamp' in only:  # Settings > Car Remote on Vamp OS
            good &= car_vamp(binary, engine, work)
        if not only or 'aboutvamp' in only:  # General > About on Vamp OS
            good &= about_vamp(binary, work)
        if not only or 'general' in only:  # General's Restart and Shut Down on Vamp OS (stand-in only)
            good &= general_vamp(binary, work)
        if not only or 'resetvamp' in only:  # General > Reset Settings on Vamp OS (stand-in only)
            good &= reset_vamp(binary, work)
        if not only or 'networkvamp' in only:  # General > Network and its LocalSend on Vamp OS
            good &= network_vamp(binary, work)
        if not only or 'streaming' in only:  # Settings > Streaming and its Configuration on Vamp OS
            good &= streaming_vamp(binary, work)
        if not only or 'cardapp' in only:  # a card app's page over Q2SPOT/1, against a stand-in app
            good &= card_app(binary, work) & card_app_wire(binary, work) & card_open(binary, work) & card_words(binary, work) & card_local(binary, work)
        if not only or 'librarymedia' in only:
            good &= library_media(binary, work)
        if not only or 'sidekeys' in only:
            good &= side_keys(binary, work) & side_keys_dark(binary, work)
        if not only or 'notices' in only:
            good &= notices(binary, work)
        if not only or 'genres' in only:
            good &= genres_recent(binary, work, ('--page', 'home'))
        if 'cc' in only:  # Control Center alone ('pages' runs it too)
            good &= control_center(binary, work, ('--page', 'home')) & control_center_touch(binary, work, ('--page', 'home'))
    print('q2ui: ' + ('all checks passed' if good else 'FAILED'))
    return 0 if good else 1


if __name__ == '__main__':
    sys.exit(main())
