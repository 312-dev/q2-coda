#!/usr/bin/env python3
"""Build VampOS's base image from os/ (docs/vamp-os-base.md), and compose it with the vendor set.

    python3 tools/vampos.py build --out DIR [--worktree] [--jobs N] [--aac] [--clean]   # DIR/vampos.squashfs, manifest.json, contents.tsv
    python3 tools/vampos.py compose --image vampos.squashfs (--zip ZIP | --rootfs DIR) --out composed.squashfs
    python3 tools/vampos.py vendor-manifest ZIP                       # (re)write os/vendor/V1.36.tsv
    python3 tools/vampos.py qemu                                      # the static qemu-mipsel test/os_image.py boots with
    python3 tools/vampos.py card --image composed.squashfs --card DIR [--always | --no-switch]
    python3 tools/vampos.py release --image vampos.squashfs --zip ZIP --tag TAG --out DIR [--key PEM]
    python3 tools/vampos.py zones OUT                                 # q2sysd's zone table (os/board/q2/post-build.sh)

`build` runs Buildroot (BUILDROOT, pinned by SHA-256, with os/patches/buildroot applied) over os/ as a
BR2_EXTERNAL tree. Its sources are exported from git first: this tree's os/, tools/, player/, playd/, sysd/, libd/, netd/, pkgd/, patch/,
remote/iroh-sidecar (the crate tools/iroh.py's pin names), assets/signing, assets/fonts, assets/boot-anim.q2a and the
games' art (assets/games, assets/popstall) at HEAD, and q2ui's ui/ and patch/ from the same commit (this branch carries ui/ since its merge of integ/vamp-dev), so the image is a function of the commits
it names (manifest.json); --worktree exports the working tree instead, for a try, and says so. It needs
Linux and a case-sensitive file system: on a Mac it runs under tools/mac/q2env, whose q2-os volume holds
CACHE. Downloads go to DL. Before make it empties Buildroot's target directory and has every target package install
again (clean_target: Buildroot never removes a file from it, so a file no package installs any more would stay), and
after it writes DIR/contents.tsv, every path the tree accounts for (contents), which test/os_image.py checks the image
against. --clean builds from nothing in a work folder of its own (out-clean), toolchain and all, and says so in
manifest.json (from_clean); a build without it says from_clean false.

`card` lays a composed image out on a card (DIR, its root) for the card boot of a --dev build of today's Vamp
(patch/q2vampos.sh, docs/vamp-os-base.md#card-boot): .vamp/os/vampos.squashfs, its .sha256, and boot-once (one
boot, removed before the hand-off), boot-always, or no switch.

`release` makes what a Q2's q2pkgd stages (docs/pkgd.md): DIR/vampos.squashfs, DIR/release.txt (the image's SHA-512,
the vendor manifest's files and the SHA-256 the image composes to with V1.36's vendor set) and DIR/release.sig, the
release key's Ed25519 signature of it (the key's PEM from --key, or tools/signing.py's Q2_SIGNING_KEY). It refuses
an image that `build --clean` did not make, or with a path its contents.tsv does not name (from_clean).

`vampos.squashfs` holds no file of Shanling's. `compose` appends /vendor to a copy of it: the files
os/vendor/V1.36.tsv names, each checked against its SHA-256, taken from the user's own stock firmware ZIP or
from an unpacked root filesystem (on a Q2, its own running one: the installer's seam, docs/vamp-os.md#installer-and-updates).

`zones` writes the zone page's index to zone name table q2sysd reads (docs/sysd.md#the-clock), a name a line.
"""
import argparse
import hashlib
import io
import json
import os
import pathlib
import platform
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import time
import zipfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
# git as the build container's user, who may not own the worktree's files (git's safe.directory check)
GIT = ['git', '-c', 'safe.directory=*', '-C', str(ROOT)]
# GRAYTHINKPAD's path on both machines (tools/mac/q2env mounts the q2-os volume there on a Mac): the
# build directory's paths end up in the toolchain and its output.
CACHE = pathlib.Path(os.environ.get('Q2_OS_CACHE') or '/home/gray/.cache/q2-os')
DL = pathlib.Path(os.environ.get('Q2_OS_DL') or pathlib.Path.home()/'.cache/q2-os/dl')
JOBS = os.environ.get('Q2_OS_JOBS', '4')

# The 2026.02 long-term release; the hash is the one in buildroot.org's signed .sign file
BUILDROOT = ('2026.02.3', 'https://buildroot.org/downloads/buildroot-2026.02.3.tar.xz',
             '5a59e7501b0b4ec52c41f4bfa79412320e0b37eae5f719605a258e8d0c6fc7fb')
PATCHES = ROOT/'os/patches/buildroot'
VAMP_PATHS = ['os', 'tools', 'player', 'playd', 'sysd', 'libd', 'netd', 'btd', 'pkgd', 'dacloop', 'scrobd', 'tuner', 'dlnad', 'sendd', 'carrd', 'gate', 'perm', 'ini', 'patch', 'remote/iroh-sidecar', 'assets/signing', 'assets/fonts', 'assets/scrobble-ca.pem', 'assets/mozilla-ca.pem', 'assets/radio', 'assets/boot-anim.q2a', 'assets/games', 'assets/popstall', 'LICENSE']
Q2UI_PATHS = ['ui', 'patch', 'LICENSE', 'tools', 'assets/themes', 'assets/icons', 'assets/fonts']  # tools and assets: its art
MANIFEST = ROOT/'os/vendor/V1.36.tsv'
# A static qemu-mipsel for the boot test (test/os_image.py), the host's architecture: Ubuntu 24.04's, from
# Launchpad's permanent copy of the package
QEMU = {'aarch64': ('https://launchpad.net/ubuntu/+archive/primary/+files/qemu-user-static_8.2.2+ds-0ubuntu1.20_arm64.deb',
                    'd48d16638d07e0224bd4649dcd61e24be646e835a7aa16e01b65529c9765be8c')}
ROOTFS_ROOM = 72 << 20  # mtd2, as tools/build.py's
STOCK_ZIP_MEMBER = 'Q2 Firmware V1.36/update.tar'
STOCK_ROOTFS_MEMBER = 'recovery-update/rootfs.squashfs'
# Stock path prefix -> its place under /vendor
VENDOR_PLACES = [('module_driver/', 'vendor/module_driver/'), ('firmware/', 'vendor/firmware/'),
                 ('usr/data/', 'vendor/mcu/'), ('usr/bin/rtk_hciattach', 'vendor/bin/rtk_hciattach')]
# Shanling's programs in the set: rtk_hciattach, the RTL8733BS's Bluetooth attach (its firmware loader and line
# discipline set-up), which nothing of Vamp's replaces yet (docs/vamp-os-base.md#bluetooth)
VENDOR_PROGRAMS = ['usr/bin/rtk_hciattach']


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def run(*cmd, **kw):
    print('+', ' '.join(map(str, cmd)), file=sys.stderr, flush=True)
    subprocess.run([str(c) for c in cmd], check=True, **kw)


def fetch(url, digest):
    path = DL/url.rsplit('/', 1)[-1]
    if not (path.exists() and sha256(path) == digest):
        import urllib.request
        DL.mkdir(parents=True, exist_ok=True)
        part = path.with_suffix(path.suffix + '.part')
        with urllib.request.urlopen(url, timeout=600) as r, open(part, 'wb') as f:
            shutil.copyfileobj(r, f, 1 << 20)
        if sha256(part) != digest:
            part.unlink()
            sys.exit(f'os: {url} does not have SHA-256 {digest}')
        part.replace(path)
    return path


def buildroot():
    """Buildroot's tree, unpacked once with os/patches/buildroot applied; again when either changes."""
    version, url, digest = BUILDROOT
    tree = CACHE/f'buildroot-{version}'
    patches = sorted(PATCHES.glob('*.patch'))
    stamp = hashlib.sha256(repr((digest, [(p.name, sha256(p)) for p in patches])).encode()).hexdigest()
    if (tree/'.vamp-stamp').exists() and (tree/'.vamp-stamp').read_text() == stamp:
        return tree
    archive = fetch(url, digest)
    if tree.exists():
        shutil.rmtree(tree)
    CACHE.mkdir(parents=True, exist_ok=True)
    with tarfile.open(archive) as t:
        t.extractall(CACHE, filter='tar')
    for p in patches:
        run('patch', '-p1', '-d', tree, '-i', p)
    (tree/'.vamp-stamp').write_text(stamp)
    return tree


def export(commit, paths, dest, worktree=False):
    """paths at commit into dest (replaced), with a COMMIT file naming what it is; the working tree's files
    instead with worktree, named COMMIT-dirty when they differ from it."""
    full = subprocess.check_output([*GIT, 'rev-parse', commit], text=True).strip()
    if dest.exists():
        shutil.rmtree(dest)
    dest.mkdir(parents=True)
    if worktree:
        files = subprocess.check_output([*GIT, 'ls-files', '-co', '--exclude-standard', '-z', '--', *paths]).split(b'\0')
        for f in filter(None, files):
            src = ROOT/f.decode()
            if src.is_file():
                (dest/f.decode()).parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(src, dest/f.decode())
        dirty = subprocess.run([*GIT, 'diff', '--quiet', 'HEAD', '--', *paths]).returncode != 0
        dirty = dirty or bool(subprocess.check_output([*GIT, 'ls-files', '-o', '--exclude-standard', '--', *paths]))
        full += '-dirty' if dirty else ''
    else:
        archive = subprocess.check_output([*GIT, 'archive', '--format=tar', full, '--', *paths])
        with tarfile.open(fileobj=io.BytesIO(archive)) as t:
            t.extractall(dest, filter='tar')
    (dest/'COMMIT').write_text(full + '\n')
    return full


def ui_art(tree):
    """q2ui's glyphs (ui/image.c icon: oled_<name>_w.png and the rest in --icons), drawn by the pin's own tools/art.py
    from its themes, as today's Vamp's tools/build.py draws them into demo's images: into tree/icons, which the q2ui
    package installs in /usr/share/vamp/icons"""
    icons = tree/'icons'
    icons.mkdir()
    code = ('import pathlib, sys; sys.path.insert(0, "tools"); from theme import builtins; from art import theme_images\n'
            'for n, d in theme_images(builtins()).items(): pathlib.Path("icons", n + ".png").write_bytes(d)\n')
    subprocess.run([sys.executable, '-c', code], cwd=tree, check=True)


# The owner's own image with AAC over Bluetooth (docs/vamp-os-base.md#toolchain-decisions): C++ in the toolchain and
# bluez-alsa's fdk-aac codec. Off unless asked; its own work folder, as a toolchain change rebuilds everything; and
# `release` refuses what it makes (aac_inside).
AAC_CONFIG = 'BR2_TOOLCHAIN_BUILDROOT_CXX=y\nBR2_PACKAGE_VAMP_BLUEALSA_AAC=y\n'

# What Buildroot's target-finalize step and os/board/q2's two scripts make in the root file system outside any
# package's install, so in no package's .files-list.txt: with the packages' lists and the overlay, the whole of what the
# tree puts in the image (contents(), checked by test/os_image.py and `release`). A path post-build.sh or
# post-fakeroot.sh starts making goes here too, or the check flags it. Each etc/sv/NAME/supervise (post-build.sh's) is
# added beside a listed etc/sv/NAME/run, and usr/lib/gconv's modules from the configuration (BR2_TOOLCHAIN_GLIBC_GCONV_LIBS_LIST).
MADE_OUTSIDE_PACKAGES = {
    'etc/hostname': 'target-finalize', 'etc/issue': 'target-finalize',  # skeleton-init-common's
    'etc/shells': 'target-finalize',  # BusyBox's
    'usr/lib/os-release': 'target-finalize', 'etc/os-release': 'target-finalize',
    'usr/lib/gconv/gconv-modules': 'target-finalize',  # the toolchain's
    'module_driver': 'post-build.sh', 'firmware': 'post-build.sh', 'var/run': 'post-build.sh',
    'var/lib/dbus': 'post-build.sh', 'etc/localtime': 'post-build.sh', 'usr/share/vamp/timezones': 'post-build.sh',
    'etc/vamp-release': 'post-build.sh',
    'etc/passwd.base': 'post-fakeroot.sh', 'etc/group.base': 'post-fakeroot.sh',
}
OVERLAY = 'os/board/q2/overlay'
CONTENTS = 'contents.tsv'


def clean_target(work):
    """Empty Buildroot's target directory in work, and drop each target package's install stamps, so that `make`
    installs every package again from nothing: Buildroot itself never removes a file from the target directory, so a
    file a package no longer installs would stay in every image after it. Each package's build is kept; its file
    list is taken again (os/patches/buildroot/0002), and so is a snapshot left by an interrupted install."""
    if (work/'target').exists():
        shutil.rmtree(work/'target')
    for d in (work/'build').glob('*/') if (work/'build').is_dir() else ():
        if (d/'.stamp_target_installed').exists():
            for stamp in ('.stamp_target_installed', '.stamp_installed'):
                (d/stamp).unlink(missing_ok=True)
        (d/'.files-list.before').unlink(missing_ok=True)


RECIPE_STAMP = '.vamp_recipe'


def recipe_hashes(packages):
    """Each os/package folder's name and a hash of its files: what Buildroot builds that package from in this tree"""
    out = {}
    for d in sorted(p for p in packages.iterdir() if p.is_dir()) if packages.is_dir() else ():
        h = hashlib.sha256()
        for f in sorted(p for p in d.rglob('*') if p.is_file()):
            h.update(str(f.relative_to(d)).encode() + b'\0' + f.read_bytes() + b'\0')
        out[d.name] = h.hexdigest()
    return out


def recipe_builds(work, hashes):
    """work's build folders of the tree's own packages: (folder, its package's hash), by the longest package name that
    is the folder's name or the start of it before a version (q2ui-stb-V is q2ui-stb's, not q2ui's)"""
    found = []
    for d in sorted((work/'build').glob('*/')) if (work/'build').is_dir() else ():
        name = d.name.removeprefix('host-')
        owners = [p for p in hashes if name == p or name.startswith(p + '-')]
        if owners:
            found.append((d, hashes[max(owners, key=len)]))
    return found


def stale_recipes(work, hashes):
    """Remove each build folder of a package whose recipe changed since it was built (no stamp, or another hash), so
    make extracts, builds and installs it again: Buildroot reads a package's .mk afresh but redoes no step it has a
    stamp for, so a recipe changed under the same version (a header added to q2ui-stb's install, f91825ca) would
    otherwise never reach staging. ponytail: a package built against the old one is not rebuilt with it; q2ui, the
    one that matters, is a new build folder at each commit, and `build --clean` rebuilds everything."""
    gone = []
    for d, digest in recipe_builds(work, hashes):
        stamp = d/RECIPE_STAMP
        if not stamp.is_file() or stamp.read_text().strip() != digest:
            shutil.rmtree(d)
            gone.append(d.name)
    return gone


def stamp_recipes(work, hashes):
    """After a make that succeeded: each of the tree's build folders records the recipe it was built from"""
    for d, digest in recipe_builds(work, hashes):
        (d/RECIPE_STAMP).write_text(digest + '\n')


def contents(work, overlay, since):
    """{path: what put it there} of everything the tree accounts for in work's image: the file list of each package
    installed since `since` (a time.time(): the packages clean_target made install again, and any built anew), the
    overlay's files, and MADE_OUTSIDE_PACKAGES."""
    found = {}
    for d in sorted((work/'build').glob('*/')):
        listed, stamp = d/'.files-list.txt', d/'.stamp_installed'
        if listed.is_file() and stamp.exists() and stamp.stat().st_mtime >= since:
            for line in listed.read_text().splitlines():
                name, path = line.split(',', 1)
                found.setdefault(path.removeprefix('./'), name)
    for f in sorted(pathlib.Path(overlay).rglob('*')):
        if f.is_symlink() or not f.is_dir():
            found.setdefault(f.relative_to(overlay).as_posix(), 'overlay')
    config = (work/'.config').read_text() if (work/'.config').exists() else ''
    gconv = next((l.split('=', 1)[1].strip('"') for l in config.splitlines()
                  if l.startswith('BR2_TOOLCHAIN_GLIBC_GCONV_LIBS_LIST=')), '')
    made = dict(MADE_OUTSIDE_PACKAGES, **{f'usr/lib/gconv/{n}.so': 'target-finalize' for n in gconv.split()})
    made.update({p.removesuffix('/run') + '/supervise': 'post-build.sh' for p in found
                 if p.startswith('etc/sv/') and p.endswith('/run') and p.count('/') == 3})
    for path, by in made.items():
        found.setdefault(path, by)
    return found


def write_contents(path, found):
    path.write_text('# Every path the tree puts in vampos.squashfs, and what put it there (tools/vampos.py build)\n'
                    + ''.join(f'{p}\t{by}\n' for p, by in sorted(found.items())))


def read_contents(path):
    return dict(l.split('\t', 1) for l in pathlib.Path(path).read_text().splitlines() if l and not l.startswith('#'))


def image_paths(image):
    """{path: type letter as ls gives it} of every entry of a squashfs but its root"""
    listing = subprocess.run(['unsquashfs', '-lls', '-n', '-d', '', str(image)], check=True, capture_output=True,
                             text=True).stdout
    found = {}
    for line in listing.splitlines():
        m = re.search(r' \d\d:\d\d /(.+)$', line)
        if m:
            found[m.group(1).split(' -> ')[0]] = line[0]
    return found


def unaccounted(image, accounted):
    """The paths in image, a squashfs, that are not folders and that accounted (contents()'s, or read_contents's)
    does not name: a file left by an earlier build, or one made by something the tree does not say makes it"""
    return sorted(p for p, kind in image_paths(image).items() if kind != 'd' and p not in accounted)


def build(out, worktree=False, jobs=JOBS, aac=False, clean=False):
    """With clean, in a work folder of its own (out-clean, out-aac-clean) emptied first: a build from nothing,
    toolchain and all, the only kind `release` takes. Without, the shared work folder, its target emptied first."""
    if platform.system() != 'Linux':
        sys.exit('os: build runs on Linux; on a Mac, under tools/mac/q2env')
    out.mkdir(parents=True, exist_ok=True)
    started = time.monotonic()
    tree = buildroot()
    src = CACHE/'src'
    vamp = export('HEAD', VAMP_PATHS, src/'vamp', worktree)
    q2ui = export('HEAD', Q2UI_PATHS, src/'q2ui', worktree)  # this tree's own ui/: one source for q2ui
    ui_art(src/'q2ui')
    work = CACHE/(('out-aac' if aac else 'out') + ('-clean' if clean else ''))
    if clean and work.exists():
        shutil.rmtree(work)
    env = dict(os.environ, BR2_DL_DIR=str(DL))
    common = [f'O={work}', f'BR2_EXTERNAL={src}/vamp/os', f'VAMP_SRC={src}']
    run('make', '-C', tree, *common, 'vamp_q2_defconfig', env=env)
    if aac:
        with open(work/'.config', 'a') as f:
            f.write(AAC_CONFIG)
        run('make', '-C', tree, *common, 'olddefconfig', env=env)
        if not all(l in (work/'.config').read_text().splitlines() for l in AAC_CONFIG.split()):
            sys.exit('os: --aac: Buildroot did not keep C++ and the AAC codec in its configuration')
    # an earlier manifest no longer describes what is in out: gone until this build has written its own
    (out/'manifest.json').unlink(missing_ok=True)
    since = time.time() - 1  # file times a second coarse at worst
    clean_target(work)
    recipes = recipe_hashes(src/'vamp/os/package')
    redone = stale_recipes(work, recipes)
    if redone:
        print(f'os: built again, their recipes changed: {", ".join(redone)}', flush=True)
    run('nice', 'make', '-C', tree, *common, f'BR2_JLEVEL={jobs}', env=env)
    stamp_recipes(work, recipes)
    image = work/'images/rootfs.squashfs'
    shutil.copy(image, out/'vampos.squashfs')
    write_contents(out/CONTENTS, contents(work, src/'vamp'/OVERLAY, since))
    size = image.stat().st_size
    manifest = {'image': 'vampos.squashfs', 'sha256': sha256(image), 'bytes': size, 'room': ROOTFS_ROOM,
                'buildroot': BUILDROOT[0], 'vamp_commit': vamp, 'q2ui_commit': q2ui, 'aac': aac,
                'from_clean': clean, 'contents': CONTENTS, 'build_seconds': round(time.monotonic() - started)}
    (out/'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
    if size > ROOTFS_ROOM:
        sys.exit(f'os: vampos.squashfs is {size:,} bytes, over the {ROOTFS_ROOM:,} mtd2 holds')
    print(out/'vampos.squashfs')


# The zone page's saved index (stock's [SYSSET] TIMEZONE) to the zone q2sysd sets, from tools/build.py's TIMEZONES, which
# today's Vamp sets as demo's TZ. Its POSIX rules stand in for zones the stock rootfs's tzdata (older than 2022) has wrong;
# the image's own tzdata (Buildroot's) has them right, so those take their names here (docs/sysd.md#the-clock).
ZONE_FOR_RULE = {'<-12>12': 'Etc/GMT+12', 'CST6': 'America/Mexico_City', '<+0330>-3:30': 'Asia/Tehran',
                 '<+12>-12': 'Pacific/Fiji'}


def zone_names():
    sys.path.insert(0, str(ROOT/'tools'))
    import build
    return [ZONE_FOR_RULE.get(tz, tz) for _, tz in build.TIMEZONES]


def read_manifest(path=MANIFEST):
    """{stock path: (sha256, mode)} and the ZIP's SHA-256 from os/vendor/V1.36.tsv"""
    files, zip_sha = {}, None
    for line in path.read_text().splitlines():
        if line.startswith('# zip-sha256 '):
            zip_sha = line.split()[2]
        elif line and not line.startswith('#'):
            name, digest, mode = line.split('\t')
            files[name] = (digest, int(mode, 8))
    return files, zip_sha


def place(name):
    for stock, vendor in VENDOR_PLACES:
        if name.startswith(stock):
            return vendor + name[len(stock):]
    raise ValueError(f'os: {name} has no place under /vendor')


def stock_rootfs(zip_path, dest, zip_sha=None):
    """The stock rootfs.squashfs out of the user's firmware ZIP, into dest; its path."""
    raw = pathlib.Path(zip_path).read_bytes()
    if zip_sha and hashlib.sha256(raw).hexdigest() != zip_sha:
        sys.exit(f'os: {zip_path} is not the stock firmware the vendor manifest was made from')
    with zipfile.ZipFile(io.BytesIO(raw)) as z:
        update = z.read(STOCK_ZIP_MEMBER)
    with tarfile.open(fileobj=io.BytesIO(update)) as t:
        member = t.extractfile(STOCK_ROOTFS_MEMBER)
        sq = dest/'stock.squashfs'
        sq.write_bytes(member.read())
    return sq


def vendor_manifest(zip_path):
    with tempfile.TemporaryDirectory() as tmp:
        tmp = pathlib.Path(tmp)
        sq = stock_rootfs(zip_path, tmp)
        run('unsquashfs', '-q', '-n', '-d', tmp/'fs', sq, 'module_driver', 'firmware', 'usr/data/libmcu-bare.bin',
            *VENDOR_PROGRAMS)
        rows = []
        for f in sorted((tmp/'fs').rglob('*')):
            if f.is_file() and not f.is_symlink():
                name = f.relative_to(tmp/'fs').as_posix()
                place(name)
                rows.append(f'{name}\t{sha256(f)}\t{f.stat().st_mode & 0o7777:04o}')
    MANIFEST.parent.mkdir(parents=True, exist_ok=True)
    MANIFEST.write_text('# The vendor set (docs/vamp-os-base.md#the-vendor-set): stock V1.36 path, SHA-256, mode.\n'
                        '# Hashes are facts about Shanling\'s files; the files are never committed or shipped.\n'
                        f'# zip-sha256 {hashlib.sha256(pathlib.Path(zip_path).read_bytes()).hexdigest()}\n'
                        + ''.join(r + '\n' for r in rows))
    print(f'{MANIFEST}: {len(rows)} files')


def qemu():
    """The static qemu-mipsel of QEMU for this machine, unpacked once beside the downloads; its path."""
    url, digest = QEMU.get(platform.machine(), (None, None))
    if not url:
        sys.exit(f'os: no pinned qemu-user-static for {platform.machine()}; pass test/os_image.py --qemu')
    out = DL.parent/'qemu'/digest[:12]
    binary = out/'usr/bin/qemu-mipsel-static'
    if not binary.exists():
        if out.exists():
            shutil.rmtree(out)
        out.mkdir(parents=True)
        # the one file: the package's other paths include read-only folders of links
        tar = subprocess.check_output(['dpkg-deb', '--fsys-tarfile', fetch(url, digest)])
        with tarfile.open(fileobj=io.BytesIO(tar)) as t:
            t.extract('./usr/bin/qemu-mipsel-static', out, filter='tar')
    return binary


def mksquashfs():
    built = CACHE/'out/host/bin/mksquashfs'
    return built if built.exists() else 'mksquashfs'


def compose(image, out, zip_path=None, rootfs=None):
    files, zip_sha = read_manifest()
    with tempfile.TemporaryDirectory() as tmp:
        tmp = pathlib.Path(tmp)
        if zip_path:
            sq = stock_rootfs(zip_path, tmp, zip_sha)
            run('unsquashfs', '-q', '-n', '-d', tmp/'fs', sq, *files)
            rootfs = tmp/'fs'
        stage = tmp/'stage'
        for name, (digest, mode) in files.items():
            src = pathlib.Path(rootfs)/name
            if not src.is_file():
                sys.exit(f'os: the vendor set has no {name}')
            if sha256(src) != digest:
                sys.exit(f'os: {name} is not the file the vendor manifest names (an unsupported stock version, or damaged)')
            dst = stage/place(name)
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(src, dst)
            dst.chmod(mode)
        for d in sorted(stage.rglob('*'), reverse=True):
            if d.is_dir():
                d.chmod(0o755)
        epoch = struct.unpack_from('<I', pathlib.Path(image).read_bytes(), 8)[0]  # the base image's mkfs time
        shutil.copyfile(image, out)
        # append: /vendor joins the image's root; one thread and fixed owners and times, so the bytes depend
        # on the inputs alone (a Q2 composing must give what this machine gives)
        run(mksquashfs(), stage, out, '-no-progress', '-no-recovery', '-processors', '1', '-all-root',
            '-all-time', epoch, '-mkfs-time', epoch)
    size = pathlib.Path(out).stat().st_size
    if size > ROOTFS_ROOM:
        sys.exit(f'os: the composed image is {size:,} bytes, over the {ROOTFS_ROOM:,} mtd2 holds')
    print(f'{out}: {size:,} bytes, sha256 {sha256(out)}')


def card(image, root, switch='boot-once'):
    d = pathlib.Path(root)/'.vamp/os'
    d.mkdir(parents=True, exist_ok=True)
    for name in ('boot-once', 'boot-always'):
        if (d/name).exists():
            (d/name).unlink()
    shutil.copyfile(image, d/'vampos.squashfs.part')
    (d/'vampos.squashfs.part').replace(d/'vampos.squashfs')
    (d/'vampos.squashfs.sha256').write_text(f'{sha256(d/"vampos.squashfs")}  vampos.squashfs\n')
    if switch:
        (d/switch).write_text('')
    print(f'{d}: vampos.squashfs, vampos.squashfs.sha256{", " + switch if switch else ""}')


def aac_inside(image):
    """The paths of fdk-aac's library in image, a squashfs (an --aac build's): none may ship in a release"""
    listing = subprocess.run(['unsquashfs', '-l', '-n', str(image)], check=True, capture_output=True, text=True).stdout
    return [l for l in listing.splitlines() if pathlib.PurePath(l).name.startswith('libfdk-aac.so')]


def from_clean(image):
    """Stop unless image is what `build --clean` made: the manifest.json beside it says from_clean and names its bytes
    (an incremental build into the same folder writes from_clean false), and every path in it is in the contents.tsv
    beside it. A release is built from nothing, so that it holds no file an earlier build left (docs/vamp-os-base.md#build)."""
    image = pathlib.Path(image)
    where = image.parent/'manifest.json'
    manifest = json.loads(where.read_text()) if where.is_file() else {}
    if manifest.get('from_clean') is not True:
        sys.exit(f'os: {image} was not built from clean ({where}: {"from_clean false" if manifest else "none"}):'
                 ' a release takes `tools/vampos.py build --clean`\'s image')
    if manifest.get('sha256') != sha256(image):
        sys.exit(f'os: {image} is not the image {where} names')
    listed = image.parent/manifest.get('contents', CONTENTS)
    if not listed.is_file():
        sys.exit(f'os: no {listed} beside {image}')
    if extra := unaccounted(image, read_contents(listed)):
        sys.exit(f'os: {image} holds {len(extra)} path(s) the tree does not account for: {", ".join(extra[:5])}')


def release(image, zip_path, tag, out, key=None, clean_check=True):
    """clean_check False is test/pkgd.py's alone (no command line reaches it): its release of the sweep's incremental
    image, signed with a key made for the test, which no Q2 trusts"""
    import signing
    # fdk-aac's licence lets the owner's own images have it, never a release (docs/vamp-os-base.md#toolchain-decisions)
    if found := aac_inside(image):
        sys.exit(f'os: {image} holds fdk-aac ({found[0]}): an --aac build is for the owner\'s own device, never a release')
    if clean_check:
        from_clean(image)
    out = pathlib.Path(out)
    out.mkdir(parents=True, exist_ok=True)
    files, _ = read_manifest()
    with tempfile.TemporaryDirectory() as tmp:
        composed = pathlib.Path(tmp)/'composed.squashfs'
        compose(image, composed, zip_path=zip_path)
        digest = sha256(composed)
    shutil.copyfile(image, out/'vampos.squashfs')
    h = hashlib.sha512(pathlib.Path(image).read_bytes()).hexdigest()
    epoch = struct.unpack_from('<I', pathlib.Path(image).read_bytes(), 8)[0]
    lines = ['Q2REL/1', f'tag {tag}', f'image {h} {pathlib.Path(image).stat().st_size}', f'epoch {epoch}',
             *(f'file {n} {d} {m:o}' for n, (d, m) in files.items()), f'composed V1.36 {digest}']
    text = ''.join(l + '\n' for l in lines).encode()
    (out/'release.txt').write_bytes(text)
    pem = pathlib.Path(key).read_text() if key else os.environ.get(signing.ENV)
    if not pem:
        sys.exit('os: no signing key (--key, or Q2_SIGNING_KEY)')
    message = f'q2-coda-vampos-v1 {tag} {hashlib.sha512(text).hexdigest()}\n'.encode()
    (out/'release.sig').write_bytes(signing.sign(message, pem))
    print(f'{out}: release {tag}, composes to {digest}')


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    sub = ap.add_subparsers(dest='cmd', required=True)
    b = sub.add_parser('build')
    b.add_argument('--out', type=pathlib.Path, required=True)
    b.add_argument('--worktree', action='store_true')
    b.add_argument('--jobs', default=JOBS)
    b.add_argument('--aac', action='store_true', help="AAC over Bluetooth (fdk-aac): the owner's own device only, never a release")
    b.add_argument('--clean', action='store_true', help='from nothing, in a work folder of its own: what `release` takes')
    c = sub.add_parser('compose')
    c.add_argument('--image', type=pathlib.Path, required=True)
    c.add_argument('--out', type=pathlib.Path, required=True)
    g = c.add_mutually_exclusive_group(required=True)
    g.add_argument('--zip', type=pathlib.Path)
    g.add_argument('--rootfs', type=pathlib.Path)
    v = sub.add_parser('vendor-manifest')
    v.add_argument('zip', type=pathlib.Path)
    sub.add_parser('qemu')
    r = sub.add_parser('release')
    r.add_argument('--image', type=pathlib.Path, required=True)
    r.add_argument('--zip', type=pathlib.Path, required=True)
    r.add_argument('--tag', required=True)
    r.add_argument('--out', type=pathlib.Path, required=True)
    r.add_argument('--key')
    z = sub.add_parser('zones')
    z.add_argument('out', type=pathlib.Path)
    k = sub.add_parser('card')
    k.add_argument('--image', type=pathlib.Path, required=True)
    k.add_argument('--card', type=pathlib.Path, required=True)
    s = k.add_mutually_exclusive_group()
    s.add_argument('--always', action='store_true')
    s.add_argument('--no-switch', action='store_true')
    a = ap.parse_args()
    if a.cmd == 'build':
        build(a.out, a.worktree, a.jobs, a.aac, a.clean)
    elif a.cmd == 'compose':
        compose(a.image, a.out, a.zip, a.rootfs)
    elif a.cmd == 'release':
        release(a.image, a.zip, a.tag, a.out, a.key)
    elif a.cmd == 'card':
        card(a.image, a.card, None if a.no_switch else 'boot-always' if a.always else 'boot-once')
    elif a.cmd == 'zones':
        a.out.parent.mkdir(parents=True, exist_ok=True)
        a.out.write_text(''.join(name + '\n' for name in zone_names()))
    elif a.cmd == 'qemu':
        print(qemu())
    else:
        vendor_manifest(a.zip)


if __name__ == '__main__':
    main()
