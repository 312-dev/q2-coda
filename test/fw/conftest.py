"""The firmware's C as one host library, freshly loaded for each test (host.py).

Q2_FW_SANITIZE=1 builds it with AddressSanitizer and UBSan: run pytest with LD_PRELOAD set to
`cc -print-file-name=libasan.so` and ASAN_OPTIONS=detect_leaks=0. Q2_FW_COVERAGE=1 builds it for gcov.
Q2_FW_STRICT=1 fails a test that reached a stub tools/ doesn't declare, unmocked (host.Fw.unknown):
its 0 is a guess at what stock would answer."""
import ctypes as C
import functools
import os
import pathlib
import platform
import re
import struct
import sys
import traceback

import pytest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import host  # noqa: E402

ROOT = host.ROOT
O = {k: int(v, 0) for k, v in re.findall(r'^#define (\w+) +(0x[0-9a-f]+|\d+)\b', (ROOT/'patch/offsets.inc').read_text(), re.M)}
# navigation.c's source with navigation.h, the pieces it includes (patch/nav/) and the units split out of it
# (each includes navigation.h), for
# tests that read a #define or enum the UI's code shares
NAVIGATION_UNITS = sorted(p.stem for p in (ROOT/'patch').glob('*.c') if '#include "navigation.h"' in p.read_text())
NAVIGATION_SOURCE = ''.join([*((ROOT/'patch'/n).read_text() for n in ['navigation.h', *(f'{u}.c' for u in NAVIGATION_UNITS)]),
                             *(p.read_text() for p in sorted((ROOT/'patch/nav').glob('*.c')))])  # navigation.c's pieces


# What stock V1.36's widget_get_prop_str (0x66c99c) returns. It calls widget_get_prop and hands back value_str of
# the answer, and returns its default only when widget_get_prop fails; value_str (0x730134) is NULL for any value
# that is not a string. widget_get_prop (0x66b744) answers these keys for every widget itself, RET_OK:
# `text` as a wide string (so NULL here), the rest with the widget's own field, NULL until set. A window's
# vtable (window_base_get_prop, 0x67e5xx) answers its anim hints, theme and applet name the same way, and an
# image's (image_base_get_prop, 0x656a90) its image. A custom prop set with widget_set_prop_int is an int: NULL too.
STOCK_STR_FIELDS = (b'name', b'style', b'tr_text', b'pointer_cursor', b'self_layout', b'children_layout')
WINDOW_STR_FIELDS = (b'anim_hint', b'open_anim_hint', b'close_anim_hint', b'theme', b'applet_name')
IMAGE_STR_FIELDS = (b'image',)
WINDOW_KINDS = (b'window', b'dialog', b'popup', b'overlay', b'system_bar')


def stock_prop_str(kind, key, value, default):
    """widget_get_prop_str as stock answers it for a widget of type kind (bytes) whose prop key holds value (bytes for a
    string, an int, None when never set): the string, NULL (None here) where stock's is NULL, else default."""
    if isinstance(value, bytes) and key != b'text':
        return value
    if value is not None or key == b'text' or key in STOCK_STR_FIELDS:
        return None
    if kind in WINDOW_KINDS and key in WINDOW_STR_FIELDS or kind == b'image' and key in IMAGE_STR_FIELDS:
        return None
    return default


def stock_start_with(s, prefix, *_):
    """tk_str_start_with as stock's (0x72c488), for fw.mock: false for a NULL string or prefix, as
    widget_get_prop_str's NULL name of a widget never named is."""
    return bool(s and prefix) and C.string_at(s).startswith(C.string_at(prefix))


def ui_name(lib, name):
    """The symbol of navigation.c's `name`, wherever the split put it: `name` itself once navigation.h shares it,
    else `<unit>__<name>`, a static of navigation.c or of a unit split out of it."""
    return next(s for s in (name, *(f'{u}__{name}' for u in NAVIGATION_UNITS)) if hasattr(lib, s))


def c_enum(first):
    """navigation.h's enum that starts with `first` (NAVIGATION_SOURCE holds it), by name: each its place, as
    none sets a value."""
    source = re.sub(r'/\*.*?\*/', '', NAVIGATION_SOURCE, flags=re.S)
    body = host.tools_build.need(re.search(rf'enum \{{\s*({first}\b[^}}]*)\}}', source), f'No enum {first}')[1]
    assert '=' not in body
    return {name.strip(): k for k, name in enumerate(body.split(',')) if name.strip()}


FNV_SEED, FNV_PRIME = 2166136261, 16777619

# The C uses stock's fixed addresses as they are: zeroed pages here, mapped once per process and zeroed again
# before every test (stock_memory). A non-PIE python (Debian's and Ubuntu's own) has its code and data there,
# which the C would overwrite.
STOCK, STOCK_SIZE = 0x400000, 0x800000
libc = C.CDLL(None)
libc.mmap.restype, libc.mmap.argtypes = C.c_void_p, [C.c_void_p, C.c_size_t, C.c_int, C.c_int, C.c_int, C.c_long]
libc.mprotect.argtypes = [C.c_void_p, C.c_size_t, C.c_int]
libc.madvise.argtypes = [C.c_void_p, C.c_size_t, C.c_int]
libc.munmap.argtypes = [C.c_void_p, C.c_size_t]
if libc.mmap(STOCK, STOCK_SIZE, 3, 0x100022, -1, 0) != STOCK:  # read/write, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE
    pytest.exit('test/fw needs a position-independent python: 0x400000-0xc00000, stock\'s addresses, is taken '
                            '(a non-PIE python lives there); use one built with -pie, e.g. actions/setup-python\'s or a venv of a PIE build', returncode=4)


@pytest.fixture(autouse=True)
def stock_memory():
    """Stock's fixed addresses zeroed before each test, as a fresh load zeroes the library's own globals: a byte
    one test left there (stock's Return latch, set by a held Return) would otherwise reach whichever test the run
    puts after it in the same process. MADV_DONTNEED drops a private anonymous map's pages, which read as zero
    again, so this costs only the pages a test touched. A test's own Fw loads (a restart within it) keep what is
    there."""
    assert not libc.madvise(STOCK, STOCK_SIZE, 4)  # MADV_DONTNEED


# Strings at chosen addresses: stock's records hold 4-byte pointers a word apart and P() reads 8 here, so a test puts
# a field's string where its word is the low half and the next field's the high one, in a page mapped for it. Each
# file takes its high halves from high_halves, which hands none out twice: no two files' pages meet, in any order.
# From 0x1001: past AddressSanitizer's shadow (to 0x10007fff7fff), short of its heap (0x500000000000).
_high = 0x1001


def high_halves(n):
    """n high halves no other caller gets this session, as a range: an index past its end fails."""
    global _high
    start, _high = _high, _high + n
    assert _high <= 0x5000, 'out of high halves'
    return range(start, _high)


# Stand-in code at a stock address, in the host's own instructions: x86-64 (GitHub's CI) or arm64 (the Mac's
# container, docs/building.md#building-on-macos). Anything beyond a return is a ctypes callback the code jumps to.
X86_64 = platform.machine() == 'x86_64'
A64_RET = 0xd65f03c0
_callbacks: list[object] = []  # what stand-ins jump to, alive for the process (a test in_fork ends with its child)


def _a64(*words):
    return b''.join(struct.pack('<I', w) for w in words)


def code_at(address, code):
    """code written at address (a claimed page), the instruction cache made to see it: arm64's does not see stores."""
    C.memmove(address, code, len(code))
    if not X86_64:
        C.CDLL('libgcc_s.so.1').__clear_cache(C.c_void_p(address), C.c_void_p(address + len(code)))


def ret_code():
    """return"""
    return b'\xc3' if X86_64 else _a64(A64_RET)


def returns_code(value):
    """return value (32 bits, zero-extended, as mov eax, imm does)"""
    v = value & 0xffffffff
    if X86_64:
        return b'\xb8' + struct.pack('<I', v) + b'\xc3'
    return _a64(0x52800000 | (v & 0xffff) << 5, 0x72a00000 | (v >> 16) << 5, A64_RET)  # movz w0; movk w0, lsl 16; ret


def jump_code(target):
    """a jump to target, an absolute address, with every argument register as it was"""
    if X86_64:
        return b'\x48\xb8' + struct.pack('<Q', target) + b'\xff\xe0'  # movabs rax, target; jmp rax
    return _a64(0x58000050, 0xd61f0200) + struct.pack('<Q', target)  # ldr x16, [pc + 8]; br x16; the address


def callback_code(fn, restype=C.c_uint64, argtypes=(C.c_uint64,) * 3):
    """Code that hands its call to fn (Python): a jump to a ctypes callback, kept alive."""
    callback = C.CFUNCTYPE(restype, *argtypes)(fn)
    _callbacks.append(callback)
    return jump_code(C.cast(callback, C.c_void_p).value)


def callback_at(address, fn, restype=C.c_uint64, argtypes=(C.c_uint64,) * 3):
    """callback_code written at address (a claimed page); the code, for a caller that saves and restores."""
    code = callback_code(fn, restype, argtypes)
    code_at(address, code)
    return code


def call_returning_to(ret, target):
    """(start, code): code to write at start that calls target with the arguments it was given and returns its result,
    the call's return address being ret, so __builtin_return_address(0) in target reads ret, as from a stock site."""
    if X86_64:  # sub rsp, 8; movabs rax, target; call rax; add rsp, 8; ret: the callee's stack aligned as the ABI's
        return ret - 16, bytes.fromhex('4883ec08 48b8') + struct.pack('<Q', target) + bytes.fromhex('ffd0 4883c408 c3')
    # stp x29, x30, [sp, -16]!; ldr x16, [pc + 16]; blr x16 (at ret - 4); ldp x29, x30, [sp], 16; ret; the address
    return ret - 12, _a64(0xa9bf7bfd, 0x58000090, 0xd63f0200, 0xa8c17bfd, A64_RET) + struct.pack('<Q', target)


# Memory under 2 GB, for stock's 4-byte pointer fields. On x86-64 Linux MAP_32BIT asks the kernel for exactly that.
# arm64 Linux has no MAP_32BIT (0x40 is no flag there and is ignored), and an emulator can accept the flag and ignore
# it, handing back an address near 128 TB. low_map then maps at a chosen
# address instead, with MAP_FIXED_NOREPLACE so it never lands on a mapping already there. LOW_AT holds the candidates:
# 16 MB steps from 1.5 GB, clear of stock's fixed range (STOCK) and of the fixed low pages other files map (0x10000000,
# 0x30000000, 0x3e000000, 0x5c000000-0x5e000000), and below AddressSanitizer's shadow (from 0x7fff8000).
MAP_32BIT, MAP_FIXED_NOREPLACE, MAP_PRIVATE_ANONYMOUS = 0x40, 0x100000, 0x22
LOW_AT = range(0x60000000, 0x7f000000, 0x1000000)


def low_map(size, prot=3):
    """size bytes of private anonymous memory that ends at or below 2 GB, with protection prot."""
    failed = C.c_void_p(-1).value
    if platform.machine() == 'x86_64':
        p = libc.mmap(0, size, prot, MAP_PRIVATE_ANONYMOUS | MAP_32BIT, -1, 0)
        if p and p != failed and p + size <= 1 << 31:
            return p
        if p and p != failed:  # the flag ignored: the map is somewhere above
            libc.munmap(p, size)
    for at in LOW_AT:
        if at + size <= 1 << 31 and libc.mmap(at, size, prot, MAP_PRIVATE_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) == at:
            return at
    raise AssertionError(f'no free {size:#x} bytes under 2 GB')


@pytest.fixture(scope='session')
def library(tmp_path_factory):
    if os.environ.get('Q2_FW_LIBRARY'):  # one already built: test/cmut/run.py links each mutant's
        return pathlib.Path(os.environ['Q2_FW_LIBRARY'])
    return host.build(tmp_path_factory.mktemp('fw'), cc_extra())


def cc_extra():
    """cc's flags for this run: Q2_FW_SANITIZE's sanitizers, Q2_FW_COVERAGE's coverage."""
    extra = []
    if os.environ.get('Q2_FW_SANITIZE'):
        extra += ['-fsanitize=address,undefined', '-fno-sanitize-recover=undefined', '-fno-sanitize=alignment']
    if os.environ.get('Q2_FW_COVERAGE'):
        extra += ['--coverage']
    return extra


@pytest.fixture(scope='session')
def dev_library(tmp_path_factory):
    """The library as a --dev build compiles it (Q2POD_DEV 1): its dev-only code, the USB Debugging rows, the ADB
    prompt and Save Diagnostics. Built only for a test that asks for it."""
    return host.build(tmp_path_factory.mktemp('fw_dev'), cc_extra(), dev=1)


@pytest.fixture
def fw_dev(dev_library, tmp_path):
    loaded = host.Fw(dev_library, tmp_path)
    label = C.create_string_buffer(0x400)  # as fw's
    loaded.mock('hscroll_label_create', lambda *_: C.addressof(label))
    # playback.c's queue writer (store_post) runs to its end at the post, so a save's files are there when the
    # save returns; any other thread is started and never runs, the stub's own answer. A test that holds the
    # writer back mocks fw_pthread_create itself.
    writer = C.cast(loaded.lib.playback__w_thread, C.c_void_p).value
    def create(t, attr, fn, arg, *_):
        if fn == writer:
            C.CFUNCTYPE(C.c_void_p, C.c_void_p)(fn)(arg)
        return 0
    loaded.mock('fw_pthread_create', create)
    yield loaded
    loaded.close()


@pytest.fixture(scope='session')
def signing_pem(library):
    """The private half of the release key the library was built with (host.signing_key), as PEM text."""
    return (library.parent/host.SIGNING_KEY).read_text()


@pytest.fixture
def fw(library, tmp_path):
    loaded = host.Fw(library, tmp_path)
    # page_list sizes its rows by its title label's fields (I(t, W_H)): a zeroed widget to read
    label = C.create_string_buffer(0x400)
    loaded.mock('hscroll_label_create', lambda *_: C.addressof(label))
    # playback.c's queue writer (store_post) runs to its end at the post, so a save's files are there when the
    # save returns; any other thread is started and never runs, the stub's own answer. A test that holds the
    # writer back mocks fw_pthread_create itself.
    writer = C.cast(loaded.lib.playback__w_thread, C.c_void_p).value
    def create(t, attr, fn, arg, *_):
        if fn == writer:
            C.CFUNCTYPE(C.c_void_p, C.c_void_p)(fn)(arg)
        return 0
    loaded.mock('fw_pthread_create', create)
    yield loaded
    unknown = loaded.unknown()
    loaded.close()
    if unknown and os.environ.get('Q2_FW_STRICT'):
        pytest.fail(f'unmocked stubs with no known return type: {", ".join(unknown)}')


def text(value):
    """A C string the firmware may write into: mutable, NUL-terminated, kept alive by the caller."""
    return C.create_string_buffer(value if isinstance(value, bytes) else value.encode())


# The letter strip's return key's marks (peq.h STRIP_*), which an edit's _strip_return picks (search_strip.c ss_ret_kind)
STRIP_AUTO, STRIP_GO, STRIP_SEARCH, STRIP_SAVE = range(4)


def strip_return(fw, edit):
    """The return mark a caller gave its edit (widget_set_prop_int's calls, mocked or not), None if none."""
    got = [a[2] for _, a in fw.calls('widget_set_prop_int') if a[0] == edit and a[1] and C.string_at(a[1]) == b'_strip_return']
    return got[-1] if got else None


# Fakes more than one test file uses.
def block(fw, data=b'', size=None):
    """A heap block of data and a NUL, or of size bytes exactly, so ASan sees a byte past it."""
    p = fw.fn('calloc', C.c_void_p, C.c_size_t, C.c_size_t)(1, len(data) + 1 if size is None else size or 1)
    C.memmove(p, data, len(data))
    return p

def page_block(fw):
    """A page's window as page_open makes it: the whole 375x320 screen (docs/oled-design.md#full-bleed), its
    other fields zero."""
    p = block(fw, size=4096)
    for field, value in (('W_W', 375), ('W_H', 320)):
        C.c_int.from_address(p + O[field]).value = value
    return p

def claim(address):
    """A page at one of stock's fixed addresses, mapped if free, made writable and executable (a test's
    stand-in code goes there) if conftest's own map holds it."""
    page = address & ~0xfff
    if libc.mmap(page, 0x2000, 7, 0x100022, -1, 0) != page:  # MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE
        assert not libc.mprotect(page, 0x2000, 7)

def ask_cover(fw):
    """A card app's song asks for its cover, as get_onlineid3info does (build.py COVERINFO_CALL, tidal.c
    app_coverinfo): stock's player_set_coverinfo sets g_playcover_type to 0 for its cover thread, here before the
    call, as its stand-in at tidal.c's own define only returns. The stand-in is code at stock's address: call it in_fork."""
    at = int(re.findall(r'#define player_set_coverinfo \(\(.*\)(0x[0-9a-f]+)u\)', (ROOT/'patch/tidal.c').read_text())[0], 16)
    claim(at)
    code_at(at, ret_code())
    fw.mock('tk_str_start_with', lambda s, p, *_: C.string_at(s).startswith(C.string_at(p)))
    rec, id_ = C.create_string_buffer(0x60), C.create_string_buffer(b'app:1:0')  # a card app's record
    C.c_void_p.from_address(C.addressof(rec) + O['REC_TIDAL_ID']).value = C.addressof(id_)
    fw.var('g_playcover_type', C.c_ubyte).value = 0
    fw.fn('app_coverinfo', C.c_int, C.c_char_p, C.c_char_p, C.c_int, C.c_void_p)(b'https://srv/cover.jpg', b'Song', 4,
                                                                                  C.addressof(rec))

class Externpic:
    """/tmp/externpic.jpg as stock's cover thread writes it, seen through __xstat (o32: st_size word 12, st_mtime
    word 16, its nanoseconds 17): write() is the next download, 125 ms on, of size bytes, so most share their second
    with the last; grow() is the same write read again with more of it there, in the same tick. Nothing else is
    there."""
    def __init__(self, fw):
        self.n, self.size = 0, 0
        fw.mock('fw___xstat', self.stat)

    def write(self, size=20000):
        self.n, self.size = self.n + 1, size

    def grow(self, size):
        self.size = size

    def stat(self, version, path, info, *_):
        if not C.string_at(path).endswith(b'/tmp/externpic.jpg'):
            return -1
        words = (C.c_uint * 36).from_address(info)
        words[12], words[16], words[17] = self.size, 1800000000 + self.n // 8, self.n % 8 * 125000000
        return 0

def in_fork(test):
    """The test in a child: what it writes at stock's code addresses stays in the child. The child
    closes its firmware (dlclose) before it leaves: gcov writes a library's counts then, and _exit alone would
    lose the child's, so a forked test counted nothing towards the C's coverage."""
    @functools.wraps(test)
    def run(*args, **kwargs):
        read, write = os.pipe()
        child = os.fork()
        if not child:
            failure = b''
            try:
                test(*args, **kwargs)
            except BaseException:
                failure = traceback.format_exc().encode()
            for fixture in (*args, *kwargs.values()):
                if isinstance(fixture, host.Fw):
                    fixture.close()
            os.write(write, failure)
            os._exit(1 if failure else 0)
        os.close(write)
        failure = b''
        while chunk := os.read(read, 65536):
            failure += chunk
        os.close(read)
        status = os.waitpid(child, 0)[1]
        if status:
            pytest.fail(f'child status {status:#x}\n' + failure.decode())
    return run

def fnv1a(data, h=FNV_SEED):
    for byte in data:
        h = (h ^ byte) * FNV_PRIME & 0xffffffff
    return h

class Mcl:
    """Stock's player globals, at their fixed addresses: an int each, by name."""
    def __getattr__(self, name):
        return C.c_int.from_address(O['MCL_' + name.upper()]).value

    def __setattr__(self, name, value):
        C.c_int.from_address(O['MCL_' + name.upper()]).value = value

@pytest.fixture
def mcl():
    """Stock's player globals, zeroed for the test and put back after: conftest's map outlives a load."""
    start, size = O['MCL_POOL'], O['MCL_FD'] + 4 - O['MCL_POOL']
    claim(start)
    saved = C.string_at(start, size)
    C.memset(start, 0, size)
    yield Mcl()
    C.memmove(start, saved, size)


class Deques:
    """Stock's libcstl deques as lists; a handle is a number, as nothing here dereferences one. A context slot
    is 4 bytes on the host and P() reads 8, so its neighbour lands in a handle's high half: masked off."""
    def __init__(self, fw):
        self.lists = {}
        fw.mock('fw__create_deque', lambda *_: self.new())
        fw.mock('fw_deque_size', lambda q, *_: len(self[q]))
        fw.mock('fw_deque_at', lambda q, i, *_: self[q][i])
        fw.mock('fw__deque_push_back', lambda q, v, *_: self[q].append(v))
        fw.mock('fw_deque_clear', lambda q, *_: self[q].clear())
        fw.mock('fw_deque_assign', lambda q, other, *_: self.assign(q, other))
        fw.mock('fw_deque_init_copy', lambda q, other, *_: self.assign(q, other))
        fw.mock('fw_deque_destroy', lambda q, *_: self.lists.pop(q & 0xffffffff) and 0)

    def new(self, rows=()):
        handle = len(self.lists) + 0x1000 + sum(self.lists) % 7
        while handle in self.lists:
            handle += 1
        self.lists[handle] = list(rows)
        return handle

    def assign(self, q, other):
        self[q][:] = self[other]

    def __getitem__(self, q):
        return self.lists[q & 0xffffffff]


class Rows(Deques):
    """Deques whose stSongInfo rows are held as libcstl holds them: a push or an assign copies the row
    into the deque (stock's copy, 0x5c65ac; here its strings are shared), deque_at points at that copy,
    and a clear or a destroy frees it. live() counts the rows held, peak the most at once. A deque from
    new() holds values, as in Deques: the shuffle pool's, or rows the test owns."""
    def __init__(self, fw):
        super().__init__(fw)
        self.held, self.copies, self.peak = set(), {}, 0
        fw.mock('fw__create_deque', lambda name, *_: self.rows() if C.string_at(name) == b'stSongInfo' else self.new())
        fw.mock('fw__deque_push_back', lambda q, v, *_: self.push(q, v))
        fw.mock('fw_deque_clear', lambda q, *_: self.free(q))
        fw.mock('fw_deque_destroy', lambda q, *_: self.free(q) or self.lists.pop(q & 0xffffffff) and 0)

    def rows(self, records=()):
        handle = self.new()
        self.held.add(handle)
        for r in records:
            self.push(handle, r)
        return handle

    def push(self, q, v):
        if (q & 0xffffffff) in self.held:
            copy = C.create_string_buffer(C.string_at(v, O['REC_SIZE']), O['REC_SIZE'])
            v = C.addressof(copy)
            self.copies[v] = copy
            self.peak = max(self.peak, self.live())
        self[q].append(v)

    def free(self, q):
        if (q & 0xffffffff) in self.held:
            for v in self[q]:
                del self.copies[v]
        self[q].clear()

    def assign(self, q, other):
        rows = list(self[other])
        self.free(q)
        for v in rows:
            self.push(q, v)

    def live(self):
        return len(self.copies)


def threads_now(fw):
    """pthread_create runs the thread's function to its end at once, on the caller's thread, and says it started
    (a thread id of 1): what a shell run off the UI thread (bt_ui.c bt_shell) leaves behind is there at the call's
    return. The runs, (function, argument), are listed."""
    runs = []
    def create(t, attr, fn, arg, *_):
        runs.append((fn, arg))
        C.c_ulong.from_address(t).value = 1
        C.CFUNCTYPE(C.c_void_p, C.c_void_p)(fn)(arg)
        return 0
    fw.mock('fw_pthread_create', create)
    return runs


class Files:
    """The card's and flash's files as a dict: fopen and all, so blob_io and the snapshot's reader run whole; "a" appends.
    card: /proc/mounts lists the card, as card_mounted reads it, which card_store.c's files need.
    A file made by open() and close() lands here too, empty, through fd_open and fd_close, from a harness that mocks
    those itself (test_q2ui_gate.py's Gate: fw.files is this), with each such file's flags and mode in modes."""
    def __init__(self, fw, files=None, card=False):
        self.files = files if files is not None else {}
        if card:
            self.files.setdefault('/proc/mounts', b'/dev/mmcblk0p1 /mnt/mmc vfat rw 0 0\n')
        self.open = {}
        self.fds: dict[int, str] = {}
        self.modes: dict[str, tuple[int, int]] = {}  # path: the flags and mode of its last open()
        self.fail_rename = False
        fw.files = self
        fw.mock('fw_fopen', self.fopen)
        fw.mock('fw_fread', self.fread)
        fw.mock('fw_fseek', self.fseek)
        fw.mock('fw_ftell', lambda f, *_: self.open[f][1])
        fw.mock('fw_fwrite', self.fwrite)
        fw.mock('fw_fclose', self.fclose)
        fw.mock('fw_rename', self.rename)
        fw.mock('fw_unlink', lambda path, *_: self.files.pop(C.string_at(path).decode(), None) and 0)

    def fopen(self, path, mode, *_):
        path, mode = C.string_at(path).decode(), C.string_at(mode).decode()
        if 'r' in mode and path not in self.files:
            return 0
        handle = 0x2000 + len(self.open)
        while handle in self.open:  # one closed since leaves this count on a file still open
            handle += 1
        self.open[handle] = [path, 0, b'' if 'w' in mode else self.files.get(path, b'') if 'a' in mode else None]
        return handle

    def fread(self, out, size, count, f, *_):
        state = self.open[f]
        data = self.files[state[0]]
        have = max(0, min(count, (len(data) - state[1]) // size))
        C.memmove(out, data[state[1]:state[1] + have * size], have * size)
        state[1] += have * size
        return have

    def fseek(self, f, offset, whence, *_):
        state = self.open[f]
        offset = C.c_int(offset).value
        target = offset + {0: 0, 1: state[1], 2: len(self.files[state[0]])}[whence]
        if target < 0:
            return -1
        state[1] = target
        return 0

    def fwrite(self, data, size, count, f, *_):
        self.open[f][2] += C.string_at(data, size * count)
        return count

    def fclose(self, f, *_):
        path, _, written = self.open.pop(f)
        if written is not None:
            self.files[path] = written
        return 0

    def rename(self, old, new, *_):
        if self.fail_rename:
            return -1
        self.files[C.string_at(new).decode()] = self.files.pop(C.string_at(old).decode())
        return 0

    def fd_open(self, path, flags, mode):
        fd = 0x100 + len(self.fds)
        while fd in self.fds:
            fd += 1
        self.fds[fd], self.modes[path] = path, (flags, mode)
        return fd

    def fd_close(self, fd):
        self.files[self.fds.pop(fd)] = b''
        return 0

def favdir_card(fw, files, app='jf', folder='Jellyfin'):
    """A card app .<app> whose q2app names favdir=<folder> (addon.c addon_fav_path): its q2app in files (a Files
    dict, by str path) and the card's root listing it, as opendir and readdir (host.py's struct dirent: d_name at
    11) give it; tk_str_start_with as libc's."""
    files[f'/mnt/mmc/.{app}/q2app'] = f'name=Jellyfin\nfavdir={folder}\n'.encode()
    names, keep = [], []

    def opendir(path, *_):
        names[:] = [f'.{app}'.encode(), folder.encode()] if C.string_at(path) == b'/mnt/mmc' else []
        return 0x77 if names else 0

    def readdir(d, *_):
        if not names:
            return 0
        name = names.pop(0)
        ent = C.create_string_buffer(268)
        C.memmove(C.addressof(ent) + 11, name, len(name))
        keep.append(ent)
        return C.addressof(ent)
    fw.mock('fw_opendir', opendir)
    fw.mock('fw_readdir', readdir)
    fw.mock('tk_str_start_with', lambda s, p, *_: C.string_at(s).startswith(C.string_at(p)))


class Game(C.Structure):
    """addon.c's gm: the running card game."""
    _fields_ = [*((k, C.c_int) for k in 'pid sock eat audio'.split()), *((k, C.c_uint) for k in 'seen held term'.split()),
                ('path', C.c_char * 48)]


def pytest_configure(config):
    config.addinivalue_line('markers', 'library(songs, album, size): the fake server\'s library for a seam test '
                                       '(test_seam_subsonic.py)')
