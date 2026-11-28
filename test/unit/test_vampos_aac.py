"""fdk-aac stays out of every VampOS release (docs/vamp-os-base.md#toolchain-decisions): `vampos.py release` refuses an
image that holds the library, before anything is composed or signed, and an image built without --aac passes."""
import json, pathlib, shutil, subprocess

import pytest

import vampos

needs_mksquashfs = pytest.mark.skipif(not shutil.which('mksquashfs'), reason='squashfs-tools')


def image(tmp_path, *files):
    root = tmp_path/'root'
    for f in ('usr/lib/libc.so.6', *files):
        (root/f).parent.mkdir(parents=True, exist_ok=True)
        (root/f).write_bytes(b'x')
    out = tmp_path/'vampos.squashfs'
    subprocess.run(['mksquashfs', root, out, '-noappend', '-quiet', '-no-progress'], check=True, capture_output=True)
    return out


@needs_mksquashfs
@pytest.mark.parametrize('name', ['usr/lib/libfdk-aac.so.2.0.3', 'usr/lib/libfdk-aac.so.2', 'usr/lib/libfdk-aac.so'])
def test_release_refuses_an_image_with_fdk_aac(tmp_path, name):
    with pytest.raises(SystemExit, match='fdk-aac'):
        vampos.release(image(tmp_path, name), tmp_path/'no.zip', 'v0.0.1', tmp_path/'rel', key='unused')
    assert not (tmp_path/'rel').exists(), 'nothing written for a refused image'


@needs_mksquashfs
def test_an_image_without_it_goes_on_to_compose(tmp_path):
    clean = image(tmp_path, 'usr/lib/libsbc.so.1')  # as `build --clean` leaves it (test_vampos_clean.py)
    (tmp_path/'manifest.json').write_text(json.dumps({'sha256': vampos.sha256(clean), 'from_clean': True}))
    vampos.write_contents(tmp_path/'contents.tsv', {p: 'pkg' for p in ('usr/lib/libc.so.6', 'usr/lib/libsbc.so.1')})
    with pytest.raises((SystemExit, FileNotFoundError)) as e:
        vampos.release(clean, tmp_path/'no.zip', 'v0.0.1', tmp_path/'rel', key='unused')
    assert 'fdk-aac' not in str(e.value) and 'not built from clean' not in str(e.value), 'refused for a library it does not hold'
