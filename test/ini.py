#!/usr/bin/env python3
"""ini/q2ini.h, the one way VampOS's services write stock's config.ini (docs/vamp-os.md#user-data), built for this
machine into a small program that sets one key: two writers at the same instant both landing, a write leaving every
other byte as it was, keys nobody here knows kept, a lock left by a writer that died stopping nobody. Run it as
python3 test/ini.py (pytest). Q2INI_DIR builds another copy of the header's folder, to show a broken one fails here."""
import os
import pathlib
import subprocess
import time

import pytest

ROOT = pathlib.Path(__file__).resolve().parents[1]
INI_DIR = pathlib.Path(os.environ.get('Q2INI_DIR') or ROOT/'ini')
HARNESS = r'''
#include <stdio.h>
#include <unistd.h>
#include "q2ini.h"
int main(int argc, char **argv) {
    if (argc != 5) return 2;
    int r = q2ini_set(argv[1], argv[2], argv[3], argv[4]);
    printf("%d\n", r);
    return r < 0;
}
'''


def build(out, hook):
    (out/'set.c').write_text(HARNESS)
    flags = ['-DQ2INI_HOOK()=usleep(300000)'] if hook else []
    subprocess.run(['cc', '-std=c11', '-D_DEFAULT_SOURCE', '-Wall', '-Wextra', '-Werror', '-O2', '-I', str(INI_DIR), *flags,
                    '-o', str(out/'set'), str(out/'set.c')], check=True)
    return out/'set'


@pytest.fixture(scope='session')
def setter(tmp_path_factory):
    return build(tmp_path_factory.mktemp('ini'), False)


@pytest.fixture(scope='session')
def slow_setter(tmp_path_factory):
    """the same with 300 ms between the read and the rename: a window two writers can both be inside"""
    return build(tmp_path_factory.mktemp('ini-slow'), True)


# stock's file as the owner's Q2 keeps it: CRLF, its sections in its order, a key with no value, and keys stock never
# wrote (today's Vamp's, and one nobody knows)
INI = ('[SYSSET]\r\nLANGUAGE=2\r\nLIGHTTIME=1\r\nBTLINKMAC=\r\n[PLAYSET]\r\nVOLUME=30\r\nMAXVOLUME=100\r\n'
       '[Q2POD]\r\nTHEME=1\r\nODDKEY=keep me\r\n')


def ini(path):
    return path.read_bytes().decode()


def put(setter, path, section, key, value):
    r = subprocess.run([str(setter), str(path), section, key, value], capture_output=True, text=True)
    return r.stdout.strip()


def test_two_writers_of_different_keys_at_the_same_instant_both_land(slow_setter, tmp_path):
    """q2btd's BTNAME and q2playd's VOLUME at once: the second waits on the lock and reads the first's file. Without
    the lock both read the old file and the later rename drops the earlier one's key (docs/vamp-os.md#user-data)"""
    f = tmp_path/'config.ini'
    f.write_bytes(INI.encode())
    a = subprocess.Popen([str(slow_setter), str(f), 'Q2POD', 'BTNAME', 'Den Q2'])
    time.sleep(0.1)  # inside a's window: a has read and not yet renamed
    b = subprocess.Popen([str(slow_setter), str(f), 'PLAYSET', 'VOLUME', '31'])
    assert a.wait(5) == 0 and b.wait(5) == 0
    assert ini(f) == INI.replace('VOLUME=30', 'VOLUME=31').replace('[Q2POD]\r\n', '[Q2POD]\r\nBTNAME=Den Q2\r\n')


def test_a_write_changes_one_value_and_keeps_every_other_byte(setter, tmp_path):
    f = tmp_path/'config.ini'
    f.write_bytes(INI.encode())
    assert put(setter, f, 'PLAYSET', 'VOLUME', '31') == '0'
    want = INI.replace('VOLUME=30', 'VOLUME=31')
    assert ini(f) == want, 'one value, every other byte as it was'
    assert put(setter, f, 'Q2POD', 'BTNAME', 'Den Q2') == '0'
    want = want.replace('[Q2POD]\r\n', '[Q2POD]\r\nBTNAME=Den Q2\r\n')
    assert ini(f) == want, "a new key after its section's header, with the file's CRLF"
    assert put(setter, f, 'NEWSEC', 'KEY', '1') == '0'
    want += '[NEWSEC]\r\nKEY=1\r\n'
    assert ini(f) == want, 'a new section at the end'
    inode = f.stat().st_ino
    assert put(setter, f, 'SYSSET', 'BTLINKMAC', '') == '1'
    assert f.stat().st_ino == inode and ini(f) == want, 'a value as it is: nothing written'
    assert put(setter, f, 'Q2POD', 'BTNAME', 'a\nb') == '-1' and ini(f) == want, 'no line end in a value'
    assert sorted(p.name for p in tmp_path.iterdir()) == ['config.ini', 'config.ini.lock'], 'no file left beside it'


def test_unknown_keys_round_trip(setter, tmp_path):
    """a section and keys no writer knows, a section whose name starts as another's, an LF file with no line end at its
    end: kept as they are, and a key in them set and read back"""
    f = tmp_path/'config.ini'
    f.write_bytes(b'[SYSSET]\nLANGUAGE=2\n[ODDX]\nX=9\n[ODD]\nX=1\nWHO KNOWS\n[LAST]')
    assert put(setter, f, 'SYSSET', 'LIGHTTIME', '2') == '0'
    assert ini(f) == '[SYSSET]\nLIGHTTIME=2\nLANGUAGE=2\n[ODDX]\nX=9\n[ODD]\nX=1\nWHO KNOWS\n[LAST]'
    assert put(setter, f, 'ODD', 'ZZTOP', '7') == '0'
    assert put(setter, f, 'LAST', 'K', 'v') == '0', 'a header with no line end, the file\'s last'
    assert ini(f) == '[SYSSET]\nLIGHTTIME=2\nLANGUAGE=2\n[ODDX]\nX=9\n[ODD]\nZZTOP=7\nX=1\nWHO KNOWS\n[LAST]\nK=v\n'
    assert put(setter, f, 'ODD', 'X', '2') == '0'
    assert ini(f) == '[SYSSET]\nLIGHTTIME=2\nLANGUAGE=2\n[ODDX]\nX=9\n[ODD]\nZZTOP=7\nX=2\nWHO KNOWS\n[LAST]\nK=v\n', '[ODDX] is not [ODD]'
    g = tmp_path/'last.ini'
    g.write_bytes(b'[A]\r\nK=1')
    assert put(setter, g, 'A', 'K', '2') == '0' and g.read_bytes() == b'[A]\r\nK=2', 'the last line keeps having no line end'


def test_a_writer_that_died_holding_the_lock_stops_nobody(setter, tmp_path):
    f = tmp_path/'config.ini'
    f.write_bytes(INI.encode())
    holder = subprocess.Popen(['python3', '-c', 'import fcntl, sys, time\nf = open(sys.argv[1], "a")\n'
                               'fcntl.flock(f, fcntl.LOCK_EX)\nprint("held", flush=True)\ntime.sleep(60)', str(f) + '.lock'],
                              stdout=subprocess.PIPE, text=True)
    assert holder.stdout.readline().strip() == 'held'
    w = subprocess.Popen([str(setter), str(f), 'PLAYSET', 'VOLUME', '31'])
    time.sleep(0.5)
    assert w.poll() is None and ini(f) == INI, 'a held lock: the writer waits, nothing written'
    holder.kill(), holder.wait()
    assert w.wait(5) == 0 and 'VOLUME=31\r\n' in ini(f), 'its holder gone: the write goes on'

