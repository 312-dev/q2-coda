"""Vamp API 1's conformance transcripts (docs/platform/README.md#conformance): the `conformance` blocks of a protocol
page, replayed against the real service. `> line` is sent; `< line` must be the next answer byte for byte, `< ~ regex`
must match it whole; `<* ~ regex` passes over any answers that match. A block fenced `conformance not-replayed` is
documentation the replay skips, allowed only for the commands NOT_REPLAYED names (check_held). Each suite (test/playd.py, test/sysd.py,
test/netd.py, test/launch.py) calls blocks() and replay() from its own test_conformance with its stand-in Q2; test/api.py runs
the three."""
import os
import pathlib
import re
import socket
import threading
import time

PERM = pathlib.Path(os.environ.get('Q2PERM_DIR') or pathlib.Path(__file__).resolve().parents[1]/'perm')  # q2perm.h's folder; another, to show a gap fails
DOCS = pathlib.Path(os.environ.get('Q2API_DOCS') or pathlib.Path(__file__).resolve().parents[1]/'docs/platform')  # another copy, to show a gap fails


PERMISSIONS = ['playback', 'library', 'library-write', 'settings', 'network-hold', 'screen', 'music-files', 'background',
               'notices', 'ask']  # perm/q2perm.h's groups


def accounts(root, perms=PERMISSIONS, uid=None, name='tester'):
    """root's etc/passwd and etc/group as q2pkgd composes them, naming this process's uid (or uid) a package user in
    the groups of perms: a service under --root then checks the suite's own connections as a package's
    (perm/q2perm.h); the default, every permission, lets a suite's client do all it did"""
    uid = os.getuid() if uid is None else uid
    (root/'etc').mkdir(parents=True, exist_ok=True)
    (root/'etc/passwd').write_text(f'root:x:0:0:root:/root:/bin/sh\n{name}:x:{uid}:{uid}::/:/bin/false\n')
    gids = dict(zip(PERMISSIONS, range(2000, 2010)))
    (root/'etc/group').write_text('root:x:0:\n' + f'{name}:x:{uid}:\n' +
                                  ''.join(f'{p}:x:{g}:{name if p in perms else ""}\n' for p, g in gids.items()))


def socket_mode_kept(folder):
    """whether folder's file system keeps a Unix socket's mode, asked of the file system itself: a probe socket bound
    there and made 0640. A shared folder of the Mac's in its container (tools/mac/q2env, a --basetemp there) refuses
    a socket's chmod (EINVAL, which the services' chmod passes over) and shows every socket 0666, so a suite's
    socket-mode assert has nothing to check there"""
    probe = pathlib.Path(folder)/f'.mode{os.getpid()}'
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    try:
        s.bind(str(probe))
        try:
            os.chmod(probe, 0o640)
        except OSError:
            return False
        return os.stat(probe).st_mode & 0o777 == 0o640
    finally:
        s.close()
        if os.path.lexists(probe):
            os.unlink(probe)


class BindPause:
    """perm/q2perm.h q2perm_bind's Q2PERM_BIND_PAUSE from a suite's end. A service started with popen's keywords and
    env's variable runs under umask 0 and holds after its bind; a thread here reads the node's mode while it holds,
    then lets it go, so the suite's own wait for the socket goes on as ever. seen() is [(PATH, mode)], one per bind,
    once the first has come; seen(PATH) is PATH's mode, once its bind has come (a service that binds several)"""
    def __init__(self):
        self.ours, theirs = socket.socketpair()
        self.popen = {'umask': 0, 'pass_fds': (theirs.fileno(),)}
        self.env = {'Q2PERM_BIND_PAUSE': str(theirs.fileno())}
        self._theirs, self._seen, self._first = theirs, [], threading.Event()
        threading.Thread(target=self._answer, daemon=True).start()

    def _answer(self):
        for line in self.ours.makefile('rb'):
            p = line.decode().rstrip('\n').split(' ', 1)[1]
            self._seen.append((p, os.stat(p).st_mode & 0o777))
            self._first.set()
            self.ours.send(b'k')

    def seen(self, where=None, timeout=20):
        assert self._first.wait(timeout), 'no "bound" from the service: it does not hold at Q2PERM_BIND_PAUSE'
        if where is None:
            return list(self._seen)
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            for p, mode in list(self._seen):
                if p == str(where):
                    return mode
            time.sleep(0.02)
        raise AssertionError(f'no "bound {where}" from the service')


MODE_NOT_KEPT = ('NOT CHECKED: this file system does not keep a socket\'s mode (conformance.socket_mode_kept\'s probe '
                 'socket, made 0640, reads otherwise), so the socket\'s 0660 cannot be seen here; run with pytest\'s '
                 'default --basetemp to check it')


# Commands whose transcript is not replayed, a block each: each ends the service under test (test/os_image.py's image
# among them), so test/sysd.py runs them against stand-in commands instead. Nothing else may be held back.
NOT_REPLAYED = {'system.md': ['power off', 'reboot']}
HELD = '```conformance not-replayed'


def blocks(page, held=False):
    """the page's conformance blocks, each a list of (kind, text): kind '>', '<', '<~' or '<*'; with held, the
    not-replayed ones instead"""
    out, kept, cur = [], [], None
    for line in (DOCS/page).read_text().splitlines():
        if line.strip() in ('```conformance', HELD):
            cur, into = [], kept if line.strip() == HELD else out
        elif line.strip() == '```' and cur is not None:
            into.append(cur)
            cur = None
        elif cur is not None and line:
            if line.startswith('> '):
                cur.append(('>', line[2:]))
            elif line.startswith('<* ~ '):
                cur.append(('<*', line[5:]))
            elif line.startswith('< ~ '):
                cur.append(('<~', line[4:]))
            elif line.startswith('< '):
                cur.append(('<', line[2:]))
            else:
                raise ValueError(f'{page}: not a transcript line: {line!r}')
    assert out, f'{page} has no conformance block'
    return kept if held else out


def held_commands(block):
    """a not-replayed block's commands, its greeting left out"""
    return [t for i, (k, t) in enumerate(block) if k == '>' and not (i == 0 and re.fullmatch(r'Q2[A-Z]+/\d+', t))]


def check_held(page):
    """each not-replayed block is one command NOT_REPLAYED names for the page, and each named command has one"""
    got = [held_commands(b) for b in blocks(page, held=True)]
    want = NOT_REPLAYED.get(page, [])
    assert sorted(got) == sorted([w] for w in want), f'{page}: not-replayed blocks {got}, only {want} may be, one each'


def caps_words(page):
    """the words its transcript's caps answer names"""
    for b in blocks(page):
        for i, (k, t) in enumerate(b):
            if k == '>' and t == 'caps':
                return b[i + 1][1].split()[1:]
    raise AssertionError(f'{page} has no caps exchange')


def check_coverage(page):
    """every capability word is sent as a command by some block, so no command is served undocumented; a word with a
    dash names a command's first words (usb-dac: `usb dac`) or is itself the command's one word (Q2LIB/1's
    search-next); NOT_REPLAYED's commands count by their held block"""
    check_held(page)
    sent = [t for b in blocks(page) for k, t in b if k == '>'] + NOT_REPLAYED.get(page, [])
    missing = [w for w in caps_words(page) if not any(f'{t} '.startswith(v + ' ') for v in (w, w.replace('-', ' ')) for t in sent)]
    assert not missing, f'{page}: caps words never sent by a transcript: {missing}'


def replay(sock_path, block, timeout=8):
    """one block against the service at sock_path; an AssertionError naming the step that differs"""
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.connect(str(sock_path))
    s.settimeout(timeout)
    f = s.makefile('rw')
    ahead = []

    def nxt():
        return ahead.pop(0) if ahead else f.readline().rstrip('\n')
    try:
        for n, (kind, text) in enumerate(block, 1):
            if kind == '>':
                f.write(text + '\n')
                f.flush()
            elif kind == '<*':
                while True:
                    line = nxt()
                    if not re.fullmatch(text, line):
                        ahead.insert(0, line)
                        break
            else:
                line = nxt()
                ok = line == text if kind == '<' else re.fullmatch(text, line) is not None
                assert ok, f'step {n}: expected {"" if kind == "<" else "~ "}{text!r}, the service said {line!r}'
    finally:
        s.close()


def schemas(page='library.md'):
    """the page's schema blocks: {file: {table: [columns]}}"""
    out, cur = {}, None
    for line in (DOCS/page).read_text().splitlines():
        if line.startswith('```schema '):
            cur = out.setdefault(line.split()[1], {})
        elif line.strip() == '```':
            cur = None
        elif cur is not None and line:
            t, cols = line.split(':', 1)
            cur[t] = cols.split()
    assert out, f'{page} has no schema block'
    return out
