#!/usr/bin/env python3
"""q2pkgd, the launcher (docs/platform/packages.md#starting-and-stopping-q2pkg1): `q2pkgd serve` built for this
machine, starting apps under BusyBox 1.37.0's own runsv (the image's applet, built for this machine from the tarball
Buildroot fetched), with a stand-in for q2-subsonic on the card. Q2PKG/1's transcripts replayed as root, the API 0
capability line, stops, an API 0 app's Q2NET/1 wakes while it runs, an API 1 app through app-run, a service kept up, the peer checks, Stop Streaming Services'
`streaming stop`, the app in front (`front`) and the background rule, and q2playd starting a stopped app for a
server play through it. Run it as python3 test/launch.py (pytest). Q2PKGD_SOURCE and
Q2PLAYD_SOURCE build other copies, Q2_BUSYBOX_TAR names another BusyBox tarball."""
import os
import pathlib
import socket
import subprocess
import sys
import tarfile
import threading
import time

import pytest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import conformance  # noqa: E402
import pkgd as pkgd_test  # noqa: E402
import playd  # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parents[1]
PKGD = pathlib.Path(os.environ.get('Q2PKGD_SOURCE') or ROOT/'pkgd/q2pkgd.c')
BUSYBOX = pathlib.Path(os.environ.get('Q2_BUSYBOX_TAR') or pathlib.Path.home()/'.cache/q2-os/dl/busybox/busybox-1.37.0.tar.bz2')
CAPS = 'catalogue playlist ahead ratings likes grow sleep\n'  # the words docs/platform/packages.md names, this image's for an API 0 app

# The stand-in API 0 app, as q2-subsonic's run script and daemon behave: the launcher returns once the loop runs in the
# background with its pid in /tmp/q2-navi; the app records the caps line it found, takes a .catplay there at its start
# as answered, then listens on its browse socket and answers each new .catplay with an m3u of its own.
NAVI_RUN = r'''#!/bin/sh
pid={root}/tmp/q2-navi
[ -f $pid ] && kill -0 "$(cat $pid)" 2>/dev/null && exit 0
( trap 'rm -f $pid; exit 0' TERM
  python3 {root}/navi.py &
  child=$!
  trap 'kill -TERM $child; wait $child; rm -f $pid; exit 0' TERM
  wait $child
  rm -f $pid ) </dev/null >/dev/null 2>&1 &
echo $! > $pid
'''
NAVI_PY = r'''import os, signal, socket, sys, time
root = {root!r}
signal.signal(signal.SIGTERM, lambda *a: (os.path.exists(root + '/tmp/q2-navi.browse.sock') and os.unlink(root + '/tmp/q2-navi.browse.sock'), sys.exit(0)))
caps = open(root + '/tmp/q2-addon.caps').read() if os.path.exists(root + '/tmp/q2-addon.caps') else None
open(root + '/navi.started', 'a').write(repr(caps) + '\n')
cp = root + '/tmp/q2-navi.catplay'
seen = open(cp).read() if os.path.exists(cp) else None
time.sleep(float(os.environ.get('NAVI_DELAY', '0.5')))
s = socket.socket(socket.AF_UNIX)
s.bind(root + '/tmp/q2-navi.browse.sock')
s.listen(1)
while True:
    now = open(cp).read() if os.path.exists(cp) else None
    if now and now != seen:
        seen = now
        seq = now.split()[0]
        os.makedirs(root + '/mnt/mmc/.navi/cache', exist_ok=True)  # the song whole before its line, as the app renames it in
        open(root + '/mnt/mmc/.navi/cache/s1.flac', 'wb').write(b'song')
        open(root + '/tmp/navi.m3u', 'w').write('#EXTM3U\n/mnt/mmc/.navi/cache/s1.flac\n')
        open(root + '/tmp/q2-navi.play.tmp', 'w').write(seq + ' /tmp/navi.m3u\n')
        os.rename(root + '/tmp/q2-navi.play.tmp', root + '/tmp/q2-navi.play')
    time.sleep(0.1)
'''
RADIO = 'name=Radio\napi=1\nversion=1.2.0\nkind=browse\nentry=q2-radio --quiet\npermissions=playback,network-hold\n'
CHIME = 'name=Chime\napi=1\nversion=1\nkind=service\nentry=q2-chime\npermissions=background\n'


@pytest.fixture(scope='session')
def bins(tmp_path_factory):
    out = tmp_path_factory.mktemp('launch')
    pkgd_test.compile_q2pkgd(out/'q2pkgd', source=PKGD, perm=conformance.PERM)
    with tarfile.open(BUSYBOX) as t:
        t.extractall(out, filter='data')
    src = out/'busybox-1.37.0'
    subprocess.run(['make', 'allnoconfig'], cwd=src, check=True, capture_output=True)
    conf = (src/'.config').read_text()
    for o in ('RUNSV', 'SV'):
        conf = conf.replace(f'# CONFIG_{o} is not set', f'CONFIG_{o}=y')
    (src/'.config').write_text(conf)
    subprocess.run('yes "" | make oldconfig', shell=True, cwd=src, check=True, capture_output=True)
    subprocess.run(['make', f'-j{os.cpu_count() or 2}', 'busybox'], cwd=src, check=True, capture_output=True)
    (out/'runsv').symlink_to(src/'busybox')
    (out/'sv').symlink_to(src/'busybox')
    return {'pkgd': out/'q2pkgd', 'runsv': out/'runsv', 'sv': out/'sv', 'playd': playd.build(tmp_path_factory.mktemp('playd'))}


def card(root):
    """the examples' card: .navi (API 0), .radio (API 1, not added), .dusk (a theme), .chime (a service)"""
    for d in ('tmp', 'run/vamp', 'mnt/data/vamp', 'etc'):
        (root/d).mkdir(parents=True, exist_ok=True)
    (root/'etc/passwd.base').write_text('root:x:0:0:root:/root:/bin/sh\n')
    (root/'etc/group.base').write_text('root:x:0:\n')
    apps = {'navi': ('name=Navi\ncatalogue=1\n', {'run': NAVI_RUN.format(root=root)}),
            'radio': (RADIO, {'q2-radio': f'#!/bin/sh\nid -u > {root}/radio.ran\nexec sleep 1000\n'}),
            'dusk': ('name=Dusk\napi=1\nversion=1\nkind=theme\n', {}),
            'chime': (CHIME, {'q2-chime': f'#!/bin/sh\necho x >> {root}/chime.ran\nexit 1\n'})}
    for name, (manifest, files) in apps.items():
        d = root/'mnt/mmc'/f'.{name}'
        d.mkdir(parents=True, exist_ok=True)
        (d/'q2app').write_text(manifest)
        for f, text in files.items():
            (d/f).write_text(text)
            (d/f).chmod(0o755)
    (root/'navi.py').write_text(NAVI_PY.format(root=str(root)))


class Pkgd:
    """q2pkgd serve under root, in a user namespace where this suite's connections arrive as uid"""
    def __init__(self, bins, root, uid=0, extra=()):
        self.root, self.bins = root, bins
        self.log = root/'pkgd.log'
        ns = ['bwrap', '--unshare-user', '--uid', str(uid), '--gid', str(uid), '--bind', '/', '/',
              '--dev-bind', '/dev', '/dev', '--proc', '/proc', '--die-with-parent']
        self.p = subprocess.Popen(ns + [str(bins['pkgd']), 'serve', '--root', str(root), '--runsv', str(bins['runsv']),
                                        '--self', str(bins['pkgd']), *extra], stderr=open(self.log, 'wb'))
        # ready once it answers a hello, not once its socket's file is there: bind makes the file, and a connect
        # before its listen is refused
        end = time.monotonic() + 5
        while not self.hello():
            assert self.p.poll() is None, f'q2pkgd ended at its start: {self.log.read_text()!r}'
            assert time.monotonic() < end, f'q2pkgd did not answer a hello within 5 s: {self.log.read_text()!r}'
            time.sleep(0.05)

    def hello(self):
        """whether q2pkgd answers Q2PKG/1's hello now"""
        try:
            with socket.socket(socket.AF_UNIX) as s:
                s.settimeout(5)
                s.connect(str(self.root/'run/vamp/pkg.sock'))
                s.sendall(b'Q2PKG/1\n')
                return s.makefile('r').readline() == 'Q2PKG/1 ok\n'
        except OSError:
            return False

    def say(self, *lines):
        """the answers to Q2PKG/1 lines, the hello's first"""
        s = socket.socket(socket.AF_UNIX)
        s.connect(str(self.root/'run/vamp/pkg.sock'))
        s.settimeout(10)
        f = s.makefile('rw')
        out = []
        for line in ('Q2PKG/1',) + lines:
            f.write(line + '\n')
            f.flush()
            out.append(f.readline().rstrip('\n'))
        s.close()
        return out[1:] if out[0] == 'Q2PKG/1 ok' else out

    def stop(self):
        self.p.terminate()
        self.p.wait(10)
        return self.log.read_text()

    def clear(self):
        """every runsv it started told to stop its app and end (runit's d, then x), and navi's loop ended"""
        for sv in (self.root/'run/vamp/sv').glob('*/supervise/control'):
            try:
                fd = os.open(sv, os.O_WRONLY | os.O_NONBLOCK)
                os.write(fd, b'dx')
                os.close(fd)
            except OSError:
                pass
        try:
            os.kill(int((self.root/'tmp/q2-navi').read_text()), 15)
        except (OSError, ValueError):
            pass


@pytest.fixture
def pkgd(bins, tmp_path):
    started = []

    def go(uid=0, extra=()):
        card(tmp_path)
        started.append(Pkgd(bins, tmp_path, uid, extra))
        return started[-1]
    yield go
    for p in started:
        if p.p.poll() is None:
            p.stop()
        p.clear()


def until(pred, secs=5.0):
    end = time.monotonic() + secs
    while time.monotonic() < end and not pred():
        time.sleep(0.05)
    return pred()


# ---- the page's transcripts ----

def test_conformance_every_command_is_on_the_page():
    conformance.check_coverage('packages.md')


@pytest.mark.parametrize('n', range(len(conformance.blocks('packages.md'))))
def test_conformance_packages(pkgd, tmp_path, n):
    pkgd()
    conformance.replay(tmp_path/'run/vamp/pkg.sock', conformance.blocks('packages.md')[n], timeout=15)


# ---- API 0 ----

def test_an_api_0_app_finds_the_image_s_words_and_runs_under_runsv(bins, pkgd, tmp_path):
    p = pkgd()
    (tmp_path/'tmp/q2-addon.caps').write_text('playlist progress pages\n')  # a stale line: rewritten before the start
    assert p.say('start navi') == ['ok']
    assert until(lambda: (tmp_path/'navi.started').exists())
    assert (tmp_path/'navi.started').read_text() == repr(CAPS) + '\n', 'the caps line, written before the app started'
    st = subprocess.run([str(bins['sv']), 'status', str(tmp_path/'run/vamp/sv/navi')], capture_output=True, text=True).stdout
    assert st.startswith('run: '), f'runsv runs it ({st!r})'
    loop = int((tmp_path/'tmp/q2-navi').read_text())
    assert p.say('stop navi') == ['ok']
    assert not (tmp_path/'tmp/q2-navi').exists(), "the loop's TERM: it removed its pid file"
    assert not os.path.exists(f'/proc/{loop}'), 'and it is gone'


def test_an_api_0_app_s_idle_exit_stands(bins, pkgd, tmp_path):
    p = pkgd()
    assert p.say('start navi') == ['ok']
    assert until(lambda: (tmp_path/'navi.started').exists())
    os.kill(int((tmp_path/'tmp/q2-navi').read_text()), 15)  # the app ends itself, as an idle exit
    assert until(lambda: p.say('status navi') == ['status navi stopped'])
    time.sleep(2)
    assert p.say('status navi') == ['status navi stopped'], 'runsv does not start it again'
    assert (tmp_path/'navi.started').read_text().count('\n') == 1


def test_sv_down_ends_an_api_0_app_s_loop(bins, pkgd, tmp_path):
    p = pkgd()
    assert p.say('start navi') == ['ok']
    assert until(lambda: (tmp_path/'tmp/q2-navi').exists())
    subprocess.run([str(bins['sv']), 'down', str(tmp_path/'run/vamp/sv/navi')], check=True, capture_output=True)
    assert until(lambda: not (tmp_path/'tmp/q2-navi').exists())
    assert until(lambda: p.say('status navi') == ['status navi stopped'])


def test_an_api_0_app_started_elsewhere_counts_as_running(pkgd, tmp_path):
    p = pkgd()
    subprocess.run(['/bin/sh', str(tmp_path/'mnt/mmc/.navi/run')], check=True)
    assert until(lambda: (tmp_path/'tmp/q2-navi').exists())
    assert p.say('status navi', 'stop navi', 'status navi') == ['status navi running', 'ok', 'status navi stopped']



class Net(threading.Thread):
    """q2netd's socket as a stand-in: greets Q2NET/1 and answers ok, keeping each line"""
    def __init__(self, root):
        super().__init__(daemon=True)
        self.s = socket.socket(socket.AF_UNIX)
        self.s.bind(str(root/'run/vamp/net.sock'))
        self.s.listen(8)
        self.lines = []
        self.start()

    def run(self):
        while True:
            c, _ = self.s.accept()
            f = c.makefile('rw')
            try:
                for line in f:
                    line = line.strip()
                    f.write(('Q2NET/1 ok' if line == 'Q2NET/1' else 'ok') + '\n')
                    f.flush()
                    if line != 'Q2NET/1':
                        self.lines.append(line)
            except OSError:
                pass
            c.close()


def test_an_api_0_app_holds_the_radio_up_while_its_loop_lives(pkgd, tmp_path):
    """today's addon.c addon_running, which smart_wifi.c smart_needed asks: a card app running keeps Smart Wi-Fi's
    radio on, and wakes it; here Q2NET/1 wake as it starts and every --wake-every S while its loop lives, none after"""
    (tmp_path/'run/vamp').mkdir(parents=True, exist_ok=True)
    net = Net(tmp_path)
    p = pkgd(extra=('--wake-every', '1'))
    assert p.say('start navi') == ['ok']
    assert until(lambda: net.lines.count('wake') >= 1, 2), 'woken as it starts'
    assert until(lambda: net.lines.count('wake') >= 4, 5), f'and again while it runs: {net.lines}'
    assert set(net.lines) == {'wake'}
    assert p.say('stop navi') == ['ok']
    after = len(net.lines)
    time.sleep(2.5)
    assert len(net.lines) == after, 'nothing once its loop has ended'


def test_a_card_game_holds_no_radio(pkgd, tmp_path):
    """addon_running counts the card apps addon.c launches, not a game (game_start)"""
    (tmp_path/'run/vamp').mkdir(parents=True, exist_ok=True)
    net = Net(tmp_path)
    p = pkgd(extra=('--wake-every', '1'))
    card_game(tmp_path)
    assert p.say('start fidget') == ['ok']
    assert until(lambda: (tmp_path/'fidget.ran').exists())
    time.sleep(2.5)
    assert net.lines == []
    assert p.say('stop fidget') == ['ok']


# ---- API 0 card games (docs/internals.md#card-apps: game=1, no run) ----

POPUP = 'modern 1c1c1c 3a3a3a ffffff aaaaaa ff8800 ffffff'  # games.c popup_env's shape


def card_game(root, manifest='name=Buddy\ngame=1\n', stubborn=False, quits=False):
    """.fidget, a card game as q2-fidget is: no run, its binary q2-fidget, which records its pid, its Q2_POPUP, its
    arguments and its uid, then plays until it is ended (a stubborn one ignores TERM), or, quits, until a line comes
    down the FIFO root/fidget.quit, when it ends itself as a game's own Quit does"""
    d = root/'mnt/mmc/.fidget'
    d.mkdir(parents=True, exist_ok=True)
    (d/'q2app').write_text(manifest)
    hold = ("exec python3 -c 'import signal, time; signal.signal(signal.SIGTERM, signal.SIG_IGN); time.sleep(1000)'"
            if stubborn else f'read line < {root}/fidget.quit; exit 0' if quits else 'exec sleep 1000')
    if quits:
        os.mkfifo(root/'fidget.quit')
    (d/'q2-fidget').write_text(f'#!/bin/sh\necho $$ > {root}/fidget.pid\n'
                               f'printf "%s|%s|%s" "${{Q2_POPUP-none}}" "$#" "$(id -u)" > {root}/fidget.ran\n{hold}\n')
    (d/'q2-fidget').chmod(0o755)


def test_a_card_game_runs_its_binary_with_the_theme_s_pop_up_and_stops(pkgd, tmp_path):
    """addon.c addon_game_start: the card's .<id>/q2-<id>, no arguments, Q2_POPUP the theme's pop-up (start's popup=,
    percent-encoded), as root; stop ends it"""
    p = pkgd()
    card_game(tmp_path)
    assert p.say('start fidget popup=' + POPUP.replace(' ', '%20')) == ['ok']
    assert until(lambda: (tmp_path/'fidget.ran').exists() and (tmp_path/'fidget.ran').read_text().count('|') == 2)
    assert (tmp_path/'fidget.ran').read_text() == f'{POPUP}|0|0'
    assert p.say('status fidget') == ['status fidget running']
    pid = int((tmp_path/'fidget.pid').read_text())
    assert p.say('stop fidget') == ['ok']
    assert not os.path.exists(f'/proc/{pid}') and p.say('status fidget') == ['status fidget stopped']
    (tmp_path/'fidget.ran').unlink()
    assert p.say('start fidget') == ['ok'], 'popup= may be left out'
    assert until(lambda: (tmp_path/'fidget.ran').exists() and (tmp_path/'fidget.ran').read_text().count('|') == 2)
    assert (tmp_path/'fidget.ran').read_text() == 'none|0|0'
    assert p.say('stop fidget') == ['ok']


def test_a_card_game_that_ignores_term_is_killed_3_s_on(pkgd, tmp_path):
    """addon.c game_poll: Return held TERMs the game and KILLs one still there GAME_KILL_MS (3 s) later"""
    p = pkgd()
    card_game(tmp_path, stubborn=True)
    assert p.say('start fidget') == ['ok']
    assert until(lambda: (tmp_path/'fidget.pid').exists() and (tmp_path/'fidget.ran').exists())
    pid = int((tmp_path/'fidget.pid').read_text())
    time.sleep(0.5)  # its TERM handler set
    t = time.monotonic()
    assert p.say('stop fidget') == ['ok']
    took = time.monotonic() - t
    assert not os.path.exists(f'/proc/{pid}') and 2.5 < took < 4.5, took


@pytest.mark.parametrize('line, want', [
    ('start fidget popup=modern%3Brm', 'err popup'),          # only letters, digits and spaces reach its environment
    ('start fidget popup=', 'err popup'),
    ('start fidget extra', 'err command'),
])
def test_a_card_game_s_start_refuses_a_bad_line(pkgd, tmp_path, line, want):
    p = pkgd()
    card_game(tmp_path)
    assert p.say(line) == [want]
    assert not (tmp_path/'fidget.ran').exists()


def test_a_card_game_with_the_sound_is_not_started_yet(pkgd, tmp_path):
    """audio=1 (q2-groovebox): today's game opens the output itself, given the device; VampOS's player holds it, and no
    hand-over is designed yet (docs/pkgd.md), so err audio rather than a game with no sound"""
    p = pkgd()
    card_game(tmp_path, 'name=Groovebox\ngame=1\naudio=1\n')
    assert p.say('start fidget') == ['err audio']
    assert not (tmp_path/'fidget.ran').exists()


# ---- API 1 ----

def test_an_api_1_app_runs_through_app_run_as_its_user(bins, pkgd, tmp_path):
    p = pkgd()
    r = subprocess.run([str(bins['pkgd']), 'app-add', str(tmp_path/'mnt/mmc/.radio'), '--root', str(tmp_path)], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert p.say('start radio') == ['ok']
    assert (tmp_path/'run/vamp/sv/radio/run').read_text().endswith(
        f'exec {bins["pkgd"]} app-run {tmp_path}/mnt/mmc/.radio --root {tmp_path} 2>&1\n')
    # here (one uid, a namespace mapping only it) it cannot become app-radio, so app-run runs nothing
    assert until(lambda: 'q2pkgd: cannot become app-radio' in p.log.read_text())
    assert not (tmp_path/'radio.ran').exists()
    assert until(lambda: p.say('status radio') == ['status radio stopped'])


def test_a_removed_api_1_app_is_not_started(bins, pkgd, tmp_path):
    p = pkgd()
    for cmd in (['app-add', str(tmp_path/'mnt/mmc/.radio')], ['app-remove', 'radio']):
        subprocess.run([str(bins['pkgd']), *cmd, '--root', str(tmp_path)], check=True, capture_output=True)
    assert p.say('start radio') == ['err not-added']


def test_a_service_is_kept_up_by_runsv(bins, pkgd, tmp_path):
    """chime's entry ends at once; as a service, runsv starts app-run again (which here cannot drop to its user, so
    each try is app-run's)"""
    p = pkgd()
    subprocess.run([str(bins['pkgd']), 'app-add', str(tmp_path/'mnt/mmc/.chime'), '--root', str(tmp_path)], check=True, capture_output=True)
    assert p.say('start chime') == ['ok']
    assert until(lambda: p.log.read_text().count('cannot become app-chime') >= 2, 6), 'runsv started it again'
    assert p.say('stop chime') == ['ok']


# ---- who may ask ----

def test_a_package_may_ask_after_and_stop_itself_alone(bins, pkgd, tmp_path):
    card(tmp_path)
    (tmp_path/'mnt/data/vamp/apps').write_text('radio 10000 playback,network-hold\n')
    p = pkgd(uid=10000)
    assert p.say('status radio', 'stop radio', 'start radio', 'start navi', 'status navi', 'stop navi') == [
        'status radio stopped', 'ok', 'err permission', 'err permission', 'err permission', 'err permission']
    log = p.stop()
    assert 'refused uid 10000 (app-radio): start navi' in log and 'refused uid 10000 (app-radio): start radio' in log
    assert not (tmp_path/'navi.started').exists()


def test_a_uid_with_no_package_is_refused(pkgd, tmp_path):
    p = pkgd(uid=10005)
    assert p.say('status navi') == ['err permission']
    assert 'refused uid 10005 (no package): status navi' in p.stop()


def test_streaming_stop_and_front_are_root_s_alone(bins, pkgd, tmp_path):
    card(tmp_path)
    (tmp_path/'mnt/data/vamp/apps').write_text('radio 10000 playback,network-hold\n')
    p = pkgd(uid=10000)
    assert p.say('streaming stop', 'front', 'front radio', 'front -') == ['err permission'] * 4
    log = p.stop()
    assert 'refused uid 10000 (app-radio): streaming stop' in log and 'refused uid 10000 (app-radio): front radio' in log
    assert not (tmp_path/'run/vamp/sv/radio').exists()


# ---- Stop Streaming Services: streaming stop (patch/stream_config.c sc_click, patch/addon.c addon_stop) ----

def pid_of(path):
    return int(path.read_text())


def test_streaming_stop_ends_the_card_apps_and_leaves_a_card_game(pkgd, tmp_path):
    """addon_stop TERMs each card app's loop (the app saves its downloads or queue on it); a card game has no pid
    file there (demo forks it), so Stop Streaming Services leaves one playing"""
    p = pkgd()
    card_game(tmp_path)
    assert p.say('streaming stop') == ['ok 0']
    assert p.say('start navi', 'start fidget popup=modern') == ['ok', 'ok']
    assert until(lambda: (tmp_path/'tmp/q2-navi').exists() and (tmp_path/'fidget.pid').exists())
    loop, game = pid_of(tmp_path/'tmp/q2-navi'), pid_of(tmp_path/'fidget.pid')
    assert p.say('streaming stop') == ['ok 1']
    assert not (tmp_path/'tmp/q2-navi').exists() and not os.path.exists(f'/proc/{loop}'), 'the loop TERMed and gone'
    assert p.say('status navi', 'status fidget') == ['status navi stopped', 'status fidget running']
    assert os.path.exists(f'/proc/{game}'), 'the game plays on'
    assert p.say('stop fidget') == ['ok']


def test_streaming_stop_ends_a_loop_started_elsewhere(pkgd, tmp_path):
    """addon_stop's other case: an app whose pid file is there though this UI did not launch it"""
    p = pkgd()
    subprocess.run(['/bin/sh', str(tmp_path/'mnt/mmc/.navi/run')], check=True)
    assert until(lambda: (tmp_path/'tmp/q2-navi').exists())
    loop = pid_of(tmp_path/'tmp/q2-navi')
    assert p.say('streaming stop', 'status navi') == ['ok 1', 'status navi stopped']
    assert not os.path.exists(f'/proc/{loop}')


def test_streaming_stop_leaves_a_service(bins, pkgd, tmp_path):
    """Stop Streaming Services stops no background service (AirPlay, a scrobbler): chime is kept up by runsv"""
    p = pkgd()
    subprocess.run([str(bins['pkgd']), 'app-add', str(tmp_path/'mnt/mmc/.chime'), '--root', str(tmp_path)], check=True, capture_output=True)
    assert p.say('start chime') == ['ok']
    assert p.say('streaming stop') == ['ok 0']
    n = p.log.read_text().count('cannot become app-chime')
    assert until(lambda: p.log.read_text().count('cannot become app-chime') >= n + 2, 6), 'runsv starts it again still'
    assert 'stopped chime' not in p.log.read_text()
    assert p.say('stop chime') == ['ok']


# ---- the app in front: front (docs/platform/packages.md#the-app-in-front) ----

def test_a_card_game_leaving_the_front_ends_and_an_api_0_app_runs_on(pkgd, tmp_path):
    """an API 0 app runs in the background as today's do; a card game runs only while it has the screen, as today's
    (it ends when it is left)"""
    p = pkgd()
    card_game(tmp_path)
    assert p.say('front', 'front navi', 'front') == ['front -', 'ok', 'front navi']
    assert until(lambda: (tmp_path/'tmp/q2-navi').exists())
    loop = pid_of(tmp_path/'tmp/q2-navi')
    assert p.say('front fidget popup=modern', 'front') == ['ok', 'front fidget']
    assert p.say('status navi') == ['status navi running'] and os.path.exists(f'/proc/{loop}'), 'navi left the front and runs on'
    assert until(lambda: (tmp_path/'fidget.ran').exists() and (tmp_path/'fidget.ran').read_text().count('|') == 2)
    assert (tmp_path/'fidget.ran').read_text() == 'modern|0|0', "front's popup= as start's"
    game = pid_of(tmp_path/'fidget.pid')
    assert p.say('front navi', 'front') == ['ok', 'front navi']
    assert not os.path.exists(f'/proc/{game}') and p.say('status fidget') == ['status fidget stopped'], 'the game ended as it left'
    assert p.say('front nobody', 'front') == ['err app', 'front navi'], 'a front refused changes nothing'
    assert p.say('front -', 'front', 'status navi') == ['ok', 'front -', 'status navi running']


def test_the_app_in_front_stopped_is_in_front_no_longer(pkgd, tmp_path):
    p = pkgd()
    assert p.say('front navi', 'stop navi', 'front') == ['ok', 'ok', 'front -']
    assert p.say('start navi', 'front') == ['ok', 'front -'], 'a start is not a front'


def test_an_api_1_app_without_background_is_stopped_as_it_leaves_the_front(bins, pkgd, tmp_path):
    """radio's permissions are playback and network-hold: it leaves the front stopped. chime has background: runsv
    keeps it up after it left. (Here neither can become its user, so each run is app-run's refusal; the stop is
    q2pkgd's log line, the keeping up runsv's starts.)"""
    p = pkgd()
    for app in ('radio', 'chime'):
        subprocess.run([str(bins['pkgd']), 'app-add', str(tmp_path/f'mnt/mmc/.{app}'), '--root', str(tmp_path)], check=True, capture_output=True)
    assert p.say('front radio') == ['ok']
    assert 'stopped radio' not in p.log.read_text()
    assert p.say('front chime') == ['ok']
    assert 'stopped radio' in p.log.read_text(), 'radio stopped before the front answered'
    assert p.say('front -') == ['ok']
    n = p.log.read_text().count('cannot become app-chime')
    assert until(lambda: p.log.read_text().count('cannot become app-chime') >= n + 2, 6), 'chime kept up out of the front'
    assert 'stopped chime' not in p.log.read_text()
    assert p.say('stop chime') == ['ok']


# ---- the UI's words: uicaps (docs/platform/packages.md#the-uis-words) ----

def caps_file(root):
    return (root/'tmp/q2-addon.caps').read_text()


def test_the_ui_s_words_follow_the_services_in_the_caps_file(pkgd, tmp_path):
    p = pkgd()
    assert p.say('uicaps pages progress holdmenu') == ['ok']
    assert caps_file(tmp_path) == CAPS[:-1] + ' pages progress holdmenu\n', 'written as uicaps answered'
    assert p.say('start navi') == ['ok']
    assert until(lambda: (tmp_path/'navi.started').exists())
    assert (tmp_path/'navi.started').read_text() == repr(CAPS[:-1] + ' pages progress holdmenu\n') + '\n', 'and at the start'
    assert p.say('stop navi') == ['ok']
    assert p.say('uicaps playlist pages sleep pages') == ['ok']
    assert caps_file(tmp_path) == CAPS[:-1] + ' pages\n', "a service's word and a repeat dropped"
    assert p.say('uicaps') == ['ok']
    assert caps_file(tmp_path) == CAPS, "none of the UI's, the services' all kept"


@pytest.mark.parametrize('line', [
    'uicaps Pages',                                            # a-z, 0-9 and - alone
    'uicaps pages;rm',
    'uicaps pages ../x',
    'uicaps catalogue=0',
    'uicaps péges',
    'uicaps pages\tart',
    'uicaps pages  art',                                       # one space between words
    'uicaps pages ',
    'uicaps ',
    'uicaps ' + 'a' * 17,                                      # a word of 16 bytes at most
    'uicaps ' + ' '.join(f'w{i}' for i in range(41)),          # 40 words at most
    'uicaps ' + ' '.join(['abcdefghijklmno'] * 20),            # the line 320 bytes at most
])
def test_uicaps_refuses_a_hostile_line_and_keeps_nothing_of_it(pkgd, tmp_path, line):
    p = pkgd()
    assert p.say('uicaps art', line) == ['ok', 'err argument']
    assert caps_file(tmp_path) == CAPS[:-1] + ' art\n'
    assert p.say('start navi') == ['ok']
    assert until(lambda: (tmp_path/'navi.started').exists())
    assert (tmp_path/'navi.started').read_text() == repr(CAPS[:-1] + ' art\n') + '\n', 'the words kept are the good line'
    assert p.say('stop navi') == ['ok']


def test_the_longest_uicaps_is_taken(pkgd, tmp_path):
    """the limits' edges: 18 words of 16 bytes (a line of 312 bytes; 19 would be 329), and 40 short words"""
    p = pkgd()
    words = [f'{i:02d}' + 'x' * 14 for i in range(18)]
    assert p.say('uicaps ' + ' '.join(words)) == ['ok']
    assert caps_file(tmp_path) == CAPS[:-1] + ' ' + ' '.join(words) + '\n'
    assert p.say('uicaps ' + ' '.join(f'w{i}' for i in range(40))) == ['ok']


def test_uicaps_and_watch_are_root_s_alone(pkgd, tmp_path):
    card(tmp_path)
    (tmp_path/'mnt/data/vamp/apps').write_text('radio 10000 playback,network-hold\n')
    p = pkgd(uid=10000)
    assert p.say('uicaps pages', 'watch', 'status radio') == ['err permission', 'err permission', 'status radio stopped']
    log = p.stop()
    assert 'refused uid 10000 (app-radio): uicaps pages' in log and 'refused uid 10000 (app-radio): watch' in log
    assert not (tmp_path/'tmp/q2-addon.caps').exists()


# ---- watch (docs/platform/packages.md#watch) ----

class Watcher:
    """a connection that sent watch, read line by line with a deadline"""
    def __init__(self, root):
        self.s = socket.socket(socket.AF_UNIX)
        self.s.connect(str(root/'run/vamp/pkg.sock'))
        self.s.settimeout(10)
        self.f = self.s.makefile('rw')
        for line, want in (('Q2PKG/1', 'Q2PKG/1 ok'), ('watch', 'ok')):
            self.f.write(line + '\n')
            self.f.flush()
            assert self.f.readline() == want + '\n'

    def lines(self, n):
        return [self.f.readline().rstrip('\n') for _ in range(n)]


def test_watch_tells_starts_stops_and_the_front(pkgd, tmp_path):
    p = pkgd()
    card_game(tmp_path)
    w = Watcher(tmp_path)
    assert p.say('start navi') == ['ok']
    assert w.lines(1) == ['status navi running']
    assert p.say('front navi') == ['ok']
    assert w.lines(1) == ['front navi']
    assert p.say('stop navi') == ['ok']
    assert w.lines(2) == ['status navi stopped', 'front -']
    assert p.say('front fidget popup=modern') == ['ok']
    assert w.lines(2) == ['status fidget running', 'front fidget']
    assert p.say('front -') == ['ok']
    assert w.lines(2) == ['status fidget stopped', 'front -'], 'the game ended as it left the front'
    assert p.say('front nobody', 'status navi', 'start navi') == ['err app', 'status navi stopped', 'ok']
    assert w.lines(1) == ['status navi running'], 'a refused front and a status tell nothing'
    assert p.say('streaming stop') == ['ok 1']
    assert w.lines(1) == ['status navi stopped']


def runsv_pid(sv):
    for d in pathlib.Path('/proc').iterdir():
        try:
            if d.name.isdigit() and (d/'cmdline').read_bytes().split(b'\0')[:2] == [b'runsv', str(sv).encode()]:
                return int(d.name)
        except OSError:
            pass
    raise AssertionError(f'no runsv for {sv}')


def test_watch_tells_an_app_lost(pkgd, tmp_path):
    """an app's end that no command asked for: navi's loop ending itself, the game's runsv killed"""
    p = pkgd()
    card_game(tmp_path)
    w = Watcher(tmp_path)
    assert p.say('start navi') == ['ok'] and w.lines(1) == ['status navi running']
    assert until(lambda: (tmp_path/'tmp/q2-navi').exists())
    os.kill(pid_of(tmp_path/'tmp/q2-navi'), 15)
    assert w.lines(1) == ['status navi stopped']
    assert p.say('front fidget') == ['ok'] and w.lines(2) == ['status fidget running', 'front fidget']
    assert until(lambda: (tmp_path/'fidget.pid').exists())
    try:
        os.kill(runsv_pid(tmp_path/'run/vamp/sv/fidget'), 9)
        assert w.lines(2) == ['status fidget stopped', 'front -']
    finally:
        os.kill(pid_of(tmp_path/'fidget.pid'), 9)


def test_watch_tells_a_card_game_that_ends_itself(pkgd, tmp_path):
    """a game's own Quit (q2-fidget's menu): its program exits by itself, which q2ui hears as status stopped and
    front -, its cue to take the screen back with no polling; runsv, told to run it once, does not start it again"""
    p = pkgd()
    card_game(tmp_path, quits=True)
    w = Watcher(tmp_path)
    assert p.say('front fidget popup=modern') == ['ok'] and w.lines(2) == ['status fidget running', 'front fidget']
    told = threading.Thread(target=lambda: (tmp_path/'fidget.quit').write_text('quit\n'), daemon=True)  # opens once the game reads
    told.start()
    told.join(10)
    assert not told.is_alive(), 'the game never read its quit'
    assert w.lines(2) == ['status fidget stopped', 'front -']
    assert p.say('front', 'status fidget') == ['front -', 'status fidget stopped']
    # runsv's own record (BusyBox's svstatus_t: its 18th byte is what it wants, 'u' or 'd'): an up would start it again
    status = (tmp_path/'run/vamp/sv/fidget/supervise/status').read_bytes()
    assert len(status) == 20 and status[17:18] == b'd', f'runsv would start it again: {status!r}'


def test_watch_tells_each_watcher_and_no_one_else(pkgd, tmp_path):
    p = pkgd()
    a, b = Watcher(tmp_path), Watcher(tmp_path)
    s = socket.socket(socket.AF_UNIX)
    s.connect(str(tmp_path/'run/vamp/pkg.sock'))
    f = s.makefile('rw')
    for line in ('Q2PKG/1', 'start navi', 'status navi'):
        f.write(line + '\n')
        f.flush()
    assert [f.readline() for _ in range(3)] == ['Q2PKG/1 ok\n', 'ok\n', 'status navi running\n'], 'no event lines'
    assert a.lines(1) == b.lines(1) == ['status navi running']
    assert p.say('stop navi') == ['ok'] and a.lines(1) == b.lines(1) == ['status navi stopped']
    s.close()


# ---- q2playd's server play of a stopped app (docs/playd.md#server-songs) ----

@pytest.fixture
def playing(bins, shim, pkgd, tmp_path):
    """q2pkgd serving the card, and q2playd with navi's two server rows; navi not running"""
    p = pkgd()
    for d in ('dev',):
        (tmp_path/d).mkdir(exist_ok=True)
    (tmp_path/'dev/shanling_dac').write_text('')
    (tmp_path/'mnt/data/config.ini').write_text(playd.CONFIG)
    conformance.accounts(tmp_path)
    import sqlite3
    db = sqlite3.connect(tmp_path/'mnt/data/database.db')
    db.execute('create table songtable(id integer primary key, fileurl, name, songer, album, track)')
    db.executemany('insert into songtable values (?, ?, ?, ?, ?, 0)', playd.SONGS)
    db.commit()
    db.close()
    playd.catalogue(tmp_path, listening=False)
    env = dict(os.environ, LD_PRELOAD=str(shim), Q2_IOCTL_LOG=str(tmp_path/'dac.log'))
    q = subprocess.Popen([str(bins['playd']), '--root', str(tmp_path)], stderr=open(tmp_path/'playd.log', 'wb'), env=env)
    yield p, playd.Player(tmp_path)
    q.terminate()
    q.wait(5)


shim = playd.shim


def test_a_server_play_starts_the_stopped_app_and_plays_its_answer(playing, tmp_path):
    p, pl = playing
    playd.play_list(tmp_path, [1, playd.SERVER + 1], 1)
    assert until(lambda: (tmp_path/'navi.started').exists()), 'q2playd asked q2pkgd, which started navi'
    pl.pump(4.0)
    assert pl.songs() == [('set-songurl', '/mnt/mmc/.navi/cache/s1.flac')], "the started app's m3u plays"
    assert (tmp_path/'tmp/q2-navi.catplay').read_text().splitlines()[0] == '1 1'
    assert p.say('status navi') == ['status navi running']


if __name__ == '__main__':
    sys.exit(pytest.main([__file__, '-q', '-p', 'no:cacheprovider']))
