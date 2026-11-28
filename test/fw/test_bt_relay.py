"""bt_relay.c (docs/bt-relay.md#the-relay-as-a-feature): while the relay is on ([Q2POD] BTRELAY=1), the saved device
stock pages at boot and Bluetooth on (BTLINKMAC: config.ini and demo's copy at 0xa4c0d8) stays the one it was when
the relay came on. Stock rewrites it at every connection, the relay's computer included (measured on a Q2 nine
times in one run), so each change is written back to both copies."""
import ctypes as C

from conftest import threads_now

BUDS, LAPTOP = '04:00:6E:D3:96:6D', 'AA:BB:CC:00:11:22'
BTLINKMAC = 0xa4c0d8


class Rig:
    def __init__(self, fw, relay='0', saved=BUDS):
        self.fw, self.now, self.config, self.writes, self.lines = fw, 1000, {('Q2POD', 'BTRELAY'): relay}, [], []
        fw.mock('time_now_ms', lambda *_: self.now)
        fw.mock('toolsReadConfig', self.read)
        fw.mock('toolsWriteConfig', self.write)
        fw.mock('fw_write', self.log)
        self.saved(saved)
        self.poll = fw.fn('bt_relay_poll', None)
        self.set = fw.fn('bt_relay_set', None, C.c_int)

    def log(self, fd, data, n, *_):  # demo's stderr: unified log lines, (level, message)
        if fd == 2:
            words = C.string_at(data, n).decode().rstrip('\n').split(' ', 4)
            self.lines.append((words[2], words[4]))
        return n

    def read(self, path, section, key, out, default, *_):
        v = self.config.get((C.string_at(section).decode(), C.string_at(key).decode()))
        v = (v if v is not None else C.string_at(default).decode()).encode()
        C.memmove(out, v + b'\0', len(v) + 1)
        return 0

    def write(self, path, section, key, value, *_):
        s, k, v = (C.string_at(x).decode() for x in (section, key, value))
        self.config[(s, k)] = v
        self.writes.append((C.string_at(path).decode(), s, k, v))
        return 0

    def saved(self, mac=None):
        if mac is not None:
            C.memset(BTLINKMAC, 0, 32)
            C.memmove(BTLINKMAC, mac.encode(), len(mac))
        return C.string_at(BTLINKMAC).decode()

    def tick(self, ms=600):
        self.now += ms
        self.poll()


def test_off_nothing_is_kept(fw):
    r = Rig(fw)
    r.tick()
    r.saved(LAPTOP)
    r.tick()
    assert r.saved() == LAPTOP and r.writes == []


def test_on_a_change_is_written_back_to_both_copies(fw):
    r = Rig(fw, relay='1')
    r.tick()
    r.saved(LAPTOP)  # stock, at the relay's connection
    r.tick()
    assert r.saved() == BUDS
    assert r.writes == [('/mnt/data/config.ini', 'SYSSET', 'BTLINKMAC', BUDS)]
    assert any(level == 'W' and BUDS in msg and LAPTOP in msg for level, msg in r.lines)
    r.tick()
    assert len(r.writes) == 1  # nothing more while it stays


def test_turned_on_keeps_what_was_saved_then(fw):
    r = Rig(fw)
    r.tick()
    r.set(1)
    assert r.config[('Q2POD', 'BTRELAY')] == '1'
    r.saved(LAPTOP)
    r.tick()
    assert r.saved() == BUDS


def test_turned_off_lets_stock_save_again(fw):
    r = Rig(fw, relay='1')
    r.tick()
    r.set(0)
    assert r.config[('Q2POD', 'BTRELAY')] == '0'
    r.saved(LAPTOP)
    r.tick()
    assert r.saved() == LAPTOP and [w for w in r.writes if w[1] == 'SYSSET'] == []


def test_an_empty_saved_device_is_kept_empty(fw):
    """A Q2 that never saved a device: the relay's computer must not become the first one."""
    r = Rig(fw, relay='1', saved='')
    r.tick()
    r.saved(LAPTOP)
    r.tick()
    assert r.saved() == '' and r.writes == [('/mnt/data/config.ini', 'SYSSET', 'BTLINKMAC', '')]


def test_the_setting_is_read_once_not_every_poll(fw):
    r = Rig(fw, relay='1')
    reads = []
    inner = r.read
    fw.mock('toolsReadConfig', lambda *a: reads.append(1) or inner(*a))
    for _ in range(5):
        r.tick()
    assert len(reads) <= 1


def test_polled_no_more_than_every_half_second(fw):
    r = Rig(fw, relay='1')
    r.tick()
    r.saved(LAPTOP)
    r.tick(100)
    assert r.saved() == LAPTOP
    r.tick(500)
    assert r.saved() == BUDS


def test_the_row_switches_the_setting_and_starts_the_main_bluealsa_again(fw):
    """The Bluetooth page's Relay to Computer row (bt_relay_row): the setting flipped, and the main bluealsa (not
    Guest Play's -B sink) ended and started again through bluealsa2, so the launcher picks its role afresh (patch/
    bt_launch.sh: with BTRELAY=1 Vamp's daemon in the source role alone). Vamp's runs under a bt-watch, which starts
    it again after any end but SIGKILL's, so that one is killed with -9; stock's with TERM, as Guest Play does."""
    r = Rig(fw)
    commands = []
    fw.mock('fw_system', lambda cmd, *_: commands.append(C.string_at(cmd).decode()) or 0)
    threads_now(fw)
    toggle = fw.fn('bt_relay_toggle', None)
    toggle()
    assert r.config[('Q2POD', 'BTRELAY')] == '1' and len(commands) == 1
    cmd = commands[0]
    assert 'pidof bluetoothd >/dev/null || exit 0' in cmd and "*' -B '*) continue" in cmd
    assert 'bt-watch' in cmd and 'kill -9 $p' in cmd and 'kill $p' in cmd and '/usr/bin/bluealsa2' in cmd
    toggle()
    assert r.config[('Q2POD', 'BTRELAY')] == '0' and len(commands) == 2
