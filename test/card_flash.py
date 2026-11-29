#!/usr/bin/env python3
"""What a card boot of VampOS writes to the internal flash (docs/vamp-os-base.md#card-boot): nothing of its own.

The image's real rcS (os/board/q2/overlay) runs under this machine's sh in a bwrap sandbox laid out as a card boot
finds the Q2 (patch/q2vampos.sh): /mnt/data, a stand-in for today's Vamp's UBIFS, and /mnt/mmc, the card, both
mounted before rcS starts. Then q2libd and q2playd, built for this machine (test/libd.py's and test/playd.py's
builds), run as the image's run scripts start them for a few idle seconds. The commands that would reach the kernel
(mdev, mknod, ubiattach, ifconfig, hostname, dmesg) are stand-ins that record their arguments; mount is one too,
except a bind or a tmpfs onto /mnt/data or below it, which it really mounts (the sandbox has its own mount
namespace), so rcS's folder of VampOS's own on the card is the one the programs write through.

The checks: an idle card boot leaves /mnt/data with no new, changed or removed file (the hand-off's own log,
today's Vamp's, is there before and is left alone); VampOS's library, likes and boot log are on the card instead,
in .vamp/os/data; and a boot from flash binds nothing of the card's. Needs Linux, bwrap with user namespaces, cc,
FFmpeg's and SQLite's headers (tools/mac/q2env has them). Run it as python3 test/card_flash.py (pytest).
Q2_CARDFLASH_RCS names another copy of rcS, to show a broken one fails here."""
import hashlib
import os
import pathlib
import shutil
import sqlite3
import subprocess
import sys

import pytest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT/'test'))
OVERLAY = ROOT/'os/board/q2/overlay'
RCS = pathlib.Path(os.environ.get('Q2_CARDFLASH_RCS') or OVERLAY/'etc/init.d/rcS')
IDLE_S = 6

pytestmark = pytest.mark.skipif(not sys.platform.startswith('linux') or not shutil.which('bwrap'),
                                reason='needs Linux and bwrap (tools/mac/q2env)')

# Each stand-in appends "NAME ARGS" to /rec. mount also mounts a bind or a tmpfs whose target is /mnt/data or below.
STUB = '#!/bin/sh\necho "${0##*/} $*" >> /rec\n'
MOUNT = STUB + '''eval "dst=\\${$#}"
case "$dst" in
/mnt/data | /mnt/data/*)
    case " $* " in
    *' bind '* | *' -o bind '* | *' --bind '* | *' -t tmpfs '*) exec /usr/bin/mount "$@" ;;
    esac ;;
esac
exit 0
'''
STUBS = ('mdev', 'mknod', 'ubiattach', 'ifconfig', 'hostname', 'dmesg', 'umount')


@pytest.fixture(scope='session')
def programs(tmp_path_factory):
    import libd
    import playd
    sys.path.insert(0, str(ROOT/'tools'))  # tools/thirdparty.py before test/thirdparty.py, for player.mbedtls
    out = tmp_path_factory.mktemp('programs')
    return libd.compile_q2libd(out), playd.build(out)


def snapshot(d):
    """{path under d: (kind, size, mtime_ns, sha256)} of everything in d"""
    got = {}
    for p in sorted(d.rglob('*')):
        st = p.lstat()
        kind = 'link' if p.is_symlink() else 'dir' if p.is_dir() else 'file'
        digest = hashlib.sha256(p.read_bytes()).hexdigest() if kind == 'file' else ''
        got[str(p.relative_to(d))] = (kind, st.st_size if kind == 'file' else 0, st.st_mtime_ns if kind != 'dir' else 0, digest)
    return got


def differences(before, after):
    return ([f'new {p}' for p in after if p not in before] + [f'removed {p}' for p in before if p not in after]
            + [f'changed {p}' for p in before if p in after and before[p] != after[p]])


def owners_data(data):
    """/mnt/data as on a Q2 that has run today's Vamp: its settings, stock's database, the stores beside them, and
    the hand-off's log, which q2vampos wrote before rcS"""
    data.mkdir(parents=True)
    (data/'config.ini').write_text('[SYSSET]\nTIMEZONE=22\n[PLAYSET]\nVOLUME=37\n')
    (data/'q2ui.args').write_text('--touch-catchup on\n')
    db = sqlite3.connect(data/'database.db')
    db.execute('create table songtable (name text, songer text, id integer, album text, track integer, fileurl text)')
    db.execute('create table myfav (name text, songer text, id integer, album text, fileurl text)')
    db.commit()
    db.close()
    (data/'bluetooth').mkdir(mode=0o700)
    (data/'q2-guest').mkdir()
    (data/'q2-guest/config').write_text('enabled=0\n')
    (data/'vamp').mkdir()
    (data/'vamp/handoff.log').write_text('2026-11-29 08:19:01 the chroot started\n')


def boot(tmp, programs, card=True, rcs=RCS):
    """rcS, then q2libd and q2playd as their run scripts start them, idle for IDLE_S; the record of the stand-ins"""
    libd, playd = programs
    root, data, mmc, sbin = tmp/'root', tmp/'data', tmp/'mmc', tmp/'sbin'
    for d in (root/'etc', root/'usr/libexec', data, mmc/'.vamp/os', sbin, tmp/'opt'):
        d.mkdir(parents=True, exist_ok=True)
    shutil.copytree(OVERLAY/'etc', root/'etc', dirs_exist_ok=True)
    shutil.copy(rcs, root/'etc/init.d/rcS')
    shutil.copy('/etc/ld.so.cache', root/'etc/ld.so.cache')  # this machine's programs find their libraries by it
    shutil.copytree(OVERLAY/'usr/libexec/vamp', root/'usr/libexec/vamp')
    for name in STUBS:
        (sbin/name).write_text(STUB)
    (sbin/'mount').write_text(MOUNT)
    for p in sbin.iterdir():
        p.chmod(0o755)
    shutil.copy(libd, tmp/'opt/q2libd')
    shutil.copy(playd, tmp/'opt/q2playd')
    (tmp/'rec').write_text('')
    (tmp/'modules').write_text('')
    (tmp/'fb0').write_bytes(b'')
    host = [a for d in ('bin', 'lib', 'lib32', 'lib64') if pathlib.Path('/'+d).exists()
            for a in (('--symlink', os.readlink('/'+d), '/'+d) if pathlib.Path('/'+d).is_symlink() else ('--ro-bind', '/'+d, '/'+d))]
    # a card boot: today's Vamp mounted both before rcS (q2vampos's binds); a boot from flash: neither /mnt/data
    # (rcS finds no "userdata" partition here and makes it a tmpfs) nor anything VampOS's own on the card
    binds = ['--bind', str(data), '/mnt/data'] if card else ['--dir', '/mnt/data']
    script = ('/etc/init.d/rcS; /opt/q2libd & l=$!; /opt/q2playd --db /mnt/data/vamp/library.db & p=$!; '
              f'sleep {IDLE_S}; kill $l $p; wait')
    cmd = ['bwrap', '--unshare-user', '--uid', '0', '--gid', '0', '--cap-add', 'ALL', '--unshare-pid', '--unshare-uts',
           '--die-with-parent', '--ro-bind', '/usr', '/usr', *host, '--ro-bind', str(sbin), '/sbin', '--bind', str(root/'etc'), '/etc',
           '--tmpfs', '/usr/libexec', '--ro-bind', str(root/'usr/libexec/vamp'), '/usr/libexec/vamp', '--ro-bind', str(tmp/'opt'), '/opt', '--proc', '/proc',
           '--ro-bind', str(tmp/'modules'), '/proc/modules', '--dev', '/dev', '--bind', str(tmp/'fb0'), '/dev/fb0',
           '--tmpfs', '/tmp', '--tmpfs', '/run', '--bind', str(tmp/'rec'), '/rec', *binds, '--bind', str(mmc), '/mnt/mmc',
           '/bin/sh', '-c', script]
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=IDLE_S + 60)
    return (tmp/'rec').read_text(), r.stdout + r.stderr


def test_an_idle_card_boot_writes_nothing_of_its_own_to_flash(tmp_path, programs):
    owners_data(tmp_path/'data')
    before = snapshot(tmp_path/'data')
    rec, out = boot(tmp_path, programs)
    diff = differences(before, snapshot(tmp_path/'data'))
    assert diff == [], f'an idle card boot wrote to the flash: {diff}\n{rec}\n{out[-2000:]}'
    own = tmp_path/'mmc/.vamp/os/data'
    assert (own/'library.db').exists(), f"q2libd's library on the card instead ({sorted(p.name for p in own.glob('*'))})"
    assert (own/'likes.db').exists(), "q2playd's likes on the card instead"
    assert 'rcS: done' in (own/'boot.log').read_text(), "VampOS's boot log on the card"
    assert not (own/'random-seed').exists(), "no random seed of a card boot's own: the kernel's pool is today's Vamp's"
    assert not (own/'handoff.log').exists(), "the hand-off's log is today's Vamp's, left where it is"


def test_a_boot_from_flash_binds_nothing_of_the_card_s(tmp_path, programs):
    rec, out = boot(tmp_path, programs, card=False)
    assert 'mount -t tmpfs -o mode=0755 tmpfs /mnt/data' in rec, f'rcS: no userdata here, so /mnt/data a tmpfs\n{rec}\n{out[-2000:]}'
    assert '.vamp/os/data' not in rec and not (tmp_path/'mmc/.vamp/os/data').exists(), f'nothing of the card bound\n{rec}'


if __name__ == '__main__':
    sys.exit(pytest.main([__file__, '-q']))
