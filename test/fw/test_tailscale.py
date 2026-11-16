"""Tailscale, patch/tailscale.c (docs/tailscale.md): tailscaled started from the card only while the switch is on
and the card is the Q2's, its LocalAPI status read without waiting, the state file card apps read their proxy from,
Sign In's QR code on the card apps' QR page, Sign Out, and USB storage taking the card. tailscaled is a fake: a
LocalAPI over the stubbed socket calls that answers each request from a dict. /tmp and /mnt/data are a dict
(conftest.Files); AWTK is test_nav_library_pages' fake."""
import ctypes as C
import json
import os

from conftest import O, Files, mcl  # noqa: F401
from test_nav_library_pages import KEY_RETURN, Config, Ui, call, ui  # noqa: F401
from test_nav_hold import recs  # noqa: F401

BIN, PID, STATE, QR = '/mnt/mmc/.tailscale/tailscaled', '/tmp/tailscaled.pid', '/tmp/q2-tailscale.state', '/tmp/q2-tailscale.qr'
URL = 'https://login.tailscale.com/a/1a2b3c4d5e6f'


class Daemon:
    """tailscaled's LocalAPI on fd 7: each request's reply whole on the first recv, then EOF. pending: a reply not
    sent yet (recv says EAGAIN) until release()."""
    def __init__(self, fw):
        self.fw, self.requests, self.backend, self.url, self.dns, self.listening = fw, [], 'NeedsLogin', '', '', True
        self.hold, self.out, self.code = False, b'', 200
        self.errno = C.c_int(0)
        fw.mock('fw_socket', lambda *_: 7)
        fw.mock('fw_fcntl', lambda *_: 0)
        fw.mock('fw_connect', lambda *_: 0 if self.listening else -1)
        fw.mock('fw_send', self.send)
        fw.mock('fw_recv', self.recv)
        fw.mock('fw_close', lambda *_: 0)
        fw.mock('fw___errno_location', lambda *_: C.addressof(self.errno))

    def send(self, fd, buf, n, flags, *_):
        raw = C.string_at(buf, n).decode()
        head, body = raw.split('\r\n\r\n', 1)
        assert 'Host: local-tailscaled.sock' in head and raw.startswith(('GET ', 'POST '))
        self.requests.append((head.split(' ')[0] + ' ' + head.split(' ')[1], body))
        status = {'BackendState': self.backend, 'AuthURL': self.url,
                  'Self': {'HostName': 'shanling-q2', 'DNSName': self.dns}, 'Peer': None}
        reply = json.dumps(status, indent='\t') if 'status' in head else ''
        self.out = f'HTTP/1.0 {self.code} OK\r\nContent-Type: application/json\r\n\r\n{reply}'.encode()
        return n

    def recv(self, fd, buf, n, flags, *_):
        if self.hold:
            self.errno.value = 11  # EAGAIN
            return -1
        piece, self.out = self.out[:n], self.out[n:]
        C.memmove(buf, piece, len(piece))
        return len(piece)

    def paths(self):
        return [r[0] for r in self.requests]


class Q2:
    def __init__(self, fw, ui, on=1, card=True):
        self.fw, self.ui, self.ms = fw, ui, 1_000_000
        self.files = Files(fw).files
        if card:
            self.files[BIN] = b'\x7fELF'
        self.config = Config(fw, TAILSCALE=str(on).encode())
        self.system, self.usb = [], False
        self.daemon = Daemon(fw)
        fw.mock('time_now_ms', lambda *_: self.ms & 0xffffffff)
        fw.mock('fw_system', self.run)
        fw.mock('fw_access', lambda p, *_: 0 if C.string_at(p).decode() in self.files else -1)
        fw.mock('navigator_window_is_exist', lambda name, *_: self.usb and C.string_at(name) == b'usbmode_page')
        fw.mock('window_close', lambda w, *_: ui.destroy(w))
        self.poll = fw.fn('tailscale_poll', None)

    def run(self, cmd, *_):
        cmd = C.string_at(cmd).decode()
        self.system.append(cmd)
        if BIN in cmd:  # the shell writes the pid and the daemon makes /proc/<pid>
            self.files[PID], self.files['/proc/4321'] = b'4321\n', b''
        if cmd == 'kill 4321':
            self.files.pop('/proc/4321', None)
        return 0

    def tick(self, ms=300, n=1):
        for _ in range(n):
            self.ms += ms
            self.poll()

    def state(self):
        return dict(line.split('=', 1) for line in self.files[STATE].decode().splitlines())

    def starts(self):
        return [c for c in self.system if BIN in c]


def test_off_starts_nothing_and_writes_nothing(fw, ui):
    q2 = Q2(fw, ui, on=0)
    q2.tick(n=3)
    assert q2.system == [] and STATE not in q2.files and q2.daemon.requests == []


def test_on_starts_tailscaled_from_the_card_in_userspace_mode_with_its_state_in_data(fw, ui):
    q2 = Q2(fw, ui)
    q2.tick()
    cmd, = q2.starts()
    assert cmd.startswith('( GOMEMLIMIT=40MiB /mnt/mmc/.tailscale/tailscaled --tun=userspace-networking')
    assert '--statedir=/mnt/data/tailscale ' in cmd and '--socket=/tmp/tailscaled.sock' in cmd
    assert '--socks5-server=127.0.0.1:1055' in cmd and '--outbound-http-proxy-listen=127.0.0.1:1056' in cmd
    assert '>/dev/null 2>&1' in cmd  # it logs the sign-in URL
    assert q2.state() == {'state': 'starting', 'name': ''}
    q2.tick(n=3)
    assert len(q2.starts()) == 1  # running: not started again


def test_a_card_without_it_says_so_and_starts_nothing(fw, ui):
    q2 = Q2(fw, ui, card=False)
    q2.tick(n=2)
    assert q2.system == [] and q2.state()['state'] == 'missing'


def test_status_is_read_without_waiting_and_running_gives_card_apps_the_proxy(fw, ui):
    q2 = Q2(fw, ui)
    q2.daemon.backend, q2.daemon.dns = 'Running', 'shanling-q2-1.tail5d173a.ts.net.'
    q2.daemon.hold = True
    q2.tick(n=2)  # started, then asked
    assert q2.daemon.paths() == ['GET /localapi/v0/status?peers=false']
    q2.tick()
    assert q2.state()['state'] == 'starting'  # no reply yet: nothing waited for
    q2.daemon.hold = False
    q2.tick()
    assert q2.state() == {'state': 'running', 'name': 'shanling-q2-1', 'proxy': 'socks5://127.0.0.1:1055',
                          'httpproxy': 'http://127.0.0.1:1056'}
    q2.tick(n=5)
    assert len(q2.daemon.requests) == 1  # every 10 s with nothing showing it
    q2.tick(10_000)
    q2.tick()
    assert len(q2.daemon.requests) == 2


def test_a_request_past_its_deadline_is_dropped_and_asked_again(fw, ui):
    q2 = Q2(fw, ui)
    q2.daemon.hold = True
    q2.tick(n=2)
    q2.tick(5_100)
    assert len(fw.calls('fw_close')) == 1 and q2.state()['state'] == 'starting'
    q2.daemon.hold = False
    q2.tick(10_000)
    q2.tick(n=2)
    assert len(q2.daemon.requests) == 2 and q2.state()['state'] == 'needs-login'


def test_a_daemon_not_listening_yet_is_asked_again_later(fw, ui):
    q2 = Q2(fw, ui)
    q2.daemon.listening = False
    q2.tick(n=3)
    assert q2.daemon.requests == [] and len(fw.calls('fw_close')) == 1  # the socket that did not connect
    q2.daemon.listening = True
    q2.tick(10_000)
    q2.tick()
    assert q2.state()['state'] == 'needs-login'


def test_a_dead_daemon_is_started_again_after_30_s(fw, ui):
    q2 = Q2(fw, ui)
    q2.tick()
    del q2.files['/proc/4321']
    q2.tick(10_000)
    assert len(q2.starts()) == 1
    q2.tick(21_000)
    assert len(q2.starts()) == 2


def page_rows(ui, page):
    return ui.captions(page)


def test_page_switch_signs_in_with_a_qr_code_then_toasts_once_connected(fw, ui):
    q2 = Q2(fw, ui, on=0)
    call(fw, 'tailscale_open')
    page = ui.top()
    assert ui.name[page] == 'tailscale_page'
    assert page_rows(ui, page)[0] == 'Tailscale' and 'Off' in page_rows(ui, page)
    assert "Reach your tailnet's servers from card apps" in ui.shown(page)
    ui.click(page, 0)
    assert [a[:1] for _, a in fw.calls('write_int_config')][-1] == (1,) and len(q2.starts()) == 1
    q2.tick(n=2)
    ui.fire('ts_page_show')
    assert 'Needs sign-in' in page_rows(ui, page) and page_rows(ui, page)[-1] == 'Sign In'
    ui.click(page, 3)
    q2.tick(1000, n=3)  # start, login-interactive, then the status
    assert q2.daemon.paths()[1:3] == ['POST /localapi/v0/start', 'POST /localapi/v0/login-interactive']
    prefs = json.loads(q2.daemon.requests[1][1])['UpdatePrefs']
    assert prefs['WantRunning'] is True and prefs['CorpDNS'] is False and prefs['Hostname'] == 'shanling-q2'
    assert ui.top() == page  # no URL yet: nothing to show
    q2.daemon.url = URL
    q2.tick(1000, n=3)  # each request is sent on one pass and read on the next
    qr = ui.top()
    assert ui.name[qr] == 'qrcode_page' and 'Tailscale' in ui.shown(qr)
    raw = dict(line.split('=', 1) for line in q2.files[QR].decode().splitlines())
    assert raw['addr'] == 'login.tailscale.com/a/1a2b3c4d5e6f' and int(raw['qrsize']) in range(21, 46)
    size = int(raw['qrsize'])
    assert len(raw['qr']) == size * ((size + 3) // 4)
    assert 'login.tailscale.com/a/1a2b3c4d5e6f' in ui.shown(qr)
    ui.fire('ts_page_show')
    assert 'Waiting for sign-in' in page_rows(ui, page)
    q2.daemon.backend, q2.daemon.url, q2.daemon.dns = 'Running', '', 'shanling-q2.tail5d173a.ts.net.'
    q2.tick(1000, n=2)
    assert qr not in ui.windows and QR not in q2.files
    ui.fire('ts_toast')
    assert ui.toasts == ['Connected to Tailscale']
    ui.fire('ts_page_show')
    assert 'Connected as shanling-q2' in page_rows(ui, page) and page_rows(ui, page)[-1] == 'Sign Out'


def test_qr_code_matches_the_url(fw, ui):
    """The hex rows are the code upright, leftmost module the high bit: its finder patterns and timing row."""
    q2 = Q2(fw, ui)
    q2.daemon.url = URL
    q2.tick(n=3)  # started, asked, read
    raw = dict(line.split('=', 1) for line in q2.files[QR].decode().splitlines())
    size, digits = int(raw['qrsize']), (int(raw['qrsize']) + 3) // 4
    bits = [[int(raw['qr'][y * digits + x // 4], 16) >> (3 - x % 4) & 1 for x in range(size)] for y in range(size)]
    # finder patterns at three corners, the timing row between them
    for oy, ox in ((0, 0), (0, size - 7), (size - 7, 0)):
        assert [bits[oy][ox + i] for i in range(7)] == [1] * 7 and [bits[oy + 3][ox + i] for i in range(7)] == [1, 0, 1, 1, 1, 0, 1]
    assert [bits[6][x] for x in range(8, size - 8)] == [(x + 1) % 2 for x in range(8, size - 8)]
    if os.environ.get('Q2_TS_QR_OUT'):  # for a decoder outside the suite (docs/tailscale.md#tests)
        with open(os.environ['Q2_TS_QR_OUT'], 'wb') as f:
            f.write(q2.files[QR])


def test_sign_out_asks_first_and_return_is_cancel(fw, ui):
    q2 = Q2(fw, ui)
    q2.daemon.backend, q2.daemon.dns = 'Running', 'shanling-q2.tail5d173a.ts.net.'
    call(fw, 'tailscale_open')
    page = ui.top()
    q2.tick(1000, n=3)
    ui.fire('ts_page_show')
    ui.click(page, 3)
    ui.fire('ts_page_show')
    assert ui.captions(page) == ['Cancel', 'Sign Out'] and 'Sign out of Tailscale?' in ui.shown(page)
    ui.key(page, KEY_RETURN)
    ui.fire('ts_page_show')
    assert page in ui.windows and ui.captions(page)[-1] == 'Sign Out'
    ui.click(page, 3)
    ui.fire('ts_page_show')
    ui.click(page, 1)
    q2.tick(1000, n=2)
    assert 'POST /localapi/v0/logout' in q2.daemon.paths()


def test_switch_off_stops_it_and_card_apps_lose_the_proxy(fw, ui):
    q2 = Q2(fw, ui)
    q2.daemon.backend = 'Running'
    q2.tick(n=3)
    assert 'proxy' in q2.state()
    call(fw, 'tailscale_open')
    page = ui.top()
    ui.click(page, 0)
    assert q2.system[-1] == 'kill 4321' and PID not in q2.files
    assert q2.state() == {'state': 'off', 'name': ''}
    q2.tick(n=3)
    assert len(q2.starts()) == 1


def test_usb_storage_stops_it_and_it_starts_again_once_the_card_is_back(fw, ui):
    q2 = Q2(fw, ui)
    q2.tick(n=2)
    call(fw, 'tailscale_card_away')
    assert q2.system[-1] == 'kill 4321'
    q2.usb = True
    q2.tick(31_000, n=2)
    assert len(q2.starts()) == 1  # not while the computer has the card
    q2.usb = False
    q2.tick()
    assert len(q2.starts()) == 2


def test_a_failed_sign_in_request_says_so(fw, ui):
    q2 = Q2(fw, ui)
    call(fw, 'tailscale_open')
    page = ui.top()
    q2.tick(1000, n=3)
    ui.fire('ts_page_show')
    q2.daemon.code = 500
    ui.click(page, 3)
    q2.tick(1000, n=2)
    assert ui.toasts == ["Tailscale didn't answer"]
    assert 'POST /localapi/v0/login-interactive' not in q2.daemon.paths()
