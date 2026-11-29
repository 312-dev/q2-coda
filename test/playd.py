#!/usr/bin/env python3
"""q2playd (playd/q2playd.c, docs/playd.md) built for this machine, with a stand-in for q2player on its socket:
what it sends the player for each command from q2ui's FIFO and list file and from Q2PLAY/1, how it moves on when a
song ends, is cut or fails, what it writes for q2ui in /tmp/coda-rc.now, and what Q2PLAY/1's watchers are told.
The player's side, the real q2player against q2playd, is test/os_image.py's boot. Run it as python3 test/playd.py
(pytest). Q2PLAYD_SOURCE builds another copy of q2playd.c, to show a broken one fails here."""
import ctypes as C
import os
import urllib.parse
import pathlib
import re
import socket
import stat
import sqlite3
import struct
import subprocess
import sys
import time

import pytest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import conformance  # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parents[1]
SOURCE = pathlib.Path(os.environ.get('Q2PLAYD_SOURCE') or ROOT/'playd/q2playd.c')
SONGS = [(1, '/mnt/mmc/Music/a.flac', 'Alpha', 'Ann', 'First'), (2, '/mnt/mmc/Music/b.mp3', 'Beta', 'Bob', 'First'),
         (3, '/mnt/mmc/Music/c}d.flac', 'Gamma', 'Cy', 'Second'), (5, '/mnt/mmc/Music/e.dsf', 'Epsilon', 'Eve', 'Third'),
         (6, '/mnt/mmc/Music/f.flac', 'Cut state=2 id=9 50%\nsecond line', 'A "B" C', 'x=y')]


@pytest.fixture(scope='session')
def binary(tmp_path_factory):
    return build(tmp_path_factory.mktemp('playd'))


def build(out):
    """q2playd from SOURCE into the folder out (test/dlnad.py and test/loglines.py build it this way too)"""
    inc = sorted(pathlib.Path(os.environ.get('Q2_THIRDPARTY_CACHE', pathlib.Path.home()/'.cache/q2-thirdparty')).glob('out/sqlite-*/usr/include'))
    lib = next(pathlib.Path('/usr/lib').glob('*-linux-gnu/libsqlite3.so.0'))
    src = out/'q2playd.c'
    src.write_bytes(SOURCE.read_bytes())
    peq = [str(ROOT/'patch'/f) for f in ('peq.c', 'hash.c', 'peq_level.c')]  # the EQ state, as playd/Makefile links it
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O2', '-I', str(conformance.PERM), '-I', str(ROOT/'patch'), '-I', str(ROOT/'ini'),
                    *(['-isystem', str(inc[-1])] if inc else []), '-o', str(out/'q2playd'), str(src),
                    '-DPEQ_HOST', '-DPEQ_ROOT=""', *peq, str(lib), '-lm'], check=True)
    return out/'q2playd'


SHIM = r"""
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
/* the DAC's volume ioctl recorded (Q2_IOCTL_LOG), its power and headset mode (Q2_DAC_LOG), every other passed on */
int ioctl(int fd, unsigned long req, ...) {
    va_list ap;
    va_start(ap, req);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    if (req == 0xc0044d00ul) {
        FILE *f = fopen(getenv("Q2_IOCTL_LOG"), "a");
        if (f) fprintf(f, "%d\n", *(int *)arg), fclose(f);
        return 0;
    }
    if (req == 0xc0044d1aul || req == 0xc0044d1cul) { /* the DAC's power and headset mode, in Q2_DAC_LOG */
        FILE *f = fopen(getenv("Q2_DAC_LOG"), "a");
        if (f) fprintf(f, "%lx %d\n", req & 0xff, *(int *)arg), fclose(f);
        return 0;
    }
    int (*real)(int, unsigned long, ...) = (int (*)(int, unsigned long, ...))dlsym(RTLD_NEXT, "ioctl");
    return real(fd, req, arg);
}
"""


@pytest.fixture(scope='session')
def shim(tmp_path_factory):
    out = tmp_path_factory.mktemp('shim')
    (out/'shim.c').write_text(SHIM)
    subprocess.run(['cc', '-shared', '-fPIC', '-o', str(out/'shim.so'), str(out/'shim.c'), '-ldl'], check=True)
    return out/'shim.so'


CONFIG = '[SYSSET]\nLANGUAGE=2\n[PLAYSET]\nVOLUME=37\nMAXVOLUME=80\nGAPLESS=1\n[Q2POD]\nTHEME=0\n'
# the player's words for stock's settings it is handed (docs/playd.md#the-players-and-the-dacs-settings)
SETTING_WORDS = ('mcl-gain', 'mcl-filter', 'mcl-dsdmode', 'mcl-replaygain', 'mcl-balance')


class Player:
    """q2player's side of /tmp/sock_play: what it was sent, and what it says."""
    def __init__(self, root):
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        end = time.monotonic() + 5
        while True:
            try:
                self.s.connect(str(root/'tmp/sock_play'))
                break
            except OSError:
                if time.monotonic() > end:
                    raise
                time.sleep(0.02)
        self.s.settimeout(0.05)
        self.got, self.buf, self.sets = [], b'', []
        self.info = '0|0|0|0|FLAC|16'
        self.root, self.eq_seen = root, []  # the EQ state on disk as each mcl-seteq came, which q2player reads then

    def pump(self, seconds=0.3):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            try:
                data = self.s.recv(4096)
            except socket.timeout:
                continue
            if not data:
                break
            self.buf += data
            for m in re.finditer(rb'\{([^\\}]*)\\([^}]*)\}', self.buf):
                name, arg = m.group(1).decode(), m.group(2).decode()
                if name == 'player-status':
                    self.say('player-status', 'playing')
                elif name == 'media-info':
                    self.say('media-info', self.info)
                elif name in SETTING_WORDS:  # kept apart: every connect sends them, ahead of what a test asks
                    self.sets.append((name, arg))
                else:
                    self.got.append((name, arg))
                    if name == 'mcl-seteq':  # player/dsp.c dsp_eq_changed: q2player loads the state on disk now
                        p = self.root/'mnt/data/peq-active'
                        self.eq_seen.append(p.read_bytes() if p.exists() else None)
            self.buf = self.buf[self.buf.rfind(b'}') + 1:]

    def say(self, name, arg):
        self.s.sendall(('{%s\\%s}' % (name, arg)).encode())

    def songs(self):
        return [(n, a.split('|')[0]) for n, a in self.got if n in ('set-songurl', 'set-nexturl')]

    def names(self):
        return [n for n, _ in self.got]


@pytest.fixture
def config():
    return CONFIG


@pytest.fixture
def prepare():
    """files a test needs before q2playd starts: a function of the root, or None"""
    return None


@pytest.fixture
def pause(request):
    """a conformance.BindPause to start q2playd with when a test asks (parametrize('pause', [True], indirect=True))"""
    return conformance.BindPause() if getattr(request, 'param', False) else None


@pytest.fixture
def run(binary, shim, tmp_path, config, prepare, pause):
    for d in ('tmp', 'run', 'mnt/data', 'dev'):
        (tmp_path/d).mkdir(parents=True)
    (tmp_path/'dev/shanling_dac').write_text('')
    (tmp_path/'mnt/data/config.ini').write_text(config)
    conformance.accounts(tmp_path)
    db = sqlite3.connect(tmp_path/'mnt/data/database.db')
    db.execute('create table songtable(id integer primary key, fileurl, name, songer, album, track)')
    db.executemany('insert into songtable values (?, ?, ?, ?, ?, 0)', SONGS)
    db.commit()
    db.close()
    if prepare:
        prepare(tmp_path)
    env = dict(os.environ, LD_PRELOAD=str(shim), Q2_IOCTL_LOG=str(tmp_path/'dac.log'), Q2_DAC_LOG=str(tmp_path/'dacpower.log'))
    p = subprocess.Popen([str(binary), '--root', str(tmp_path)], stderr=subprocess.PIPE, env={**env, **pause.env} if pause else env,
                         **(pause.popen if pause else {}))
    player = Player(tmp_path)
    player.proc = p  # for a test that ends q2playd itself
    wait_for(tmp_path/'tmp/coda-rc.cmdq', 5)  # made after the player's socket, which Player waited for
    yield tmp_path, player
    p.terminate()
    assert p.wait(5) == 0, 'q2playd ends on SIGTERM'


def fifo(root, *lines):
    fd = os.open(root/'tmp/coda-rc.cmdq', os.O_WRONLY | os.O_NONBLOCK)
    for i, line in enumerate(lines):
        os.write(fd, f'{i + 1} {line}\n'.encode())
    os.close(fd)


def play_list(root, ids, at, shuffle=0):
    (root/'tmp/coda-rc.list').write_text(''.join(f'{i}\n' for i in ids))
    fifo(root, f'play {at} {shuffle} {len(ids)}')


def now(root, wait=1.0):
    time.sleep(wait)
    text = (root/'tmp/coda-rc.now').read_text()
    return dict(line.split('=', 1) for line in text.splitlines())


def acks(root):
    p = root/'tmp/coda-rc.ack'
    return [tuple(map(int, l.split())) for l in p.read_text().splitlines()] if p.exists() else []


def test_each_fifo_command_is_answered_in_the_ack_file_as_demo_s_shim_answers(run):
    """coda_rc_shim.c cr_ack: "<seq> <code>" for a command and the three before it, newest first; 0 done, 1 not done.
    coda-rc and q2-iap wait for their seq there (coda_rc.c ack_poll)"""
    root, pl = run
    (root/'tmp/coda-rc.list').write_text('1\n2\n')
    fd = os.open(root/'tmp/coda-rc.cmdq', os.O_WRONLY | os.O_NONBLOCK)
    os.write(fd, b'1342177281 play 0 0 2\n')  # q2-iap's numbers start at 0x51000000
    os.close(fd)
    pl.pump()
    assert wait_for_value(lambda: acks(root), [(1342177281, 0)]), acks(root)
    fd = os.open(root/'tmp/coda-rc.cmdq', os.O_WRONLY | os.O_NONBLOCK)
    os.write(fd, b'70 bogus\n71 pause\n72 resume\n73 next\n')
    os.close(fd)
    assert wait_for_value(lambda: acks(root), [(73, 0), (72, 0), (71, 0), (70, 1)]), acks(root)


def wait_for_value(get, want, s=5):
    end = time.monotonic() + s
    while time.monotonic() < end and get() != want:
        time.sleep(0.05)
    return get() == want


def test_a_play_from_q2ui_starts_its_song_with_demo_s_fields(run):
    root, pl = run
    play_list(root, [1, 2, 3], 1)
    pl.pump()
    assert pl.got[0] == ('set-songurl', '/mnt/mmc/Music/b.mp3|ss=0|512|20|1|17|90')
    n = now(root)
    assert (n['title'], n['artist'], n['album'], n['state'], n['id']) == ('Beta', 'Bob', 'First', '1', '2')


def test_the_cache_follows_the_file_kind_and_a_brace_is_escaped(run):
    root, pl = run
    play_list(root, [3, 5], 0)
    pl.pump()
    assert pl.got[0] == ('set-songurl', '/mnt/mmc/Music/c%0x7dd.flac|ss=0|1024|20|1|17|90')
    pl.say('player-status', 'exit')
    pl.pump()
    assert pl.got[1] == ('set-songurl', '/mnt/mmc/Music/e.dsf|ss=0|4096|50|1|17|90')


def test_a_song_s_end_plays_the_next_and_the_queue_s_end_stops(run):
    root, pl = run
    play_list(root, [1, 2], 0)
    pl.pump()
    pl.say('player-status', 'exit')
    pl.pump()
    pl.say('player-status', 'exit')
    pl.pump()
    assert pl.songs() == [('set-songurl', '/mnt/mmc/Music/a.flac'), ('set-songurl', '/mnt/mmc/Music/b.mp3')]
    assert pl.names()[-1] == 'mcl-orderstop' and now(root)['state'] == '0'


def test_a_song_that_fails_is_passed_over(run):
    root, pl = run
    play_list(root, [1, 2], 0)
    pl.pump()
    pl.say('player-status', 'error')
    pl.pump()
    assert pl.songs()[-1] == ('set-songurl', '/mnt/mmc/Music/b.mp3')


def test_an_id_not_in_the_library_is_passed_over(run):
    root, pl = run
    play_list(root, [99, 2], 0)
    pl.pump()
    assert pl.songs() == [('set-songurl', '/mnt/mmc/Music/b.mp3')]


def test_next_cuts_the_song_and_its_close_is_no_end(run):
    root, pl = run
    play_list(root, [1, 2, 3], 0)
    pl.pump()
    fifo(root, 'next')
    pl.pump()
    pl.say('player-nextstatus', 'exit')  # the cut song's close (docs/player.md#events)
    pl.pump()
    assert pl.songs() == [('set-songurl', '/mnt/mmc/Music/a.flac'), ('set-nexturl', '/mnt/mmc/Music/b.mp3')]
    assert now(root)['id'] == '2'


def test_toggle_pauses_and_plays(run):
    root, pl = run
    play_list(root, [1], 0)
    pl.pump()
    fifo(root, 'toggle')
    pl.pump()
    assert pl.names()[-1] == 'mcl-pause' and now(root)['state'] == '2'
    fifo(root, 'toggle')
    pl.pump()
    assert pl.names()[-1] == 'mcl-play' and now(root)['state'] == '1'


def test_previous_restarts_a_song_past_three_seconds_else_goes_back(run):
    root, pl = run
    play_list(root, [1, 2], 1)
    pl.info = '900000|44100|200|12|FLAC|16'
    pl.pump(1.5)  # a status poll: 12 s in
    fifo(root, 'previous')
    pl.pump()
    assert pl.got[-1] == ('mcl-seek', '0')
    fifo(root, 'previous')
    pl.pump()
    assert pl.songs()[-1] == ('set-nexturl', '/mnt/mmc/Music/a.flac')


def test_the_position_and_length_come_from_media_info(run):
    root, pl = run
    play_list(root, [1], 0)
    pl.info = '900000|44100|200|42|FLAC|16'
    pl.pump(1.5)
    n = now(root, 0.6)
    assert (n['pos'], n['len']) == ('42000', '200')


def cue_rows(root):
    """a CUE sheet's three tracks of one 10 s file as q2libd lists them (docs/libd.md#cue-sheets), and a whole file"""
    db = sqlite3.connect(root/'mnt/data/database.db')
    db.execute('alter table songtable add column time integer')
    db.execute('alter table songtable add column time_end integer')
    db.executemany('insert into songtable values (?, ?, ?, ?, ?, 0, ?, ?)',
                   [(50, '/mnt/mmc/live.flac', 'One', 'Cee', 'Live', 0, 4), (51, '/mnt/mmc/live.flac', 'Two', 'Cee', 'Live', 4, 7),
                    (52, '/mnt/mmc/live.flac', 'Three', 'Cee', 'Live', 7, 10), (53, '/mnt/mmc/whole.flac', 'Whole', 'Cee', 'Live', 0, 10)])
    db.commit()
    db.close()


@pytest.mark.parametrize('prepare', [cue_rows])
def test_a_cue_track_plays_its_span_of_the_file_and_cuts_to_the_next_at_its_end(run):
    """docs/playd.md#cue-tracks: ss= the track's start, its own place and length in Now Playing, a seek inside it,
    and set-nexturl at the next track's start as demo cuts it, nothing preloaded before a cut; the file's last track
    plays out, the next file preloaded as at any song's end"""
    root, pl = run
    play_list(root, [51, 52, 53], 0)
    pl.info = '900000|44100|10|5|FLAC|16'
    pl.pump(1.5)
    sent = [a for n, a in pl.got if n == 'set-songurl']
    assert sent and sent[-1].split('|')[:2] == ['/mnt/mmc/live.flac', 'ss=4'], sent
    n = now(root, 0.6)
    assert (n['title'], n['pos'], n['len']) == ('Two', '1000', '3'), n
    assert 'set-gapless' not in pl.names(), 'nothing preloaded 2 s before a cut inside the file'
    fifo(root, 'seek 2')
    pl.pump()
    assert ('mcl-seek', '6') in pl.got, "a place in the track is its file's place"
    pl.info = '900000|44100|10|7|FLAC|16'
    pl.pump(1.5)
    cut = [a for n, a in pl.got if n == 'set-nexturl']
    assert cut and cut[-1].split('|')[:2] == ['/mnt/mmc/live.flac', 'ss=7'], "cut at the next track's start"
    pl.info = '900000|44100|10|9|FLAC|16'
    pl.pump(1.5)
    n = now(root, 0.6)
    assert (n['title'], n['pos'], n['len']) == ('Three', '2000', '3'), n
    assert len([a for n, a in pl.got if n == 'set-nexturl']) == 1, "the file's last track is not cut: it plays out"
    gapless = [a for n, a in pl.got if n == 'set-gapless']
    assert gapless and gapless[-1].split('|')[0] == '/mnt/mmc/whole.flac', "the file's last track ends with it: the next file preloaded"


@pytest.mark.parametrize('prepare', [cue_rows])
def test_a_whole_file_with_its_length_in_time_end_is_never_cut(run):
    root, pl = run
    play_list(root, [53], 0)
    pl.info = '900000|44100|10|10|FLAC|16'
    pl.pump(1.5)
    assert [a.split('|')[1] for n, a in pl.got if n == 'set-songurl'][-1:] == ['ss=0'] and 'set-nexturl' not in pl.names()
    assert (now(root, 0.6)['pos'], now(root, 0)['len']) == ('10000', '10')


def dac(root):
    """the levels the DAC was set to, each as (left, right)"""
    return [(int(v) >> 8, int(v) & 0xff) for v in (root/'dac.log').read_text().split()] if (root/'dac.log').exists() else []


def test_the_volume_starts_as_saved_reaches_the_dac_is_capped_and_is_saved(run):
    root, pl = run
    assert now(root, 0.5)['volume'] == '37' and dac(root) == [(37, 37)]
    fifo(root, 'volume 61')
    assert now(root)['volume'] == '61' and dac(root)[-1] == (61, 61)
    fifo(root, 'volume 101')
    assert now(root)['volume'] == '61', 'out of range: refused'
    fifo(root, 'volume 95')
    assert now(root)['volume'] == '80' and dac(root)[-1] == (80, 80), "Max Volume's cap"
    time.sleep(2.5)
    assert (root/'mnt/data/config.ini').read_text() == CONFIG.replace('VOLUME=37', 'VOLUME=80'), 'only the one line changed'


def test_the_volume_s_save_waits_for_the_lock_every_writer_of_config_ini_takes(run):
    """config.ini.lock held, as q2gate or q2btd hold it while they write their own key (ini/q2ini.h,
    docs/vamp-os.md#user-data): the volume's save waits for it, then reads the file as the holder left it"""
    import fcntl
    root, pl = run
    lock = open(root/'mnt/data/config.ini.lock', 'a')
    fcntl.flock(lock, fcntl.LOCK_EX)
    fifo(root, 'volume 61')
    time.sleep(2.8)  # past VOLUME_SAVE_MS
    assert (root/'mnt/data/config.ini').read_text() == CONFIG, 'not written while another writer holds the lock'
    held = CONFIG.replace('THEME=0\n', 'THEME=0\nBTNAME=Den Q2\n')
    (root/'mnt/data/config.ini').write_text(held)  # the holder's write
    lock.close()
    assert wait_for_value(lambda: (root/'mnt/data/config.ini').read_text(), held.replace('VOLUME=37', 'VOLUME=61'))


def rewrite(root, text):
    """config.ini written as ini/q2ini.h writes it (q2gate's `set`): whole beside it, then renamed over it"""
    (root/'mnt/data/config.ini.new').write_text(text)
    os.replace(root/'mnt/data/config.ini.new', root/'mnt/data/config.ini')


def test_max_volume_set_in_settings_pulls_the_volume_down_at_once_and_saves_it(run):
    """inline_slider.c set_value IS_MAXVOL: [PLAYSET] MAXVOLUME changed (q2gate's `set maxvol`) is the cap from then
    on, and a volume above it comes down to it on the DAC and is saved as VOLUME; a higher one leaves the volume"""
    root, pl = run
    fifo(root, 'volume 61')
    assert wait_for_value(lambda: ini(root).get('PLAYSET.VOLUME'), '61'), 'saved: nothing waiting to be'
    rewrite(root, (root/'mnt/data/config.ini').read_text().replace('MAXVOLUME=80', 'MAXVOLUME=50'))
    assert wait_for_value(lambda: (now(root, 0)['volume'], dac(root)[-1]), ('50', (50, 50))), (now(root, 0), dac(root))
    assert wait_for_value(lambda: ini(root).get('PLAYSET.VOLUME'), '50'), ini(root)
    fifo(root, 'volume 70')
    assert now(root)['volume'] == '50', 'the new cap'
    rewrite(root, (root/'mnt/data/config.ini').read_text().replace('MAXVOLUME=50', 'MAXVOLUME=90'))
    time.sleep(1.5)
    assert now(root, 0)['volume'] == '50', 'a higher cap leaves the volume'
    fifo(root, 'volume 85')
    assert now(root)['volume'] == '85'


def test_a_setting_changed_twice_within_a_second_is_followed_both_times(run):
    """two writes of config.ini in one second that leave it the same size (MONO=1, then MONO=0, as two flips of Mono
    Audio through q2gate): the second is read too, each write being a new file (q2ini.h renames)"""
    root, pl = run
    rewrite(root, CONFIG.replace('THEME=0\n', 'THEME=0\nMONO=1\n'))
    first = (root/'mnt/data/config.ini').stat().st_mtime_ns
    assert wait_for_value(lambda: word(root, 'q2mono'), 1, 3)
    rewrite(root, CONFIG.replace('THEME=0\n', 'THEME=0\nMONO=0\n'))
    os.utime(root/'mnt/data/config.ini', ns=(first, first))  # the same second as the first write, to the nanosecond
    assert wait_for_value(lambda: word(root, 'q2mono'), 0, 3), 'the second write, of the same size in the same second'


@pytest.mark.parametrize('config', [CONFIG.replace('[PLAYSET]\n', '[PLAYSET]\nPLAYMODE=0\n').replace('THEME=0\n', 'THEME=0\n[IPOD]\nNPREPOFF=1\n')])
def test_play_mode_set_on_its_settings_page_is_followed(run):
    """stock's Play Mode page (config_playmode, q2gate's `set playmode`) writes [PLAYSET] PLAYMODE alone: the queue
    playing follows it (shuffled from the song playing, or its own order back), Now Playing's kept pair as it was"""
    root, pl = run
    play_list(root, [1, 2, 3], 1)
    pl.pump()
    base = (root/'mnt/data/config.ini').read_text()
    rewrite(root, base.replace('PLAYMODE=0', 'PLAYMODE=2'))
    assert wait_for_value(lambda: (now(root, 0)['shuffle'], now(root, 0)['repeat']), ('1', '0')), now(root, 0)
    assert ini(root)['IPOD.NPREPOFF'] == '1' and 'IPOD.NPSHUFONE' not in ini(root), ini(root)
    rewrite(root, base.replace('PLAYMODE=0', 'PLAYMODE=1'))
    assert wait_for_value(lambda: (now(root, 0)['shuffle'], now(root, 0)['repeat']), ('0', '1')), now(root, 0)
    fifo(root, 'next')
    pl.pump()
    assert pl.songs()[-1][1].startswith('/mnt/mmc/Music/c'), ('its own order back, at the song playing', pl.songs())
    rewrite(root, base.replace('PLAYMODE=0', 'PLAYMODE=3'))
    assert wait_for_value(lambda: (now(root, 0)['shuffle'], now(root, 0)['repeat']), ('0', '2')), now(root, 0)


def sent(pl, names):
    """the setting words of names the player was sent, in order"""
    return [w for w in pl.sets if w[0] in names]


@pytest.mark.parametrize('config', [CONFIG.replace('GAPLESS=1\n', 'GAPLESS=1\nDSDMODE=2\nREPLAYGAIN=7\n')])
def test_replaygain_and_dsd_output_reach_the_player_at_its_connect_and_at_a_change(run):
    """demo's boot and player_initconfig: {mcl-dsdmode\\N} and {mcl-replaygain\\N} as config_init reads [PLAYSET]
    DSDMODE and REPLAYGAIN (a value past the page's three rows read as 0), sent at each player's connect and again when
    config.ini changes one (q2gate's `set dsdmode`, `set replaygain`), and nothing for a change of another key; DSD
    Output restarts nothing, as stock off a USB DAC"""
    root, pl = run
    pl.pump()
    rd = ('mcl-dsdmode', 'mcl-replaygain')
    assert sent(pl, rd) == [('mcl-dsdmode', '2'), ('mcl-replaygain', '0')], pl.sets
    base = (root/'mnt/data/config.ini').read_text()
    rewrite(root, base.replace('REPLAYGAIN=7', 'REPLAYGAIN=1'))
    pl.pump(1.0)
    assert sent(pl, rd)[2:] == [('mcl-replaygain', '1')], pl.sets
    play_list(root, [1, 2], 0)
    pl.pump()
    before = list(pl.got)
    rewrite(root, base.replace('REPLAYGAIN=7', 'REPLAYGAIN=1').replace('DSDMODE=2', 'DSDMODE=1'))
    pl.pump(1.0)
    assert sent(pl, rd)[3:] == [('mcl-dsdmode', '1')], pl.sets
    assert pl.got == before, ('nothing stopped or started again', pl.got[len(before):])
    rewrite(root, base.replace('REPLAYGAIN=7', 'REPLAYGAIN=1').replace('DSDMODE=2', 'DSDMODE=1').replace('THEME=0', 'THEME=1'))
    pl.pump(1.0)
    assert sent(pl, rd)[4:] == [], ('another key changed: nothing sent', pl.sets)
    pl.s.close()
    again = Player(root)
    again.pump()
    assert sent(again, rd) == [('mcl-dsdmode', '1'), ('mcl-replaygain', '1')], ('a player started again', again.sets)


@pytest.mark.parametrize('config', [CONFIG.replace('GAPLESS=1\n', 'GAPLESS=1\nGAIN=1\nFILTER=4\nBALANCE=-10\n')])
def test_balance_gain_and_filters_reach_the_player_at_its_connect_and_at_a_change(run):
    """config_init's GAIN (0, 1), FILTER (0 to 3) and BALANCE (-10 to 10), a value past the page's range read as 0,
    in its order, to the player that sets the DAC: {mcl-gain\\N}, {mcl-filter\\N}, {mcl-balance\\N} at its connect and
    again when config.ini changes one"""
    root, pl = run
    pl.pump()
    dac3 = ('mcl-gain', 'mcl-filter', 'mcl-balance')
    assert sent(pl, dac3) == [('mcl-gain', '1'), ('mcl-filter', '0'), ('mcl-balance', '-10')], pl.sets
    assert [w for w, _ in pl.sets] == ['mcl-gain', 'mcl-filter', 'mcl-dsdmode', 'mcl-replaygain', 'mcl-balance'], 'config_init\'s order'
    base = (root/'mnt/data/config.ini').read_text()
    rewrite(root, base.replace('FILTER=4', 'FILTER=3').replace('BALANCE=-10', 'BALANCE=10'))
    pl.pump(1.0)
    assert sent(pl, dac3)[3:] == [('mcl-filter', '3'), ('mcl-balance', '10')], pl.sets
    rewrite(root, base.replace('FILTER=4', 'FILTER=3').replace('BALANCE=-10', 'BALANCE=11').replace('GAIN=1', 'GAIN=0'))
    pl.pump(1.0)
    assert sent(pl, dac3)[5:] == [('mcl-gain', '0'), ('mcl-balance', '0')], ('11 is past the slider: read as 0', pl.sets)


@pytest.mark.parametrize('config', [CONFIG.replace('MAXVOLUME=80', 'MAXVOLUME=80\nBOOTVOLFLAG=1\nBOOTVOLUME=12')])
def test_default_volume_sets_the_start(run):
    root, pl = run
    assert now(root, 0.5)['volume'] == '12' and dac(root) == [(12, 12)]


def test_a_player_that_goes_away_leaves_nothing_playing_and_the_next_is_taken(run):
    root, pl = run
    play_list(root, [1], 0)
    pl.pump()
    pl.s.close()
    assert now(root)['state'] == '0'
    again = Player(root)
    fifo(root, 'resume')
    again.pump()
    assert again.songs() == [('set-songurl', '/mnt/mmc/Music/a.flac')]


def test_shuffle_starts_with_the_chosen_song_and_plays_each_once(run):
    root, pl = run
    play_list(root, [1, 2, 3, 5], 2, shuffle=1)
    pl.pump()
    for _ in range(3):
        pl.say('player-status', 'exit')
        pl.pump()
    files = [f for _, f in pl.songs()]
    assert files[0] == '/mnt/mmc/Music/c%0x7dd.flac' and len(files) == 4 and len(set(files)) == 4


class Api:
    def __init__(self, root, hello='Q2PLAY/1'):
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.connect(str(root/'run/vamp/play.sock'))
        self.s.settimeout(3)
        self.f = self.s.makefile('rw')
        if hello:
            self.say(hello)

    def say(self, line):
        self.f.write(line + '\n')
        self.f.flush()

    def line(self):
        return self.f.readline().rstrip('\n')


def test_q2play1_greets_refuses_another_version_and_plays(run):
    root, pl = run
    a = Api(root)
    assert a.line() == 'Q2PLAY/1 ok'
    a.say('play 0 0 2')
    a.say('5')
    a.say('1')
    assert a.line() == 'ok'
    pl.pump()
    assert pl.songs() == [('set-songurl', '/mnt/mmc/Music/e.dsf')]
    a.say('now')
    assert a.line().startswith('now title=Epsilon artist=Eve album=Third state=1 ')
    a.say('bogus')
    assert a.line() == 'err bogus'
    b = Api(root, 'Q2PLAY/2')
    assert b.line() == 'err version' and b.line() == ''


def test_q2play1_watchers_hear_each_change(run):
    root, pl = run
    a = Api(root)
    assert a.line() == 'Q2PLAY/1 ok'
    a.say('watch')
    assert a.line() == 'ok'
    play_list(root, [2], 0)
    pl.pump()
    line = a.line()
    assert line.startswith('now title=Beta ') and ' state=1 ' in line and ' id=2 ' in line


def fields(line):
    """A Q2PLAY/1 now line's fields, split on spaces and percent-decoded, as a client would"""
    words = line.split(' ')
    assert words[0] == 'now'
    return {k: urllib.parse.unquote(v) for k, v in (w.split('=', 1) for w in words[1:])}


def test_q2play1_free_text_is_percent_encoded_and_cannot_forge_a_field(run):
    root, pl = run
    a = Api(root)
    assert a.line() == 'Q2PLAY/1 ok'
    a.say('play 0 0 1')
    a.say('6')
    assert a.line() == 'ok'
    pl.pump()
    a.say('now')
    line = a.line()
    assert '\n' not in line and line.count(' state=') == 1 and line.count('=') == len(line.split(' ')) - 1  # one per field
    got = fields(line)
    assert (got['title'], got['artist'], got['album']) == ('Cut state=2 id=9 50%\nsecond line', 'A "B" C', 'x=y')
    assert (got['state'], got['id']) == ('1', '6')
    time.sleep(1)  # the now file: twice a second at most
    text = (root/'tmp/coda-rc.now').read_text().splitlines()
    assert 'title=Cut state=2 id=9 50% second line' in text  # one line: its line end a space
    assert [l for l in text if l.startswith('state=')] == ['state=1'] and [l for l in text if l.startswith('id=')] == ['id=6']



# ---- the cover (docs/playd.md#the-cover) ----

def test_the_playing_song_s_cover_is_q2ui_s_and_none_removes_it(run):
    root, pl = run
    db = sqlite3.connect(root/'mnt/data/database.db')
    db.execute('create table vamp_cover(id integer primary key, file text)')
    db.execute("insert into vamp_cover values (1, '/mnt/mmc/.vamp/covers/0000abcd.jpg')")
    db.commit()
    (root/'mnt/mmc/.vamp/covers').mkdir(parents=True)
    (root/'mnt/mmc/.vamp/covers/0000abcd.jpg').write_bytes(b'\xff\xd8 a cover')
    play_list(root, [1, 2], 0)
    pl.pump(0.6)
    assert (root/'tmp/externpic.jpg').read_bytes() == b'\xff\xd8 a cover'
    pl.say('player-status', 'exit')
    pl.pump(0.6)
    assert pl.songs()[-1][1] == '/mnt/mmc/Music/b.mp3' and not (root/'tmp/externpic.jpg').exists(), 'song 2 has none'


def test_a_stream_cache_copy_shows_its_server_row_and_cover(run):
    root, pl = run
    sock = catalogue(root)
    (root/'mnt/mmc/.navi/covers').mkdir(parents=True)
    (root/'mnt/mmc/.navi/covers/al1.jpg').write_bytes(b'\xff\xd8 album one')
    play_list(root, [SERVER + 1], 0)
    assert wait_for(root/'tmp/q2-navi.catplay')
    land(root, '/mnt/mmc/.navi/stream/acct/hi/a/Cloud One [s1].flac')
    (root/'tmp/navi.m3u').write_text('/mnt/mmc/.navi/stream/acct/hi/a/Cloud One [s1].flac\n')
    (root/'tmp/q2-navi.play').write_text('1 /tmp/navi.m3u\n')
    pl.pump(1.0)
    n = now(root, 0.3)
    assert (n['title'], n['artist'], n['album']) == ('Cloud One', 'Sky', 'Up')
    assert (root/'tmp/externpic.jpg').read_bytes() == b'\xff\xd8 album one'
    sock.close()


# ---- Vamp API 1 (docs/platform/playback.md) ----

def test_the_output_moves_the_song_where_it_is_and_keeps_a_level_each(run):
    """q2btd's `output` (docs/playd.md#the-output): the player told its way, the song started again where it is heard
    (paused if it was), Bluetooth at unity in the player (absolute volume) or at the player's gain (soft), and each
    output's own level kept in stock's file, VOLUME the DAC's and BT_VOLUME Bluetooth's"""
    root, pl = run
    play_list(root, [1, 2], 0)
    pl.pump()
    fifo(root, 'seek 42')
    pl.pump()
    pl.got.clear()
    fifo(root, 'output bluetooth')
    pl.pump()
    assert pl.got == [('mcl-setoutputway', '1'), ('mcl-setvol', str(100 << 8 | 100)), ('mcl-stop', 'null'),
                      ('set-songurl', '/mnt/mmc/Music/a.flac|ss=42|1024|20|1|17|90')], pl.got
    assert now(root)['volume'] == '37', 'no Bluetooth level saved yet: the DAC\'s'
    before = dac(root)
    fifo(root, 'volume 20')
    pl.pump()
    assert dac(root) == before, 'the DAC left alone on Bluetooth'
    time.sleep(2.5)
    text = (root/'mnt/data/config.ini').read_text()
    assert 'BT_VOLUME=20' in text and 'VOLUME=37' in text.replace('BT_VOLUME', ''), text
    fifo(root, 'pause')
    pl.pump()
    pl.got.clear()
    fifo(root, 'output dac')
    pl.pump()
    assert [n for n, _ in pl.got] == ['mcl-setoutputway', 'mcl-stop', 'set-songurl', 'mcl-pause'], pl.got
    assert now(root)['volume'] == '37' and dac(root)[-1] == (37, 37), "the DAC's level back"
    pl.got.clear()
    fifo(root, 'output bluetooth soft')
    pl.pump()
    assert ('mcl-setvol', str(20 << 8 | 20)) in pl.got and now(root)['volume'] == '20', 'soft: the player\'s gain at the Bluetooth level'
    pl.got.clear()
    fifo(root, 'output bluetooth soft')
    pl.pump()
    assert pl.got == [], 'the output it has: nothing sent'


A1, A2 = 'AA:BB:CC:DD:EE:01', 'AA:BB:CC:DD:EE:02'


def test_a_bluetooth_devices_volume_limit_caps_the_volume_from_every_client(run):
    """A paired device's Volume Limit (docs/playd.md#bluetooth-volume-limit), from today's Vamp's
    /mnt/data/q2-btvollimit: the level pulled down to it as the device becomes the output, not saved; every `volume`
    stopped at it; the level it was pulled from what BT_VOLUME keeps and what the next device starts from; a limit
    changed while connected pulls at once; the DAC and a device with none never see it"""
    root, pl = run
    lim = root/'mnt/data/q2-btvollimit'
    lim.write_text(f'{A1.lower()} 25\n{A1} gentle\nnot a line\n')
    play_list(root, [1], 0)
    pl.pump()
    fifo(root, f'output bluetooth dev={A1}')
    pl.pump()
    assert now(root)['volume'] == '25', "pulled to the device's limit from the DAC's 37"
    fifo(root, 'volume 60')
    pl.pump()
    assert now(root)['volume'] == '25', 'a client asking above the limit stops at it'
    time.sleep(2.5)
    assert 'BT_VOLUME' not in (root/'mnt/data/config.ini').read_text(), 'the pulled level is not saved'
    fifo(root, f'output bluetooth dev={A2}')
    pl.pump()
    assert now(root)['volume'] == '37', 'another device, no limit: the level the last one pulled down from'
    fifo(root, f'output bluetooth dev={A1}')
    pl.pump()
    assert now(root)['volume'] == '25'
    fifo(root, 'output dac')
    pl.pump()
    fifo(root, f'output bluetooth soft dev={A1}')
    pl.pump()
    assert now(root)['volume'] == '25'
    lim.write_text(f'{A1} 15\n')
    time.sleep(1.5)
    assert now(root)['volume'] == '15', 'a limit lowered while connected pulls at once'
    fifo(root, 'volume 10')
    pl.pump()
    time.sleep(2.5)
    assert 'BT_VOLUME=10' in (root/'mnt/data/config.ini').read_text(), 'a level under the limit is the owner\'s: saved'
    fifo(root, 'output dac')
    pl.pump()
    fifo(root, 'volume 70')
    pl.pump()
    assert now(root)['volume'] == '70', 'the DAC never sees a device limit (Max Volume 80 still)'
    fifo(root, 'output bluetooth')
    pl.pump()
    fifo(root, 'volume 50')
    pl.pump()
    assert now(root)['volume'] == '50', 'no device named: no limit'


def test_the_same_output_line_again_reads_the_devices_limit_at_once(run):
    """q2btd's `limit` sends `output bluetooth dev=MAC` again for the device that is the output: its limit is read again
    then, not at the next look at the file (here the file's size and time are as before, which no look would notice)"""
    root, pl = run
    lim = root/'mnt/data/q2-btvollimit'
    lim.write_text(f'{A1} 25\n')
    play_list(root, [1], 0)
    pl.pump()
    fifo(root, f'output bluetooth dev={A1}')
    pl.pump()
    assert now(root)['volume'] == '25'
    st = lim.stat()
    lim.write_text(f'{A1} 15\n')
    os.utime(lim, ns=(st.st_atime_ns, st.st_mtime_ns))
    fifo(root, f'output bluetooth dev={A1}')
    pl.pump()
    assert now(root)['volume'] == '15', 'the same output line again did not read the limit'


def test_the_pulled_level_is_what_bluetooth_keeps_when_it_goes(run):
    root, pl = run
    (root/'mnt/data/q2-btvollimit').write_text(f'{A1} 25\n')
    fifo(root, f'output bluetooth dev={A1}')
    pl.pump()
    assert now(root)['volume'] == '25'
    fifo(root, 'output dac')
    pl.pump()
    fifo(root, f'output bluetooth dev={A2}')
    pl.pump()
    assert now(root)['volume'] == '37', 'Bluetooth kept 37, the level before the pull, not 25'


# ---- Headphones Required, always on (docs/playd.md#headphones-required) ----

def jack(root, po, bal=0):
    (root/'run/vamp/jack').write_text(f'po={po} bal={bal}\n')


class FakeUi:
    """q2ui's Q2UI/1 socket (docs/platform/notices.md): the lines each connection sent"""
    def __init__(self, root):
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.bind(str(root/'run/vamp/ui.sock'))
        self.s.listen(4)
        self.s.settimeout(0.05)
        self.lines = []

    def pump(self):
        while True:
            try:
                c, _ = self.s.accept()
            except socket.timeout:
                return self.lines
            c.settimeout(1)
            data = b''
            while chunk := c.recv(4096):
                data += chunk
            c.close()
            self.lines += data.decode().splitlines()


NO_OUTPUT_TOAST = 'toast Connect%20headphones%20or%20Bluetooth%20to%20play'


def test_headphones_required_refuses_a_start_with_nothing_to_play_to(run):
    """Today's Vamp holds stock's Headphones Required on (patch/output_rule.c): with neither jack, no Bluetooth and no
    car, a play, a resume, Next and Previous, a jump and a source are refused, nothing loaded, the toast shown, and
    Q2PLAY/1 answers err nooutput; a pause always passes, and each output in turn lets a start through"""
    root, pl = run
    ui = FakeUi(root)
    jack(root, 0)
    a = api(root)
    a.say('play 0 0 2'), a.say('1'), a.say('2')
    assert a.line() == 'err nooutput'
    play_list(root, [1, 2], 0)
    pl.pump()
    assert pl.songs() == [] and now(root, 0.6)['state'] == '0', 'nothing loaded'
    assert acks(root) == [(1, 1)], 'the FIFO refused'
    assert ui.pump() == ['Q2UI/1', NO_OUTPUT_TOAST] * 2, ui.lines
    a.say('source http://192.168.1.20/a.mp3')
    assert a.line() == 'err nooutput'
    jack(root, 1)
    a.say('play 0 0 2'), a.say('1'), a.say('2')
    assert a.line() == 'ok'
    pl.pump()
    assert pl.songs() == [('set-songurl', '/mnt/mmc/Music/a.flac')]
    jack(root, 0)
    a.say('pause')
    assert a.line() == 'ok', 'a pause always passes'
    for verb in ('resume', 'toggle', 'next', 'previous'):
        a.say(verb)
        assert a.line() == 'err nooutput', verb
    pl.pump()
    assert 'mcl-play' not in pl.names() and len(pl.songs()) == 1
    for po, bal in ((0, 1), (1, 0)):
        jack(root, po, bal)
        a.say('resume'), a.line()
        a.say('pause'), a.line()
    pl.pump()
    assert pl.names().count('mcl-play') == 2, 'either jack is an output'
    jack(root, 0)
    a.say('output bluetooth')
    assert a.line() == 'ok'
    a.say('resume')
    assert a.line() == 'ok', 'Bluetooth is an output'
    a.say('output dac'), a.line()
    a.say('pause'), a.line()
    (root/'tmp/q2-iap.audio').write_text('pcm=x\n')
    a.say('resume')
    assert a.line() == 'ok', "the car's USB audio is an output"


def test_a_jack_not_read_yet_counts_as_an_output(run):
    """no /run/vamp/jack (no q2sysd: the emulator), or q2sysd's -1 before its first read: not refused"""
    root, pl = run
    a = api(root)
    a.say('play 0 0 1'), a.say('1')
    assert a.line() == 'ok'
    jack(root, -1, -1)
    a.say('pause'), a.line()
    a.say('resume')
    assert a.line() == 'ok'


def test_a_restart_and_a_deleted_songs_successor_start_and_pause_with_nothing_to_play_to(run):
    """stock's player_reconfig and delete_playqueue_file: the song started again (or the next one) and paused at once"""
    root, pl = run
    jack(root, 0)
    a = api(root)
    a.say('output bluetooth'), a.line()
    a.say('play 0 0 3'), a.say('1'), a.say('2'), a.say('3')
    assert a.line() == 'ok'
    pl.pump()
    pl.got.clear()
    a.say('output dac')
    assert a.line() == 'ok'
    pl.pump()
    assert [n for n, _ in pl.got] == ['mcl-setoutputway', 'mcl-stop', 'set-songurl', 'mcl-pause'], pl.got
    assert now(root, 0.6)['state'] == '2'
    jack(root, 1)
    a.say('resume'), a.line()
    pl.pump()
    jack(root, 0)
    pl.got.clear()
    a.say('queue drop 1')
    assert a.line() == 'ok'
    pl.pump()
    assert [(n, v.split('|')[0]) for n, v in pl.got] == [('set-nexturl', '/mnt/mmc/Music/b.mp3'), ('mcl-pause', 'null')], pl.got
    assert now(root, 0.6)['state'] == '2'


def test_the_cars_audio_gone_pauses_a_song_with_nowhere_else_to_play(run):
    """usb_car.c usb_car_gone: at once, or during a relink only once the relink is over without the car's audio"""
    root, pl = run
    jack(root, 0)
    car = root/'tmp/q2-iap.audio'
    car.write_text('pcm=x\n')
    a = api(root)
    a.say('play 0 0 2'), a.say('1'), a.say('2')
    assert a.line() == 'ok'
    pl.pump(1.2)
    (root/'tmp/q2car.relink').write_text('22\n')
    car.unlink()
    pl.pump(1.5)
    assert 'mcl-pause' not in pl.names(), 'a relink may bring it back'
    a.say('next')
    assert a.line() == 'ok', 'the car still counts during the relink'
    (root/'tmp/q2car.relink').unlink()
    pl.pump(1.5)
    assert pl.names().count('mcl-pause') == 1 and now(root, 0.6)['state'] == '2'
    car.write_text('pcm=x\n')
    pl.pump(1.2)
    a.say('resume'), a.line()
    jack(root, 1)
    car.unlink()
    pl.pump(1.5)
    assert pl.names().count('mcl-pause') == 1, 'a jack plugged: plays on'


def test_conformance_every_command_is_on_the_page():
    conformance.check_coverage('playback.md')


def conformance_card(root):
    """the songs playback.md's transcripts name, as `play paths` takes them"""
    card_app(root, 'deezer')
    land(root, '/mnt/mmc/Downloads/one.flac', '/mnt/mmc/Downloads/01 - Title [id] 100%.flac',
         '/mnt/mmc/Downloads/Bj\u00f6rk \u2013 \u00dcn\u00ef.flac', '/mnt/mmc/.other/song.flac')


@pytest.mark.parametrize('prepare', [conformance_card])
@pytest.mark.parametrize('n', range(len(conformance.blocks('playback.md'))))
def test_conformance_playback(run, n):
    root, pl = run
    conformance.replay(root/'run/vamp/play.sock', conformance.blocks('playback.md')[n])


if __name__ == '__main__':
    sys.exit(pytest.main([__file__, '-q', '-p', 'no:cacheprovider']))


# ---- server songs: the catplay hand-off (docs/playd.md#server-songs) ----

SERVER = 0x40000000


def catalogue(root, listening=True, copies=None):
    """the card's catalogue.db with two of navi's server rows, and servermeta with copies' offline copies ({id: path});
    navi's browse socket there while it listens"""
    (root/'mnt/mmc/.vamp').mkdir(parents=True, exist_ok=True)
    db = sqlite3.connect(root/'mnt/mmc/.vamp/catalogue.db')
    db.execute('create table servertable(id integer primary key, fileurl, name, songer, album, track)')
    db.executemany('insert into servertable values (?, ?, ?, ?, ?, 0)', [
        (SERVER + 1, '/mnt/mmc/.navi/cat/al1/s1.flac', 'Cloud One', 'Sky', 'Up'),
        (SERVER + 2, '/mnt/mmc/.navi/cat/al1/s2.flac', 'Cloud Two', 'Sky', 'Up')])
    db.execute('create table servermeta(id integer primary key, app, sid, local)')
    db.executemany('insert into servermeta values (?, ?, ?, ?)',
                   [(i, 'navi', f's{i - SERVER}', (copies or {}).get(i)) for i in (SERVER + 1, SERVER + 2)])
    db.commit()
    db.close()
    if listening:
        s = socket.socket(socket.AF_UNIX)
        s.bind(str(root/'tmp/q2-navi.browse.sock'))
        return s


def wait_for(p, secs=3.0):
    end = time.time() + secs
    while time.time() < end and not p.exists():
        time.sleep(0.05)
    return p.exists()


def test_a_list_with_server_songs_is_handed_to_their_app_and_its_m3u_played(run):
    root, pl = run
    sock = catalogue(root)
    play_list(root, [1, SERVER + 1, 2, SERVER + 2], 1)
    cp = root/'tmp/q2-navi.catplay'
    assert wait_for(cp), 'the catplay is written for navi'
    assert cp.read_text().splitlines() == ['1 1', '/mnt/mmc/Music/a.flac', '/mnt/mmc/.navi/cat/al1/s1.flac',
                                           '/mnt/mmc/Music/b.mp3', '/mnt/mmc/.navi/cat/al1/s2.flac']
    pl.pump(0.5)
    assert pl.songs() == [], 'nothing plays before the app answers'
    land(root, '/mnt/mmc/.navi/cache/s1.flac', '/mnt/mmc/Music/b.mp3')
    (root/'tmp/navi.m3u').write_text('#EXTM3U\n/mnt/mmc/.navi/cache/s1.flac\n/mnt/mmc/Music/b.mp3\n')
    (root/'tmp/q2-navi.play').write_text('1 /tmp/navi.m3u\n')
    pl.pump(1.0)
    assert pl.songs() == [('set-songurl', '/mnt/mmc/.navi/cache/s1.flac')]
    pl.say('player-status', 'exit')
    pl.pump(1.0)
    assert pl.songs()[-1] == ('set-songurl', '/mnt/mmc/Music/b.mp3'), "the m3u's next song follows"
    sock.close()


def test_a_catplay_unanswered_plays_the_card_songs_alone(run):
    root, pl = run
    sock = catalogue(root)
    play_list(root, [1, SERVER + 1, 2], 1)
    assert wait_for(root/'tmp/q2-navi.catplay')
    pl.pump(5.0)
    assert pl.songs() == [('set-songurl', '/mnt/mmc/Music/b.mp3')], 'after 4 s, the card song at or after the one chosen'
    sock.close()


def test_a_list_whose_app_is_not_running_plays_its_card_songs_at_once(run):
    root, pl = run
    catalogue(root, listening=False)
    play_list(root, [SERVER + 1, 3], 0)
    pl.pump(1.0)
    assert not (root/'tmp/q2-navi.catplay').exists()
    assert pl.songs() == [('set-songurl', '/mnt/mmc/Music/c%0x7dd.flac')]


COPY1 = '/mnt/mmc/.navi/stream/acct/hi/a/Cloud One [s1].flac'


def test_a_catplay_unanswered_plays_the_card_songs_and_the_offline_copies(run):
    """docs/playd.md#offline-copies: the list the firmware plays itself, card rows and server rows by their copies"""
    root, pl = run
    sock = catalogue(root, copies={SERVER + 1: COPY1})
    (root/'mnt/mmc/.navi/covers').mkdir(parents=True)
    (root/'mnt/mmc/.navi/covers/al1.jpg').write_bytes(b'\xff\xd8 album one')
    play_list(root, [1, SERVER + 1, SERVER + 2, 2], 1)
    assert wait_for(root/'tmp/q2-navi.catplay')
    pl.pump(5.0)
    assert pl.songs() == [('set-songurl', COPY1)], 'after 4 s, the chosen server song by its copy'
    n = now(root, 0.3)
    assert (n['title'], n['artist'], n['album'], n['id']) == ('Cloud One', 'Sky', 'Up', str(SERVER + 1))
    assert (root/'tmp/externpic.jpg').read_bytes() == b'\xff\xd8 album one', "its server row's cover"
    pl.say('player-status', 'exit')
    pl.pump(1.0)
    assert pl.songs()[-1] == ('set-songurl', '/mnt/mmc/Music/b.mp3'), 'the server song with no copy passed over'
    sock.close()


def test_an_app_whose_server_is_down_has_its_list_played_offline_at_once(run):
    root, pl = run
    sock = catalogue(root, copies={SERVER + 1: COPY1})
    (root/'tmp/q2-navi.state').write_text('status=idle\nserver=down\n')
    play_list(root, [SERVER + 2, SERVER + 1, 3], 1)
    pl.pump(1.0)
    assert not (root/'tmp/q2-navi.catplay').exists(), 'no catplay to an app whose server is gone'
    assert pl.songs() == [('set-songurl', COPY1)]
    sock.close()


def test_a_server_song_with_no_copy_while_its_server_is_down_is_refused(run):
    root, pl = run
    sock = catalogue(root, copies={SERVER + 1: COPY1})
    (root/'tmp/q2-navi.state').write_text('server=down\n')
    play_list(root, [2], 0)
    pl.pump()
    a = api(root)
    a.say('play 0 0 2')
    a.say(str(SERVER + 2))
    a.say(str(SERVER + 1))
    assert a.line() == 'err play', 'the chosen song cannot play: Not available offline'
    pl.pump()
    assert pl.songs() == [('set-songurl', '/mnt/mmc/Music/b.mp3')] and now(root, 0.3)['id'] == '2', 'what played goes on'
    sock.close()


def test_an_answer_s_copy_named_by_servermeta_shows_its_server_row(run):
    root, pl = run
    sock = catalogue(root, copies={SERVER + 2: '/mnt/mmc/.navi/cache/s2.flac'})
    play_list(root, [SERVER + 2], 0)
    assert wait_for(root/'tmp/q2-navi.catplay')
    land(root, '/mnt/mmc/.navi/cache/s2.flac')
    (root/'tmp/navi.m3u').write_text('/mnt/mmc/.navi/cache/s2.flac\n')
    (root/'tmp/q2-navi.play').write_text('1 /tmp/navi.m3u\n')
    pl.pump(1.0)
    n = now(root, 0.3)
    assert (n['title'], n['artist'], n['album']) == ('Cloud Two', 'Sky', 'Up')
    sock.close()


class FakePkgd:
    """q2pkgd's socket (Q2PKG/1): the lines it was sent, answered with answer"""
    def __init__(self, root, answer='ok'):
        import threading
        self.lines, self.answer = [], answer
        (root/'run/vamp').mkdir(parents=True, exist_ok=True)
        self.s = socket.socket(socket.AF_UNIX)
        self.s.bind(str(root/'run/vamp/pkg.sock'))
        self.s.listen(4)
        threading.Thread(target=self.serve, daemon=True).start()

    def serve(self):
        while True:
            try:
                c, _ = self.s.accept()
            except OSError:
                return
            f = c.makefile('rw')
            for line in f:
                line = line.rstrip('\n')
                self.lines.append(line)
                f.write(('Q2PKG/1 ok' if line == 'Q2PKG/1' else self.answer) + '\n')
                f.flush()
            c.close()


def test_a_stopped_app_is_started_through_q2pkgd_and_handed_the_list_once_it_listens(run):
    root, pl = run
    pk = FakePkgd(root)
    catalogue(root, listening=False)
    play_list(root, [1, SERVER + 1], 1)
    pl.pump(1.5)
    assert pk.lines == ['Q2PKG/1', 'start navi'], 'q2playd asks q2pkgd to start navi'
    assert not (root/'tmp/q2-navi.catplay').exists(), 'no catplay before the app listens: it would take one as answered'
    assert pl.songs() == [], 'nor anything played'
    s = socket.socket(socket.AF_UNIX)
    s.bind(str(root/'tmp/q2-navi.browse.sock'))
    assert wait_for(root/'tmp/q2-navi.catplay')
    land(root, '/mnt/mmc/.navi/cache/s1.flac')
    (root/'tmp/navi.m3u').write_text('/mnt/mmc/.navi/cache/s1.flac\n')
    (root/'tmp/q2-navi.play').write_text('1 /tmp/navi.m3u\n')
    pl.pump(1.0)
    assert pl.songs() == [('set-songurl', '/mnt/mmc/.navi/cache/s1.flac')]
    s.close()


def test_an_app_q2pkgd_will_not_start_plays_the_card_songs_at_once(run):
    root, pl = run
    pk = FakePkgd(root, 'err not-added')
    catalogue(root, listening=False)
    play_list(root, [SERVER + 1, 3], 0)
    pl.pump(1.0)
    assert pk.lines == ['Q2PKG/1', 'start navi']
    assert pl.songs() == [('set-songurl', '/mnt/mmc/Music/c%0x7dd.flac')]


def test_a_started_app_that_does_not_listen_within_15_s_has_its_card_songs_played(run):
    root, pl = run
    FakePkgd(root)
    catalogue(root, listening=False)
    play_list(root, [1, SERVER + 1, 2], 1)
    pl.pump(13.5)
    assert pl.songs() == [], 'it has 15 s'
    pl.pump(3.0)
    assert pl.songs() == [('set-songurl', '/mnt/mmc/Music/b.mp3')]
    assert not (root/'tmp/q2-navi.catplay').exists()


def test_an_answer_to_an_older_catplay_is_not_taken(run):
    root, pl = run
    sock = catalogue(root)
    play_list(root, [SERVER + 1], 0)
    assert wait_for(root/'tmp/q2-navi.catplay')
    (root/'tmp/navi.m3u').write_text('/mnt/mmc/.navi/cache/old.flac\n')
    (root/'tmp/q2-navi.play').write_text('7 /tmp/navi.m3u\n')
    pl.pump(1.0)
    assert pl.songs() == []
    sock.close()



# ---- Wi-Fi's state (docs/playd.md#wi-fis-state) ----

class FakeNet:
    """q2netd's socket (Q2NET/1): the commands it was sent; status answers self.status"""
    def __init__(self, root, status):
        import threading
        self.lines, self.status = [], status
        (root/'run/vamp').mkdir(parents=True, exist_ok=True)
        self.s = socket.socket(socket.AF_UNIX)
        self.s.bind(str(root/'run/vamp/net.sock'))
        self.s.listen(4)
        threading.Thread(target=self.serve, daemon=True).start()

    def serve(self):
        while True:
            try:
                c, _ = self.s.accept()
            except OSError:
                return
            f = c.makefile('rw')
            for line in f:
                line = line.rstrip('\n')
                if line != 'Q2NET/1':
                    self.lines.append(line)
                f.write(('Q2NET/1 ok' if line == 'Q2NET/1' else f'status {self.status}' if line == 'status' else 'ok') + '\n')
                f.flush()
            c.close()


@pytest.mark.parametrize('status', ['state=off ssid= ip= smart=0 held=0', 'state=searching ssid= ip= smart=1 held=0'])
def test_with_no_wi_fi_link_a_server_list_plays_offline_at_once(run, status):
    """the user's Wi-Fi off, or on with no network joined: the firmware's networkGetConnectStatus() 0"""
    root, pl = run
    net = FakeNet(root, status)
    sock = catalogue(root, copies={SERVER + 1: COPY1})
    play_list(root, [SERVER + 1, 3], 0)
    pl.pump(1.0)
    assert not (root/'tmp/q2-navi.catplay').exists() and pl.songs() == [('set-songurl', COPY1)]
    assert 'wake' not in net.lines
    sock.close()


def test_smart_wi_fi_s_radio_off_is_woken_and_the_list_handed_over_once_the_link_is_up(run):
    root, pl = run
    net = FakeNet(root, 'state=off ssid= ip= smart=1 held=0')
    sock = catalogue(root, copies={SERVER + 1: COPY1})
    play_list(root, [SERVER + 1, 3], 0)
    pl.pump(2.0)
    assert 'wake' in net.lines, 'the radio woken for the press'
    assert not (root/'tmp/q2-navi.catplay').exists() and pl.songs() == [], 'nothing until the link'
    net.status = 'state=connected ssid=Home ip=10.0.0.9 smart=1 held=1800'
    assert wait_for(root/'tmp/q2-navi.catplay'), 'handed to the app once connected'
    sock.close()


def test_no_link_within_15_s_of_the_wake_plays_the_list_offline(run):
    root, pl = run
    net = FakeNet(root, 'state=off ssid= ip= smart=1 held=0')
    sock = catalogue(root, copies={SERVER + 1: COPY1})
    play_list(root, [SERVER + 1, 3], 0)
    pl.pump(2.0)
    net.status = 'state=searching ssid= ip= smart=1 held=1800'  # woken, joining nothing
    pl.pump(11.5)
    assert pl.songs() == [], 'it has 15 s'
    pl.pump(3.0)
    assert pl.songs() == [('set-songurl', COPY1)] and not (root/'tmp/q2-navi.catplay').exists()
    sock.close()


# ---- the answer as it grows (docs/playd.md#the-answer-as-it-grows) ----

def land(root, *paths):
    """songs written whole on the stand-in card, as the app renames a download into place"""
    for p in paths:
        f = root/p.lstrip('/')
        f.parent.mkdir(parents=True, exist_ok=True)
        f.write_bytes(b'song')


def answer(root, *lines, seq=1):
    (root/'tmp/navi.m3u').write_text(''.join(l + '\n' for l in lines))
    (root/'tmp/q2-navi.play').write_text(f'{seq} /tmp/navi.m3u\n')


def test_an_answer_s_song_not_there_yet_is_waited_for_and_played_as_it_lands(run):
    root, pl = run
    sock = catalogue(root)
    play_list(root, [SERVER + 1, SERVER + 2], 0)
    assert wait_for(root/'tmp/q2-navi.catplay')
    one, two = '/mnt/mmc/.navi/stream/a/hi/x/Cloud One [s1].flac', '/mnt/mmc/.navi/stream/a/hi/x/Cloud Two [s2].flac'
    land(root, one)
    answer(root, one, two)
    pl.pump(1.0)
    assert pl.songs() == [('set-songurl', one)]
    pl.say('player-status', 'exit')
    pl.pump(1.0)
    assert pl.songs() == [('set-songurl', one)] and pl.names()[-1] != 'mcl-orderstop', 'the next not there yet: no end, no skip'
    n = now(root, 0.3)
    assert (n['state'], n['title']) == ('1', 'Cloud Two'), 'Now Playing on the song waited for'
    land(root, two)
    pl.pump(1.0)
    assert pl.songs()[-1] == ('set-songurl', two), 'played as it lands'
    sock.close()


def test_next_before_the_next_song_lands_waits_for_it(run):
    root, pl = run
    sock = catalogue(root)
    play_list(root, [SERVER + 1, SERVER + 2], 0)
    assert wait_for(root/'tmp/q2-navi.catplay')
    one, two = '/mnt/mmc/.navi/stream/a/hi/x/Cloud One [s1].flac', '/mnt/mmc/.navi/stream/a/hi/x/Cloud Two [s2].flac'
    land(root, one)
    answer(root, one, two)
    pl.pump(1.0)
    a = api(root)
    a.say('next')
    assert a.line() == 'ok'
    pl.pump(0.5)
    assert pl.names()[-1] == 'mcl-stop', 'the song playing stopped'
    n = now(root, 0.3)
    assert (n['state'], n['title']) == ('1', 'Cloud Two')
    sent = len(pl.got)
    a.say('next')
    assert a.line() == 'ok', 'a next while it waits: nothing changes (addon_next_waits answers it the same)'
    pl.pump(0.3)
    assert len(pl.got) == sent
    land(root, two)
    pl.pump(1.0)
    assert pl.songs()[-1] == ('set-songurl', two)
    sock.close()


def test_retry_asks_the_app_of_the_song_waited_for_while_its_server_is_down(run):
    """Now Playing's Retry and Skip (patch/np_stream.c): Q2PLAY/1's now says wait=1 while the queue waits for an app's
    song and down=1 while that app says server=down; retry writes the app's /tmp/q2-<id>.retry as the firmware does;
    Skip is next, which waits on the same song as the firmware's Next (addon_next_waits)."""
    root, pl = run
    sock = catalogue(root)
    a = api(root)
    a.say('retry')
    assert a.line() == 'err retry', 'nothing waited for: refused'
    play_list(root, [SERVER + 1, SERVER + 2], 0)
    assert wait_for(root/'tmp/q2-navi.catplay')
    one, two = '/mnt/mmc/.navi/stream/a/hi/x/Cloud One [s1].flac', '/mnt/mmc/.navi/stream/a/hi/x/Cloud Two [s2].flac'
    land(root, one)
    answer(root, one, two)
    pl.pump(1.0)
    a.say('now')
    assert re.search(r' wait=0 down=0( |$)', a.line()), 'playing a song that is there: not waiting'
    a.say('next')
    assert a.line() == 'ok'
    pl.pump(0.5)
    a.say('now')
    assert re.search(r' wait=1 down=0( |$)', a.line()), 'waiting for the next song, its server up'
    (root/'tmp/q2-navi.state').write_text('server=down\n')
    a.say('now')
    assert re.search(r' wait=1 down=1( |$)', a.line()), "... and the app's server down"
    a.say('retry')
    assert a.line() == 'ok'
    assert (root/'tmp/q2-navi.retry').read_text() == '1\n', "the app's retry file, as np_stream_retry writes it"
    assert not (root/'tmp/q2-navi.retry.tmp').exists(), 'written beside and renamed'
    land(root, two)
    pl.pump(1.0)
    assert pl.songs()[-1] == ('set-songurl', two)
    a.say('now')
    assert re.search(r' wait=0 down=1( |$)', a.line()), 'it landed: no longer waiting'
    a.say('retry')
    assert a.line() == 'err retry'
    sock.close()

# ---- Download Ahead (docs/server-library.md#download-ahead-and-the-streaming-state, docs/playd.md#download-ahead) ----

def ahead(root, secs=2.0, want=None):
    """navi's .ahead as (seq, n, lines), waited for until it is want when one is given"""
    p = root/'tmp/q2-navi.ahead'
    end = time.time() + secs
    while True:
        got = None
        if p.exists():
            head, *lines = p.read_text().splitlines()
            f = dict(x.split('=', 1) for x in head.split('\t')[1:])
            assert head.split('\t')[0] == '#Q2AHEAD/1'
            got = (int(f['seq']), int(f['n']), lines)
        if want is None or got == want or time.time() >= end:
            return got
        time.sleep(0.05)


def test_download_ahead_is_written_before_the_catplay_with_n_and_no_songs(run):
    root, pl = run
    sock = catalogue(root)
    play_list(root, [SERVER + 1, SERVER + 2], 0)
    assert wait_for(root/'tmp/q2-navi.catplay')
    assert ahead(root, 0) == (1, 2, []), "the catplay's seq, the default 2, and no songs: the queue holds none yet"
    sock.close()


def test_download_ahead_names_the_songs_after_the_one_playing_as_they_land_and_move(run):
    root, pl = run
    sock = catalogue(root)
    play_list(root, [SERVER + 1, SERVER + 2], 0)
    assert wait_for(root/'tmp/q2-navi.catplay')
    one, two, three = (f'/mnt/mmc/.navi/stream/a/hi/x/S{i} [s{i}].flac' for i in (1, 2, 3))
    land(root, one, two)
    answer(root, one, two, three)
    pl.pump(1.0)
    assert ahead(root, want=(1, 2, [two])) == (1, 2, [two]), 'only the songs the queue holds: three is not there yet'
    land(root, three)
    pl.pump(0.6)
    assert ahead(root, want=(1, 2, [two, three])) == (1, 2, [two, three]), 'three landed: queued, so named'
    pl.say('player-status', 'exit')
    pl.pump(0.6)
    assert ahead(root, want=(1, 2, [three])) == (1, 2, [three]), 'two playing: the one after it'
    sock.close()


@pytest.mark.parametrize('config, n', [(CONFIG + 'AHEAD=0\n', 0), (CONFIG + 'AHEAD=1\n', 1), (CONFIG + 'AHEAD=3\n', 3),
                                       (CONFIG + 'AHEAD=4\n', 2)])
def test_download_ahead_s_setting_is_stock_s_q2pod_ahead(run, n):
    root, pl = run
    sock = catalogue(root)
    play_list(root, [SERVER + 1, SERVER + 2], 0)
    assert wait_for(root/'tmp/q2-navi.catplay')
    assert ahead(root, 0)[1] == n, 'Off, 1, 2 or 3; anything else the default 2'
    songs = [f'/mnt/mmc/.navi/stream/a/hi/x/S{i} [s{i}].flac' for i in range(1, 6)]
    land(root, *songs)
    answer(root, *songs)
    pl.pump(1.0)
    assert ahead(root, want=(1, n, songs[1:1 + n])) == (1, n, songs[1:1 + n])
    sock.close()


def test_a_change_of_download_ahead_is_written_while_the_list_plays(run):
    root, pl = run
    sock = catalogue(root)
    play_list(root, [SERVER + 1, SERVER + 2], 0)
    assert wait_for(root/'tmp/q2-navi.catplay')
    songs = [f'/mnt/mmc/.navi/stream/a/hi/x/S{i} [s{i}].flac' for i in range(1, 5)]
    land(root, *songs)
    answer(root, *songs)
    pl.pump(1.0)
    assert ahead(root, want=(1, 2, songs[1:3])) == (1, 2, songs[1:3])
    (root/'mnt/data/config.ini').write_text(CONFIG + 'AHEAD=1\n')
    pl.pump(1.2)
    assert ahead(root, want=(1, 1, songs[1:2])) == (1, 1, songs[1:2])
    sock.close()


def test_an_answer_with_nothing_there_yet_plays_its_first_as_it_lands(run):
    root, pl = run
    sock = catalogue(root)
    play_list(root, [SERVER + 1], 0)
    assert wait_for(root/'tmp/q2-navi.catplay')
    one = '/mnt/mmc/.navi/stream/a/hi/x/Cloud One [s1].flac'
    answer(root, one)
    pl.pump(1.0)
    assert pl.songs() == []
    land(root, one)
    pl.pump(1.0)
    assert pl.songs() == [('set-songurl', one)]
    sock.close()


def test_the_app_may_rewrite_the_lines_after_those_taken_and_off_card_lines_are_passed_over(run):
    root, pl = run
    sock = catalogue(root)
    play_list(root, [SERVER + 1, SERVER + 2], 0)
    assert wait_for(root/'tmp/q2-navi.catplay')
    land(root, '/mnt/mmc/Music/a.flac', '/mnt/mmc/Music/b.mp3')
    answer(root, '#EXTM3U', '/tmp/elsewhere.flac', '/mnt/mmc/../etc/passwd', '/mnt/mmc/Music/a.flac', '/mnt/mmc/.navi/later.flac')
    pl.pump(1.0)
    assert pl.songs() == [('set-songurl', '/mnt/mmc/Music/a.flac')], 'the off-card lines passed over'
    (root/'tmp/navi.m3u').write_text('/tmp/elsewhere.flac\n/mnt/mmc/../etc/passwd\n/mnt/mmc/Music/a.flac\n/mnt/mmc/Music/b.mp3\n')
    pl.pump(0.6)
    pl.say('player-status', 'exit')
    pl.pump(1.0)
    assert pl.songs()[-1] == ('set-songurl', '/mnt/mmc/Music/b.mp3'), 'the line after those taken, rewritten'
    sock.close()


# ---- sources and audio focus (docs/playd.md#sources-and-audio-focus) ----

def api(root):
    a = Api(root)
    assert a.line() == 'Q2PLAY/1 ok'
    return a


def queue_at_42(root, pl):
    """songs 1 and 2 queued, song 2 playing 42 s in"""
    play_list(root, [1, 2], 1)
    pl.info = '900000|44100|200|42|FLAC|16'
    pl.pump(1.5)
    assert now(root, 0.6)['pos'] == '42000'


def test_a_source_plays_its_url_and_gives_the_queue_back_paused_where_it_was(run):
    root, pl = run
    queue_at_42(root, pl)
    a = api(root)
    a.say('source http://10.0.0.9:8200/22.mp3?id%3D7 title=Delta%20Dawn artist=Dee album=Phone')
    assert a.line() == 'ok'
    pl.pump()
    assert pl.got[-1] == ('set-nexturl', 'http://10.0.0.9:8200/22.mp3?id=7|ss=0|512|20|1|17|90'), 'the URL decoded, a cut'
    pl.say('player-nextstatus', 'exit')
    a.say('now')
    got = fields(a.line())
    assert (got['title'], got['artist'], got['album'], got['state'], got['id']) == ('Delta Dawn', 'Dee', 'Phone', '1', '0')
    a.say('next')
    assert a.line() == 'err next', 'a source is one URL'
    pl.pump(1.5)  # a status poll: 42 s in
    a.say('previous')
    assert a.line() == 'err previous', 'not a restart of the URL'
    a.say('focus')
    assert a.line() == 'focus source=1 held=1'
    b = api(root)
    b.say('focus')
    assert b.line() == 'focus source=1 held=0'
    b.say('focus release')
    assert b.line() == 'err focus release', 'only its holder gives it back'
    a.say('focus release')
    assert a.line() == 'ok'
    pl.pump()
    assert pl.names()[-1] == 'mcl-stop'
    a.say('now')
    got = fields(a.line())
    assert (got['title'], got['state'], got['pos'], got['len'], got['id']) == ('Beta', '2', '42', '200', '2'), 'paused, where it was'
    a.say('resume')
    assert a.line() == 'ok'
    pl.pump()
    assert pl.got[-1] == ('set-songurl', '/mnt/mmc/Music/b.mp3|ss=42|512|20|1|17|90'), 'from where it was put aside'


def test_a_source_that_plays_out_tells_its_holder_and_gives_the_queue_back(run):
    root, pl = run
    queue_at_42(root, pl)
    a = api(root)
    a.say('source https://radio.example/live')
    assert a.line() == 'ok'
    pl.pump()
    pl.say('player-nextstatus', 'exit')
    pl.pump()
    a.say('now')
    assert fields(a.line())['title'] == 'live', "no title: the URL's last part"
    pl.say('player-status', 'exit')
    assert a.line() == 'focus lost why=end'
    n = now(root)
    assert (n['title'], n['state'], n['pos']) == ('Beta', '2', '42000')
    assert pl.songs()[-1] == ('set-nexturl', 'https://radio.example/live'), 'the queue is not started again on its own'


def test_a_source_that_does_not_open_says_error(run):
    root, pl = run
    a = api(root)
    a.say('source http://h/x.flac')
    assert a.line() == 'ok'
    pl.pump()
    assert pl.got[-1] == ('set-songurl', 'http://h/x.flac|ss=0|1024|20|1|17|90'), 'nothing played: no cut'
    pl.say('player-status', 'error')
    assert a.line() == 'focus lost why=error'
    assert now(root)['state'] == '0', 'an empty queue comes back stopped'


def test_a_play_takes_the_focus_and_the_queue_put_aside_is_dropped(run):
    root, pl = run
    queue_at_42(root, pl)
    a = api(root)
    a.say('source http://h/x.mp3')
    assert a.line() == 'ok'
    play_list(root, [3], 0)
    assert a.line() == 'focus lost why=taken'
    pl.pump()
    assert pl.songs()[-1] == ('set-nexturl', '/mnt/mmc/Music/c%0x7dd.flac')
    a.say('focus')
    assert a.line() == 'focus source=0 held=0'
    a.say('focus release')
    assert a.line() == 'err focus release'
    assert now(root)['id'] == '3'


def test_another_source_takes_it_and_the_first_queue_still_comes_back(run):
    root, pl = run
    queue_at_42(root, pl)
    a, b = api(root), api(root)
    a.say('source http://h/a.mp3')
    assert a.line() == 'ok'
    b.say('source http://h/b.mp3')
    assert b.line() == 'ok'
    assert a.line() == 'focus lost why=taken'
    b.say('source http://h/c.mp3')
    assert b.line() == 'ok', 'its holder moves on with no word'
    b.say('focus release')
    assert b.line() == 'ok'
    n = now(root)
    assert (n['title'], n['state'], n['pos']) == ('Beta', '2', '42000')


def test_a_stop_ends_the_source_and_the_queue_comes_back_stopped(run):
    root, pl = run
    queue_at_42(root, pl)
    a = api(root)
    a.say('source http://h/a.mp3')
    assert a.line() == 'ok'
    fifo(root, 'stop')
    assert a.line() == 'focus lost why=stop'
    n = now(root)
    assert (n['title'], n['state'], n['pos'], n['id']) == ('Beta', '0', '0', '2')
    fifo(root, 'resume')
    pl.pump()
    assert pl.got[-1] == ('set-songurl', '/mnt/mmc/Music/b.mp3|ss=0|512|20|1|17|90')


def test_a_holder_that_goes_away_gives_the_queue_back(run):
    root, pl = run
    queue_at_42(root, pl)
    a = api(root)
    a.say('source http://h/a.mp3')
    assert a.line() == 'ok'
    a.f.close(), a.s.close()  # the file holds the socket open too
    n = now(root)
    assert (n['title'], n['state'], n['pos']) == ('Beta', '2', '42000')
    pl.pump()
    assert pl.names()[-1] == 'mcl-stop'


@pytest.mark.parametrize('pause', [True], indirect=True)
def test_the_socket_is_never_open_to_all_between_its_bind_and_its_chmod(run, pause):
    """perm/q2perm.h q2perm_bind: q2playd started under umask 0 and held after its bind (Q2PERM_BIND_PAUSE), its
    play.sock already owner-only there, then 0660"""
    root, _ = run
    sock = root/'run/vamp/play.sock'
    mode = pause.seen(sock)
    where = str(sock)
    api(root)  # its hello answered: listened on, past the chmod
    if not conformance.socket_mode_kept(sock.parent):
        pytest.skip(conformance.MODE_NOT_KEPT)
    assert mode & 0o077 == 0, f'{where} was {oct(mode)} between its bind and its chmod'
    assert stat.S_IMODE(sock.stat().st_mode) == 0o660


@pytest.mark.parametrize('pause', [True], indirect=True)
@pytest.mark.parametrize('rel', ['tmp/sock_play', 'tmp/q2player.push'])
def test_the_players_sockets_are_never_open_to_all_between_their_bind_and_their_chmod(run, pause, rel):
    """perm/q2perm.h q2perm_bind_private: q2playd started under umask 0 and held after each bind (Q2PERM_BIND_PAUSE),
    /tmp/sock_play and /tmp/q2player.push already owner-only there, then 0600"""
    root, _ = run
    sock = root/rel
    mode = pause.seen(sock)
    if not conformance.socket_mode_kept(sock.parent):
        pytest.skip(conformance.MODE_NOT_KEPT)
    assert mode & 0o077 == 0, f'{sock} was {oct(mode)} between its bind and its chmod'
    assert stat.S_IMODE(sock.stat().st_mode) == 0o600


def test_source_pcm_plays_the_fifo_the_holder_writes(run):
    """`source pcm` (q2tuner's receiver, docs/playd.md#a-pcm-source): q2playd's own FIFO, made at its start and the
    playback group's, sent to the player as the song; focus as for a URL"""
    root, pl = run
    fifo = root/'run/vamp/play.pcm'
    assert stat.S_ISFIFO(os.stat(fifo).st_mode) and stat.S_IMODE(os.stat(fifo).st_mode) == 0o660
    a = api(root)
    a.say('source pcm title=Radio')
    assert a.line() == 'ok'
    pl.pump()
    assert pl.got[-1] == ('set-songurl', f'{fifo}|ss=0|512|20|1|17|90')
    a.say('now')
    got = fields(a.line())
    assert (got['title'], got['state'], got['id']) == ('Radio', '1', '0')
    a.say('focus')
    assert a.line() == 'focus source=1 held=1'
    a.say('source pcmx')
    assert a.line() == 'err source', 'pcm alone names the FIFO'


def test_source_song_plays_a_library_song_s_clip_counting_and_showing_nothing(run):
    """Caller Ten's clip (patch/game_callerten.c clip_start: {mcl-stop}{set-songurl\\PATH|ss=S|...}, never through
    the queue): source song ID at=S plays the library's song from S seconds with audio focus, the queue put aside and
    given back as for a URL; now names no title, artist or album (the contest's answer, and nothing for a scrobble or
    a car), source=song; no play count however long it is heard"""
    root, pl = run
    card_in(root)
    queue_at_42(root, pl)
    a = api(root)
    a.say('source song 3 at=33')
    assert a.line() == 'ok'
    pl.pump()
    assert pl.got[-1] == ('set-nexturl', '/mnt/mmc/Music/c%0x7dd.flac|ss=33|1024|20|1|17|90'), 'its file from 33 s, a cut'
    pl.say('player-nextstatus', 'exit')
    a.say('now')
    got = fields(a.line())
    assert (got['title'], got['artist'], got['album'], got['state'], got['id'], got['source']) == ('', '', '', '1', '0', 'song'), got
    heard(root, pl, 62, range(33, 62))
    assert not (root/'mnt/mmc/.q2pod/ringnav-plays').exists(), 'a clip is no play'
    a.say('focus')
    assert a.line() == 'focus source=1 held=1'
    a.say('focus release')
    assert a.line() == 'ok'
    n = now(root)
    assert (n['title'], n['state'], n['pos']) == ('Beta', '2', '42000'), 'the queue back, paused where it was'
    a.say('source song 1')
    assert a.line() == 'ok'
    pl.pump()
    assert pl.got[-1][1].startswith('/mnt/mmc/Music/a.flac|ss=0|'), 'at= left out: from its start'


@pytest.mark.parametrize('prepare', [cue_rows])
def test_source_song_refuses_what_it_cannot_play_as_a_clip(run):
    """no such song, a server song with no offline copy, a CUE track (its span is not its file's) and a malformed line
    are err source with nothing taken; a server song's offline copy and a whole file with its length in time_end play"""
    root, pl = run
    catalogue(root, listening=False, copies={SERVER + 2: '/mnt/mmc/.navi/off/s2.flac'})
    a = api(root)
    for cmd in ('source song 99', f'source song {SERVER + 1}', 'source song 51', 'source song x', 'source song',
                'source song 1 at=-1', 'source song 1 at=x'):
        a.say(cmd)
        assert a.line() == 'err source', cmd
    a.say('focus')
    assert a.line() == 'focus source=0 held=0'
    a.say(f'source song {SERVER + 2} at=5')
    assert a.line() == 'ok'
    pl.pump()
    assert pl.got[-1][1].startswith('/mnt/mmc/.navi/off/s2.flac|ss=5|'), 'the offline copy'
    a.say('source song 53 at=4')
    assert a.line() == 'ok'
    pl.pump()
    assert pl.got[-1][1].startswith('/mnt/mmc/whole.flac|ss=4|'), 'a whole file'
    db = sqlite3.connect(root/'mnt/data/database.db')
    db.execute("insert into songtable values (60, '/mnt/mmc/Music/my song.flac', 'Mine', 'Me', 'M', 0, 0, 0)")
    db.commit()
    a.say('source song 60')
    assert a.line() == 'ok'
    pl.pump()
    assert pl.got[-1][1].startswith('/mnt/mmc/Music/my song.flac|ss=0|'), "a path's space, as the queue sends one"


@pytest.mark.parametrize('url', ['ftp://h/a.mp3', '/mnt/mmc/Music/a.flac', 'http://h/a%20b.mp3', 'http://h/a%7Cb.mp3', 'http://h/a%0Ab'])
def test_a_source_the_player_cannot_take_is_refused(run, url):
    root, pl = run
    a = api(root)
    a.say(f'source {url} title=X')
    assert a.line() == 'err source'
    a.say('focus')
    assert a.line() == 'focus source=0 held=0'


def test_q2play1_gives_the_position_in_seconds_and_the_now_file_in_ms(run):
    root, pl = run
    a = api(root)
    a.say('watch')
    assert a.line() == 'ok'
    play_list(root, [1], 0)
    pl.info = '900000|44100|200|42|FLAC|16'
    pl.pump(1.5)
    a.say('now')
    line = a.line()
    while not line.startswith('now ') or fields(line)['pos'] == '0':
        line = a.line()
    assert fields(line)['pos'] == '42', 'seconds, as docs/platform/playback.md says (q2scrobd counts them so)'
    assert now(root, 0.6)['pos'] == '42000', "the now file keeps the shim's milliseconds"


# ---- AirPlay's tap, the host's half (docs/playd.md#airplay) ----

import mmap  # noqa: E402
import struct  # noqa: E402
import threading  # noqa: E402

TAP_SIZE = 160 + 262144 * 4
OFF = {'want': 8, 'state': 16, 'spk': 124, 'beat': 136, 'status': 140, 'volume': 144, 'maxvol': 148, 'track': 152, 'spk_seq': 156}


class Tap:
    """the q2-airplay app's side of /tmp/q2cast: made whole and renamed in, beaten while self.beating"""
    def __init__(self, root, state=1):
        tmp = root/'tmp/q2cast.tmp'
        with open(tmp, 'wb') as f:
            f.write(struct.pack('<II', 0x31544351, TAP_SIZE) + bytes(TAP_SIZE - 8))
        os.rename(tmp, root/'tmp/q2cast')
        self.f = open(root/'tmp/q2cast', 'r+b')
        self.m = mmap.mmap(self.f.fileno(), TAP_SIZE)
        self.set('state', state)
        self.beating = True
        threading.Thread(target=self.beat, daemon=True).start()

    def set(self, k, v):
        self.m[OFF[k]:OFF[k] + 4] = struct.pack('<i' if k in ('state', 'spk', 'status', 'volume', 'maxvol') else '<I', v)

    def get(self, k):
        return struct.unpack('<i' if k in ('state', 'spk', 'status', 'volume', 'maxvol') else '<I', self.m[OFF[k]:OFF[k] + 4])[0]

    def beat(self):
        while True:
            if self.beating:
                self.set('want', (time.clock_gettime_ns(time.CLOCK_MONOTONIC) >> 20) & 0xffffffff)
            time.sleep(0.2)


def test_the_tap_is_told_what_plays_and_beaten(run):
    root, pl = run
    tap = Tap(root)
    play_list(root, [2], 0)
    pl.pump(1.6)
    beat = tap.get('beat')
    assert (tap.get('status'), tap.get('volume'), tap.get('maxvol')) == (2, -1, 80), 'playing; no speaker: -1, the Q2 heard'
    time.sleep(0.6)
    assert tap.get('beat') > beat > 0
    assert (root/'tmp/q2cast.track').read_text() == 'path=/mnt/mmc/Music/b.mp3\ntitle=Beta\nartist=Bob\nalbum=First\nlength=0\n'
    assert tap.get('track') == 1
    fifo(root, 'pause')
    time.sleep(0.6)
    assert tap.get('status') == 3 and tap.get('track') == 1, 'paused; the same song not written again'


def test_a_speaker_takes_the_volume_and_the_earphones_get_theirs_back(run):
    root, pl = run
    assert dac(root) == [(37, 37)]
    tap = Tap(root, state=2)
    time.sleep(1.5)
    assert now(root, 0)['volume'] == '35' and tap.get('volume') == 35, "no level from the app: AIRVOL's default"
    fifo(root, 'volume 90')
    time.sleep(0.6)
    assert tap.get('volume') == 90 and dac(root) == [(37, 37)], "Max Volume lifted, the DAC left at the earphones' level"
    time.sleep(2.5)
    cfg = (root/'mnt/data/config.ini').read_text()
    assert 'AIRVOL=90' in cfg and 'VOLUME=37\n' in cfg, "the speaker's saved as AIRVOL, the earphones' kept"
    tap.set('state', 0)
    time.sleep(0.8)
    assert now(root, 0)['volume'] == '37' and dac(root)[-1] == (37, 37) and tap.get('volume') == -1


def test_now_names_the_speaker_playing_as_now_playing_more_s_airplay_row(run):
    """patch/airplay.c airplay_more: the row's value is "AirPlay: <speaker>" once a speaker plays (the volume swapped
    to it, CAST_ON) and the app names it, else "AirPlay"; now's speaker= is that name, empty otherwise"""
    root, pl = run
    a = api(root)
    tap = Tap(root, state=1)
    tap.m[36:36 + 16] = b'Kitchen HomePod\0'
    time.sleep(1.5)
    a.say('now')
    assert fields(a.line())['speaker'] == '', 'connecting: no speaker yet'
    tap.set('state', 2)
    time.sleep(1.0)
    a.say('now')
    line = a.line()
    assert fields(line)['speaker'] == 'Kitchen HomePod' and line.endswith(' speaker=Kitchen%20HomePod'), line
    tap.m[36] = 0
    time.sleep(0.6)
    a.say('now')
    assert fields(a.line())['speaker'] == '', 'playing, unnamed: the row says AirPlay'
    tap.m[36:36 + 4] = b'Den\0'
    tap.set('state', 0)
    time.sleep(1.0)
    a.say('now')
    assert fields(a.line())['speaker'] == '', 'stopped'


@pytest.mark.parametrize('config', [CONFIG.replace('VOLUME=37', 'VOLUME=37\nBT_VOLUME=30')])
def test_an_output_change_under_a_speaker_gives_back_the_new_outputs_level(run, config):
    """patch/airplay.c air_volume: a headset connecting while a speaker plays leaves the speaker's level alone, and
    when the speaker stops the earphones' level is the output's now (BT_VOLUME), held to its device's limit, not the
    DAC's level the speaker started from"""
    root, pl = run
    (root/'mnt/data/q2-btvollimit').write_text(f'{A1} 25\n')
    tap = Tap(root, state=2)
    time.sleep(1.5)
    assert tap.get('volume') == 35
    fifo(root, f'output bluetooth dev={A1}')
    pl.pump()
    assert now(root, 0)['volume'] == '35', "the speaker's level, no headset limit on it"
    tap.set('state', 0)
    time.sleep(0.8)
    assert now(root, 0)['volume'] == '25', "Bluetooth's 30, pulled to the headset's 25, not the DAC's 37"
    fifo(root, 'output dac')
    pl.pump()
    assert now(root)['volume'] == '37', "the DAC's level back"


def test_a_speaker_over_bluetooth_keeps_the_headset_s_level_and_leaves_the_dac(run):
    """AirPlay's speaker while the output is Bluetooth: the headset's level is BT_VOLUME's, kept and given back, and
    neither VOLUME (the DAC's) nor the DAC itself is touched"""
    root, pl = run
    fifo(root, 'output bluetooth')
    pl.pump()
    fifo(root, 'volume 20')
    pl.pump()
    before = dac(root)
    tap = Tap(root, state=2)
    time.sleep(1.5)
    assert tap.get('volume') == 35
    tap.set('state', 0)
    time.sleep(0.8)
    pl.pump()
    cfg = (root/'mnt/data/config.ini').read_text()
    assert now(root, 0)['volume'] == '20' and dac(root) == before, (now(root, 0)['volume'], dac(root), before)
    assert 'BT_VOLUME=20' in cfg and 'VOLUME=37' in cfg.replace('BT_VOLUME', ''), cfg
    assert pl.got[-1] == ('mcl-setvol', str(100 << 8 | 100)), "the headset's level, the player at unity"


def test_the_speaker_s_own_level_is_taken_and_a_stale_beat_lets_go(run):
    root, pl = run
    tap = Tap(root)
    tap.set('spk', 60), tap.set('spk_seq', 1), tap.set('state', 2)
    time.sleep(1.5)
    assert now(root, 0)['volume'] == '60'
    tap.set('spk', 20), tap.set('spk_seq', 2)
    time.sleep(0.8)
    assert now(root, 0)['volume'] == '20', 'a reconnect: the speaker says again'
    tap.beating = False
    time.sleep(2.2)
    assert now(root, 0)['volume'] == '37' and tap.get('volume') == -1, 'the app gone: the earphones back within 1.5 s'


def test_the_tap_s_layout_is_peq_h_s():
    def fields(text):
        body = text[:text.index('} cast_tap;')]
        body = body[body.rindex('typedef struct {'):]
        body = re.sub(r'/\*.*?\*/', '', body, flags=re.S)
        return re.findall(r'(\w+)(?:\[[^\]]*\])*\s*(?=[,;])', body)
    peq, ours = (ROOT/'patch/peq.h').read_text(), SOURCE.read_text()
    assert fields(ours) == fields(peq) and len(fields(peq)) > 20
    for name in ('CAST_MAGIC', 'CAST_RING', 'CAST_STALE'):
        assert re.search(rf'#define {name} (\w+)', ours).group(1) == re.search(rf'#define {name} (\w+)', peq).group(1), name


# ---- Car Remote's fields (docs/playd.md#what-it-talks-to): what coda-rc reads of the now and queue files ----

def queue_file(root, wait=1.0):
    time.sleep(wait)  # written with the now file, at most every NOW_EVERY_MS
    lines = (root/'tmp/coda-rc.queue').read_text().splitlines()
    return tuple(map(int, lines[0].split())), lines[1:]


def send(root, *lines):
    """FIFO lines with seqs of their own ("<seq> <verb>"), as coda-rc numbers its commands"""
    fd = os.open(root/'tmp/coda-rc.cmdq', os.O_WRONLY | os.O_NONBLOCK)
    for line in lines:
        os.write(fd, f'{line}\n'.encode())
    os.close(fd)


def test_the_now_file_s_seq_moves_with_each_change_and_carries_car_remote_s_fields(run):
    """coda-rc reads Now Playing again only when seq= moved (coda_rc.c np_read), so q2playd writes it first, as demo's
    shim does (coda_rc_shim.c cr_now), with the queue's place and length, its generation and list, the modes, the
    path and hearts (the stars, 0 for none)"""
    root, pl = run
    play_list(root, [1, 2, 3], 1)
    pl.pump()
    text = (root/'tmp/coda-rc.now').read_text()
    a = now(root)
    assert text.startswith('seq='), text
    assert (a['qpos'], a['qlen'], a['shuffle'], a['repeat'], a['hearts']) == ('1', '3', '0', '0', '0'), a
    assert a['path'] == '/mnt/mmc/Music/b.mp3' and a['qgen'] == str(queue_file(root)[0][0]), a
    assert now(root)['seq'] == a['seq'], 'nothing changed: the same seq'
    fifo(root, 'next')
    pl.pump()
    b = now(root)
    assert int(b['seq']) > int(a['seq']) and b['qpos'] == '2' and b['id'] == '3', b
    assert b['qlist'] == a['qlist'], 'a next is the same queue'
    play_list(root, [5, 1], 0)
    pl.pump()
    assert now(root)['qlist'] != a['qlist'], 'a new play is another queue'


def test_the_queue_file_lists_the_play_order_from_the_song_playing(run):
    """coda_rc_shim.c cr_queue: "gen place lines", then a song's library id a line, in the order it plays (a shuffle's
    too), rewritten with gen moved only when it changes; coda-rc's GetQueue reads it (coda_rc_lib.c)"""
    root, pl = run
    play_list(root, [1, 2, 3, 5], 2, shuffle=1)
    pl.pump()
    (gen, place, lines), ids = queue_file(root)
    assert (place, lines, ids[0], sorted(ids)) == (0, 4, '3', ['1', '2', '3', '5']), (gen, place, ids)
    fifo(root, 'next')
    pl.pump()
    (gen2, place2, _), ids2 = queue_file(root)
    assert (gen2, place2, ids2) == (gen + 1, 1, ids), (gen2, place2, ids2)
    pl.info = '900000|44100|200|12|FLAC|16'
    pl.pump(1.5)  # the position moves; the queue does not
    assert queue_file(root)[0] == (gen2, 1, 4)


def test_a_jump_plays_that_line_of_the_queue_and_a_stale_one_is_refused(run):
    """coda_rc.c queue_item sends "jump INDEX ID" for a row of GetQueue's list; the song plays if that line still holds
    it, else the answer is 3, as the shim's cr_jump gives (the phone's queue is stale)"""
    root, pl = run
    play_list(root, [1, 2, 3], 0)
    pl.pump()
    queue_file(root)  # the lines the phone was given
    send(root, '40 jump 2 3')
    pl.pump()
    assert wait_for_value(lambda: acks(root)[:1], [(40, 0)]), acks(root)
    assert pl.songs()[-1][1] == '/mnt/mmc/Music/c%0x7dd.flac' and now(root)['qpos'] == '2'
    send(root, '41 jump 1 5', '42 jump 7 1')
    assert wait_for_value(lambda: acks(root)[:2], [(42, 3), (41, 3)]), acks(root)
    send(root, '43 pause')
    pl.pump()
    send(root, '44 jump 2 3')  # the one playing, paused: it plays on where it was
    pl.pump()
    assert wait_for_value(lambda: acks(root)[:1], [(44, 0)]) and pl.names()[-1] == 'mcl-play', pl.got[-3:]


# ---- Play Next and Play Last (q2ui's hold menu: ui/player.c player_enqueue, the shim's "queue next|last N") ----

def enqueue(root, ids, where, seq):
    (root/'tmp/coda-rc.list').write_text(''.join(f'{i}\n' for i in ids))
    send(root, f'{seq} queue {where} {len(ids)}')


def test_play_next_goes_after_the_song_playing_and_play_last_after_playing_next(run):
    """library_pages.c queue_apply, playback.c playback_queue_insert: the list's ids inserted after the song playing
    (next) or after Playing Next's songs (last), the song playing left alone"""
    root, pl = run
    play_list(root, [1, 2, 3], 0)
    pl.pump()
    enqueue(root, [5], 'next', 50)
    assert wait_for_value(lambda: acks(root)[:1], [(50, 0)]), acks(root)
    enqueue(root, [6], 'last', 51)
    assert wait_for_value(lambda: acks(root)[:1], [(51, 0)]), acks(root)
    assert [s for _, s in pl.songs()] == ['/mnt/mmc/Music/a.flac'], 'the song playing goes on'
    for _ in range(4):
        pl.say('player-status', 'exit')
        pl.pump()
    assert [s for _, s in pl.songs()] == ['/mnt/mmc/Music/a.flac', '/mnt/mmc/Music/e.dsf', '/mnt/mmc/Music/f.flac',
                                          '/mnt/mmc/Music/b.mp3', '/mnt/mmc/Music/c%0x7dd.flac'], pl.songs()
    assert queue_file(root)[1] == ['1', '5', '6', '2', '3']


def test_play_last_with_nothing_queued_loads_the_songs_without_playing(run):
    """queue_apply with no queue: mclLoadPlayList(add, 0, ...), loaded and not started"""
    root, pl = run
    enqueue(root, [2, 3], 'last', 60)
    assert wait_for_value(lambda: acks(root)[:1], [(60, 0)]), acks(root)
    pl.pump()
    n = now(root)
    assert pl.songs() == [] and n['state'] == '0' and n['qlen'] == '2', (pl.got, n)
    send(root, '61 resume')
    pl.pump()
    assert pl.songs() == [('set-songurl', '/mnt/mmc/Music/b.mp3')]


def test_play_next_into_a_shuffle_comes_next_in_its_order(run):
    root, pl = run
    play_list(root, [1, 2, 3], 1, shuffle=1)
    pl.pump()
    enqueue(root, [6], 'next', 70)
    assert wait_for_value(lambda: acks(root)[:1], [(70, 0)]), acks(root)
    pl.say('player-status', 'exit')
    pl.pump()
    assert pl.songs()[-1][1] == '/mnt/mmc/Music/f.flac', pl.songs()


# ---- the play mode (docs/playd.md#the-play-mode): stock's [PLAYSET] PLAYMODE, Now Playing's [IPOD] NPSHUFONE, NPREPOFF ----

def ini(root):
    out, sec = {}, ''
    for line in (root/'mnt/data/config.ini').read_text().splitlines():
        if line.startswith('['):
            sec = line.strip('[]')
        elif '=' in line:
            out[f'{sec}.{line.split("=", 1)[0]}'] = line.split('=', 1)[1]
    return out


@pytest.mark.parametrize('config', [CONFIG.replace('[PLAYSET]\n', '[PLAYSET]\nPLAYMODE=1\n')])
def test_repeat_one_plays_the_song_again_at_its_end_and_next_still_moves_on(run):
    root, pl = run
    play_list(root, [1, 2], 0)
    pl.pump()
    pl.say('player-status', 'exit')
    pl.pump()
    assert [s for _, s in pl.songs()] == ['/mnt/mmc/Music/a.flac', '/mnt/mmc/Music/a.flac'], pl.songs()
    assert now(root)['repeat'] == '1'
    fifo(root, 'next')
    pl.pump()
    assert pl.songs()[-1][1] == '/mnt/mmc/Music/b.mp3'


@pytest.mark.parametrize('config', [CONFIG.replace('[PLAYSET]\n', '[PLAYSET]\nPLAYMODE=3\n')])
def test_repeat_all_plays_the_queue_again_from_its_first_song(run):
    root, pl = run
    play_list(root, [1, 2], 0)
    pl.pump()
    for _ in range(2):
        pl.say('player-status', 'exit')
        pl.pump()
    assert [s for _, s in pl.songs()] == ['/mnt/mmc/Music/a.flac', '/mnt/mmc/Music/b.mp3', '/mnt/mmc/Music/a.flac'], pl.songs()
    assert now(root)['repeat'] == '2' and now(root, 0)['state'] == '1'


def test_set_mode_saves_stock_s_keys_as_now_playing_s_two_controls_do(run):
    """Car Remote's "mode SHUFFLE REPEAT" (-1 leaves one; repeat 0 Off, 1 One, 2 All) as np_bar.c np_mode_set: Repeat
    One plays as stock's 1 whatever shuffle says (NPSHUFONE keeps it), shuffle with Off or All as 2 (NPREPOFF says
    which), All alone as 3, neither as 0"""
    root, pl = run
    play_list(root, [1, 2, 3], 0)
    pl.pump()
    steps = [('mode -1 2', '3', '0', '2'), ('mode 1 -1', '2', '1', '2'), ('mode -1 0', '2', '1', '0'),
             ('mode -1 1', '1', '1', '1'), ('mode 0 0', '0', '0', '0')]
    for k, (verb, playmode, shuffle, repeat) in enumerate(steps):
        send(root, f'{80 + k} {verb}')
        assert wait_for_value(lambda: acks(root)[:1], [(80 + k, 0)]), (verb, acks(root))
        n = now(root)
        assert (ini(root).get('PLAYSET.PLAYMODE'), n['shuffle'], n['repeat']) == (playmode, shuffle, repeat), (verb, ini(root), n)
    c = ini(root)
    assert (c['IPOD.NPSHUFONE'], c['IPOD.NPREPOFF']) == ('0', '1'), c
    send(root, '90 mode 2 0', '91 mode -1 3')
    assert wait_for_value(lambda: acks(root)[:2], [(91, 1), (90, 1)]), acks(root)


def test_q2play_queue_next_and_last_take_their_ids_on_the_socket(run):
    """Q2PLAY/1's Play Next and Play Last: the FIFO's queue next|last with the N ids on the lines after it"""
    root, pl = run
    a = api(root)
    a.say('play 0 0 3')
    for i in (1, 2, 3):
        a.say(str(i))
    assert a.line() == 'ok'
    pl.pump()
    a.say('queue next 2')
    a.say('5')
    a.say('6')
    assert a.line() == 'ok'
    a.say('queue last 1')
    a.say('2')
    assert a.line() == 'ok'
    assert wait_for_value(lambda: queue_file(root)[1], ['1', '5', '6', '2', '2', '3']), queue_file(root)
    assert [s for _, s in pl.songs()] == ['/mnt/mmc/Music/a.flac'], 'the song playing goes on'
    a.say('queue next 0')
    assert a.line() == 'err queue next 0'
    a.say('queue soon 1')
    assert a.line() == 'err queue soon 1'
    a.say('source http://192.0.2.1/a.flac')
    assert a.line() == 'ok'
    a.say('queue last 1')
    a.say('3')
    assert a.line() == 'err queue', 'a source keeps its own queue'


# ---- Up Next (docs/playd.md#up-next, patch/upnext.c) ----

def listing(a, frm=0, n=500):
    a.say(f'queue list {frm} {n}')
    head = a.line()
    assert head.startswith('queue at='), head
    got = dict(w.split('=') for w in head.split()[1:])
    songs = []
    while (line := a.line()) != 'ok':
        songs.append(int(line.split('id=')[1]))
    return int(got['at']), int(got['next']), songs


def test_up_next_lists_playing_next_apart_and_a_song_played_from_it_leaves_it(run):
    """playback.c's pending list: Play Next and Play Last's songs right after the song playing, at most 64; a song's end
    or Next playing its first takes it off; Previous ends it with its songs where they stand"""
    root, pl = run
    a = api(root)
    a.say('play 0 0 3'), [a.say(str(i)) for i in (1, 2, 3)]
    assert a.line() == 'ok'
    a.say('queue last 1'), a.say('5')
    assert a.line() == 'ok'
    a.say('queue next 1'), a.say('6')
    assert a.line() == 'ok'
    assert listing(a) == (0, 2, [1, 6, 5, 2, 3])
    pl.pump()
    pl.say('player-status', 'exit')
    pl.pump()
    assert listing(a) == (1, 1, [1, 6, 5, 2, 3]), 'the end played Playing Next\'s first'
    a.say('next'), a.line()
    assert listing(a) == (2, 0, [1, 6, 5, 2, 3])
    a.say('queue next 2'), a.say('1'), a.say('2')
    assert a.line() == 'ok'
    a.say('previous'), a.line()
    assert listing(a)[:2] == (1, 0), 'Previous ends it'
    a.say(f'queue next {PEND + 1}')
    for _ in range(PEND + 1):
        a.say('3')
    assert a.line() == 'ok'
    assert listing(a)[1] == PEND, 'at most 64'
    a.say('queue last 1'), a.say('6')
    assert a.line() == 'ok'
    at, k, songs = listing(a)
    assert songs[-1] == 6 and k == PEND, 'the list full: Play Last at the end'


PEND = 64


def test_up_next_moves_a_playing_next_song_and_the_ones_between_take_a_step(run):
    """playback_next_move: the entry from FROM to TO, the songs between shifting by one (not swapped)"""
    root, pl = run
    a = api(root)
    a.say('play 0 0 1'), a.say('1')
    assert a.line() == 'ok'
    a.say('queue last 4'), [a.say(str(i)) for i in (2, 3, 5, 6)]
    assert a.line() == 'ok'
    a.say('queue move 3 0')
    assert a.line() == 'ok'
    assert listing(a) == (0, 4, [1, 6, 2, 3, 5])
    a.say('queue move 0 2')
    assert a.line() == 'ok'
    assert listing(a) == (0, 4, [1, 2, 3, 6, 5])


def test_up_next_play_under_shuffle_moves_the_song_after_the_one_playing(run):
    """a row pressed under Shuffle (ringnav_start_queue through Play Next's path): its entry moves to the place after the
    one playing and plays, the songs it jumped still to come; a played row above plays again the same way; in order
    the queue plays on from it"""
    root, pl = run
    a = api(root)
    a.say('play 0 1 5'), [a.say(str(i)) for i in (1, 2, 3, 5, 6)]
    assert a.line() == 'ok'
    pl.pump()
    at, _, order = listing(a)
    a.say('queue play 3')
    assert a.line() == 'ok'
    want = [order[0], order[3], order[1], order[2], order[4]]
    assert listing(a) == (1, 0, want), order
    a.say('queue play 0')
    assert a.line() == 'ok'
    assert listing(a) == (1, 0, [want[1], want[0], want[2], want[3], want[4]]), 'a played row: after the one playing'
    a.say('mode 0 -1'), a.line()
    a.say('play 0 0 4'), [a.say(str(i)) for i in (1, 2, 3, 5)]
    assert a.line() == 'ok'
    a.say('queue play 2')
    assert a.line() == 'ok'
    assert listing(a) == (2, 0, [1, 2, 3, 5]), 'in order: the cursor to it'
    pl.pump()
    assert pl.songs()[-1][1] == '/mnt/mmc/Music/c%0x7dd.flac'


def test_up_next_refuses_with_a_source_and_nothing_to_play_to(run):
    root, pl = run
    a = api(root)
    a.say('play 0 0 2'), a.say('1'), a.say('2')
    assert a.line() == 'ok'
    jack(root, 0)
    a.say('queue play 1')
    assert a.line() == 'err nooutput'
    jack(root, 1)
    a.say('source http://192.0.2.1/a.flac')
    assert a.line() == 'ok'
    for verb in ('queue list 0 5', 'queue play 0', 'queue clear', 'queue remove 1', 'queue move 0 0'):
        a.say(verb)
        assert a.line() == f'err {verb}', verb


def rows(a, frm=0, n=500):
    """queue list's head fields, and each row's fields"""
    a.say(f'queue list {frm} {n}')
    head = a.line()
    assert head.startswith('queue at='), head
    got = dict(w.split('=', 1) for w in head.split()[1:])
    songs = []
    while (line := a.line()) != 'ok':
        assert line.startswith('song '), line
        songs.append(dict(w.split('=', 1) for w in line.split()[1:]))
    return got, songs


def test_up_next_head_says_where_the_queue_came_from_as_the_play_named_it(run):
    """un_source_take's "From <source>": play's from=KIND:NAME, the name percent-encoded, comes back in queue list's
    head until another queue; a play that named none, a refused play's, Play Next into nothing and a source given back"""
    root, pl = run
    a = api(root)
    a.say('play 0 0 2 from=album:Abbey%20Road%3D1'), a.say('1'), a.say('2')
    assert a.line() == 'ok'
    assert rows(a)[0]['from'] == 'album:Abbey%20Road%3D1'
    a.say('queue next 1'), a.say('3')
    assert a.line() == 'ok'
    assert rows(a)[0]['from'] == 'album:Abbey%20Road%3D1', 'Play Next keeps the source'
    jack(root, 0)
    a.say('play 0 0 1 from=playlist:Gym'), a.say('5')
    assert a.line() == 'err nooutput'
    jack(root, 1)
    assert rows(a)[0]['from'] == 'album:Abbey%20Road%3D1', 'a refused play changes nothing'
    a.say('source http://192.0.2.1/a.flac')
    assert a.line() == 'ok'
    a.say('focus release')
    assert a.line() == 'ok'
    assert rows(a)[0]['from'] == 'album:Abbey%20Road%3D1', 'the queue given back with its source'
    a.say('play 0 0 1'), a.say('5')
    assert a.line() == 'ok'
    assert rows(a)[0]['from'] == '', 'a play naming none'
    a.say('play 0 0 1 from=search:'), a.say('6')
    assert a.line() == 'ok'
    assert rows(a)[0]['from'] == 'search:'
    for bad in ('from=Album:x', 'from=album', 'from=:x', 'from=abcdefghijklmnop:x'):
        a.say(f'play 0 0 1 {bad}')
        assert a.line() == 'err play', bad
    assert rows(a)[0]['from'] == 'search:'
    play_list(root, [1, 2], 0)
    assert wait_for_value(lambda: rows(a)[0]['total'], '2')
    assert rows(a)[0]['from'] == '', 'a command-queue play names none'


def test_up_next_lists_the_queue_s_start_again_after_its_end_under_repeat_all(run):
    """plain_upcoming under Repeat All: after the last place the places from the first to the one playing again, each
    with its real place and again=1; in order only (a shuffle's next pass is drawn at the end), not under Off"""
    root, pl = run
    a = api(root)
    a.say('mode 0 2'), a.line()
    a.say('play 1 0 4'), [a.say(str(i)) for i in (1, 2, 3, 5)]
    assert a.line() == 'ok'
    head, songs = rows(a)
    assert (head['at'], head['total'], head['wrap']) == ('1', '4', '1')
    assert [(s['pos'], s['id'], s.get('again')) for s in songs] == [
        ('0', '1', None), ('1', '2', None), ('2', '3', None), ('3', '5', None), ('0', '1', '1'), ('1', '2', '1')]
    assert [(s['pos'], s.get('again')) for s in rows(a, 3, 2)[1]] == [('3', None), ('0', '1')]
    assert rows(a, 6, 5)[1] == [], 'one lap'
    a.say('queue play 0')
    assert a.line() == 'ok'
    assert rows(a)[0]['at'] == '0', 'a wrapped row plays its place'
    a.say('mode 0 0'), a.line()
    head, songs = rows(a)
    assert head['wrap'] == '0' and len(songs) == 4 and not any('again' in s for s in songs)
    a.say('mode 0 2'), a.line()
    a.say('play 0 1 4'), [a.say(str(i)) for i in (1, 2, 3, 5)]
    assert a.line() == 'ok'
    head, songs = rows(a)
    assert head['wrap'] == '0' and len(songs) == 4, 'a shuffle lists no lap'


def test_q2play_mode_is_the_fifo_s_and_now_has_shuffle_and_repeat_after_the_id(run):
    """Q2PLAY/1 mode SHUFFLE REPEAT as the FIFO's (-1 leaves either), and now's shuffle= and repeat= as the now file's"""
    root, pl = run
    a = api(root)
    a.say('play 0 0 3')
    for i in (1, 2, 3):
        a.say(str(i))
    assert a.line() == 'ok'
    a.say('now')
    assert ' id=1 shuffle=0 repeat=0 wait=' in a.line()
    for verb, want in (('mode -1 2', ' shuffle=0 repeat=2'), ('mode 1 -1', ' shuffle=1 repeat=2'), ('mode -1 1', ' shuffle=1 repeat=1')):
        a.say(verb)
        assert a.line() == 'ok'
        a.say('now')
        line = a.line()
        assert want + ' wait=' in line, (verb, line)
        n = now(root)
        assert ' shuffle=%s repeat=%s' % (n['shuffle'], n['repeat']) == want, (verb, n)
    assert ini(root).get('PLAYSET.PLAYMODE') == '1'
    a.say('mode 2 0')
    assert a.line() == 'err mode 2 0'


def test_q2play_play_takes_as_many_ids_as_the_fifo(run):
    """QUEUE_MAX, 20000: q2ui's PLAY_MAX, as the FIFO's list file"""
    root, pl = run
    a = api(root)
    a.say('play 0 0 20001')
    assert a.line() == 'err play'
    a.say('play 19999 0 20000')
    a.f.write(''.join(f'{1 + i % 3}\n' for i in range(20000)))
    a.f.flush()
    assert a.line() == 'ok'
    assert wait_for_value(lambda: now(root).get('qlen'), '5000'), 'the queue past QUEUE_LISTED listed as its 5000'


def test_shuffle_turned_on_keeps_the_song_playing_first_and_off_gives_the_order_back(run):
    root, pl = run
    play_list(root, [1, 2, 3, 5, 6], 1)
    pl.pump()
    send(root, '95 mode 1 -1')
    assert wait_for_value(lambda: acks(root)[:1], [(95, 0)])
    (_, place, _), ids = queue_file(root)
    assert (place, ids[0], sorted(ids)) == (0, '2', ['1', '2', '3', '5', '6']), (place, ids)  # the song playing first, the rest drawn
    assert pl.songs() == [('set-songurl', '/mnt/mmc/Music/b.mp3')], 'it plays on'
    send(root, '96 mode 0 -1')
    assert wait_for_value(lambda: acks(root)[:1], [(96, 0)])
    (_, place, _), ids = queue_file(root)
    assert (ids, place) == (['1', '2', '3', '5', '6'], 1), (ids, place)


# ---- ratings and likes (docs/playd.md#ratings-and-likes) ----

RATE_LAYOUT = 0x48415356


def listen_key(path):
    """patch/nav/chapters_streams_folders.c listen_key: the path's FNV-1a and coverflow.c fnv's separator, never 0"""
    h = 2166136261
    for b in path.encode():
        h = ((h ^ b) * 16777619) & 0xffffffff
    h = (h * 16777619) & 0xffffffff
    return h or 1


def rate_words(root):
    data = (root/'mnt/data/ringnav-ratings').read_bytes()
    return list(struct.unpack(f'<{len(data) // 4}I', data))


def rate_find(words, key):
    """patch/ratings.c rate_slot's probe over a laid-out table: the key's stars, 0 for none"""
    m = len(words) - 2
    k = (((key >> 3) * 2654435761) & 0xffffffff) % m
    for _ in range(m):
        if not words[k]:
            return 0
        if words[k] != 7 and (words[k] ^ key) < 8:
            return words[k] & 7
        k = (k + 1) % m
    return 0


def laid_out(cap, ratings):
    """a table as today's Vamp writes it (ratings.c rate_io): cap words, each (key, stars) at its probe, the trailer"""
    t, m = [0] * cap, cap - 2
    for key, n in ratings:
        k = (((key >> 3) * 2654435761) & 0xffffffff) % m
        while t[k]:
            k = (k + 1) % m
        t[k] = (key & ~7 & 0xffffffff) | n
    t[m], t[m + 1] = RATE_LAYOUT, len(ratings) << 3 | 6
    return struct.pack(f'<{cap}I', *t)


def test_rate_keeps_the_playing_song_s_stars_in_today_s_table_and_the_now_file_shows_them(run):
    """ratings.c rate_keep / rate_io: listen_key with its low 3 bits the stars, a 4096-word table laid out by its hash
    with the layout mark and the slots in use last; the shim's hearts= the stars (cr_hearts), 0 for none"""
    root, pl = run
    play_list(root, [1, 2], 0)
    pl.pump()
    assert now(root)['hearts'] == '0', 'a song with no stars'
    send(root, '80 rate 4 1')
    assert wait_for_value(lambda: acks(root)[:1], [(80, 0)]), acks(root)
    w = rate_words(root)
    assert len(w) == 4096 and w[4094] == RATE_LAYOUT and w[4095] == (1 << 3 | 6), (len(w), w[-2:])
    assert rate_find(w, listen_key('/mnt/mmc/Music/a.flac')) == 4
    assert now(root)['hearts'] == '4'
    send(root, '81 rate 3 2')
    assert wait_for_value(lambda: acks(root)[:1], [(81, 3)]), 'not the song playing: the shim\'s 3'
    send(root, '82 rate 6 1')
    assert wait_for_value(lambda: acks(root)[:1], [(82, 1)]), 'past five: refused'
    send(root, '83 rate 0 1')
    assert wait_for_value(lambda: acks(root)[:1], [(83, 0)])
    w = rate_words(root)
    assert rate_find(w, listen_key('/mnt/mmc/Music/a.flac')) == 0 and 7 in w, 'taken out: its slot RATE_GONE'
    assert now(root)['hearts'] == '0'
    fifo(root, 'next')
    pl.pump()
    send(root, '84 rate 5 2')
    assert wait_for_value(lambda: acks(root)[:1], [(84, 0)])
    w = rate_words(root)
    assert w[4095] == (2 << 3 | 6), 'the gone slot still counts as in use, as rate_keep counts it'
    assert rate_find(w, listen_key('/mnt/mmc/Music/b.mp3')) == 5


def test_a_table_today_s_vamp_wrote_is_read_as_it_is_and_an_older_one_kept_beside(run):
    """ratings.c rates(): a laid-out file as it is; one from before the hashing (ratings from the first slot, 16 KB)
    laid out at its first use and kept once as ringnav-ratings.v1"""
    root, pl = run
    old = struct.pack('<4096I', (listen_key('/mnt/mmc/Music/b.mp3') & ~7 & 0xffffffff) | 3, *[0] * 4095)
    (root/'mnt/data/ringnav-ratings').write_bytes(old)
    play_list(root, [1, 2], 1)
    pl.pump()
    assert now(root)['hearts'] == '3', 'the older file\'s stars'
    send(root, '85 rate 2 2')
    assert wait_for_value(lambda: acks(root)[:1], [(85, 0)])
    assert (root/'mnt/data/ringnav-ratings.v1').read_bytes() == old
    w = rate_words(root)
    assert w[4094] == RATE_LAYOUT and rate_find(w, listen_key('/mnt/mmc/Music/b.mp3')) == 2


def test_a_laid_out_table_is_read_as_is_and_grows_past_three_quarters(run):
    """ratings.c rate_slot/rate_grow: a new rating past three quarters of the slots in use doubles the table"""
    root, pl = run
    a = listen_key('/mnt/mmc/Music/a.flac')
    filler = [(((i + 1) << 3) & 0xffffffff, 1) for i in range(3068)] + [(a, 2)]
    (root/'mnt/data/ringnav-ratings').write_bytes(laid_out(4096, filler))
    play_list(root, [1, 2], 0)
    pl.pump()
    assert now(root)['hearts'] == '2', 'read as it is'
    fifo(root, 'next')
    pl.pump()
    send(root, '86 rate 4 2')
    assert wait_for_value(lambda: acks(root)[:1], [(86, 0)])
    w = rate_words(root)
    assert len(w) == 8192 and w[8191] >> 3 == 3070, (len(w), w[-1] >> 3)
    assert rate_find(w, a) == 2 and rate_find(w, listen_key('/mnt/mmc/Music/b.mp3')) == 4


def test_a_full_table_refuses_a_new_song_and_keeps_a_kept_one_s_change(run):
    """at RATE_SLOTS (16384 words, 12285 ratings) a new song's rating is refused and nothing written"""
    root, pl = run
    a = listen_key('/mnt/mmc/Music/a.flac')
    full = laid_out(16384, [(((i + 1) << 3) & 0xffffffff, 1) for i in range(12284)] + [(a, 2)])
    (root/'mnt/data/ringnav-ratings').write_bytes(full)
    play_list(root, [2, 1], 0)
    pl.pump()
    send(root, '87 rate 4 2')
    assert wait_for_value(lambda: acks(root)[:1], [(87, 1)]), 'Ratings are full'
    assert (root/'mnt/data/ringnav-ratings').read_bytes() == full
    fifo(root, 'next')
    pl.pump()
    send(root, '88 rate 5 1')
    assert wait_for_value(lambda: acks(root)[:1], [(88, 0)]), 'a kept song\'s can still change'
    assert rate_find(rate_words(root), a) == 5


def test_a_server_song_by_its_offline_copy_is_rated_under_its_server_row(run):
    """catalogue.c catalogue_song_key: a server song playing from its copy keeps its stars under its row's fileurl"""
    root, pl = run
    sock = catalogue(root, copies={SERVER + 1: COPY1})
    (root/'tmp/q2-navi.state').write_text('status=idle\nserver=down\n')
    play_list(root, [SERVER + 1, 2], 0)
    pl.pump(1.0)
    assert pl.songs() == [('set-songurl', COPY1)]
    send(root, f'89 rate 3 {SERVER + 1}')
    assert wait_for_value(lambda: acks(root)[:1], [(89, 0)])
    w = rate_words(root)
    assert rate_find(w, listen_key('/mnt/mmc/.navi/cat/al1/s1.flac')) == 3 and rate_find(w, listen_key(COPY1)) == 0
    sock.close()


def likes(root):
    db = sqlite3.connect(root/'mnt/data/vamp/likes.db')
    try:
        return sorted(r[0] for r in db.execute('select fileurl from myfav'))
    finally:
        db.close()


def test_like_flips_the_heart_apart_from_the_stars(run):
    """the pin's shim (9af5a6f5 coda_rc_shim.c "like ID", ratings.c rate_now_like): the like flipped, the stars left
    alone; liked= in the now file after hearts=; 3 when the id is not the song playing"""
    root, pl = run
    play_list(root, [1, 2], 0)
    pl.pump()
    send(root, '90 rate 2 1')
    assert wait_for_value(lambda: acks(root)[:1], [(90, 0)])
    assert now(root)['liked'] == '0'
    send(root, '91 like 1')
    assert wait_for_value(lambda: acks(root)[:1], [(91, 0)])
    assert likes(root) == ['/mnt/mmc/Music/a.flac']
    n = now(root)
    assert (n['liked'], n['hearts']) == ('1', '2'), n
    send(root, '92 like 2')
    assert wait_for_value(lambda: acks(root)[:1], [(92, 3)])
    send(root, '93 like 1')
    assert wait_for_value(lambda: acks(root)[:1], [(93, 0)])
    assert likes(root) == [] and now(root)['liked'] == '0'
    text = (root/'tmp/coda-rc.now').read_text()
    assert text.index('\nhearts=') < text.index('\nliked='), text


def test_stock_s_favorites_are_the_likes_and_an_unlike_takes_one_out_of_them(run):
    """a switch either way loses nothing: stock's and today's Vamp's My Fav (database.db's myfav) are the likes at the
    start, and an unlike under VampOS takes the song out of it too"""
    root, pl = run
    stock_myfav(root, ['/mnt/mmc/Music/b.mp3'])
    play_list(root, [2, 1], 0)
    pl.pump()
    assert now(root)['liked'] == '0', 'myfav made after the start: taken at the next one'
    send(root, '94 like 2')
    assert wait_for_value(lambda: acks(root)[:1], [(94, 0)])
    assert now(root)['liked'] == '1' and [f[0] for f in stock_favs(root)] == ['/mnt/mmc/Music/b.mp3']
    send(root, '95 like 2')
    assert wait_for_value(lambda: acks(root)[:1], [(95, 0)])
    assert likes(root) == [] and stock_favs(root) == [], 'out of both'


def test_a_source_s_url_has_no_stars_and_refuses_rate_and_like(run):
    """the queue put aside: its song is not what plays"""
    root, pl = run
    play_list(root, [1, 2], 0)
    pl.pump()
    a = api(root)
    a.say('source http://192.0.2.1/a.flac title=Far')
    assert a.line() == 'ok'
    pl.pump()
    n = now(root)
    assert (n['hearts'], n['liked']) == ('-1', '-1'), n
    send(root, '95 rate 3 0', '96 like 0')
    assert wait_for_value(lambda: acks(root)[:2], [(96, 3), (95, 3)]), acks(root)


# ---- play counts (docs/playd.md#play-counts) ----

def card_in(root, mounted=True):
    """root/proc/mounts, which q2playd reads for the card (as q2libd does)"""
    (root/'proc').mkdir(exist_ok=True)
    (root/'proc/mounts').write_text('/dev/mmcblk0p1 /mnt/mmc vfat rw 0 0\n' if mounted else 'ubi0:data /mnt/data ubifs rw 0 0\n')
    (root/'mnt/mmc').mkdir(parents=True, exist_ok=True)


def heard(root, pl, length, secs):
    """the player at each second of secs in turn, each told at once by a push (docs/internals.md#player-status-push)"""
    s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
    for sec in secs:
        pl.info = f'900000|44100|{length}|{sec}|FLAC|16'
        s.sendto(b'1', str(root/'tmp/q2player.push'))
        pl.pump(0.06)
    s.close()


def plays(root, rel='mnt/mmc/.q2pod/ringnav-plays'):
    data = (root/rel).read_bytes()
    pairs = struct.unpack(f'<{len(data) // 4}I', data)
    return [(pairs[i], pairs[i + 1]) for i in range(0, len(pairs), 2)]


def test_a_listen_counts_once_half_the_song_is_heard_and_a_repeat_counts_again(run):
    """docs/internals.md#play-counts: half the length (a song over 30 s) heard counts once a play, in the card's
    .q2pod/ringnav-plays, 512 key/count pairs, 4 KB, the song counted moved first; back under 2 s from past 30 s is a
    new play"""
    root, pl = run
    card_in(root)
    play_list(root, [1, 2], 0)
    pl.pump()
    heard(root, pl, 62, range(0, 31))
    assert not (root/'mnt/mmc/.q2pod/ringnav-plays').exists(), '30 s of 62: not yet'
    heard(root, pl, 62, range(31, 40))
    p = plays(root)
    assert len(p) == 512 and p[0] == (listen_key('/mnt/mmc/Music/a.flac'), 1) and p[1] == (0, 0), p[:2]
    heard(root, pl, 62, range(40, 62))
    assert plays(root)[0][1] == 1, 'once a play'
    heard(root, pl, 62, range(0, 32))
    assert plays(root)[0] == (listen_key('/mnt/mmc/Music/a.flac'), 2), 'played again from its start'


def test_q2play1_plays_is_today_s_most_played_from_the_same_counts(run):
    """patch/library_lists.c most_played (mp_rank): the library's music, card and server songs, by the card's
    .q2pod/ringnav-plays as today's Vamp wrote it, most plays first and among equal counts the most recently counted
    (the table's first) first, at most 100; a podcast, an audiobook's .m4b and a key no song has left out"""
    root, pl = run
    card_in(root)
    catalogue(root, listening=False)
    db = sqlite3.connect(root/'mnt/data/database.db')
    db.executemany('insert into songtable values (?, ?, ?, ?, ?, 0)', [(7, '/mnt/mmc/Podcasts/p.mp3', 'Pod', 'Hal', 'P'),
                                                                     (8, '/mnt/mmc/Books/b.m4b', 'Book', 'Ida', 'B')])
    db.commit()
    table = [(listen_key('/mnt/mmc/Music/b.mp3'), 2), (listen_key('/mnt/mmc/Podcasts/p.mp3'), 9), (listen_key('/mnt/mmc/Music/a.flac'), 5),
             (listen_key('/mnt/mmc/Books/b.m4b'), 8), (12345, 7), (listen_key('/mnt/mmc/Music/c}d.flac'), 2),
             (listen_key('/mnt/mmc/.navi/cat/al1/s2.flac'), 1)]
    (root/'mnt/mmc/.q2pod').mkdir()
    (root/'mnt/mmc/.q2pod/ringnav-plays').write_bytes(
        b''.join(struct.pack('<II', k, n) for k, n in table + [(0, 0)] * (512 - len(table))))
    a = Api(root)
    assert a.line() == 'Q2PLAY/1 ok'
    got = []
    for cmd, n in (('plays', 5), ('plays count=2', 3), ('plays count=0', 1), ('plays count=101', 1), ('plays x', 1)):
        a.say(cmd)
        got += [a.line() for _ in range(n)]
    assert got == ['played id=1 plays=5', 'played id=2 plays=2', 'played id=3 plays=2', f'played id={SERVER + 2} plays=1', 'ok',
                   'played id=1 plays=5', 'played id=2 plays=2', 'ok', 'err plays count=0', 'err plays count=101', 'err plays x'], got


def test_q2play1_plays_min_lists_every_song_played_that_often_past_the_hundred(run):
    """Caller Ten's Deep cuts (patch/game_callerten.c start: every slot of the counts with 2 plays or more left out of
    its songs): plays min N, each counted song of the library's music with N plays or more, in plays' order, with no
    cap of 100; one played fewer times left out"""
    root, pl = run
    card_in(root)
    db = sqlite3.connect(root/'mnt/data/database.db')
    db.executemany('insert into songtable values (?, ?, ?, ?, ?, 0)',
                   [(100 + i, f'/mnt/mmc/Music/x{i}.mp3', f'X{i}', 'Xan', 'X') for i in range(120)])
    db.commit()
    table = ([(listen_key('/mnt/mmc/Music/a.flac'), 5)] + [(listen_key(f'/mnt/mmc/Music/x{i}.mp3'), 2) for i in range(120)] +
             [(listen_key('/mnt/mmc/Music/b.mp3'), 1)])
    (root/'mnt/mmc/.q2pod').mkdir()
    (root/'mnt/mmc/.q2pod/ringnav-plays').write_bytes(
        b''.join(struct.pack('<II', k, n) for k, n in table + [(0, 0)] * (512 - len(table))))
    a = Api(root)
    assert a.line() == 'Q2PLAY/1 ok'
    a.say('plays min 2')
    got = [a.line() for _ in range(122)]
    assert got == ['played id=1 plays=5'] + [f'played id={100 + i} plays=2' for i in range(120)] + ['ok'], got[:3] + got[-3:]
    for cmd in ('plays min 0', 'plays min x', 'plays min 2 count=3'):
        a.say(cmd)
        assert a.line() == f'err {cmd}'


@pytest.mark.parametrize('state, copy, link, away', [
    ('server=down\n', False, None, True),                                 # its app's server down, no copy
    ('server=down\n', True, None, False),                                 # an offline copy plays
    ('', False, 'state=off ssid= ip= smart=0 held=0', True),              # no link
    ('', False, 'state=off ssid= ip= smart=1 held=0', False),             # Smart Wi-Fi's radio off: a press brings it back
    ('', False, 'state=connected ssid=x ip=10.0.0.2 smart=0 held=0', False)])
def test_q2play1_plays_marks_a_server_song_that_cannot_play_away(run, state, copy, link, away):
    """a played line ends away=1 as a song line does (docs/libd.md#songs-that-cannot-play, today's
    catalogue.c path_unavailable): a server song with no offline copy while no app's server is up or there is no link;
    a card song never"""
    root, pl = run
    card_in(root)
    catalogue(root, listening=False, copies={SERVER + 2: '/mnt/mmc/.navi/off/s2.flac'} if copy else None)
    (root/'tmp').mkdir(exist_ok=True)
    (root/'tmp/q2-navi.state').write_text(state)
    net = FakeNet(root, link) if link else None
    table = [(listen_key('/mnt/mmc/.navi/cat/al1/s2.flac'), 3), (listen_key('/mnt/mmc/Music/a.flac'), 2)]
    (root/'mnt/mmc/.q2pod').mkdir()
    (root/'mnt/mmc/.q2pod/ringnav-plays').write_bytes(
        b''.join(struct.pack('<II', k, n) for k, n in table + [(0, 0)] * (512 - len(table))))
    a = Api(root)
    assert a.line() == 'Q2PLAY/1 ok'
    a.say('plays')
    got = [a.line() for _ in range(3)]
    assert got == [f'played id={SERVER + 2} plays=3' + (' away=1' if away else ''), 'played id=1 plays=2', 'ok'], got
    if net:
        net.s.close()


@pytest.mark.parametrize('state, copy, link, away', [
    ('server=down\n', False, None, True),                                 # its app's server down, no copy
    ('server=down\n', True, None, False),                                 # an offline copy plays
    ('', False, 'state=off ssid= ip= smart=0 held=0', True),              # no link
    ('', False, 'state=off ssid= ip= smart=1 held=0', False),             # Smart Wi-Fi's radio off: a press brings it back
    ('', False, 'state=connected ssid=x ip=10.0.0.2 smart=0 held=0', False)])
def test_q2play1_rated_marks_a_server_song_that_cannot_play_away(run, state, copy, link, away):
    """a rated line ends away=1 as a played line does (today's Ratings lists grey the row, catalogue.c
    path_unavailable): a server song with no offline copy while no app's server is up or there is no link; a card
    song never"""
    root, pl = run
    card_in(root)
    catalogue(root, listening=False, copies={SERVER + 2: '/mnt/mmc/.navi/off/s2.flac'} if copy else None)
    (root/'tmp').mkdir(exist_ok=True)
    (root/'tmp/q2-navi.state').write_text(state)
    net = FakeNet(root, link) if link else None
    a = Api(root)
    assert a.line() == 'Q2PLAY/1 ok'
    for cmd in ('rate 5 1', f'rate 4 {SERVER + 2}'):
        a.say(cmd)
        assert a.line() == 'ok', cmd
    a.say('rated stars=1-5')
    got = [a.line() for _ in range(3)]
    assert got == ['rated id=1 stars=5 liked=0', f'rated id={SERVER + 2} stars=4 liked=0' + (' away=1' if away else ''), 'ok'], got
    if net:
        net.s.close()


def test_q2play1_rated_is_today_s_ratings_lists_in_their_order(run):
    """patch/ratings.c rated_open: every card and server song (a podcast too) of the list's stars, Loved's the liked,
    most stars first, then the library's title order (stock's 0x5cc870 with ringnav_sort_key: the article skipped, a
    number after the same words by its value, a leading number by its text, digits first); rated_albums: the albums
    with hearts, music alone, most hearts first, each by its lowest track"""
    root, pl = run
    card_in(root)
    catalogue(root, listening=False)
    db = sqlite3.connect(root/'mnt/data/database.db')
    db.executescript('drop table songtable; create table songtable(id integer primary key, fileurl, name, songer, album,'
                     ' albumsonger, track, cd_num, time)')
    db.executemany('insert into songtable values (?, ?, ?, ?, ?, ?, ?, 0, 0)', [
        (1, '/mnt/mmc/Music/a.flac', 'The Zoo', 'Ann', 'Alpha', 'Ann', 1), (2, '/mnt/mmc/Music/b.flac', 'apple', 'Ann', 'Alpha', 'Ann', 2),
        (3, '/mnt/mmc/Music/c.flac', 'Track 10', 'Bob', 'Beta', 'Bob', 2), (4, '/mnt/mmc/Music/d.flac', 'Track 9', 'Bob', 'Beta', 'Bob', 1),
        (5, '/mnt/mmc/Podcasts/p.mp3', 'Pod', 'Hal', 'Pod', 'Hal', 1), (6, '/mnt/mmc/Music/e.flac', '10 Ten', 'Cy', 'Gamma', 'Cy', 1),
        (7, '/mnt/mmc/Music/f.flac', '9 Nine', 'Cy', 'Gamma', 'Cy', 2)])
    db.commit()
    a = Api(root)
    assert a.line() == 'Q2PLAY/1 ok'
    for cmd in ('rate 5 1', 'rate 5 2', 'rate 5 6', 'rate 5 7', 'rate 4 3', 'rate 4 4', 'rate 4 5', f'rate 4 {SERVER + 1}',
                f'rate 1 {SERVER + 2}', f'like 1 {SERVER + 2}', 'album 5 3', 'album 5 5', 'album 5 1'):
        a.say(cmd)
        assert a.line() == 'ok', cmd

    def ask(cmd):
        a.say(cmd)
        got = [a.line()]
        while got[-1] != 'ok' and not got[-1].startswith('err'):
            got.append(a.line())
        return got
    five, four = ['rated id=6 stars=5 liked=0', 'rated id=7 stars=5 liked=0', 'rated id=2 stars=5 liked=1', 'rated id=1 stars=5 liked=1'], [
        f'rated id={SERVER + 1} stars=4 liked=0', 'rated id=5 stars=4 liked=1', 'rated id=4 stars=4 liked=1', 'rated id=3 stars=4 liked=1']
    assert ask('rated stars=4-5') == five + four + ['ok']
    assert ask('rated stars=1-5') == five + four + [f'rated id={SERVER + 2} stars=1 liked=1', 'ok']
    assert ask('rated stars=1-1') == [f'rated id={SERVER + 2} stars=1 liked=1', 'ok']
    assert ask('rated liked=1') == [five[2], five[3], four[1], four[2], four[3], f'rated id={SERVER + 2} stars=1 liked=1', 'ok']
    assert ask('rated albums') == ['album first=1 hearts=5', 'album first=4 hearts=5', 'ok'], 'Alpha, then Beta from its track 1; Pod is no music'
    for bad in ('rated stars=0-5', 'rated stars=5-4', 'rated stars=1-6', 'rated liked=0', 'rated stars=1-5 x'):
        assert ask(bad) == [f'err {bad}']


def test_seeks_pauses_and_short_songs_count_nothing(run):
    root, pl = run
    card_in(root)
    play_list(root, [2, 1], 0)
    pl.pump()
    heard(root, pl, 62, [0, 20] + list(range(21, 33)))
    assert not (root/'mnt/mmc/.q2pod/ringnav-plays').exists(), 'a seek of 20 s is no listen: 12 s heard'
    fifo(root, 'pause')
    pl.pump()
    heard(root, pl, 62, range(33, 60))
    assert not (root/'mnt/mmc/.q2pod/ringnav-plays').exists(), 'paused'
    fifo(root, 'next')
    pl.pump()
    heard(root, pl, 30, range(0, 30))
    assert not (root/'mnt/mmc/.q2pod/ringnav-plays').exists(), 'a song of 30 s never counts'


def test_a_long_song_counts_after_four_minutes(run):
    root, pl = run
    card_in(root)
    play_list(root, [1], 0)
    pl.pump()
    heard(root, pl, 900, range(0, 238, 3))
    assert not (root/'mnt/mmc/.q2pod/ringnav-plays').exists()
    heard(root, pl, 900, [240, 243])
    assert plays(root)[0] == (listen_key('/mnt/mmc/Music/a.flac'), 1)


def test_a_full_table_replaces_the_least_recently_played_of_the_lowest_counts(run):
    """playback_power.c play_count: the slot replaced is the furthest back of the lowest counts"""
    root, pl = run
    card_in(root)
    table = [(1000 + i, 5) for i in range(512)]
    table[300], table[400] = (7, 2), (8, 2)
    (root/'mnt/mmc/.q2pod').mkdir(parents=True)
    (root/'mnt/mmc/.q2pod/ringnav-plays').write_bytes(struct.pack('<1024I', *[w for pair in table for w in pair]))
    play_list(root, [1], 0)
    pl.pump()
    heard(root, pl, 62, range(0, 33))
    p = plays(root)
    assert p[0] == (listen_key('/mnt/mmc/Music/a.flac'), 1) and (8, 2) not in p and (7, 2) in p, p[:2]
    assert p[1:301] == table[:300] and p[302:401] == table[301:400], 'the rest moved down one, in order'


def test_the_flash_file_of_a_release_before_is_read_until_the_card_has_one(run):
    """card_store.c card_blob_read: no card copy, /mnt/data/ringnav-plays read and copied to the card, left as it was"""
    root, pl = run
    card_in(root)
    old = struct.pack('<1024I', listen_key('/mnt/mmc/Music/a.flac'), 4, *[0] * 1022)
    (root/'mnt/data/ringnav-plays').write_bytes(old)
    play_list(root, [1], 0)
    pl.pump()
    heard(root, pl, 62, range(0, 33))
    assert plays(root)[0] == (listen_key('/mnt/mmc/Music/a.flac'), 5)
    assert (root/'mnt/data/ringnav-plays').read_bytes() == old


def test_with_the_card_away_a_count_waits_for_it(run):
    root, pl = run
    card_in(root, mounted=False)
    play_list(root, [1], 0)
    pl.pump()
    heard(root, pl, 62, range(0, 33))
    assert not (root/'mnt/mmc/.q2pod/ringnav-plays').exists(), 'nothing written where no card is'
    card_in(root)
    assert wait_for(root/'mnt/mmc/.q2pod/ringnav-plays', 5)
    assert plays(root)[0] == (listen_key('/mnt/mmc/Music/a.flac'), 1)


def test_podcasts_audiobooks_and_m4b_files_are_not_counted(run):
    """navigation.c spoken: under the card's Podcasts or Audiobooks, or an M4B"""
    root, pl = run
    card_in(root)
    db = sqlite3.connect(root/'mnt/data/database.db')
    db.executemany('insert into songtable values (?, ?, ?, ?, ?, 0)', [
        (20, '/mnt/mmc/podcasts/ep.mp3', 'Ep', 'Host', 'Show'), (21, '/mnt/mmc/Music/book.M4B', 'Book', 'Au', 'B')])
    db.commit()
    db.close()
    play_list(root, [20, 21, 1], 0)
    pl.pump()
    heard(root, pl, 62, range(0, 33))
    fifo(root, 'next')
    pl.pump()
    heard(root, pl, 62, range(0, 33))
    assert not (root/'mnt/mmc/.q2pod/ringnav-plays').exists()
    fifo(root, 'next')
    pl.pump()
    heard(root, pl, 62, range(0, 33))
    assert plays(root)[0] == (listen_key('/mnt/mmc/Music/a.flac'), 1)


# ---- Memory Playback (docs/playd.md#memory-playback) ----

MEMORY = CONFIG.replace('GAPLESS=1\n', 'GAPLESS=1\nMEMORYPLAY=2\n')
TRACK = CONFIG.replace('GAPLESS=1\n', 'GAPLESS=1\nMEMORYPLAY=1\n')
CAR = CONFIG.replace('LANGUAGE=2\n', 'LANGUAGE=2\nCARMODE=1\n')


def fnv_bytes(b, h=2166136261):
    for x in b:
        h = ((h ^ x) * 16777619) & 0xffffffff
    return h


def snapshot(paths, pos, elapsed=0, version=4, kind=0xf001):
    """playback.c playback_save's plain snapshot (version 4): the header, the queue's order twice and n zeros, each
    song's identity (path length with its NUL, CUE start and end) and path; the checksum FNV-1a over it all with
    its own word 0"""
    n = len(paths)
    idx = list(range(n)) * 2 + [0] * n
    recs = b''.join(struct.pack('<3I', len(q.encode()) + 1, 0, 0) + q.encode() + b'\0' for q in paths)
    size = 56 + len(idx) * 4 + len(recs)
    buf = struct.pack('<14I', 0x5132524e, version, size, 0, n, pos, elapsed, 0, 2, 0, pos, 0, 0, kind)
    buf += struct.pack(f'<{len(idx)}I', *idx) + recs
    total = fnv_bytes(buf)
    return buf[:12] + struct.pack('<I', total) + buf[16:], total


def checkpoint(total, pos, elapsed):
    c = struct.pack('<3I', total, pos, elapsed)
    return struct.pack('<I', fnv_bytes(c)) + c


def read_snapshot(root):
    buf = (root/'mnt/mmc/.q2pod/ringnav-queue').read_bytes()
    h = struct.unpack('<14I', buf[:56])
    assert h[0] == 0x5132524e and h[2] == len(buf), h
    assert fnv_bytes(buf[:12] + b'\0' * 4 + buf[16:]) == h[3], 'its checksum'
    n = h[4]
    idx = list(struct.unpack(f'<{3 * n}I', buf[56:56 + 12 * n]))
    p, paths = 56 + 12 * n, []
    for _ in range(n):
        length, start, end = struct.unpack('<3I', buf[p:p + 12])
        paths.append(buf[p + 12:p + 12 + length - 1].decode())
        assert (start, end, buf[p + 11 + length]) == (0, 0, 0)
        p += 12 + length
    assert p == len(buf)
    return {'version': h[1], 'n': n, 'pos': h[5], 'elapsed': h[6], 'shuffle': h[7], 'repeat': h[8], 'folder': h[9],
            'cursor': h[10], 'hn': h[11], 'npend': h[12], 'type': h[13], 'idx': idx, 'paths': paths, 'sum': h[3]}


def read_checkpoint(root):
    c = (root/'mnt/mmc/.q2pod/ringnav-queue-elapsed').read_bytes()
    w = struct.unpack('<4I', c)
    assert fnv_bytes(c[4:]) == w[0], 'its checksum'
    return w[1:]


@pytest.mark.parametrize('config', [MEMORY])
def test_memory_playback_keeps_the_queue_in_today_s_plain_snapshot_and_its_second_beside(run):
    """playback.c playback_save, version 4 (a queue without advanced play): written as the queue or its place changes,
    the second in ringnav-queue-elapsed (checkpoint: the snapshot's checksum, the place, the second) at a pause"""
    root, pl = run
    card_in(root)
    play_list(root, [1, 2, 3], 1)
    pl.pump()
    assert wait_for(root/'mnt/mmc/.q2pod/ringnav-queue', 3)
    h = read_snapshot(root)
    assert (h['version'], h['n'], h['pos'], h['cursor'], h['shuffle'], h['repeat'], h['folder'], h['hn'], h['npend'],
            h['type']) == (4, 3, 1, 1, 0, 2, 0, 0, 0, 0xf001), h
    assert h['idx'] == [0, 1, 2, 0, 1, 2, 0, 0, 0]
    assert h['paths'] == ['/mnt/mmc/Music/a.flac', '/mnt/mmc/Music/b.mp3', '/mnt/mmc/Music/c}d.flac']
    pl.info = '900000|44100|200|42|FLAC|16'
    pl.pump(1.5)
    fifo(root, 'pause')
    pl.pump()
    assert wait_for_value(lambda: (root/'mnt/mmc/.q2pod/ringnav-queue-elapsed').exists() and read_checkpoint(root),
                          (h['sum'], 1, 42)), 'paused at 42 s'
    fifo(root, 'next')
    pl.pump()
    assert wait_for_value(lambda: read_snapshot(root)['pos'], 2), 'the place moved'


@pytest.mark.parametrize('config', [CONFIG])
def test_with_memory_playback_off_no_queue_is_kept(run):
    root, pl = run
    card_in(root)
    play_list(root, [1, 2], 0)
    pl.pump(1.5)
    assert not (root/'mnt/mmc/.q2pod/ringnav-queue').exists()


def kept(paths, pos, elapsed, cp=None, version=4):
    def prep(root):
        card_in(root)
        (root/'mnt/mmc/.q2pod').mkdir(parents=True, exist_ok=True)
        buf, total = snapshot(paths, pos, 0, version)
        (root/'mnt/mmc/.q2pod/ringnav-queue').write_bytes(buf)
        (root/'mnt/mmc/.q2pod/ringnav-queue-elapsed').write_bytes(checkpoint(*cp) if cp else checkpoint(total, pos, elapsed))
    return prep


THREE = ['/mnt/mmc/Music/a.flac', '/mnt/mmc/Music/b.mp3', '/mnt/mmc/Music/c}d.flac']


@pytest.mark.parametrize('config, prepare', [(MEMORY, kept(THREE, 2, 77))])
def test_memory_playback_s_location_brings_the_queue_back_paused_at_its_second(run):
    """stock's memeory_startplayer and ringnav_boot: the queue and song back paused, Location at its second"""
    root, pl = run
    n = now(root, 0.3)
    assert (n['id'], n['state'], n['pos'], n['qlen']) == ('3', '2', '77000', '3'), n
    assert pl.songs() == [], 'nothing loaded'
    fifo(root, 'resume')
    pl.pump()
    assert pl.got[-1] == ('set-songurl', '/mnt/mmc/Music/c%0x7dd.flac|ss=77|1024|20|1|17|90'), pl.got


@pytest.mark.parametrize('config, prepare', [(TRACK, kept(THREE, 1, 77))])
def test_memory_playback_s_track_brings_the_song_back_from_its_start(run):
    root, pl = run
    n = now(root, 0.3)
    assert (n['id'], n['state'], n['pos']) == ('2', '2', '0'), n


@pytest.mark.parametrize('config, prepare', [(CAR, kept(THREE, 1, 33))])
def test_in_vehicle_mode_brings_the_queue_back_playing_at_its_second(run):
    """car mode: memeory_startplayer's seek and a start that is not paused (ringnav_boot's stock call)"""
    root, pl = run
    pl.pump(1.0)
    assert pl.songs() == [('set-songurl', '/mnt/mmc/Music/b.mp3')] and pl.got[-1][1].split('|')[1] == 'ss=33', pl.got
    assert now(root, 0.3)['state'] == '1'


@pytest.mark.parametrize('config, prepare', [(MEMORY, kept(['/mnt/mmc/Music/a.flac', '/mnt/mmc/gone.flac', '/mnt/mmc/Music/b.mp3'], 2, 5))])
def test_a_kept_song_no_longer_in_the_library_is_left_out(run):
    root, pl = run
    n = now(root, 0.3)
    assert (n['id'], n['qpos'], n['qlen'], n['pos']) == ('2', '1', '2', '5000'), n


@pytest.mark.parametrize('config, prepare', [(MEMORY, kept(THREE, 1, 50, cp=(0, 1, 50)))])
def test_a_checkpoint_of_another_snapshot_is_not_its_second(run):
    """ringnav_memory: the checkpoint counts only for the snapshot whose checksum it names, at its place"""
    root, pl = run
    n = now(root, 0.3)
    assert (n['id'], n['pos']) == ('2', '0'), n


def damaged(root):
    kept(THREE, 1, 9)(root)
    p = root/'mnt/mmc/.q2pod/ringnav-queue'
    b = bytearray(p.read_bytes())
    b[-3] ^= 1
    p.write_bytes(bytes(b))


@pytest.mark.parametrize('config, prepare', [(MEMORY, damaged)])
def test_a_damaged_snapshot_brings_nothing_back(run):
    root, pl = run
    n = now(root, 0.3)
    assert (n['qlen'], n['state']) == ('0', '0'), n


@pytest.mark.parametrize('config, prepare', [(MEMORY, kept(THREE, 1, 12, version=3))])
def test_a_snapshot_with_advanced_play_comes_back_in_its_queue_order(run):
    """version 3, today's with advanced play: the queue's rows and place; its own order is not q2playd's"""
    root, pl = run
    n = now(root, 0.3)
    assert (n['id'], n['qlen'], n['pos']) == ('2', '3', '12000'), n


def flash_only(root):
    card_in(root)
    buf, total = snapshot(THREE, 0, 0)
    (root/'mnt/data/ringnav-queue').write_bytes(buf)
    (root/'mnt/data/ringnav-queue-elapsed').write_bytes(checkpoint(total, 0, 21))


@pytest.mark.parametrize('config, prepare', [(MEMORY, flash_only)])
def test_the_flash_snapshot_of_a_release_before_is_read_when_the_card_has_none(run):
    root, pl = run
    n = now(root, 0.3)
    assert (n['id'], n['pos']) == ('1', '21000'), n


@pytest.mark.parametrize('config', [MEMORY])
def test_a_queue_past_999_songs_is_not_kept(run):
    """playback.c SAVE_LIMIT: past it the kept queue is dropped"""
    root, pl = run
    card_in(root)
    play_list(root, [1, 2], 0)
    pl.pump()
    assert wait_for(root/'mnt/mmc/.q2pod/ringnav-queue', 3)
    play_list(root, [1, 2] * 500, 0)
    pl.pump(1.5)
    assert not (root/'mnt/mmc/.q2pod/ringnav-queue').exists()


# ---- likes both ways (docs/playd.md#ratings-and-likes) ----

def stock_myfav(root, rows=()):
    """stock's myfav in database.db (today's Vamp's My Fav), some of its columns, with rows' fileurls"""
    db = sqlite3.connect(root/'mnt/data/database.db')
    db.execute('create table myfav(id integer primary key, filename, fileurl, album, songer, name)')
    db.executemany('insert into myfav(fileurl) values (?)', [(r,) for r in rows])
    db.commit()
    db.close()


def stock_favs(root):
    db = sqlite3.connect(root/'mnt/data/database.db')
    try:
        return sorted(db.execute('select fileurl, name, songer, album from myfav'))
    finally:
        db.close()


def test_a_like_under_vamp_os_is_written_through_to_stock_s_my_fav(run):
    """catalogue.c fav_set_on: the song's row copied into stock's myfav (its columns that the library has), taken
    out at an unlike, so today's Vamp finds it"""
    root, pl = run
    stock_myfav(root)
    play_list(root, [1, 2], 0)
    pl.pump()
    send(root, '97 like 1')
    assert wait_for_value(lambda: acks(root)[:1], [(97, 0)])
    assert stock_favs(root) == [('/mnt/mmc/Music/a.flac', 'Alpha', 'Ann', 'First')]
    send(root, '98 like 1')
    assert wait_for_value(lambda: acks(root)[:1], [(98, 0)])
    assert stock_favs(root) == []


def back_from_today(root):
    """likes.db as VampOS left it (a.flac liked), then today's Vamp's My Fav changed: a.flac out, b.mp3 in"""
    (root/'mnt/data/vamp').mkdir(parents=True, exist_ok=True)
    db = sqlite3.connect(root/'mnt/data/vamp/likes.db')
    db.execute('create table myfav(fileurl text primary key)')
    db.execute("insert into myfav values ('/mnt/mmc/Music/a.flac')")
    db.commit()
    db.close()
    stock_myfav(root, ['/mnt/mmc/Music/b.mp3'])


@pytest.mark.parametrize('prepare', [back_from_today])
def test_likes_changed_under_today_s_vamp_are_taken_at_the_next_start(run):
    root, pl = run
    assert likes(root) == ['/mnt/mmc/Music/b.mp3']
    play_list(root, [1, 2], 0)
    pl.pump()
    assert now(root)['liked'] == '0'
    fifo(root, 'next')
    pl.pump()
    assert now(root)['liked'] == '1'


def test_a_like_stock_cannot_take_yet_waits_and_is_written_once_it_can(run):
    """no myfav to write (stock's database.db without it yet, or the song's row on a card that is away): the like is
    kept as waiting in likes.db and written through once it can be"""
    root, pl = run
    play_list(root, [1, 2], 0)
    pl.pump()
    send(root, '99 like 1')
    assert wait_for_value(lambda: acks(root)[:1], [(99, 0)])
    assert now(root)['liked'] == '1'
    stock_myfav(root)
    assert wait_for_value(lambda: stock_favs(root), [('/mnt/mmc/Music/a.flac', 'Alpha', 'Ann', 'First')], 6)


def test_a_server_song_s_like_is_written_through_from_its_catalogue_row(run):
    """a server song (here by its offline copy) is its server row in stock's myfav, copied from the catalogue's
    servertable as today's fav_set_on copies it"""
    root, pl = run
    stock_myfav(root)
    sock = catalogue(root, copies={SERVER + 1: COPY1})
    (root/'tmp/q2-navi.state').write_text('status=idle\nserver=down\n')
    play_list(root, [SERVER + 1, 2], 0)
    pl.pump(1.0)
    send(root, f'60 like {SERVER + 1}')
    assert wait_for_value(lambda: acks(root)[:1], [(60, 0)])
    assert stock_favs(root) == [('/mnt/mmc/.navi/cat/al1/s1.flac', 'Cloud One', 'Sky', 'Up')]
    sock.close()


def test_a_like_whose_row_is_on_a_card_away_waits_for_the_card(run):
    """the catalogue (on the card) gone when the like is made: nothing to copy, so it waits and is written once the
    catalogue is back"""
    root, pl = run
    stock_myfav(root)
    sock = catalogue(root, copies={SERVER + 1: COPY1})
    (root/'tmp/q2-navi.state').write_text('status=idle\nserver=down\n')
    play_list(root, [SERVER + 1, 2], 0)
    pl.pump(1.0)
    cat = root/'mnt/mmc/.vamp/catalogue.db'
    cat.rename(root/'catalogue.away')
    send(root, f'61 like {SERVER + 1}')
    assert wait_for_value(lambda: acks(root)[:1], [(61, 0)])
    assert stock_favs(root) == []
    (root/'catalogue.away').rename(cat)
    assert wait_for_value(lambda: stock_favs(root), [('/mnt/mmc/.navi/cat/al1/s1.flac', 'Cloud One', 'Sky', 'Up')], 6)
    sock.close()


# ---- Resume (docs/playd.md#resume) ----

def path_key(path):
    """playback_power.c rs_file: the path's FNV-1a with fnv's separator (listen_key with no CUE start)"""
    return listen_key(path)


def spots(root, rel='mnt/mmc/.q2pod/ringnav-resume'):
    data = (root/rel).read_bytes()
    w = struct.unpack(f'<{len(data) // 4}I', data)
    return [(w[i], w[i + 1]) for i in range(0, len(w), 2)]


def ring(entries):
    w = [x for e in entries for x in e] + [0] * (1024 - 2 * len(entries))
    return struct.pack('<1024I', *w)


def test_a_long_song_s_place_is_kept_every_minute_of_play_and_at_a_pause(run):
    """docs/internals.md#resume: a song of at least Resume Songs' minutes (30 by default) keeps its place by its path's
    hash in the card's .q2pod/ringnav-resume, 512 places, 4 KB, the most recent first: each 60 s of movement and once
    the second stands still two reads (a pause)"""
    root, pl = run
    card_in(root)
    play_list(root, [1, 2], 0)
    pl.pump()
    heard(root, pl, 3600, range(0, 58, 3))
    assert not (root/'mnt/mmc/.q2pod/ringnav-resume').exists()
    heard(root, pl, 3600, [60, 63, 66])
    r = spots(root)
    assert len(r) == 512 and r[0] == (path_key('/mnt/mmc/Music/a.flac'), 63) and r[1] == (0, 0), r[:2]  # 60 s on from 3 s, where it was first read
    heard(root, pl, 3600, [70, 70, 70])
    assert spots(root)[0] == (path_key('/mnt/mmc/Music/a.flac'), 70), 'paused at 70 s'


def test_a_kept_place_is_jumped_to_as_the_song_starts(run):
    """a long song with a place, started near its beginning (under 5 s), seeks there"""
    root, pl = run
    card_in(root)
    (root/'mnt/mmc/.q2pod').mkdir(parents=True)
    (root/'mnt/mmc/.q2pod/ringnav-resume').write_bytes(ring([(path_key('/mnt/mmc/Music/b.mp3'), 500)]))
    play_list(root, [2], 0)
    pl.pump()
    heard(root, pl, 3600, [0, 1, 2])
    assert ('mcl-seek', '500') in pl.got, pl.got


def test_a_place_near_either_end_is_forgotten_and_a_short_song_keeps_none(run):
    root, pl = run
    card_in(root)
    a, b = path_key('/mnt/mmc/Music/a.flac'), path_key('/mnt/mmc/Music/b.mp3')
    (root/'mnt/mmc/.q2pod').mkdir(parents=True)
    (root/'mnt/mmc/.q2pod/ringnav-resume').write_bytes(ring([(b, 40), (a, 900)]))
    play_list(root, [1, 2], 0)
    pl.pump()
    heard(root, pl, 3600, [1000, 3575, 3578, 3578, 3578])
    assert a not in [k for k, _ in spots(root)], 'within 30 s of the end: forgotten'
    fifo(root, 'next')
    pl.pump()
    heard(root, pl, 600, [0, 1, 2, 70, 73, 140, 140, 140])
    assert ('mcl-seek', '40') not in pl.got and spots(root)[0] == (b, 40), 'a 10 minute song: neither kept nor jumped to'


@pytest.mark.parametrize('config', [CONFIG.replace('THEME=0\n', 'THEME=0\nRESUMEMIN=20\n')])
def test_resume_songs_minutes_are_q2pod_resumemin(run):
    root, pl = run
    card_in(root)
    play_list(root, [1], 0)
    pl.pump()
    heard(root, pl, 1200, [90, 95, 100, 100, 100])
    assert spots(root)[0] == (path_key('/mnt/mmc/Music/a.flac'), 100)


@pytest.mark.parametrize('config', [CONFIG.replace('THEME=0\n', 'THEME=0\nRESUMEMIN=0\n')])
def test_resume_songs_off_keeps_no_place_but_for_spoken_files(run):
    root, pl = run
    card_in(root)
    db = sqlite3.connect(root/'mnt/data/database.db')
    db.execute("insert into songtable values (21, '/mnt/mmc/Music/book.M4B', 'Book', 'Au', 'B', 0)")
    db.commit()
    db.close()
    play_list(root, [1, 21], 0)
    pl.pump()
    heard(root, pl, 3600, [90, 95, 100, 100, 100])
    assert not (root/'mnt/mmc/.q2pod/ringnav-resume').exists()
    fifo(root, 'next')
    pl.pump()
    heard(root, pl, 900, [0, 95, 100, 100, 100])
    assert spots(root)[0] == (path_key('/mnt/mmc/Music/book.M4B'), 100), 'an M4B is long whatever its length'


def test_a_song_s_place_is_kept_as_the_next_one_starts(run):
    root, pl = run
    card_in(root)
    play_list(root, [1, 2], 0)
    pl.pump()
    heard(root, pl, 3600, [0, 3, 6, 9, 40, 43])
    fifo(root, 'next')
    pl.pump()
    heard(root, pl, 200, [0])
    assert spots(root)[0] == (path_key('/mnt/mmc/Music/a.flac'), 43)


def test_the_flash_ring_of_a_release_before_is_read_until_the_card_has_one(run):
    root, pl = run
    card_in(root)
    (root/'mnt/data/ringnav-resume').write_bytes(ring([(path_key('/mnt/mmc/Music/a.flac'), 321)]))
    play_list(root, [1], 0)
    pl.pump()
    heard(root, pl, 3600, [0, 1, 2])
    assert ('mcl-seek', '321') in pl.got


def test_a_paused_start_waits_for_play_before_it_jumps(run):
    """resume_poll: not playing yet (a paused Memory Playback start, a pause near the start) waits for Play"""
    root, pl = run
    card_in(root)
    (root/'mnt/mmc/.q2pod').mkdir(parents=True)
    (root/'mnt/mmc/.q2pod/ringnav-resume').write_bytes(ring([(path_key('/mnt/mmc/Music/b.mp3'), 500)]))
    play_list(root, [2], 0)
    pl.pump()
    fifo(root, 'pause')
    pl.pump()
    heard(root, pl, 3600, [0, 1, 2])
    assert ('mcl-seek', '500') not in pl.got
    fifo(root, 'resume')
    pl.pump()
    heard(root, pl, 3600, [2, 3])
    assert ('mcl-seek', '500') in pl.got


def kept_with_place(root):
    kept(THREE, 2, 77)(root)
    (root/'mnt/mmc/.q2pod/ringnav-resume').write_bytes(ring([(path_key('/mnt/mmc/Music/c}d.flac'), 500)]))


@pytest.mark.parametrize('config, prepare', [(MEMORY, kept_with_place)])
def test_a_song_started_past_its_first_seconds_keeps_where_it_starts(run):
    """only a start under 5 s jumps: Memory Playback's Location start at 77 s stays there"""
    root, pl = run
    fifo(root, 'resume')
    pl.pump()
    heard(root, pl, 3600, [77, 78, 79])
    assert ('mcl-seek', '500') not in pl.got, pl.got


# ---- ratings to the servers (docs/playd.md#ratings-and-likes, docs/server-library.md#ratings-and-favorites) ----

def apps(root, **ratings):
    for app, n in ratings.items():
        (root/f'mnt/mmc/.{app}').mkdir(parents=True, exist_ok=True)
        (root/f'mnt/mmc/.{app}/q2app').write_text(f'name={app}\nratings={n}\n')


def out_lines(root, app):
    p = root/f'mnt/mmc/.{app}/ratings.out'
    return [l.split('\t') for l in p.read_text().splitlines()] if p.exists() else []


def test_stars_and_likes_go_to_every_app_that_takes_them(run):
    """catalogue.c rated_line: "<listen_key>\\t<sid>\\t<stars=N|like=0|1>\\t<time>" appended to each ratings=2 app's
    ratings.out; a ratings=1 app is sent nothing; a card song has no sid"""
    root, pl = run
    apps(root, navi=2, old=1)
    play_list(root, [1], 0)
    pl.pump()
    t0 = int(time.time())
    send(root, '62 rate 4 1', '63 like 1')
    assert wait_for_value(lambda: acks(root)[:2], [(63, 0), (62, 0)])
    lines = out_lines(root, 'navi')
    key = '%08x' % listen_key('/mnt/mmc/Music/a.flac')
    assert [l[:3] for l in lines] == [[key, '', 'stars=4'], [key, '', 'like=1']], lines
    assert all(t0 <= int(l[3]) <= t0 + 5 for l in lines)
    assert out_lines(root, 'old') == []


def test_a_server_song_s_line_carries_its_sid_for_its_own_app(run):
    root, pl = run
    apps(root, navi=2, other=2)
    sock = catalogue(root, copies={SERVER + 1: COPY1})
    (root/'tmp/q2-navi.state').write_text('status=idle\nserver=down\n')
    play_list(root, [SERVER + 1], 0)
    pl.pump(1.0)
    send(root, f'64 rate 5 {SERVER + 1}')
    assert wait_for_value(lambda: acks(root)[:1], [(64, 0)])
    key = '%08x' % listen_key('/mnt/mmc/.navi/cat/al1/s1.flac')
    assert [l[:3] for l in out_lines(root, 'navi')] == [[key, 's1', 'stars=5']]
    assert [l[:3] for l in out_lines(root, 'other')] == [[key, '', 'stars=5']]
    sock.close()


def ratings_in(root, app, lines):
    tmp = root/f'mnt/mmc/.{app}/ratings.in.tmp'
    tmp.write_text(''.join('\t'.join(map(str, l)) + '\n' for l in lines))
    tmp.rename(root/f'mnt/mmc/.{app}/ratings.in')


def test_a_server_s_stars_and_likes_come_in_from_ratings_in(run):
    """docs/server-library.md#ratings-and-favorites In: stars=N by listen_key, like=0|1 to My Fav by the song's path (a
    card file found by its key, a server row by its sid, its offline copy taken out); the file deleted once read"""
    root, pl = run
    apps(root, navi=2)
    stock_myfav(root)
    copy2 = '/mnt/mmc/.navi/stream/acct/hi/a/Cloud Two [s2].flac'
    sock = catalogue(root, copies={SERVER + 2: copy2})
    db = sqlite3.connect(root/'mnt/data/vamp/likes.db')  # a heart given to the copy on Now Playing: its own path
    db.execute('insert into myfav values (?)', (copy2,))
    db.commit()
    db.close()
    a, s2 = listen_key('/mnt/mmc/Music/a.flac'), listen_key('/mnt/mmc/.navi/cat/al1/s2.flac')
    ratings_in(root, 'navi', [('%08x' % a, '', 'stars=3', 100), ('%08x' % a, '', 'like=1', 100),
                              ('%08x' % s2, 's2', 'like=1', 100)])
    assert wait_for_value(lambda: (root/'mnt/mmc/.navi/ratings.in').exists(), False, 6)
    assert likes(root) == ['/mnt/mmc/.navi/cat/al1/s2.flac', '/mnt/mmc/Music/a.flac']
    assert [f[0] for f in stock_favs(root)] == ['/mnt/mmc/.navi/cat/al1/s2.flac', '/mnt/mmc/Music/a.flac']
    play_list(root, [1], 0)
    pl.pump()
    n = now(root)
    assert (n['hearts'], n['liked']) == ('3', '1'), n
    sock.close()


def test_a_change_made_here_after_the_server_s_wins(run):
    """a line is skipped when the song's own ratings.out line of the same kind is newer"""
    root, pl = run
    apps(root, navi=2)
    play_list(root, [1], 0)
    pl.pump()
    send(root, '65 rate 4 1')
    assert wait_for_value(lambda: acks(root)[:1], [(65, 0)])
    a = '%08x' % listen_key('/mnt/mmc/Music/a.flac')
    ratings_in(root, 'navi', [(a, '', 'stars=2', 1000), (a, '', 'like=1', 1000)])
    assert wait_for_value(lambda: (root/'mnt/mmc/.navi/ratings.in').exists(), False, 6)
    n = now(root)
    assert (n['hearts'], n['liked']) == ('4', '1'), n


def test_a_ratings_1_app_s_one_number_is_its_star_or_stars(run):
    """five is its star (the like, the stars left as they are); under five that many stars and no like"""
    root, pl = run
    apps(root, old=1)
    a, b = '%08x' % listen_key('/mnt/mmc/Music/a.flac'), '%08x' % listen_key('/mnt/mmc/Music/b.mp3')
    ratings_in(root, 'old', [(a, '', '5', 100), (b, '', '3', 100)])
    assert wait_for_value(lambda: (root/'mnt/mmc/.old/ratings.in').exists(), False, 6)
    assert likes(root) == ['/mnt/mmc/Music/a.flac']
    play_list(root, [1, 2], 0)
    pl.pump()
    assert (now(root)['hearts'], now(root)['liked']) == ('0', '1')
    fifo(root, 'next')
    pl.pump()
    assert (now(root)['hearts'], now(root)['liked']) == ('3', '0')


# ---- the card's copy of the ratings (docs/playd.md#the-cards-copy) ----

RC_HEAD = '#song\tstars\tliked\tpath\tcue_start\n#album\thearts\tname\talbum_artist\tfolder\n'


def album_dir(p):
    """coverflow.c album_dir(p, 1): p's folder, a disc folder as its album's"""
    n = p.rfind('/')
    n = n if n > 0 else 0
    i = n
    while i and p[i - 1].isdigit():
        i -= 1
    if i == n:
        return n
    i -= 1 if i and p[i - 1] in ' _-' else 0
    if i >= 3 and p[i - 3] == '/' and p[i - 2:i].lower() == 'cd':
        return i - 3
    if i >= 5 and p[i - 5] == '/' and p[i - 4:i - 1].lower() == 'dis' and p[i - 1].lower() in 'ck':
        return i - 5
    return n


def fnv_lower(h, s):
    for b in (s or '').encode():
        b += 32 if 65 <= b <= 90 else 0
        h = ((h ^ b) * 16777619) & 0xffffffff
    return (h * 16777619) & 0xffffffff


def album_key(album, artist, p):
    """coverflow.c album_ident: the name and album artist case aside, else the name and the folder"""
    h = fnv_lower(2166136261, album)
    if album and artist:
        h = fnv_lower(h, artist)
    else:
        h = fnv_bytes(p.encode()[:album_dir(p)], h) * 16777619 & 0xffffffff
    return h or 1


UNKNOWN_ALBUM = (fnv_bytes(b'?') * 16777619 & 0xffffffff) or 1


def album_artists(root, rows):
    """the library's albumsonger column (q2libd's songtable has it), rows {id: album artist}"""
    db = sqlite3.connect(root/'mnt/data/database.db')
    db.execute('alter table songtable add column albumsonger')
    db.executemany('update songtable set albumsonger = ? where id = ?', [(v, k) for k, v in rows.items()])
    db.commit()
    db.close()


def rated_card(root, songs=(), albums=(), favs=None):
    card_in(root)
    album_artists(root, {1: 'Ann', 2: 'Ann'})
    (root/'mnt/data/ringnav-ratings').write_bytes(laid_out(4096, [(listen_key(p), n) for p, n in songs]))
    if albums:
        (root/'mnt/data/ringnav-album-ratings').write_bytes(laid_out(4096, albums))
    if favs is not None:
        stock_myfav(root, favs)


def copy_text(root, secs=9.0, want=None):
    p = root/'mnt/mmc/.ratings.tsv'
    end = time.time() + secs
    while time.time() < end:
        text = p.read_text() if p.exists() else None
        if text is not None and (want is None or text == want):
            return text
        time.sleep(0.1)
    return p.read_text() if p.exists() else None


A, B, CD, E = '/mnt/mmc/Music/a.flac', '/mnt/mmc/Music/b.mp3', '/mnt/mmc/Music/c}d.flac', '/mnt/mmc/Music/e.dsf'
FIRST, SECOND = album_key('First', 'Ann', A), album_key('Second', '', CD)
COPY_WANT = (RC_HEAD + 'album\t1\tUnknown Album\t\t\n' + f'song\t4\t1\t{E}\t\n' + 'song\t0\t1\t/mnt/mmc/gone.flac\t\n' +
             f'song\t3\t0\t{A}\t\n' + 'album\t5\tFirst\tAnn\t\n' + f'song\t5\t0\t{B}\t\n' + 'album\t2\tSecond\t\t/mnt/mmc/Music\n')


def full_copy(root):
    rated_card(root, songs=[(A, 3), (B, 5), (E, 4), ('/mnt/mmc/unscanned.flac', 2)],
               albums=[(FIRST, 5), (SECOND, 2), (UNKNOWN_ALBUM, 1)], favs=[E, '/mnt/mmc/gone.flac'])


@pytest.mark.parametrize('prepare', [full_copy])
def test_the_card_keeps_today_s_copy_of_the_ratings_for_a_computer(run):
    """ratings.c rc_*: the column lines, the Unknown Album card's hearts, the likes (liked, their stars kept), then the
    library's rows in id order, each song's stars and its album's hearts at its first row (the folder only for an
    album without an album artist); a rating whose song is in no table left out"""
    root, pl = run
    assert copy_text(root) == COPY_WANT


@pytest.mark.parametrize('prepare', [full_copy])
def test_the_copy_follows_a_change_and_is_not_written_again_when_the_same(run):
    root, pl = run
    assert copy_text(root) == COPY_WANT
    play_list(root, [2], 0)
    pl.pump()
    send(root, '70 rate 1 2')
    assert wait_for_value(lambda: acks(root)[:1], [(70, 0)])
    want = COPY_WANT.replace(f'song\t5\t0\t{B}', f'song\t1\t0\t{B}')
    assert copy_text(root, want=want) == want, 'within RC_WAIT_MS of the change'
    st = (root/'mnt/mmc/.ratings.tsv').stat()
    send(root, '71 rate 1 2')
    assert wait_for_value(lambda: acks(root)[:1], [(71, 0)])
    time.sleep(7)
    s2 = (root/'mnt/mmc/.ratings.tsv').stat()
    assert (s2.st_ino, s2.st_mtime_ns) == (st.st_ino, st.st_mtime_ns), 'the same copy: the card left alone'
    assert not (root/'mnt/mmc/.ratings.tsv.tmp').exists()


def longer_copy(root, one=None):
    full_copy(root)
    (root/'mnt/mmc/.ratings.tsv').write_text(RC_HEAD + ''.join(f'song\t2\t0\t/mnt/mmc/old{i}.flac\t\n' for i in range(10)))
    if one:
        (root/'mnt/mmc/.ratings.tsv.1').write_text(RC_HEAD + ''.join(f'song\t2\t0\t/mnt/mmc/x{i}.flac\t\n' for i in range(one)))


@pytest.mark.parametrize('prepare', [longer_copy])
def test_a_copy_with_more_lines_is_kept_as_dot_1(run):
    """ratings.c rc_write: a lost table or a half-built library must not take the only copy"""
    root, pl = run
    old = (root/'mnt/mmc/.ratings.tsv').read_text()
    assert copy_text(root, want=COPY_WANT) == COPY_WANT
    assert (root/'mnt/mmc/.ratings.tsv.1').read_text() == old


@pytest.mark.parametrize('prepare', [lambda root: longer_copy(root, one=20)])
def test_a_dot_1_with_more_lines_still_is_left_as_it_is(run):
    root, pl = run
    one = (root/'mnt/mmc/.ratings.tsv.1').read_text()
    assert copy_text(root, want=COPY_WANT) == COPY_WANT
    assert (root/'mnt/mmc/.ratings.tsv.1').read_text() == one


def away_card(root):
    full_copy(root)
    card_in(root, mounted=False)


@pytest.mark.parametrize('prepare', [away_card])
def test_with_the_card_away_the_copy_waits_for_it(run):
    root, pl = run
    assert copy_text(root, secs=8) is None, 'shared over USB meanwhile: nothing written'
    card_in(root)
    assert copy_text(root, secs=12) == COPY_WANT, 'written once the card is back'


def server_rated(root):
    rated_card(root, songs=[('/mnt/mmc/.navi/cat/al1/s2.flac', 2)],
               albums=[(album_key('Up', '', '/mnt/mmc/.navi/cat/al1/s1.flac'), 5)])
    catalogue(root, listening=False)
    db = sqlite3.connect(root/'mnt/mmc/.vamp/catalogue.db')
    db.execute('alter table servertable add column albumsonger')
    db.commit()
    db.close()


@pytest.mark.parametrize('prepare', [server_rated])
def test_a_server_song_and_album_are_in_the_copy_by_their_rows(run):
    """the card catalogue's servertable, after the library: its songs' stars under their row's fileurl"""
    root, pl = run
    want = RC_HEAD + 'album\t5\tUp\t\t/mnt/mmc/.navi/cat/al1\n' + 'song\t2\t0\t/mnt/mmc/.navi/cat/al1/s2.flac\t\n'
    assert copy_text(root) == want


# ---- albums' hearts (docs/playd.md#albums-hearts) ----

def album_words(root):
    data = (root/'mnt/data/ringnav-album-ratings').read_bytes()
    return list(struct.unpack(f'<{len(data) // 4}I', data))


def albums_card(root):
    rated_card(root, albums=[(SECOND, 2)])
    apps(root, navi=2)
    db = sqlite3.connect(root/'mnt/data/database.db')  # another First by Zed, and Second's second disc
    db.executemany('insert into songtable(id, fileurl, name, songer, album, track, albumsonger) values (?, ?, ?, ?, ?, 0, ?)',
                   [(7, '/mnt/mmc/Zed/z.flac', 'Zee', 'Zed', 'first', 'Zed'), (8, '/mnt/mmc/Music/CD2/x.flac', 'Ex', 'Cy', 'Second', None)])
    db.commit()
    db.close()


@pytest.mark.parametrize('prepare', [albums_card])
def test_an_album_made_a_favourite_likes_its_songs_and_unmade_takes_them_out(run):
    """ratings.c rate_album_favs: an album at 5 hearts in ringnav-album-ratings (keyed by coverflow.c album_ident) puts
    its songs in My Fav, each told to the servers as a like; back to 0 takes them out; the stars left alone"""
    root, pl = run
    send(root, '72 album 5 1')
    assert wait_for_value(lambda: acks(root)[:1], [(72, 0)]), acks(root)
    w = album_words(root)
    assert len(w) == 4096 and w[4094] == RATE_LAYOUT and rate_find(w, FIRST) == 5 and rate_find(w, SECOND) == 2
    assert likes(root) == [A, B], 'First by Ann: a.flac and b.mp3, not first by Zed'
    key = lambda p: '%08x' % listen_key(p)
    assert [l[:3] for l in out_lines(root, 'navi')] == [[key(A), '', 'like=1'], [key(B), '', 'like=1']]
    assert rate_find(rate_words(root), listen_key(A)) == 0, 'the songs\' stars left alone'
    send(root, '73 album 0 2')
    assert wait_for_value(lambda: acks(root)[:1], [(73, 0)])
    assert rate_find(album_words(root), FIRST) == 0 and likes(root) == []
    assert [l[2] for l in out_lines(root, 'navi')][2:] == ['like=0', 'like=0']
    send(root, '74 album 3 1', '75 album 5 999')
    assert wait_for_value(lambda: acks(root)[:2], [(75, 3), (74, 1)]), 'no Rate Album; 3 for no such song'
    assert rate_find(album_words(root), SECOND) == 2, 'a kept 2 stays'
    want = RC_HEAD + 'album\t2\tSecond\t\t/mnt/mmc/Music\n'
    assert copy_text(root, want=want) == want, 'the card copy follows'
    send(root, '77 album 5 3')
    assert wait_for_value(lambda: acks(root)[:1], [(77, 0)])
    assert likes(root) == sorted([CD, '/mnt/mmc/Music/CD2/x.flac']), 'a disc folder is its album\'s'


def server_album(root):
    card_in(root)
    catalogue(root, listening=False)
    db = sqlite3.connect(root/'mnt/mmc/.vamp/catalogue.db')
    db.execute('alter table servertable add column albumsonger')
    db.commit()
    db.close()


@pytest.mark.parametrize('prepare', [server_album])
def test_a_server_album_s_favourite_likes_its_catalogue_rows(run):
    root, pl = run
    send(root, f'76 album 5 {SERVER + 2}')
    assert wait_for_value(lambda: acks(root)[:1], [(76, 0)]), acks(root)
    assert rate_find(album_words(root), album_key('Up', '', '/mnt/mmc/.navi/cat/al1/s2.flac')) == 5
    assert likes(root) == ['/mnt/mmc/.navi/cat/al1/s1.flac', '/mnt/mmc/.navi/cat/al1/s2.flac']


# ---- a streamed queue at a restore (docs/playd.md#a-streamed-queue-at-a-restore) ----

S_ONE, S_TWO, S_THREE = (f'/mnt/mmc/.navi/stream/a/hi/x/Cloud {n} [s{i}].flac' for i, n in ((1, 'One'), (2, 'Two'), (3, 'Three')))


def read_tail(root):
    buf = (root/'mnt/mmc/.q2pod/ringnav-queue-stream').read_bytes()
    magic, check, total, k = struct.unpack('<4I', buf[:16])
    assert magic == 0x51325254 and check == fnv_bytes(buf[8:]), 'playback.c save_tail\'s magic and checksum'
    paths = buf[16:].split(b'\0')[:-1]
    assert len(paths) == k and buf.endswith(b'\0')
    return total, [p.decode() for p in paths]


def tail(total, paths):
    body = struct.pack('<2I', total, len(paths)) + b''.join(p.encode() + b'\0' for p in paths)
    return struct.pack('<2I', 0x51325254, fnv_bytes(body)) + body


@pytest.mark.parametrize('config', [MEMORY])
def test_an_answer_s_queue_is_kept_with_its_songs_still_to_come_in_the_tail(run):
    """playback.c playback_save and save_tail: the songs on the card in the snapshot, the m3u's songs from the one waited
    for on in .q2pod/ringnav-queue-stream, named by the snapshot's checksum"""
    root, pl = run
    card_in(root)
    sock = catalogue(root)
    play_list(root, [SERVER + 1, SERVER + 2], 0)
    assert wait_for(root/'tmp/q2-navi.catplay')
    land(root, S_ONE)
    answer(root, S_ONE, S_TWO, S_THREE)
    pl.pump(1.0)
    assert pl.songs() == [('set-songurl', S_ONE)]
    assert wait_for_value(lambda: (root/'mnt/mmc/.q2pod/ringnav-queue-stream').exists() and read_tail(root)[1], [S_TWO, S_THREE])
    h = read_snapshot(root)
    assert (h['paths'], h['pos']) == ([S_ONE], 0) and read_tail(root)[0] == h['sum']
    land(root, S_TWO)
    assert wait_for_value(lambda: read_snapshot(root)['paths'], [S_ONE, S_TWO]), 'the song landed joins the snapshot'
    assert wait_for_value(lambda: read_tail(root), (read_snapshot(root)['sum'], [S_THREE]))
    sock.close()


def stream_kept(resume=1, landed=(S_ONE,), tail_=(S_THREE,)):
    def prep(root):
        kept([S_ONE, S_TWO], 0, 40)(root)
        _, total = snapshot([S_ONE, S_TWO], 0, 0)
        if tail_:
            (root/'mnt/mmc/.q2pod/ringnav-queue-stream').write_bytes(tail(total, list(tail_)))
        catalogue(root, listening=False)
        apps(root, navi=0)
        (root/'mnt/mmc/.navi/q2app').write_text(f'name=navi\nresume={resume}\n')
        land(root, *landed)
        s = socket.socket(socket.AF_UNIX)  # the app listening: its socket file there
        s.bind(str(root/'tmp/q2-navi.browse.sock'))
        s.close()
    return prep


def resume_ask(root, secs=4.0):
    p = root/'tmp/q2-navi.resume'
    assert wait_for(p, secs), 'the request written once the app listens'
    lines = p.read_text().splitlines()
    return lines[0].split(), lines[1:]


@pytest.mark.parametrize('config, prepare', [(MEMORY, stream_kept())])
def test_a_restored_stream_asks_its_app_for_the_songs_not_on_the_card_and_plays_on_from_its_answer(run):
    """addon.c addon_resume_ask and resume_keeps: the request (seq, the current song's index, its second, paused), every
    saved song's path; the answer's first song the one restored, kept paused at its place, nothing loaded"""
    root, pl = run
    head, paths = resume_ask(root)
    assert head[1:] == ['0', '40', 'paused'] and paths == [S_ONE, S_TWO, S_THREE], (head, paths)
    n = now(root, 0.3)
    assert (n['state'], n['qlen'], n['title']) == ('2', '1', 'Cloud One'), 'the song on the card meanwhile'
    land(root, S_TWO)
    (root/'tmp/q2-navi.state').write_text(f'status=idle\nresumeack={head[0]} 0\n')
    answer(root, S_ONE, S_TWO, S_THREE, seq=head[0])
    assert wait_for_value(lambda: now(root, 0.2)['qlen'], '2'), 'the answer\'s songs after the first'
    n = now(root, 0.3)
    assert (n['state'], n['title']) == ('2', 'Cloud One') and pl.songs() == [], 'still paused at its place, nothing loaded'
    land(root, S_THREE)
    assert wait_for_value(lambda: now(root, 0.2)['qlen'], '3'), 'and grows as any answer'
    fifo(root, 'resume')
    pl.pump()
    assert pl.songs()[0] == ('set-songurl', S_ONE) and 'ss=40' in pl.got[0][1]


@pytest.mark.parametrize('config, prepare', [(MEMORY, stream_kept())])
def test_a_declined_resume_leaves_the_songs_on_the_card(run):
    root, pl = run
    head, _ = resume_ask(root)
    (root/'tmp/q2-navi.state').write_text(f'resumeack={head[0]} 2\n')
    time.sleep(0.5)
    answer(root, S_ONE, S_TWO, seq=head[0])
    land(root, S_TWO)
    time.sleep(1.0)
    assert now(root)['qlen'] == '1', 'declined: a late .play of that seq is not played'


@pytest.mark.parametrize('config, prepare', [(MEMORY, stream_kept())])
def test_an_answer_starting_with_another_song_is_not_taken(run):
    root, pl = run
    head, _ = resume_ask(root)
    land(root, S_TWO, S_THREE)
    answer(root, S_TWO, S_THREE, seq=head[0])
    time.sleep(1.5)
    n = now(root)
    assert (n['qlen'], n['title']) == ('1', 'Cloud One')


@pytest.mark.parametrize('config, prepare', [(MEMORY, stream_kept(resume=0)), (MEMORY, stream_kept(landed=(S_ONE, S_TWO), tail_=()))])
def test_no_ask_without_resume_1_or_with_every_saved_song_on_the_card(run):
    root, pl = run
    assert not wait_for(root/'tmp/q2-navi.resume', 2.5)
    assert now(root)['title'] == 'Cloud One'


# ---- speed per folder (docs/playd.md#speed) ----

def speed_record(folder, mode):
    """patch/playback.c's folder_speed: the folder's path zero-padded to 1024 bytes and the mode as a 32-bit word"""
    return folder.encode().ljust(1024, b'\0') + struct.pack('<I', mode)


def speed_name(folder):
    """/mnt/data/ringnav-speed-%08x: coverflow.c's fnv, FNV-1a and its separator"""
    h = 2166136261
    for b in folder.encode():
        h = ((h ^ b) * 16777619) & 0xffffffff
    return f'ringnav-speed-{(h * 16777619) & 0xffffffff:08x}'


def test_a_folder_s_saved_speed_is_sent_before_its_song_opens(run):
    """today's Vamp's file, as playback.c writes it: its folder's songs open at its mode, another folder's at normal"""
    root, pl = run
    (root/'mnt/data'/speed_name('/mnt/mmc/Music/')).write_bytes(speed_record('/mnt/mmc/Music/', 2))
    play_list(root, [1], 0)
    pl.pump()
    assert pl.got[:2] == [('mcl-playspeed', '2'), ('set-songurl', pl.got[1][1])] and pl.songs() == [('set-songurl', '/mnt/mmc/Music/a.flac')], pl.got
    a = Api(root)
    a.line()
    a.say('speed')
    assert a.line() == 'speed mode=2 folder=1'


@pytest.mark.parametrize('record', ['other', 'mode', 'short'])
def test_a_speed_file_that_is_not_the_folder_s_reads_as_normal(run, record):
    """a hash's collision (another folder's path), a mode past 3 and a cut file each play at normal speed"""
    root, pl = run
    data = {'other': speed_record('/mnt/mmc/Other/', 2), 'mode': speed_record('/mnt/mmc/Music/', 4),
            'short': speed_record('/mnt/mmc/Music/', 2)[:1027]}[record]
    (root/'mnt/data'/speed_name('/mnt/mmc/Music/')).write_bytes(data)
    play_list(root, [1], 0)
    pl.pump()
    assert 'mcl-playspeed' not in pl.names(), pl.got


def test_speed_is_saved_for_the_folder_heard_at_once_and_kept_for_its_next_song(run):
    root, pl = run
    play_list(root, [1, 2], 0)
    pl.pump()
    a = Api(root)
    a.line()
    a.say('speed 3')
    assert a.line() == 'ok'
    pl.pump()
    assert pl.got[-1] == ('mcl-playspeed', '3')
    assert (root/'mnt/data'/speed_name('/mnt/mmc/Music/')).read_bytes() == speed_record('/mnt/mmc/Music/', 3)
    assert not list((root/'mnt/data').glob('*.tmp'))
    fifo(root, 'next')
    pl.pump()
    assert pl.names().count('mcl-playspeed') == 1, 'the same folder: the player has it already'
    a.say('speed 9')
    assert a.line() == 'err speed 9'


def test_a_song_from_a_folder_at_another_speed_is_not_sent_ahead_and_opens_at_its_own(run):
    """ringnav_open_preload: a preload opens at the speed it was sent at, so none across a change of speed"""
    root, pl = run
    (root/'mnt/data'/speed_name('/mnt/mmc/Music/')).write_bytes(speed_record('/mnt/mmc/Music/', 1))
    db = sqlite3.connect(root/'mnt/data/database.db')
    db.execute("insert into songtable values (7, '/mnt/mmc/Podcasts/Show/ep1.mp3', 'Episode', 'Host', 'Show', 0)")
    db.commit()
    db.close()
    play_list(root, [1, 7], 0)
    pl.pump()
    heard(root, pl, 20, [15, 16, 17])
    assert 'set-gapless' not in pl.names(), pl.got
    pl.say('player-status', 'exit')
    pl.pump(0.6)
    assert pl.got[-2:] == [('mcl-playspeed', '0'), ('set-songurl', pl.got[-1][1])] and pl.songs()[-1][1] == '/mnt/mmc/Podcasts/Show/ep1.mp3', pl.got


def test_a_stream_takes_a_speed_for_itself_unsaved_and_the_next_song_its_folder_s(run):
    root, pl = run
    a = Api(root)
    a.line()
    a.say('source http://radio.example/live')
    assert a.line() == 'ok'
    pl.pump()
    a.say('speed 1')
    assert a.line() == 'ok'
    a.say('speed')
    assert a.line() == 'speed mode=1 folder=0'
    assert not list((root/'mnt/data').glob('ringnav-speed-*'))
    a.say('focus release')
    assert a.line() == 'ok'
    play_list(root, [1], 0)
    pl.pump()
    assert pl.got[-2:] == [('mcl-playspeed', '0'), ('set-songurl', pl.got[-1][1])], pl.got


def test_a_player_started_again_is_sent_the_speed_at_the_next_song(run):
    root, pl = run
    (root/'mnt/data'/speed_name('/mnt/mmc/Music/')).write_bytes(speed_record('/mnt/mmc/Music/', 2))
    play_list(root, [1], 0)
    pl.pump()
    pl.s.close()
    assert now(root)['state'] == '0'
    pl2 = Player(root)
    fifo(root, 'resume')
    pl2.pump()
    assert ('mcl-playspeed', '2') in pl2.got, pl2.got


# ---- a CUE track's own key (docs/playd.md#cue-tracks) ----

def cue_key(path, start):
    """listen_key with a CUE track's start mixed in, as today's Vamp keys a track: FNV-1a over its 32-bit word"""
    h = listen_key(path)
    if start:
        for b in struct.pack('<i', start):
            h = ((h ^ b) * 16777619) & 0xffffffff
    return h | (not h)


@pytest.mark.parametrize('prepare', [cue_rows])
def test_a_cue_file_s_tracks_keep_stars_of_their_own_and_the_first_its_file_s(run):
    """the first track (start 0) keeps the key a whole file has, so stars kept before stay with it; the others theirs"""
    root, pl = run
    a = Api(root)
    a.line()
    for line in ('rate 2 50', 'rate 4 51', 'rate 5 53'):
        a.say(line)
        assert a.line() == 'ok', line
    w = rate_words(root)
    assert (rate_find(w, listen_key('/mnt/mmc/live.flac')), rate_find(w, cue_key('/mnt/mmc/live.flac', 4)),
            rate_find(w, listen_key('/mnt/mmc/whole.flac'))) == (2, 4, 5)
    a.say('rating 51')
    assert a.line() == 'rating id=51 stars=4 liked=0'
    a.say('rating 52')
    assert a.line() == 'rating id=52 stars=0 liked=0'
    play_list(root, [52, 50], 0)
    pl.pump()
    assert now(root)['hearts'] == '0', 'the playing track: its own stars'
    a.say('rate 3 0')
    assert a.line() == 'ok'
    assert rate_find(rate_words(root), cue_key('/mnt/mmc/live.flac', 7)) == 3


def long_cue_rows(root):
    db = sqlite3.connect(root/'mnt/data/database.db')
    db.execute('alter table songtable add column time integer')
    db.execute('alter table songtable add column time_end integer')
    db.executemany('insert into songtable values (?, ?, ?, ?, ?, 0, ?, ?)',
                   [(60, '/mnt/mmc/set.flac', 'Side A', 'Dee', 'Set', 0, 100), (61, '/mnt/mmc/set.flac', 'Side B', 'Dee', 'Set', 100, 200)])
    db.commit()
    db.close()


@pytest.mark.parametrize('prepare', [long_cue_rows])
def test_a_cue_track_s_listen_counts_under_its_own_key(run):
    root, pl = run
    card_in(root)
    play_list(root, [61], 0)
    pl.pump()
    heard(root, pl, 200, range(100, 160))
    assert plays(root)[0] == (cue_key('/mnt/mmc/set.flac', 100), 1), plays(root)[:2]


def book_cue_rows(root):
    """a spoken CUE book: two tracks of one file (resumed at any length)"""
    db = sqlite3.connect(root/'mnt/data/database.db')
    db.execute('alter table songtable add column time integer')
    db.execute('alter table songtable add column time_end integer')
    db.executemany('insert into songtable values (?, ?, ?, ?, ?, 0, ?, ?)',
                   [(70, '/mnt/mmc/Audiobooks/b.flac', 'Part 1', 'Eff', 'Book', 0, 4000),
                    (71, '/mnt/mmc/Audiobooks/b.flac', 'Part 2', 'Eff', 'Book', 4000, 8000)])
    db.commit()
    db.close()


@pytest.mark.parametrize('prepare', [book_cue_rows])
def test_a_cue_book_keeps_one_place_as_its_file_s_and_each_track_goes_back_only_to_its_own(run):
    """playback.c's resume_key is the file's: a CUE book's place is kept in file seconds, and gone back to only by the
    track whose span holds it"""
    root, pl = run
    card_in(root)
    play_list(root, [71], 0)
    pl.pump()
    heard(root, pl, 8000, list(range(4000, 4100, 3)) + [4100, 4100, 4100])
    assert spots(root)[0] == (path_key('/mnt/mmc/Audiobooks/b.flac'), 4100), spots(root)[:2]
    play_list(root, [71], 0)
    pl.pump()
    heard(root, pl, 8000, [4001, 4002, 4003])
    assert ('mcl-seek', '4100') in pl.got, pl.got[-4:]
    heard(root, pl, 8000, [4100, 4101])  # where the seek put it (the stand-in reports what it is told)
    sent = len(pl.got)
    play_list(root, [70], 0)
    pl.pump()
    heard(root, pl, 8000, [1, 2, 3, 4])
    assert 'mcl-seek' not in [n for n, _ in pl.got[sent:]], ('a place in Part 2: Part 1 starts at its own start', pl.got[sent:])
    assert spots(root)[0] == (path_key('/mnt/mmc/Audiobooks/b.flac'), 4101), ('kept for Part 2', spots(root)[:2])


# ---- gapless (docs/playd.md#gapless) ----

def test_the_next_song_is_sent_ahead_six_seconds_before_the_end_and_plays_on_with_nothing_sent(run):
    """demo's mclAutoChange: Gapless on, a song of 3 s or more under 6 s from its end: set-gapless for the next, its
    cache -1, Gapless 1 and no hardware type; the end's exit then sends nothing and Now Playing is on the next"""
    root, pl = run
    play_list(root, [1, 2], 0)
    pl.pump()
    heard(root, pl, 20, range(10, 15))
    assert 'set-gapless' not in pl.names(), 'six seconds from the end and more: not yet'
    heard(root, pl, 20, [15, 16])
    assert [g for g in pl.got if g[0] == 'set-gapless'] == [('set-gapless', '/mnt/mmc/Music/b.mp3|ss=0|-1|20|1|90')]
    sent = len(pl.got)
    pl.say('player-status', 'exit')
    pl.pump(0.6)
    assert pl.got[sent:] == [], 'the player plays it on alone'
    n = now(root, 0.3)
    assert (n['id'], n['title'], n['state']) == ('2', 'Beta', '1'), n
    heard(root, pl, 20, [16, 17])
    assert [g[0] for g in pl.got].count('set-gapless') == 1, 'the last song: nothing ahead'


@pytest.mark.parametrize('config', [CONFIG.replace('GAPLESS=1', 'GAPLESS=0')])
def test_with_gapless_off_nothing_is_sent_ahead_and_the_g_field_is_0(run):
    root, pl = run
    play_list(root, [1, 2], 0)
    pl.pump()
    assert pl.got[0][1].endswith('|0|17|90')
    heard(root, pl, 20, [15, 16, 17])
    assert 'set-gapless' not in pl.names()
    pl.say('player-status', 'exit')
    pl.pump(0.6)
    assert pl.songs()[-1] == ('set-songurl', '/mnt/mmc/Music/b.mp3')


@pytest.mark.parametrize('ids', [[5, 1], [1, 5]])
def test_a_dsd_file_either_side_is_never_sent_ahead(run, ids):
    root, pl = run
    play_list(root, ids, 0)
    pl.pump()
    heard(root, pl, 20, [15, 16, 17])
    assert 'set-gapless' not in pl.names()


def test_a_short_song_is_not_sent_ahead_and_a_change_closes_a_preload(run):
    root, pl = run
    play_list(root, [1, 2, 3], 0)
    pl.pump()
    heard(root, pl, 2, [0, 1])
    assert 'set-gapless' not in pl.names(), 'under 3 s'
    heard(root, pl, 20, [15])
    assert 'set-gapless' in pl.names()
    fifo(root, 'next')
    pl.pump()
    names = pl.names()
    assert names[names.index('set-gapless') + 1:][:2] == ['mcl-closegapless', 'set-nexturl'], names


# ---- Mono Audio, Swap L/R and Smart Crossfade (docs/playd.md#mono-swap-and-crossfade) ----

XFADE = CONFIG.replace('THEME=0\n', 'THEME=0\nXFADE=1\n')


def word(root, name):
    p = root/'tmp'/name
    return struct.unpack('<i', p.read_bytes()[:4])[0] if p.exists() else None


def fade_card(root):
    album_artists(root, {1: 'Ann', 2: 'Ann'})
    land(root, A, B, CD)


@pytest.mark.parametrize('config, prepare', [(XFADE, fade_card)])
def test_a_change_to_another_album_fades_and_one_within_an_album_stays_gapless(run):
    """crossfade.c xfade_poll: XF_FALLBACK_MS with XF_SMART for a next song of another album, its two paths in
    q2xfade.next; 0 within an album; a stop moves the count above XF_STOPS"""
    root, pl = run
    play_list(root, [1, 3], 0)
    pl.pump()
    assert wait_for_value(lambda: (word(root, 'q2xfade') or 0) & 0xffff, 5000 | 0x8000)
    assert (root/'tmp/q2xfade.next').read_text() == f'{A}\n{CD}\n'
    stops = word(root, 'q2xfade') >> 16
    play_list(root, [1, 2], 0)
    pl.pump()
    assert wait_for_value(lambda: word(root, 'q2xfade') & 0xffff, 0), 'First to First: gapless, no fade'
    fifo(root, 'stop')
    pl.pump()
    assert wait_for_value(lambda: word(root, 'q2xfade') >> 16, stops + 1), 'the stop counted'
    play_list(root, [1, 2], 0, shuffle=1)
    pl.pump()
    assert wait_for_value(lambda: word(root, 'q2xfade') & 0xffff, 5000 | 0x8000), 'a shuffle always fades'


@pytest.mark.parametrize('config, prepare', [(CONFIG, fade_card), (XFADE.replace('GAPLESS=1', 'GAPLESS=0'), fade_card)])
def test_no_fade_without_smart_crossfade_or_gapless(run):
    root, pl = run
    play_list(root, [1, 3], 0)
    pl.pump(1.0)
    assert not (root/'tmp/q2xfade').exists() or word(root, 'q2xfade') & 0xffff == 0


def old_mono(root):
    (root/'tmp/q2mono').write_bytes(struct.pack('<i', 7))
    (root/'mono.ino').write_text(str((root/'tmp/q2mono').stat().st_ino))


@pytest.mark.parametrize('config, prepare', [(CONFIG.replace('THEME=0\n', 'THEME=0\nMONO=1\nSWAPLR=1\n'), old_mono)])
def test_mono_and_swap_are_the_player_s_words_changed_in_place(run):
    """crossfade.c mono_sync: Q2POD MONO and SWAPLR in /tmp/q2mono and /tmp/q2swap, an int each the player maps; a file
    there already is taken as it is, and a change is written in place"""
    root, pl = run
    ino = int((root/'mono.ino').read_text())  # the one there before q2playd started
    assert wait_for_value(lambda: (word(root, 'q2mono'), word(root, 'q2swap')), (1, 1))
    assert (root/'tmp/q2mono').stat().st_ino == ino, 'the mapping the player holds is the one written'
    swap_ino = (root/'tmp/q2swap').stat().st_ino
    (root/'mnt/data/config.ini').write_text(CONFIG.replace('THEME=0\n', 'THEME=0\nMONO=0\nSWAPLR=0\nX=1\n'))
    assert wait_for_value(lambda: (word(root, 'q2mono'), word(root, 'q2swap')), (0, 0))
    assert ((root/'tmp/q2mono').stat().st_ino, (root/'tmp/q2swap').stat().st_ino) == (ino, swap_ino)


def test_with_mono_and_swap_off_no_word_is_made(run):
    root, pl = run
    play_list(root, [1], 0)
    pl.pump(1.0)
    assert not (root/'tmp/q2mono').exists() and not (root/'tmp/q2swap').exists()


# ---- an app's sleep timer (docs/playd.md#an-apps-sleep-timer): addon.c sleep_read, sleep_check ----

def sleep_file(root, app, text):
    (root/f'tmp/q2-{app}.sleep.new').write_text(text)
    os.replace(root/f'tmp/q2-{app}.sleep.new', root/f'tmp/q2-{app}.sleep')


def playing(root, pl, ids=(1, 2)):
    play_list(root, list(ids), 0)
    pl.pump()
    assert wait_for_value(lambda: now(root, 0)['state'], '1')


def test_an_app_s_sleep_timer_pauses_at_its_time_and_its_file_goes(run):
    root, pl = run
    playing(root, pl)
    sleep_file(root, 'podcasts', f'until {int(time.time()) + 2}\n')
    time.sleep(1.0)
    assert now(root, 0)['state'] == '1' and (root/'tmp/q2-podcasts.sleep').exists(), 'not yet'
    assert wait_for_value(lambda: now(root, 0)['state'], '2', 4), now(root, 0)
    pl.pump()
    assert 'mcl-pause' in pl.names(), pl.names()
    assert wait_for_value(lambda: (root/'tmp/q2-podcasts.sleep').exists(), False), 'done: the app\'s sign no timer runs'


@pytest.mark.parametrize('text, pauses', [('until {due}\n', True), ('until {stale}\n', False), ('until {far}\n', False),
                                          ('until 12x\n', False), ('until \n', False), ('soon\n', False)])
def test_a_time_already_due_pauses_at_once_and_a_stale_or_bad_one_is_let_go(run, text, pauses):
    """due (past by under a minute) pauses at once; past by more (a time slept through), more than a week away, or
    not a time is dropped without a pause; the file goes either way"""
    root, pl = run
    playing(root, pl)
    t = int(time.time())
    sleep_file(root, 'podcasts', text.format(due=t - 10, stale=t - 120, far=t + 8 * 24 * 3600))
    assert wait_for_value(lambda: (root/'tmp/q2-podcasts.sleep').exists(), False, 4), text
    assert now(root, 0.3)['state'] == ('2' if pauses else '1'), text


def test_the_app_removing_its_file_cancels_its_timer(run):
    root, pl = run
    playing(root, pl)
    sleep_file(root, 'podcasts', f'until {int(time.time()) + 2}\n')
    time.sleep(1.2)
    os.unlink(root/'tmp/q2-podcasts.sleep')
    time.sleep(2.5)
    assert now(root, 0)['state'] == '1', 'cancelled'


def test_another_app_s_timer_replaces_the_first_and_removes_its_file(run):
    root, pl = run
    playing(root, pl)
    sleep_file(root, 'one', f'until {int(time.time()) + 100}\n')
    time.sleep(1.2)
    sleep_file(root, 'two', f'until {int(time.time()) + 2}\n')
    assert wait_for_value(lambda: (root/'tmp/q2-one.sleep').exists(), False, 3), 'the first gives way'
    assert wait_for_value(lambda: now(root, 0)['state'], '2', 4)
    assert not (root/'tmp/q2-two.sleep').exists()


def test_end_pauses_the_next_song_at_its_start_when_the_song_playing_ends(run):
    root, pl = run
    playing(root, pl)
    sleep_file(root, 'podcasts', 'end\n')
    time.sleep(1.2)
    assert now(root, 0)['state'] == '1' and (root/'tmp/q2-podcasts.sleep').exists()
    pl.say('player-status', 'exit')
    pl.pump()
    assert wait_for_value(lambda: now(root, 0)['state'], '2', 3), now(root, 0)
    pl.pump()
    assert pl.songs()[-1][1] == '/mnt/mmc/Music/b.mp3' and pl.names()[-1] == 'mcl-pause', pl.got[-3:]
    assert wait_for_value(lambda: (root/'tmp/q2-podcasts.sleep').exists(), False)


def test_end_is_let_go_when_playback_stops_or_nothing_plays(run):
    root, pl = run
    sleep_file(root, 'idle', 'end\n')
    assert wait_for_value(lambda: (root/'tmp/q2-idle.sleep').exists(), False, 3), 'nothing playing: dropped'
    playing(root, pl)
    sleep_file(root, 'podcasts', 'end\n')
    time.sleep(1.2)
    fifo(root, 'stop')
    assert wait_for_value(lambda: (root/'tmp/q2-podcasts.sleep').exists(), False, 6), 'stopped 3 s: let go'


# ---- Find My Vamp (docs/playd.md#find-my-vamp) ----

class FakeSys:
    """q2sysd's socket (Q2SYS/1): the commands it was sent, each answered self.answer"""
    def __init__(self, root, answer='ok'):
        import threading
        self.lines, self.answer = [], answer
        (root/'run/vamp').mkdir(parents=True, exist_ok=True)
        self.s = socket.socket(socket.AF_UNIX)
        self.s.bind(str(root/'run/vamp/sys.sock'))
        self.s.listen(4)
        threading.Thread(target=self.serve, daemon=True).start()

    def serve(self):
        while True:
            try:
                c, _ = self.s.accept()
            except OSError:
                return
            f = c.makefile('rw')
            for line in f:
                line = line.rstrip('\n')
                if line != 'Q2SYS/1':
                    self.lines.append(line)
                f.write(('Q2SYS/1 ok' if line == 'Q2SYS/1' else self.answer) + '\n')
                f.flush()
            c.close()


def test_find_from_car_remote_is_q2sysd_s_jingle_and_the_now_file_says_find(run):
    """coda_rc_shim.c "find" and "find stop": 0 once it plays; find=1 in the now file while q2sysd's mark is there"""
    root, pl = run
    s = FakeSys(root)
    send(root, '90 find')
    assert wait_for_value(lambda: acks(root)[:1], [(90, 0)]) and s.lines == ['find']
    (root/'run/vamp/finding').write_text('1\n')
    assert wait_for_value(lambda: now(root, 0.2).get('find'), '1')
    send(root, '91 find stop')
    assert wait_for_value(lambda: acks(root)[:1], [(91, 0)]) and s.lines == ['find', 'find stop']
    (root/'run/vamp/finding').unlink()
    assert wait_for_value(lambda: 'find' in now(root, 0.2), False)


@pytest.mark.parametrize('answer', [None, 'err find'])
def test_find_with_no_buzzer_or_no_q2sysd_is_unavailable(run, answer):
    root, pl = run
    if answer:
        FakeSys(root, answer)
    send(root, '92 find')
    assert wait_for_value(lambda: acks(root)[:1], [(92, 2)]), 'the shim\'s 2, UNAVAILABLE'



# ---- the DAC's output (docs/playd.md#the-dacs-output) ----

def dac_calls(root):
    p = root/'dacpower.log'
    return p.read_text().splitlines() if p.exists() else []


def jacks(root, po, bal):
    (root/'run/vamp').mkdir(parents=True, exist_ok=True)
    (root/'run/vamp/jack.tmp').write_text(f'po={po} bal={bal}\n')
    (root/'run/vamp/jack.tmp').rename(root/'run/vamp/jack')


@pytest.mark.parametrize('bal, mode', [(0, '0'), (1, '1')])
def test_a_song_s_start_readies_the_jack_in_use_and_powers_the_dac(run, bal, mode):
    """config_outputchannel(g_headset_output, 2) before the player plays: mclSetHeadsetMode (0xc0044d1c, 1 the 4.4 mm
    jack when plugged, else the 3.5 mm) and mclSetDacPwr(1) (0xc0044d1a)"""
    root, pl = run
    jacks(root, 1, bal)
    play_list(root, [1, 2], 0)
    pl.pump()
    assert dac_calls(root) == [f'1c {mode}', '1a 1'], dac_calls(root)
    fifo(root, 'next')
    pl.pump()
    assert dac_calls(root) == [f'1c {mode}', '1a 1'] * 2, 'again at each start, as stock sends them'


def test_a_plug_while_playing_switches_the_jack_and_bluetooth_powers_the_dac_off(run):
    """config_bal_output's insert while playing; config_outputchannel's Bluetooth: mclSetDacPwr(0)"""
    root, pl = run
    jacks(root, 1, 0)
    play_list(root, [1], 0)
    pl.pump()
    jacks(root, 1, 1)
    assert wait_for_value(lambda: dac_calls(root)[2:], ['1c 1', '1a 1']), dac_calls(root)
    a = api(root)
    a.say('output bluetooth')
    assert a.line() == 'ok'
    assert wait_for_value(lambda: dac_calls(root)[4:], ['1a 0'])


def test_thirty_seconds_with_nothing_playing_power_the_dac_off_and_play_powers_it_again(run):
    """check_dacoff_state: a count each second while not playing, the DAC off at 31"""
    root, pl = run
    jacks(root, 1, 0)
    play_list(root, [1], 0)
    pl.pump()
    fifo(root, 'pause')
    pl.pump()
    time.sleep(28)
    assert dac_calls(root) == ['1c 0', '1a 1'], 'not before 31 s'
    assert wait_for_value(lambda: dac_calls(root)[2:], ['1a 0'], 6)
    fifo(root, 'resume')
    pl.pump()
    assert dac_calls(root)[3:] == ['1c 0', '1a 1'], dac_calls(root)



def test_the_end_powers_a_powered_dac_off_after_the_queue_is_kept(run):
    """stock's into_poweroff and device_reboot power the DAC off (mclSetDacPwr(0)) before the power goes or the restart:
    here at q2playd's end (rcK's SIGTERM), after the volume and Memory Playback are saved, while a song plays"""
    root, pl = run
    jacks(root, 1, 0)
    play_list(root, [1], 0)
    pl.pump()
    assert dac_calls(root) == ['1c 0', '1a 1'], dac_calls(root)
    pl.proc.terminate()
    assert pl.proc.wait(5) == 0
    assert dac_calls(root) == ['1c 0', '1a 1', '1a 0'], dac_calls(root)


def test_the_end_leaves_a_dac_never_powered_alone(run):
    root, pl = run
    pl.proc.terminate()
    assert pl.proc.wait(5) == 0
    assert dac_calls(root) == [], 'nothing to power off: no ioctl'


# ---- Key Tone (docs/playd.md#key-tone) ----

def test_a_click_goes_to_the_player_whoever_holds_it(run):
    """{mcl-click\\KIND} to q2player, the queue's or a source's (the radio's receiver, a cast): a source plays through
    the same q2player, so its click mixes in as the queue's does"""
    root, pl = run
    a = api(root)
    a.say('click wheel')
    assert a.line() == 'ok'
    a.say('click button')
    assert a.line() == 'ok'
    pl.pump()
    assert [g for g in pl.got if g[0] == 'mcl-click'] == [('mcl-click', 'wheel'), ('mcl-click', 'button')]
    a.say('source http://192.0.2.1/a.flac')
    assert a.line() == 'ok'
    a.say('click wheel')
    assert a.line() == 'ok', 'a source holds the player'
    pl.pump()
    assert [g for g in pl.got if g[0] == 'mcl-click'][2:] == [('mcl-click', 'wheel')]


# ---- the EQ switch (docs/playd.md#the-eq-switch) ----

class Band(C.Structure):  # patch/peq_types.h, as test/peq.py mirrors it
    _fields_ = [('enabled', C.c_int), ('type', C.c_int), ('frequency', C.c_double), ('gain', C.c_double), ('q', C.c_double)]


class Preset(C.Structure):
    _fields_ = [('count', C.c_int), ('bypass', C.c_int), ('preamp', C.c_double), ('bands', Band * 30),
                ('balance', C.c_double), ('automatic', C.c_int), ('spare', C.c_int)]


class EqState(C.Structure):
    _fields_ = [('mode', C.c_int), ('hold', C.c_int), ('peq', Preset), ('eq3', Preset)]


EQ_OFF, EQ_3, EQ_PEQ = 0, 1, 2
SETEQ = ('mcl-seteq', '|'.join(['0.000000'] * 10) + '|1')  # patch/peq_ui.c peq_stock_eq: stock's call, its flag 1


@pytest.fixture(scope='session')
def level(tmp_path_factory):
    """patch/peq_level.c's peq_headroom as the editor links it, for the cut a state should get (built with q2playd's
    -std=c11, which keeps the compiler from fusing a multiply and add: another build's last bit can differ)"""
    out = tmp_path_factory.mktemp('level')
    subprocess.run(['cc', '-std=c11', '-DPEQ_HOST', '-DPEQ_ROOT=""', '-O2', '-shared', '-fPIC',  # q2playd's flags: one rounding '-I', str(ROOT/'patch'),
                    *(str(ROOT/'patch'/f) for f in ('peq.c', 'hash.c', 'peq_level.c')), '-lm', '-o', str(out/'level.so')], check=True)
    lib = C.CDLL(str(out/'level.so'))
    lib.peq_headroom.argtypes, lib.peq_headroom.restype = [C.POINTER(Preset)], C.c_double
    return lib


def eq_boost(mode=EQ_OFF, hold=0, automatic=0, preamp=0.0):
    """an EQ state whose PEQ is one +6 dB peak at 1 kHz, its preamp as given"""
    s = EqState(mode=mode, hold=hold)
    s.peq.count, s.peq.preamp, s.peq.automatic = 1, preamp, automatic
    s.peq.bands[0] = Band(1, 0, 1000.0, 6.0, 1.0)
    s.eq3.count = 3
    for i, f in enumerate((100.0, 1000.0, 10000.0)):
        s.eq3.bands[i] = Band(1, 0, f, 0.0, 0.7)
    return s


def eq_write(root, s):
    (root/'mnt/data/peq-active').write_bytes(b'Q2PEQ03\0' + bytes(s))


def eq_read(root):
    data = (root/'mnt/data/peq-active').read_bytes()
    assert data[:8] == b'Q2PEQ03\0' and len(data) == 8 + C.sizeof(EqState)
    return EqState.from_buffer_copy(data[8:])


def ini_key(root, key):
    m = re.search(rf'^{key}=(\S*)$', (root/'mnt/data/config.ini').read_text(), re.M)
    return m and m.group(1)


def test_the_eq_switch_turns_peq_on_and_off_as_control_center_s_circle(run):
    """peq_ui.c eq_toggle and eq_commit: Off to PEQ (the EQ page's Enabled switch), back to Off; the state saved, the
    stock switch's [PLAYSET] EQFLAG written, the player told with stock's call"""
    root, pl = run
    a = api(root)
    a.say('eq')
    assert a.line() == 'eq on=0 mode=off', 'no state yet: Off'
    a.say('eq on')
    assert a.line() == 'ok'
    assert eq_read(root).mode == EQ_PEQ and eq_read(root).hold == 0 and ini_key(root, 'EQFLAG') == '1'
    a.say('eq')
    assert a.line() == 'eq on=1 mode=peq'
    pl.pump()
    assert [g for g in pl.got if g[0] == 'mcl-seteq'] == [SETEQ]
    a.say('eq on')
    assert a.line() == 'ok'
    pl.pump()
    assert [g for g in pl.got if g[0] == 'mcl-seteq'] == [SETEQ], 'on already: nothing changes'
    a.say('eq off')
    assert a.line() == 'ok'
    assert eq_read(root).mode == EQ_OFF and ini_key(root, 'EQFLAG') == '0'
    pl.pump()
    assert [g for g in pl.got if g[0] == 'mcl-seteq'] == [SETEQ, SETEQ]
    a.say('eq loud')
    assert a.line() == 'err eq loud'


def test_the_eq_on_saves_auto_s_cut_for_every_rate(run, level):
    """peq_ui.c eq_commit's auto_level, patch/peq_level.c's: a PEQ never picked (0) is Auto, its preamp the cut for
    every standard rate, the same number the editor saves; hold is the open page's and goes (the state written while
    q2playd runs, as today's Vamp's page would have left it)"""
    root, pl = run
    want = level.peq_headroom(C.byref(eq_boost().peq))
    assert want < -3, want
    eq_write(root, eq_boost(EQ_OFF, hold=1, automatic=0))
    a = api(root)
    a.say('eq on')
    assert a.line() == 'ok'
    s = eq_read(root)
    assert (s.mode, s.hold, s.peq.automatic, s.peq.preamp) == (EQ_PEQ, 0, 1, want)


@pytest.mark.parametrize('prepare', [lambda root: eq_write(root, eq_boost(EQ_OFF, automatic=2, preamp=1.5))])
def test_a_picked_preamp_is_kept(run):
    root, pl = run
    a = api(root)
    a.say('eq on')
    assert a.line() == 'ok'
    s = eq_read(root)
    assert (s.mode, s.peq.automatic, s.peq.preamp) == (EQ_PEQ, 2, 1.5)


@pytest.mark.parametrize('prepare', [lambda root: eq_write(root, eq_boost(EQ_3))])
def test_the_3eq_playing_reads_on_and_the_switch_turns_it_off(run):
    """eq_toggle from the 3EQ: Off, as Control Center's circle turns it (peq_ui.c q2eq_poll's note)"""
    root, pl = run
    a = api(root)
    a.say('eq')
    assert a.line() == 'eq on=1 mode=3eq'
    a.say('eq off')
    assert a.line() == 'ok'
    assert eq_read(root).mode == EQ_OFF


@pytest.mark.parametrize('prepare', [lambda root: eq_write(root, eq_boost(EQ_PEQ, hold=1, automatic=1, preamp=-1.0))])
def test_at_start_a_hold_goes_and_auto_is_the_cut_for_every_rate(run, level):
    """peq_ui.c peq_boot: Off's comparison preamp cannot survive a restart, and an Auto saved by another version
    becomes the cut for every rate before anything plays"""
    root, pl = run
    s = eq_read(root)
    assert (s.mode, s.hold, s.peq.automatic, s.peq.preamp) == (EQ_PEQ, 0, 1, level.peq_headroom(C.byref(eq_boost().peq)))


def test_an_eq_state_not_saved_is_an_error_and_nothing_changes(run):
    root, pl = run
    (root/'mnt/data/peq-active.tmp').mkdir()
    a = api(root)
    a.say('eq on')
    assert a.line() == 'err eq on'
    assert not (root/'mnt/data/peq-active').exists() and ini_key(root, 'EQFLAG') is None
    pl.pump()
    assert not [g for g in pl.got if g[0] == 'mcl-seteq']


# ---- EQ bands and presets (docs/playd.md#eq-bands-and-presets) ----

class PeqError(C.Structure):  # patch/peq.h
    _fields_ = [('line', C.c_uint), ('reason', C.c_char_p), ('skipped', C.c_uint), ('what', C.c_char * 24)]


@pytest.fixture(scope='session')
def peq(level):
    """patch/peq.c's own reading and writing, from the same library: what the editor makes of a file"""
    level.peq_import_file.argtypes = [C.c_char_p, C.POINTER(Preset), C.POINTER(PeqError)]
    level.peq_export.argtypes, level.peq_export.restype = [C.POINTER(Preset), C.c_char_p, C.c_uint], C.c_uint
    level.eq_effective.argtypes = [C.POINTER(EqState), C.POINTER(Preset)]
    level.peq_default.argtypes = [C.POINTER(Preset)]
    level.eq3_bands.argtypes = [C.POINTER(Preset), C.POINTER(C.c_double * 3)]
    return level


def num(v):
    """patch/peq.c decimal: the fewer digits of %.15g and %.17g that read back as v"""
    s = f'{v:.15g}'
    return s if float(s) == v else f'{v:.17g}'


def effective(lib, data):
    """what q2player plays from a Q2PEQ03 record (patch/peq.c eq_effective, player/dsp.c)"""
    assert data[:8] == b'Q2PEQ03\0'
    out = Preset()
    lib.eq_effective(C.byref(EqState.from_buffer_copy(data[8:])), C.byref(out))
    return out


def told(pl):
    pl.pump()
    return [g for g in pl.got if g[0] == 'mcl-seteq']


def today(mode=EQ_PEQ):
    """an EQ state today's editor could have saved: three PEQ bands of each kind, a picked preamp, a balance, a 3EQ"""
    s = eq_boost(mode, automatic=2, preamp=-4.5)
    s.peq.count, s.peq.balance, s.peq.bypass = 3, 1.5, 0
    s.peq.bands[1] = Band(2, 1, 120.0, -3.5, 0.71)
    s.peq.bands[2] = Band(0, 3, 15000.0, 0.0, 0.7071)
    for i in range(3, 30):
        s.peq.bands[i] = Band(0, 0, 1000.0, 0.0, 1.41)  # peq_default's unused rows, as every saved state has them
    return s


def state_lines(a):
    a.say('eq state')
    out = []
    while not out or out[-1] not in ('ok',) and not out[-1].startswith('err'):
        out.append(a.line())
    return out


@pytest.mark.parametrize('prepare', [lambda root: eq_write(root, today())])
def test_eq_state_reads_today_s_record_and_leaves_it_as_it_was(run):
    """the owner's /mnt/data/peq-active, as today's editor saved it: every field read, and the file untouched"""
    root, pl = run
    before = (root/'mnt/data/peq-active').read_bytes()
    a = api(root)
    assert state_lines(a) == [
        'eq on=1 mode=peq preamp=-4.5 auto=0 balance=1.5 bands=3 name=',
        'band i=0 on=1 type=0 freq=1000 gain=6 q=1',
        'band i=1 on=2 type=1 freq=120 gain=-3.5 q=0.71',
        'band i=2 on=0 type=3 freq=15000 gain=0 q=0.7071',
        'eq3 low=0 mid=0 high=0 preamp=0',
        'ok']
    assert (root/'mnt/data/peq-active').read_bytes() == before


def test_eq_state_with_none_saved_is_the_editor_s_defaults(run):
    """eq_load's defaults (peq_default, a flat 3EQ): ten bands off at the graphic EQ's frequencies, Auto"""
    root, pl = run
    lines = state_lines(api(root))
    assert lines[0] == 'eq on=0 mode=off preamp=0 auto=1 balance=0 bands=10 name='
    assert lines[1:11] == [f'band i={i} on=0 type=0 freq={f} gain=0 q=1.41'
                           for i, f in enumerate((31, 63, 125, 250, 500, 1000, 2000, 4000, 8000, 16000))]
    assert lines[11:] == ['eq3 low=0 mid=0 high=0 preamp=0', 'ok']
    assert not (root/'mnt/data/peq-active').exists(), 'a read writes nothing'


@pytest.mark.parametrize('prepare', [lambda root: eq_write(root, today())])
def test_a_band_change_is_saved_every_other_byte_kept_and_the_player_plays_it(run, peq):
    """peq_ui.c action's band rows then Apply (apply, eq_commit): the band's fields as picked and typed, the preset
    otherwise as it was, the mode kept; q2player told with stock's call and the state it then loads plays the band"""
    root, pl = run
    a = api(root)
    a.say('eq band 1 type=2 freq=2500 gain=4 q=0.9 on=3')
    assert a.line() == 'ok'
    want = today()
    want.peq.bands[1] = Band(3, 2, 2500.0, 4.0, 0.9)
    assert bytes(eq_read(root)) == bytes(want), 'that band alone changed'
    assert told(pl) == [SETEQ]
    heard = effective(peq, pl.eq_seen[-1])
    assert (heard.bypass, heard.count, heard.preamp, heard.balance) == (0, 3, -4.5, 1.5)
    assert tuple(getattr(heard.bands[1], f) for f, _ in Band._fields_) == (3, 2, 2500.0, 4.0, 0.9)


@pytest.mark.parametrize('prepare', [lambda root: eq_write(root, eq_boost(EQ_PEQ, automatic=1))])
def test_a_band_change_on_auto_saves_auto_s_cut_for_every_rate(run, level):
    """follow_auto: a band edit on Auto keeps the preamp the cut the editor would save"""
    root, pl = run
    a = api(root)
    a.say('eq band 0 gain=9')
    assert a.line() == 'ok'
    want = eq_boost()
    want.peq.bands[0].gain = 9.0
    s = eq_read(root)
    assert (s.peq.automatic, s.peq.preamp, s.peq.bands[0].gain) == (1, level.peq_headroom(C.byref(want.peq)), 9.0)
    assert s.peq.preamp < -6


@pytest.mark.parametrize('prepare', [lambda root: eq_write(root, today())])
def test_band_values_are_the_editor_s(run):
    """picks: a gain is a 0.5 dB row from -24 to 24, on a gained type alone, and turns an off band on; frequency and
    Q are typed values clamped as the editor clamps them (20 to 20000 Hz, Q 0.1 to 10, a notch's 30); a row past the
    ten is offered only one past the last used, and opening it counts it"""
    root, pl = run
    a = api(root)
    for bad in ('eq band 0 gain=3.25', 'eq band 0 gain=24.5', 'eq band 2 gain=3', 'eq band 0', 'eq band 30 on=1',
                'eq band 11 on=1', 'eq band 0 type=8', 'eq band 0 on=4', 'eq band 0 freq=x', 'eq band 0 loud=1'):
        a.say(bad)
        assert a.line() == f'err {bad}', bad
    assert told(pl) == [], 'nothing refused reached the player'
    for line in ('eq band 0 freq=5 q=50', 'eq band 2 type=6 q=30', 'eq band 3 gain=-2', 'eq band 9 on=1', 'eq band 10 on=1'):
        a.say(line)
        assert a.line() == 'ok', line
    s = eq_read(root)
    assert (s.peq.bands[0].frequency, s.peq.bands[0].q) == (20.0, 10.0)
    assert (s.peq.bands[2].type, s.peq.bands[2].q) == (6, 30.0)
    assert (s.peq.bands[3].enabled, s.peq.bands[3].gain, s.peq.count) == (1, -2.0, 11), 'a gain picked uses the band'
    a.say('eq band 2 type=0')
    assert a.line() == 'ok'
    assert eq_read(root).peq.bands[2].q == 10.0, "moving off a notch brings Q to 10"


@pytest.mark.parametrize('prepare', [lambda root: eq_write(root, today())])
def test_preamp_and_balance_are_the_picker_s_rows(run, level):
    root, pl = run
    a = api(root)
    for bad in ('eq preamp 12.5', 'eq preamp -24.5', 'eq preamp 1.25', 'eq balance 12.5', 'eq balance x'):
        a.say(bad)
        assert a.line() == f'err {bad}', bad
    a.say('eq preamp 12')
    assert a.line() == 'ok'
    assert (eq_read(root).peq.automatic, eq_read(root).peq.preamp) == (2, 12.0)
    a.say('eq balance -12')
    assert a.line() == 'ok'
    assert eq_read(root).peq.balance == -12.0
    a.say('eq preamp auto')
    assert a.line() == 'ok'
    s = eq_read(root)
    assert (s.peq.automatic, s.peq.preamp) == (1, level.peq_headroom(C.byref(s.peq)))
    assert len(told(pl)) == 3


@pytest.mark.parametrize('prepare', [lambda root: eq_write(root, today())])
def test_the_3eq_s_gains_take_over_from_a_playing_peq(run, peq, level):
    """e3_take then e3_set and e3_done: a slider taken while PEQ plays turns the 3EQ on (e3_switch), the gains saved
    as eq3_bands with their cut as the preamp (e3_preset), PEQ's preset kept"""
    root, pl = run
    a = api(root)
    for bad in ('eq 3eq 6.5 0 0', 'eq 3eq 0 0.25 0', 'eq 3eq 1 2'):
        a.say(bad)
        assert a.line() == f'err {bad}', bad
    a.say('eq 3eq 2 -1.5 6')
    assert a.line() == 'ok'
    want = Preset()
    peq.eq3_bands(C.byref(want), C.byref((C.c_double * 3)(2, -1.5, 6)))
    want.preamp = level.peq_headroom(C.byref(want))
    s = eq_read(root)
    assert s.mode == EQ_3 and bytes(s.eq3) == bytes(want) and bytes(s.peq) == bytes(today().peq)
    assert told(pl) == [SETEQ] and bytes(effective(peq, pl.eq_seen[-1]))[8:] == bytes(want)[8:]
    a.say('eq')
    assert a.line() == 'eq on=1 mode=3eq'


@pytest.mark.parametrize('prepare', [lambda root: eq_write(root, today(EQ_OFF))])
def test_the_3eq_s_gains_with_the_eq_off_are_saved_and_not_heard(run):
    """e3_flush: the player is told only while the 3EQ plays"""
    root, pl = run
    a = api(root)
    a.say('eq 3eq 1 1 1')
    assert a.line() == 'ok'
    s = eq_read(root)
    assert s.mode == EQ_OFF and [s.eq3.bands[i].gain for i in range(3)] == [1.0, 1.0, 1.0]
    assert told(pl) == []


@pytest.mark.parametrize('prepare', [lambda root: eq_write(root, today(EQ_OFF))])
def test_eq_mode_picks_which_eq_plays(run):
    """Advanced's Enabled (PEQ, the 3EQ off) and Simple's switch (the 3EQ, PEQ off; Off with no hold, as with the
    page closed): saved, EQFLAG following on and off, the player told"""
    root, pl = run
    a = api(root)
    for line, mode, flag in (('eq mode 3eq', EQ_3, '1'), ('eq mode peq', EQ_PEQ, '1'), ('eq mode off', EQ_OFF, '0')):
        a.say(line)
        assert a.line() == 'ok'
        s = eq_read(root)
        assert (s.mode, s.hold, ini_key(root, 'EQFLAG')) == (mode, 0, flag), line
    assert len(told(pl)) == 3
    a.say('eq mode loud')
    assert a.line() == 'err eq mode loud'


@pytest.mark.parametrize('prepare', [lambda root: eq_write(root, today())])
def test_a_change_that_changes_nothing_writes_nothing(run):
    root, pl = run
    p = root/'mnt/data/peq-active'
    before = p.read_bytes()
    os.utime(p, (1, 1))
    a = api(root)
    for line in ('eq band 0 gain=6', 'eq preamp -4.5', 'eq mode peq', 'eq balance 1.5'):
        a.say(line)
        assert a.line() == 'ok', line
    assert p.read_bytes() == before and p.stat().st_mtime == 1 and told(pl) == []


@pytest.mark.parametrize('prepare', [lambda root: eq_write(root, today())])
def test_eq_reset_is_the_editor_s_reset_applied(run, peq):
    root, pl = run
    a = api(root)
    a.say('eq reset')
    assert a.line() == 'ok'
    want = Preset()
    peq.peq_default(C.byref(want))
    want.bypass, want.automatic = 0, 1  # the switch's bypass is kept; Auto's cut of a flat preset is 0
    s = eq_read(root)
    assert s.mode == EQ_PEQ and bytes(s.peq) == bytes(want)


PRESET = ('# a made-up preset\nDevice: Speakers\nPreamp: -3 dB\nFilter 1: ON PK Fc 200 Hz Gain 2.5 dB Q 1.2\n'
          'Filter 2: ON HSC Fc 8000 Hz Gain -1 dB Q 0.7\n')


def card(root, files=None, mounted=True):
    """the card: /mnt/mmc/EQ's presets, and its mount line in /proc/mounts"""
    (root/'mnt/mmc/EQ').mkdir(parents=True, exist_ok=True)
    for name, text in (files or {}).items():
        (root/'mnt/mmc/EQ'/name).write_bytes(text.encode() if isinstance(text, str) else text)
    (root/'proc').mkdir(exist_ok=True)
    (root/'proc/mounts').write_text('/dev/mmcblk0p1 /mnt/mmc vfat rw 0 0\n' if mounted else '')


def preset_lines(a):
    a.say('eq preset list')
    out = []
    while not out or out[-1] != 'ok' and not out[-1].startswith('err'):
        out.append(a.line())
    return out


STOCKS = ['Pop', 'Rock', 'Dance', 'Blues', 'Metal', 'Vocal', 'Classical', 'Jazz']


@pytest.mark.parametrize('prepare', [lambda root: card(root, {'Bright.txt': PRESET, 'a warm.TXT': PRESET, 'notes.md': 'x'})])
def test_the_preset_list_is_the_card_s_txt_files_then_stock_s_eight(run):
    """list_files(PEQ_FOLDER, ".txt"): the extension in any case, sorted as strcmp sorts them; then stock_names"""
    root, pl = run
    (root/'mnt/mmc/EQ/sub.txt').mkdir()
    assert preset_lines(api(root)) == ['preset card=Bright', 'preset card=a%20warm',
                                       *(f'preset stock={n}' for n in STOCKS), 'ok']


@pytest.mark.parametrize('prepare', [lambda root: (card(root, {'Warm Room.txt': PRESET}), eq_write(root, today(EQ_OFF)))])
def test_a_card_preset_loads_as_the_editor_reads_it_and_applies(run, peq):
    """Presets' row then Apply: peq_import_file's preset, Auto's cut where it has none picked, the switch's bypass
    kept, the mode kept (Off here: saved, nothing heard); its name the state's; the file on the card untouched"""
    root, pl = run
    a = api(root)
    want, e = Preset(), PeqError()
    assert peq.peq_import_file(str(root/'mnt/mmc/EQ/Warm Room.txt').encode(), C.byref(want), C.byref(e))
    assert e.skipped == 1 and e.what
    a.say('eq preset load card=Warm%20Room')
    assert a.line() == f'eq loaded skipped=1 what={e.what.decode()}'
    want.bypass = 1  # apply's draft.bypass: PEQ is not what plays
    s = eq_read(root)
    assert s.mode == EQ_OFF and bytes(s.peq) == bytes(want) and want.automatic == 2 and want.preamp == -3.0
    assert (root/'mnt/mmc/EQ/Warm Room.txt').read_text() == PRESET
    assert state_lines(a)[0] == 'eq on=0 mode=off preamp=-3 auto=0 balance=0 bands=2 name=Warm%20Room'
    a.say('eq mode peq')
    assert a.line() == 'ok'
    assert len(told(pl)) == 2, 'the load and the switch'
    heard = effective(peq, pl.eq_seen[-1])
    assert (heard.bypass, heard.count, heard.bands[0].frequency, heard.bands[0].gain) == (0, 2, 200.0, 2.5)


@pytest.mark.parametrize('prepare', [lambda root: (card(root, {'Bad.txt': 'Filter 1: ON PK Fc 200 Hz Gain 99 dB Q 1\n'}),
                                                   eq_write(root, today()))])
def test_a_preset_that_does_not_read_says_why_and_changes_nothing(run):
    root, pl = run
    before = (root/'mnt/data/peq-active').read_bytes()
    a = api(root)
    a.say('eq preset load card=Bad')
    assert re.fullmatch(r'err eq preset load line=1 why=\S+', a.line())
    a.say('eq preset load card=Missing')
    assert a.line() == 'err eq preset load card=Missing'
    a.say('eq preset load stock=Disco')
    assert a.line() == 'err eq preset load stock=Disco'
    assert (root/'mnt/data/peq-active').read_bytes() == before and told(pl) == []


@pytest.mark.parametrize('prepare', [lambda root: eq_write(root, today())])
def test_a_stock_preset_loads_reset_user_eq_s_gains(run, peq, level):
    """stock_gains' Rock over peq_default's ten bands, a band on where it has a gain, Auto"""
    root, pl = run
    a = api(root)
    a.say('eq preset load stock=rock')
    assert a.line() == 'eq loaded skipped=0 what='
    want = Preset()
    peq.peq_default(C.byref(want))
    for k, g in enumerate((-2, 0, 2, 4, -2, -2, 0, 0, 4, 4)):
        want.bands[k].gain, want.bands[k].enabled = g, int(g != 0)
    want.bypass, want.automatic = 0, 1
    want.preamp = level.peq_headroom(C.byref(want))
    assert bytes(eq_read(root).peq) == bytes(want)
    assert state_lines(a)[0].endswith(' name=Rock')
    assert told(pl) == [SETEQ]


@pytest.mark.parametrize('prepare', [lambda root: (card(root, {'Warm.txt': PRESET}), eq_write(root, today()))])
def test_a_preamp_pick_is_written_to_the_card_preset_it_came_from(run, peq):
    """remember_preamp: automatic and preamp alone, the file written out again by peq_export; not for a file with
    lines the parser left out (here: Device), which stays as it is"""
    root, pl = run
    clean = PRESET.replace('Device: Speakers\n', '')
    (root/'mnt/mmc/EQ/Warm.txt').write_text(clean)
    a = api(root)
    a.say('eq preset load card=Warm')
    assert a.line() == 'eq loaded skipped=0 what='
    a.say('eq preamp auto')
    assert a.line() == 'ok'
    p, e = Preset(), PeqError()
    assert peq.peq_import_file(str(root/'mnt/mmc/EQ/Warm.txt').encode(), C.byref(p), C.byref(e))
    assert (p.automatic, p.preamp) == (1, eq_read(root).peq.preamp)
    text = C.create_string_buffer(4096)
    n = peq.peq_export(C.byref(p), text, 4096)
    assert (root/'mnt/mmc/EQ/Warm.txt').read_bytes() == text.raw[:n]


@pytest.mark.parametrize('prepare', [lambda root: eq_write(root, today())])
def test_a_save_writes_the_preset_playing_as_equalizer_apo_text(run, peq):
    """save_candidate: peq_export_file of the preset, a name taken asked to be replaced (Replace), a name with a
    character FAT cannot hold refused (preset_name); none without the card"""
    root, pl = run
    card(root, mounted=False)
    a = api(root)
    a.say('eq preset save Mine')
    assert a.line() == 'err eq preset save Mine', 'no card'
    card(root)
    for bad in ('eq preset save a%2Fb', 'eq preset save .hidden', 'eq preset save %20'):
        a.say(bad)
        assert a.line() == f'err {bad}', bad
    a.say('eq preset save My%20Room.')
    assert a.line() == 'ok'
    text = C.create_string_buffer(4096)
    n = peq.peq_export(C.byref(today().peq), text, 4096)
    assert (root/'mnt/mmc/EQ/My Room.txt').read_bytes() == text.raw[:n], 'trailing dots dropped, as FAT drops them'
    a.say('eq preset save My%20Room')
    assert a.line() == 'err exists'
    a.say('eq band 0 gain=1')
    assert a.line() == 'ok'
    a.say('eq preset save My%20Room replace')
    assert a.line() == 'ok'
    assert (root/'mnt/mmc/EQ/My Room.txt').read_bytes() != text.raw[:n]


@pytest.mark.parametrize('prepare', [lambda root: card(root, {'One.txt': PRESET, 'Two.txt': PRESET})])
def test_rename_and_delete_act_on_the_card_s_files(run):
    """rename_preset (a name taken, another case of its own allowed) and Delete's YES"""
    root, pl = run
    a = api(root)
    a.say('eq preset load card=One')
    assert a.line().startswith('eq loaded ')
    a.say('eq preset rename One Two')
    assert a.line() == 'err exists'
    a.say('eq preset rename One a%3Ab')
    assert a.line() == 'err eq preset rename One a%3Ab'
    a.say('eq preset rename One First%20One')
    assert a.line() == 'ok'
    assert sorted(p.name for p in (root/'mnt/mmc/EQ').iterdir()) == ['First One.txt', 'Two.txt']
    assert state_lines(a)[0].endswith(' name=First%20One'), "the applied preset's name follows"
    a.say('eq preset rename Two two')
    assert a.line() == 'ok'
    a.say('eq preset delete two')
    assert a.line() == 'ok'
    a.say('eq preset delete two')
    assert a.line() == 'err eq preset delete two'
    assert sorted(p.name for p in (root/'mnt/mmc/EQ').iterdir()) == ['First One.txt']


def legacy(root, preset):
    (root/'mnt/data/peq-presets').mkdir(parents=True)
    (root/'mnt/data/peq-presets/Old.peq').write_bytes(b'Q2PEQ02\0' + bytes(preset))


@pytest.mark.parametrize('prepare', [lambda root: (legacy(root, today().peq), card(root))])
def test_earlier_binary_presets_are_written_out_to_the_card_once(run, peq):
    """write_out: each /mnt/data/peq-presets/*.peq as EQ/<name>.txt (bypass 0, never picked as Auto), .written
    marking it done, the binaries kept"""
    root, pl = run
    assert 'preset card=Old' in preset_lines(api(root))
    p = today().peq
    p.bypass = 0
    text = C.create_string_buffer(4096)
    n = peq.peq_export(C.byref(p), text, 4096)
    assert (root/'mnt/mmc/EQ/Old.txt').read_bytes() == text.raw[:n]
    assert (root/'mnt/data/peq-presets/.written').exists() and (root/'mnt/data/peq-presets/Old.peq').exists()


# ---- a song played while it arrives (docs/playd.md#a-song-played-while-it-arrives) ----

S1, S2 = '/mnt/mmc/.navi/stream/a/hi/x/Cloud One [s1].flac', '/mnt/mmc/.navi/stream/a/hi/x/Cloud Two [s2].flac'


def stream(root, *lines, age=0):
    p = root/'tmp/q2-navi.stream'
    p.write_text('#Q2STREAM/1\tseq=1\n' + ''.join('\t'.join(map(str, l)) + '\n' for l in lines))
    if age:
        t = time.time() - age
        os.utime(p, (t, t))


def grown(root, pl, *second):
    sock = catalogue(root)
    play_list(root, [SERVER + 1, SERVER + 2], 0)
    assert wait_for(root/'tmp/q2-navi.catplay')
    land(root, S1, S2)  # in place: both there from their first bytes
    stream(root, ('done', 900000, 900000, 60000, S1), *second)
    answer(root, S1, S2)
    pl.pump(1.0)
    assert pl.songs() == [('set-songurl', S1)]
    return sock


def test_a_song_arriving_is_queued_once_three_seconds_of_it_are_there(run):
    """m3u_songs with grow: a get line under START (3 s of the song: total x 3000 / length, at least 256 KB) waits as
    a missing file does, then plays as it is"""
    root, pl = run
    sock = grown(root, pl, ('get', 400000, 30000000, 200000, S2))  # START 450000 bytes
    pl.say('player-status', 'exit')
    pl.pump(1.0)
    assert pl.songs() == [('set-songurl', S1)] and now(root, 0.3)['title'] == 'Cloud Two', 'waited for, Now Playing on it'
    stream(root, ('done', 900000, 900000, 60000, S1), ('get', 460000, 30000000, 200000, S2))
    pl.pump(1.0)
    assert pl.songs()[-1] == ('set-songurl', S2), 'its start there: played as it arrives'
    sock.close()


@pytest.mark.parametrize('line, plays', [
    (('wait', 0, 0, 0, S2), False), (('stall', 100000, 30000000, 200000, S2), False),
    (('get', 300000, 1000000, 200000, S2), True),    # START at least 256 KB: 300000 is past it
    (('get', 100000, 1000000, 200000, S2), False),   # 3 s is 15000 bytes here, but never under 256 KB
    (('get', 300000, 0, 0, S2), False),              # total unknown: the whole file
    (('fail', 1000, 30000000, 200000, S2), True), (('done', 300000, 300000, 20000, S2), True)])
def test_each_state_of_a_song_s_line(run, line, plays):
    root, pl = run
    sock = grown(root, pl, line)
    pl.say('player-status', 'exit')
    pl.pump(1.0)
    assert (pl.songs()[-1] == ('set-songurl', S2)) == plays, (line, pl.songs())
    sock.close()


def test_a_stale_file_s_get_line_reads_as_fail(run):
    """a .stream with a get line and no write for 3 s: the app died, the end of the bytes is the song's end"""
    root, pl = run
    sock = grown(root, pl, ('get', 1000, 30000000, 200000, S2))
    stream(root, ('done', 900000, 900000, 60000, S1), ('get', 1000, 30000000, 200000, S2), age=5)
    pl.say('player-status', 'exit')
    pl.pump(1.0)
    assert pl.songs()[-1] == ('set-songurl', S2)
    sock.close()


def test_a_get_line_under_3_s_old_is_not_stale_across_a_second_s_turn(run):
    """3 s of the file's own time, not 3 turns of the clock's second: a .stream written 10 ms before a second began,
    read 2 s and a little later, is three whole seconds back by time(2) and st_mtime, yet under 3 s old"""
    root, pl = run
    sock = grown(root, pl, ('get', 1000, 30000000, 200000, S2))
    while time.time() % 1 > 0.05:  # just after a second begins, so the read below stays under 3 s
        time.sleep(0.005)
    t = int(time.time()) - 2 - 0.01
    os.utime(root/'tmp/q2-navi.stream', (t, t))
    pl.say('player-status', 'exit')
    pl.pump(0.5)
    assert pl.songs() == [('set-songurl', S1)], 'a get line 2.1 to 2.6 s old still waits'
    sock.close()


# ---- Car Audio's held Next and Previous (docs/playd.md#scan): patch/seek.c's scan, from the FIFO's "scan D" ----

def scanned(pl):
    """what the scan sent the player: mcl-scan's hundredths as ('scan', n), mcl-seek's file seconds as ('seek', s)"""
    return [(n[4:], int(a)) for n, a in pl.got if n in ('mcl-scan', 'mcl-seek')]


def scan_start(root, pl, pos, length=200, stretch=False, ids=(1, 2)):
    """a song playing at pos of length s (a status poll read), then the scan's plan chosen as seek.c seek_plan chooses:
    heard at speed while q2player's SCAN_FILE says it can stretch the song"""
    if stretch:
        (root/'tmp/q2scan').write_text('')
    play_list(root, list(ids), 0)
    pl.info = f'900000|44100|{length}|{pos}|FLAC|16'
    pl.pump(1.5)
    pl.got.clear()


def hold(root, pl, d, secs, renew=1.0):
    """seek_car's car: "scan D", and the word again every renew s (its button still down) for secs"""
    fifo(root, f'scan {d}')
    end = time.monotonic() + secs
    while time.monotonic() < end:
        pl.pump(min(renew, end - time.monotonic()))
        if time.monotonic() < end:
            fifo(root, f'scan {d}')


def test_a_held_next_jumps_on_as_the_stock_player_s_scan_does_and_the_release_stops_it(run):
    """seek.c SEEK_PLAN_JUMPS, no SCAN_FILE: a jump each SEEK_CYCLE_MS of half the phase's speed, 2 s until 3 s held,
    then 4 (seek_step), from the second playing; no mcl-scan; answered 0; the release sends nothing more"""
    root, pl = run
    scan_start(root, pl, 50)
    hold(root, pl, 1, 3.7)
    assert acks(root)[0] == (1, 0), acks(root)
    fifo(root, 'scan 0')
    pl.pump(1.2)
    got = scanned(pl)
    assert all(k == 'seek' for k, _ in got), got
    to = [s for _, s in got]
    steps = [b - a for a, b in zip([50] + to, to)]
    assert steps[:7] == [2] * 6 + [4] and set(steps[7:]) <= {4}, steps
    assert len(to) in (8, 9), 'a jump each 500 ms for 3.7 s, none after the release'
    assert acks(root)[0] == (1, 0)


def test_a_held_previous_steps_back_and_stops_at_the_track_s_start(run):
    """seek_target: Previous stops at 0 and waits there for the release, sending nothing more"""
    root, pl = run
    scan_start(root, pl, 5)
    hold(root, pl, -1, 2.2)
    fifo(root, 'scan 0')
    pl.pump(0.5)
    assert scanned(pl) == [('seek', 3), ('seek', 1), ('seek', 0)], scanned(pl)


@pytest.mark.parametrize('prepare', [cue_rows])
def test_a_held_next_stops_a_second_short_of_a_cue_track_s_end_in_its_file(run):
    """seek_target's total - 1 is the track's, and the seek is the track's place in its file (+ its CUE start): track
    Two is 4 to 7 s of live.flac, so 1 s in a jump of 2 stops at its second 2, the file's 6, and the scan waits"""
    root, pl = run
    scan_start(root, pl, 5, length=10, ids=(51, 52))
    hold(root, pl, 1, 1.6)
    assert scanned(pl) == [('seek', 6)], scanned(pl)


def test_a_held_next_with_q2player_stretching_runs_at_2_4_8_times_then_jumps_heard_at_4(run):
    """SEEK_PLAN_FORWARD: mcl-scan 200 at once, 400 from 2 s, 800 from 4 s, no seek while heard at speed; from 6 s 400
    with a jump of 8 s a cycle from the second the player reports; the release sends mcl-scan 0 and no seek"""
    root, pl = run
    scan_start(root, pl, 50, stretch=True)
    hold(root, pl, 1, 6.8)
    fifo(root, 'scan 0')
    pl.pump(0.8)
    got = scanned(pl)
    assert got[:4] == [('scan', 200), ('scan', 400), ('scan', 800), ('scan', 400)], got
    assert got[4:] == [('seek', 58), ('seek', 66), ('scan', 0)], got


def test_a_held_previous_with_q2player_stretching_steps_back_heard_forward_at_twice(run):
    """SEEK_PLAN_SNIPPETS (SEEK_REWIND_SNIPPETS 1): mcl-scan 200 at once and a jump back of 1 s a cycle; at 0
    mcl-scan 0 and the track plays on from its start"""
    root, pl = run
    scan_start(root, pl, 2, stretch=True)
    hold(root, pl, -1, 2.0)
    assert scanned(pl) == [('scan', 200), ('seek', 1), ('seek', 0), ('scan', 0)], scanned(pl)


def test_a_scan_whose_word_stops_for_2_s_ends_as_a_lost_release(run):
    """SEEK_CAR_LOST_MS: no word from the car for 2 s and the release was lost: the scan stops at the next cycle"""
    root, pl = run
    scan_start(root, pl, 50, stretch=True)
    fifo(root, 'scan 1')
    pl.pump(1.9)
    assert scanned(pl) == [('scan', 200)], 'still held at 1.9 s'
    pl.pump(0.8)
    assert scanned(pl) == [('scan', 200), ('scan', 0)], scanned(pl)
    pl.pump(1.0)
    assert scanned(pl) == [('scan', 200), ('scan', 0)], 'nothing after'


def test_a_paused_scan_moves_only_the_now_file_s_place_and_the_release_seeks_once(run):
    """seek.c: paused, nothing is sent while held and only the bar moves (the now file's pos, not put back by the
    player's own second meanwhile); the release (np_seek_bar phase 2, seek_position) sends the one seek to the
    target, and the song stays paused"""
    root, pl = run
    scan_start(root, pl, 50, stretch=True)
    fifo(root, 'pause')
    pl.pump(0.3)
    pl.got.clear()
    fifo(root, 'scan 1')
    seen, end = [], time.monotonic() + 1.3
    while time.monotonic() < end:
        pl.pump(0.1)  # answers the status polls with the player's own 50 s
        seen.append(int(now(root, 0)['pos']))
    fifo(root, 'scan 0')
    pl.pump(0.5)
    assert scanned(pl)[:-1] == [] and 'mcl-play' not in pl.names(), pl.got
    to = scanned(pl)[-1]
    moved = [p for p in seen if p != 50000]
    assert moved and moved == sorted(moved) and seen[seen.index(moved[0]):] == moved, f'the bar never back to 50: {seen}'
    assert to[0] == 'seek' and to[1] in (56, 58) and to[1] * 1000 >= moved[-1], (to, seen)
    assert now(root)['state'] == '2'


def test_a_scan_with_nothing_playing_or_a_bad_word_is_refused(run):
    root, pl = run
    fifo(root, 'scan 1', 'scan 2')
    pl.pump(0.5)
    assert wait_for_value(lambda: acks(root)[:2], [(2, 1), (1, 1)]), acks(root)
    assert scanned(pl) == []


# ---- A-B Repeat (docs/playd.md#a-b-repeat) ----

def test_a_b_repeat_loops_from_b_back_to_a_until_cleared_or_the_song_changes(run):
    """Now Playing's More > A-B Repeat (stock's g_repeatinfo, check_abrepeatmode): A and B set at the second playing,
    in that order; each media-info past B seeks back to A; ab off, another song or a stop clears them; now tells them"""
    root, pl = run
    a = api(root)
    a.say('ab a')
    assert a.line() == 'err ab a', 'nothing loaded'
    a.say('play 0 0 2')
    a.say('1')
    a.say('2')
    assert a.line() == 'ok'
    pl.info = '900000|44100|200|12|FLAC|16'
    pl.pump(1.5)
    a.say('now')
    assert fields(a.line())['ab_a'] == '-1'
    a.say('ab b')
    assert a.line() == 'err ab b', 'B before A'
    a.say('ab a')
    assert a.line() == 'ok'
    a.say('ab b')
    assert a.line() == 'err ab b', 'B at A'
    pl.info = '900000|44100|200|20|FLAC|16'
    pl.pump(1.5)
    a.say('ab b')
    assert a.line() == 'ok'
    a.say('now')
    f = fields(a.line())
    assert (f['ab_a'], f['ab_b']) == ('12', '20')
    pl.got.clear()
    pl.info = '900000|44100|200|21|FLAC|16'
    pl.pump(1.5)
    assert ('mcl-seek', '12') in pl.got, f'past B: back to A, {pl.got}'
    a.say('ab off')
    assert a.line() == 'ok'
    a.say('now')
    f = fields(a.line())
    assert (f['ab_a'], f['ab_b']) == ('-1', '-1')
    pl.got.clear()
    pl.pump(1.5)
    assert ('mcl-seek', '12') not in pl.got, 'cleared: no loop'
    a.say('ab a 30')
    assert a.line() == 'ok'
    pl.pump(0.5)
    assert ('mcl-seek', '30') not in pl.got, 'A alone moves nothing'
    a.say('ab b 40')
    assert a.line() == 'ok'
    pl.pump(0.5)
    assert ('mcl-seek', '30') in pl.got, f"B set while playing before A: to A at once, as open_repeatmode does, {pl.got}"
    a.say('ab off')
    assert a.line() == 'ok'
    a.say('ab a 5')
    assert a.line() == 'ok'
    a.say('ab b 9')
    assert a.line() == 'ok'
    a.say('now')
    f = fields(a.line())
    assert (f['ab_a'], f['ab_b']) == ('5', '9'), 'points named in seconds'
    a.say('next')
    assert a.line() == 'ok'
    a.say('now')
    f = fields(a.line())
    assert (f['id'], f['ab_a'], f['ab_b']) == ('2', '-1', '-1'), "another song: the points were the last one's"
    pl.pump(1.5)  # its length, from media-info
    a.say('ab a 300')
    assert a.line() == 'err ab a 300', 'past the length'


# ---- Delete Song's queue half (docs/playd.md#delete-song) ----

def test_queue_drop_takes_the_deleted_song_s_place_out_and_plays_the_next(run):
    """Delete Song (stock's delete_playqueue_file, demo 0x5010d8): after q2libd takes the song playing out of the
    library, queue drop ID takes its place, the one playing, out of the queue (toolsClearDeqItem at mclGetPlayPos; its
    other places stay) and starts the song now at that place (player_start_queue), or with the last song deleted the new
    last, playing in either case; with no song left nothing plays"""
    root, pl = run
    a = api(root)
    a.say('play 1 0 4')
    for i in (1, 2, 3, 2):
        a.say(str(i))
    assert a.line() == 'ok'
    pl.pump()
    a.say('queue drop 5')
    assert a.line() == 'err queue drop 5', 'not in the queue'
    a.say('queue drop 3')
    assert a.line() == 'err queue drop 3', 'Delete Song is the song playing: Gamma is queued, Beta plays'
    a.say('pause')
    assert a.line() == 'ok'
    pl.pump()
    a.say('queue drop 2')
    assert a.line() == 'ok'
    pl.pump()
    assert pl.songs()[-1] == ('set-nexturl', '/mnt/mmc/Music/c%0x7dd.flac'), 'the one playing cut to the next'
    a.say('now')
    f = fields(a.line())
    assert (f['id'], f['state']) == ('3', '1'), f'Gamma playing, though Beta was paused (player_start_queue plays): {f}'
    a.say('next')
    assert a.line() == 'ok', "Beta's second place stays"
    pl.pump()
    a.say('now')
    assert fields(a.line())['id'] == '2'
    a.say('queue drop 2')
    assert a.line() == 'ok'
    pl.pump()
    a.say('now')
    f = fields(a.line())
    assert (f['id'], f['state']) == ('3', '1'), f'the last place deleted: the new last, Gamma, plays: {f}'
    assert pl.songs()[-1] == ('set-nexturl', '/mnt/mmc/Music/c%0x7dd.flac')
    for gone in ('3', '1'):
        a.say(f'queue drop {gone}')
        assert a.line() == 'ok'
        pl.pump()
    a.say('now')
    f = fields(a.line())
    assert (f['state'], f['id']) == ('0', '0'), f'the last song dropped: nothing plays, {f}'


@pytest.mark.parametrize('try_', range(3))
def test_queue_drop_under_shuffle_plays_the_next_row_and_previous_goes_before_the_deleted(run, try_):
    """today's Vamp under Shuffle (patch/playback.c follow_queue, docs/internals.md): stock's position names the queue's
    row after the deleted one, which plays and joins the history, so Previous goes back to the song before the deleted
    one; with the last row deleted the new last plays, Previous goes there too and Next ends the queue. Three draws,
    as the shuffle's order is random and the order's next is sometimes the row after"""
    root, pl = run
    rows = [1, 2, 3, 5, 6]
    a = api(root)
    a.say('play 0 1 5')
    for i in rows:
        a.say(str(i))
    assert a.line() == 'ok'
    pl.pump()
    order = [int(x.split('\t')[0]) for x in queue_file(root)[1]]
    assert order[0] == 1 and sorted(order) == rows

    def drop(song):
        send(root, f'{90 + song} jump {order.index(song)} {song}')
        pl.pump()
        a.say(f'queue drop {song}')
        assert a.line() == 'ok'
        pl.pump()
        a.say('now')
        return int(fields(a.line())['id'])

    p = order.index(2)
    assert drop(2) == 3, f'the row after Beta, Gamma, plays: order {order}'
    a.say('previous'), a.line()
    a.say('now')
    assert int(fields(a.line())['id']) == [o for o in order[:p] if o != 3][-1], f'Previous: the one before Beta, {order}'
    order = [int(x.split('\t')[0]) for x in queue_file(root)[1]]
    p = order.index(6)
    before = [o for o in order[:p] if o != 5][-1] if p else None
    assert drop(6) == 5, f'the last row deleted: the new last, Epsilon, plays: order {order}'
    a.say('next')
    assert a.line() == 'err next', 'Next ends the queue'
    if before:
        a.say('previous'), a.line()
        a.say('now')
        assert int(fields(a.line())['id']) == before


# ---- Now Playing while a server song loads (docs/playd.md#the-answer-as-it-grows, patch/np_stream.c) ----

def test_now_tells_how_much_of_a_waited_for_song_has_come_and_why_its_server_fails(run):
    """Now Playing's "7.0 of 20 MB" and "Server error 502" (patch/np_stream.c): while the queue waits for an app's
    song, have and total are its .stream line's bytes; while q2player waits at the bytes a song has, the same for the
    song playing; reason is the app's reach=down code in words, or unreachable for its server=down alone"""
    root, pl = run
    sock = catalogue(root)
    a = api(root)
    play_list(root, [SERVER + 1, SERVER + 2], 0)
    assert wait_for(root/'tmp/q2-navi.catplay')
    one, two = '/mnt/mmc/.navi/stream/a/hi/x/Cloud One [s1].flac', '/mnt/mmc/.navi/stream/a/hi/x/Cloud Two [s2].flac'
    land(root, one)
    answer(root, one, two)
    pl.pump(1.0)
    a.say('now')
    f = fields(a.line())
    assert (f['have'], f['total'], f['reason']) == ('0', '0', ''), f
    stream = root/'tmp/q2-navi.stream'
    stream.write_text(f'#Q2STREAM/1\tseq=1\ndone\t4\t4\t1000\t{one}\nget\t7000000\t20000000\t300000\t{two}\n')
    a.say('next')
    assert a.line() == 'ok'
    pl.pump(0.5)
    a.say('now')
    f = fields(a.line())
    assert (f['wait'], f['have'], f['total'], f['reason']) == ('1', '7000000', '20000000', ''), f
    for state, why in (('reach=down 502\n', 'http-502'), ('reach=down none\n', 'no-answer'), ('reach=down dns\n', 'not-found'),
                       ('server=down\n', 'unreachable'), ('reach=up\n', '')):
        (root/'tmp/q2-navi.state').write_text(state)
        a.say('now')
        f = fields(a.line())
        assert f['reason'] == why, (state, f)
    land(root, two)
    stream.write_text(f'#Q2STREAM/1\tseq=1\nget\t300000\t1000000\t300000\t{two}\n')
    pl.pump(1.0)
    assert pl.songs()[-1] == ('set-songurl', two)
    a.say('now')
    f = fields(a.line())
    assert (f['wait'], f['have'], f['total']) == ('0', '0', '0'), 'playing: q2player is not waiting'
    (root/'tmp/q2player.wait').write_text(two + '\n')  # player/grow.c wait_mark: the song's card path
    a.say('now')
    f = fields(a.line())
    assert (f['have'], f['total']) == ('300000', '1000000'), 'q2player waits at the bytes there are'
    sock.close()


# ---- what holds the player (docs/playd.md#sources-and-audio-focus, patch/seek.c seek_allowed) ----

def test_now_says_which_source_holds_the_player(run):
    """A held Next or Previous scans only the Library's own song (seek.c seek_allowed: no stream, radio or other player
    owns the buttons); now's source says which holds the player, so the UI skips instead of sending a refused scan"""
    root, pl = run
    a = api(root)
    a.say('play 0 0 1')
    a.say('1')
    assert a.line() == 'ok'
    pl.pump()
    a.say('now')
    assert fields(a.line())['source'] == '', 'the Library plays'
    a.say('source http://192.168.1.20:8200/a.mp3')
    assert a.line() == 'ok'
    a.say('now')
    assert fields(a.line())['source'] == 'url'
    a.say('scan 1')
    assert a.line() == 'err scan 1', 'refused while it holds the player'
    a.say('source pcm')
    assert a.line() == 'ok'
    a.say('now')
    assert fields(a.line())['source'] == 'pcm', "q2tuner's radio"
    a.say('focus release')
    assert a.line() == 'ok'
    a.say('now')
    assert fields(a.line())['source'] == ''


# ---- an app's Play Next and Play Last, and its local rows (docs/playd.md#an-apps-queue) ----

def card_app(root, app):
    """an installed card app: its folder on the card with a q2app"""
    (root/f'mnt/mmc/.{app}').mkdir(parents=True, exist_ok=True)
    (root/f'mnt/mmc/.{app}/q2app').write_text(f'name={app}\n')


def app_queue(root, app, *lines):
    """the app's /tmp/q2-<id>.queue, written whole as an app writes it"""
    (root/f'tmp/q2-{app}.queue.new').write_text(''.join(l + '\n' for l in lines))
    os.replace(root/f'tmp/q2-{app}.queue.new', root/f'tmp/q2-{app}.queue')


def toasts(ui, n, secs=4.0):
    """q2playd's toasts to q2ui, once there are n of them (or what came in secs)"""
    end = time.monotonic() + secs
    while time.monotonic() < end:
        got = [l for l in ui.pump() if l.startswith('toast ')]
        if len(got) >= n:
            return got
        time.sleep(0.05)
    return [l for l in ui.lines if l.startswith('toast ')]


def up_next(a):
    """Up Next's rows, each its id or, for a song queued by its path, the path"""
    a.say('queue list 0 50')
    head = a.line()
    assert head.startswith('queue at='), head
    rows = []
    while (line := a.line()) != 'ok':
        w = dict(x.split('=', 1) for x in line.split()[1:])
        rows.append(urllib.parse.unquote(w['path']) if 'path' in w else int(w['id']))
    return int(dict(x.split('=') for x in head.split()[1:])['at']), rows


NEXT, LAST, SAME = 'toast Playing%20Next', 'toast Playing%20Last', 'toast Queue%20unchanged'


def downloads(root):
    """deezer, an installed card app, and songs landed where a card app may name them"""
    card_app(root, 'deezer'), card_app(root, 'other')
    land(root, '/mnt/mmc/Dl/one.flac', '/mnt/mmc/Dl/two.mp3', '/mnt/mmc/Dl/old.flac', '/mnt/mmc/.deezer/own.flac')


def downloads_queued(root):
    downloads(root)
    app_queue(root, 'deezer', '7 next /mnt/mmc/Dl/old.flac')  # there before q2playd's first look


@pytest.mark.parametrize('prepare', [downloads_queued])
def test_an_app_s_queue_file_queues_each_new_line_once_and_none_that_was_there_at_the_first_look(run):
    """addon.c queue_poll: a line a request, '<seq> next|last <card path>', each seq queued once (the seqs kept), what
    the file held at the first look never, and one toast for the file's lines, its last line's words"""
    root, pl = run
    ui = FakeUi(root)
    a = api(root)
    app_queue(root, 'deezer', '7 next /mnt/mmc/Dl/old.flac', '8 last /mnt/mmc/Dl/one.flac')
    assert toasts(ui, 1) == [LAST]
    assert up_next(a) == (0, ['/mnt/mmc/Dl/one.flac']), 'the line there before is not queued'
    a.say('play 0 0 2'), a.say('1'), a.say('2')
    assert a.line() == 'ok'
    app_queue(root, 'deezer', '8 last /mnt/mmc/Dl/one.flac', '9 next /mnt/mmc/Dl/one.flac')
    assert toasts(ui, 2) == [LAST, NEXT]
    assert up_next(a) == (0, [1, '/mnt/mmc/Dl/one.flac', 2]), 'seq 8 kept, not queued again'
    app_queue(root, 'deezer', '9 next /mnt/mmc/Dl/one.flac', '10 last /mnt/mmc/Dl/two.mp3', '11 next /mnt/mmc/Dl/gone.flac')
    assert toasts(ui, 3) == [LAST, NEXT, SAME], 'the last line not there: Queue unchanged'
    assert up_next(a) == (0, [1, '/mnt/mmc/Dl/one.flac', '/mnt/mmc/Dl/two.mp3', 2])
    pl.pump()
    pl.say('player-status', 'exit')
    pl.pump()
    assert pl.songs()[-1] == ('set-songurl', '/mnt/mmc/Dl/one.flac'), 'a song queued by its path plays'
    a.say('now')
    assert fields(a.line())['id'] == '0', 'id 0, as for a song played as a path'


@pytest.mark.parametrize('prepare', [downloads])
def test_an_app_s_queue_with_nothing_queued_loads_its_song_and_a_song_not_there_changes_nothing(run):
    root, pl = run
    ui = FakeUi(root)
    a = api(root)
    app_queue(root, 'deezer', '1 next /mnt/mmc/Dl/missing.flac')
    assert toasts(ui, 1) == [SAME]
    (root/'mnt/mmc/Dl/notes.txt').write_text('no song')
    app_queue(root, 'deezer', '2 last /mnt/mmc/Dl/notes.txt')
    assert toasts(ui, 2) == [SAME, SAME], 'not a song'
    app_queue(root, 'deezer', '3 last /mnt/mmc/Dl/one.flac', 'x', '4 sideways /mnt/mmc/Dl/two.mp3')
    assert toasts(ui, 3) == [SAME, SAME, LAST], 'lines of another shape are passed over'
    pl.pump()
    assert pl.songs() == [] and up_next(a) == (0, ['/mnt/mmc/Dl/one.flac']), 'loaded, not started'


@pytest.mark.parametrize('prepare', [downloads])
def test_an_app_s_queue_read_to_4_kb_leaves_a_cut_line_out(run):
    root, pl = run
    ui = FakeUi(root)
    a = api(root)
    pad = '/mnt/mmc/Dl/' + 'x' * 987 + '.flac'  # not there: Queue unchanged, a line of 1012 bytes
    lines = [f'{i} last {pad}' for i in range(4)] + ['9 last /mnt/mmc/Dl/two.mp3', '10 last /mnt/mmc/Dl/one.flac']
    assert len(''.join(l + '\n' for l in lines[:5])) < 4094 < len(''.join(l + '\n' for l in lines))
    app_queue(root, 'deezer', *lines)
    assert toasts(ui, 1) == [LAST]
    assert up_next(a) == (0, ['/mnt/mmc/Dl/two.mp3']), 'the line cut at 4 KB is left out whole'


@pytest.mark.parametrize('prepare', [downloads])
def test_while_an_app_s_answer_plays_its_queue_takes_none(run):
    """a stream's queue takes none (queue_add): Queue unchanged"""
    root, pl = run
    ui = FakeUi(root)
    sock = catalogue(root)
    play_list(root, [1, SERVER + 1], 1)
    assert wait_for(root/'tmp/q2-navi.catplay')
    land(root, '/mnt/mmc/.navi/cache/s1.flac')
    answer(root, '/mnt/mmc/.navi/cache/s1.flac')
    pl.pump(1.0)
    assert pl.songs() == [('set-songurl', '/mnt/mmc/.navi/cache/s1.flac')]
    app_queue(root, 'deezer', '1 next /mnt/mmc/Dl/one.flac')
    assert toasts(ui, 1) == [SAME]
    sock.close()


def hostile(root):
    """files a hostile line would reach, each there, so only the path's rule refuses it"""
    downloads(root)
    land(root, '/mnt/mmc/.other/s.flac', '/mnt/mmc/.q2pod/s.flac', '/mnt/mmc/Dl/.hidden/s.flac', '/tmp/s.flac',
         '/mnt/mmc/.vamp/s.flac')
    os.symlink(root/'tmp/s.flac', root/'mnt/mmc/Dl/out.flac')
    os.symlink(root/'mnt/mmc/.other/s.flac', root/'mnt/mmc/Dl/into.flac')


HOSTILE = [
    ('a .. segment', '/mnt/mmc/Dl/../.other/s.flac'),
    ('a dot folder', '/mnt/mmc/Dl/.hidden/s.flac'),
    ('off the card', '/tmp/s.flac'),
    ("another app's folder", '/mnt/mmc/.other/s.flac'),
    ('a firmware-owned folder', '/mnt/mmc/.q2pod/s.flac'),
    ('the VampOS folder', '/mnt/mmc/.vamp/s.flac'),
    ('a symlink off the card', '/mnt/mmc/Dl/out.flac'),
    ("a symlink into another app's folder", '/mnt/mmc/Dl/into.flac'),
]


@pytest.mark.parametrize('prepare', [hostile])
@pytest.mark.parametrize('why,bad', HOSTILE, ids=[h[0] for h in HOSTILE])
def test_an_app_s_queue_refuses_a_path_outside_the_card_s_music_and_its_own_folder(run, why, bad):
    root, pl = run
    ui = FakeUi(root)
    a = api(root)
    app_queue(root, 'deezer', f'1 next {bad}')
    assert toasts(ui, 1) == [SAME], why
    app_queue(root, 'deezer', f'1 next {bad}', '2 last /mnt/mmc/.deezer/own.flac')
    assert toasts(ui, 2) == [SAME, LAST], 'its own folder is its own'
    assert up_next(a) == (0, ['/mnt/mmc/.deezer/own.flac']), why


def hostile_q2pod(root):
    hostile(root)
    card_app(root, 'q2pod')  # a q2app in a firmware-owned folder, there at the first look, its .queue not yet


@pytest.mark.parametrize('prepare', [hostile_q2pod])
def test_a_firmware_owned_id_s_queue_file_is_never_read(run):
    """an app id the firmware keeps (netupdate.c reserved[]: q2pod) is no card app's, so its .queue is nobody's"""
    root, pl = run
    ui = FakeUi(root)
    a = api(root)
    app_queue(root, 'q2pod', '1 next /mnt/mmc/.q2pod/s.flac')
    app_queue(root, 'deezer', '1 next /mnt/mmc/Dl/one.flac')
    assert toasts(ui, 1) == [NEXT]
    app_queue(root, 'deezer', '2 last /mnt/mmc/Dl/two.mp3')  # a pass that began after q2pod's write has ended
    assert toasts(ui, 2) == [NEXT, LAST], ui.lines
    assert up_next(a) == (0, ['/mnt/mmc/Dl/one.flac', '/mnt/mmc/Dl/two.mp3'])


def play_paths(a, at, shuffle, *paths, fields=''):
    a.say(f'play paths {at} {shuffle} {len(paths)}{fields}')
    for p in paths:
        a.say(p)
    return a.line()


@pytest.mark.parametrize('prepare', [downloads])
def test_play_paths_plays_card_songs_by_path_as_a_queue_that_takes_play_next(run):
    """a card app's local rows: the songs as a queue from AT, as play's ids are; Play Next and Last still work"""
    root, pl = run
    a = api(root)
    assert play_paths(a, 1, 0, '/mnt/mmc/Dl/one.flac', '/mnt/mmc/Dl/two.mp3', fields=' from=page:Downloads') == 'ok'
    pl.pump()
    assert pl.songs() == [('set-songurl', '/mnt/mmc/Dl/two.mp3')]
    a.say('queue next 1'), a.say('5')
    assert a.line() == 'ok'
    assert up_next(a) == (1, ['/mnt/mmc/Dl/one.flac', '/mnt/mmc/Dl/two.mp3', 5])
    a.say('queue list 0 1')
    assert a.line().endswith(' from=page:Downloads')
    while a.line() != 'ok':
        pass
    for head in ('play paths 0 0 0', 'play paths 2 0 1', 'play paths 0 0 1 from=Bad'):  # refused, no lines read
        a.say(head)
        assert a.line() == 'err play', head
    assert play_paths(a, 0, 0, '/mnt/mmc/Dl/missing.flac') == 'err play', 'not there'


@pytest.mark.parametrize('prepare', [hostile])
@pytest.mark.parametrize('why,bad', HOSTILE, ids=[h[0] for h in HOSTILE])
def test_play_paths_refuses_a_path_outside_the_card_s_music(run, why, bad):
    root, pl = run
    a = api(root)
    assert play_paths(a, 0, 0, '/mnt/mmc/Dl/one.flac', bad) == 'err play', why
    pl.pump()
    assert pl.songs() == [], 'nothing played'


SPACED = '/mnt/mmc/Dl/01 - Title [id] 100%.flac'
NAMED = '/mnt/mmc/Dl/Bj\u00f6rk \u2013 \u00dcn\u00ef.flac'


def encoded_word(p):
    """a card path as one Q2PLAY/1 word: every byte but letters, digits, / and -._~ percent-encoded, as UTF-8"""
    return urllib.parse.quote(p, safe='/')


def encoded(root):
    """hostile's files, songs whose names hold a space, a percent sign and non-ASCII, and decoys: folders literally
    named '%2eother' and '%2e%2e', whose raw paths pass the rule and whose decoded ones are another app's and a .."""
    hostile(root)
    land(root, SPACED, NAMED, '/mnt/mmc/%2eother/s.flac', '/mnt/mmc/Dl/%2e%2e/s.flac')


ENCODED_HOSTILE = [
    ('an encoded .. segment', '/mnt/mmc/Dl/%2e%2e/.other/s.flac'),
    ('an encoded .. and slashes', '/mnt/mmc/Dl/%2e%2e%2f.other%2fs.flac'),
    ('encoded slashes between segments', '/mnt/mmc/Dl%2f..%2f.other%2fs.flac'),
    ('an encoded dot folder', '/mnt/mmc/Dl/%2ehidden/s.flac'),
    ("another app's folder, its dot encoded (a decoy of that name there)", '/mnt/mmc/%2eother/s.flac'),
    ('an encoded .. over a decoy of that name', '/mnt/mmc/Dl/%2e%2e/s.flac'),
    ('an encoded leading slash into another app', '%2Fmnt%2Fmmc%2F.other%2Fs.flac'),
    ('an encoded NUL', '/mnt/mmc/Dl/one.flac%00.mp3'),
    ('an encoded line end', '/mnt/mmc/Dl/one.flac%0A'),
    ('a bad hex digit', '/mnt/mmc/Dl/one%zz.flac'),
    ('one hex digit', '/mnt/mmc/Dl/one.flac%4'),
    ('a lone % at the end', '/mnt/mmc/Dl/one.flac%'),
    ('a lone % before a slash', '/mnt/mmc/Dl/%/one.flac'),
    ('a raw space: no one word', '/mnt/mmc/Dl/one flac'),
]


@pytest.mark.parametrize('prepare', [encoded])
def test_play_paths_takes_each_path_as_one_percent_encoded_word(run):
    """docs/platform/playback.md#path-words: a path with a space, a percent sign and a non-ASCII name,
    sent percent-encoded, plays as the file it names; the queue holds it decoded"""
    root, pl = run
    a = api(root)
    assert play_paths(a, 0, 0, encoded_word(SPACED), encoded_word(NAMED), '/mnt/mmc/Dl/one.flac') == 'ok'
    pl.pump()
    assert pl.songs() == [('set-songurl', SPACED)]
    assert up_next(a) == (0, [SPACED, NAMED, '/mnt/mmc/Dl/one.flac'])


@pytest.mark.parametrize('prepare', [encoded])
@pytest.mark.parametrize('why,bad', ENCODED_HOSTILE, ids=[h[0] for h in ENCODED_HOSTILE])
def test_play_paths_refuses_an_encoding_that_decodes_to_what_the_rule_refuses(run, why, bad):
    root, pl = run
    a = api(root)
    assert play_paths(a, 0, 0, '/mnt/mmc/Dl/one.flac', bad) == 'err play', why
    pl.pump()
    assert pl.songs() == [], 'nothing played'




@pytest.mark.parametrize('prepare', [encoded])
@pytest.mark.parametrize('song', [SPACED, NAMED], ids=['space and percent', 'non-ASCII'])
def test_play_folder_takes_its_song_as_one_percent_encoded_word(run, song):
    root, pl = run
    a = api(root)
    a.say(f'play folder {encoded_word(song)} order=name')
    assert a.line() == 'ok'
    pl.pump()
    assert pl.songs()[0] == ('set-songurl', song)
    assert song in up_next(a)[1]


@pytest.mark.parametrize('prepare', [encoded])
@pytest.mark.parametrize('why,bad', ENCODED_HOSTILE, ids=[h[0] for h in ENCODED_HOSTILE])
def test_play_folder_refuses_an_encoding_that_decodes_to_what_the_rule_refuses(run, why, bad):
    root, pl = run
    a = api(root)
    a.say(f'play folder {bad}')
    assert a.line() == 'err play', why
    pl.pump()
    assert pl.songs() == [], 'nothing played'


@pytest.mark.parametrize('prepare', [downloads])
def test_play_paths_takes_an_app_s_own_folder_only_for_that_app(run):
    """app=ID: the caller plays for that app; a package's uid may name only its own id (/mnt/data/vamp/apps)"""
    root, pl = run
    (root/'mnt/data/vamp').mkdir(parents=True, exist_ok=True)
    (root/'mnt/data/vamp/apps').write_text(f'other 10001\ndeezer {os.getuid()}\n')
    a = api(root)
    assert play_paths(a, 0, 0, '/mnt/mmc/.deezer/own.flac') == 'err play', 'no app named'
    for app in ('other', 'q2pod', 'Bad'):  # another uid's app, a firmware-owned id, no id: refused, no lines read
        a.say(f'play paths 0 0 1 app={app}')
        assert a.line() == 'err play', app
    assert play_paths(a, 0, 0, '/mnt/mmc/.deezer/own.flac', fields=' app=deezer') == 'ok'
    pl.pump()
    assert pl.songs() == [('set-songurl', '/mnt/mmc/.deezer/own.flac')]


def folder(root):
    """a card app's downloads folder: three songs a minute apart, a file that is no song and a folder"""
    downloads(root)
    land(root, '/mnt/mmc/Dl2/b.flac', '/mnt/mmc/Dl2/a.flac', '/mnt/mmc/Dl2/c.mp3', '/mnt/mmc/Dl2/sub/d.flac')
    (root/'mnt/mmc/Dl2/notes.txt').write_text('no song')
    t = time.time()
    for name, age in (('a.flac', 300), ('b.flac', 120), ('c.mp3', 60)):
        os.utime(root/'mnt/mmc/Dl2'/name, (t - age, t - age))


@pytest.mark.parametrize('prepare', [folder])
def test_play_folder_plays_a_song_s_folder_from_it_newest_first_or_by_name(run):
    """library_lists.c songs_open: a local row's song plays its folder's songs from it (card_songs: songs alone, newest
    first, or with the row's album context by name, in track order)"""
    root, pl = run
    a = api(root)
    a.say('play folder /mnt/mmc/Dl2/b.flac')
    assert a.line() == 'ok'
    pl.pump()
    assert pl.songs() == [('set-songurl', '/mnt/mmc/Dl2/b.flac')]
    assert up_next(a) == (1, ['/mnt/mmc/Dl2/c.mp3', '/mnt/mmc/Dl2/b.flac', '/mnt/mmc/Dl2/a.flac'])
    a.say('play folder /mnt/mmc/Dl2/b.flac order=name from=page:Album')
    assert a.line() == 'ok'
    assert up_next(a) == (1, ['/mnt/mmc/Dl2/a.flac', '/mnt/mmc/Dl2/b.flac', '/mnt/mmc/Dl2/c.mp3'])
    for bad in ('/mnt/mmc/Dl2/gone.flac', '/mnt/mmc/Dl2/notes.txt', '/mnt/mmc/Dl2/', '/mnt/mmc/Dl2/sub',
                '/mnt/mmc/.other/s.flac', '/mnt/mmc/Dl2/../.other/s.flac'):
        a.say(f'play folder {bad}')
        assert a.line() == 'err play', bad


@pytest.mark.parametrize('prepare', [hostile])
def test_an_app_s_answer_passes_over_what_it_may_not_name(run):
    """an answer's m3u (.play) is held to the same rule: navi's own folder, none of another app's or the firmware's"""
    root, pl = run
    sock = catalogue(root)
    play_list(root, [SERVER + 1], 0)
    assert wait_for(root/'tmp/q2-navi.catplay')
    land(root, '/mnt/mmc/.navi/cache/s1.flac')
    # another app's song not there yet is passed over, not waited for
    answer(root, *[bad for _, bad in HOSTILE], '/mnt/mmc/.other/later.flac', '/mnt/mmc/.navi/cache/s1.flac')
    pl.pump(1.0)
    assert pl.songs() == [('set-songurl', '/mnt/mmc/.navi/cache/s1.flac')], pl.songs()
    sock.close()
