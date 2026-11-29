#!/usr/bin/env python3
"""q2btd (btd/q2btd.c, docs/btd.md) built for this machine against test/btd_standin.c, a stand-in for BlueZ and
bluez-alsa on a dbus-daemon of the test's own, and a stand-in q2playd on the Q2PLAY/1 socket: the radio's power and
its keeping, the auto-reconnect at the start (waiting for a last device BlueZ shows late, none to one unpaired) and
after a drop (and none after a disconnect asked for), scanning,
pairing through the agent and the agent's refusals, the codec chosen and kept, the battery, the output q2playd is
told and the pause before the jack, absolute volume both ways, the headset's buttons and its track display, the same
player as a phone guest's (a stand-in q2-guest on Q2GUEST/1: its song shown, the car's keys its `key` lines), AirPods'
ears (a stand-in AACP channel), the Q2's name (config.ini's BTNAME) and a device's, Relay to Computer (BTRELAY, bluealsa's run script and the
device paged at the start held), forget,
a daemon that comes back, and Q2BT/1's transcripts (docs/platform/bt.md). Run it as python3 test/btd.py (pytest).
Q2BTD_SOURCE builds another copy, to show a broken one fails here. Needs cc, libdbus-1's headers and dbus-daemon;
without them it skips."""
import fcntl
import os
import pathlib
import re
import shutil
import socket
import subprocess
import sys
import threading
import time

import pytest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import conformance  # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parents[1]
SOURCE = pathlib.Path(os.environ.get('Q2BTD_SOURCE') or ROOT/'btd/q2btd.c')
BUDS, SPEAKER = 'AA:BB:CC:DD:EE:01', 'AA:BB:CC:DD:EE:02'  # made up
# headphones (Audio/Video, minor 6) and a loudspeaker (minor 5), with the Rendering and Audio service bits
BUDS_DEV = f'{BUDS},Fixture Buds,240418,1,1,80,SBC+aptX+LDAC'
SPEAKER_FOUND = f'{SPEAKER},Fixture Speaker,240414'
BUS_CONFIG = """<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig><type>custom</type><listen>unix:path={path}</listen><auth>EXTERNAL</auth>
<policy context="default"><allow user="*"/><allow own="*"/><allow send_destination="*"/><allow eavesdrop="true"/>
<allow receive_sender="*"/><allow send_type="signal"/><allow receive_type="signal"/></policy></busconfig>"""

pytestmark = pytest.mark.skipif(not shutil.which('dbus-daemon') or subprocess.run(
    ['pkg-config', '--exists', 'dbus-1']).returncode, reason='no dbus-daemon or libdbus-1 headers')


@pytest.fixture(scope='session')
def binary(tmp_path_factory):
    out = tmp_path_factory.mktemp('btd')
    compile_q2btd(out)
    flags = subprocess.run(['pkg-config', '--cflags', '--libs', 'dbus-1'], capture_output=True, text=True, check=True).stdout.split()
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-o', str(out/'standin'),
                    str(ROOT/'test/btd_standin.c'), *flags], check=True)
    return out


def compile_q2btd(out):
    """q2btd from SOURCE into the folder out (test/loglines.py builds it here too)"""
    flags = subprocess.run(['pkg-config', '--cflags', '--libs', 'dbus-1'], capture_output=True, text=True, check=True).stdout.split()
    src = out/'q2btd.c'
    src.write_bytes(SOURCE.read_bytes())
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O2', '-I', str(ROOT/'ini'), '-I', str(conformance.PERM), '-o', str(out/'q2btd'), str(src), *flags], check=True)
    return out/'q2btd'


class Lines:
    """a process's or a socket's lines, read on a thread; wait() for one matching, in order or anywhere"""
    def __init__(self):
        self.lines, self.cv = [], threading.Condition()

    def add(self, line):
        with self.cv:
            self.lines.append(line)
            self.cv.notify_all()

    def wait(self, pred, timeout=6.0, start=0):
        end = time.monotonic() + timeout
        with self.cv:
            while True:
                for i, line in enumerate(self.lines[start:], start):
                    if pred(line):
                        return i, line
                left = end - time.monotonic()
                if left <= 0:
                    raise AssertionError(f'no such line in {timeout} s; had: {self.lines[-25:]}')
                self.cv.wait(left)

    def has(self, text):
        with self.cv:
            return [line for line in self.lines if text in line]


class Play:
    """a stand-in q2playd: Q2PLAY/1's hello and an `ok` to every line, each line kept; push() writes a `now` line"""
    def __init__(self, sock):
        self.got, self.conns = Lines(), []
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.bind(str(sock))
        self.s.listen(4)
        threading.Thread(target=self.accept, daemon=True).start()

    def accept(self):
        while True:
            try:
                c, _ = self.s.accept()
            except OSError:
                return
            self.conns.append(c)
            threading.Thread(target=self.serve, args=(c,), daemon=True).start()

    def serve(self, c):
        try:
            for line in c.makefile('r'):
                line = line.rstrip('\n')
                self.got.add(line)
                c.sendall(b'Q2PLAY/1 ok\n' if line == 'Q2PLAY/1' else b'ok\n')
        except OSError:  # q2btd ended: its connection reset
            return

    def push(self, volume=40, state=1, title='Alpha'):
        for c in self.conns:
            c.sendall(f'now title={title} artist=Ann album=First state={state} pos=3 len=200 volume={volume} id=1\n'.encode())


class Ui:
    """a stand-in q2ui serving Q2UI/1 (docs/platform/notices.md): the hello, `ok` to an ask (or `err busy` when told),
    `answer ID gone` after a withdraw; answer() sends the owner's choice; each line kept"""
    def __init__(self, sock):
        self.got, self.conns, self.busy = Lines(), [], False
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.bind(str(sock))
        self.s.listen(4)
        threading.Thread(target=self.accept, daemon=True).start()

    def accept(self):
        while True:
            try:
                c, _ = self.s.accept()
            except OSError:
                return
            self.conns.append(c)
            threading.Thread(target=self.serve, args=(c,), daemon=True).start()

    def serve(self, c):
        try:
            for line in c.makefile('r'):
                line = line.rstrip('\n')
                self.got.add(line)
                if line == 'Q2UI/1':
                    c.sendall(b'Q2UI/1 ok\n')
                elif line.startswith('ask '):
                    c.sendall(b'err busy\n' if self.busy else b'ok\n')
                elif line.startswith('withdraw '):
                    c.sendall(f'ok\nanswer {line.split()[1]} gone\n'.encode())
                else:
                    c.sendall(b'ok\n')
        except OSError:
            return

    def answer(self, ident, n):
        for c in self.conns:
            c.sendall(f'answer {ident} {n}\n'.encode())


# Q2GUEST/1's status line with no guest (docs/platform/guest.md's transcript), and a phone guest's song, made up
GUEST_IDLE = ('status state=idle enabled=1 name=Test%20Q2 allow=ask leave=resume window=0 guest= mac= trusted=0 code= '
              'countdown=0 new= newmac= in= out=jack outmac= outcodec= title= artist= album= genre= track=0 tracks=0 duration=0 '
              'position=0 status= hotspot=0 hotspot_up=0 hotspot_name=Test%20Q2 hotspot_pass=tulip-river-42 hotspot_ip= '
              'hotspot_clients=0 hotspot_qr=WIFI:T:WPA;S:Test%20Q2;P:tulip-river-42;; source= newsource=')
GUEST_SONG = dict(state='playing', guest='Fixture%20Phone', mac='AA:BB:CC:DD:EE:05', trusted='1', **{'in': 'SBC 44100 328'},
                  out='Fixture%20Buds', outmac=BUDS, outcodec='SBC 44100 328', title='Paper%20Lanterns',
                  artist='Juniper%20Vale', album='Harbor%20Lights', genre='Folk', track='3', tracks='11', duration='215000',
                  position='42000', status='playing')


def guest_line(**fields):
    """GUEST_IDLE with fields changed (their values as they go on the wire)"""
    return ' '.join([GUEST_IDLE.split(' ')[0]] + [f'{k}={fields.get(k, v)}' for k, v in
                                                   (p.split('=', 1) for p in GUEST_IDLE.split(' ')[1:])])


class Guest:
    """a stand-in q2-guest serving Q2GUEST/1 (docs/platform/guest.md): the hello, `ok` to watch and key, the status
    line held to `status`; push() changes it and sends it to every watcher, drop() ends every connection"""
    def __init__(self, sock):
        self.got, self.conns, self.now = Lines(), [], GUEST_IDLE
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.bind(str(sock))
        self.s.listen(4)
        threading.Thread(target=self.accept, daemon=True).start()

    def accept(self):
        while True:
            try:
                c, _ = self.s.accept()
            except OSError:
                return
            self.conns.append(c)
            threading.Thread(target=self.serve, args=(c,), daemon=True).start()

    def serve(self, c):
        try:
            for line in c.makefile('r'):
                line = line.rstrip('\n')
                self.got.add(line)
                c.sendall(b'Q2GUEST/1 ok\n' if line == 'Q2GUEST/1' else f'{self.now}\n'.encode() if line == 'status' else b'ok\n')
        except OSError:
            return

    def push(self, line):
        self.now = line
        for c in self.conns:
            try:
                c.sendall(f'{line}\n'.encode())
            except OSError:
                pass

    def drop(self):
        conns, self.conns = self.conns, []
        for c in conns:
            c.shutdown(socket.SHUT_RDWR)
            c.close()


PODS = 'AA:BB:CC:DD:EE:03'  # made up: earbuds (a headset, minor 1) whose name says AirPods, as today's check wants
PODS_DEV = f'{PODS},Fixture AirPods Pro,240404,1,1,80,SBC'
# patch/headset.c's handshake, byte for byte: the hello, the features asked for, the notifications wanted
AACP_HELLO = bytes([0, 0, 4, 0, 1, 0, 2, 0] + [0] * 8)
AACP_FLAGS = bytes([4, 0, 4, 0, 0x4d, 0, 0xd7] + [0] * 7)
AACP_NOTIFY = bytes([4, 0, 4, 0, 0xf, 0, 255, 255, 255, 255])


def ears(primary, secondary):
    """an AACP ear report: each bud 0 in an ear, 1 out, 2 in the case"""
    return bytes([4, 0, 4, 0, 6, 0, primary, secondary])


class Aacp:
    """stand-in AirPods on their L2CAP channel (PSM 0x1001), as a SEQPACKET Unix socket DIR/MAC (q2btd --aacp DIR):
    each packet q2btd sends kept, send() one of the AirPods' to it"""
    def __init__(self, d, mac):
        d.mkdir(parents=True, exist_ok=True)
        self.got, self.conns = Lines(), []
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        self.s.bind(str(d/mac))
        self.s.listen(4)
        threading.Thread(target=self.accept, daemon=True).start()

    def accept(self):
        while True:
            try:
                c, _ = self.s.accept()
            except OSError:
                return
            self.conns.append(c)
            self.got.add('connected')
            threading.Thread(target=self.serve, args=(c,), daemon=True).start()

    def serve(self, c):
        try:
            while (b := c.recv(512)):
                self.got.add(b)
        except OSError:
            return

    def send(self, b):
        self.conns[-1].send(b)


class Q2:
    def __init__(self, tmp, binary, devs=(BUDS_DEV,), found=(SPEAKER_FOUND,), state='last=' + BUDS + '\n', ui=False, late=(),
                 guest=False, btlim=None, aacp=False, pause=None):
        self.tmp, self.binary, self.pause = tmp, binary, pause
        for d in ('mnt/data/vamp', 'run/vamp'):
            (tmp/d).mkdir(parents=True, exist_ok=True)
        if state is not None:
            (tmp/'mnt/data/vamp/q2btd.state').write_text(state)
        if btlim is not None:  # today's Vamp's per-device Volume Limit and Volume Curve file (patch/bt_vol_limit.c)
            (tmp/'mnt/data/q2-btvollimit').write_text(btlim)
        (tmp/'bus.conf').write_text(BUS_CONFIG.format(path=tmp/'bus'))
        self.bus = subprocess.Popen(['dbus-daemon', '--nofork', '--config-file', str(tmp/'bus.conf')], stderr=subprocess.DEVNULL)
        end = time.monotonic() + 5
        while not (tmp/'bus').exists() and time.monotonic() < end:
            time.sleep(0.02)
        self.env = dict(os.environ, DBUS_SYSTEM_BUS_ADDRESS=f'unix:path={tmp/"bus"}')
        self.args = ([a for d in devs for a in ('--dev', d)] + [a for f in found for a in ('--found', f)]
                     + [a for d in late for a in ('--late', d)])
        self.play = Play(tmp/'run/vamp/play.sock')
        self.ui = Ui(tmp/'run/vamp/ui.sock') if ui else None
        self.guest = Guest(tmp/'run/vamp/guest.sock') if guest else None
        self.aacp = Aacp(tmp/'a', PODS) if aacp else None
        self.standin()
        self.log = Lines()
        self.btd = None
        self.start()

    def standin(self):
        self.si = subprocess.Popen([str(self.binary/'standin'), *self.args], env=self.env, stdin=subprocess.PIPE,
                                   stdout=subprocess.PIPE, text=True)
        self.out = Lines()
        threading.Thread(target=self.pump, args=(self.si.stdout, self.out), daemon=True).start()
        self.out.wait(lambda l: l == 'ready')

    def start(self):
        extra = ['--aacp', str(self.tmp/'a')] if self.aacp else []
        self.btd = subprocess.Popen([str(self.binary/'q2btd'), '--root', str(self.tmp), *extra], env={**self.env, **self.pause.env} if self.pause else self.env,
                                    stderr=subprocess.PIPE, text=True, **(self.pause.popen if self.pause else {}))
        threading.Thread(target=self.pump, args=(self.btd.stderr, self.log), daemon=True).start()
        end = time.monotonic() + 5
        while not (self.tmp/'run/vamp/bt.sock').exists() and time.monotonic() < end:
            time.sleep(0.02)

    def stop_btd(self):
        self.btd.terminate()
        self.btd.wait(5)
        (self.tmp/'run/vamp/bt.sock').unlink(missing_ok=True)

    @staticmethod
    def pump(f, lines):
        for line in f:
            lines.add(line.rstrip('\n'))

    def tell(self, line):
        self.si.stdin.write(line + '\n')
        self.si.stdin.flush()

    def api(self):
        return Api(self.tmp)

    def close(self):
        for p in (self.btd, self.si, self.bus):
            if p and p.poll() is None:
                p.terminate()
                try:
                    p.wait(5)
                except subprocess.TimeoutExpired:
                    p.kill()
        self.play.s.close()
        for s in (self.guest, self.aacp):
            if s:
                s.s.close()


class Api:
    def __init__(self, root):
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.connect(str(root/'run/vamp/bt.sock'))
        self.s.settimeout(30)
        self.f = self.s.makefile('rw')
        self.events = []
        assert self.ask('Q2BT/1') == 'Q2BT/1 ok'

    def line(self):
        return self.f.readline().rstrip('\n')

    def ask(self, line):
        """the answer to line, watch events before it kept in events"""
        self.f.write(line + '\n')
        self.f.flush()
        while True:
            got = self.line()
            if got.split(' ', 1)[0] in ('status', 'found', 'pair-request', 'device') and not line.startswith(('status', 'Q2BT')):
                self.events.append(got)
                continue
            return got

    def wait_event(self, pred, timeout=8.0):
        """a watch event matching pred, from those kept or the next lines read"""
        self.s.settimeout(timeout)
        try:
            while not any(pred(e) for e in self.events):
                self.events.append(self.line())
        finally:
            self.s.settimeout(30)
        return True

    def lines_until_ok(self, line):
        self.f.write(line + '\n')
        self.f.flush()
        out = []
        while (got := self.line()) != 'ok':
            out.append(got)
        return out

    def status(self):
        return dict(w.split('=', 1) for w in self.ask('status').split()[1:])


@pytest.fixture
def q2(tmp_path, binary):
    made = []

    def make(**kw):
        made.append(Q2(tmp_path/f'q{len(made)}', binary, **kw))
        return made[-1]
    yield make
    for q in made:
        q.close()


def until(pred, timeout=6.0, what=''):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        v = pred()
        if v:
            return v
        time.sleep(0.05)
    raise AssertionError(f'not within {timeout} s: {what}')


def connected(q):
    return until(lambda: q.api().status()['state'] == 'connected', what='connected')


def test_power_on_at_start_and_off_kept(q2):
    q = q2(state=None)
    q.out.wait(lambda l: l == 'set /org/bluez/hci0 Powered 1')
    a = q.api()
    until(lambda: a.status()['power'] == '1', what='powered')
    assert a.ask('power off') == 'ok'
    assert a.status()['state'] == 'off'
    assert 'power=0' in (q.tmp/'mnt/data/vamp/q2btd.state').read_text()
    q.stop_btd()
    n = len(q.out.lines)
    q.start()
    time.sleep(1.5)
    assert not [l for l in q.out.lines[n:] if 'Powered 1' in l], 'a radio turned off was turned on again at the start'


def test_auto_reconnect_at_start(q2):
    q = q2()
    q.out.wait(lambda l: l == f'Connect {BUDS}')
    connected(q)
    q.play.got.wait(lambda l: l == f'output bluetooth dev={BUDS}')


def test_auto_reconnect_waits_for_a_last_device_shown_late(q2):
    """bluetoothd can show its adapter, already powered, before the paired devices it loads from its store (each
    object's InterfacesAdded is a signal of its own): a round that starts before the last device is known waits for
    it, and pages it once it comes"""
    q = q2(devs=(), late=(BUDS_DEV,))
    q.log.wait(lambda l: l == f'q2btd: auto-reconnect to {BUDS} (start)')
    time.sleep(1)
    assert not q.out.has(f'Connect {BUDS}'), 'paged a device BlueZ had not shown'
    n = len(q.out.lines)
    q.tell(f'appear {BUDS}')
    q.out.wait(lambda l: l == f'Connect {BUDS}', start=n, timeout=4)
    connected(q)


def test_no_reconnect_to_a_last_device_not_paired(q2):
    q = q2(devs=(BUDS_DEV.replace(',1,1,80', ',0,1,80'),))
    q.log.wait(lambda l: l == f'q2btd: auto-reconnect to {BUDS} (start)')
    time.sleep(3.5)
    assert not q.out.has(f'Connect {BUDS}'), 'paged a last device BlueZ holds unpaired'


def test_a_state_at_the_earlier_place_is_read_and_saved_in_vamp_s_own_folder(q2):
    q = q2(state=None)
    q.stop_btd()
    (q.tmp/'mnt/data/q2btd.state').write_text(f'power=1\nlast={BUDS}\ncodec=\n')  # where an image before this one kept it
    q.start()
    q.out.wait(lambda l: l == f'Connect {BUDS}')
    assert q.api().ask('power off') == 'ok'
    new = q.tmp/'mnt/data/vamp/q2btd.state'
    until(lambda: new.exists() and 'power=0' in new.read_text(), what='the state saved in /mnt/data/vamp')
    assert (q.tmp/'mnt/data/q2btd.state').read_text() == f'power=1\nlast={BUDS}\ncodec=\n', 'the earlier file read, never written'


def test_last_device_from_stock_config_when_no_state(q2):
    q = q2(state=None)
    q.stop_btd()
    (q.tmp/'mnt/data/config.ini').write_text(f'[PLAYSET]\nVOLUME=30\n[SYSSET]\nBTLINKMAC={BUDS}\n')
    (q.tmp/'mnt/data/vamp/q2btd.state').unlink(missing_ok=True)
    q.start()
    q.out.wait(lambda l: l == f'Connect {BUDS}')


def test_reconnect_after_drop_and_pause_before_the_jack(q2):
    q = q2()
    connected(q)
    q.play.got.wait(lambda l: l == f'output bluetooth dev={BUDS}')
    q.play.push(state=1)
    time.sleep(0.3)
    n, m = len(q.play.got.lines), len(q.out.lines)
    q.tell(f'drop {BUDS}')
    i, _ = q.play.got.wait(lambda l: l == 'pause', start=n)
    j, _ = q.play.got.wait(lambda l: l == 'output dac', start=n)
    assert i < j, 'the song went to the jack before it was paused'
    q.out.wait(lambda l: l == f'Connect {BUDS}', start=m, timeout=6)
    q.play.got.wait(lambda l: l == f'output bluetooth dev={BUDS}', start=j)


def test_no_reconnect_after_a_disconnect_asked(q2):
    q = q2()
    connected(q)
    a = q.api()
    assert a.ask('disconnect') == 'ok'
    m = len(q.out.lines)
    time.sleep(4)
    assert not [l for l in q.out.lines[m:] if l.startswith('Connect')], 'reconnected after a disconnect the user asked for'


def test_reconnect_keeps_paging_an_absent_headset(q2):
    q = q2(devs=(BUDS_DEV.replace(',1,1,80', ',1,0,80'),))
    q.out.wait(lambda l: l == f'Connect {BUDS}')
    time.sleep(0.5)
    q.tell(f'reach {BUDS} 1')
    q.out.wait(lambda l: l.startswith(f'connected {BUDS}'), timeout=10)
    assert len(q.out.has(f'Connect {BUDS}')) >= 2


def test_scan_pair_and_a_speaker_gets_the_players_gain(q2):
    q = q2(devs=(), state='')
    a = q.api()
    until(lambda: a.status()['power'] == '1', what='powered')
    assert a.ask('watch') == 'ok'
    assert a.ask('scan') == 'ok'
    a.wait_event(lambda e: e == f'found addr={SPEAKER} name=Fixture%20Speaker kind=speaker')
    assert a.ask(f'pair {SPEAKER}') == 'ok'
    q.out.wait(lambda l: l == f'agent RequestConfirmation {SPEAKER}: yes')
    q.out.wait(lambda l: l == f'set {SPEAKER} Trusted 1')
    q.out.wait(lambda l: l.startswith(f'connected {SPEAKER}'))
    q.play.got.wait(lambda l: l == f'output bluetooth soft dev={SPEAKER}')
    q.play.push(volume=50)
    time.sleep(1)
    assert not q.out.has(f'set {SPEAKER} Volume'), "a speaker's own volume was written"
    assert f'last={SPEAKER}' in (q.tmp/'mnt/data/vamp/q2btd.state').read_text()


def test_agent_refuses_a_pairing_nobody_asked_for(q2):
    q = q2(devs=(), found=(SPEAKER_FOUND,), state='')
    a = q.api()
    until(lambda: a.status()['power'] == '1', what='powered')
    q.out.wait(lambda l: l.startswith('agent registered /vamp/q2btd/agent'))
    q.tell(f'pairin {SPEAKER}')
    q.out.wait(lambda l: l == f'agent RequestConfirmation {SPEAKER}: org.bluez.Error.Rejected')
    assert a.ask('scan') == 'ok'
    q.tell(f'pairin {SPEAKER}')
    q.out.wait(lambda l: l == f'agent RequestConfirmation {SPEAKER}: yes')


# ---- the pairing card (docs/btd.md#the-pairing-card): RequestConfirmation asked of the owner through Q2UI/1 ----

ASK = f'ask pair-1 Pair%20with%20Fixture%20Speaker? 123%20456%0AMake%20sure%20both%20codes%20match Cancel Pair'


@pytest.mark.parametrize('choice, want', [(2, 'yes'), (1, 'org.bluez.Error.Rejected'), (0, 'org.bluez.Error.Rejected')])
def test_a_numeric_comparison_is_asked_on_the_card_and_only_pair_says_yes(q2, choice, want):
    """patch/bt_pair.c's card on Q2UI/1: any device's RequestConfirmation, scan or none, asks "Pair with NAME?" over the
    code as two groups of three and "Make sure both codes match", Cancel then Pair; only Pair (2) is a yes, Cancel (1)
    and dismissed (0) refuse"""
    q = q2(devs=(), found=(SPEAKER_FOUND,), state='', ui=True)
    a = q.api()
    until(lambda: a.status()['power'] == '1', what='powered')
    q.out.wait(lambda l: l.startswith('agent registered /vamp/q2btd/agent'))
    q.tell(f'pairask {SPEAKER}')
    q.ui.got.wait(lambda l: l == ASK)
    q.ui.answer('pair-1', choice)
    q.out.wait(lambda l: l == f'agent RequestConfirmation {SPEAKER}: {want}')


def test_bluez_giving_up_withdraws_the_card(q2):
    """bt_pair.c bt_pair_poll: BlueZ's Cancel (the device gave up, the link dropped, its 60 s) closes the card with no
    answer; a choice after it says nothing"""
    q = q2(devs=(), found=(SPEAKER_FOUND,), state='', ui=True)
    a = q.api()
    until(lambda: a.status()['power'] == '1', what='powered')
    q.out.wait(lambda l: l.startswith('agent registered /vamp/q2btd/agent'))
    q.tell(f'pairask {SPEAKER}')
    q.ui.got.wait(lambda l: l == ASK)
    q.tell('agentcancel')
    q.out.wait(lambda l: l == 'agent Cancel: ok')
    q.ui.got.wait(lambda l: l == 'withdraw pair-1')
    q.ui.answer('pair-1', 2)
    time.sleep(0.5)
    assert not q.out.has(f'agent RequestConfirmation {SPEAKER}: yes'), 'no yes after the request ended'


def test_a_busy_card_or_no_q2ui_refuses_or_falls_back(q2):
    """q2ui's 4 asks waiting (err busy) refuses at once; with no Q2UI/1 at all the just-works rule stands"""
    q = q2(devs=(), found=(SPEAKER_FOUND,), state='', ui=True)
    a = q.api()
    until(lambda: a.status()['power'] == '1', what='powered')
    q.out.wait(lambda l: l.startswith('agent registered /vamp/q2btd/agent'))
    assert a.ask('scan') == 'ok'  # discoverable: the just-works rule alone would say yes
    q.ui.busy = True
    q.tell(f'pairin {SPEAKER}')
    q.out.wait(lambda l: l == f'agent RequestConfirmation {SPEAKER}: org.bluez.Error.Rejected')


def test_the_adapters_alias_is_in_the_status(q2):
    """the name phones see (Adapter1's Alias, which today's Vamp shows on Let a Guest Connect and Guest Play's Name
    row): in `status`, a watch line at a rename, and kept with the radio off"""
    q = q2(devs=(), state='')
    a = q.api()
    until(lambda: a.status()['power'] == '1', what='powered')
    assert a.status()['alias'] == 'Vamp'
    assert a.ask('watch') == 'ok'
    q.tell('alias Den Q2')
    a.wait_event(lambda e: e.startswith('status ') and e.endswith(' alias=Den%20Q2'))
    assert a.ask('power off') == 'ok'
    s = a.status()
    assert (s['state'], s['alias']) == ('off', 'Den%20Q2'), s


INI = '[SYSSET]\r\nBTLINKMAC=\r\n[Q2POD]\r\nTHEME=2\r\n[PLAYSET]\r\nVOLUME=30\r\n'  # made up; stock's CRLF lines


def test_alias_renames_the_q2_and_config_ini_keeps_it(q2):
    """`alias NAME` sets Adapter1.Alias and writes today's record of it, [Q2POD] BTNAME (patch/bt_name.c: the default,
    Vamp, saved as none and set as "", main.conf's Name), every other line kept byte for byte; a watcher gets the
    status line with the new alias=; a new key goes after its section's header, in the header's CRLF; a name today's bt_name_valid refuses is refused"""
    q = q2(devs=(), state='')
    (q.tmp/'mnt/data/config.ini').write_bytes(INI.encode())
    a = q.api()
    until(lambda: a.status()['power'] == '1', what='powered')
    assert a.ask('watch') == 'ok'
    assert a.ask('alias Den%20Q2') == 'ok'
    q.out.wait(lambda l: l == 'set /org/bluez/hci0 Alias Den Q2')
    a.wait_event(lambda e: e.startswith('status ') and e.endswith(' alias=Den%20Q2'))
    assert (q.tmp/'mnt/data/config.ini').read_bytes() == INI.replace('[Q2POD]\r\n', '[Q2POD]\r\nBTNAME=Den Q2\r\n').encode()
    assert a.ask('alias Vamp') == 'ok'
    q.out.wait(lambda l: l == 'set /org/bluez/hci0 Alias ')
    a.wait_event(lambda e: e.startswith('status ') and e.endswith(' alias=Vamp'))
    assert (q.tmp/'mnt/data/config.ini').read_bytes() == INI.replace('[Q2POD]\r\n', '[Q2POD]\r\nBTNAME=\r\n').encode()
    for bad in ('Den%22Q2', '%20Den', 'D%C3%A9n', 'A' * 31, ''):
        assert a.ask(f'alias {bad}'.rstrip()) == 'err name', bad
    assert a.ask('alias') == 'err name'


def test_alias_waits_for_the_lock_every_writer_of_config_ini_takes(q2):
    """config.ini.lock held, as q2gate or q2playd hold it while they write their own key (ini/q2ini.h,
    docs/vamp-os.md#user-data): BTNAME's write waits for it, then reads the file as the holder left it"""
    q = q2(devs=(), state='')
    (q.tmp/'mnt/data/config.ini').write_bytes(INI.encode())
    a = q.api()
    until(lambda: a.status()['power'] == '1', what='powered')
    lock = open(q.tmp/'mnt/data/config.ini.lock', 'a')
    fcntl.flock(lock, fcntl.LOCK_EX)
    answer = []
    t = threading.Thread(target=lambda: answer.append(a.ask('alias Den%20Q2')))
    t.start()
    time.sleep(0.6)
    assert (q.tmp/'mnt/data/config.ini').read_bytes() == INI.encode(), 'not written while another writer holds the lock'
    held = INI.replace('VOLUME=30', 'VOLUME=55')
    (q.tmp/'mnt/data/config.ini').write_bytes(held.encode())  # the holder's write
    lock.close()
    t.join(5)
    assert answer == ['ok']
    assert (q.tmp/'mnt/data/config.ini').read_bytes() == held.replace('[Q2POD]\r\n', '[Q2POD]\r\nBTNAME=Den Q2\r\n').encode()


def test_btname_is_the_alias_at_each_radio_on(q2):
    """as bt_name_apply at each Bluetooth on: config.ini's BTNAME, shared with today's Vamp, is set as the Alias when the
    adapter comes on, so a name chosen on either firmware is the one phones see on both"""
    q = q2(devs=(), state='')
    a = q.api()
    until(lambda: a.status()['power'] == '1', what='powered')
    q.stop_btd()
    (q.tmp/'mnt/data/config.ini').write_text('[Q2POD]\nBTNAME=Car Kit\n')
    n = len(q.out.lines)
    q.start()
    q.out.wait(lambda l: l == 'set /org/bluez/hci0 Alias Car Kit', start=n)
    b = q.api()
    until(lambda: b.status()['alias'] == 'Car%20Kit', what='the alias')
    assert b.ask('power off') == 'ok'
    q.tell('alias Elsewhere')  # BlueZ's store holding another name
    n = len(q.out.lines)
    assert b.ask('power on') == 'ok'
    q.out.wait(lambda l: l == 'set /org/bluez/hci0 Alias Car Kit', start=n)


def test_rename_a_device(q2):
    """`rename ADDR NAME` sets that device's Device1.Alias (patch/bt_detail.c's Rename, today's name rule); a watcher
    gets its device line again, and the status line too while it is the one connected"""
    q = q2()
    connected(q)
    a = q.api()
    assert a.ask('watch') == 'ok'
    assert a.ask(f'rename {BUDS} Kitchen%20Buds') == 'ok'
    q.out.wait(lambda l: l == f'set {BUDS} Alias Kitchen Buds')
    a.wait_event(lambda e: e.startswith(f'device addr={BUDS} name=Kitchen%20Buds kind=headphones paired=1 connected=1 '))
    a.wait_event(lambda e: e.startswith('status ') and ' name=Kitchen%20Buds ' in e)
    assert [l for l in a.lines_until_ok('devices') if l.startswith(f'device addr={BUDS} name=Kitchen%20Buds ')]
    assert a.ask('rename AA:BB:CC:DD:EE:09 Spare') == 'err no such device'
    assert a.ask(f'rename {BUDS}') == 'err name'
    assert a.ask(f'rename {BUDS} Bad%5CName') == 'err name'


# ---- Relay to Computer (docs/bt-relay.md#the-relay-as-a-feature): bluealsa in the source role alone ----

LAPTOP = 'AA:BB:CC:DD:EE:04'  # made up: a computer (major class 1), paired, which takes the Q2's A2DP source
LAPTOP_DEV = f'{LAPTOP},Fixture Laptop,10010c,1,1,-1,SBC'


def control(q):
    """bluealsa's runsv control pipe as a file the test reads: what q2btd wrote to it"""
    sv = q.tmp/'etc/sv/bluealsa/supervise'
    sv.mkdir(parents=True, exist_ok=True)
    (sv/'control').touch()
    return sv/'control'


def test_relay_on_and_off_is_config_inis_btrelay_and_restarts_bluealsa(q2):
    """`relay on|off` writes today's [Q2POD] BTRELAY (bt_relay_set), every other byte kept, says relay= in `status` (a
    watcher gets the line) and has runsv end bluealsa, whose run script reads BTRELAY as it starts again"""
    q = q2()
    (q.tmp/'mnt/data/config.ini').write_bytes(INI.encode())
    ctl = control(q)
    connected(q)
    a = q.api()
    assert a.status()['relay'] == '0'
    assert a.ask('watch') == 'ok'
    assert a.ask('relay on') == 'ok'
    a.wait_event(lambda e: e.startswith('status ') and ' relay=1 ' in e)
    assert (q.tmp/'mnt/data/config.ini').read_bytes() == INI.replace('[Q2POD]\r\n', '[Q2POD]\r\nBTRELAY=1\r\n').encode()
    assert ctl.read_text() == 't'
    assert a.ask('relay on') == 'ok' and ctl.read_text() == 't', 'bluealsa ended for a relay already on'
    assert a.ask('relay off') == 'ok'
    assert (q.tmp/'mnt/data/config.ini').read_bytes() == INI.replace('[Q2POD]\r\n', '[Q2POD]\r\nBTRELAY=0\r\n').encode()
    assert ctl.read_text() == 'tt' and a.status()['relay'] == '0'
    assert a.ask('relay maybe') == 'err relay maybe'
    assert a.ask('relay on') == 'ok'
    q.stop_btd()
    q.start()
    assert q.api().status()['relay'] == '1', "the relay's setting was not read again at the start"


def test_relay_holds_the_boot_reconnect_device(q2):
    """bt_relay_poll's hold: while the relay is on, the device paged at the start stays the one saved when it came on, a
    computer (or any device) connecting meanwhile does not take its place; once it is off the next device connected
    does, as before"""
    q = q2(devs=(BUDS_DEV, LAPTOP_DEV))
    control(q)
    connected(q)
    a = q.api()
    assert a.ask('relay on') == 'ok'
    assert a.ask('disconnect') == 'ok'
    assert a.ask(f'connect {LAPTOP}') == 'ok'
    q.play.got.wait(lambda l: l == f'output bluetooth soft dev={LAPTOP}')
    time.sleep(0.3)
    assert f'last={BUDS}' in (q.tmp/'mnt/data/vamp/q2btd.state').read_text(), 'the computer became the device paged at the start'
    q.stop_btd()
    q.tell(f'drop {LAPTOP}')
    n = len(q.out.lines)
    q.start()
    q.out.wait(lambda l: l == f'Connect {BUDS}', start=n)
    b = q.api()
    until(lambda: b.status()['device'] == BUDS, what='the headset again')
    assert b.ask('relay off') == 'ok'
    assert b.ask('disconnect') == 'ok'
    assert b.ask(f'connect {LAPTOP}') == 'ok'
    until(lambda: f'last={LAPTOP}' in (q.tmp/'mnt/data/vamp/q2btd.state').read_text(), what='the computer saved with the relay off')


def bluealsa_args(tmp, ini):
    """the arguments os/board/q2/overlay/etc/sv/bluealsa/run gives bluealsa for a config.ini (None: no file), its paths
    moved under tmp and bluealsa a stand-in that prints them"""
    tmp.mkdir(parents=True, exist_ok=True)
    (tmp/'bin').mkdir(exist_ok=True)
    (tmp/'bin/bluealsa').write_text('#!/bin/sh\n[ "$1" = --help ] && exit 0\necho "$@"\n')
    (tmp/'bin/bluealsa').chmod(0o755)
    (tmp/'log').write_text('step() { :; }\n')
    bus = tmp/'bus.sock'
    if not bus.exists():
        socket.socket(socket.AF_UNIX).bind(str(bus))
    if ini is not None:
        (tmp/'config.ini').write_bytes(ini.encode())
    text = (ROOT/'os/board/q2/overlay/etc/sv/bluealsa/run').read_text()
    for old, new in (('/usr/libexec/vamp/log', tmp/'log'), ('/run/dbus/system_bus_socket', bus),
                     ('/mnt/data/config.ini', tmp/'config.ini'), ('/tmp/q2-bluealsa', tmp/'q2-bluealsa')):
        assert old in text, old
        text = text.replace(old, str(new))
    (tmp/'run').write_text(text)
    r = subprocess.run(['sh', str(tmp/'run')], capture_output=True, text=True, timeout=10,
                       env=dict(os.environ, PATH=f'{tmp/"bin"}:{os.environ["PATH"]}'))
    assert r.returncode == 0, r
    return r.stdout.split()


@pytest.mark.parametrize('ini, source_alone', [
    (None, False), ('[Q2POD]\nTHEME=1\n', False), ('[Q2POD]\nBTRELAY=0\n', False), ('[Q2POD]\r\nBTRELAY=1\r\n', True),
    ('[SYSSET]\nBTLINKMAC=\n[Q2POD]\nTHEME=2\nBTRELAY=1\n[PLAYSET]\nVOLUME=3\n', True),
    ('[OTHER]\nBTRELAY=1\n[Q2POD]\nTHEME=2\n', False), ('[Q2POD]\nBTRELAY=1', True)])
def test_bluealsa_runs_the_source_role_alone_while_the_relay_is_on(tmp_path, ini, source_alone):
    """bluealsa's run script, as patch/bt_launch.sh with BTRELAY=1: `-p a2dp-source` alone, else every role"""
    args = bluealsa_args(tmp_path, ini)
    profiles = [args[i + 1] for i, a in enumerate(args) if a == '-p']
    assert profiles == (['a2dp-source'] if source_alone else ['a2dp-source', 'a2dp-sink', 'hfp-ag', 'hsp-ag']), args
    assert '-c' in args and '--keep-alive=5' in args
    assert '--sbc-quality=medium' in args and '--ldac-quality=standard' in args, "today's starting qualities (patch/bt_launch.sh BLUEALSA_MAIN)"


def test_codec_chosen_is_asked_for_and_kept(q2):
    q = q2()
    connected(q)
    a = q.api()
    until(lambda: 'available=SBC,aptX,LDAC' in a.ask('codec'), what='codecs')
    assert a.ask('codec AAC') == 'err codec'
    assert a.ask('codec LDAC') == 'ok'
    q.out.wait(lambda l: l == f'SelectCodec {BUDS} LDAC')
    until(lambda: a.status()['codec'] == 'LDAC', what='LDAC')
    assert 'codec=LDAC' in (q.tmp/'mnt/data/vamp/q2btd.state').read_text()
    assert a.ask('disconnect') == 'ok'  # the next connection starts on SBC again, and is moved to LDAC
    n = len(q.out.lines)
    assert a.ask(f'connect {BUDS}') == 'ok'
    q.out.wait(lambda l: l == f'SelectCodec {BUDS} LDAC', start=n)


def test_the_status_line_says_the_codecs_rate_and_bit_rate(q2):
    """`rate=` (the PCM's) and `kbps=` beside `codec=`, today's bt_kbps (patch/bt_detail.c): aptX and aptX HD by the
    rate's family, 0 where bluealsa does not say (SBC, AAC, and LDAC, whose quality VampOS's bluealsa leaves to its
    default); both 0 with no headset"""
    q = q2()
    connected(q)
    a = q.api()
    until(lambda: (a.status()['rate'], a.status()['kbps']) == ('48000', '0'), what='SBC at 48 kHz')
    assert a.ask('codec aptX') == 'ok'
    until(lambda: (a.status()['codec'], a.status()['kbps']) == ('aptX', '384'), what='aptX at 384 kbps')
    assert a.ask('codec LDAC') == 'ok'
    until(lambda: (a.status()['rate'], a.status()['kbps']) == ('96000', '0'), what='LDAC at 96 kHz')
    assert a.ask('disconnect') == 'ok'
    until(lambda: (a.status()['rate'], a.status()['kbps']) == ('0', '0'), what='none')


def test_battery(q2):
    q = q2()
    connected(q)
    a = q.api()
    until(lambda: a.status()['battery'] == '80', what='battery 80')
    assert a.ask('watch') == 'ok'
    q.tell(f'battery {BUDS} 55')
    a.wait_event(lambda e: e.startswith('status ') and ' battery=55 ' in e)


def test_absolute_volume_both_ways(q2):
    q = q2()
    connected(q)
    q.play.got.wait(lambda l: l == f'output bluetooth dev={BUDS}')
    q.play.push(volume=50)
    q.out.wait(lambda l: l == f'set {BUDS} Volume 64')  # 127 * 50 / 100, rounded
    n = len(q.play.got.lines)
    q.tell(f'hvol {BUDS} 100')
    q.play.got.wait(lambda l: l == 'volume 79', start=n)  # the volume whose level (127 v / 100) is nearest
    q.play.push(volume=79)
    time.sleep(0.8)
    assert len(q.out.has(f'set {BUDS} Volume')) == 1, 'the headset\'s own level was written back to it'


# patch/nav/playback_power.c's bt_vol_gentle: the Gentle curve's level for each volume 0 to 100
GENTLE = [0, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 5, 5, 5, 6, 6, 6, 7, 7, 7, 8, 8, 8, 9, 9, 9, 10, 10, 10, 10, 11, 11, 11,
          12, 12, 12, 13, 13, 13, 14, 14, 14, 15, 15, 15, 16, 16, 16, 17, 17, 17, 17, 18, 18, 18, 19, 20, 21, 22, 23, 24, 25, 27,
          28, 29, 30, 32, 33, 35, 37, 38, 40, 42, 44, 46, 48, 51, 53, 55, 58, 61, 64, 67, 70, 73, 77, 80, 84, 88, 92, 96, 101,
          106, 111, 116, 121, 127]


def even(v):
    """patch/nav/playback_power.c's bt_vol_level on Even: 127 v / 100 rounded, at least 1 above 0"""
    return 0 if v <= 0 else 127 if v >= 100 else 1 if v == 1 else (127 * v + 50) // 100


def test_q2playds_echo_of_an_older_level_is_not_written_over_the_headsets(q2):
    """the headset moves twice before q2playd's line for the first move comes: that line (the volume the first level
    read as) is an echo, and the headset's newer level stays; a volume q2playd moves to on its own is still written"""
    q = q2()
    connected(q)
    q.play.got.wait(lambda l: l == f'output bluetooth dev={BUDS}')
    q.play.push(volume=50)
    q.out.wait(lambda l: l == f'set {BUDS} Volume 64')
    n = len(q.play.got.lines)
    q.tell(f'hvol {BUDS} 100')
    q.play.got.wait(lambda l: l == 'volume 79', start=n)
    q.tell(f'hvol {BUDS} 2')
    q.play.got.wait(lambda l: l == 'volume 1', start=n)
    q.play.push(volume=79)  # q2playd's line for the first move, after the second
    q.play.push(volume=1)
    time.sleep(0.5)
    assert q.out.has(f'set {BUDS} Volume') == [f'set {BUDS} Volume 64'], "an older level was written over the headset's"
    q.play.push(volume=30)  # the wheel: written
    q.out.wait(lambda l: l == f'set {BUDS} Volume 38')


def test_every_even_level_reads_back_as_todays(q2):
    """each of the headset's 128 levels reads back as bt_vol_q2 reads it on Even: the volume whose level is nearest,
    the lowest of those as near (at 2, 7, 16, ... a rounding of 100 L / 127 gives the higher)"""
    q = q2()
    connected(q)
    q.play.got.wait(lambda l: l == f'output bluetooth dev={BUDS}')
    q.play.push(volume=50)  # level 64, which q2playd's volume already reads as: not told back
    q.out.wait(lambda l: l == f'set {BUDS} Volume 64')
    wrong = []
    for level in (lv for lv in range(128) if lv != 64):
        want = min(range(101), key=lambda v: (abs(even(v) - level), v))
        n = len(q.play.got.lines)
        q.tell(f'hvol {BUDS} {level}')
        _, got = q.play.got.wait(lambda l: l.startswith('volume '), start=n)
        if got != f'volume {want}':
            wrong.append((level, got, want))
    assert not wrong, wrong


def test_the_gentle_volume_curve_both_ways(q2):
    """a device with today's `gentle` line in /mnt/data/q2-btvollimit (its address in any case, beside another device's
    limit line) gets the Q2's volume on the Gentle curve (bt_vol_avrcp), and a level it sets reads back as the lowest
    volume nearest it (bt_vol_q2)"""
    q = q2(btlim=f'{SPEAKER} 60\n{BUDS.lower()} gentle\n')
    connected(q)
    q.play.got.wait(lambda l: l == f'output bluetooth dev={BUDS}')
    q.play.push(volume=50)
    q.out.wait(lambda l: l == f'set {BUDS} Volume {GENTLE[50]}')
    for level, volume in ((40, 75), (2, 4), (101, 95), (127, 100)):
        n = len(q.play.got.lines)
        q.tell(f'hvol {BUDS} {level}')
        q.play.got.wait(lambda l, v=volume: l == f'volume {v}', start=n)
        q.play.push(volume=volume)  # q2playd follows: the level it gives is the headset's own, not written back
    time.sleep(0.8)
    assert len(q.out.has(f'set {BUDS} Volume')) == 1, "the headset's own level was written back to it"


def test_a_volume_limit_set_is_todays_file_and_q2playd_is_told_at_once(q2):
    """`limit ADDR N` writes today's /mnt/data/q2-btvollimit (patch/bt_vol_limit.c: `MAC N` for 0 to 99, No Limit, 100,
    never stored), the device's other line and every other device's kept byte for byte, through a temp file renamed; the
    device line says limit= and curve=; while the device is q2playd's output, `output bluetooth dev=MAC` is sent again,
    on which q2playd reads its limit at once"""
    btlim = f'{SPEAKER} 60\n{BUDS.lower()} gentle\nnot a line\n'
    q = q2(btlim=btlim)
    connected(q)
    q.play.got.wait(lambda l: l == f'output bluetooth dev={BUDS}')
    f = q.tmp/'mnt/data/q2-btvollimit'
    a = q.api()
    assert a.ask('watch') == 'ok'
    ino = f.stat().st_ino
    n = len(q.play.got.lines)
    assert a.ask(f'limit {BUDS} 30') == 'ok'
    assert f.read_text() == btlim + f'{BUDS} 30\n'
    assert f.stat().st_ino != ino, 'written in place, not renamed into place'
    q.play.got.wait(lambda l: l == f'output bluetooth dev={BUDS}', start=n, timeout=1)
    a.wait_event(lambda e: e.startswith(f'device addr={BUDS} ') and e.endswith(' limit=30 curve=gentle'))
    assert a.ask(f'limit {BUDS} 45') == 'ok'
    assert f.read_text() == btlim + f'{BUDS} 45\n'
    assert a.ask(f'limit {BUDS} 100') == 'ok'
    assert f.read_text() == btlim
    for bad in ('101', '-1', 'none', '', '4x'):
        assert a.ask(f'limit {BUDS} {bad}'.rstrip()) == 'err limit', bad
    assert a.ask('limit AA:BB:CC:DD:EE:09 30') == 'err no such device'
    assert [l for l in a.lines_until_ok('devices') if l.startswith(f'device addr={BUDS} ') and l.endswith(' limit=100 curve=gentle')]


def test_a_new_devices_line_past_todays_16_takes_the_oldest_ones_place(q2):
    """bt_vol_limit.c holds 16 devices and passes over a 17th in the file: a new one takes the first device's place"""
    others = [f'AA:BB:CC:DD:F0:{i:02X}' for i in range(16)]  # made up
    btlim = ''.join(f'{m} {50 + i}\n' for i, m in enumerate(others)) + f'{others[0]} gentle\n'
    q = q2(btlim=btlim)
    connected(q)
    assert q.api().ask(f'limit {BUDS} 30') == 'ok'
    assert (q.tmp/'mnt/data/q2-btvollimit').read_text() == ''.join(f'{m} {50 + i}\n' for i, m in enumerate(others) if i) + f'{BUDS} 30\n'


def test_a_volume_curve_set_is_written_and_the_headset_moved_to_it_at_once(q2):
    """`curve ADDR even|gentle`: today's `MAC gentle` line written or dropped (Even never stored) beside the device's
    limit line, and the connected headset's level written on the new curve at once"""
    q = q2(btlim=f'{BUDS} 70\n')
    connected(q)
    q.play.got.wait(lambda l: l == f'output bluetooth dev={BUDS}')
    q.play.push(volume=50)
    q.out.wait(lambda l: l == f'set {BUDS} Volume 64')
    f = q.tmp/'mnt/data/q2-btvollimit'
    a = q.api()
    n = len(q.out.lines)
    assert a.ask(f'curve {BUDS} gentle') == 'ok'
    q.out.wait(lambda l: l == f'set {BUDS} Volume {GENTLE[50]}', start=n, timeout=1)
    assert f.read_text() == f'{BUDS} 70\n{BUDS} gentle\n'
    assert [l for l in a.lines_until_ok('devices') if l.startswith(f'device addr={BUDS} ') and l.endswith(' limit=70 curve=gentle')]
    n = len(q.out.lines)
    assert a.ask(f'curve {BUDS} even') == 'ok'
    q.out.wait(lambda l: l == f'set {BUDS} Volume 64', start=n, timeout=1)
    assert f.read_text() == f'{BUDS} 70\n'
    assert a.ask(f'curve {BUDS} steep') == 'err curve'
    assert a.ask('curve AA:BB:CC:DD:EE:09 gentle') == 'err no such device'


def test_headset_buttons_and_track_display(q2):
    q = q2()
    connected(q)
    q.out.wait(lambda l: l == 'player registered /vamp/q2btd/player')
    for button, verb in (('Play', 'resume'), ('Pause', 'pause'), ('Next', 'next'), ('Previous', 'previous')):
        n = len(q.play.got.lines)
        q.tell(f'button {button}')
        q.out.wait(lambda l, b=button: l == f'button {b}: ok')
        q.play.got.wait(lambda l, v=verb: l == v, start=n)
    q.play.push(title='Gamma', state=1)
    q.out.wait(lambda l: l == 'player-changed status=Playing title=Gamma position=3000000')
    q.play.push(title='Delta', state=1)  # the next song, still playing: the title alone changed
    q.out.wait(lambda l: l == 'player-changed status=Playing title=Delta position=3000000')


def test_a_pause_is_no_new_song_to_the_car(q2):
    """BlueZ 5.88 takes each Metadata it is sent as a new track (profiles/audio/media.c parse_player_metadata: its
    position back to 0, AVRCP's TRACK_CHANGED to the car): a pause or a resume of the same song sends PlaybackStatus and
    Position, no Metadata"""
    q = q2()
    connected(q)
    q.out.wait(lambda l: l == 'player registered /vamp/q2btd/player')
    q.play.push(title='Alpha', state=1)
    q.out.wait(lambda l: l.startswith('player-changed status=Playing title=Alpha position=3000000'))
    for state, word in ((2, 'Paused'), (1, 'Playing')):
        m = len(q.out.lines)
        q.play.push(title='Alpha', state=state)
        _, line = q.out.wait(lambda l, w=word: l.startswith(f'player-changed status={w}'), start=m)
        assert line == f'player-changed status={word} position=3000000', line


# ---- AirPods' ears (docs/btd.md#ear-detection), as patch/headset.c's headset_ears ----

def airpods(q2):
    q = q2(devs=(PODS_DEV,), state=f'last={PODS}\n', aacp=True)
    q.aacp.got.wait(lambda l: l == 'connected', timeout=8)
    for want in (AACP_HELLO, AACP_FLAGS, AACP_NOTIFY):
        q.aacp.got.wait(lambda l, w=want: l == w)
    q.out.wait(lambda l: l == 'player registered /vamp/q2btd/player')
    q.play.got.wait(lambda l: l == f'output bluetooth dev={PODS}')
    return q


def said(q, start):
    return [l for l in q.play.got.lines[start:] if l in ('pause', 'resume')]


def test_airpods_get_the_handshake_and_an_ear_out_pauses_and_back_in_resumes(q2):
    q = airpods(q2)
    q.play.push(state=1)
    q.aacp.send(ears(0, 0))  # the first report: both worn, nothing done
    q.aacp.send(bytes([4, 0, 4, 0, 6, 0, 1]))  # cut short: passed over
    q.aacp.send(bytes([4, 0, 4, 0, 0x1b, 0, 1, 0]))  # another report between the ear reports: passed over
    time.sleep(0.5)
    n = len(q.play.got.lines)
    q.aacp.send(ears(1, 0))  # the primary out
    q.play.got.wait(lambda l: l == 'pause', start=n)
    q.play.push(state=2)
    n = len(q.play.got.lines)
    q.aacp.send(ears(0, 1))  # the buds swap slots as the primary leaves: one worn is still one
    time.sleep(0.5)
    assert said(q, n) == [], 'one bud of the two worn back resumed'
    q.aacp.send(ears(0, 0))
    q.play.got.wait(lambda l: l == 'resume', start=n)


def test_one_bud_worn_out_and_back_resumes(q2):
    """the buds worn are counted: listening with one, the other in the case, that one back resumes"""
    q = airpods(q2)
    q.play.push(state=1)
    q.aacp.send(ears(0, 2))
    time.sleep(0.3)
    n = len(q.play.got.lines)
    q.aacp.send(ears(1, 2))
    q.play.got.wait(lambda l: l == 'pause', start=n)
    q.play.push(state=2)
    q.aacp.send(ears(0, 2))
    q.play.got.wait(lambda l: l == 'resume', start=n)


def test_a_first_report_of_none_worn_pauses_and_never_resumes(q2):
    q = airpods(q2)
    q.play.push(state=1)
    n = len(q.play.got.lines)
    q.aacp.send(ears(2, 2))  # both in the case
    q.play.got.wait(lambda l: l == 'pause', start=n)
    q.play.push(state=2)
    q.aacp.send(ears(0, 0))
    time.sleep(0.5)
    assert 'resume' not in said(q, n), 'a first report of none worn granted a resume'


def test_the_headsets_play_waits_for_the_ears_and_its_pause_counts_as_the_removal(q2):
    """AirPods send AVRCP Pause as a bud comes out, a moment before the ear report: that pause is the ear's, so the
    buds back resume; a Play while the ears hold the pause, or with none worn, is dropped"""
    q = airpods(q2)
    q.play.push(state=1)
    q.aacp.send(ears(0, 0))
    time.sleep(0.3)
    n = len(q.play.got.lines)
    q.tell('button Pause')
    q.play.got.wait(lambda l: l == 'pause', start=n)
    q.play.push(state=2)
    q.aacp.send(ears(1, 0))
    time.sleep(0.3)
    m = len(q.play.got.lines)
    q.tell('button Play')
    q.out.wait(lambda l: l == 'button Play: ok')
    time.sleep(0.3)
    assert said(q, m) == [], "the headset's Play went past an ear pause"
    q.aacp.send(ears(0, 0))
    q.play.got.wait(lambda l: l == 'resume', start=m)
    q.play.push(state=1)
    q.aacp.send(ears(1, 1))  # none worn: paused, and a Play then is dropped
    q.play.got.wait(lambda l: l == 'pause', start=m + 1)
    q.play.push(state=2)
    time.sleep(1.6)
    k, o = len(q.play.got.lines), len(q.out.lines)
    q.tell('button Play')
    q.out.wait(lambda l: l == 'button Play: ok', start=o)
    time.sleep(0.3)
    assert said(q, k) == [], "the headset's Play started the music with no bud worn"


def test_other_headsets_get_no_aacp(q2):
    q = q2(aacp=True)  # Fixture Buds
    connected(q)
    time.sleep(1)
    assert not q.aacp.got.lines


# ---- Guest Play (docs/btd.md#a-guest-playing): the car's track display and keys are the guest's phone's ----

def player(q):
    """the player's properties as the stand-in BlueZ reads them (GetAll), a dict of what it printed"""
    n = len(q.out.lines)
    q.tell('playerget')
    _, line = q.out.wait(lambda l: l.startswith('player ') and not l.startswith('player registered'), start=n)
    return dict(re.findall(r' (\S+?)=(.*?)(?= \S+=|$)', line))


OWNER = {'status': 'Playing', 'xesam:title': 'Alpha', 'xesam:album': 'First', 'xesam:artist': 'Ann', 'mpris:length': '200000000',
         'position': '3000000'}
GUESTS = {'status': 'Playing', 'xesam:title': 'Paper Lanterns', 'xesam:album': 'Harbor Lights', 'xesam:artist': 'Juniper Vale',
          'xesam:genre': 'Folk', 'xesam:trackNumber': '3', 'mpris:length': '215000000', 'position': '42000000'}
VERBS = ('resume', 'pause', 'toggle', 'next', 'previous')


def owner_playing(q):
    connected(q)
    q.out.wait(lambda l: l == 'player registered /vamp/q2btd/player')
    q.guest.got.wait(lambda l: l == 'status')
    q.play.push(title='Alpha', state=1)
    q.out.wait(lambda l: l == 'player-changed status=Playing title=Alpha position=3000000')
    assert player(q) == OWNER


def test_a_phone_guest_is_what_the_car_shows_and_its_keys_go_to_the_phone(q2):
    """patch/q2_guest.c's notify_car on today's Vamp: while a phone guest plays, the car's track display is the guest's
    song and its keys go to the guest's phone (Q2GUEST/1 `key`), none to q2playd; when the guest goes, q2playd's again"""
    q = q2(guest=True)
    owner_playing(q)
    m = len(q.out.lines)
    q.guest.push(guest_line(**GUEST_SONG))
    q.out.wait(lambda l: l == 'player-changed status=Playing title=Paper Lanterns position=42000000', start=m)
    assert player(q) == GUESTS
    n, g = len(q.play.got.lines), len(q.guest.got.lines)
    for button, key in (('Next', 'next'), ('Previous', 'prev'), ('PlayPause', 'toggle'), ('Pause', 'pause'), ('Play', 'play'),
                        ('Stop', 'pause')):
        k = len(q.guest.got.lines)
        q.tell(f'button {button}')
        q.out.wait(lambda l, b=button: l == f'button {b}: ok')
        q.guest.got.wait(lambda l, w=key: l == f'key {w}', start=k)
    assert not [l for l in q.play.got.lines[n:] if l in VERBS], "a guest's key went to q2playd"
    m = len(q.out.lines)
    q.guest.push(guest_line(**dict(GUEST_SONG, state='paused', status='paused', position='44000')))
    q.out.wait(lambda l: l.startswith('player-changed status=Paused'), start=m)
    assert player(q) == dict(GUESTS, status='Paused', position='44000000')
    m = len(q.out.lines)
    q.guest.push(guest_line(**dict(GUEST_SONG, title='Salt%20Road', track='4', duration='180000', position='0')))
    q.out.wait(lambda l: l == 'player-changed status=Playing title=Salt Road position=0', start=m)
    m = len(q.out.lines)
    q.guest.push('event what=left name=Fixture%20Phone')
    q.guest.push(GUEST_IDLE)
    q.out.wait(lambda l: l == 'player-changed status=Playing title=Alpha position=3000000', start=m)
    assert player(q) == OWNER
    g = len(q.guest.got.lines)
    q.tell('button Next')
    q.out.wait(lambda l: l == 'button Next: ok')
    q.play.got.wait(lambda l: l == 'next', start=n)
    assert not [l for l in q.guest.got.lines[g:] if l.startswith('key ')], "the owner's key went to the guest"


def test_a_network_receivers_guest_stays_the_owners(q2):
    """notify_car leaves a DLNA guest's song to the player (`source=dlna`): neither the display nor the keys move"""
    q = q2(guest=True)
    owner_playing(q)
    q.guest.push(guest_line(**GUEST_SONG, source='dlna'))
    time.sleep(0.5)
    assert player(q) == OWNER
    n = len(q.play.got.lines)
    q.tell('button Next')
    q.play.got.wait(lambda l: l == 'next', start=n)
    assert not q.guest.got.has('key ')


def test_the_guest_service_gone_and_back(q2):
    """q2-guest ending mid-song gives the car q2playd's song again; q2btd connects again and asks the status anew"""
    q = q2(guest=True)
    owner_playing(q)
    m = len(q.out.lines)
    q.guest.push(guest_line(**GUEST_SONG))
    q.out.wait(lambda l: l == 'player-changed status=Playing title=Paper Lanterns position=42000000', start=m)
    m = len(q.out.lines)
    q.guest.drop()
    q.out.wait(lambda l: l == 'player-changed status=Playing title=Alpha position=3000000', start=m)
    m = len(q.out.lines)
    until(lambda: len(q.guest.got.has('Q2GUEST/1')) >= 2, timeout=8, what='connected again')
    q.out.wait(lambda l: l == 'player-changed status=Playing title=Paper Lanterns position=42000000', start=m)
    assert player(q) == GUESTS


def test_forget(q2):
    """Forget This Device as today's (patch/bt_detail.c, btlim_forget): unpaired, and its Volume Limit and Curve
    lines gone from /mnt/data/q2-btvollimit, any other device's kept"""
    q = q2()
    connected(q)
    f = q.tmp/'mnt/data/q2-btvollimit'
    f.write_text(f'{SPEAKER} 40\n{BUDS} 30\n{BUDS.lower()} gentle\n{SPEAKER} gentle\n')
    a = q.api()
    assert a.ask(f'forget {BUDS}') == 'ok'
    q.out.wait(lambda l: l == f'RemoveDevice {BUDS}')
    until(lambda: f.read_text() == f'{SPEAKER} 40\n{SPEAKER} gentle\n', what='its limit and curve lines dropped')
    assert f'last=\n' in (q.tmp/'mnt/data/vamp/q2btd.state').read_text()
    assert not [l for l in a.lines_until_ok('devices') if BUDS in l]
    q.play.got.wait(lambda l: l == 'output dac')


def test_the_socket_is_never_open_to_all_between_its_bind_and_its_chmod(q2):
    """perm/q2perm.h q2perm_bind_private: q2btd started under umask 0 and held after its bind (Q2PERM_BIND_PAUSE), its
    bt.sock.new already owner-only there, then 0600 and renamed to bt.sock"""
    pause = conformance.BindPause()
    q = q2(pause=pause)
    (where, mode), = pause.seen()
    assert where == str(q.tmp/'run/vamp/bt.sock.new')
    if not conformance.socket_mode_kept(q.tmp/'run/vamp'):
        pytest.skip(conformance.MODE_NOT_KEPT)
    assert mode & 0o077 == 0, f'{where} was {oct(mode)} between its bind and its chmod'
    assert (q.tmp/'run/vamp/bt.sock').stat().st_mode & 0o777 == 0o600


def test_daemons_that_come_back(q2):
    q = q2()
    connected(q)
    q.si.terminate()
    q.si.wait(5)
    q.play.got.wait(lambda l: l == 'output dac')
    q.standin()
    q.out.wait(lambda l: l.startswith('agent registered'))
    q.out.wait(lambda l: l == 'player registered /vamp/q2btd/player')
    q.out.wait(lambda l: l == f'Connect {BUDS}', timeout=8)


def test_conformance_every_command_is_on_the_page():
    conformance.check_coverage('bt.md')


@pytest.mark.parametrize('n', range(len(conformance.blocks('bt.md'))))
def test_conformance_bt(q2, n):
    q = q2()
    connected(q)
    a = q.api()
    until(lambda: 'available=SBC' in a.ask('codec') and a.status()['battery'] == '80', what='settled')
    conformance.replay(q.tmp/'run/vamp/bt.sock', conformance.blocks('bt.md')[n])


if __name__ == '__main__':
    sys.exit(pytest.main([__file__, '-q', '-p', 'no:cacheprovider', *sys.argv[1:]]))
