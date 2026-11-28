"""A VampOS image holds only what the tree puts there (docs/vamp-os-base.md#build): `build` empties Buildroot's target
directory and drops the target packages' install stamps before make (clean_target), and writes contents.tsv, what each
package installed this time, the overlay and the scripts made (contents), which an image is checked against (unaccounted)."""
import os
import pathlib
import shutil
import subprocess
import time

import pytest

import vampos

needs_mksquashfs = pytest.mark.skipif(not shutil.which('mksquashfs'), reason='squashfs-tools')


def squash(tmp_path, files, out=None):
    root = tmp_path/'root'
    if root.exists():
        shutil.rmtree(root)
    for f in files:
        (root/f).parent.mkdir(parents=True, exist_ok=True)
        (root/f).write_bytes(b'x')
    out = out or tmp_path/'run/vampos.squashfs'
    out.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(['mksquashfs', root, out, '-noappend', '-quiet', '-no-progress'], check=True, capture_output=True)
    return out


def package(work, name, version, paths, stamp=True):
    d = work/'build'/f'{name}-{version}'
    d.mkdir(parents=True)
    (d/'.files-list.txt').write_text(''.join(f'{name},./{p}\n' for p in paths))
    for s in ('.stamp_built', '.stamp_target_installed', '.stamp_installed') if stamp else ('.stamp_built',):
        (d/s).write_text('')
    return d


def test_clean_target_empties_the_target_and_drops_the_target_install_stamps(tmp_path):
    work = tmp_path/'out'
    (work/'target/usr/share/vamp/icons').mkdir(parents=True)
    (work/'target/usr/share/vamp/icons/oled_status_down_d.png').write_bytes(b'stale')
    q2ui = package(work, 'q2ui', 'a', ['usr/bin/q2ui'])
    (q2ui/'.files-list.before').write_text('left by an interrupted install\n')
    host = work/'build/host-zic-2026b'
    host.mkdir()
    for s in ('.stamp_built', '.stamp_host_installed', '.stamp_installed'):
        (host/s).write_text('')
    vampos.clean_target(work)
    assert not (work/'target').exists(), 'a file in the target directory survives into the next image'
    assert sorted(p.name for p in q2ui.iterdir()) == ['.files-list.txt', '.stamp_built'], 'the target package installs again, its build kept'
    assert sorted(p.name for p in host.iterdir()) == ['.stamp_built', '.stamp_host_installed', '.stamp_installed'], 'a host package is left alone'


def test_contents_names_what_this_build_installed_and_what_the_scripts_made(tmp_path):
    work = tmp_path/'out'
    old = package(work, 'q2ui', 'old', ['usr/bin/q2ui', 'usr/share/vamp/icons/oled_status_down_d.png'])
    hour_ago = time.time() - 3600
    for s in old.iterdir():
        os.utime(s, (hour_ago, hour_ago))
    since = time.time() - 1
    package(work, 'q2ui', 'new', ['usr/bin/q2ui', 'usr/share/vamp/icons/oled_status_bt_d.png'])
    package(work, 'busybox', '1.37.0', ['bin/busybox', 'bin/sh'])
    (work/'.config').write_text('BR2_TOOLCHAIN_GLIBC_GCONV_LIBS_LIST="GB18030"\n')
    overlay = tmp_path/'overlay'
    (overlay/'etc/sv/q2ui').mkdir(parents=True)
    (overlay/'etc/sv/q2ui/run').write_text('#!/bin/sh\n')
    found = vampos.contents(work, overlay, since)
    assert 'usr/share/vamp/icons/oled_status_down_d.png' not in found, 'an earlier version\'s list counted'
    assert found['usr/share/vamp/icons/oled_status_bt_d.png'] == 'q2ui' and found['bin/sh'] == 'busybox'
    assert found['etc/sv/q2ui/run'] == 'overlay' and found['etc/sv/q2ui/supervise'] == 'post-build.sh'
    assert found['usr/lib/gconv/GB18030.so'] == 'target-finalize' and found['etc/passwd.base'] == 'post-fakeroot.sh'
    assert 'etc/sv/q2ui' not in found, 'a folder listed'
    vampos.write_contents(tmp_path/'contents.tsv', found)
    assert vampos.read_contents(tmp_path/'contents.tsv') == found


@needs_mksquashfs
def test_unaccounted_names_a_file_nothing_installed(tmp_path):
    image = squash(tmp_path, ['usr/bin/q2ui', 'usr/share/vamp/icons/oled_status_down_d.png'])
    assert vampos.unaccounted(image, {'usr/bin/q2ui'}) == ['usr/share/vamp/icons/oled_status_down_d.png']
    assert vampos.unaccounted(image, {'usr/bin/q2ui', 'usr/share/vamp/icons/oled_status_down_d.png'}) == []
