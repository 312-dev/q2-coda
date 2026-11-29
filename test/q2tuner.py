#!/usr/bin/env python3
"""q2tuner (tuner/q2tuner.c, docs/tuner.md) built for this machine and run against stand-ins: a q2radiofetch that
writes a list it is given, a decoder that plays a tone or dies at once (the `q2player --decode URL` the daemon runs for
a station's stream), and a Q2PLAY/1 that hands over the player for `source pcm` and reads the PCM FIFO at the player's
pace. It replays docs/platform/radio.md's Transcript (the two stand-in stations, ZIP 12345) line for line, then holds
the rest of the contract: a dead stream started again after 1, 2, 4 and 8 s and then every 15 s (seconds of 100 ms
here, --second-ms); seek round the band's ends past stations with no stream; the dial's place in
/mnt/mmc/Radio/.local as today's Vamp keeps it; `focus lost` ending the receiver; `err tune` and `err zip`; the
fetch's why; the title as iHeart's pairs; the permission; and the WAV the player is given. Run it as
python3 test/q2tuner.py (pytest). Q2TUNER_SOURCE builds another copy of q2tuner.c, to show a broken one fails here."""
import os
import pathlib
import re
import socket
import stat
import struct
import subprocess
import sys
import threading
import time

import pytest

ROOT = pathlib.Path(__file__).resolve().parents[1]
import conformance  # noqa: E402  test/'s, beside this file (pytest's rootdir and a script's own folder)
SOURCE = pathlib.Path(os.environ.get('Q2TUNER_SOURCE') or ROOT/'tuner/q2tuner.c')

# The contract's stand-ins: 99.9 WXYZ (Example 99, Springfield, a stream) and 101.1 WABC (no stream); an AM row the
# dial leaves out
LIST = ('#Q2RADIO 2 1700000000 39.8000 -89.6000 complete ZIP 12345\n'
        'WXYZ\tFM\t99.9\t12.0\t55\tExample 99\tSpringfield\tiheart=http://wxyz.invalid/live\ttunein=http://other.invalid/\n'
        'WABC\tFM\t101.1\t30.0\t41\t\tSpringfield\n'
        'WQRS\tAM\t1000\t5.0\t60\tTalk\tSpringfield\ttunein=http://wqrs.invalid/\n')

FETCH = '''#!/usr/bin/env python3
import os, pathlib, sys, time
here = pathlib.Path(__file__).parent
with open(here/'fetch.log', 'a') as f: f.write(' '.join(sys.argv[1:]) + '\\n')
mode = (here/'fetch.mode').read_text().strip() if (here/'fetch.mode').exists() else 'ok'
out = sys.argv[sys.argv.index('--out') + 1]
if mode == 'location': sys.stderr.write('q2radiofetch: no location\\n'); sys.exit(1)
if mode == 'fail': sys.exit(1)
pathlib.Path(out + '.part').write_text((here/'fetch.list').read_text())
os.replace(out + '.part', out)
'''

# --decode URL: each start's time logged by a shell (a Python's own start takes too long, and varies, to time the
# retries by); "dead" ends at once, "tone" writes 2 s of a 1 kHz tone at once, its title a second on, then 0.1 s each
# 0.1 s
DECODER = '''#!/bin/sh
here=$(dirname "$0")
echo "$(date +%s.%N) $2" >> "$here/decoder.log"
[ "$(head -n 1 "$here/decoder.mode" 2>/dev/null)" = dead ] && exit 1
exec python3 "$here/decoder.py" "$@"
'''

TONE = '''import math, pathlib, struct, sys, time
here = pathlib.Path(__file__).parent
mode = (here/'decoder.mode').read_text().split('\\n', 1) if (here/'decoder.mode').exists() else ['tone', 'Ann - Alpha']
block = b''.join(struct.pack('<hh', v, v) for v in (int(12000 * math.sin(2 * math.pi * 1000 * i / 48000)) for i in range(4800)))
out = sys.stdout.buffer
out.write(block * 20); out.flush()
time.sleep(1)
sys.stderr.write('StreamTitle: ' + mode[1].strip() + '\\n'); sys.stderr.flush()
while True:
    out.write(block); out.flush(); time.sleep(0.1)
'''


@pytest.fixture(scope='session')
def binary(tmp_path_factory):
    return compile_q2tuner(tmp_path_factory.mktemp('tuner'))


def compile_q2tuner(out):
    """q2tuner from SOURCE into the folder out (test/loglines.py builds it here too)"""
    (out/'q2tuner.c').write_bytes(SOURCE.read_bytes())
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O2', '-I', str(ROOT/'patch'), '-I', str(conformance.PERM),
                    '-o', str(out/'q2tuner'), str(out/'q2tuner.c'), str(ROOT/'patch/fmrx.c'), str(ROOT/'patch/tuner_core.c'),
                    '-lm', '-lpthread'], check=True)
    return out/'q2tuner'


class Play:
    """Q2PLAY/1 as q2playd serves `source pcm`: each line kept, `ok` to each, and the FIFO read at 48 kHz's pace once
    a source has been taken. lost(why) sends `focus lost why=WHY`, as the Library's Play would."""
    def __init__(self, root):
        self.root, self.got, self.pcm, self.ended, self.refuse = root, [], bytearray(), threading.Event(), False
        os.mkfifo(root/'run/vamp/play.pcm')
        self.srv = socket.socket(socket.AF_UNIX)
        self.srv.bind(str(root/'run/vamp/play.sock'))
        self.srv.listen(4)
        self.conn = None
        threading.Thread(target=self.serve, daemon=True).start()

    def serve(self):
        while True:
            c, _ = self.srv.accept()
            self.conn = c
            try:
                for l in c.makefile('r'):
                    l = l.rstrip('\n')
                    self.got.append(l)
                    refused = self.refuse and l.startswith('source pcm')
                    c.sendall(b'Q2PLAY/1 ok\n' if l == 'Q2PLAY/1' else b'err source\n' if refused else b'ok\n')
                    if l.startswith('source pcm') and not refused:
                        threading.Thread(target=self.drain, daemon=True).start()
            except OSError:  # the tuner gone at a test's end
                pass

    def drain(self):
        with open(self.root/'run/vamp/play.pcm', 'rb', buffering=0) as f:
            t0 = time.monotonic()
            while True:
                b = f.read(19200)
                if not b:
                    break
                self.pcm += b
                ahead = len(self.pcm) / 192000 - (time.monotonic() - t0) - 0.2
                if ahead > 0:
                    time.sleep(ahead)
        self.ended.set()

    def lost(self, why):
        self.conn.sendall(f'focus lost why={why}\n'.encode())


class Net:
    """Q2NET/1's status, its state as given"""
    def __init__(self, root, state):
        self.srv = socket.socket(socket.AF_UNIX)
        self.srv.bind(str(root/'run/vamp/net.sock'))
        self.srv.listen(4)
        threading.Thread(target=self.serve, args=(state,), daemon=True).start()

    def serve(self, state):
        while True:
            c, _ = self.srv.accept()
            f = c.makefile('rw')
            for l in f:
                f.write('Q2NET/1 ok\n' if l.strip() == 'Q2NET/1' else f'status state={state} ssid=Home ip= smart=1 held=0\n')
                f.flush()
            c.close()


class Client:
    def __init__(self, root, hello=True):
        self.s = socket.socket(socket.AF_UNIX)
        self.s.connect(str(root/'run/vamp/radio.sock'))
        self.f = self.s.makefile('rw')
        if hello:
            assert self.ask('Q2RADIO/1') == 'Q2RADIO/1 ok'

    def send(self, line):
        self.f.write(line + '\n')
        self.f.flush()

    def line(self, wait=6):
        self.s.settimeout(wait)
        l = self.f.readline()
        assert l, 'the connection closed'
        return l.rstrip('\n')

    def ask(self, line):
        self.send(line)
        return self.line()

    def until(self, pattern, wait=6):
        """lines until one matches pattern: that one"""
        end = time.monotonic() + wait
        while True:
            l = self.line(max(0.1, end - time.monotonic()))
            if re.search(pattern, l):
                return l


def fields(line):
    return dict(w.split('=', 1) for w in line.split()[1:])


def make_root(root, freq=None, zip=None, listed=LIST, member=True):
    for d in ('run/vamp', 'mnt/mmc', 'etc', 'tmp'):
        (root/d).mkdir(parents=True, exist_ok=True)
    if freq is not None or zip is not None:
        (root/'mnt/mmc/Radio/.local').mkdir(parents=True)
    if freq is not None:
        (root/'mnt/mmc/Radio/.local/freq').write_text(freq)
    if zip is not None:
        (root/'mnt/mmc/Radio/.local/zip').write_text(zip)
    uid, gid = os.getuid(), os.getgid()
    (root/'etc/passwd').write_text(f'tester:x:{uid}:{gid}::/:/bin/sh\n')
    (root/'etc/group').write_text(f'playback:x:2000:{"tester" if member else ""}\n')
    (root/'fetch.list').write_text(listed)
    (root/'decoder.py').write_text(TONE)
    for name, text in (('fetch', FETCH), ('decoder', DECODER)):
        (root/name).write_text(text)
        (root/name).chmod(0o755)


class Run:
    def __init__(self, binary, root, second_ms=1000, pause=None):
        self.root = root
        self.play = Play(root)
        self.p = subprocess.Popen([str(binary), '--root', str(root), '--fetch', str(root/'fetch'), '--decoder', str(root/'decoder'),
                                   '--second-ms', str(second_ms)], stderr=open(root/'q2tuner.log', 'w'),
                                  **({'env': {**os.environ, **pause.env}, **pause.popen} if pause else {}))
        for _ in range(100):
            if (root/'run/vamp/radio.sock').exists():
                break
            time.sleep(0.05)

    def listed(self):
        """a client once the first list is in"""
        c = Client(self.root)
        for _ in range(100):
            if c.ask('stations') != 'err none':
                while c.line() != 'ok':
                    pass
                return c
            time.sleep(0.05)
        raise AssertionError('no list')

    def close(self):
        self.p.terminate()
        self.p.wait(5)


@pytest.fixture
def run(binary, tmp_path):
    runs = []

    def start(second_ms=1000, pause=None, **kw):
        make_root(tmp_path, **kw)
        runs.append(Run(binary, tmp_path, second_ms, pause))
        return runs[-1]
    yield start
    for r in runs:
        r.close()


def transcript():
    text = (ROOT/'docs/platform/radio.md').read_text()
    block = text.split('## Transcript', 1)[1].split('```text\n', 1)[1].split('```', 1)[0]
    return [(l[0], l[2:]) for l in block.splitlines() if l[:2] in ('> ', '< ')]


def test_the_contract_s_transcript(run):
    """docs/platform/radio.md's Transcript, replayed line for line: what a client sends, then the lines that come"""
    r = run(zip='12345')
    r.listed()
    c = Client(r.root, hello=False)
    for way, line in transcript():
        if way == '>':
            c.send(line)
        else:
            assert c.line(8) == line
    assert r.play.got[:2] == ['Q2PLAY/1', 'source pcm title=Radio'] and r.play.got[-1] == 'focus release', r.play.got
    assert (r.root/'mnt/mmc/Radio/.local/zip').read_text() == '54321'
    assert 'zip 54321' in (r.root/'fetch.log').read_text().splitlines()[-1].replace('--', '')


def test_a_dead_stream_is_tried_after_1_2_4_8_then_every_15_s(run):
    r = run(second_ms=100)
    (r.root/'decoder.mode').write_text('dead')
    c = r.listed()
    c.ask('watch')
    assert c.ask('tune 9990') == 'ok'
    c.until('state=error')
    time.sleep(5.2)
    starts = [float(l.split()[0]) for l in (r.root/'decoder.log').read_text().splitlines()]
    gaps = [round(b - a, 2) for a, b in zip(starts, starts[1:])]
    assert len(gaps) >= 6, gaps
    for got, want in zip(gaps, [0.1, 0.2, 0.4, 0.8, 1.5, 1.5]):
        assert want - 0.02 <= got <= want + 0.12, (gaps, 'the waits of 100 ms seconds')
    assert fields(c.ask('status'))['state'] == 'error', 'a stream that will not open, the needle on it'


def test_receiver_tells_a_player_not_given_from_a_dead_stream(run):
    """status receiver=0|1: error with receiver=0 is the player not given (no receiver), with receiver=1 a stream
    that will not open; idle is receiver=0"""
    r = run(second_ms=100)
    c = r.listed()
    assert fields(c.ask('status'))['receiver'] == '0'
    r.play.refuse = True
    assert c.ask('tune 9990') == 'ok'
    s = fields(c.ask('status'))
    assert (s['state'], s['receiver']) == ('error', '0'), s
    r.play.refuse = False
    (r.root/'decoder.mode').write_text('dead')
    c.ask('watch')
    assert c.ask('tune 9990') == 'ok'
    c.until('state=error')
    s = fields(c.ask('status'))
    assert (s['state'], s['receiver']) == ('error', '1'), s


def test_seek_goes_round_the_band_past_stations_with_no_stream(run):
    rows = ''.join(f'{call}\tFM\t{mhz}\t10.0\t60\t{call}\tTown{url}\n' for call, mhz, url in (
        ('WAAA', '88.1', '\tx=http://a.invalid/'), ('WBBB', '95.5', ''), ('WCCC', '101.1', '\tx=http://c.invalid/'),
        ('WDDD', '107.9', '')))
    r = run(listed='#Q2RADIO 2 1 0 0 complete x\n' + rows)
    c = r.listed()
    assert c.ask('tune 10110') == 'ok'
    assert c.ask('seek up') == 'tuned freq=8810', 'round the top, past 107.9 with no stream'
    assert c.ask('seek up') == 'tuned freq=10110', 'past 95.5'
    assert c.ask('seek down') == 'tuned freq=8810'
    assert c.ask('seek down') == 'tuned freq=10110', 'round the bottom'
    assert fields(c.ask('status'))['freq'] == '10110'


def test_seek_with_no_stream_anywhere(run):
    r = run(listed='#Q2RADIO 2 1 0 0 complete x\nWBBB\tFM\t95.5\t10.0\t60\tB\tTown\n')
    c = r.listed()
    assert c.ask('seek up') == 'err none'


def test_the_dial_s_place_is_today_s_vamp_s_files(run):
    r = run(freq='9990', zip='12345')
    c = r.listed()
    s = fields(c.ask('status'))
    assert (s['freq'], s['zip'], s['state']) == ('9990', '12345', 'idle'), 'the saved place, read at the start'
    assert (r.root/'fetch.log').read_text().split('\n')[0].endswith('--zip 12345')
    assert c.ask('tune 10110') == 'ok'
    time.sleep(0.6)
    assert (r.root/'mnt/mmc/Radio/.local/freq').read_bytes() == b'10110', 'decimal 10 kHz, no line end'
    assert c.ask('place zip 54321') == 'ok'
    assert (r.root/'mnt/mmc/Radio/.local/zip').read_bytes() == b'54321'
    assert c.ask('place here') == 'ok'
    assert not (r.root/'mnt/mmc/Radio/.local/zip').exists()
    time.sleep(0.3)
    assert '--zip' not in (r.root/'fetch.log').read_text().splitlines()[-1]
    assert fields(c.ask('status'))['zip'] == ''


def test_no_saved_place_starts_at_93_1_and_makes_the_folder(run):
    r = run()
    c = r.listed()
    assert fields(c.ask('status'))['freq'] == '9310'
    assert c.ask('tune 9310') == 'ok'
    time.sleep(0.6)
    assert (r.root/'mnt/mmc/Radio/.local/freq').read_text() == '9310'


def test_focus_lost_ends_the_receiver(run):
    r = run()
    c = r.listed()
    c.ask('watch')
    assert c.ask('tune 9990') == 'ok'
    c.until('state=playing')
    r.play.lost('taken')
    s = fields(c.until('state=idle'))
    assert s['freq'] == '9990'
    assert r.play.ended.wait(3), 'the FIFO let go'
    assert 'focus release' not in r.play.got, 'the player was taken, not given back'
    assert fields(c.ask('status'))['state'] == 'idle'


def test_pause_and_resume_go_to_the_player(run):
    r = run()
    c = r.listed()
    c.ask('tune 9990')
    assert c.ask('pause') == 'ok'
    assert fields(c.ask('status'))['state'] == 'paused'
    assert c.ask('resume') == 'ok'
    time.sleep(0.2)
    assert r.play.got[-2:] == ['pause', 'resume']


@pytest.mark.parametrize('f', ['8789', '10791', '99.9', 'abc', '', '9990x'])
def test_err_tune(run, f):
    r = run()
    c = r.listed()
    assert c.ask(f'tune {f}') == 'err tune'
    assert fields(c.ask('status'))['state'] == 'idle', 'nothing started'


def test_the_band_s_ends_tune(run):
    r = run()
    c = r.listed()
    assert c.ask('tune 8790') == 'ok' and c.ask('tune 10790') == 'ok'


@pytest.mark.parametrize('z', ['1234', '123456', '12a45', ''])
def test_err_zip(run, z):
    r = run(zip='12345')
    c = r.listed()
    assert c.ask(f'place zip {z}') == 'err zip'
    assert (r.root/'mnt/mmc/Radio/.local/zip').read_text() == '12345'
    assert len((r.root/'fetch.log').read_text().splitlines()) == 1, 'no fetch'


@pytest.mark.parametrize('mode, net, why', [('location', 'connected', 'place'), ('fail', 'off', 'offline'),
                                            ('ok', 'connected', 'empty')])
def test_a_failed_fetch_says_why(run, mode, net, why):
    r = run(listed='#Q2RADIO 2 1 0 0 complete x\nWQRS\tAM\t1000\t5.0\t60\tTalk\tTown\n')
    Net(r.root, net)
    c = Client(r.root)
    c.ask('watch')
    (r.root/'fetch.mode').write_text(mode)
    c.send('refresh')
    assert c.line() == 'ok'
    assert c.until('^list state=(ready|failed)') == f'list state=failed stations=0 why={why}'


def test_the_title_from_iheart_s_pairs(run):
    r = run()
    (r.root/'decoder.mode').write_text('tone\ntitle="SONG OF THE DAY",artist="THE BAND",url="x"')
    c = r.listed()
    c.ask('watch')
    c.ask('tune 9990')
    assert fields(c.until('title=[^ ]'))['title'] == 'The%20Band%20-%20Song%20of%20the%20Day'


def test_the_player_gets_a_48_khz_stereo_wav_of_hiss_between_stations(run):
    r = run()
    c = r.listed()
    assert c.ask('tune 10050') == 'ok'
    time.sleep(1.5)
    head, body = bytes(r.play.pcm[:44]), bytes(r.play.pcm[44:])
    assert head[:4] == b'RIFF' and head[8:16] == b'WAVEfmt ' and head[36:40] == b'data'
    assert struct.unpack('<HHIIHH', head[20:36]) == (1, 2, 48000, 192000, 4, 16)
    samples = struct.unpack(f'<{len(body) // 2}h', body[:len(body) // 2 * 2])
    assert len(samples) > 48000 and max(abs(s) for s in samples[-48000:]) > 300, 'hiss, not silence'


def test_a_caller_without_playback_is_refused(run):
    r = run(member=False)
    c = Client(r.root, hello=False)
    assert c.ask('Q2RADIO/1') == 'err permission'


def test_the_socket_is_mode_0660(run):
    r = run()
    if not conformance.socket_mode_kept(r.root/'run/vamp'):
        pytest.skip(conformance.MODE_NOT_KEPT)
    assert stat.S_IMODE(os.stat(r.root/'run/vamp/radio.sock').st_mode) == 0o660


def test_the_socket_is_never_open_to_all_between_its_bind_and_its_chmod(run):
    """perm/q2perm.h q2perm_bind: q2tuner started under umask 0 and held after its bind (Q2PERM_BIND_PAUSE), its
    radio.sock.new already owner-only there, then radio.sock 0660"""
    pause = conformance.BindPause()
    r = run(pause=pause)
    (where, mode), = pause.seen()
    assert where == str(r.root/'run/vamp/radio.sock.new')
    if not conformance.socket_mode_kept(r.root/'run/vamp'):
        pytest.skip(conformance.MODE_NOT_KEPT)
    assert mode & 0o077 == 0, f'{where} was {oct(mode)} between its bind and its chmod'
    assert stat.S_IMODE(os.stat(r.root/'run/vamp/radio.sock').st_mode) == 0o660


if __name__ == '__main__':
    sys.exit(pytest.main([__file__, '-q', '-p', 'no:cacheprovider']))
