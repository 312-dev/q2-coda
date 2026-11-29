#!/usr/bin/env python3
"""q2send's send against a LocalSend receiver made here (patch/localsend.c answer(), docs/localsend.md#sending):
q2send built for this machine against its OpenSSL (LS_HOST), the receiver a TLS server that registers with it, as
the app does once it hears the announcement, and holds prepare-upload open while "its user" decides. This script
stands in for demo: it writes q2send.cmd and reads q2send.state's send line.

Each check runs with a receiver that sends TLS 1.3 session tickets after the handshake (Python's ssl sends two by
default) and with one that sends none. Checked: a cancel while waiting ends the send at once and hangs up on the
receiver; an answer that comes after the socket's silence limit (IO_S) is still taken and the file goes; a request
left unanswered waits its whole REPLY_MS and no less, then fails. The last two use a build with the two constants
shortened (-DIO_S=1 -DREPLY_MS=4000), never ten minutes of waiting. Run it as python3 test/localsend_send.py
(pytest). Q2SEND_SOURCE builds another copy of localsend.c, to show a broken one fails here."""
import hashlib
import json
import os
import pathlib
import queue
import select
import socket
import ssl
import subprocess
import sys
import threading
import time
import urllib.parse

import pytest

ROOT = pathlib.Path(__file__).resolve().parents[1]
PATCH = ROOT/'patch'
SOURCE = pathlib.Path(os.environ.get('Q2SEND_SOURCE') or PATCH/'localsend.c')
SHORT = ['-DIO_S=1', '-DREPLY_MS=4000']  # the short build's constants: a 1 s silence limit, a 4 s wait


def compile_q2send(out, defines=()):
    src = out/'localsend.c'
    src.write_bytes(SOURCE.read_bytes())
    subprocess.run(['cc', '-DLS_HOST', *defines, '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                    '-Wno-deprecated-declarations', '-Wno-format-truncation', f'-I{PATCH}', str(src), str(PATCH/'localsend_core.c'),
                    '-lssl', '-lcrypto', '-lpthread', '-o', str(out/'q2send')], check=True)
    return out/'q2send'


@pytest.fixture(scope='session')
def build(tmp_path_factory):
    out = tmp_path_factory.mktemp('lssend')
    b = {'default': compile_q2send(out.joinpath('default').mkdir() or out/'default'),
         'short': compile_q2send(out.joinpath('short').mkdir() or out/'short', SHORT)}
    subprocess.run(['openssl', 'req', '-x509', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256', '-nodes', '-subj', '/CN=LocalSend User',
                    '-days', '3650', '-keyout', str(out/'peer.key'), '-out', str(out/'peer.crt')], check=True, capture_output=True)
    der = subprocess.run(['openssl', 'x509', '-in', str(out/'peer.crt'), '-outform', 'DER'], check=True, capture_output=True).stdout
    b['crt'], b['key'], b['fp'] = out/'peer.crt', out/'peer.key', hashlib.sha256(der).hexdigest().upper()
    return b


def free_port():
    s = socket.socket()
    s.bind(('127.0.0.1', 0))
    port = s.getsockname()[1]
    s.close()
    return port


class Receiver:
    """a LocalSend v2 receiver: prepare-upload held until answer(status) (or the sender hangs up), each upload kept"""
    def __init__(self, build, tickets):
        self.b, self.port = build, free_port()
        self.ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        self.ctx.load_cert_chain(build['crt'], build['key'])
        if not tickets:
            self.ctx.num_tickets = 0
        self.asked, self.decisions, self.hung_up, self.done = threading.Event(), queue.Queue(), threading.Event(), threading.Event()
        self.asked_at, self.uploads, self.closed = None, {}, False
        self.tcp = socket.create_server(('127.0.0.1', self.port))
        self.tcp.settimeout(0.2)
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()

    def info(self):
        return {'alias': 'Desk', 'version': '2.2', 'deviceModel': 'Linux', 'deviceType': 'desktop', 'fingerprint': self.b['fp'],
                'port': self.port, 'protocol': 'https', 'download': False}

    def serve(self):
        while not self.closed:
            try:
                raw, _ = self.tcp.accept()
            except socket.timeout:
                continue
            except OSError:
                return
            raw.settimeout(None)
            threading.Thread(target=self.one, args=(raw,), daemon=True).start()

    def one(self, raw):
        try:
            s = self.ctx.wrap_socket(raw, server_side=True)
            data = b''
            while b'\r\n\r\n' not in data:
                chunk = s.recv(65536)
                if not chunk:
                    return
                data += chunk
            head, _, body = data.partition(b'\r\n\r\n')
            lines = head.decode().split('\r\n')
            target = lines[0].split()[1]
            length = next((int(x.split(':', 1)[1]) for x in lines[1:] if x.lower().startswith('content-length:')), 0)
            while len(body) < length:
                chunk = s.recv(65536)
                if not chunk:
                    return
                body += chunk
            path, _, q = target.partition('?')
            q = dict(urllib.parse.parse_qsl(q))
            if path.endswith('/prepare-upload'):
                files = json.loads(body)['files']
                self.names = {f['id']: f['fileName'] for f in files.values()}
                self.asked_at = time.monotonic()
                self.asked.set()
                st = self.decide(s)
                if st is None:
                    return self.hung_up.set()
                self.reply(s, st, json.dumps({'sessionId': 's1', 'files': {i: 't' + i for i in self.names}}).encode() if st == 200 else b'')
            elif path.endswith('/upload'):
                self.uploads[self.names[q['fileId']]] = body
                self.reply(s, 200, b'')
                if len(self.uploads) == len(self.names):
                    self.done.set()
            else:
                self.reply(s, 200, b'')
        except (OSError, ssl.SSLError, ValueError, KeyError):
            pass

    def decide(self, s):
        """the test's answer, or None once the sender closes the connection first"""
        while True:
            try:
                return self.decisions.get(timeout=0.05)
            except queue.Empty:
                pass
            if select.select([s], [], [], 0)[0]:
                try:
                    if not s.recv(1):
                        return None
                except (OSError, ssl.SSLError):
                    return None

    @staticmethod
    def reply(s, st, body):
        s.sendall(b'HTTP/1.1 %d X\r\nContent-Type: application/json\r\nContent-Length: %d\r\nConnection: close\r\n\r\n' % (st, len(body)) + body)
        s.close()

    def close(self):
        self.closed = True
        self.thread.join(5)
        self.tcp.close()


class Q2:
    """q2send in a folder of its own, the receiver registered with it, a file to send"""
    def __init__(self, exe, tmp, rx):
        self.run = tmp/'run'
        for d in ('run', 'data', 'mmc'):
            (tmp/d).mkdir(parents=True)
        self.file = tmp/'battery-log.txt'
        self.file.write_bytes(b'11 Nov 2026\n99% | 12:00\n')
        self.port = free_port()
        self.p = subprocess.Popen([str(exe), '--run', str(self.run), '--data', str(tmp/'data'), '--recv', str(tmp/'mmc/Received'),
                                   '--port', str(self.port), '--alias', 'Vamp'])
        assert until(lambda: self.state('me'), 10), 'q2send writes its state'
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
        ctx.check_hostname, ctx.verify_mode = False, ssl.CERT_NONE
        ctx.load_cert_chain(rx.b['crt'], rx.b['key'])  # q2send takes the device's identity from its client certificate
        body = json.dumps(rx.info()).encode()
        with socket.create_connection(('127.0.0.1', self.port), timeout=5) as raw, ctx.wrap_socket(raw) as s:
            s.sendall(b'POST /api/localsend/v2/register HTTP/1.1\r\nHost: q2\r\nContent-Type: application/json\r\n'
                      b'Content-Length: %d\r\nConnection: close\r\n\r\n' % len(body) + body)
            assert s.recv(64).startswith(b'HTTP/1.1 200')
        assert until(lambda: self.state('peer'), 5), 'the receiver is listed'
        self.fp = rx.b['fp']

    def state(self, tag):
        try:
            for line in (self.run/'q2send.state').read_text().splitlines():
                w = line.split('\t')
                if w[0] == tag:
                    return w[1:]
        except OSError:
            pass
        return None

    def phase(self):
        return (self.state('send') or ['idle'])[0]

    def cmd(self, text):
        tmp = self.run/'q2send.cmd.tmp'
        tmp.write_text(text)
        tmp.rename(self.run/'q2send.cmd')

    def send(self):
        self.cmd(f'send\t{self.fp}\n{self.file}\n')

    def end(self):
        self.p.terminate()
        try:
            self.p.wait(10)
        finally:
            if self.p.poll() is None:
                self.p.kill()


def until(fn, timeout):
    end = time.monotonic() + timeout
    while time.monotonic() < end and not fn():
        time.sleep(0.05)
    return fn()


@pytest.fixture
def q2(build, tmp_path):
    made = []

    def make(kind, tickets):
        rx = Receiver(build, tickets)
        m = Q2(build[kind], tmp_path/str(len(made)), rx)
        made.append((m, rx))
        return m, rx
    yield make
    for m, rx in made:
        m.end()
        rx.close()


TICKETS = pytest.mark.parametrize('tickets', [True, False], ids=['tickets', 'no-tickets'])


@TICKETS
def test_a_cancel_while_waiting_ends_the_send_at_once(q2, tickets):
    m, rx = q2('default', tickets)
    m.send()
    assert rx.asked.wait(10), 'the request reaches the receiver'
    assert m.phase() == 'wait' or until(lambda: m.phase() == 'wait', 2)
    t = time.monotonic()
    m.cmd('cancel\n')
    assert until(lambda: m.phase() == 'cancelled', 3), f'still {m.phase()!r} 3 s after the cancel (IO_S is 30 s)'
    assert time.monotonic() - t < 3
    assert rx.hung_up.wait(3), 'the request is dropped'
    assert not rx.uploads


@TICKETS
def test_an_answer_after_the_silence_limit_is_taken(q2, tickets):
    m, rx = q2('short', tickets)  # IO_S 1 s
    m.send()
    assert rx.asked.wait(10)
    time.sleep(2.5)  # the receiver's user takes longer than IO_S to answer; this sleep is that wait
    assert m.phase() == 'wait', f'gave up waiting at {m.phase()!r} before REPLY_MS'
    rx.decisions.put(200)
    assert rx.done.wait(10), 'the file goes once accepted'
    assert rx.uploads == {'battery-log.txt': m.file.read_bytes()}
    assert until(lambda: m.phase() == 'done', 5), m.phase()


@TICKETS
def test_an_unanswered_send_waits_its_whole_time_then_fails(q2, tickets):
    m, rx = q2('short', tickets)  # REPLY_MS 4 s
    m.send()
    assert rx.asked.wait(10)
    assert until(lambda: m.phase() not in ('idle', 'wait'), 10) and m.phase() == 'failed', m.phase()
    waited = time.monotonic() - rx.asked_at
    assert 3.5 < waited < 7, f'ended after {waited:.1f} s, not REPLY_MS (4 s)'
    assert rx.hung_up.wait(3)


if __name__ == '__main__':
    sys.exit(pytest.main([__file__, '-q', '-p', 'no:cacheprovider']))
