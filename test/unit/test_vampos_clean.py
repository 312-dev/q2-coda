"""A VampOS image holds only what the tree puts there (docs/vamp-os-base.md#build): `build` empties Buildroot's target
directory and drops the target packages' install stamps before make (clean_target), writes contents.tsv, what each
package installed this time, the overlay and the scripts made (contents), and `release` takes only an image that
`build --clean` made, every path of it in that list."""
import json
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


def built(tmp_path, files, listed=None, **manifest):
    """An image of files with build's manifest.json (from_clean, its sha256) and contents.tsv (listed, else files) beside it"""
    image = squash(tmp_path, files)
    fields = {'sha256': vampos.sha256(image), 'from_clean': True, 'contents': 'contents.tsv', **manifest}
    (image.parent/'manifest.json').write_text(json.dumps(fields))
    vampos.write_contents(image.parent/'contents.tsv', {p: 'pkg' for p in (files if listed is None else listed)})
    return image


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


def release(image, tmp_path):
    vampos.release(image, tmp_path/'no.zip', 'v0.0.1', tmp_path/'rel', key='unused')


@needs_mksquashfs
@pytest.mark.parametrize('why,manifest,match', [
    ('no manifest', None, 'not built from clean'),
    ('an incremental build', {'from_clean': False}, 'not built from clean'),
    ('a manifest from before from_clean', {'from_clean': None}, 'not built from clean'),
    ('another build\'s manifest', {'sha256': '0' * 64}, 'is not the image'),
])
def test_release_refuses_an_image_not_built_from_clean(tmp_path, why, manifest, match):
    image = built(tmp_path, ['usr/bin/q2ui'], **(manifest or {}))
    if manifest is None:
        (image.parent/'manifest.json').unlink()
    with pytest.raises(SystemExit, match=match):
        release(image, tmp_path)
    assert not (tmp_path/'rel').exists(), f'{why}: something written for a refused image'


@needs_mksquashfs
def test_release_refuses_a_file_the_tree_does_not_account_for(tmp_path):
    image = built(tmp_path, ['usr/bin/q2ui', 'usr/share/vamp/icons/oled_status_down_d.png'], listed=['usr/bin/q2ui'])
    with pytest.raises(SystemExit, match='does not account for: usr/share/vamp/icons/oled_status_down_d.png'):
        release(image, tmp_path)
    assert not (tmp_path/'rel').exists()


@needs_mksquashfs
def test_a_clean_image_goes_on_to_compose(tmp_path):
    with pytest.raises((SystemExit, FileNotFoundError)) as e:
        release(built(tmp_path, ['usr/bin/q2ui']), tmp_path)
    assert not any(why in str(e.value) for why in ('not built from clean', 'does not account', 'is not the image'))


@needs_mksquashfs
def test_build_empties_the_target_and_an_incremental_build_is_not_from_clean(tmp_path, monkeypatch):
    cache = tmp_path/'cache'
    (cache/'src/vamp'/vampos.OVERLAY/'etc').mkdir(parents=True)
    (cache/'src/vamp'/vampos.OVERLAY/'etc/inittab').write_text('::sysinit:/etc/init.d/rcS\n')
    monkeypatch.setattr(vampos, 'CACHE', cache)
    monkeypatch.setattr(vampos.platform, 'system', lambda: 'Linux')
    monkeypatch.setattr(vampos, 'buildroot', lambda: tmp_path/'buildroot')
    monkeypatch.setattr(vampos, 'export', lambda *a, **k: 'c0ffee')
    monkeypatch.setattr(vampos, 'ui_art', lambda tree: None)
    seen = []

    def make(*cmd, **kw):  # Buildroot, as far as build sees it: a configuration, then a package and the image
        work = pathlib.Path(next(c for c in map(str, cmd) if c.startswith('O='))[2:])
        if 'vamp_q2_defconfig' in cmd:
            work.mkdir(parents=True, exist_ok=True)
            (work/'.config').write_text('')
            return
        seen.append((work.name, (work/'target/usr/share/stale.png').exists(), (work/'clean-leftover').exists()))
        if not (work/'build/q2ui-c0ffee').exists():
            package(work, 'q2ui', 'c0ffee', ['usr/bin/q2ui'])
        else:
            (work/'build/q2ui-c0ffee/.stamp_installed').write_text('')
        (work/'images').mkdir(exist_ok=True)
        squash(tmp_path, ['usr/bin/q2ui', 'etc/inittab'], work/'images/rootfs.squashfs')
    monkeypatch.setattr(vampos, 'run', make)
    (cache/'out-clean').mkdir(parents=True)
    (cache/'out-clean/clean-leftover').write_text('')
    (cache/'out/target/usr/share').mkdir(parents=True)
    (cache/'out/target/usr/share/stale.png').write_bytes(b'x')
    out = tmp_path/'run'
    vampos.build(out, clean=True)
    vampos.from_clean(out/'vampos.squashfs')
    vampos.build(out)
    assert seen == [('out-clean', False, False), ('out', False, False)], 'make ran over an earlier build\'s files'
    assert json.loads((out/'manifest.json').read_text())['from_clean'] is False
    with pytest.raises(SystemExit, match='not built from clean'):
        vampos.from_clean(out/'vampos.squashfs')
