#!/usr/bin/env python3
"""Each VampOS service writes each of its log lines whole, in one write(2). The services' lines share one log, and a
line written in pieces can have another service's line land inside it: on the device a bluetoothd line took q2btd's
`q2btd: ` and left `agent registered` on a line of its own. Each service, built for this machine as its own suite
builds it, runs a moment under test/loglines_shim.c, which writes a foreign line after any write(2) to stderr that
does not end in a newline; every line it logged must then start with its own `NAME: `. Run it as
python3 test/loglines.py (pytest). Each suite's *_SOURCE variable (Q2BTD_SOURCE and the rest) builds another copy,
to show a broken one fails here."""
import os
import pathlib
import shutil
import signal
import socket
import subprocess
import sys
import time

import pytest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT/'test')), sys.path.insert(0, str(ROOT/'tools'))
import btd  # noqa: E402
import carrd  # noqa: E402
import conformance  # noqa: E402
import dacloop  # noqa: E402
import dlnad  # noqa: E402
import gate  # noqa: E402
import libd  # noqa: E402
import netd  # noqa: E402
import pkgd  # noqa: E402
import playd  # noqa: E402
import q2tuner  # noqa: E402
import sendd  # noqa: E402
import sysd  # noqa: E402

FOREIGN = 'OTHER: x'  # the shim's line


def root_tree(root):
    """a stand-in root as the suites make theirs: the service folders, a package user of this uid"""
    for d in ('run/vamp', 'mnt/data', 'mnt/mmc', 'tmp'):
        (root/d).mkdir(parents=True, exist_ok=True)
    conformance.accounts(root)


def taken_port(kind):
    """a port bound here for the test's length, so a service asked to bind it says it cannot"""
    s = socket.socket(socket.AF_INET, kind)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 0)
    s.bind(('0.0.0.0', 0))
    if kind == socket.SOCK_STREAM:
        s.listen()
    return s


def runs_btd(b, root, held):
    """on a bus of the test's own (test/btd.py's), with no BlueZ on it"""
    (root/'bus.conf').write_text(btd.BUS_CONFIG.format(path=root/'bus'))
    bus = subprocess.Popen(['dbus-daemon', '--nofork', '--config-file', str(root/'bus.conf')], stderr=subprocess.DEVNULL)
    held.append(bus)
    end = time.monotonic() + 5
    while not (root/'bus').exists() and time.monotonic() < end:
        time.sleep(0.05)
    return [([str(b), '--root', str(root)], {'DBUS_SYSTEM_BUS_ADDRESS': f'unix:path={root/"bus"}'})]


def runs_dacloop(b, root, held):
    """between alsa-lib's null PCMs: a session at 48 kHz"""
    (root/'.asoundrc').write_text('pcm.cap { type null }\npcm.play { type null }\n')
    return [([str(b), '--capture', 'cap', '--playback', 'play', '--rate', '48000'], {'HOME': str(root)})]


def runs_dlnad(b, root, held):
    """its HTTP port taken, then its SSDP port"""
    (root/'mnt/data/config.ini').write_text(dlnad.CONFIG_ON)
    http, ssdp = taken_port(socket.SOCK_STREAM), taken_port(socket.SOCK_DGRAM)
    held += [http, ssdp]
    free = taken_port(socket.SOCK_DGRAM)
    port = free.getsockname()[1]
    free.close()
    run = lambda h, s: ([str(b), '--root', str(root), '--port', str(h), '--ssdp-port', str(s)], {})  # noqa: E731
    return [run(http.getsockname()[1], port), run(port, ssdp.getsockname()[1])]


def runs_gate(b, root, held):
    """serving its pipe, then a folder where the pipe goes"""
    first = ([str(b), '--root', str(root)], {})
    other = root/'other'
    root_tree(other)
    (other/'run/vamp/ui.ctl').mkdir()
    return [first, ([str(b), '--root', str(other)], {})]


def runs_libd(b, root, held):
    """a scan of an empty card, twice"""
    return [([str(b), '--root', str(root), '--once'], {})] * 2


def runs_netd(b, root, held):
    """with stand-in commands that do nothing, then a root too long for its socket's name"""
    rest = [*(a for w in ('--wpa', '--dhcp', '--up', '--down', '--ntp') for a in (w, 'true')), '--idle', '1']
    return [([str(b), '--root', str(root), *rest], {}), ([str(b), '--root', str(root/('x' * 120)), *rest], {})]


def runs_pkgd(b, root, held):
    (root/'release').mkdir()
    (root/'release/release.txt').write_text('not a release\n')
    return [([str(b), 'serve', '--root', str(root)], {}),  # its service's logf_
            ([str(b), 'stage', str(root/'release'), '--rootfs', str(root), '--card', str(root/'mnt/mmc')], {})]  # fail()


def runs_root(b, root, held):
    return [([str(b), '--root', str(root)], {})]


def runs_twice(b, root, held):
    """a service that says one thing at its start here"""
    return runs_root(b, root, held) * 2


def runs_tuner(b, root, held):
    """a file where its socket's folder goes, twice: it says it cannot listen"""
    (root/'run/vamp').rmdir()
    (root/'run/vamp').write_text('')
    return [([str(b), '--root', str(root)], {})] * 2


def compile_pkgd(out):
    return pkgd.compile_q2pkgd(out/'q2pkgd')


# name: (its build, as its suite does it; its runs)
SERVICES = {
    'q2btd': (btd.compile_q2btd, runs_btd),
    'q2carrd': (carrd.compile_q2carrd, runs_root),
    'q2dacloop': (dacloop.compile_q2dacloop, runs_dacloop),
    'q2dlnad': (dlnad.compile_q2dlnad, runs_dlnad),
    'q2gate': (gate.compile_q2gate, runs_gate),
    'q2libd': (libd.compile_q2libd, runs_libd),
    'q2netd': (netd.compile_q2netd, runs_netd),
    'q2pkgd': (compile_pkgd, runs_pkgd),
    'q2playd': (playd.build, runs_twice),
    'q2sendd': (sendd.compile_q2sendd, runs_root),
    'q2sysd': (sysd.compile_q2sysd, runs_root),
    'q2tuner': (q2tuner.compile_q2tuner, runs_tuner),
}


@pytest.fixture(scope='session')
def shim(tmp_path_factory):
    out = tmp_path_factory.mktemp('shim')/'loglines_shim.so'
    subprocess.run(['cc', '-shared', '-fPIC', '-O2', '-Wall', '-Wextra', '-Werror', '-o', str(out), str(ROOT/'test/loglines_shim.c')], check=True)
    return out


def logged(argv, env, shim, secs=1.5):
    """what argv wrote to stderr under the shim in secs (or until it ended), ended with SIGTERM"""
    p = subprocess.Popen(argv, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
                         env={**os.environ, **env, 'LD_PRELOAD': str(shim)}, start_new_session=True)
    try:
        p.wait(secs)
    except subprocess.TimeoutExpired:
        p.send_signal(signal.SIGTERM)
    try:
        return p.communicate(timeout=10)[1].decode(errors='replace')  # the relay's end too: the last writer gone
    except subprocess.TimeoutExpired:
        os.killpg(p.pid, signal.SIGKILL)
        return p.communicate()[1].decode(errors='replace') + '\n(still running after SIGTERM: killed)'


def test_shim_splits_a_line_in_pieces(shim, tmp_path):
    """the shim itself: three write(2)s for one line get the foreign line inside it, one write(2) does not"""
    pieces = logged([sys.executable, '-c', 'import os; [os.write(2, s) for s in (b"t: a", b"b", b"\\n")]'], {}, shim)
    assert pieces.splitlines() == ['t: a' + FOREIGN, 'b' + FOREIGN, ''], pieces
    whole = logged([sys.executable, '-c', 'import os; os.write(2, b"t: ab\\n")'], {}, shim)
    assert whole.splitlines() == ['t: ab'], whole


@pytest.mark.parametrize('name', sorted(SERVICES))
def test_each_line_whole(name, shim, tmp_path):
    build, runs = SERVICES[name]
    if name == 'q2btd' and (not shutil.which('dbus-daemon') or subprocess.run(['pkg-config', '--exists', 'dbus-1']).returncode):
        pytest.skip('no dbus-daemon or libdbus-1 headers')
    if name == 'q2dacloop' and not dacloop.LIBASOUND:
        pytest.skip('no libasound.so.2 on this machine')
    (tmp_path/'build').mkdir()
    binary = build(tmp_path/'build')
    root = tmp_path/'root'
    root_tree(root)
    held: list = []
    try:
        lines = [line for argv, env in runs(binary, root, held) for line in logged(argv, env, shim).splitlines()]
    finally:
        for h in held:
            if isinstance(h, socket.socket):
                h.close()
            else:
                h.terminate(), h.wait(5)
    shown = '\n'.join(lines)
    assert len(lines) >= 2, f'{name} logged too little to show its lines whole:\n{shown}'
    assert all(line.startswith(f'{name}: ') and FOREIGN not in line for line in lines), \
        f'{name} wrote a line in pieces, another line between them:\n{shown}'


if __name__ == '__main__':
    sys.exit(pytest.main([__file__, '-q', '-p', 'no:cacheprovider', *sys.argv[1:]]))
