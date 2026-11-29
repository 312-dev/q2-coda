"""A keyboard's key tick (docs/internals.md#key-tone, docs/ui-rewrite.md#text-entry): q2ui's "tick HZ MS" down its pipe
(q2ui_gate.c ctl), sounded by the Clicker's route as a button's click (nav/input.c ringnav_keytick), and where that
route has the buzzer, keytick.c's tick of that pitch and length on it through /dev/jz_pwm in place of the MCU's click.
The ioctls are recorded in order on a fake driver, as test_findmy.py's are; the worker runs on the test's thread."""
import ctypes as C
import struct

import pytest

from test_nav_loop import Config, Player
from test_q2ui_gate import BINARY, Piped

RELEASE, REQUEST, CONFIG, LEVEL = 0x80045016, 0x8001500b, 0x80185021, 0xc004502c
FD, CH = 7, 1
BUTTON = b'{mcl-click\\button}'


class Tick:
    """q2ui's pipe (Piped) with the buzzer's driver, Key Tone on and the screen lit; nothing listens and q2player is
    not the player unless a test says so. log: the driver's calls; mcu: the MCU's clicks (stock's buzzer command, by
    ringnav_buzzer's worker or the gate's buzzeer_switch)."""

    def __init__(self, fw, clicker, there=False, listening=False):
        Config(fw, CLICKER=clicker)
        self.player = Player(fw, there=there)
        self.g = Piped(fw)
        self.fw, self.log, self.mcu = fw, [], []
        fw.var('g_keytone_flag', C.c_ubyte).value = 1
        fw.var('g_backlight_status', C.c_ubyte).value = 1
        fw.var('g_po_status', C.c_ubyte).value = listening
        fw.mock('mclGetOutputWay', lambda *_: 0)
        opened = self.g.open
        fw.mock('fw_open', lambda path, *a: FD if C.string_at(path) == b'/dev/jz_pwm' else opened(path))
        fw.mock('fw_access', lambda path, *_: 0 if C.string_at(path) == BINARY
                or (there and C.string_at(path) == b'/tmp/q2clicks') else -1)
        fw.mock('fw_ioctl', self.ioctl)
        fw.mock('fw_usleep', lambda us, *_: self.log.append(('sleep', us & 0xffffffff)) or 0)
        fw.mock('fw_close', lambda fd, *_: self.log.append(('close', fd)) or 0)
        fw.mock('buzzeer_switch', lambda on, *_: self.mcu.append('buzzeer_switch') or 0)
        fw.mock('stock_buzzer_trampoline', lambda on, *_: self.mcu.append('worker') or 0)

        def create(t, attr, fn, arg, *_):  # a buzzer's worker runs to its end on this thread
            C.CFUNCTYPE(C.c_void_p, C.c_void_p)(fn)(arg)
            return 0
        fw.mock('fw_pthread_create', create)
        self.g.poll()  # q2ui started, its pipe made
        self.log = []  # the start's own closes
    def ioctl(self, fd, req, arg, *_):
        assert fd == FD
        req &= 0xffffffff
        if req == RELEASE:
            self.log.append(('release', arg & 0xffffffff))
            return 0
        if req == REQUEST:
            self.log.append(('request', C.string_at(arg)))
            return CH
        if req == CONFIG:
            words = struct.unpack('<6I', C.string_at(arg, 24))
            assert words[:3] == (1, 0, 0) and words[4:] == (100, CH)
            self.log.append(('config', words[3]))
            return 0
        if req == LEVEL:
            self.log.append(('level', struct.unpack('<2I', C.string_at(arg, 8))))
            return 0
        raise AssertionError(hex(req))

    def send(self, lines):
        self.g.sent = lines
        self.g.poll()


def played(hz, ms):
    return [('release', CH), ('request', b'PC01'), ('config', hz), ('level', (CH, 15)), ('sleep', ms * 1000),
            ('level', (CH, 0)), ('release', CH), ('close', FD)]


@pytest.mark.parametrize('clicker', [b'1', b'0'])  # Speaker, Both
def test_a_tick_is_its_pitch_on_the_buzzer_at_a_narrow_duty_and_no_mcu_click(fw, clicker):
    t = Tick(fw, clicker)
    t.send(b'tick 2050 4\n')
    assert t.log == played(2050, 4)  # taken, pitched, 15% for 4 ms, low and given back
    assert t.mcu == [] and t.player.clicks() == []
    assert fw.var('tone_busy', C.c_int).value == 0


def test_the_last_tick_of_a_pass_is_the_one_played(fw):
    t = Tick(fw, b'1')
    t.send(b'tick 1900 4\ntick 2260 6\n')
    assert t.log == played(2260, 6)


def test_key_tone_off_is_silent(fw):
    t = Tick(fw, b'1')
    fw.var('g_keytone_flag', C.c_ubyte).value = 0
    t.send(b'tick 2050 4\n')
    assert t.log == [] and t.mcu == []


def test_speaker_is_quiet_while_headphones_listen(fw):
    t = Tick(fw, b'1', listening=True)
    t.send(b'tick 2050 4\n')
    assert t.log == [] and t.mcu == []


def test_headphones_sends_the_players_button_click_and_leaves_the_buzzer_alone(fw):
    t = Tick(fw, b'2', there=True)
    t.send(b'tick 2050 4\n')
    assert t.log == [] and t.mcu == []
    assert t.player.clicks() == [BUTTON]  # the player cannot pitch a click: a press's
    assert fw.var('clicker_kind', C.c_int).value == 0


def test_both_ticks_on_the_buzzer_and_mixes_a_button_click_whatever_listens(fw):
    t = Tick(fw, b'0', there=True, listening=True)
    t.send(b'tick 2700 6\n')
    assert t.log == played(2700, 6) and t.player.clicks() == [BUTTON] and t.mcu == []


def test_a_tick_while_the_buzzer_sounds_is_dropped(fw):
    t = Tick(fw, b'1')
    fw.var('tone_busy', C.c_int).value = 1
    t.send(b'tick 2050 4\n')
    assert t.log == [] and t.mcu == []


@pytest.mark.parametrize('line', [b'tick 799 4', b'tick 4001 4', b'tick 2050 0', b'tick 2050 21', b'tick 2050',
                                  b'tick -2050 4', b'tick x 4'])
def test_a_tick_out_of_range_is_dropped(fw, line):
    t = Tick(fw, b'1')
    t.send(line + b'\n')
    assert t.log == [] and t.mcu == []


@pytest.mark.parametrize('hz, ms', [(800, 1), (4000, 20)])
def test_the_ranges_ends_play(fw, hz, ms):
    t = Tick(fw, b'1')
    t.send(b'tick %d %d\n' % (hz, ms))
    assert t.log == played(hz, ms)

